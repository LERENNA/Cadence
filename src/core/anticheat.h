// Detects games protected by anti-cheat so Cadence refuses to inject into them.
// Pure matching logic; the Windows layer gathers the inputs (win/process.h).
//
// The policy is deliberately one-sided: a false positive only means "use the game's own
// limiter / the driver limiter instead"; a false negative could get a user banned.
#pragma once
#include <string>
#include <vector>

namespace cadence {

struct ScanInput {
    std::string exe_name;                // e.g. "r5apex.exe"
    std::vector<std::string> modules;    // loaded module file names (may be empty pre-launch)
    std::vector<std::string> dir_entries;  // names in the exe folder and up to two parents
    std::string parent_name;             // parent process file name
};

struct ScanVerdict {
    bool protected_game = false;
    std::string reason;  // human-readable, empty if not protected
};

ScanVerdict scan_for_anticheat(const ScanInput& in);

}  // namespace cadence
