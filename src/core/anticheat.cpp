#include "anticheat.h"
#include <algorithm>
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
    {"eosac", "Easy Anti-Cheat"},
    {"beclient", "BattlEye"},
    {"bedaisy", "BattlEye"},
    {"beservice", "BattlEye"},  // runs only while a protected game does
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
    {"start_protected_game", "Easy Anti-Cheat"},
    {"xhunter", "XIGNCODE3"},
    {"ricochet", "Ricochet (Call of Duty)"},
};

// Online-only titles, and titles whose protection is always on and may not be visible from outside
// (VAC trusted mode, kernel anti-cheat loaded from elsewhere, server-side detection).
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

// How to start a game without its anti-cheat, where the publisher offers a switch.
std::string how_to_turn_off(const std::string& exe) {
    if (starts_with(exe, "gta5") || starts_with(exe, "playgtav"))
        return " In Steam or Epic, add -nobattleye to the launch options. In the Rockstar launcher, switch BattlEye off in the game's settings.";
    return " Start the game without it, if it offers that, and try again.";
}

ScanVerdict running(const std::string& product, const std::string& exe) {
    return {AntiCheat::Active, product, product + " is running, so Cadence stays out of this game." + how_to_turn_off(exe)};
}

}  // namespace

ScanVerdict scan_for_anticheat(const ScanInput& in) {
    std::string why;
    const std::string exe = lower(in.exe_name);
    const auto* mb = std::begin(kModuleMarkers);
    const auto* me = std::end(kModuleMarkers);
    if (match(exe, std::begin(kProtectedExes), std::end(kProtectedExes), why))
        return {AntiCheat::Active, why, "This is an online game with permanent protection (" + why + "). Cadence cannot be used with it."};
    for (const auto& m : in.modules) if (match(lower(m), mb, me, why)) return running(why, exe);
    if (match(lower(in.parent_name), mb, me, why)) return running(why, exe);

    std::vector<std::string> installed;  // a game can ship more than one
    for (const auto& e : in.dir_entries)
        if (match(lower(e), mb, me, why) && std::find(installed.begin(), installed.end(), why) == installed.end()) installed.push_back(why);
    // Anti-cheat that protects from outside the game: its service, or BattlEye's "<game>_BE.exe".
    const std::string stem = exe.substr(0, exe.rfind('.'));
    bool other = false;
    for (const auto& p : in.processes) {
        const std::string n = lower(p);
        if (!stem.empty() && n == stem + "_be.exe") return running("BattlEye", exe);
        if (!match(n, mb, me, why)) continue;
        if (std::find(installed.begin(), installed.end(), why) != installed.end()) return running(why, exe);
        other = true;
    }
    if (in.unreadable) {
        if (!installed.empty()) return running(installed.front(), exe);
        return {AntiCheat::Active, "", "Windows does not let Cadence look at this program. It is protected, or it runs as administrator."};
    }
    if (!installed.empty())
        return {AntiCheat::Installed, installed.front(), installed.front() + " is installed with this game, but it is not running.", other};
    return {AntiCheat::None, "", "", other};
}

}  // namespace cadence
