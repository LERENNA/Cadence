// Abstract time source + precise waiter. QPC-backed on Windows (win/waiter.h), simulated in tests.
#pragma once
#include <cstdint>

namespace cadence {

using Ticks = int64_t;

// How a wait was spent, for CPU-overhead accounting.
struct WaitResult {
    Ticks slept = 0;  // blocked in the OS timer
    Ticks spun = 0;   // busy-waiting on the clock
    WaitResult& operator+=(const WaitResult& o) { slept += o.slept; spun += o.spun; return *this; }
};

class Clock {
public:
    virtual ~Clock() = default;
    virtual Ticks now() = 0;
    // Returns no earlier than `t` (may return slightly late). Returns at once if `t` is past.
    virtual WaitResult wait_until(Ticks t) = 0;
    // Low-CPU wait for deadlines that tolerate imprecision: may return somewhat *before* `t`
    // (by about the timer's recent oversleep) and never spins. Default: same as wait_until.
    virtual WaitResult wait_until_coarse(Ticks t) { return wait_until(t); }
    double freq() const { return freq_; }  // ticks per second
    Ticks from_us(double us) const { return static_cast<Ticks>(us * 1e-6 * freq_); }
    double to_us(double ticks) const { return ticks * 1e6 / freq_; }
    double to_ms(double ticks) const { return ticks * 1e3 / freq_; }

protected:
    double freq_ = 1.0;
};

}  // namespace cadence
