#include "process.h"
#include <tlhelp32.h>
#include <map>
#include <set>
#include "handle.h"

namespace cadence::win {

static BOOL CALLBACK collect_window_pid(HWND h, LPARAM lp) {
    if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER)) return TRUE;
    RECT r;
    if (!GetWindowRect(h, &r) || (r.right - r.left) < 64 || (r.bottom - r.top) < 64) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    reinterpret_cast<std::set<DWORD>*>(lp)->insert(pid);
    return TRUE;
}

std::vector<ProcessEntry> list_processes(bool with_windows) {
    std::vector<ProcessEntry> out;
    UniqueHandle snap(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!snap) return out;
    PROCESSENTRY32W pe = {sizeof(pe)};
    if (Process32FirstW(snap.get(), &pe)) {
        do out.push_back({pe.th32ProcessID, pe.th32ParentProcessID, pe.szExeFile, false});
        while (Process32NextW(snap.get(), &pe));
    }
    if (with_windows) {
        std::set<DWORD> pids;
        EnumWindows(collect_window_pid, reinterpret_cast<LPARAM>(&pids));
        for (auto& p : out) p.has_window = pids.count(p.pid) != 0;
    }
    return out;
}

namespace {
struct WinInfo { std::wstring title; long area = -1; };
BOOL CALLBACK collect_titles(HWND h, LPARAM lp) {
    // Main windows: visible, unowned, not tool windows. Minimised windows count (a fullscreen
    // game is often minimised while the user is in Cadence).
    if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER)) return TRUE;
    if (GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    RECT r{};
    long area = 1;
    if (!IsIconic(h) && GetWindowRect(h, &r)) area = (r.right - r.left) * (r.bottom - r.top);
    wchar_t t[256];
    int n = GetWindowTextW(h, t, 256);
    auto& m = *reinterpret_cast<std::map<DWORD, WinInfo>*>(lp);
    WinInfo& wi = m[pid];
    if (area > wi.area && (n > 0 || wi.title.empty())) { wi.area = area; wi.title.assign(t, n); }
    return TRUE;
}
}  // namespace

std::vector<SessionProcess> list_session_processes() {
    std::vector<SessionProcess> out;
    DWORD my_session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &my_session);
    std::map<DWORD, WinInfo> wins;
    EnumWindows(collect_titles, reinterpret_cast<LPARAM>(&wins));
    wchar_t windir[MAX_PATH] = L"C:\\Windows";
    GetWindowsDirectoryW(windir, MAX_PATH);
    const size_t wl = wcslen(windir);
    for (auto& p : list_processes()) {
        if (p.pid == 0 || p.pid == 4 || p.pid == GetCurrentProcessId()) continue;
        DWORD s = 0;
        if (!ProcessIdToSessionId(p.pid, &s) || s != my_session) continue;
        SessionProcess sp;
        sp.pid = p.pid;
        sp.exe = p.exe;
        if (auto it = wins.find(p.pid); it != wins.end()) { sp.has_window = true; sp.title = it->second.title; }
        if (auto path = process_image_path(p.pid)) {
            sp.path = *path;
            sp.system = sp.path.size() > wl && _wcsnicmp(sp.path.c_str(), windir, wl) == 0;
        }
        out.push_back(std::move(sp));
    }
    return out;
}

std::vector<DWORD> find_processes(const std::wstring& exe_name) {
    std::vector<DWORD> r;
    for (auto& p : list_processes()) if (_wcsicmp(p.exe.c_str(), exe_name.c_str()) == 0) r.push_back(p.pid);
    return r;
}

std::optional<std::wstring> process_image_path(DWORD pid) {
    UniqueHandle h(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!h) return std::nullopt;
    wchar_t buf[MAX_PATH * 2];
    DWORD n = static_cast<DWORD>(std::size(buf));
    if (!QueryFullProcessImageNameW(h.get(), 0, buf, &n)) return std::nullopt;
    return std::wstring(buf, n);
}

std::optional<std::vector<std::wstring>> list_modules(DWORD pid) {
    UniqueHandle snap;
    for (int tries = 0; tries < 5; tries++) {  // ERROR_BAD_LENGTH while the target loads modules
        snap.reset(CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid));
        if (snap || GetLastError() != ERROR_BAD_LENGTH) break;
    }
    if (!snap) return std::nullopt;
    std::vector<std::wstring> mods;
    MODULEENTRY32W me = {sizeof(me)};
    if (Module32FirstW(snap.get(), &me)) {
        do mods.push_back(me.szModule);
        while (Module32NextW(snap.get(), &me));
    }
    return mods;
}

std::optional<bool> is_wow64(DWORD pid) {
    UniqueHandle h(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!h) return std::nullopt;
    USHORT pm = 0, nm = 0;
    if (IsWow64Process2(h.get(), &pm, &nm)) return pm != IMAGE_FILE_MACHINE_UNKNOWN;
    BOOL w = FALSE;
    if (!IsWow64Process(h.get(), &w)) return std::nullopt;
    return w != FALSE;
}

bool process_alive(DWORD pid) {
    UniqueHandle h(OpenProcess(SYNCHRONIZE, FALSE, pid));
    return h && WaitForSingleObject(h.get(), 0) == WAIT_TIMEOUT;
}

double process_age_s(DWORD pid) {
    UniqueHandle h(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    FILETIME c, e, k, u, now;
    if (!h || !GetProcessTimes(h.get(), &c, &e, &k, &u)) return -1;
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER a{{c.dwLowDateTime, c.dwHighDateTime}}, b{{now.dwLowDateTime, now.dwHighDateTime}};
    return static_cast<double>(b.QuadPart - a.QuadPart) / 1e7;
}

static bool holds_many_programs(const std::wstring& dir) {
    static const wchar_t* const names[] = {L"common", L"steamapps", L"Epic Games", L"GOG Games", L"Rockstar Games", L"EA Games", L"XboxGames", L"Games",
                                           L"Program Files", L"Program Files (x86)", L"Temp", L"Downloads", L"Desktop"};
    const std::wstring last = file_name_of(dir);
    for (const wchar_t* n : names) if (_wcsicmp(last.c_str(), n) == 0) return true;
    return false;
}

std::vector<std::wstring> dir_entries_near(const std::wstring& exe_path) {
    std::vector<std::wstring> out;
    std::wstring dir = dir_of(exe_path);
    // Unreal games start from <root>\Project\Binaries\Win64 and keep anti-cheat in <root>: four levels.
    for (int level = 0; level < 5 && !dir.empty(); level++) {
        if (dir.size() <= 3) break;  // never list a drive root
        if (level > 0 && holds_many_programs(dir)) break;
        WIN32_FIND_DATAW fd;
        HANDLE f = FindFirstFileExW((dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
        if (f != INVALID_HANDLE_VALUE) {
            int n = 0;
            do {
                if (wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L"..")) out.push_back(fd.cFileName);
            } while (++n < 4000 && FindNextFileW(f, &fd));
            FindClose(f);
        }
        dir = dir_of(dir);
    }
    return out;
}

static ScanInput base_input(const std::wstring& exe_path) {
    ScanInput in;
    in.exe_name = to_utf8(file_name_of(exe_path));
    for (auto& e : dir_entries_near(exe_path)) in.dir_entries.push_back(to_utf8(e));
    return in;
}

ScanVerdict scan_executable(const std::wstring& exe_path) { return scan_for_anticheat(base_input(exe_path)); }

ScanVerdict scan_process(DWORD pid) {
    ScanInput in;
    const auto procs = list_processes();
    DWORD parent = 0;
    for (auto& p : procs) if (p.pid == pid) { parent = p.parent; in.exe_name = to_utf8(p.exe); }
    if (auto path = process_image_path(pid)) in = base_input(*path);
    else in.unreadable = true;
    for (auto& p : procs) {
        in.processes.push_back(to_utf8(p.exe));
        if (p.pid == parent && parent) in.parent_name = to_utf8(p.exe);
    }
    if (auto mods = list_modules(pid)) for (auto& m : *mods) in.modules.push_back(to_utf8(m));
    else in.unreadable = true;
    return scan_for_anticheat(in);
}

}  // namespace cadence::win
