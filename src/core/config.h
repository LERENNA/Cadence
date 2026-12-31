// Pacing modes and their settings. Shared by the hook, the CLI, the GUI and profiles.
#pragma once
#include <cstdint>
#include <optional>
#include <string_view>

namespace cadence {

enum class Mode : int32_t {
    Off = 0,             // uncapped: telemetry only (benchmark baseline)
    Precision = 1,       // deadline grid at a fixed FPS
    RefreshAligned = 2,  // experimental: presents placed relative to the measured vblank
    VrrOptimized = 3,    // precision limiter at (VRR ceiling - headroom)
    FrameGen = 4,        // fps = output rate; with the game's Reflex, rendered frames are limited to fps / multiplier
    Reflex = 5,          // precision limiter plus NVIDIA Reflex, which keeps the render queue empty
};

// Where the precision limiter waits relative to Present.
enum class Placement : int32_t {
    FrontEdge = 0,   // wait before Present: Present calls on the grid (RTSS front edge equivalent)
    BackEdge = 1,    // wait after Present: frame starts on the grid
    Predictive = 2,  // just-in-time release after Present + small guard before it
};

enum class WaitMethod : int32_t {
    Hybrid = 0,       // high-resolution timer, then a short adaptive spin (default)
    TimerOnly = 1,    // high-resolution timer only: lowest CPU, less precise
    LegacySleep = 2,  // Sleep() with 1 ms granularity: the "conventional limiter" baseline
};

enum class Headroom : int32_t {
    Auto = 0,   // Reflex-style: cap = Hz - Hz^2/3600
    Fixed = 1,  // cap = Hz - headroom_fps
};

struct PacerConfig {
    Mode mode = Mode::Off;
    // Default: predictive. Measured on paceprobe it matched front edge's Present precision at
    // ~6.5-7 ms frame start -> Present instead of a full frame, at the same CPU cost.
    Placement placement = Placement::Predictive;
    double fps = 60.0;
    double guard_us = 300.0;            // predictive: margin left before the Present deadline
    double predictor_decay_us = 20.0;   // predictive: max drop of the work estimate per frame
    double sync_offset_us = 1500.0;     // refresh-aligned: Present this long before the vblank
    bool auto_offset = true;            // refresh-aligned: calibrate offset from display feedback
    double min_confidence = 0.6;        // refresh-aligned: below this, fall back to the grid
};

struct WaitConfig {
    WaitMethod method = WaitMethod::Hybrid;
    double min_spin_us = 200.0;  // spin window floor
    double max_spin_us = 1000.0; // spin window ceiling (also limited to 25% of the period)
    bool boost_priority = false; // raise thread priority during the spin
};

// Frame cap for VRR displays. Returns 0 if refresh is unknown.
inline double vrr_cap_fps(double refresh_hz, Headroom h, double headroom_fps) {
    if (refresh_hz <= 0.0) return 0.0;
    double cap = (h == Headroom::Auto) ? refresh_hz - refresh_hz * refresh_hz / 3600.0
                                       : refresh_hz - headroom_fps;
    return cap < 1.0 ? 1.0 : cap;
}

const char* to_string(Mode m);
const char* to_string(Placement p);
const char* to_string(WaitMethod w);
const char* to_string(Headroom h);
std::optional<Mode> parse_mode(std::string_view s);
std::optional<Placement> parse_placement(std::string_view s);
std::optional<WaitMethod> parse_wait_method(std::string_view s);
std::optional<Headroom> parse_headroom(std::string_view s);

}  // namespace cadence
