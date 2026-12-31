// What a display can do, and which frame caps suit it. Pure logic: the Windows side fills in
// DisplayCaps (refresh from the display mode, VRR range from the EDID, VRR state from the driver).
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>
#include "config.h"

namespace cadence {

struct VrrRange {
    double min_hz = 0, max_hz = 0;
    bool valid() const { return min_hz > 0 && max_hz > min_hz; }
};

// VRR range a monitor declares in its EDID: HDMI Forum block, AMD FreeSync block, or (for
// continuous-frequency DisplayPort monitors) the range-limits descriptor. Empty if none.
VrrRange edid_vrr_range(const uint8_t* edid, size_t size);

enum class VrrState : int32_t {
    Unknown = 0,  // the driver gives no answer (non-NVIDIA, old driver)
    Off = 1,      // not available on this display, or switched off
    Ready = 2,    // switched on, no game is using it right now
    Active = 3,   // the refresh follows a game's frames right now
};

struct DisplayCaps {
    double hz = 0;
    bool vrr = false;
    VrrRange range;
};

struct CapOption {
    double fps = 0;
    Mode mode = Mode::Precision;
    bool best = false;  // the recommendation; exactly one, always first
};
// Recommended cap first, then sensible lower ones, highest to lowest. Empty if hz is unknown.
//  VRR:   Hz - Hz^2/3600 (the community-derived Reflex rule), then round rates inside the range.
//  Fixed: a hair below the refresh (avoids a V-Sync queue), then exact whole divisions.
std::vector<CapOption> cap_options(const DisplayCaps& d);

enum class CapFit {
    Uncapped,
    VrrBest,       // at the recommended cap
    VrrInRange,    // refresh follows the frame rate one to one
    VrrRepeated,   // below the range: the display shows each frame several times
    VrrCeiling,    // above the recommended cap: VRR can drop out
    EveryRefresh,  // fixed refresh, one frame per refresh
    EveryNth,      // fixed refresh, one frame every N refreshes
    Uneven,        // fixed refresh, not a whole division: judder
    AboveRefresh,  // more frames than the display can show
    Unknown,
};
// `repeat` receives how many refreshes each frame stays on screen (1 when not applicable).
CapFit cap_fit(const DisplayCaps& d, double fps, int* repeat = nullptr);

// Holds a cap the game can really sustain, so a VRR display's refresh stops swinging. A swinging
// refresh is what makes OLED panels flicker: their gamma shifts with the refresh rate.
//
// Sustained lateness lowers the cap to a rate most frames can meet. A few calm seconds later it goes
// straight back to the target: most slow phases are loading screens or short scenes. If that fails the
// game really is slower, and the cap climbs in small steps instead; every failure doubles the wait
// before the next try, so it does not oscillate. Single hitches and pauses are ignored.
class SteadyCap {
public:
    // vrr_min_hz: lower end of the display's VRR range, 0 = unknown. Below it the display repeats
    // frames; crossing that boundary is a jump in refresh, so the cap never rests close to it.
    void configure(double target_fps, double vrr_min_hz);
    // One presented frame: time since the previous one, and the part of it the game itself
    // needed (without the limiter's waits). Seconds. Returns true when fps() changed.
    bool on_frame(double interval_s, double busy_s);
    double fps() const { return cap_; }
    double target() const { return target_; }

private:
    bool end_window();
    bool in_band(double fps) const { return fps > band_lo_ && fps < band_hi_; }
    static constexpr int kMax = 512;
    static constexpr double kBaseHold = 5.0, kMaxHold = 240.0;
    static constexpr double kFloor = 20.0;  // below this a steady rate no longer helps
    double target_ = 0, band_lo_ = 0, band_hi_ = 0, cap_ = 0;
    float interval_[kMax] = {}, busy_[kMax] = {};
    int n_ = 0, late_ = 0, bad_ = 0, good_ = 0;
    double window_s_ = 0, since_change_ = 0, since_raise_ = 1e9, hold_ = kBaseHold;
    double since_full_ = 1e9, full_hold_ = 20;  // tries to go straight back to the target
    bool full_try_ = false;
};

}  // namespace cadence
