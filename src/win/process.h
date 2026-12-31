// Process enumeration, module listing and the anti-cheat pre-injection scan.
#pragma once
#include <windows.h>
#include <optional>
#include <string>
#include <vector>
#include "core/anticheat.h"

namespace cadence::win {

struct ProcessEntry {
    DWORD pid = 0;
    DWORD parent = 0;
    std::wstring exe;     // file name
    bool has_window = false;  // owns a visible top-level window
};

std::vector<ProcessEntry> list_processes(bool with_windows = false);

// Every process in the current user's session (services and other sessions excluded), for the
// game picker. Windows include minimised and fullscreen-minimised ones.
struct SessionProcess {
    DWORD pid = 0;
    std::wstring exe;     // file name
    std::wstring title;   // title of its main visible window, empty if none
    std::wstring path;    // full image path, empty if not accessible (e.g. elevated)
    bool has_window = false;
    bool system = false;  // lives under %WINDIR%
};
std::vector<SessionProcess> list_session_processes();
std::vector<DWORD> find_processes(const std::wstring& exe_name);
std::optional<std::wstring> process_image_path(DWORD pid);
// Loaded module file names. Fails (nullopt) for protected / elevated / exited processes.
std::optional<std::vector<std::wstring>> list_modules(DWORD pid);
// true = 32-bit process on 64-bit Windows.
std::optional<bool> is_wow64(DWORD pid);
bool process_alive(DWORD pid);
double process_age_s(DWORD pid);  // seconds since it started, -1 if unknown

// Names in the executable's folder and up to four parents (anti-cheat installs sit there). Stops at
// folders that hold many games, so a neighbour's files are not mistaken for this game's.
std::vector<std::wstring> dir_entries_near(const std::wstring& exe_path);

// Full scan of a running process / of an executable before launch.
ScanVerdict scan_process(DWORD pid);
ScanVerdict scan_executable(const std::wstring& exe_path);

}  // namespace cadence::win
