// Names and messages shared by the resident and the player.
#pragma once
#include <windows.h>
#include <stdio.h>
#include "version.h"

#define APP L"WallpaperCuttlefish"
constexpr wchar_t kAppKey[]      = L"Software\\" APP;
constexpr wchar_t kMonitorsKey[] = L"Software\\" APP L"\\Monitors";   // value name = MonitorId, data = path of the video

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
