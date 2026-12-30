// Estimates the display's vblank grid (period + phase) from observed vblank wake-ups.
//
// Input samples are times at which a thread woke from a vblank wait. They lag the real vblank
// by a non-negative, jittery wake latency, plus occasional large preemption outliers. The model:
//   1. assigns each sample a refresh index n = round((t - t_ref) / P),
//   2. fits t = a + b*n by least squares, then refits without the upper outliers,
//   3. shifts the intercept down to the 5th percentile of residuals (lower envelope), which
//      cancels most of the wake latency.
// Spread of the residuals and sample freshness give a confidence value. On a VRR display driven
// by a game, vblanks no longer follow a fixed grid: the residuals explode and the state becomes
// Unstable. That is an estimate of the display clock, not scanout control.
#pragma once
#include <cstdint>
#include <vector>
#include "clock.h"

namespace cadence {

enum class RefreshState : int32_t {
    NoSignal = 0,  // no recent vblank samples (display off, wait failing, not started)
    Learning = 1,  // collecting samples
    Locked = 2,    // stable grid, usable for alignment
    Unstable = 3,  // samples do not follow a fixed grid (VRR active, mode change, heavy load)
};

const char* to_string(RefreshState s);

struct RefreshEstimate {
    RefreshState state = RefreshState::NoSignal;
    double period = 0.0;      // ticks
    double t0 = 0.0;          // absolute tick time of one vblank on the grid
    double jitter = 0.0;      // p90-p10 of fit residuals, ticks
    double confidence = 0.0;  // 0..1
    double nominal_period = 0.0;
    int samples = 0;
    Ticks last_sample = 0;

    bool usable(double min_conf) const { return state == RefreshState::Locked && confidence >= min_conf; }
    double hz(double freq) const { return period > 0 ? freq / period : 0.0; }
    // First grid vblank at or after t.
    double next_vblank_at_or_after(double t) const;
    // Grid vblank closest to t.
    double nearest_vblank(double t) const;
};

class RefreshModel {
public:
    explicit RefreshModel(double freq);
    void set_nominal_hz(double hz);  // from the display mode; 0 = unknown
    void add_sample(Ticks t);
    void reset();
    RefreshEstimate estimate(Ticks now) const;

private:
    void refit();

    double freq_;
    double nominal_period_ = 0.0;
    std::vector<Ticks> samples_;  // ring, oldest first after compaction
    size_t max_samples_ = 360;
    RefreshEstimate fit_;
    int bad_streak_ = 0;
};

}  // namespace cadence
