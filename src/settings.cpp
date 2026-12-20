// WallpaperCuttlefish settings window: the library, the importer and the options. It writes the registry and tells the
// resident to read it again. It is a separate program so that none of this stays in memory once the window is closed.
#include "common.h"
#include "import.h"
#include "resource.h"
#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <propkey.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <uxtheme.h>
#include <vssym32.h>
#include <algorithm>
#include <initializer_list>

constexpr wchar_t kRunKey[]      = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kApprovedKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
constexpr wchar_t kThemeKey[]    = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
constexpr COLORREF kDarkBack = RGB(32, 32, 32), kDarkField = RGB(43, 43, 43), kDarkText = RGB(255, 255, 255);
// PKEY_Link_TargetParsingPath, missing in MinGW
constexpr PROPERTYKEY kTarget = {{0xb9b4b3fc, 0x2b51, 0x4a42, {0xb5, 0xd8, 0x32, 0x41, 0x46, 0xaf, 0xcf, 0x25}}, 2};
enum : UINT { WM_FONTS = WM_APP + 20, WM_PROGRESS, WM_DONE };

struct Monitor { wchar_t id[128]; SIZE size; bool primary; };
static Monitor  g_mon[kMaxMonitors];
static int      g_count;
static HWND     g_dlg;
static Settings g_set;
static bool     g_dark, g_filling;        // filling: the list changes its selection by itself
static HBRUSH   g_back, g_field;
static HFONT    g_bold;

static HWND Item(int id) { return GetDlgItem(g_dlg, id); }
static const wchar_t* Text(int id) {      // valid until the next call
    static wchar_t text[300];
    LoadStringW(nullptr, id, text, 300);
    return text;
}
static void Tell() { PostMessageW(FindWindowW(APP, nullptr), WM_RELOAD, 0, 0); }
static void Save(const wchar_t* val, DWORD v) { RegWrite(kAppKey, val, v); Tell(); }
static const Monitor& Current() { return g_mon[std::max<LRESULT>(0, SendMessageW(Item(IDC_MONITOR), CB_GETCURSEL, 0, 0))]; }

// ---------------------------------------------------------------- Library
// Library\Name.mp4 is as large as the largest monitor needs; Library\1920x1080\Name.mp4 is the same for a smaller one.
static bool LibraryPath(wchar_t (&path)[MAX_PATH], const wchar_t* folder, const wchar_t* name) {
    wchar_t base[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (!n || n + lstrlenW(L"\\" APP L"\\Library\\\\") + lstrlenW(folder) + lstrlenW(name) >= MAX_PATH) return false;
    wsprintfW(path, L"%s\\" APP L"\\Library\\%s%s%s", base, folder, *folder ? L"\\" : L"", name);
    return true;
}
static const wchar_t* FileName(const wchar_t* path) {
    for (const wchar_t* c = path; *c; c++) if (*c == L'\\' || *c == L'/') path = c + 1;
    return path;
}
static void ForEach(const wchar_t* pattern, DWORD kind, void (*act)(const wchar_t* name, void*), void* data) {
    wchar_t path[MAX_PATH];
    WIN32_FIND_DATAW f;
    if (!LibraryPath(path, L"", pattern)) return;
    const HANDLE h = FindFirstFileW(path, &f);
    if (h == INVALID_HANDLE_VALUE) return;
    do if ((f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == kind && f.cFileName[0] != L'.' && f.cFileName[0] != L'~') act(f.cFileName, data);
    while (FindNextFileW(h, &f));
    FindClose(h);
}
static SIZE VideoSize(const wchar_t* path) {
    SIZE s = {};
    IShellItem2* item;
    ULONG w, h;
    if (FAILED(SHCreateItemFromParsingName(path, nullptr, IID_PPV_ARGS(&item)))) return s;
    if (SUCCEEDED(item->GetUInt32(PKEY_Video_FrameWidth, &w)) && SUCCEEDED(item->GetUInt32(PKEY_Video_FrameHeight, &h)))
        s = {static_cast<LONG>(w), static_cast<LONG>(h)};
    item->Release();
    return s;
}

static SIZE g_thumb;
static int AddPicture(HIMAGELIST list, const wchar_t* path) {                    // Windows makes the thumbnail, also of videos
    const HDC screen = GetDC(nullptr), to = CreateCompatibleDC(screen), from = CreateCompatibleDC(screen);
    const HBITMAP tile = CreateCompatibleBitmap(screen, g_thumb.cx, g_thumb.cy);
    const HGDIOBJ oldTo = SelectObject(to, tile);
    const RECT all = {0, 0, g_thumb.cx, g_thumb.cy};
    FillRect(to, &all, g_dark ? g_back : GetSysColorBrush(COLOR_BTNFACE));
    IShellItemImageFactory* image;
    if (SUCCEEDED(SHCreateItemFromParsingName(path, nullptr, IID_PPV_ARGS(&image)))) {
        HBITMAP picture;
        if (SUCCEEDED(image->GetImage(g_thumb, SIIGBF_RESIZETOFIT, &picture))) {
            BITMAP b;
            GetObjectW(picture, sizeof b, &b);
            const HGDIOBJ oldFrom = SelectObject(from, picture);
            BitBlt(to, (g_thumb.cx - b.bmWidth) / 2, (g_thumb.cy - b.bmHeight) / 2, b.bmWidth, b.bmHeight, from, 0, 0, SRCCOPY);
            SelectObject(from, oldFrom);
            DeleteObject(picture);
        }
        image->Release();
    }
    SelectObject(to, oldTo);
    const int at = ImageList_Add(list, tile, nullptr);
    DeleteObject(tile); DeleteDC(to); DeleteDC(from); ReleaseDC(nullptr, screen);
    return at;
}
static void WindowsPicture(wchar_t (&path)[MAX_PATH]) {      // what Windows shows on this monitor
    path[0] = 0;
    IDesktopWallpaper* w;
    if (FAILED(CoCreateInstance(CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&w)))) return;
    LPWSTR file;
    if (SUCCEEDED(w->GetWallpaper(Current().id, &file))) { lstrcpynW(path, file, MAX_PATH); CoTaskMemFree(file); }
    w->Release();
}
static void UsedBy(const wchar_t* monitor, wchar_t (&path)[MAX_PATH]) {          // empty if it has none
    DWORD cb = sizeof path;
    if (RegGetValueW(HKEY_CURRENT_USER, kMonitorsKey, monitor, RRF_RT_REG_SZ, nullptr, path, &cb)) path[0] = 0;
}
static void SelectCurrent() {             // the item that this monitor is using
    wchar_t path[MAX_PATH], name[MAX_PATH];
    UsedBy(Current().id, path);
    lstrcpyW(name, FileName(path));
    const int n = lstrlenW(name);
    if (n > 4) name[n - 4] = 0;
    LVFINDINFOW find = {}; find.flags = LVFI_STRING; find.psz = name;
    const int at = name[0] ? std::max(0, static_cast<int>(ListView_FindItem(Item(IDC_LIBRARY), 0, &find))) : 0;
    g_filling = true;
    ListView_SetItemState(Item(IDC_LIBRARY), at, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_EnsureVisible(Item(IDC_LIBRARY), at, FALSE);
    g_filling = false;
    EnableWindow(Item(IDC_DELETE), at > 0);
    SendDlgItemMessageW(g_dlg, IDC_FIT, CB_SETCURSEL, RegRead(kFitKey, Current().id, FIT_FILL), 0);
}
static void ShowLibrary() {
    const HWND list = Item(IDC_LIBRARY);
    const UINT dpi = GetDpiForWindow(g_dlg);
    g_thumb = {MulDiv(128, dpi, 96), MulDiv(72, dpi, 96)};
    g_filling = true;
    ListView_DeleteAllItems(list);
    const HIMAGELIST pictures = ImageList_Create(g_thumb.cx, g_thumb.cy, ILC_COLOR32, 8, 8);
    if (const HIMAGELIST old = ListView_SetImageList(list, pictures, LVSIL_NORMAL)) ImageList_Destroy(old);
    ListView_SetIconSpacing(list, g_thumb.cx + MulDiv(16, dpi, 96), g_thumb.cy + MulDiv(34, dpi, 96));
    wchar_t path[MAX_PATH];
    WindowsPicture(path);
    LVITEMW it = {};
    it.mask = LVIF_TEXT | LVIF_IMAGE;
    it.pszText = const_cast<wchar_t*>(Text(IDS_NONE));
    it.iImage = AddPicture(pictures, path);
    ListView_InsertItem(list, &it);
    ForEach(L"*.mp4", 0, [](const wchar_t* name, void* pictures) {
        wchar_t path[MAX_PATH], text[MAX_PATH];
        if (!LibraryPath(path, L"", name)) return;
        lstrcpyW(text, name);
        text[lstrlenW(text) - 4] = 0;
        LVITEMW it = {};
        it.mask = LVIF_TEXT | LVIF_IMAGE;
        it.iItem = 0x7FFF;
        it.pszText = text;
        it.iImage = AddPicture(static_cast<HIMAGELIST>(pictures), path);
        ListView_InsertItem(Item(IDC_LIBRARY), &it);
    }, pictures);
    g_filling = false;
    SelectCurrent();
}

// ---------------------------------------------------------------- Importing, on a thread of its own
static struct { wchar_t from[MAX_PATH], temp[MAX_PATH], to[MAX_PATH], monitor[128]; SIZE size; bool use; HRESULT result; } g_job;
constexpr DWORD kFilesMax = 32768;
static wchar_t* g_files;                  // chosen to be added: what the file dialog wrote
static struct { wchar_t monitor[128], failed[600]; const wchar_t* next = L""; int at, total; bool used; HRESULT why; } g_queue;
static HANDLE g_worker;
static volatile bool g_cancel;

static void Use(const wchar_t* monitor, const wchar_t* path) {
    RegSetKeyValueW(HKEY_CURRENT_USER, kMonitorsKey, monitor, REG_SZ, path, (lstrlenW(path) + 1) * sizeof *path);
    Tell();
}
static DWORD WINAPI Work(void*) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    g_job.result = Import(g_job.from, g_job.temp, g_job.size, [](int percent) {
        static int last;
        if (percent != last) PostMessageW(g_dlg, WM_PROGRESS, last = percent, 0);
        return !g_cancel;
    });
    if (SUCCEEDED(g_job.result) && !MoveFileExW(g_job.temp, g_job.to, MOVEFILE_REPLACE_EXISTING))
        g_job.result = HRESULT_FROM_WIN32(GetLastError());
    CoUninitialize();
    PostMessageW(g_dlg, WM_DONE, 0, 0);
    return 0;
}
static void NotAdded(const wchar_t* name, HRESULT why) {
    const int n = lstrlenW(g_queue.failed), room = ARRAYSIZE(g_queue.failed) - n;
    if (room > lstrlenW(name) + 2) wsprintfW(g_queue.failed + n, L"%s\n", name);
    g_queue.why = why;
}
static void StartJob(int status) {        // g_job is ready, except temp: the file gets its name when it is complete
    lstrcpyW(g_job.temp, g_job.to);
    lstrcpyW(const_cast<wchar_t*>(FileName(g_job.temp)), L"~.mp4");
    wchar_t folder[MAX_PATH];
    lstrcpyW(folder, g_job.to);
    const_cast<wchar_t*>(FileName(folder))[-1] = 0;
    SHCreateDirectoryExW(nullptr, folder, nullptr);
    g_cancel = false;
    wchar_t text[200];
    lstrcpyW(text, Text(status));
    if (g_queue.total > 1) wsprintfW(text + lstrlenW(text), Text(IDS_QUEUE), g_queue.at, g_queue.total);
    SetDlgItemTextW(g_dlg, IDC_STATUS, text);
    SendDlgItemMessageW(g_dlg, IDC_PROGRESS, PBM_SETPOS, 0, 0);
    ShowWindow(Item(IDC_PROGRESS), SW_SHOW);
    SetDlgItemTextW(g_dlg, IDC_ADD, Text(IDS_CANCEL));
    for (int id : {IDC_LIBRARY, IDC_MONITOR, IDC_FIT, IDC_DELETE}) EnableWindow(Item(id), FALSE);
    g_worker = CreateThread(nullptr, 0, Work, nullptr, 0, nullptr);
}
static void FillMonitors();
static void OnPick(int at);
static void NextFile();
static void JobDone() {
    const bool ok = SUCCEEDED(g_job.result), used = ok && g_job.use;
    if (used) { g_queue.used = true; Use(g_job.monitor, g_job.to); }
    if (!ok && g_job.result != E_ABORT) NotAdded(FileName(g_job.from), g_job.result);
    FillMonitors();                       // one may have come or gone
    ShowLibrary();                        // thumbnails let other messages in: until they are done it still counts as working
    WaitForSingleObject(g_worker, INFINITE);
    CloseHandle(g_worker); g_worker = nullptr;
    if (g_cancel || g_job.result == E_ABORT) g_queue.next = L"";
    const int at = ListView_GetNextItem(Item(IDC_LIBRARY), -1, LVNI_SELECTED);
    if (used && at > 0 && !g_cancel) OnPick(at);             // a new video may still need a copy for a smaller monitor
    if (!g_worker) NextFile();
}
static bool AddFile(const wchar_t* from) {
    wchar_t name[MAX_PATH], numbered[MAX_PATH + 8];
    lstrcpynW(g_job.from, from, MAX_PATH);
    lstrcpynW(name, FileName(from), MAX_PATH - 20);
    for (int n = lstrlenW(name) - 1; n > 0; n--) if (name[n] == L'.') { name[n] = 0; break; }
    for (int i = 1;; i++) {               // "Name", "Name 2"...
        wsprintfW(numbered, i == 1 ? L"%s.mp4" : L"%s %d.mp4", name, i);
        if (!LibraryPath(g_job.to, L"", numbered)) return false;
        if (GetFileAttributesW(g_job.to) == INVALID_FILE_ATTRIBUTES) break;
    }
    g_job.size = {};
    for (int i = 0; i < g_count; i++) if (g_mon[i].size.cx * g_mon[i].size.cy > g_job.size.cx * g_job.size.cy) g_job.size = g_mon[i].size;
    lstrcpyW(g_job.monitor, g_queue.monitor);
    g_job.use = !g_queue.used;            // only the first one goes to the desktop, the others wait in the library
    StartJob(IDS_IMPORTING);
    return true;
}
static void NextFile() {                  // or, after the last one, back to normal
    while (*g_queue.next) {
        const wchar_t* name = g_queue.next;
        wchar_t path[MAX_PATH] = L"";
        g_queue.next += lstrlenW(name) + 1;
        g_queue.at++;
        if (g_queue.total == 1) lstrcpynW(path, name, MAX_PATH);
        else if (lstrlenW(g_files) + lstrlenW(name) + 1 < MAX_PATH) wsprintfW(path, L"%s\\%s", g_files, name);
        if (path[0] && AddFile(path)) return;
        NotAdded(FileName(name), HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE));
    }
    g_queue.total = 0;
    SetDlgItemTextW(g_dlg, IDC_STATUS, L"");
    ShowWindow(Item(IDC_PROGRESS), SW_HIDE);
    SetDlgItemTextW(g_dlg, IDC_ADD, Text(IDS_ADD));
    for (int id : {IDC_LIBRARY, IDC_MONITOR, IDC_FIT}) EnableWindow(Item(id), TRUE);
    EnableWindow(Item(IDC_DELETE), ListView_GetNextItem(Item(IDC_LIBRARY), -1, LVNI_SELECTED) > 0);
    if (!g_queue.failed[0]) return;
    wchar_t text[1025];                   // the most that wsprintf writes
    const bool unreadable = HRESULT_FACILITY(g_queue.why) == 0xD;                // Media Foundation: no decoder, unknown format...
    wsprintfW(text, Text(unreadable ? IDS_NOCODEC : IDS_FAILED), g_queue.failed, g_queue.why);
    g_queue.failed[0] = 0;
    MessageBoxW(g_dlg, text, APP, MB_ICONWARNING);
}
static void OnAdd() {
    if (g_worker) { g_cancel = true; return; }
    wchar_t filter[300];
    lstrcpyW(filter, Text(IDS_FILTER));
    for (wchar_t* c = filter; *c; c++) if (*c == L'|') *c = 0;                    // resources cannot hold zeros
    OPENFILENAMEW o = {};
    if (!g_files && !(g_files = static_cast<wchar_t*>(malloc(kFilesMax * sizeof *g_files)))) return;
    g_files[0] = 0;
    o.lStructSize = sizeof o; o.hwndOwner = g_dlg; o.lpstrFilter = filter;
    o.lpstrFile = g_files; o.nMaxFile = kFilesMax;
    o.Flags = OFN_EXPLORER | OFN_ALLOWMULTISELECT | OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&o)) return;
    // One: its path. Several: the folder and then each name. Both end with an empty one.
    const wchar_t* names = g_files + lstrlenW(g_files) + 1;
    g_queue.next = *names ? names : g_files;
    g_queue.total = 0; g_queue.at = 0; g_queue.used = false;
    for (const wchar_t* n = g_queue.next; *n; n += lstrlenW(n) + 1) g_queue.total++;
    lstrcpyW(g_queue.monitor, Current().id);
    NextFile();
}
static void OnPick(int at) {
    const Monitor& m = Current();
    EnableWindow(Item(IDC_DELETE), at > 0);
    if (!at) {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, kMonitorsKey, m.id);
        Tell();
        return;
    }
    wchar_t name[MAX_PATH], folder[32], path[MAX_PATH], smaller[MAX_PATH];
    ListView_GetItemText(Item(IDC_LIBRARY), at, 0, name, MAX_PATH - 4);
    lstrcatW(name, L".mp4");
    wsprintfW(folder, L"%ldx%ld", m.size.cx, m.size.cy);
    if (!LibraryPath(path, L"", name) || !LibraryPath(smaller, folder, name)) return;
    // A copy of its own for a monitor that needs less than three quarters of the pixels.
    const SIZE s = VideoSize(path);
    const double scale = s.cx && s.cy ? std::max(static_cast<double>(m.size.cx) / s.cx, static_cast<double>(m.size.cy) / s.cy) : 1;
    if (scale * scale > 0.75) Use(m.id, path);
    else if (GetFileAttributesW(smaller) != INVALID_FILE_ATTRIBUTES) Use(m.id, smaller);
    else {
        lstrcpyW(g_job.from, path); lstrcpyW(g_job.to, smaller); lstrcpyW(g_job.monitor, m.id);
        g_job.size = m.size; g_job.use = true;
        StartJob(IDS_ADAPTING);
    }
}
static void Erase(const wchar_t* folder, void* name) {
    wchar_t path[MAX_PATH];
    if (!LibraryPath(path, folder, static_cast<const wchar_t*>(name))) return;
    for (int i = 0; i < 20 && !DeleteFileW(path) && GetLastError() == ERROR_SHARING_VIOLATION; i++) Sleep(50);           // the player is closing
}
static void OnDelete() {
    const int at = ListView_GetNextItem(Item(IDC_LIBRARY), -1, LVNI_SELECTED);
    if (at < 1) return;
    wchar_t name[MAX_PATH], question[MAX_PATH + 200];
    ListView_GetItemText(Item(IDC_LIBRARY), at, 0, name, MAX_PATH - 4);
    wsprintfW(question, Text(IDS_DELETE), name);
    if (MessageBoxW(g_dlg, question, APP, MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2) != IDYES) return;
    lstrcatW(name, L".mp4");
    HKEY key;                             // nobody may be playing it, nor look for it when a monitor is connected again
    if (!RegOpenKeyExW(HKEY_CURRENT_USER, kMonitorsKey, 0, KEY_READ | KEY_WRITE, &key)) {
        for (DWORD i = 0;;) {
            wchar_t id[128], used[MAX_PATH + 1] = {};                 // always with a final zero
            DWORD n = 128, cb = sizeof used - sizeof *used;
            const LSTATUS e = RegEnumValueW(key, i, id, &n, nullptr, nullptr, reinterpret_cast<BYTE*>(used), &cb);
            if (e == ERROR_NO_MORE_ITEMS) break;
            if (e || lstrcmpiW(FileName(used), name) || RegDeleteValueW(key, id)) i++;
        }
        RegCloseKey(key);
    }
    DWORD_PTR ignored;
    SendMessageTimeoutW(FindWindowW(APP, nullptr), WM_RELOAD, 0, 0, SMTO_ABORTIFHUNG, 2000, &ignored);
    Erase(L"", name);
    ForEach(L"*", FILE_ATTRIBUTE_DIRECTORY, Erase, name);
    ShowLibrary();
}

// ---------------------------------------------------------------- Start with Windows
static bool RunCommand(wchar_t (&cmd)[MAX_PATH + 16]) {      // "C:\...\WallpaperCuttlefish.exe" --startup
    wchar_t exe[MAX_PATH];
    if (!Sibling(exe, APP L".exe")) return false;
    wsprintfW(cmd, L"\"%s\" --startup", exe);
    return true;
}
static bool AutostartOn() {
    wchar_t want[MAX_PATH + 16], have[MAX_PATH + 16];
    DWORD cb = sizeof have;
    if (!RunCommand(want) || RegGetValueW(HKEY_CURRENT_USER, kRunKey, APP, RRF_RT_REG_SZ, nullptr, have, &cb)
        || lstrcmpiW(want, have)) return false;
    BYTE approved[12] = {};               // odd first byte: switched off in Task Manager or in Windows Settings
    cb = sizeof approved;
    RegGetValueW(HKEY_CURRENT_USER, kApprovedKey, APP, RRF_RT_REG_BINARY, nullptr, approved, &cb);
    return !(approved[0] & 1);
}
static void SetAutostart(bool on) {
    wchar_t cmd[MAX_PATH + 16];
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kApprovedKey, APP);
    if (!on) RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, APP);
    else if (RunCommand(cmd))
        RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, APP, REG_SZ, cmd, (lstrlenW(cmd) + 1) * sizeof *cmd);
}

// ---------------------------------------------------------------- Options and rules
static void ShowOptions() {
    g_set.Load();
    CheckDlgButton(g_dlg, IDC_AUTOSTART, AutostartOn());
    CheckDlgButton(g_dlg, IDC_TRAY, g_set.tray);
    CheckDlgButton(g_dlg, IDC_PAUSED, g_set.paused);
    SendDlgItemMessageW(g_dlg, IDC_THRESHOLD, TBM_SETPOS, TRUE, g_set.threshold);
    wchar_t text[16];
    wsprintfW(text, L"%lu %%", g_set.threshold);
    SetDlgItemTextW(g_dlg, IDC_PERCENT, text);
}
static void ShowRules(const wchar_t* select) {
    const HWND list = Item(IDC_RULES);
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    HKEY key;
    if (!RegOpenKeyExW(HKEY_CURRENT_USER, kRulesKey, 0, KEY_READ, &key)) {
        for (DWORD i = 0;; i++) {
            wchar_t exe[MAX_PATH];
            DWORD n = MAX_PATH;
            const LSTATUS e = RegEnumValueW(key, i, exe, &n, nullptr, nullptr, nullptr, nullptr);
            if (e == ERROR_NO_MORE_ITEMS) break;
            if (!e) SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(exe));
        }
        RegCloseKey(key);
    }
    if (select) SendMessageW(list, LB_SELECTSTRING, -1, reinterpret_cast<LPARAM>(select));
    EnableWindow(Item(IDC_DELRULE), SendMessageW(list, LB_GETCURSEL, 0, 0) >= 0);
}
static void AddRule() {
    wchar_t text[MAX_PATH + 4];
    int n = static_cast<int>(GetDlgItemTextW(g_dlg, IDC_EXE, text, MAX_PATH));
    while (n && (text[n - 1] == L' ' || text[n - 1] == L'"')) text[--n] = 0;
    wchar_t* name = const_cast<wchar_t*>(FileName(text));    // a full path is fine too
    while (*name == L' ' || *name == L'"') name++;
    n = lstrlenW(name);
    if (!n || n > 59) { MessageBeep(MB_ICONWARNING); SetFocus(Item(IDC_EXE)); return; }      // the resident reads no longer names
    if (n < 4 || lstrcmpiW(name + n - 4, L".exe")) lstrcatW(name, L".exe");
    RegWrite(kRulesKey, name, 1);
    Tell();
    SetDlgItemTextW(g_dlg, IDC_EXE, L"");
    ShowRules(name);
}
static void RemoveRule() {
    wchar_t exe[MAX_PATH];
    const LRESULT at = SendDlgItemMessageW(g_dlg, IDC_RULES, LB_GETCURSEL, 0, 0);
    if (at < 0 || SendDlgItemMessageW(g_dlg, IDC_RULES, LB_GETTEXTLEN, at, 0) >= MAX_PATH) return;
    SendDlgItemMessageW(g_dlg, IDC_RULES, LB_GETTEXT, at, reinterpret_cast<LPARAM>(exe));
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kRulesKey, exe);
    Tell();
    SetFocus(Item(IDC_RULES));            // the button is about to be disabled
    ShowRules(nullptr);
}
static void Suggest(HWND combo, const wchar_t* path) {
    const wchar_t* exe = FileName(path);
    const int n = lstrlenW(exe);
    for (auto* no : {L"unins", L"setup", APP, L"explorer.exe", L"TextInputHost.exe"})        // the last two are always open
        if (!_wcsnicmp(exe, no, lstrlenW(no))) return;
    if (n > 4 && n < 60 && !lstrcmpiW(exe + n - 4, L".exe") && SendMessageW(combo, CB_FINDSTRINGEXACT, -1, reinterpret_cast<LPARAM>(exe)) < 0)
        SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(exe));
}
static BOOL CALLBACK ListApp(HWND w, LPARAM combo) {
    wchar_t exe[MAX_PATH];
    if (IsWindowVisible(w) && GetWindowTextLengthW(w) && !GetWindow(w, GW_OWNER) && ExeName(w, exe))
        Suggest(reinterpret_cast<HWND>(combo), exe);
    return TRUE;
}
static void ListInstalled(HWND combo) {
    wchar_t path[MAX_PATH], windows[MAX_PATH];
    HKEY key;                             // the games that Windows has seen. Undocumented: without it there are only fewer suggestions
    if (!RegOpenKeyExW(HKEY_CURRENT_USER, L"System\\GameConfigStore\\Children", 0, KEY_READ, &key)) {
        wchar_t id[64];
        for (DWORD i = 0, n = 64; !RegEnumKeyExW(key, i, id, &n, nullptr, nullptr, nullptr, nullptr); i++, n = 64) {
            DWORD cb = sizeof path;
            if (!RegGetValueW(key, id, L"MatchedExeFullPath", RRF_RT_REG_SZ, nullptr, path, &cb)
                && GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) Suggest(combo, path);
        }
        RegCloseKey(key);
    }
    const int n = GetWindowsDirectoryW(windows, MAX_PATH);   // its own tools are not worth a rule
    IShellItem *apps, *app;               // the same list as the Start menu
    IEnumShellItems* all;
    if (FAILED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&apps)))) return;
    if (SUCCEEDED(apps->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&all)))) {
        for (; all->Next(1, &app, nullptr) == S_OK; app->Release()) {
            IShellItem2* item;
            LPWSTR target;
            if (FAILED(app->QueryInterface(IID_PPV_ARGS(&item)))) continue;
            if (SUCCEEDED(item->GetString(kTarget, &target))) {
                if (CompareStringOrdinal(target, std::min(n, lstrlenW(target)), windows, n, TRUE) != CSTR_EQUAL) Suggest(combo, target);
                CoTaskMemFree(target);
            }
            item->Release();
        }
        all->Release();
    }
    apps->Release();
}

// ---------------------------------------------------------------- Look
static void Fonts() {                     // the dialog manager scales the font; the headings need it in bold
    LOGFONTW f;
    GetObjectW(reinterpret_cast<HFONT>(SendMessageW(g_dlg, WM_GETFONT, 0, 0)), sizeof f, &f);
    f.lfWeight = FW_SEMIBOLD;
    const HFONT old = g_bold;
    g_bold = CreateFontIndirectW(&f);
    for (int id = IDC_HEADING; id < IDC_HEADING + 4; id++)
        SendDlgItemMessageW(g_dlg, id, WM_SETFONT, reinterpret_cast<WPARAM>(g_bold), TRUE);
    if (old) DeleteObject(old);
}
static bool WantDark() {
    HIGHCONTRASTW hc = {sizeof hc, 0, nullptr};
    SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof hc, &hc, 0);
    return !(hc.dwFlags & HCF_HIGHCONTRASTON) && !RegRead(kThemeKey, L"AppsUseLightTheme", 1);
}
static void Theme() {
    g_dark = WantDark();
    // Undocumented, like every dark mode for native controls: if an ordinal goes missing, they just stay light.
    const HMODULE ux = GetModuleHandleW(L"uxtheme.dll");
    if (auto mode = reinterpret_cast<int(WINAPI*)(int)>(reinterpret_cast<void*>(GetProcAddress(ux, MAKEINTRESOURCEA(135)))))
        mode(1 /*AllowDark*/);
    const auto allow = reinterpret_cast<bool(WINAPI*)(HWND, bool)>(reinterpret_cast<void*>(
        GetProcAddress(ux, MAKEINTRESOURCEA(133))));
    const BOOL title = g_dark;
    DwmSetWindowAttribute(g_dlg, DWMWA_USE_IMMERSIVE_DARK_MODE, &title, sizeof title);
    for (HWND c = GetWindow(g_dlg, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        wchar_t cls[16];
        GetClassNameW(c, cls, 16);
        if (allow) allow(c, g_dark);
        SetWindowTheme(c, !g_dark ? nullptr : lstrcmpiW(cls, L"ComboBox") ? L"DarkMode_Explorer" : L"DarkMode_CFD", nullptr);
    }
    const HWND list = Item(IDC_LIBRARY);
    const COLORREF back = g_dark ? kDarkField : GetSysColor(COLOR_WINDOW);
    ListView_SetBkColor(list, back);
    ListView_SetTextBkColor(list, back);
    ListView_SetTextColor(list, g_dark ? kDarkText : GetSysColor(COLOR_WINDOWTEXT));
    RedrawWindow(g_dlg, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
}
// The dark theme of a check box still writes its text in black.
static LRESULT DrawCheck(const NMCUSTOMDRAW* cd) {
    const HWND h = cd->hdr.hwndFrom;
    const int dpi = GetDpiForWindow(h);
    const HTHEME theme = OpenThemeData(h, L"Button");
    if (!theme) return CDRF_DODEFAULT;
    RECT r = cd->rc;
    FillRect(cd->hdc, &r, g_back);
    SIZE s = {};
    GetThemePartSize(theme, cd->hdc, BP_CHECKBOX, CBS_UNCHECKEDNORMAL, nullptr, TS_DRAW, &s);
    RECT box = {r.left, (r.top + r.bottom - s.cy) / 2, r.left + s.cx, 0};
    box.bottom = box.top + s.cy;
    const int state = cd->uItemState & CDIS_SELECTED ? 2 : cd->uItemState & CDIS_HOT ? 1 : 0;
    DrawThemeBackground(theme, cd->hdc, BP_CHECKBOX, state + (IsDlgButtonChecked(g_dlg, GetDlgCtrlID(h))
                        ? CBS_CHECKEDNORMAL : CBS_UNCHECKEDNORMAL), &box, nullptr);
    CloseThemeData(theme);
    wchar_t text[128];
    GetWindowTextW(h, text, 128);
    r.left = box.right + MulDiv(4, dpi, 96);
    SetBkMode(cd->hdc, TRANSPARENT);
    SetTextColor(cd->hdc, kDarkText);
    const LRESULT ui = SendMessageW(h, WM_QUERYUISTATE, 0, 0);
    DrawTextW(cd->hdc, text, -1, &r, DT_SINGLELINE | DT_VCENTER | (ui & UISF_HIDEACCEL ? DT_HIDEPREFIX : 0));
    if (GetFocus() == h && !(ui & UISF_HIDEFOCUS)) {
        SetBkColor(cd->hdc, kDarkBack);
        DrawTextW(cd->hdc, text, -1, &r, DT_SINGLELINE | DT_VCENTER | DT_CALCRECT);
        OffsetRect(&r, 0, (cd->rc.bottom - cd->rc.top - (r.bottom - r.top)) / 2);
        InflateRect(&r, MulDiv(2, dpi, 96), 0);
        DrawFocusRect(cd->hdc, &r);
    }
    return CDRF_SKIPDEFAULT;
}

// The theme hardly marks the chosen wallpaper: a frame around its picture.
static LRESULT DrawChosen(const NMLVCUSTOMDRAW* cd) {
    const int at = static_cast<int>(cd->nmcd.dwItemSpec);
    switch (cd->nmcd.dwDrawStage) {
    case CDDS_PREPAINT:     return CDRF_NOTIFYITEMDRAW;
    case CDDS_ITEMPREPAINT: return ListView_GetItemState(cd->nmcd.hdr.hwndFrom, at, LVIS_SELECTED) ? CDRF_NOTIFYPOSTPAINT : CDRF_DODEFAULT;
    case CDDS_ITEMPOSTPAINT: {
        RECT r;
        ListView_GetItemRect(cd->nmcd.hdr.hwndFrom, at, &r, LVIR_ICON);
        InflateRect(&r, (g_thumb.cx - (r.right - r.left)) / 2, (g_thumb.cy - (r.bottom - r.top)) / 2);                // without the margins
        for (int i = MulDiv(3, GetDpiForWindow(g_dlg), 96); i; i--, InflateRect(&r, -1, -1)) FrameRect(cd->nmcd.hdc, &r, GetSysColorBrush(COLOR_HIGHLIGHT));
    }
    }
    return CDRF_DODEFAULT;
}

// ---------------------------------------------------------------- Dialog
static void FillMonitors() {
    const LRESULT was = SendDlgItemMessageW(g_dlg, IDC_MONITOR, CB_GETCURSEL, 0, 0);
    g_count = 0;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR h, HDC, LPRECT r, LPARAM) -> BOOL {
        if (g_count == kMaxMonitors) return FALSE;
        Monitor& m = g_mon[g_count];
        MONITORINFO mi = {}; mi.cbSize = sizeof mi;
        GetMonitorInfoW(h, &mi);
        m.size = {r->right - r->left, r->bottom - r->top};
        m.primary = mi.dwFlags & MONITORINFOF_PRIMARY;
        if (MonitorId(h, m.id)) g_count++;
        return TRUE;
    }, 0);
    SendDlgItemMessageW(g_dlg, IDC_MONITOR, CB_RESETCONTENT, 0, 0);
    int pick = 0;
    for (int i = 0; i < g_count; i++) {
        wchar_t primary[32] = L"", line[100];
        if (g_mon[i].primary) { lstrcpynW(primary, Text(IDS_PRIMARY), 32); pick = i; }
        wsprintfW(line, Text(IDS_MONITOR), i + 1, g_mon[i].size.cx, g_mon[i].size.cy, primary);
        SendDlgItemMessageW(g_dlg, IDC_MONITOR, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(line));
    }
    SendDlgItemMessageW(g_dlg, IDC_MONITOR, CB_SETCURSEL, was >= 0 && was < g_count ? was : pick, 0);
}
static void OnInit() {
    Fonts();
    for (int i = 0; i < 2; i++) SendDlgItemMessageW(g_dlg, IDC_FIT, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(Text(IDS_FIT + i)));
    SendDlgItemMessageW(g_dlg, IDC_THRESHOLD, TBM_SETRANGE, TRUE, MAKELPARAM(0, 50));
    SendDlgItemMessageW(g_dlg, IDC_THRESHOLD, TBM_SETPAGESIZE, 0, 5);
    SendDlgItemMessageW(g_dlg, IDC_EXE, CB_LIMITTEXT, MAX_PATH - 1, 0);
    ListView_SetExtendedListViewStyle(Item(IDC_LIBRARY), LVS_EX_DOUBLEBUFFER);
    FillMonitors();
    ShowOptions();
    ShowRules(nullptr);
    Theme();
    ShowLibrary();
}
static void OnCommand(int id, int code) {
    switch (id) {
    case IDCANCEL:      DestroyWindow(g_dlg); break;
    case IDC_ADD:       OnAdd(); break;
    case IDC_DELETE:    OnDelete(); break;
    case IDC_AUTOSTART: SetAutostart(IsDlgButtonChecked(g_dlg, id)); break;
    case IDC_TRAY:      Save(L"TrayIcon", IsDlgButtonChecked(g_dlg, id)); break;
    case IDC_PAUSED:    Save(L"Paused", IsDlgButtonChecked(g_dlg, id)); break;
    case IDC_MONITOR:   if (code == CBN_SELCHANGE) SelectCurrent(); break;
    case IDC_FIT:
        if (code != CBN_SELCHANGE) break;
        RegWrite(kFitKey, Current().id, static_cast<DWORD>(SendDlgItemMessageW(g_dlg, id, CB_GETCURSEL, 0, 0)));
        Tell();
        break;
    case IDC_EXE:
        if (code != CBN_DROPDOWN) break;
        SendDlgItemMessageW(g_dlg, id, CB_RESETCONTENT, 0, 0);
        EnumWindows(ListApp, reinterpret_cast<LPARAM>(Item(id)));
        ListInstalled(Item(id));
        break;
    case IDC_RULES:     if (code == LBN_SELCHANGE) EnableWindow(Item(IDC_DELRULE), TRUE); break;
    case IDC_ADDRULE:   AddRule(); break;
    case IDC_DELRULE:   RemoveRule(); break;
    }
}
static INT_PTR CALLBACK DlgProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_INITDIALOG:
        g_dlg = h;
        OnInit();
        return TRUE;
    case WM_COMMAND:
        OnCommand(LOWORD(wp), HIWORD(wp));
        return TRUE;
    case WM_HSCROLL:
        Save(L"Threshold", static_cast<DWORD>(SendDlgItemMessageW(h, IDC_THRESHOLD, TBM_GETPOS, 0, 0)));
        ShowOptions();
        return TRUE;
    case WM_NOTIFY: {
        const auto* nm = reinterpret_cast<const NMHDR*>(lp);
        if (nm->idFrom == IDC_LIBRARY && nm->code == LVN_ITEMCHANGED) {
            const auto* c = reinterpret_cast<const NMLISTVIEW*>(lp);
            if (!g_filling && !g_worker && c->uNewState & LVIS_SELECTED && !(c->uOldState & LVIS_SELECTED)) OnPick(c->iItem);
            return TRUE;
        }
        if (nm->idFrom == IDC_LIBRARY && nm->code == NM_CUSTOMDRAW) {
            SetWindowLongPtrW(h, DWLP_MSGRESULT, DrawChosen(reinterpret_cast<const NMLVCUSTOMDRAW*>(lp)));
            return TRUE;
        }
        if (!g_dark || nm->code != NM_CUSTOMDRAW || nm->idFrom < IDC_AUTOSTART || nm->idFrom > IDC_PAUSED) return FALSE;
        const auto* cd = reinterpret_cast<const NMCUSTOMDRAW*>(lp);
        SetWindowLongPtrW(h, DWLP_MSGRESULT, cd->dwDrawStage == CDDS_PREPAINT ? DrawCheck(cd) : CDRF_DODEFAULT);
        return TRUE;
    }
    case WM_PROGRESS:
        SendDlgItemMessageW(h, IDC_PROGRESS, PBM_SETPOS, wp, 0);
        return TRUE;
    case WM_DONE:
        JobDone();
        return TRUE;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORDLG:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX: {
        if (!g_dark) return FALSE;
        const bool field = msg == WM_CTLCOLOREDIT || msg == WM_CTLCOLORLISTBOX;
        SetTextColor(reinterpret_cast<HDC>(wp), kDarkText);
        SetBkColor(reinterpret_cast<HDC>(wp), field ? kDarkField : kDarkBack);
        return reinterpret_cast<INT_PTR>(field ? g_field : g_back);
    }
    case WM_ACTIVATE:                     // the menu of the notification icon can pause too
        if (LOWORD(wp)) ShowOptions();
        return FALSE;
    case WM_DPICHANGED:
        PostMessageW(h, WM_FONTS, 0, 0);  // after the dialog manager has scaled the window
        return FALSE;
    case WM_FONTS:
        Fonts();
        if (!g_worker) ShowLibrary();
        return TRUE;
    case WM_DISPLAYCHANGE:
        if (!g_worker) { FillMonitors(); ShowLibrary(); }
        return TRUE;
    case WM_SETTINGCHANGE:
    case WM_SYSCOLORCHANGE:
        if (g_dark != WantDark()) { Theme(); if (!g_worker) ShowLibrary(); }
        return TRUE;
    case WM_DESTROY:
        g_cancel = true;                  // an import in progress leaves nothing behind
        if (g_worker) WaitForSingleObject(g_worker, INFINITE);
        PostQuitMessage(0);
        return TRUE;
    }
    return FALSE;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    if (HWND w = FindWindowW(kSettingsClass, nullptr)) {
        ShowWindow(w, SW_RESTORE);
        SetForegroundWindow(w);
        return 0;
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_BAR_CLASSES | ICC_STANDARD_CLASSES | ICC_LISTVIEW_CLASSES | ICC_PROGRESS_CLASS};
    InitCommonControlsEx(&icc);
    g_back = CreateSolidBrush(kDarkBack);
    g_field = CreateSolidBrush(kDarkField);
    WNDCLASSW wc = {};
    wc.lpfnWndProc = DefDlgProcW; wc.cbWndExtra = DLGWINDOWEXTRA; wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.lpszClassName = kSettingsClass;
    RegisterClassW(&wc);
    if (!CreateDialogParamW(inst, MAKEINTRESOURCEW(IDD_SETTINGS), nullptr, DlgProc, 0)) return 1;
    ShowWindow(g_dlg, show);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0)
        if (!IsDialogMessageW(g_dlg, &m)) { TranslateMessage(&m); DispatchMessageW(&m); }
    return 0;
}
