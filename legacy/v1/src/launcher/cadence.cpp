// cadence.exe - launcher / injector / live control for the Cadence frame pacer.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include <math.h>
#include <vector>
#include <algorithm>
#include <string>
#include "../common/shared.h"

static void usage() {
    wprintf(
        L"Cadence frame pacer\n\n"
        L"  cadence run    [options] -- <game.exe> [game args]   launch + inject\n"
        L"  cadence attach [options] (--pid N | --name game.exe) inject into running game\n"
        L"  cadence set    [options] (--pid N | --name game.exe) change settings live\n"
        L"  cadence status [--watch] (--pid N | --name game.exe) show pacing stats\n\n"
        L"Options:\n"
        L"  --fps <n>          target frame rate (fractional ok, e.g. 59.94)\n"
        L"  --mode <m>         balanced (default) | front | latency | off\n"
        L"  --guard <us>       balanced-mode safety margin, default 300\n"
        L"  --min-spin <us>    minimum spin window, default 250\n"
        L"  --no-boost         don't raise thread priority during the final spin\n"
        L"  --no-spin          timer-only waiting (low CPU, less precise)\n"
        L"  --wait             (run) wait for the game to exit\n");
}

struct Opts {
    double fps = -1; int mode = -1; double guard = -1, min_spin = -1;
    int boost = -1, nospin = -1; DWORD pid = 0; std::wstring name; bool wait = false, watch = false;
};

static int parse_mode(const wchar_t* s) {
    if (!_wcsicmp(s, L"front")) return CADENCE_FRONT;
    if (!_wcsicmp(s, L"balanced")) return CADENCE_BALANCED;
    if (!_wcsicmp(s, L"latency") || !_wcsicmp(s, L"back")) return CADENCE_LATENCY;
    if (!_wcsicmp(s, L"off")) return CADENCE_OFF;
    return -1;
}
static const wchar_t* mode_name(int m) {
    switch (m) { case 1: return L"front"; case 2: return L"balanced"; case 3: return L"latency"; default: return L"off"; }
}

static DWORD find_pid(const std::wstring& name) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W pe = {sizeof(pe)};
    DWORD pid = 0;
    if (Process32FirstW(snap, &pe)) do {
        if (!_wcsicmp(pe.szExeFile, name.c_str())) { pid = pe.th32ProcessID; break; }
    } while (Process32NextW(snap, &pe));
    CloseHandle(snap);
    return pid;
}

static void apply_opts(CadenceShared* s, const Opts& o) {
    if (o.fps > 0) s->target_fps = o.fps;
    if (o.mode >= 0) s->mode = o.mode;
    if (o.guard >= 0) s->guard_us = o.guard;
    if (o.min_spin >= 0) s->min_spin_us = o.min_spin;
    if (o.boost == 0) s->flags &= ~CADENCE_FLAG_BOOST_SPIN;
    if (o.boost == 1) s->flags |= CADENCE_FLAG_BOOST_SPIN;
    if (o.nospin == 1) s->flags |= CADENCE_FLAG_NO_SPIN;
    if (o.nospin == 0) s->flags &= ~CADENCE_FLAG_NO_SPIN;
    MemoryBarrier();
    InterlockedIncrement(&s->config_seq);
}

// Creates (or opens) the control block for pid and returns a mapped view.
static CadenceShared* map_block(DWORD pid, bool create, HANDLE* out) {
    wchar_t name[64];
    cadence_mapping_name(pid, name, 64);
    HANDLE h = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name);
    bool fresh = false;
    if (!h && create) {
        h = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(CadenceShared), name);
        fresh = true;
    }
    if (!h) return nullptr;
    auto* s = (CadenceShared*)MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(CadenceShared));
    if (s && (fresh || s->magic != CADENCE_MAGIC)) cadence_defaults(s);
    *out = h;
    return s;
}

static std::wstring dll_path_for(HANDLE proc) {
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring dir(self);
    dir = dir.substr(0, dir.find_last_of(L"\\/") + 1);
    BOOL wow = FALSE;
    IsWow64Process(proc, &wow);
    return dir + (wow ? L"cadence32.dll" : L"cadence64.dll");
}

static bool inject(HANDLE proc) {
    BOOL self_wow = FALSE, tgt_wow = FALSE;
    IsWow64Process(GetCurrentProcess(), &self_wow);
    IsWow64Process(proc, &tgt_wow);
    if (self_wow != tgt_wow) {
        fwprintf(stderr, L"error: target is %s-bit; use %s\n", tgt_wow ? L"32" : L"64",
                 tgt_wow ? L"cadence32.exe" : L"cadence.exe (64-bit)");
        return false;
    }
    std::wstring dll = dll_path_for(proc);
    if (GetFileAttributesW(dll.c_str()) == INVALID_FILE_ATTRIBUTES) {
        fwprintf(stderr, L"error: %s not found\n", dll.c_str());
        return false;
    }
    SIZE_T bytes = (dll.size() + 1) * sizeof(wchar_t);
    void* mem = VirtualAllocEx(proc, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem || !WriteProcessMemory(proc, mem, dll.c_str(), bytes, nullptr)) {
        fwprintf(stderr, L"error: cannot write to target (%lu)\n", GetLastError());
        return false;
    }
    auto ll = (LPTHREAD_START_ROUTINE)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW");
    HANDLE th = CreateRemoteThread(proc, nullptr, 0, ll, mem, 0, nullptr);
    if (!th) {
        fwprintf(stderr, L"error: CreateRemoteThread failed (%lu). Run as the same user/elevation as the game.\n", GetLastError());
        return false;
    }
    WaitForSingleObject(th, 15000);
    DWORD code = 0;
    GetExitCodeThread(th, &code);
    CloseHandle(th);
    VirtualFreeEx(proc, mem, 0, MEM_RELEASE);
    if (!code) { fwprintf(stderr, L"error: LoadLibrary failed inside target\n"); return false; }
    return true;
}

static void wait_hooked(CadenceShared* s, DWORD ms) {
    for (DWORD t = 0; t < ms && !s->hooked; t += 50) Sleep(50);
    if (s->hooked)
        wprintf(L"cadence: hooked (%s%s) target %.3f fps, mode %s\n",
                (s->hooked & 1) ? L"DXGI/D3D11 " : L"", (s->hooked & 2) ? L"DXGI/D3D12" : L"",
                s->target_fps, mode_name(s->mode));
    else
        wprintf(L"cadence: injected; hook not confirmed yet (non-DXGI game or still initializing)\n");
}

static void print_status(CadenceShared* s) {
    LONG64 fr = s->frames; int n = (int)(fr < 600 ? fr : 600);
    std::vector<double> v;
    LONG pos = s->ring_pos;
    for (int i = 1; i <= n; i++) v.push_back(s->ring_ms[(pos - i + CADENCE_RING) % CADENCE_RING]);
    double mean = 0, var = 0, mx = 0;
    for (double x : v) mean += x;
    if (!v.empty()) mean /= v.size();
    for (double x : v) { var += (x - mean) * (x - mean); mx = std::max(mx, fabs(x - mean)); }
    double sd = v.size() > 1 ? sqrt(var / (v.size() - 1)) : 0;
    wprintf(L"target %.3f  mode %-8s  avg %.3f fps  frametime %.3f ms  sd %.4f ms  maxdev %.3f ms  "
            L"late %lld/%lld  spin %.0f us  timer-peak %.0f us  work %.2f ms\n",
            s->target_fps, mode_name(s->mode), mean > 0 ? 1000.0 / mean : 0.0, mean, sd, mx,
            s->late_frames, s->frames, s->spin_margin_us, s->oversleep_peak_us,
            s->predicted_work_us / 1000.0);
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) { usage(); return 1; }
    std::wstring cmd = argv[1];
    Opts o;
    int i = 2;
    for (; i < argc; i++) {
        std::wstring a = argv[i];
        auto next = [&]() -> const wchar_t* { return (i + 1 < argc) ? argv[++i] : L""; };
        if (a == L"--") { i++; break; }
        else if (a == L"--fps") o.fps = _wtof(next());
        else if (a == L"--mode") { o.mode = parse_mode(next()); if (o.mode < 0) { usage(); return 1; } }
        else if (a == L"--guard") o.guard = _wtof(next());
        else if (a == L"--min-spin") o.min_spin = _wtof(next());
        else if (a == L"--no-boost") o.boost = 0;
        else if (a == L"--no-spin") o.nospin = 1;
        else if (a == L"--pid") o.pid = (DWORD)_wtoi(next());
        else if (a == L"--name") o.name = next();
        else if (a == L"--wait") o.wait = true;
        else if (a == L"--watch") o.watch = true;
        else { fwprintf(stderr, L"unknown option %s\n", a.c_str()); usage(); return 1; }
    }
    if (!o.pid && !o.name.empty()) {
        o.pid = find_pid(o.name);
        if (!o.pid) { fwprintf(stderr, L"process %s not found\n", o.name.c_str()); return 2; }
    }

    if (cmd == L"run") {
        // Take the game command line verbatim from after " -- " to preserve quoting.
        const wchar_t* raw = GetCommandLineW();
        const wchar_t* p = wcsstr(raw, L" -- ");
        if (!p) { usage(); return 1; }
        std::wstring gameCmd = p + 4;
        // Working directory = the game's folder.
        std::wstring exe = gameCmd[0] == L'"' ? gameCmd.substr(1, gameCmd.find(L'"', 1) - 1)
                                              : gameCmd.substr(0, gameCmd.find(L' '));
        std::wstring dir = exe.substr(0, exe.find_last_of(L"\\/") + 1);
        STARTUPINFOW si = {sizeof(si)};
        PROCESS_INFORMATION pi = {};
        std::vector<wchar_t> buf(gameCmd.begin(), gameCmd.end());
        buf.push_back(0);
        if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr,
                            dir.empty() ? nullptr : dir.c_str(), &si, &pi)) {
            fwprintf(stderr, L"error: cannot start %s (%lu)\n", exe.c_str(), GetLastError());
            return 2;
        }
        HANDLE hm;
        CadenceShared* s = map_block(pi.dwProcessId, true, &hm);
        apply_opts(s, o);
        if (!inject(pi.hProcess)) { TerminateProcess(pi.hProcess, 1); return 3; }
        ResumeThread(pi.hThread);
        wprintf(L"cadence: started pid %lu\n", pi.dwProcessId);
        wait_hooked(s, 5000);
        if (o.wait) WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD ec = 0;
        GetExitCodeProcess(pi.hProcess, &ec);
        return o.wait ? (int)ec : 0;
    }

    if (!o.pid) { fwprintf(stderr, L"need --pid or --name\n"); return 1; }

    if (cmd == L"attach") {
        HANDLE proc = OpenProcess(PROCESS_ALL_ACCESS, FALSE, o.pid);
        if (!proc) { fwprintf(stderr, L"cannot open pid %lu (%lu)\n", o.pid, GetLastError()); return 2; }
        HANDLE hm;
        CadenceShared* s = map_block(o.pid, true, &hm);
        apply_opts(s, o);
        if (!inject(proc)) return 3;
        wait_hooked(s, 5000);
        Sleep(200);  // let the DLL take its own reference to the mapping
        return 0;
    }

    HANDLE hm;
    CadenceShared* s = map_block(o.pid, false, &hm);
    if (!s) { fwprintf(stderr, L"cadence is not loaded in pid %lu\n", o.pid); return 2; }

    if (cmd == L"set") { apply_opts(s, o); print_status(s); return 0; }
    if (cmd == L"status") {
        do { print_status(s); if (o.watch) Sleep(1000); } while (o.watch);
        return 0;
    }
    usage();
    return 1;
}
