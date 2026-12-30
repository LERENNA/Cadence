// rtssctl.exe - set RivaTuner Statistics Server's framerate limit from scripts,
// through RTSS's own RTSSHooks64.dll profile API (the same one RTSS plugins use).
//   rtssctl get            prints current global limit
//   rtssctl set <fps>      sets global limit (0 = off) and tells RTSS to reload
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

typedef BOOL(__cdecl* PFN_LoadProfile)(LPCSTR);
typedef BOOL(__cdecl* PFN_SaveProfile)(LPCSTR);
typedef BOOL(__cdecl* PFN_GetProp)(LPCSTR, LPBYTE, DWORD);
typedef BOOL(__cdecl* PFN_SetProp)(LPCSTR, LPBYTE, DWORD);
typedef void(__cdecl* PFN_Update)();

static bool rtss_dir(char* out, DWORD n) {
    HKEY k;
    const char* keys[] = {"SOFTWARE\\WOW6432Node\\Unwinder\\RTSS", "SOFTWARE\\Unwinder\\RTSS"};
    for (const char* key : keys) {
        if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, key, 0, KEY_READ, &k) == ERROR_SUCCESS) {
            DWORD sz = n;
            LONG r = RegQueryValueExA(k, "InstallDir", nullptr, nullptr, (LPBYTE)out, &sz);
            RegCloseKey(k);
            if (r == ERROR_SUCCESS) return true;
        }
    }
    strncpy(out, "C:\\Program Files (x86)\\RivaTuner Statistics Server", n);
    return true;
}

int main(int argc, char** argv) {
    if (argc < 2) { printf("usage: rtssctl get | set <fps>\n"); return 1; }
    char dir[MAX_PATH], path[MAX_PATH];
    rtss_dir(dir, MAX_PATH);
    snprintf(path, MAX_PATH, "%s\\%s", dir, sizeof(void*) == 8 ? "RTSSHooks64.dll" : "RTSSHooks.dll");
    HMODULE m = LoadLibraryA(path);
    if (!m) { fprintf(stderr, "cannot load %s (%lu)\n", path, GetLastError()); return 2; }
    auto load = (PFN_LoadProfile)GetProcAddress(m, "LoadProfile");
    auto save = (PFN_SaveProfile)GetProcAddress(m, "SaveProfile");
    auto getp = (PFN_GetProp)GetProcAddress(m, "GetProfileProperty");
    auto setp = (PFN_SetProp)GetProcAddress(m, "SetProfileProperty");
    auto upd = (PFN_Update)GetProcAddress(m, "UpdateProfiles");
    if (!load || !save || !getp || !setp || !upd) { fprintf(stderr, "RTSSHooks exports missing\n"); return 3; }

    load("");  // "" = Global profile
    DWORD limit = 0;
    if (!strcmp(argv[1], "get")) {
        getp("FramerateLimit", (LPBYTE)&limit, sizeof(limit));
        printf("%lu\n", limit);
        return 0;
    }
    if (!strcmp(argv[1], "set") && argc >= 3) {
        limit = (DWORD)atoi(argv[2]);
        if (!setp("FramerateLimit", (LPBYTE)&limit, sizeof(limit))) { fprintf(stderr, "SetProfileProperty failed\n"); return 4; }
        save("");
        upd();
        DWORD check = 0;
        load("");
        getp("FramerateLimit", (LPBYTE)&check, sizeof(check));
        printf("RTSS global framerate limit = %lu\n", check);
        return check == limit ? 0 : 5;
    }
    printf("usage: rtssctl get | set <fps>\n");
    return 1;
}
