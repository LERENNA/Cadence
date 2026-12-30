// rtssctl.exe - read/change RivaTuner Statistics Server's global profile from scripts, through
// RTSS's own RTSSHooks64.dll profile API (the one RTSS plugins use). Used by the benchmark to
// set the comparison limit/mode and to restore the user's values afterwards.
//   rtssctl get                     global framerate limit
//   rtssctl set <fps>               set limit (0 = off) and tell RTSS to reload profiles
//   rtssctl getprop <name>          read any DWORD property, e.g. SyncLimiter
//   rtssctl setprop <name> <value>  write a DWORD property and reload
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

typedef BOOL(__cdecl* PFN_LoadProfile)(LPCSTR);
typedef BOOL(__cdecl* PFN_SaveProfile)(LPCSTR);
typedef BOOL(__cdecl* PFN_GetProp)(LPCSTR, LPBYTE, DWORD);
typedef BOOL(__cdecl* PFN_SetProp)(LPCSTR, LPBYTE, DWORD);
typedef void(__cdecl* PFN_Update)();

static void rtss_dir(char* out, DWORD n) {
    const char* keys[] = {"SOFTWARE\\WOW6432Node\\Unwinder\\RTSS", "SOFTWARE\\Unwinder\\RTSS"};
    for (const char* key : keys) {
        HKEY k;
        if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, key, 0, KEY_READ, &k) == ERROR_SUCCESS) {
            DWORD sz = n;
            LONG r = RegQueryValueExA(k, "InstallDir", nullptr, nullptr, reinterpret_cast<LPBYTE>(out), &sz);
            RegCloseKey(k);
            if (r == ERROR_SUCCESS) return;
        }
    }
    strncpy_s(out, n, "C:\\Program Files (x86)\\RivaTuner Statistics Server", _TRUNCATE);
}

int main(int argc, char** argv) {
    const char* usage = "usage: rtssctl get | set <fps> | getprop <name> | setprop <name> <value>\n";
    if (argc < 2) { std::printf("%s", usage); return 1; }
    const char* prop = "FramerateLimit";
    const char* value = nullptr;
    if (!strcmp(argv[1], "get")) {
    } else if (!strcmp(argv[1], "set") && argc >= 3) {
        value = argv[2];
    } else if (!strcmp(argv[1], "getprop") && argc >= 3) {
        prop = argv[2];
    } else if (!strcmp(argv[1], "setprop") && argc >= 4) {
        prop = argv[2];
        value = argv[3];
    } else {
        std::printf("%s", usage);
        return 1;
    }

    char dir[MAX_PATH], path[MAX_PATH];
    rtss_dir(dir, MAX_PATH);
    std::snprintf(path, MAX_PATH, "%s\\%s", dir, sizeof(void*) == 8 ? "RTSSHooks64.dll" : "RTSSHooks.dll");
    HMODULE m = LoadLibraryA(path);
    if (!m) { std::fprintf(stderr, "cannot load %s (%lu)\n", path, GetLastError()); return 2; }
    auto load = reinterpret_cast<PFN_LoadProfile>(GetProcAddress(m, "LoadProfile"));
    auto save = reinterpret_cast<PFN_SaveProfile>(GetProcAddress(m, "SaveProfile"));
    auto getp = reinterpret_cast<PFN_GetProp>(GetProcAddress(m, "GetProfileProperty"));
    auto setp = reinterpret_cast<PFN_SetProp>(GetProcAddress(m, "SetProfileProperty"));
    auto upd = reinterpret_cast<PFN_Update>(GetProcAddress(m, "UpdateProfiles"));
    if (!load || !save || !getp || !setp || !upd) { std::fprintf(stderr, "RTSSHooks exports missing\n"); return 3; }

    load("");  // "" = Global profile
    DWORD v = 0;
    if (!value) {
        if (!getp(prop, reinterpret_cast<LPBYTE>(&v), sizeof(v))) { std::fprintf(stderr, "unknown property %s\n", prop); return 4; }
        std::printf("%lu\n", v);
        return 0;
    }
    v = static_cast<DWORD>(std::atoi(value));
    if (!setp(prop, reinterpret_cast<LPBYTE>(&v), sizeof(v))) { std::fprintf(stderr, "SetProfileProperty(%s) failed\n", prop); return 4; }
    save("");
    upd();
    DWORD check = 0;
    load("");
    getp(prop, reinterpret_cast<LPBYTE>(&check), sizeof(check));
    std::printf("RTSS global %s = %lu\n", prop, check);
    if (check != v) {
        // RTSS keeps its profiles under Program Files: without admin rights SaveProfile fails
        // silently and the value never reaches RTSS.
        std::fprintf(stderr, "error: RTSS did not store %s=%lu (profile folder not writable?). Run elevated.\n", prop, v);
        return 5;
    }
    return 0;
}
