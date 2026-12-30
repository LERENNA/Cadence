#include "anticheat.h"
#include <string_view>

namespace cadence {

namespace {

std::string lower(std::string_view s) {
    std::string r(s);
    for (char& c : r) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return r;
}

bool starts_with(const std::string& s, std::string_view p) { return s.rfind(p, 0) == 0; }

struct Marker {
    std::string_view prefix;
    std::string_view product;
};

// Loaded-module and file-name prefixes (lower case).
constexpr Marker kModuleMarkers[] = {
    {"easyanticheat", "Easy Anti-Cheat"},
    {"eosac", "Easy Anti-Cheat (EOS)"},
    {"beclient", "BattlEye"},
    {"bedaisy", "BattlEye"},
    {"battleye", "BattlEye"},
    {"vgk", "Riot Vanguard"},
    {"vgc", "Riot Vanguard"},
    {"faceit", "FACEIT"},
    {"esea", "ESEA"},
    {"ace-base", "Tencent ACE"},
    {"acebase", "Tencent ACE"},
    {"sguard", "Tencent ACE"},
    {"xigncode", "XIGNCODE3"},
    {"x3.xem", "XIGNCODE3"},
    {"npgg", "nProtect GameGuard"},
    {"gameguard", "nProtect GameGuard"},
    {"gamemon", "nProtect GameGuard"},
    {"mhyprot", "miHoYo protection"},
    {"eaanticheat", "EA Javelin Anti-Cheat"},
    {"eaac", "EA Javelin Anti-Cheat"},
    {"pbcl", "PunkBuster"},
    {"pbsvc", "PunkBuster"},
    {"equ8", "EQU8"},
    {"start_protected_game", "Easy Anti-Cheat launcher"},
    {"xhunter", "XIGNCODE3"},
    {"ricochet", "Ricochet (Call of Duty)"},
};

// Titles known to forbid third-party DLLs even without a detectable module (VAC trusted mode,
// kernel anti-cheat loaded from elsewhere, server-side detection).
constexpr Marker kProtectedExes[] = {
    {"valorant", "Riot Vanguard"},
    {"leagueoflegends", "Riot Vanguard"},
    {"league of legends", "Riot Vanguard"},
    {"cs2.exe", "VAC / CS2 Trusted Mode"},
    {"csgo.exe", "VAC"},
    {"dota2.exe", "VAC"},
    {"project8.exe", "VAC (Deadlock)"},
    {"r5apex", "Easy Anti-Cheat (Apex Legends)"},
    {"fortniteclient", "Easy Anti-Cheat / BattlEye (Fortnite)"},
    {"robloxplayerbeta", "Hyperion (Roblox)"},
    {"cod.exe", "Ricochet (Call of Duty)"},
    {"cod24", "Ricochet (Call of Duty)"},
    {"modernwarfare", "Ricochet (Call of Duty)"},
    {"blackops", "Ricochet (Call of Duty)"},
    {"destiny2", "BattlEye (Destiny 2)"},
    {"tslgame", "BattlEye (PUBG)"},
    {"rainbowsix", "BattlEye (Rainbow Six Siege)"},
    {"overwatch", "Blizzard anti-cheat"},
    {"eldenring", "Easy Anti-Cheat"},
    {"thefinals", "Easy Anti-Cheat"},
    {"bf2042", "EA Javelin Anti-Cheat"},
    {"marvel-win64", "NetEase anti-cheat"},
    {"deltaforce", "Tencent ACE"},
};

bool match(const std::string& name, const Marker* begin, const Marker* end, std::string& why) {
    for (const Marker* m = begin; m != end; ++m) {
        if (starts_with(name, m->prefix)) { why = std::string(m->product); return true; }
    }
    return false;
}

}  // namespace

ScanVerdict scan_for_anticheat(const ScanInput& in) {
    ScanVerdict v;
    std::string why;
    const std::string exe = lower(in.exe_name);
    if (match(exe, std::begin(kProtectedExes), std::end(kProtectedExes), why)) {
        v = {true, why + ": known protected title (" + in.exe_name + ")"};
        return v;
    }
    for (const auto& m : in.modules) {
        if (match(lower(m), std::begin(kModuleMarkers), std::end(kModuleMarkers), why)) {
            v = {true, why + ": module " + m + " is loaded"};
            return v;
        }
    }
    for (const auto& e : in.dir_entries) {
        if (match(lower(e), std::begin(kModuleMarkers), std::end(kModuleMarkers), why)) {
            v = {true, why + ": found " + e + " next to the game"};
            return v;
        }
    }
    if (match(lower(in.parent_name), std::begin(kModuleMarkers), std::end(kModuleMarkers), why)) {
        v = {true, why + ": started by " + in.parent_name};
        return v;
    }
    return v;
}

}  // namespace cadence
