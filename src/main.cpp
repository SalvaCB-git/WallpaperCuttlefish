// WallpaperCuttlefish resident: decides which monitors show their desktop and starts, holds and stops the player.
// One thread and no polling: it sleeps until a window event, the player or a timer wakes it up.
// Its windows are children of Explorer's desktop, so Explorer shares its input queue: never block here for long.
#include "common.h"
#include "resource.h"
#include <dwmapi.h>
#include <shellapi.h>
#include <initializer_list>

constexpr UINT kSettleMs = 100;           // events come in bursts: look at once, and again when they settle
constexpr UINT kHoldMs   = 250;           // out of view for this long: no more frames
constexpr UINT kStopMs   = 5000;          // and for this long: no more memory
constexpr int  kMaxRules = 32;
enum : UINT { WM_TRAYICON = WM_APP + 1 };
// GUID_CONSOLE_DISPLAY_STATE and GUID_POWER_SAVING_STATUS: MinGW cannot link them.
constexpr GUID kDisplayState = {0x6fe69556, 0x704a, 0x47a0, {0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47}};
constexpr GUID kSaverStatus = {0xe00958c0, 0xc213, 0x4ace, {0xac, 0x77, 0xfe, 0xcc, 0xed, 0x2e, 0xee, 0xa5}};

enum : UINT_PTR { TM_SETTLE = 1, TM_REBUILD, TM_RETRY, TM_HOLD = 10, TM_STOP = 20 };   // the last two: + monitor

struct Monitor {
    wchar_t file[MAX_PATH];
    DWORD fit;
    RECT rc;
    HWND still;                           // last frame, behind the icons: what is seen while there is no player
    DWORD pos;                            // where to go on, in ms
    Command cmd;                          // last command for the player
    bool want;                            // it should be moving
    bool painted;                         // it has shown something: there is a picture to freeze
    bool broken;                          // its video could not be played: try again next time it comes into view
};
static Monitor g_mon[kMaxMonitors];
static int     g_count;
static HWND    g_wnd, g_playerWnd;
static HWND    g_desktop, g_icons;        // parent of our windows, and the window they go right behind
static HANDLE  g_player;
static HWINEVENTHOOK g_fgHook;
static DWORD   g_fgThread, g_playerBorn;
static Settings g_set;
static wchar_t g_rules[kMaxRules][64];    // programs that stop the movement while they are open
static int     g_ruleCount;
static UINT    g_taskbarCreated, g_failures;
static bool    g_locked, g_displayOff, g_saver;
static bool    g_backoff;                 // the player failed and the retry timer is running

static void Check();

// ---------------------------------------------------------------- How much of the desktop is in view
static bool Covers(HWND h, RECT& r) {     // when in doubt it does not cover: better a frame too many than a frozen desktop
    if (!IsWindowVisible(h) || IsIconic(h)) return false;
    DWORD cloaked = 0;                    // another virtual desktop, or a suspended Store app
    DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
    if (cloaked) return false;
    const LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    if (ex & WS_EX_TRANSPARENT) return false;                // overlays that let the mouse through
    if (ex & WS_EX_LAYERED) {
        BYTE alpha; DWORD flags; COLORREF key;
        if (!GetLayeredWindowAttributes(h, &key, &alpha, &flags) || flags & LWA_COLORKEY || (flags & LWA_ALPHA && alpha < 255))
            return false;
    }
    wchar_t cls[40] = L"";
    GetClassNameW(h, cls, 40);
    // The desktop itself, the taskbars, and the Start menu, Alt+Tab and the like: full-screen windows, mostly see-through.
    for (auto* shell : {L"Progman", L"WorkerW", L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd", L"Windows.UI.Core.CoreWindow",
                        L"XamlExplorerHostIslandWindow"})
        if (!lstrcmpW(cls, shell)) return false;
    if (DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof r)) GetWindowRect(h, &r);
    return !IsRectEmpty(&r);
}
static int VisiblePercent(const RECT& monitor) {
    struct Left { HRGN rgn, one; RECT rc; } left = {CreateRectRgnIndirect(&monitor), CreateRectRgn(0, 0, 0, 0), monitor};
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        Left& l = *reinterpret_cast<Left*>(lp);
        RECT r, part;
        if (!Covers(h, r) || !IntersectRect(&part, &r, &l.rc)) return TRUE;
        SetRectRgn(l.one, part.left, part.top, part.right, part.bottom);
        return CombineRgn(l.rgn, l.rgn, l.one, RGN_DIFF) != NULLREGION;
    }, reinterpret_cast<LPARAM>(&left));
    alignas(RGNDATA) static BYTE buf[16384];                 // a thousand rectangles; with more, nothing is really covered
    auto* data = reinterpret_cast<RGNDATA*>(buf);
    LONGLONG area = -1;
    if (GetRegionData(left.rgn, sizeof buf, data)) {
        area = 0;
        const RECT* r = reinterpret_cast<const RECT*>(data->Buffer);
        for (DWORD i = 0; i < data->rdh.nCount; i++) area += static_cast<LONGLONG>(r[i].right - r[i].left) * (r[i].bottom - r[i].top);
    }
    DeleteObject(left.rgn); DeleteObject(left.one);
    const LONGLONG all = static_cast<LONGLONG>(monitor.right - monitor.left) * (monitor.bottom - monitor.top);
    return area < 0 || !all ? 100 : static_cast<int>(area * 100 / all);
}

// ---------------------------------------------------------------- Player
static void RetryLater() {                // each time later, up to a minute
    g_backoff = true;
    SetTimer(g_wnd, TM_RETRY, 1000u << (g_failures < 6 ? g_failures++ : 6), nullptr);
}
static void StartPlayer() {
    wchar_t exe[MAX_PATH];
    static wchar_t cmd[kMaxMonitors * (MAX_PATH + 40) + MAX_PATH + 40];
    if (!Sibling(exe, APP L".Player.exe")) return;
    // Handles are 32-bit values. File names cannot have quotes.
    int len = wsprintfW(cmd, L"\"%s\" %u %d", exe, static_cast<unsigned>(reinterpret_cast<ULONG_PTR>(g_wnd)), g_log != nullptr);
    for (int i = 0; i < g_count; i++) {
        g_mon[i].cmd = CMD_STOP;
        len += wsprintfW(cmd + len, L" %u %lu %lu \"%s\"", static_cast<unsigned>(reinterpret_cast<ULONG_PTR>(g_mon[i].still)),
                         g_mon[i].pos, g_mon[i].fit, g_mon[i].file);
    }
    STARTUPINFOW si = {}; si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES; si.hStdOutput = g_log;
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(exe, cmd, nullptr, nullptr, g_log != nullptr, 0, nullptr, nullptr, &si, &pi)) {
        Log("player not started: error %lu", GetLastError());
        RetryLater();
        return;
    }
    CloseHandle(pi.hThread);
    g_player = pi.hProcess;
    g_playerBorn = GetTickCount();
    Log("player started");
}
static void Send(int i, Command cmd) {
    if (g_mon[i].cmd == cmd || !g_playerWnd) return;         // the player asks for the state when it is ready
    if (cmd == CMD_HOLD && g_mon[i].cmd == CMD_STOP) return; // it failed: there is nothing to hold
    g_mon[i].cmd = cmd;
    PostMessageW(g_playerWnd, WM_PLAYER_CMD, i, cmd);
}
static void KillPlayer() {                // without waiting: it has nothing to save, and Explorer would wait too
    KillTimer(g_wnd, TM_RETRY);
    g_backoff = false;
    if (!g_player) return;
    TerminateProcess(g_player, 0);
    CloseHandle(g_player);
    g_player = nullptr; g_playerWnd = nullptr;
}
static void PlayerReady(HWND commands) {
    DWORD pid = 0;
    GetWindowThreadProcessId(commands, &pid);
    if (!g_player || pid != GetProcessId(g_player)) return;  // a previous one
    g_playerWnd = commands;
    bool needed = false;
    for (int i = 0; i < g_count; i++) {
        g_mon[i].cmd = CMD_STOP;
        if (g_mon[i].want) { needed = true; Send(i, CMD_RUN); }
    }
    if (!needed) KillPlayer();            // everything was covered while it was starting
}
static void PlayerGone() {
    DWORD code = 1;
    GetExitCodeProcess(g_player, &code);
    CloseHandle(g_player);
    g_player = nullptr; g_playerWnd = nullptr;
    for (int i = 0; i < g_count; i++) g_mon[i].cmd = CMD_STOP;
    Log("player gone, code %lu", code);
    if (!code) { g_failures = 0; Check(); return; }          // it had nothing left to do
    // A crash, or the graphics driver went away.
    if (GetTickCount() - g_playerBorn > 60000) g_failures = 0;
    RetryLater();
}

// ---------------------------------------------------------------- Decision
static bool RuleActive() {                // one of those programs has a window, even minimized
    if (!g_ruleCount) return false;
    return !EnumWindows([](HWND h, LPARAM) -> BOOL {         // false, to stop looking, makes EnumWindows fail
        wchar_t exe[MAX_PATH];
        if (!IsWindowVisible(h) || !GetWindowTextLengthW(h) || !ExeName(h, exe)) return TRUE;
        for (int i = 0; i < g_ruleCount; i++) if (!lstrcmpiW(exe, g_rules[i])) return FALSE;
        return TRUE;
    }, 0);
}
static bool Wanted(Monitor& m, bool frozen) {
    const int seen = g_locked || g_displayOff || !IsWindow(m.still) ? 0 : VisiblePercent(m.rc);      // Explorer takes it away when it ends
    if (!seen || seen < static_cast<int>(g_set.threshold)) { m.broken = false; return false; }
    return !m.broken && !(frozen && m.painted);              // a still picture is enough, once there is one
}
static bool Orphaned() {                  // Explorer ended and took our windows with it
    return g_count && !IsWindow(g_mon[0].still);
}
static void Check() {
    // Explorer is back. Its TaskbarCreated message is too late for this: after a crash it has been seen to take half a minute.
    if (Orphaned() && FindWindowW(L"Progman", nullptr)) SetTimer(g_wnd, TM_REBUILD, 100, nullptr);
    bool start = false;
    const bool frozen = g_saver || g_set.paused || RuleActive();
    for (int i = 0; i < g_count; i++) {
        Monitor& m = g_mon[i];
        const bool want = Wanted(m, frozen);
        if (want) start = true;
        if (want == m.want) continue;
        m.want = want;
        Log("monitor %d %s", i, want ? "in view" : "out of view");
        KillTimer(g_wnd, TM_STOP + i);
        if (want) { KillTimer(g_wnd, TM_HOLD + i); Send(i, CMD_RUN); }
        else SetTimer(g_wnd, TM_HOLD + i, kHoldMs, nullptr);
    }
    if (start && !g_player && !g_backoff) StartPlayer();
}

// ---------------------------------------------------------------- Windows behind the icons
// Since 24H2 the desktop is a single window: the icons and what is behind them are children of Progman. Before, the
// icons moved to a WorkerW of their own and the wallpaper was the next WorkerW. Both appear on request (0x052C).
static bool FindDesktop() {
    const HWND progman = FindWindowW(L"Progman", nullptr);
    if (!progman) return false;
    const auto raised = [&] { return GetWindowLongPtrW(progman, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP; };
    DWORD_PTR ignored;
    // When Windows' wallpaper is a still picture there is no WorkerW: the window of the icons paints it, in front of ours.
    if (!raised() || !FindWindowExW(progman, nullptr, L"WorkerW", nullptr))
        SendMessageTimeoutW(progman, 0x052C, 0xD, 1, SMTO_ABORTIFHUNG, 1000, &ignored);
    if (raised()) {
        g_desktop = progman;
        return (g_icons = FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr));
    }
    g_icons = HWND_TOP;                   // shortcut: the layout before 24H2 is untested, try it on 22H2 or 23H2 before supporting them
    for (HWND w = nullptr; (w = FindWindowExW(nullptr, w, L"WorkerW", nullptr));)
        if (FindWindowExW(w, nullptr, L"SHELLDLL_DefView", nullptr)) return (g_desktop = FindWindowExW(nullptr, w, L"WorkerW", nullptr));
    return false;
}
// When Windows changes its wallpaper, Explorer puts a new window between the icons and ours.
static void BackToTop() {
    HWND ours[2 * kMaxMonitors];          // of this process and of the player, from top to bottom
    int n = 0;
    for (HWND h = GetWindow(g_desktop, GW_CHILD); h && n < 2 * kMaxMonitors; h = GetWindow(h, GW_HWNDNEXT)) {
        wchar_t cls[40] = L"";
        GetClassNameW(h, cls, 40);
        if (!lstrcmpW(cls, APP L".Still") || !lstrcmpW(cls, APP L".Video")) ours[n++] = h;
    }
    while (n--) SetWindowPos(ours[n], g_icons, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
}
static BOOL CALLBACK AddMonitor(HMONITOR h, HDC, LPRECT rc, LPARAM) {
    if (g_count == kMaxMonitors) return FALSE;
    Monitor m = {};
    wchar_t id[128];
    DWORD cb = sizeof m.file;
    if (!MonitorId(h, id) || RegGetValueW(HKEY_CURRENT_USER, kMonitorsKey, id, RRF_RT_REG_SZ, nullptr, m.file, &cb) || !m.file[0]
        || m.file[lstrlenW(m.file) - 1] == L'\\') return TRUE;                   // no video, or a folder: Windows' own wallpaper stays
    m.fit = RegRead(kFitKey, id, FIT_FILL);
    m.rc = *rc;
    m.cmd = CMD_STOP;
    g_mon[g_count++] = m;
    return TRUE;
}
static bool LayoutChanged() {             // also remembers the new one
    static struct Place { RECT rc; wchar_t id[128]; } last[kMaxMonitors], now[kMaxMonitors];
    static int n;
    n = 0;
    memset(now, 0, sizeof now);
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR h, HDC, LPRECT rc, LPARAM) -> BOOL {
        if (n == kMaxMonitors) return FALSE;
        now[n].rc = *rc;
        MonitorId(h, now[n++].id);
        return TRUE;
    }, 0);
    const bool changed = memcmp(last, now, sizeof last);
    memcpy(last, now, sizeof last);
    return changed;
}
// Start from scratch: at the beginning, when Explorer restarts and when monitors change.
static void Rebuild() {
    LayoutChanged();
    KillPlayer();
    for (int i = 0; i < g_count; i++) {
        if (g_mon[i].still) DestroyWindow(g_mon[i].still);
        KillTimer(g_wnd, TM_HOLD + i); KillTimer(g_wnd, TM_STOP + i);
    }
    g_count = 0; g_failures = 0;
    EnumDisplayMonitors(nullptr, nullptr, AddMonitor, 0);
    if (g_count && !FindDesktop()) {            // Explorer is still starting
        Log("no desktop yet");
        g_count = 0;
        SetTimer(g_wnd, TM_REBUILD, 1000, nullptr);
        return;
    }
    for (int i = 0; i < g_count; i++) {
        Monitor& m = g_mon[i];
        RECT r = m.rc;
        MapWindowPoints(nullptr, g_desktop, reinterpret_cast<POINT*>(&r), 2);
        // Layered with a fixed opacity is the only kind of GDI window that is drawn there. Invisible until it has a picture.
        m.still = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_NOPARENTNOTIFY, APP L".Still", L"", WS_CHILD,
                                  r.left, r.top, r.right - r.left, r.bottom - r.top, g_desktop, nullptr, nullptr, nullptr);
        SetLayeredWindowAttributes(m.still, 0, 0, LWA_ALPHA);
        SetWindowPos(m.still, g_icons, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        Log("monitor %d: %ldx%ld at %ld,%ld still=%d %ls", i, r.right - r.left, r.bottom - r.top, m.rc.left, m.rc.top, m.still != nullptr, m.file);
    }
    Check();
}

// ---------------------------------------------------------------- Notification icon and settings
static void TrayIcon(DWORD op) {          // NIM_MODIFY gives it the colour of the theme and the size of the taskbar's DPI
    static bool there;
    if (op != NIM_ADD && !there) return;
    there = op != NIM_DELETE;
    const HWND bar = FindWindowW(L"Shell_TrayWnd", nullptr);
    const bool light = RegRead(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"SystemUsesLightTheme", 0);
    const int size = GetSystemMetricsForDpi(SM_CXSMICON, bar ? GetDpiForWindow(bar) : 96);
    const HICON icon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_TRAY + light), IMAGE_ICON, size, size, 0));
    NOTIFYICONDATAW nid = {};
    nid.cbSize = sizeof nid; nid.hWnd = g_wnd; nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_TRAYICON; nid.hIcon = icon;
    lstrcpyW(nid.szTip, APP);
    // shell32 takes a third of our memory and is needed for an instant: do not keep it.
    const HMODULE shell = LoadLibraryExW(L"shell32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    using Fn = BOOL(WINAPI*)(DWORD, PNOTIFYICONDATAW);
    if (const Fn fn = reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(shell, "Shell_NotifyIconW")))) fn(op, &nid);
    FreeLibrary(shell);
    DestroyIcon(icon);                    // the taskbar keeps its own copy
}
static void OpenSettings() {
    wchar_t exe[MAX_PATH];
    if (!Sibling(exe, APP L".Settings.exe")) return;
    STARTUPINFOW si = {}; si.cb = sizeof si;
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(exe, nullptr, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return;
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
}
static void LoadSettings() {
    g_set.Load();
    g_ruleCount = 0;
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRulesKey, 0, KEY_READ, &key)) return;
    for (DWORD i = 0; g_ruleCount < kMaxRules; i++) {
        DWORD n = 64;
        const LSTATUS e = RegEnumValueW(key, i, g_rules[g_ruleCount], &n, nullptr, nullptr, nullptr, nullptr);
        if (e == ERROR_NO_MORE_ITEMS) break;
        if (!e) g_ruleCount++;
    }
    RegCloseKey(key);
}
static void Reload() {                    // the settings window or the menu wrote the registry
    const DWORD tray = g_set.tray;
    LoadSettings();
    if (g_set.tray != tray) TrayIcon(g_set.tray ? NIM_ADD : NIM_DELETE);
    static Monitor before[kMaxMonitors];  // only what comes from the registry is compared
    const int count = g_count;
    memcpy(before, g_mon, sizeof before);
    g_count = 0;
    EnumDisplayMonitors(nullptr, nullptr, AddMonitor, 0);
    bool same = g_count == count;
    for (int i = 0; same && i < count; i++)
        same = !lstrcmpW(g_mon[i].file, before[i].file) && g_mon[i].fit == before[i].fit && EqualRect(&g_mon[i].rc, &before[i].rc);
    memcpy(g_mon, before, sizeof before);
    g_count = count;
    if (same) Check();                    // other wallpapers do not blink for a threshold
    else Rebuild();
}
static void TrayMenu() {
    const HMENU menu = CreatePopupMenu();
    for (UINT id : {IDS_MENU_SETTINGS, IDS_MENU_PAUSE, IDS_MENU_EXIT}) {
        wchar_t text[64];
        LoadStringW(nullptr, id, text, 64);
        AppendMenuW(menu, id == IDS_MENU_PAUSE && g_set.paused ? MF_CHECKED : 0, id, text);
    }
    POINT p;
    GetCursorPos(&p);
    SetForegroundWindow(g_wnd);
    const UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, p.x, p.y, 0, g_wnd, nullptr);
    DestroyMenu(menu);
    if (cmd == IDS_MENU_SETTINGS) OpenSettings();
    else if (cmd == IDS_MENU_PAUSE) { RegWrite(kAppKey, L"Paused", !g_set.paused); Reload(); }
    else if (cmd == IDS_MENU_EXIT) DestroyWindow(g_wnd);
}

// ---------------------------------------------------------------- Events
static void CALLBACK OnWinEvent(HWINEVENTHOOK, DWORD ev, HWND hwnd, LONG obj, LONG child, DWORD, DWORD);
// Moves and sizes, only of the active program: listening to all of them brings an event for every step of the mouse.
// shortcut: a window that another program moves in the background is noticed at the next event of any kind, until somebody needs more.
static void HookForeground() {
    DWORD pid = 0, tid = GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    if (tid == g_fgThread) return;
    g_fgThread = tid;
    if (g_fgHook) UnhookWinEvent(g_fgHook);
    g_fgHook = tid ? SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr, OnWinEvent, pid, tid,
                                     WINEVENT_OUTOFCONTEXT) : nullptr;
}
static void CALLBACK OnWinEvent(HWINEVENTHOOK, DWORD ev, HWND hwnd, LONG obj, LONG child, DWORD, DWORD) {
    if (ev == EVENT_SYSTEM_FOREGROUND) HookForeground();
    else if (ev >= EVENT_OBJECT_CREATE) {
        if (obj != OBJID_WINDOW || child != CHILDID_SELF) return;
        const HWND parent = GetAncestor(hwnd, GA_PARENT);    // none if the window is already gone
        if (ev == EVENT_OBJECT_SHOW && parent && parent == g_desktop
            && GetWindowThreadProcessId(hwnd, nullptr) == GetWindowThreadProcessId(g_desktop, nullptr)) BackToTop();
        if (parent && parent != GetDesktopWindow()) return;
    }
    static DWORD last;
    const DWORD now = GetTickCount();
    if (now - last >= kSettleMs) { last = now; Check(); }
    SetTimer(g_wnd, TM_SETTLE, kSettleMs, nullptr);
}

static void OnPowerSetting(const POWERBROADCAST_SETTING* s) {
    const DWORD v = *reinterpret_cast<const DWORD*>(s->Data);
    if (s->PowerSetting == kSaverStatus) g_saver = v;
    else g_displayOff = !v;               // 2 is dimmed: still in view
    Log("display off=%d battery saver=%d", g_displayOff, g_saver);
    Check();
}

static LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    Monitor* m = nullptr;                 // the one a message of the player is about
    for (int i = 0; msg >= WM_PLAYER_FIRST && msg <= WM_PLAYER_FAILED && i < g_count; i++)
        if (static_cast<DWORD>(reinterpret_cast<ULONG_PTR>(g_mon[i].still)) == static_cast<DWORD>(wp)) m = &g_mon[i];
    switch (msg) {
    case WM_TIMER:
        KillTimer(h, wp);
        if (wp == TM_SETTLE) Check();
        else if (wp == TM_REBUILD) { if (LayoutChanged() || !g_count || Orphaned()) Rebuild(); }       // not for a new refresh rate
        else if (wp == TM_RETRY) { g_backoff = false; Check(); }
        else if (wp >= TM_STOP) Send(static_cast<int>(wp - TM_STOP), CMD_STOP);
        else if (wp >= TM_HOLD) {
            Send(static_cast<int>(wp - TM_HOLD), CMD_HOLD);
            SetTimer(h, wp - TM_HOLD + TM_STOP, kStopMs - kHoldMs, nullptr);
        }
        return 0;
    case WM_PLAYER_READY:
        PlayerReady(reinterpret_cast<HWND>(wp));
        return 0;
    case WM_PLAYER_FIRST:
        if (!m) return 0;
        Log("monitor %d: first frame", static_cast<int>(m - g_mon));
        m->painted = true;
        Check();                          // it may have been needed only for the picture
        return 0;
    case WM_PLAYER_STOPPED:
        if (!m) return 0;
        m->pos = static_cast<DWORD>(lp);
        SetLayeredWindowAttributes(m->still, 0, 255, LWA_ALPHA);
        Log("monitor %d: stopped at %lu ms", static_cast<int>(m - g_mon), m->pos);
        return 0;
    case WM_PLAYER_FAILED:
        if (!m) return 0;
        Log("monitor %d: cannot play it, %08lx", static_cast<int>(m - g_mon), static_cast<DWORD>(lp));
        m->broken = true;
        m->cmd = CMD_STOP;
        Check();
        return 0;
    case WM_TRAYICON:
        if (LOWORD(lp) == WM_LBUTTONUP) OpenSettings();
        else if (LOWORD(lp) == WM_RBUTTONUP) TrayMenu();
        return 0;
    case WM_RELOAD:
        Reload();
        return 0;
    case WM_SETTINGCHANGE:
        if (lp && !lstrcmpW(reinterpret_cast<const wchar_t*>(lp), L"ImmersiveColorSet")) TrayIcon(NIM_MODIFY);
        return 0;
    case WM_DISPLAYCHANGE:                // resolution or monitors; several in a row
        SetTimer(h, TM_REBUILD, 1000, nullptr);
        return 0;
    case WM_WTSSESSION_CHANGE:
        if (wp == WTS_SESSION_LOCK || wp == WTS_SESSION_UNLOCK) {
            g_locked = wp == WTS_SESSION_LOCK;
            Log("locked=%d", g_locked);
            Check();
        }
        return 0;
    case WM_POWERBROADCAST:
        if (wp == PBT_POWERSETTINGCHANGE) OnPowerSetting(reinterpret_cast<const POWERBROADCAST_SETTING*>(lp));
        return TRUE;
    case WM_ENDSESSION:
        if (wp) DestroyWindow(h);
        return 0;
    case WM_DESTROY:                      // without our windows, Windows' wallpaper is there again
        TrayIcon(NIM_DELETE);
        if (g_player) TerminateProcess(g_player, 0);
        for (int k = 0; k < g_count; k++) if (g_mon[k].still) DestroyWindow(g_mon[k].still);
        PostQuitMessage(0);
        return 0;
    }
    if (msg == g_taskbarCreated && msg) {
        Log("TaskbarCreated");
        if (g_set.tray) TrayIcon(NIM_ADD);
        Check();
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void OpenLog() {                   // only to a file or a pipe: a console stops the program while text is selected
    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    const DWORD type = out ? GetFileType(out) : FILE_TYPE_UNKNOWN;
    if (type == FILE_TYPE_DISK || type == FILE_TYPE_PIPE) g_log = out;
    if (g_log) SetHandleInformation(g_log, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
}
static bool CloseAndWait(const wchar_t* cls) {               // false if it is still running
    const HWND w = FindWindowW(cls, nullptr);
    if (!w) return true;
    DWORD pid; GetWindowThreadProcessId(w, &pid);
    const HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, pid);
    PostMessageW(w, WM_CLOSE, 0, 0);
    return !p || WaitForSingleObject(p, 5000) == WAIT_OBJECT_0;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR args, int) {
    if (wcsstr(args, L"--exit")) return !CloseAndWait(kSettingsClass) | !CloseAndWait(APP);      // the uninstaller needs both closed
    const HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Local\\" APP);
    const DWORD free = WaitForSingleObject(mutex, 0);
    if (free != WAIT_OBJECT_0 && free != WAIT_ABANDONED) { OpenSettings(); return 0; }           // already running: the way in without the icon
    SetErrorMode(SEM_FAILCRITICALERRORS); // the player inherits it: no message box if Windows has no Media Foundation (N editions)
    if (wcsstr(args, L"--debug")) OpenLog();

    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    WNDCLASSW wc = {};
    wc.lpfnWndProc = WndProc; wc.hInstance = inst; wc.lpszClassName = APP;
    RegisterClassW(&wc);
    wc.lpfnWndProc = DefWindowProcW; wc.lpszClassName = APP L".Still";
    RegisterClassW(&wc);
    // Top-level window that is never shown: an HWND_MESSAGE one would not receive TaskbarCreated or WM_DISPLAYCHANGE.
    g_wnd = CreateWindowExW(WS_EX_TOOLWINDOW, APP, APP, WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    if (!g_wnd) return 1;

    const DWORD ranges[][2] = {{EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND}, {EVENT_SYSTEM_MOVESIZEEND, EVENT_SYSTEM_MOVESIZEEND},
                               {EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND}, {EVENT_OBJECT_DESTROY, EVENT_OBJECT_HIDE},
                               {EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED}};
    for (auto& r : ranges) SetWinEventHook(r[0], r[1], nullptr, OnWinEvent, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    HookForeground();
    if (const HMODULE wts = LoadLibraryExW(L"wtsapi32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {   // needed only for this call
        using Fn = BOOL(WINAPI*)(HWND, DWORD);
        if (const Fn fn = reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(wts, "WTSRegisterSessionNotification"))))
            fn(g_wnd, 0 /*NOTIFY_FOR_THIS_SESSION*/);
        FreeLibrary(wts);
    }
    RegisterPowerSettingNotification(g_wnd, &kDisplayState, DEVICE_NOTIFY_WINDOW_HANDLE);
    RegisterPowerSettingNotification(g_wnd, &kSaverStatus, DEVICE_NOTIFY_WINDOW_HANDLE);
    LoadSettings();
    Rebuild();
    if (g_set.tray) TrayIcon(NIM_ADD);
    if (!g_count && !wcsstr(args, L"--startup")) OpenSettings();                  // the first time there is nothing to see

    for (;;) {
        const DWORD r = MsgWaitForMultipleObjects(g_player != nullptr, &g_player, FALSE, INFINITE, QS_ALLINPUT);
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) {
                if (g_player) WaitForSingleObject(g_player, 3000);               // our windows are gone, so nobody else waits
                ReleaseMutex(mutex);
                return 0;
            }
            DispatchMessageW(&m);
        }
        if (g_player && r == WAIT_OBJECT_0 && !WaitForSingleObject(g_player, 0)) PlayerGone();   // after its last messages
    }
}
