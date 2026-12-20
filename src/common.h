// Names, settings and messages shared by the resident, the player and the settings window.
#pragma once
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include "version.h"

#define APP L"WallpaperCuttlefish"
constexpr wchar_t kAppKey[]      = L"Software\\" APP;
constexpr wchar_t kMonitorsKey[] = L"Software\\" APP L"\\Monitors";   // value name = MonitorId, data = path of the video
constexpr wchar_t kFitKey[]      = L"Software\\" APP L"\\Fit";        // value name = MonitorId, data = Fit
constexpr wchar_t kRulesKey[]    = L"Software\\" APP L"\\Rules";      // value name = executable: no movement while it has a window
enum Fit : DWORD { FIT_FILL, FIT_WHOLE }; // cut what does not fit, or show it all with black bands

constexpr wchar_t kSettingsClass[] = APP L".Settings";
constexpr UINT WM_RELOAD = WM_APP + 2;    // settings window -> resident: read the registry again

constexpr int kMaxMonitors = 8;

// Player -> resident. The still window says which monitor it is: a late message from a previous player matches none.
enum : UINT {
    WM_PLAYER_READY = WM_APP + 10,        // wp = window that takes the commands
    WM_PLAYER_FIRST,                      // wp = still window: its first frame is on screen
    WM_PLAYER_STOPPED,                    // wp = still window, lp = position in ms: the last frame is painted on it
    WM_PLAYER_FAILED,                     // wp = still window, lp = HRESULT: that video cannot be played
    // Resident -> player
    WM_PLAYER_CMD,                        // wp = monitor, in the order of the player's command line, lp = Command
};
enum Command { CMD_RUN, CMD_HOLD, CMD_STOP };     // hold: no frames, ready to go on. Stop: memory released too

inline DWORD RegRead(const wchar_t* key, const wchar_t* val, DWORD def) {
    DWORD v = def, cb = sizeof v;
    return RegGetValueW(HKEY_CURRENT_USER, key, val, RRF_RT_REG_DWORD, nullptr, &v, &cb) ? def : v;
}

inline void RegWrite(const wchar_t* key, const wchar_t* val, DWORD v) {
    RegSetKeyValueW(HKEY_CURRENT_USER, key, val, REG_DWORD, &v, sizeof v);
}

struct Settings {
    DWORD threshold, tray, paused;        // threshold: percentage of the desktop in view below which it freezes

    void Load() {
        threshold = RegRead(kAppKey, L"Threshold", 10);
        if (threshold > 50) threshold = 50;
        tray      = RegRead(kAppKey, L"TrayIcon", 1);
        paused    = RegRead(kAppKey, L"Paused", 0);
    }
};

// Full path of a file next to this program, or false if it does not fit.
inline bool Sibling(wchar_t (&path)[MAX_PATH], const wchar_t* file) {
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    while (n && path[n - 1] != L'\\') n--;
    if (!n || n + lstrlenW(file) >= MAX_PATH) return false;
    lstrcpyW(path + n, file);
    return true;
}

// The same for a process that does not let others look at it, as games with an anti-cheat may do. Slower.
inline bool ListedName(DWORD pid, wchar_t (&name)[MAX_PATH]) {
    PROCESSENTRY32W e = {}; e.dwSize = sizeof e;
    const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    bool found = false;
    for (BOOL ok = Process32FirstW(all, &e); ok && !found; ok = Process32NextW(all, &e))
        if (e.th32ProcessID == pid) { lstrcpyW(name, e.szExeFile); found = true; }
    CloseHandle(all);
    return found;
}

// File name of the program that owns a window. Store apps live inside ApplicationFrameHost.exe.
inline bool ExeName(HWND hwnd, wchar_t (&name)[MAX_PATH]) {
    for (int frame = 0; frame < 2; frame++) {
        DWORD pid = 0, n = MAX_PATH;
        GetWindowThreadProcessId(hwnd, &pid);
        const HANDLE p = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
        if (!p) return pid && ListedName(pid, name);
        wchar_t path[MAX_PATH];
        const bool ok = QueryFullProcessImageNameW(p, 0, path, &n);
        CloseHandle(p);
        if (!ok) return false;
        while (n && path[n - 1] != L'\\') n--;
        lstrcpyW(name, path + n);
        if (lstrcmpiW(name, L"ApplicationFrameHost.exe")) return true;
        const HWND app = FindWindowExW(hwnd, nullptr, L"Windows.UI.Core.CoreWindow", nullptr);
        if (!app) return true;
        hwnd = app;
    }
    return true;
}

// Stable name of a monitor: it survives restarts and changes of resolution or order.
inline bool MonitorId(HMONITOR m, wchar_t (&id)[128]) {
    MONITORINFOEXW mi = {}; mi.cbSize = sizeof mi;
    DISPLAY_DEVICEW d = {}; d.cb = sizeof d;
    if (!GetMonitorInfoW(m, &mi) || !EnumDisplayDevicesW(mi.szDevice, 0, &d, EDD_GET_DEVICE_INTERFACE_NAME)) return false;
    lstrcpynW(id, d.DeviceID, 128);
    return id[0];
}

// --debug: both programs write to the same output.
inline HANDLE g_log;
#define Log(...) do { if (g_log) LogLine(__VA_ARGS__); } while (0)
__attribute__((format(printf, 1, 2))) inline void LogLine(const char* fmt, ...) {
    char buf[700];
    SYSTEMTIME t; GetLocalTime(&t);
    int n = wsprintfA(buf, "%02u:%02u:%02u.%03u %5lu ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, GetCurrentProcessId());
    va_list ap; va_start(ap, fmt);
    n += vsnprintf(buf + n, sizeof buf - n - 2, fmt, ap);
    va_end(ap);
    if (n > static_cast<int>(sizeof buf) - 2) n = sizeof buf - 2;
    buf[n++] = '\r'; buf[n++] = '\n';
    DWORD w; WriteFile(g_log, buf, n, &w, nullptr);
}
