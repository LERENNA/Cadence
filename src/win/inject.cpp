#include "inject.h"
#include <vector>
#include "process.h"

namespace cadence::win {

std::wstring hook_dll_path(bool wow64) { return module_dir() + (wow64 ? L"\\cadence32.dll" : L"\\cadence64.dll"); }

static bool self_is_64() { return sizeof(void*) == 8; }

bool load_library_remote(HANDLE proc, const std::wstring& dll, std::wstring& err, DWORD timeout_ms) {
    const SIZE_T bytes = (dll.size() + 1) * sizeof(wchar_t);
    void* mem = VirtualAllocEx(proc, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem || !WriteProcessMemory(proc, mem, dll.c_str(), bytes, nullptr)) {
        err = L"cannot write into the target: " + error_text(GetLastError());
        if (mem) VirtualFreeEx(proc, mem, 0, MEM_RELEASE);
        return false;
    }
    auto ll = reinterpret_cast<LPTHREAD_START_ROUTINE>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"));
    UniqueHandle th(CreateRemoteThread(proc, nullptr, 0, ll, mem, 0, nullptr));
    if (!th) {
        err = L"CreateRemoteThread failed: " + error_text(GetLastError()) +
              L". Run Cadence with the same user and elevation as the game.";
        VirtualFreeEx(proc, mem, 0, MEM_RELEASE);
        return false;
    }
    if (WaitForSingleObject(th.get(), timeout_ms) != WAIT_OBJECT_0) {
        err = L"LoadLibrary in the target did not finish in time";
        return false;  // the thread still uses `mem`: leave it
    }
    DWORD code = 0;
    GetExitCodeThread(th.get(), &code);
    VirtualFreeEx(proc, mem, 0, MEM_RELEASE);
    if (!code) { err = L"LoadLibrary failed inside the target (DLL missing or blocked)"; return false; }
    return true;
}

bool queue_load_library_apc(HANDLE proc, HANDLE thread, const std::wstring& dll, std::wstring& err) {
    const SIZE_T bytes = (dll.size() + 1) * sizeof(wchar_t);
    // Freed by nobody: we cannot know when the APC has run. A few hundred bytes per launch.
    void* mem = VirtualAllocEx(proc, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem || !WriteProcessMemory(proc, mem, dll.c_str(), bytes, nullptr)) {
        err = L"cannot write into the new process: " + error_text(GetLastError());
        return false;
    }
    auto ll = reinterpret_cast<PAPCFUNC>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"));
    if (!QueueUserAPC(ll, thread, reinterpret_cast<ULONG_PTR>(mem))) {
        err = L"QueueUserAPC failed: " + error_text(GetLastError());
        return false;
    }
    return true;
}

// Runs cadence-inject32.exe for a 32-bit target. Returns its exit code (0 = success).
static DWORD run_helper32(const std::wstring& args, std::wstring& err) {
    std::wstring exe = module_dir() + L"\\cadence-inject32.exe";
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        err = L"32-bit game: cadence-inject32.exe is missing next to Cadence";
        return 1;
    }
    std::wstring cmd = L"\"" + exe + L"\" " + args;
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    STARTUPINFOW si = {sizeof(si)};
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        err = L"cannot start cadence-inject32.exe: " + error_text(GetLastError());
        return 1;
    }
    UniqueHandle hp(pi.hProcess), ht(pi.hThread);
    WaitForSingleObject(hp.get(), 15000);
    DWORD code = 1;
    GetExitCodeProcess(hp.get(), &code);
    if (code) err = L"cadence-inject32.exe failed (code " + std::to_wstring(code) + L")";
    return code;
}

static bool wait_init(proto::Shared& s, DWORD ms) {
    for (DWORD t = 0; t < ms; t += 25) {
        int st = s.status.init_state;
        if (st == proto::kInitHooked || st == proto::kInitFailed) return st == proto::kInitHooked;
        Sleep(25);
    }
    return false;
}

static std::wstring check_bitness(bool wow64) {
    if (!self_is_64() && !wow64) return L"64-bit game: use the 64-bit Cadence";
    return {};
}

// Anti-cheat starts with or before its game; after this long a scan can be trusted.
static constexpr double kSettleSeconds = 12.0;

InjectResult attach(DWORD pid, const Profile& profile, HANDLE cancel, bool may_wait) {
    InjectResult r;
    r.pid = pid;
    ScanVerdict v = scan_process(pid);
    if (v.level == AntiCheat::Installed) {
        if (!profile.single_player) {
            r.needs_confirm = true;
            r.anticheat = v.product;
            r.error = to_wide(v.reason) + L" Confirm in Cadence that you use this game for single player.";
            return r;
        }
    }
    if (v.level == AntiCheat::Installed || (v.level == AntiCheat::None && v.other_running)) {
        // A game that has just started may not have started or loaded its anti-cheat yet: look again later.
        const double age = process_age_s(pid);
        if (age >= 0 && age < kSettleSeconds) {
            if (!may_wait) { r.too_early = true; return r; }
            const DWORD ms = static_cast<DWORD>((kSettleSeconds - age) * 1000);
            if (!cancel) Sleep(ms);
            else if (WaitForSingleObject(cancel, ms) == WAIT_OBJECT_0) { r.error = L"cancelled"; return r; }
        }
        v = scan_process(pid);
        if (v.level == AntiCheat::Installed && !profile.single_player) return attach(pid, profile, cancel, may_wait);  // showed up meanwhile: ask
    }
    if (v.blocked()) { r.error = to_wide(v.reason); return r; }
    auto wow = is_wow64(pid);
    if (!wow) { r.error = L"cannot query the process: " + error_text(GetLastError()); return r; }
    if (auto e = check_bitness(*wow); !e.empty()) { r.error = e; return r; }
    std::wstring dll = hook_dll_path(*wow);
    if (GetFileAttributesW(dll.c_str()) == INVALID_FILE_ATTRIBUTES) { r.error = dll + L" not found"; return r; }

    // Already active in this game (another Cadence app/version attached first)? Loading a second
    // copy from a different folder would hook Present twice and stack two limiters, so reuse the
    // one that is there: it reads its settings from the same control block.
    if (auto mods = list_modules(pid)) {
        bool loaded_already = false;
        for (auto& m : *mods)
            if (_wcsicmp(m.c_str(), L"cadence64.dll") == 0 || _wcsicmp(m.c_str(), L"cadence32.dll") == 0) loaded_already = true;
        if (loaded_already) {
            r.block = SharedBlock::open(pid);
            if (!r.block) { r.error = L"Cadence is already loaded in this game but its control block is not accessible. Restart the game and try again"; return r; }
            publish_config(r.block->get(), to_wire(profile));
            r.process.reset(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
            r.ok = true;
            r.error = L"Cadence was already active in this game - settings applied to it";
            return r;
        }
    }

    r.block = SharedBlock::create(pid);
    if (!r.block) { r.error = L"cannot create the control block: " + error_text(GetLastError()); return r; }
    publish_config(r.block->get(), to_wire(profile));
    r.process.reset(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));

    bool loaded = false;
    if (*wow && self_is_64()) {
        loaded = run_helper32(L"attach " + std::to_wstring(pid) + L" \"" + dll + L"\"", r.error) == 0;
    } else {
        UniqueHandle proc(OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION |
                                          PROCESS_VM_WRITE | PROCESS_VM_READ, FALSE, pid));
        if (!proc) { r.error = L"cannot open the process: " + error_text(GetLastError()); return r; }
        loaded = load_library_remote(proc.get(), dll, r.error);
    }
    if (!loaded) return r;
    if (!wait_init(r.block->get(), 5000)) {
        if (r.block->get().status.init_state == proto::kInitNotLoaded) {
            r.error = L"Cadence was loaded but cannot reach its settings in this game. Start Cadence the same way as the game (both as administrator, or both not), then restart the game";
            return r;
        }
        r.error = r.block->get().status.init_state == proto::kInitFailed
                      ? L"loaded, but hooking DXGI failed (error " + std::to_wstring(r.block->get().status.last_error) + L")"
                      : L"loaded; DXGI hook not confirmed yet (non-DXGI game or still starting)";
        r.ok = r.block->get().status.init_state != proto::kInitFailed;
        return r;
    }
    r.ok = true;
    return r;
}

InjectResult launch(const std::wstring& exe, const std::wstring& args, const std::wstring& workdir,
                    const Profile& profile) {
    InjectResult r;
    ScanVerdict v = scan_executable(exe);
    if (v.blocked()) { r.error = to_wide(v.reason); return r; }
    if (v.level == AntiCheat::Installed) {
        // Cadence would be inside the game before anyone can tell whether anti-cheat will start.
        r.error = L"This game comes with " + to_wide(v.product) + L", so Cadence does not start it. Start it yourself with " +
                  to_wide(v.product) + L" turned off, then press Start here.";
        return r;
    }

    std::wstring cmd = L"\"" + exe + L"\"" + (args.empty() ? L"" : L" " + args);
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    std::wstring dir = workdir.empty() ? dir_of(exe) : workdir;
    STARTUPINFOW si = {sizeof(si)};
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(exe.c_str(), buf.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr,
                        dir.empty() ? nullptr : dir.c_str(), &si, &pi)) {
        r.error = L"cannot start " + exe + L": " + error_text(GetLastError());
        return r;
    }
    UniqueHandle hp(pi.hProcess), ht(pi.hThread);
    r.pid = pi.dwProcessId;
    auto fail = [&](const std::wstring& e) {
        r.error = e;
        TerminateProcess(hp.get(), 1);
        return std::move(r);
    };
    BOOL w = FALSE;
    IsWow64Process(hp.get(), &w);
    if (auto e = check_bitness(w != FALSE); !e.empty()) return fail(e);
    std::wstring dll = hook_dll_path(w != FALSE);
    if (GetFileAttributesW(dll.c_str()) == INVALID_FILE_ATTRIBUTES) return fail(dll + L" not found");
    r.block = SharedBlock::create(pi.dwProcessId);
    if (!r.block) return fail(L"cannot create the control block");
    publish_config(r.block->get(), to_wire(profile));

    // Early-bird APC: LoadLibraryW runs on the main thread when it first becomes alertable
    // during process initialisation, before the game's entry point.
    std::wstring err;
    bool queued = (w && self_is_64())
                      ? run_helper32(L"apc " + std::to_wstring(pi.dwProcessId) + L" " + std::to_wstring(pi.dwThreadId) +
                                         L" \"" + dll + L"\"", err) == 0
                      : queue_load_library_apc(hp.get(), ht.get(), dll, err);
    if (!queued) return fail(err);
    ResumeThread(ht.get());
    r.process.reset(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pi.dwProcessId));
    if (!wait_init(r.block->get(), 8000)) {
        int st = r.block->get().status.init_state;
        r.ok = st != proto::kInitFailed;
        r.error = st == proto::kInitNotLoaded ? L"game started; Cadence DLL did not load"
                : st == proto::kInitFailed    ? L"game started; DXGI hook failed"
                                              : L"game started; waiting for DXGI";
        return r;
    }
    r.ok = true;
    return r;
}

}  // namespace cadence::win
