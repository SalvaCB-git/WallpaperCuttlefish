// Tests the settings window, driven like a user would, with a video that it makes and deletes. It waits until nobody is using
// the computer and gives your settings back at the end. Run it, hands off, with the app closed:
//   g++ -std=c++17 -Os -static -municode -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 test/settings.cpp -o bin/settings.exe ^
//       -ladvapi32 -lmfplat -lmfreadwrite -lmfuuid -lole32 -luuid
//   bin\settings.exe bin\WallpaperCuttlefish.Settings.exe
#include "../src/common.h"
#include "../src/resource.h"
#include <commctrl.h>
#include <commdlg.h>
#include <dlgs.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <stdlib.h>
#include <initializer_list>

static int      g_failed, g_n, g_main, g_other = -1;
static HWND     g_dlg;
static wchar_t  g_id[8][128], g_video[MAX_PATH], g_bad[MAX_PATH], g_library[MAX_PATH];
static RECT     g_rc[8];
static const wchar_t kName[] = L"cuttlefish test v\u00eddeo.1", kRun[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

static void Check(bool ok, const char* what) { g_failed += !ok; printf("  %-6s %s\n", ok ? "ok" : "FAILED", what); }
template <class F> static bool Until(F ready, DWORD limit = 5000) {
    for (const DWORD t = GetTickCount(); GetTickCount() - t < limit; Sleep(20)) if (ready()) return true;
    return ready();
}
static HWND Item(int id) { return GetDlgItem(g_dlg, id); }
static LRESULT Send(int id, UINT msg, WPARAM wp = 0, LPARAM lp = 0) { return SendMessageW(Item(id), msg, wp, lp); }
static void Command(int id, int code = 0) { PostMessageW(g_dlg, WM_COMMAND, MAKEWPARAM(id, code), reinterpret_cast<LPARAM>(Item(id))); }
static void Tick(int id, bool on) { Send(id, BM_SETCHECK, on); SendMessageW(g_dlg, WM_COMMAND, id, reinterpret_cast<LPARAM>(Item(id))); }
static void Choose(int id, int n) { Send(id, CB_SETCURSEL, n); SendMessageW(g_dlg, WM_COMMAND, MAKEWPARAM(id, CBN_SELCHANGE), reinterpret_cast<LPARAM>(Item(id))); }
static bool Idle() { return IsWindowEnabled(Item(IDC_LIBRARY)); }                // no import running
static HWND Popup() {                     // the file dialog or a message of the settings window
    HWND h = nullptr;
    while ((h = FindWindowExW(nullptr, h, L"#32770", nullptr))) if (GetWindow(h, GW_OWNER) == g_dlg && IsWindowVisible(h)) return h;
    return nullptr;
}
static void Wallpaper(int monitor, wchar_t (&path)[MAX_PATH]) {
    DWORD cb = sizeof path;
    if (RegGetValueW(HKEY_CURRENT_USER, kMonitorsKey, g_id[monitor], RRF_RT_REG_SZ, nullptr, path, &cb)) path[0] = 0;
}
static bool Exists(const wchar_t* format, const wchar_t* a = L"", const wchar_t* b = L"") {
    wchar_t inside[MAX_PATH], path[2 * MAX_PATH];
    wsprintfW(inside, format, a, b);
    wsprintfW(path, L"%s\\%s", g_library, inside);
    return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}
static bool PickFile(const wchar_t* file) {
    Command(IDC_ADD);
    if (!Until([] { return Popup() && GetDlgItem(Popup(), cmb13); })) return false;
    const HWND open = Popup();
    Sleep(500);
    SendDlgItemMessageW(open, cmb13, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(file));
    PostMessageW(open, WM_COMMAND, IDOK, 0);
    return Until([] { return !Popup() || !GetDlgItem(Popup(), cmb13); });
}
static void MakeVideo() {
    IMFSinkWriter* w; IMFMediaType *o, *i; DWORD s;
    const UINT width = 2560, height = 1440, size = width * height * 3 / 2;
    MFStartup(MF_VERSION, MFSTARTUP_LITE);
    if (FAILED(MFCreateSinkWriterFromURL(g_video, nullptr, nullptr, &w))) { puts("cannot write the video"); exit(1); }
    for (IMFMediaType** t : {&o, &i}) {
        MFCreateMediaType(t);
        (*t)->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); (*t)->SetGUID(MF_MT_SUBTYPE, t == &o ? MFVideoFormat_H264 : MFVideoFormat_NV12);
        (*t)->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive); MFSetAttributeSize(*t, MF_MT_FRAME_SIZE, width, height);
        MFSetAttributeRatio(*t, MF_MT_FRAME_RATE, 30, 1); MFSetAttributeRatio(*t, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    }
    o->SetUINT32(MF_MT_AVG_BITRATE, 8000000);
    w->AddStream(o, &s); w->SetInputMediaType(s, i, nullptr); w->BeginWriting();
    for (int k = 0; k < 300; k++) {
        IMFMediaBuffer* b; IMFSample* f; BYTE* p;
        MFCreateMemoryBuffer(size, &b); b->Lock(&p, nullptr, nullptr);
        memset(p, 40 + k / 2, width * height); memset(p + width * height, 100 + k / 6, width * height / 2);
        b->Unlock(); b->SetCurrentLength(size); MFCreateSample(&f); f->AddBuffer(b);
        f->SetSampleTime(k * 10000000LL / 30); f->SetSampleDuration(333333); w->WriteSample(s, f); f->Release(); b->Release();
    }
    if (FAILED(w->Finalize())) { puts("cannot finish the video"); exit(1); }
    w->Release();
}
static bool MoveKey(const wchar_t* from, const wchar_t* to) {                    // false if there is nothing to move
    HKEY a, b;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, from, 0, KEY_READ, &a)) return false;
    RegDeleteTreeW(HKEY_CURRENT_USER, to);
    RegCreateKeyExW(HKEY_CURRENT_USER, to, 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &b, nullptr);
    const LSTATUS e = RegCopyTreeW(a, nullptr, b);
    RegCloseKey(a); RegCloseKey(b);
    if (e) { puts("cannot save the settings"); exit(1); }
    RegDeleteTreeW(HKEY_CURRENT_USER, from);
    return true;
}

int wmain(int argc, wchar_t** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 2 || FindWindowW(APP, nullptr) || FindWindowW(kSettingsClass, nullptr)) { puts("usage: settings.exe path\\to\\WallpaperCuttlefish.Settings.exe, with the app closed"); return 1; }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    wchar_t temp[MAX_PATH], size[32], path[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    wsprintfW(g_video, L"%s%s.mp4", temp, kName);
    wsprintfW(g_bad, L"%scuttlefish bad.mp4", temp);
    GetEnvironmentVariableW(L"LOCALAPPDATA", path, MAX_PATH);
    wsprintfW(g_library, L"%s\\" APP L"\\Library", path);
    MakeVideo();
    FILE* bad = _wfopen(g_bad, L"wb"); fputs("this is not a video", bad); fclose(bad);
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT r, LPARAM) -> BOOL {
        MONITORINFO mi = {}; mi.cbSize = sizeof mi; GetMonitorInfoW(m, &mi);
        if (g_n == 8 || !MonitorId(m, g_id[g_n])) return TRUE;
        g_rc[g_n] = *r;
        if (mi.dwFlags & MONITORINFOF_PRIMARY) g_main = g_n; else g_other = g_n;
        g_n++; return TRUE; }, 0);
    for (LASTINPUTINFO l = {sizeof l, 0}; GetLastInputInfo(&l), GetTickCount() - l.dwTime < 15000;) Sleep(500);
    const wchar_t backup[] = L"Software\\" APP L".TestBackup";
    MoveKey(backup, kAppKey);             // a test that did not finish: those are the real settings
    MoveKey(kAppKey, backup);

    STARTUPINFOW si = {}; si.cb = sizeof si; si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_SHOWNOACTIVATE;
    PROCESS_INFORMATION pi;
    wchar_t exe[MAX_PATH], cmd[MAX_PATH + 4];
    GetFullPathNameW(argv[1], MAX_PATH, exe, nullptr);
    wsprintfW(cmd, L"\"%s\"", exe);
    CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi);
    Until([] { return (g_dlg = FindWindowW(kSettingsClass, nullptr)) && IsWindowVisible(g_dlg); });
    Check(g_dlg, "the window opens"); Sleep(500);
    if (!g_dlg) return 1;
    Check(Send(IDC_MONITOR, CB_GETCOUNT) == g_n && Send(IDC_MONITOR, CB_GETCURSEL) == g_main, "every monitor is there, with the main one chosen");
    const LRESULT items = Send(IDC_LIBRARY, LVM_GETITEMCOUNT);

    puts("add a video");
    Check(PickFile(g_video), "file chosen"); Sleep(100);
    Check(Until(Idle, 60000), "imported");
    Check(Exists(L"%s.mp4", kName) && !Exists(L"~.mp4"), "it is in the library, and nothing else");
    Check(Send(IDC_LIBRARY, LVM_GETITEMCOUNT) == items + 1, "and in the list");
    Wallpaper(g_main, path); Check(wcsstr(path, kName), "this monitor uses it");
    Check(IsWindowEnabled(Item(IDC_DELETE)), "it can be deleted");
    if (g_other >= 0) {
        puts("the same on the other monitor");
        Choose(IDC_MONITOR, g_other);
        Check(Send(IDC_LIBRARY, LVM_GETNEXTITEM, -1, LVNI_SELECTED) == 0, "it has none yet");
        while (Send(IDC_LIBRARY, LVM_GETNEXTITEM, -1, LVNI_SELECTED) < 1) { Send(IDC_LIBRARY, WM_KEYDOWN, VK_RIGHT); Sleep(100); }
        Sleep(100); Check(Until(Idle, 60000), "ready");
        const LONG w = g_rc[g_other].right - g_rc[g_other].left, h = g_rc[g_other].bottom - g_rc[g_other].top;
        wsprintfW(size, L"%ldx%ld", w, h);
        Wallpaper(g_other, path);
        Check(wcsstr(path, kName) || items > 1, "it uses it");
        if (w * h * 4 < 2560 * 1440 * 3 && items == 1) Check(wcsstr(path, size) && Exists(L"%s\\%s.mp4", size, kName), "in a copy of its size");
        Choose(IDC_MONITOR, g_main);
        Check(Send(IDC_LIBRARY, LVM_GETNEXTITEM, -1, LVNI_SELECTED) > 0, "the main one keeps its own");
    }
    puts("cancel, and a file that is not a video");
    Check(PickFile(g_video), "file chosen");
    Check(Until([] { return !Idle(); }), "importing"); Command(IDC_ADD);
    Check(Until(Idle), "stopped"); Check(!Exists(L"~.mp4") && !Exists(L"%s 2.mp4", kName), "it leaves nothing");
    Check(PickFile(g_bad), "file chosen");
    Check(Until([] { return Popup() != nullptr; }, 20000), "it says so"); PostMessageW(Popup(), WM_CLOSE, 0, 0);
    Check(Until([] { return !Popup(); }) && !Exists(L"cuttlefish bad.mp4") && !Exists(L"~.mp4"), "it leaves nothing");
    Wallpaper(g_main, path); Check(wcsstr(path, kName), "the wallpaper does not change");

    puts("options");
    Choose(IDC_FIT, FIT_WHOLE); Check(RegRead(kFitKey, g_id[g_main], 9) == FIT_WHOLE, "fit");
    Send(IDC_THRESHOLD, TBM_SETPOS, TRUE, 25); SendMessageW(g_dlg, WM_HSCROLL, TB_ENDTRACK, reinterpret_cast<LPARAM>(Item(IDC_THRESHOLD)));
    Check(RegRead(kAppKey, L"Threshold", 99) == 25, "threshold");
    Tick(IDC_PAUSED, true); Check(RegRead(kAppKey, L"Paused", 9) == 1, "pause"); Tick(IDC_PAUSED, false); Check(RegRead(kAppKey, L"Paused", 9) == 0, "go on");
    Tick(IDC_TRAY, false); Check(RegRead(kAppKey, L"TrayIcon", 9) == 0, "icon");
    const bool before = Send(IDC_AUTOSTART, BM_GETCHECK);
    Tick(IDC_AUTOSTART, true);
    DWORD cb = sizeof path; Check(!RegGetValueW(HKEY_CURRENT_USER, kRun, APP, RRF_RT_REG_SZ, nullptr, path, &cb) && wcsstr(path, L".exe\" --startup"), "start with Windows");
    Tick(IDC_AUTOSTART, false); Check(RegGetValueW(HKEY_CURRENT_USER, kRun, APP, RRF_RT_ANY, nullptr, nullptr, nullptr) == ERROR_FILE_NOT_FOUND, "do not start with Windows");
    if (before) Tick(IDC_AUTOSTART, true);
    Send(IDC_EXE, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(L"\"C:\\Some where\\so deep that a path like this one is longer than any name\\editor\"")); SendMessageW(g_dlg, WM_COMMAND, IDC_ADDRULE, 0);
    Check(RegRead(kRulesKey, L"editor.exe", 9) == 1 && Send(IDC_RULES, LB_GETCOUNT) == 1, "a rule, from a path in quotes");
    SendMessageW(g_dlg, WM_COMMAND, IDC_DELRULE, 0); Check(RegRead(kRulesKey, L"editor.exe", 9) == 9 && Send(IDC_RULES, LB_GETCOUNT) == 0, "rule removed");

    SendMessageW(g_dlg, WM_COMMAND, MAKEWPARAM(IDC_EXE, CBN_DROPDOWN), reinterpret_cast<LPARAM>(Item(IDC_EXE)));
    const LRESULT offered = Send(IDC_EXE, CB_GETCOUNT); printf("         %d programs\n", static_cast<int>(offered)); Check(offered > 5, "programs that are installed, open or not");

    puts("delete");
    Command(IDC_DELETE); Check(Until([] { return Popup() != nullptr; }), "it asks"); PostMessageW(Popup(), WM_COMMAND, IDNO, 0); Until([] { return !Popup(); });
    Check(Exists(L"%s.mp4", kName), "no means no");
    Command(IDC_DELETE); Until([] { return Popup() != nullptr; }); PostMessageW(Popup(), WM_COMMAND, IDYES, 0); Until([] { return !Popup(); }); Sleep(500);
    Check(!Exists(L"%s.mp4", kName) && !Exists(L"%s\\%s.mp4", size, kName), "every copy is gone");
    bool used = false; for (int i = 0; i < g_n; i++) { Wallpaper(i, path); used |= wcsstr(path, kName) != nullptr; }
    Check(!used, "and no monitor uses it"); Check(GetFileAttributesW(g_video) != INVALID_FILE_ATTRIBUTES, "the original is still there");
    Check(Send(IDC_LIBRARY, LVM_GETITEMCOUNT) == items, "the list is as before");

    wsprintfW(path, L"C:\\gone\\%s.mp4", kName); RegSetKeyValueW(HKEY_CURRENT_USER, kMonitorsKey, L"unplugged", REG_SZ, path, sizeof path);
    if (g_other >= 0 && (g_rc[g_other].right - g_rc[g_other].left) * (g_rc[g_other].bottom - g_rc[g_other].top) * 4 < 2560 * 1440 * 3) {
        puts("add it to a smaller monitor");
        Choose(IDC_MONITOR, g_other);
        Check(PickFile(g_video), "file chosen");
        Check(Until([&] { Wallpaper(g_other, path); return wcsstr(path, kName) && wcsstr(path, size) && Idle(); }, 60000), "it ends up with a copy of its size");
        Command(IDC_DELETE); Until([] { return Popup() != nullptr; }); PostMessageW(Popup(), WM_COMMAND, IDYES, 0); Until([] { return !Popup(); }); Sleep(500);
        Check(RegGetValueW(HKEY_CURRENT_USER, kMonitorsKey, L"unplugged", RRF_RT_ANY, nullptr, nullptr, nullptr) == ERROR_FILE_NOT_FOUND, "deleted for a monitor that is not connected too");
    }

    puts("several at once, one of them bad");
    const auto pickThree = [&] {
        wchar_t folder[MAX_PATH], names[3 * MAX_PATH];
        Command(IDC_ADD); if (!Until([] { return Popup() && GetDlgItem(Popup(), cmb13); })) return false;
        const HWND open = Popup(); Sleep(500);
        GetTempPathW(MAX_PATH, folder); wsprintfW(names, L"\"cuttlefish two.mp4\" \"cuttlefish bad.mp4\" \"%s.mp4\"", kName);
        for (const wchar_t* text : {const_cast<const wchar_t*>(folder), const_cast<const wchar_t*>(names)}) {      // first go to the folder
            SendDlgItemMessageW(open, cmb13, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(text)); PostMessageW(open, WM_COMMAND, IDOK, 0); Sleep(700); }
        return Until([] { return !Popup() || !GetDlgItem(Popup(), cmb13); });
    };
    wchar_t second[MAX_PATH]; wsprintfW(second, L"%scuttlefish two.mp4", temp); CopyFileW(g_video, second, FALSE);
    Choose(IDC_MONITOR, g_main);
    Check(pickThree(), "files chosen");
    Check(Until([] { return Popup() != nullptr; }, 60000), "it says which one was not added");
    wchar_t said[600] = L""; EnumChildWindows(Popup(), [](HWND h, LPARAM p) -> BOOL { wchar_t t[600]; GetWindowTextW(h, t, 600); if (lstrlenW(t) > 20) lstrcpyW(reinterpret_cast<wchar_t*>(p), t); return TRUE; }, reinterpret_cast<LPARAM>(said));
    Check(wcsstr(said, L"cuttlefish bad.mp4") && !wcsstr(said, L"two") && !wcsstr(said, kName), "and only that one");
    PostMessageW(Popup(), WM_CLOSE, 0, 0); Until([] { return !Popup(); });
    Check(Idle() && Exists(L"%s.mp4", kName) && Exists(L"cuttlefish two.mp4") && !Exists(L"~.mp4"), "the others are in the library");
    Wallpaper(g_main, path); Check(wcsstr(path, L"cuttlefish two.mp4"), "the first one is on the desktop");
    for (int k = 0; k < 2; k++) {
        while (Send(IDC_LIBRARY, LVM_GETNEXTITEM, -1, LVNI_SELECTED) < 1) { Send(IDC_LIBRARY, WM_KEYDOWN, VK_RIGHT); Sleep(100); }
        Command(IDC_DELETE); Until([] { return Popup() != nullptr; }); PostMessageW(Popup(), WM_COMMAND, IDYES, 0); Until([] { return !Popup(); }); Sleep(500);
    }
    Check(pickThree() && Until([] { return !Idle(); }), "again"); Command(IDC_ADD);
    Check(Until(Idle) && !Popup() && !Exists(L"%s.mp4", kName) && !Exists(L"cuttlefish two.mp4") && !Exists(L"~.mp4"), "cancelling stops them all");
    DeleteFileW(second);

    puts("close in the middle of an import");
    Check(PickFile(g_video), "file chosen"); Until([] { return !Idle(); }); PostMessageW(g_dlg, WM_CLOSE, 0, 0);
    Check(WaitForSingleObject(pi.hProcess, 8000) == WAIT_OBJECT_0, "it closes"); Check(!Exists(L"~.mp4") && !Exists(L"%s.mp4", kName), "it leaves nothing");

    if (!MoveKey(backup, kAppKey)) RegDeleteTreeW(HKEY_CURRENT_USER, kAppKey);
    DeleteFileW(g_video); DeleteFileW(g_bad);
    printf("failures=%d END\n", g_failed);
    return g_failed;
}
