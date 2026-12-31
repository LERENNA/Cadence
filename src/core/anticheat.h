// Decides whether Cadence may load into a game. Pure logic; win/process.h gathers the inputs.
//
// What counts is whether anti-cheat is RUNNING, not whether it is installed: many single-player
// games ship with anti-cheat for their online part and run without it in story mode.
//   None       nothing found: load.
//   Installed  its files are there but it is not running: load once the user has confirmed that
//              this game is used for single player (Profile::single_player).
//   Active     it is running, the process cannot be inspected, or the title is online-only:
//              refuse, always. Loading into a game with live anti-cheat gets accounts banned.
#pragma once
#include <string>
#include <vector>

namespace cadence {

struct ScanInput {
    std::string exe_name;                  // e.g. "r5apex.exe"
    std::vector<std::string> modules;      // loaded module file names (empty before launch)
    std::vector<std::string> dir_entries;  // names in the exe folder and up to four parents
    std::string parent_name;               // parent process file name
    std::vector<std::string> processes;    // names of all running processes (empty before launch)
    bool unreadable = false;               // the running process does not let itself be inspected
};

enum class AntiCheat { None, Installed, Active };

struct ScanVerdict {
    AntiCheat level = AntiCheat::None;
    std::string product;  // e.g. "BattlEye"
    std::string reason;   // for the user, empty for None
    bool other_running = false;  // some anti-cheat runs on this PC, though nothing ties it to this game
    bool blocked() const { return level == AntiCheat::Active; }
};

ScanVerdict scan_for_anticheat(const ScanInput& in);

}  // namespace cadence
