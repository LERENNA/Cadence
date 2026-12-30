// Precise QPC-based waiter.
//
// Hybrid method: a high-resolution waitable timer (CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, no
// global timer-resolution change) sleeps until `margin` before the deadline, then the thread
// spins on QPC for the rest. The margin tracks the peak recent timer oversleep (+50 us),
// clamped to [min_spin, min(max_spin, 25% of the frame period)], so the spin is short when
// the system is quiet and never approaches a full frame.
#pragma once
#include <array>
#include "core/clock.h"
#include "core/config.h"
#include "handle.h"

namespace cadence::win {

class WinWaiter final : public Clock {
public:
    WinWaiter();
    ~WinWaiter() override;
    WinWaiter(const WinWaiter&) = delete;
    WinWaiter& operator=(const WinWaiter&) = delete;

    // period_ticks: current frame period (0 = unknown) - bounds the spin window.
    void configure(const WaitConfig& w, double period_ticks);

    Ticks now() override;
    WaitResult wait_until(Ticks target) override;
    WaitResult wait_until_coarse(Ticks target) override;

    double margin_us() const { return to_us(margin()); }
    double timer_peak_us() const { return to_us(peak_); }
    bool high_resolution() const { return high_res_; }

private:
    double margin() const;
    void record_oversleep(double ticks);

    UniqueHandle timer_;
    bool high_res_ = false;
    bool legacy_period_ = false;  // timeBeginPeriod(1) active (LegacySleep only)
    WaitMethod method_ = WaitMethod::Hybrid;
    double min_spin_ = 0, max_spin_ = 0, period_ = 0;
    bool boost_ = false;
    std::array<float, 128> over_{};
    int over_n_ = 0, over_pos_ = 0, since_update_ = 0;
    double peak_ = 0;
};

}  // namespace cadence::win
