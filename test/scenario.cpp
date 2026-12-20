// End-to-end test on the real desktop. It makes a video that gets brighter with every frame, so a pixel tells which
// frame is on screen, and covers the monitors with windows of its own. It waits until nobody is using the computer,
// minimizes the open windows and puts everything back at the end. Run it, hands off, with the app closed:
//   g++ -std=c++17 -Os -static -municode -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 test/scenario.cpp -o bin/scenario.exe ^
//       -lgdi32 -ladvapi32 -ldwmapi -lmfplat -lmfreadwrite -lmfuuid -lole32 -luuid
//   bin\scenario.exe bin\WallpaperCuttlefish.exe
#include "../src/common.h"
#include <dwmapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <shobjidl.h>
#include <tlhelp32.h>
#include <math.h>
#include <stdlib.h>
#include <initializer_list>

constexpr int kFps = 30, kFrames = 600;   // 20 s; the brightness goes from 30 to 230 and back to 30 at the loop
static wchar_t g_exe[MAX_PATH], g_video[MAX_PATH], g_bad[MAX_PATH];
static RECT    g_rc[8];
static wchar_t g_id[8][128];
static int     g_n, g_failed;
static HWND    g_cover[8];
static HANDLE  g_app;
static DWORD   g_input;

static double Now() { LARGE_INTEGER f, t; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t); return t.QuadPart * 1000.0 / f.QuadPart; }
static DWORD LastInput() { LASTINPUTINFO l = {sizeof l, 0}; GetLastInputInfo(&l); return l.dwTime; }
static void Finish();
static void Pump(double ms) {
    MSG m;
    for (const double t = Now(); Now() - t < ms; Sleep(2)) {
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
        if (g_input && LastInput() != g_input) { puts("STOPPED: somebody is using the computer"); g_failed = 99; Finish(); }
    }
}
static void Check(bool ok, const char* what) { g_failed += !ok; printf("  %-6s %s\n", ok ? "ok" : "FAILED", what); fflush(stdout); }

// ---------------------------------------------------------------- Video and screen
static void MakeVideo() {
    IMFSinkWriter* writer; IMFMediaType *out, *in; DWORD s;
    const UINT w = 1280, h = 720, size = w * h * 3 / 2;
    MFStartup(MF_VERSION, MFSTARTUP_LITE);
    if (FAILED(MFCreateSinkWriterFromURL(g_video, nullptr, nullptr, &writer))) { puts("cannot write the video"); exit(1); }
    for (IMFMediaType** t : {&out, &in}) {
        MFCreateMediaType(t);
        (*t)->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        (*t)->SetGUID(MF_MT_SUBTYPE, t == &out ? MFVideoFormat_H264 : MFVideoFormat_NV12);
        (*t)->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(*t, MF_MT_FRAME_SIZE, w, h);
        MFSetAttributeRatio(*t, MF_MT_FRAME_RATE, kFps, 1);
        MFSetAttributeRatio(*t, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    }
    out->SetUINT32(MF_MT_AVG_BITRATE, 8000000);
    writer->AddStream(out, &s); writer->SetInputMediaType(s, in, nullptr); writer->BeginWriting();
    for (int i = 0; i < kFrames; i++) {
        IMFMediaBuffer* b; IMFSample* f; BYTE* p;
        MFCreateMemoryBuffer(size, &b); b->Lock(&p, nullptr, nullptr);
        memset(p, 16 + (30 + i * 200 / kFrames) * 219 / 255, w * h); memset(p + w * h, 128, w * h / 2);
        b->Unlock(); b->SetCurrentLength(size);
        MFCreateSample(&f); f->AddBuffer(b);
        f->SetSampleTime(i * 10000000LL / kFps); f->SetSampleDuration(10000000 / kFps);
        writer->WriteSample(s, f); f->Release(); b->Release();
    }
    if (FAILED(writer->Finalize())) { puts("cannot finish the video"); exit(1); }
    writer->Release();
}
struct Pixels { COLORREF c[5]; };         // spots without icons in most desktops: near the top edge and the lower centre
static Pixels Look(int i) {
    const RECT& r = g_rc[i];
    const int w = r.right - r.left, h = r.bottom - r.top;
    const int at[5][2] = {{w / 4, 4}, {w / 2, 4}, {w * 3 / 4, 4}, {w / 2, h * 2 / 3}, {w * 2 / 5, h * 3 / 4}};
    Pixels p;                             // one copy for the five: separate reads can fall on different frames
    const HDC screen = GetDC(nullptr), dc = CreateCompatibleDC(screen);
    const HBITMAP copy = CreateCompatibleBitmap(screen, w, h);
    const HGDIOBJ old = SelectObject(dc, copy);
    BitBlt(dc, 0, 0, w, h, screen, r.left, r.top, SRCCOPY);
    for (int k = 0; k < 5; k++) p.c[k] = GetPixel(dc, at[k][0], at[k][1]);
    SelectObject(dc, old); DeleteObject(copy); DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return p;
}
static bool Same(const Pixels& a, const Pixels& b) { return !memcmp(&a, &b, sizeof a); }
static Pixels g_seen;
static int Level(int i) {                 // brightness of the video, or -1 if what is there is something else
    const Pixels p = g_seen = Look(i);
    for (const COLORREF c : p.c) if (abs(GetRValue(c) - GetRValue(p.c[0])) > 2 || abs(GetRValue(c) - GetGValue(c)) > 3 || abs(GetBValue(c) - GetGValue(c)) > 3) return -1;
    return GetRValue(p.c[0]);
}
static bool Moving(int i, int ms = 1500) {
    const int a = Level(i); Pump(ms); const int b = Level(i);
    return a >= 0 && b >= 0 && a != b;
}
static bool Until(bool (*ready)(int), int i, double limit, const char* what) {
    const double t = Now();
    while (!ready(i) && Now() - t < limit) Pump(5);
    char text[120]; sprintf(text, "%s (%.0f ms)", what, Now() - t);
    const bool ok = ready(i);
    Check(ok, text);
    return ok;
}

// ---------------------------------------------------------------- Windows and processes
static void Cover(int i, bool on, int percent = 100) {
    if (!on) { DestroyWindow(g_cover[i]); g_cover[i] = nullptr; return; }
    const RECT& r = g_rc[i];
    g_cover[i] = CreateWindowExW(WS_EX_NOACTIVATE, L"cover", L"", WS_POPUP | WS_MINIMIZEBOX, r.left, r.top,
                                 r.right - r.left, (r.bottom - r.top) * percent / 100, nullptr, nullptr, nullptr, nullptr);
    SetWindowPos(g_cover[i], HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}
static DWORD Pid(const wchar_t* name) {
    PROCESSENTRY32W e = {}; e.dwSize = sizeof e;
    const HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    DWORD pid = 0;
    for (BOOL ok = Process32FirstW(s, &e); ok; ok = Process32NextW(s, &e)) if (!lstrcmpiW(e.szExeFile, name)) pid = e.th32ProcessID;
    CloseHandle(s);
    return pid;
}
static DWORD Player() { return Pid(APP L".Player.exe"); }
static void Kill(DWORD pid) { const HANDLE p = OpenProcess(PROCESS_TERMINATE, FALSE, pid); TerminateProcess(p, 1); CloseHandle(p); }
static double CpuMs(DWORD pid) {         // from its cycles: process times go in steps of 16 ms
    static const DWORD mhz = [] { DWORD v = 0, cb = sizeof v; RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                                  L"~MHz", RRF_RT_REG_DWORD, nullptr, &v, &cb); return v; }();
    const HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    ULONG64 cycles = 0;
    QueryProcessCycleTime(p, &cycles); CloseHandle(p);
    return cycles / (mhz * 1e3);
}
static HANDLE Run(const wchar_t* args) {
    wchar_t cmd[2 * MAX_PATH];
    wsprintfW(cmd, L"\"%s\" %s", g_exe, args);
    SECURITY_ATTRIBUTES inherit = {sizeof inherit, nullptr, TRUE};
    const HANDLE log = CreateFileW(L"bin\\scenario.log", FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_ALWAYS, 0, nullptr);
    STARTUPINFOW si = {}; si.cb = sizeof si; si.dwFlags = STARTF_USESTDHANDLES; si.hStdOutput = log;
    PROCESS_INFORMATION pi = {};
    CreateProcessW(nullptr, cmd, nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi);
    CloseHandle(pi.hThread); CloseHandle(log);
    return pi.hProcess;
}
static void Exit() { const HANDLE e = Run(L"--exit"); WaitForSingleObject(e, 8000); DWORD c; GetExitCodeProcess(e, &c); CloseHandle(e); Check(!c, "--exit closes it"); }
static void SetVideo(int i, const wchar_t* file) { RegSetKeyValueW(HKEY_CURRENT_USER, kMonitorsKey, g_id[i], REG_SZ, file, (lstrlenW(file) + 1) * 2); }

static struct { HWND h; WINDOWPLACEMENT p; } g_windows[200];
static int g_windowCount;
static const wchar_t kBackup[] = L"Software\\" APP L".TestBackup";
static void MoveKey(const wchar_t* from, const wchar_t* to) {
    HKEY a, b;
    RegDeleteTreeW(HKEY_CURRENT_USER, to);
    if (RegOpenKeyExW(HKEY_CURRENT_USER, from, 0, KEY_READ, &a)) return;
    RegCreateKeyExW(HKEY_CURRENT_USER, to, 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &b, nullptr);
    const LSTATUS copied = RegCopyTreeW(a, nullptr, b);
    RegCloseKey(a); RegCloseKey(b);
    if (copied) { puts("cannot save the settings"); exit(1); }
    RegDeleteTreeW(HKEY_CURRENT_USER, from);
}
static void Finish() {                    // everything as it was
    g_input = 0;
    const HANDLE e = Run(L"--exit"); WaitForSingleObject(e, 8000);
    MoveKey(kBackup, kAppKey);
    for (HWND c : g_cover) if (c) DestroyWindow(c);
    for (int i = g_windowCount - 1; i >= 0; i--) if (IsIconic(g_windows[i].h)) {
        g_windows[i].p.flags |= WPF_ASYNCWINDOWPLACEMENT;
        SetWindowPlacement(g_windows[i].h, &g_windows[i].p); Sleep(150);
    }
    if (g_windowCount) SetForegroundWindow(g_windows[0].h);
    DeleteFileW(g_video); DeleteFileW(g_bad);
    printf("failures=%d END\n", g_failed);
    ExitProcess(g_failed);
}

// ---------------------------------------------------------------- The test
static void Freeze(int i, double covered, const char* what, bool all = false) {                    // cover, uncover, and nobody should notice
    printf("%s\n", what);
    const int before = Level(i);
    for (int k = 0; k < g_n; k++) if (all || k == i) Cover(k, true);
    Pump(covered);
    if (all) Check(!Player(), "the player is gone");
    for (int k = 0; k < g_n; k++) if (all || k == i) Cover(k, false);
    const double t = Now();
    int first = -2, last = 0, jumps = 0; double moved = 0;
    while (Now() - t < 1500) {
        const int l = Level(i);
        if (first == -2) { if (l == 255 && Now() - t < 60) continue; first = last = l; }      // the cover itself, still there
        const bool loop = last > 215 && l >= 0 && l < 45;     // from the last frame to the first
        if (!loop && (l < 0 || l < last - 1 || l > last + 12)) {
            jumps++;
            printf("         %4.0f ms: %d after %d;", Now() - t, l, last);
            for (const COLORREF c : g_seen.c) printf(" %06lx", c);
            puts("");
        }
        if (!moved && l > first + 1) moved = Now() - t;
        if (l >= 0) last = l;
        Pump(4);
    }
    char text[160];
    sprintf(text, "it froze: level %d before, %d after %.1f s out of view", before, first, covered / 1000);
    Check(first >= 0 && first >= before - 1 && first <= before + 8, text);        // 250 ms are 2 or 3 levels
    Check(!jumps, "no flash and no jump");
    sprintf(text, "moving again in %.0f ms", moved);
    Check(moved > 0 && moved < 900, text);
}

// Explorer puts a new window in front of ours every time. Only with a slide show in order: after one turn it is as it was.
static void ChangeWallpaper() {
    IDesktopWallpaper* w; IShellItemArray* slides; DESKTOP_SLIDESHOW_OPTIONS options; UINT every; DESKTOP_SLIDESHOW_STATE state; DWORD n = 0;
    CoInitialize(nullptr);
    if (FAILED(CoCreateInstance(CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&w))) || FAILED(w->GetStatus(&state)) || !(state & DSS_SLIDESHOW)
        || FAILED(w->GetSlideshow(&slides)) || FAILED(slides->GetCount(&n)) || FAILED(w->GetSlideshowOptions(&options, &every)) || options || n > 10) {
        puts("Windows changes its wallpaper: SKIPPED, it needs a slide show in order of up to 10 pictures");
        return;
    }
    puts("Windows changes its wallpaper");
    const auto shown = [&](wchar_t (&path)[MAX_PATH]) {
        LPWSTR p = nullptr;
        path[0] = 0;
        if (SUCCEEDED(w->GetWallpaper(g_id[0], &p)) && p) { lstrcpynW(path, p, MAX_PATH); CoTaskMemFree(p); }
    };
    wchar_t first[MAX_PATH], now[MAX_PATH];
    shown(first);
    int seen = 0;
    for (DWORD k = 0; k < n || (shown(now), k < 2 * n && lstrcmpW(now, first)); k++) {       // Windows may skip one, or add its own
        if (k >= n) puts("         another one, to leave it as it was");
        w->AdvanceSlideshow(nullptr, DSD_FORWARD);
        for (const double t = Now(); Now() - t < 2500; Pump(4)) for (int i = 0; i < g_n; i++) seen += Level(i) < 0;
    }
    Check(!seen, "it never shows through");
    for (int i = 0; i < g_n; i++) Check(Moving(i), "the video goes on");
}

int wmain(int argc, wchar_t** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 2 || FindWindowW(APP, nullptr)) { puts("usage: scenario.exe path\\to\\WallpaperCuttlefish.exe, with the app closed"); return 1; }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    GetFullPathNameW(argv[1], MAX_PATH, g_exe, nullptr);
    GetFullPathNameW(L"bin\\scenario v\u00eddeo.mp4", MAX_PATH, g_video, nullptr);           // a space and an accent on purpose
    GetFullPathNameW(L"bin\\scenario-bad.mp4", MAX_PATH, g_bad, nullptr);
    DeleteFileW(L"bin\\scenario.log");
    MakeVideo();
    const HANDLE bad = CreateFileW(g_bad, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD w; WriteFile(bad, "this is not a video", 19, &w, nullptr); CloseHandle(bad);
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT r, LPARAM) -> BOOL { if (g_n < 8 && MonitorId(m, g_id[g_n])) g_rc[g_n++] = *r; return TRUE; }, 0);
    WNDCLASSW wc = {}; wc.lpfnWndProc = DefWindowProcW; wc.lpszClassName = L"cover"; wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH));
    RegisterClassW(&wc);

    while (GetTickCount() - LastInput() < 15000) Sleep(500);
    EnumWindows([](HWND h, LPARAM) -> BOOL {
        DWORD cloaked = 0; DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
        if (g_windowCount < 200 && IsWindowVisible(h) && !IsIconic(h) && !cloaked && GetWindowLongW(h, GWL_STYLE) & WS_MINIMIZEBOX
            && !(GetWindowLongW(h, GWL_EXSTYLE) & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE))) {
            auto& s = g_windows[g_windowCount++]; s.h = h; s.p.length = sizeof s.p; GetWindowPlacement(h, &s.p);
        }
        return TRUE; }, 0);
    for (int i = 0; i < g_windowCount; i++) ShowWindowAsync(g_windows[i].h, SW_SHOWMINNOACTIVE);
    HKEY left;                            // a test that did not finish: those are the real settings
    if (!RegOpenKeyExW(HKEY_CURRENT_USER, kBackup, 0, KEY_READ, &left)) { RegCloseKey(left); MoveKey(kBackup, kAppKey); }
    MoveKey(kAppKey, kBackup);
    Sleep(1500);
    g_input = LastInput();
    Pixels original[8];
    for (int i = 0; i < g_n; i++) { original[i] = Look(i); SetVideo(i, g_video); }
    const auto untouched = [&] { bool ok = true; for (int i = 0; i < g_n; i++) ok &= Same(original[i], Look(i)); return ok; };

    printf("start, %d monitors\n", g_n);
    g_app = Run(L"--debug");
    for (int i = 0; i < g_n; i++) Until([](int k) { return Level(k) >= 0; }, i, 3000, "the video is behind the icons");
    for (int i = 0; i < g_n; i++) Check(Moving(i), "and it moves");

    const int last = g_n - 1;
    Freeze(last, 2500, "covered for a moment: the player waits");
    Check(Player(), "the player is there");
    Freeze(last, 7000, "covered for longer: that video is closed");
    if (g_n > 1) Check(Player() && Moving(0), "the other monitor goes on");

    puts("everything covered");
    for (int i = 0; i < g_n; i++) Cover(i, true);
    Pump(600);
    const DWORD player = Player();
    double cpu = CpuMs(player); Pump(3500); cpu = CpuMs(player) - cpu;
    printf("         %.2f ms of CPU in 3.5 s\n", cpu); Check(cpu < 5, "the player does nothing while it waits");
    Pump(2500); Check(!Player(), "and then it is gone");
    cpu = CpuMs(GetProcessId(g_app)); Pump(3000); cpu = CpuMs(GetProcessId(g_app)) - cpu;
    printf("         %.2f ms of CPU in 3 s\n", cpu); Check(cpu < 1, "the resident does nothing either");
    for (int i = 0; i < last; i++) Cover(i, false);
    Cover(last, false); Pump(1500);
    Freeze(0, 7000, "all covered until the player ends, first monitor", true);
    Freeze(last, 7000, "all covered until the player ends, last monitor", true);

    puts("hardly in view");
    Cover(last, true, 95); Pump(7000);
    const auto strip = [&] { const HDC dc = GetDC(nullptr); const COLORREF c = GetPixel(dc, g_rc[last].left + 600, g_rc[last].bottom - 8); ReleaseDC(nullptr, dc); return c; };
    const COLORREF frozen = strip(); Pump(1500);
    Check(strip() == frozen && GetRValue(frozen) == GetGValue(frozen) && GetRValue(frozen) < 250, "5 % in view: frozen picture");
    Cover(last, false); Check(Moving(last), "moves again");

    ChangeWallpaper();
    puts("paused by hand");
    const auto reload = [] { SendMessageW(FindWindowW(APP, nullptr), WM_RELOAD, 0, 0); };
    RegWrite(kAppKey, L"Paused", 1); reload(); Pump(6500);
    const int still = Level(last); Pump(1000);
    Check(still >= 0 && Level(last) == still && !Player(), "the last picture stays, and the player is gone");
    RegWrite(kAppKey, L"Paused", 0); reload(); Pump(1200); Check(Moving(last), "goes on");
    puts("rule for this program");
    RegWrite(kRulesKey, L"scenario.exe", 1); reload(); Pump(600); Check(Moving(last), "without a window it changes nothing");
    for (const bool locked : {false, true}) {                // like a game with an anti-cheat: nobody may open the process
        ACL nobody; InitializeAcl(&nobody, sizeof nobody, ACL_REVISION);
        SECURITY_DESCRIPTOR d; InitializeSecurityDescriptor(&d, SECURITY_DESCRIPTOR_REVISION); SetSecurityDescriptorDacl(&d, TRUE, locked ? &nobody : nullptr, FALSE);
        SetKernelObjectSecurity(GetCurrentProcess(), DACL_SECURITY_INFORMATION, &d);
        const HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentProcessId()); Check(!p == locked, locked ? "now nobody can look at this program" : "this program can be looked at");
        const HWND window = CreateWindowExW(WS_EX_NOACTIVATE, L"cover", L"scenario", WS_POPUP, g_rc[last].left, g_rc[last].top + 200, 50, 50, nullptr, nullptr, nullptr, nullptr);
        ShowWindow(window, SW_SHOWNOACTIVATE); Pump(1200);
        Check(Level(last) >= 0 && !Moving(last), "with a window it freezes");
        DestroyWindow(window); Pump(800); Check(Moving(last), "and without it, it goes on");
    }
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kRulesKey, L"scenario.exe"); reload();
    puts("covered while the player starts");
    for (int i = 0; i < g_n; i++) Cover(i, true);
    Pump(6500);
    for (int i = 0; i < g_n; i++) Cover(i, false);
    Pump(60); Check(Player(), "it is starting");
    for (int i = 0; i < g_n; i++) Cover(i, true);
    Pump(7000); Check(!Player(), "and it does not stay");
    for (int i = 0; i < g_n; i++) Cover(i, false);
    Pump(1000);
    puts("rapid changes");
    for (int k = 0; k < 40; k++) { Cover(last, true); Pump(30 + k * 17 % 400); Cover(last, false); Pump(20 + k * 31 % 200); }
    for (int k = 0; k < 4; k++) { for (int i = 0; i < g_n; i++) Cover(i, true); Pump(5150 + k * 60); for (int i = 0; i < g_n; i++) Cover(i, false); Pump(150); }
    Pump(1500);
    for (int i = 0; i < g_n; i++) Check(Moving(i), "still working");

    puts("the player crashes");
    Kill(Player()); Pump(300); Check(!Player(), "it is dead");
    Pump(2500); for (int i = 0; i < g_n; i++) Check(Moving(i), "back on its own");
    puts("the resident crashes");
    TerminateProcess(g_app, 1); CloseHandle(g_app); Pump(1500);
    Check(!Player(), "the player does not outlive it"); Check(untouched(), "the desktop is as it was");
    puts("exit");
    g_app = Run(L"--debug"); Pump(2500); Check(Moving(0), "opened again");
    Exit(); CloseHandle(g_app); Pump(500);
    Check(!Player() && !FindWindowW(APP, nullptr), "nothing is left running"); Check(untouched(), "the desktop is as it was");

    puts("a file that is not a video, and one that does not exist");
    SetVideo(last, g_bad); g_app = Run(L"--debug"); Pump(3000);
    Check(Same(original[last], Look(last)), "that monitor keeps Windows' wallpaper");
    if (g_n > 1) Check(Moving(0), "the other one plays");
    Exit(); CloseHandle(g_app);
    SetVideo(last, L"C:\\nothing here.mp4"); g_app = Run(L"--debug"); Pump(3000);
    Check(Same(original[last], Look(last)), "that monitor keeps Windows' wallpaper");
    if (g_n > 1) Check(Moving(0), "the other one plays");
    SetVideo(last, g_bad); Exit(); CloseHandle(g_app); g_app = Run(L"--debug"); Pump(2000);
    CopyFileW(g_video, g_bad, FALSE); Cover(last, true); Pump(600); Cover(last, false); Pump(1500);
    Check(Moving(last), "a file that can be played later is tried again");
    Finish();
    return 0;
}
