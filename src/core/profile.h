// Per-game profiles, persisted as a small INI file (UTF-8). One [profile] section per game:
//
//   [profile]
//   exe = Game.exe          ; match key (case-insensitive file name)
//   name = My Game
//   mode = precision        ; off | precision | refresh | vrr
//   placement = predictive  ; front | back | predictive
//   fps = 60
//   ...
#pragma once
#include <string>
#include <string_view>
#include <vector>
#include "config.h"

namespace cadence {

struct Profile {
    std::string exe;   // file name, e.g. "game.exe" (match key)
    std::string name;  // display name
    std::string path;  // full path for "Launch" (optional)
    std::string args;  // launch arguments (optional)
    bool auto_attach = false;
    bool single_player = false;  // confirmed by the user: load although anti-cheat is installed (not running)
    PacerConfig pacer;
    WaitConfig wait;
    Headroom headroom = Headroom::Auto;
    double headroom_fps = 3.0;
    bool steady = false;        // lower the cap to what the game can sustain (see SteadyCap)
    int fg_multiplier = 0;      // FrameGen: 0 = ask the driver, else 2..6
    bool reflex_boost = false;  // Reflex: keep GPU clocks up
    int max_frame_latency = 0;  // D3D11 only; 0 = leave the game's value alone
    // Diagnostics (A/B testing of the hook's own per-frame side effects).
    bool frame_stats = true;    // sample DXGI frame statistics after Present (display feedback)
    bool power_optout = true;   // opt the game process out of power/timer throttling (at load)

    // FPS the limiter applies for this profile on a display with `refresh_hz`.
    double effective_fps(double refresh_hz) const;
};

Profile default_profile();

class ProfileSet {
public:
    std::vector<Profile> profiles;

    Profile* find(std::string_view exe);
    const Profile* find(std::string_view exe) const;
    // Adds or replaces (by exe) every profile from `other`. Returns how many were imported.
    int merge(const ProfileSet& other);
    bool remove(std::string_view exe);

    std::string serialize() const;
    static ProfileSet parse(std::string_view text, std::vector<std::string>* errors = nullptr);
};

// Forces every number into the range the app offers. Values from files, the command line or an older
// version must never make a game wait for minutes.
void sanitize(Profile& p);
std::string serialize_profile(const Profile& p);
bool iequals(std::string_view a, std::string_view b);

}  // namespace cadence
