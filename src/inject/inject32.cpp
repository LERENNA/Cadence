// cadence-inject32.exe - 32-bit helper used by the 64-bit Cadence to load cadence32.dll into
// 32-bit games (LoadLibraryW must be resolved in the 32-bit kernel32).
//   cadence-inject32 attach <pid> <dll>       remote-thread LoadLibraryW
//   cadence-inject32 apc <pid> <tid> <dll>    queue LoadLibraryW on a suspended thread
// The caller has already run the anti-cheat scan. Exit code 0 = success.
#include <windows.h>
#include <cstdio>
#include <cwchar>
#include "win/handle.h"
#include "win/inject.h"

using namespace cadence::win;

int wmain(int argc, wchar_t** argv) {
    if (argc >= 4 && !wcscmp(argv[1], L"attach")) {
        DWORD pid = static_cast<DWORD>(_wtoi(argv[2]));
        UniqueHandle p(OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION |
                                       PROCESS_VM_WRITE | PROCESS_VM_READ, FALSE, pid));
        if (!p) return 2;
        std::wstring err;
        if (!load_library_remote(p.get(), argv[3], err)) { fwprintf(stderr, L"%s\n", err.c_str()); return 3; }
        return 0;
    }
    if (argc >= 5 && !wcscmp(argv[1], L"apc")) {
        DWORD pid = static_cast<DWORD>(_wtoi(argv[2])), tid = static_cast<DWORD>(_wtoi(argv[3]));
        UniqueHandle p(OpenProcess(PROCESS_VM_OPERATION | PROCESS_VM_WRITE, FALSE, pid));
        UniqueHandle t(OpenThread(THREAD_SET_CONTEXT, FALSE, tid));
        if (!p || !t) return 2;
        std::wstring err;
        if (!queue_load_library_apc(p.get(), t.get(), argv[4], err)) { fwprintf(stderr, L"%s\n", err.c_str()); return 3; }
        return 0;
    }
    fwprintf(stderr, L"usage: cadence-inject32 attach <pid> <dll> | apc <pid> <tid> <dll>\n");
    return 1;
}
