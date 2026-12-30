// Cadence pacing engine. Platform-independent: all time is in Clock ticks.
//
// Rules that keep pacing flat:
//  1. Absolute deadlines: next = previous_deadline + period, never now + period, with the
//     fractional period kept, so wake-up error never accumulates and 144 fps averages 144.000.
//  2. A deadline missed by more than a small tolerance re-anchors the grid at "now" instead of
//     catching up with short frames: one late frame costs one long interval, not long+short.
//  3. Waiting is delegated to Clock::wait_until (timer sleep + short adaptive spin on Windows).
//
// Call before_present() right before the real Present and after_present() right after it,
// on the presenting thread. Not thread-safe; the hook serializes calls.
#pragma once
#include "clock.h"
#include "config.h"
#include "predictor.h"
#include "refresh_model.h"

namespace cadence {

enum FrameFlags : uint16_t {
    kFrameMissed = 1 << 0,     // deadline missed by more than tolerance -> grid re-anchored
    kFrameAligned = 1 << 1,    // refresh-aligned slot used
    kFrameFallback = 1 << 2,   // refresh-aligned requested, refresh model unusable -> grid
    kFramePaced = 1 << 3,      // a limiter was active for this frame
};

struct FrameTiming {
    WaitResult pre;          // wait before Present
    WaitResult post;         // wait after Present
    Ticks deadline = 0;      // Present deadline (front edge / predictive / refresh-aligned)
    double target_vblank = 0;  // refresh-aligned: the vblank this Present aims for
    uint16_t flags = 0;
};

struct PacerStats {
    int64_t frames = 0;
    int64_t missed = 0;
    double predicted_work = 0;  // ticks (predictive)
    double effective_fps = 0;   // after snapping (refresh-aligned) or 0 when off
    int refresh_divisor = 0;    // refresh-aligned: present every N-th vblank
};

class Pacer {
public:
    explicit Pacer(Clock& c) : clk_(c) {}

    // fps: the cap actually applied (for VrrOptimized the caller computes it from the refresh).
    void configure(const PacerConfig& cfg, double fps);
    void reset_grid();
    // Changes the rate without losing the grid or the learned CPU time.
    void set_fps(double fps);
    void set_sync_offset_us(double us) { offset_ = us * 1e-6 * clk_.freq(); }
    double sync_offset_us() const { return clk_.to_us(offset_); }

    void before_present(FrameTiming& ft, const RefreshEstimate* refresh = nullptr);
    void after_present(FrameTiming& ft);

    const PacerConfig& config() const { return cfg_; }
    const PacerStats& stats() const { return st_; }
    double period_ticks() const { return period_; }

private:
    void hit_grid(Ticks t, FrameTiming& ft, WaitResult& w);
    void hit_refresh(Ticks t, FrameTiming& ft, const RefreshEstimate& e);
    bool active() const { return cfg_.mode != Mode::Off && period_ > 0.0; }
    Placement placement() const {
        return cfg_.mode == Mode::RefreshAligned ? Placement::FrontEdge : cfg_.placement;
    }

    Clock& clk_;
    PacerConfig cfg_;
    double period_ = 0, guard_ = 0, tol_ = 0, offset_ = 0;
    double next_ = 0;                 // next grid deadline
    bool anchored_ = false;
    bool aligned_last_ = false;       // previous frame used a refresh slot
    double last_vblank_ = 0;          // refresh-aligned: last targeted vblank
    bool have_post_ = false;
    Ticks post_exit_ = 0;
    WorkPredictor wp_;
    PacerStats st_;
};

// Adjusts the refresh-aligned offset from display feedback: a Present that missed its target
// vblank raises the offset quickly; a long run of hits lowers it slowly (less latency).
class OffsetCalibrator {
public:
    void configure(double initial_us, double min_us = 200.0, double max_us = 8000.0) {
        offset_us_ = initial_us; min_us_ = min_us; max_us_ = max_us; streak_ = 0; delay_n_ = delay_pos_ = 0;
    }
    // Feed "the frame was shown `refreshes` vblanks after the one it targeted" (OS-reported).
    // Under DWM composition that is a constant >= 1 (compositor latch) no offset can remove, so
    // only a slip beyond the best case recently observed (min of the last 512) counts as a miss.
    void on_display_delay(int refreshes) {
        if (refreshes < 0 || refreshes > 7) return;  // stats from an unrelated present
        delay_log_[delay_pos_++ % kDelayLog] = static_cast<signed char>(refreshes);
        if (delay_n_ < kDelayLog) delay_n_++;
        signed char base = 127;
        for (int i = 0; i < delay_n_; i++) base = delay_log_[i] < base ? delay_log_[i] : base;
        on_result(refreshes <= base);
    }
    void on_result(bool hit) {
        if (!hit) { offset_us_ = clamp(offset_us_ + up_us_); streak_ = 0; misses_++; return; }
        hits_++;
        if (++streak_ >= hits_to_lower_) { offset_us_ = clamp(offset_us_ - down_us_); streak_ = 0; }
    }
    double offset_us() const { return offset_us_; }
    int64_t hits() const { return hits_; }
    int64_t misses() const { return misses_; }

private:
    double clamp(double v) const { return v < min_us_ ? min_us_ : (v > max_us_ ? max_us_ : v); }
    double offset_us_ = 1500, min_us_ = 200, max_us_ = 8000;
    double up_us_ = 250, down_us_ = 25;
    int hits_to_lower_ = 240, streak_ = 0;
    int64_t hits_ = 0, misses_ = 0;
    static constexpr int kDelayLog = 512;
    signed char delay_log_[kDelayLog] = {};
    int delay_n_ = 0, delay_pos_ = 0;
};

}  // namespace cadence
