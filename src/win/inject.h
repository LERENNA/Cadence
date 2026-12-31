// Loading cadence{64,32}.dll into a game. Every entry point runs the anti-cheat scan first (see
// core/anticheat.h). Running anti-cheat is always a refusal; there is no override.
#pragma once
#include <windows.h>
#include <string>
#include "core/profile.h"
#include "shm.h"

namespace cadence::win {

struct InjectResult {
    bool ok = false;
    std::wstring error;
    bool needs_confirm = false;  // anti-cheat installed but not running, single player not confirmed yet
    std::string anticheat;       // its name, for the question
    bool too_early = false;      // the game is too young to be sure about its anti-cheat, and may_wait was false
    DWORD pid = 0;
    std::unique_ptr<SharedBlock> block;  // control block (created before the DLL loads)
    UniqueHandle process;                // SYNCHRONIZE | QUERY handle, for exit detection
};

std::wstring hook_dll_path(bool wow64);  // next to the running executable

// Attach to a running process. May wait up to 12 s for a young game to settle; `cancel` (an event) ends that wait.
InjectResult attach(DWORD pid, const Profile& profile, HANDLE cancel = nullptr, bool may_wait = true);

// Start `exe` (with `args`) suspended, queue the DLL load on its main thread, resume.
InjectResult launch(const std::wstring& exe, const std::wstring& args, const std::wstring& workdir,
                    const Profile& profile);

// Low-level primitives (also used by cadence-inject32.exe for 32-bit targets).
bool load_library_remote(HANDLE process, const std::wstring& dll, std::wstring& err, DWORD timeout_ms = 10000);
bool queue_load_library_apc(HANDLE process, HANDLE thread, const std::wstring& dll, std::wstring& err);

}  // namespace cadence::win
