#include "waiter.h"
#include <immintrin.h>
#include <timeapi.h>
#include <algorithm>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace cadence::win {

// No single wait is longer than this, whatever the settings say: a wait cannot be interrupted, and a game that does not
// present for seconds looks frozen. (1 FPS, the lowest rate, needs one second.)
static constexpr double kMaxWaitS = 1.1;

WinWaiter::WinWaiter() {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    freq_ = static_cast<double>(f.QuadPart);
    timer_.reset(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS));
    high_res_ = static_cast<bool>(timer_);
    if (!timer_) timer_.reset(CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS));  // pre-1803
    configure(WaitConfig{}, 0.0);
}

WinWaiter::~WinWaiter() {
    if (legacy_period_) timeEndPeriod(1);
}

void WinWaiter::configure(const WaitConfig& w, double period_ticks) {
    method_ = w.method;
    min_spin_ = w.min_spin_us * 1e-6 * freq_;
    max_spin_ = w.max_spin_us * 1e-6 * freq_;
    boost_ = w.boost_priority;
    period_ = period_ticks;
    // The "conventional limiter" baseline uses Sleep() at 1 ms resolution. Since Windows 10 2004
    // timeBeginPeriod only affects the calling process.
    bool want_legacy = method_ == WaitMethod::LegacySleep;
    if (want_legacy && !legacy_period_) legacy_period_ = timeBeginPeriod(1) == TIMERR_NOERROR;
    if (!want_legacy && legacy_period_) { timeEndPeriod(1); legacy_period_ = false; }
}

Ticks WinWaiter::now() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

double WinWaiter::margin() const {
    double cap = max_spin_;
    if (period_ > 0) cap = std::min(cap, 0.25 * period_);
    double m = peak_ + 50e-6 * freq_;
    m = std::max(m, min_spin_);
    return std::min(m, std::max(cap, 0.0));
}

void WinWaiter::record_oversleep(double ticks) {
    over_[over_pos_] = static_cast<float>(std::max(0.0, ticks));
    over_pos_ = (over_pos_ + 1) % static_cast<int>(over_.size());
    if (over_n_ < static_cast<int>(over_.size())) over_n_++;
    // The spin window covers the *maximum* oversleep of the last 128 wakes, not a percentile:
    // with a p99 window, 1 % of wakes land after the deadline by construction (measured in
    // paceprobe: 0.1-0.35 ms late presents). A new maximum raises it immediately; it falls once
    // the sample ages out (~2 s at 60 fps). Cost is bounded by the max_spin / 25 % cap.
    if (ticks > peak_) peak_ = ticks;
    if (++since_update_ >= 16) {
        since_update_ = 0;
        peak_ = *std::max_element(over_.begin(), over_.begin() + over_n_);
    }
}

WaitResult WinWaiter::wait_until_coarse(Ticks target) {
    WaitResult r;
    if (method_ == WaitMethod::LegacySleep) return wait_until(target);
    const Ticks start = now();
    target = std::min(target, start + static_cast<Ticks>(kMaxWaitS * freq_));
    // Aim early by the expected oversleep so the wake-up lands near (mostly before) the target.
    const double early = peak_ + 50e-6 * freq_;
    const double sleep_ticks = static_cast<double>(target - start) - early;
    if (sleep_ticks < 50e-6 * freq_) return r;
    LARGE_INTEGER due;
    due.QuadPart = -static_cast<LONGLONG>(sleep_ticks * 1e7 / freq_);
    if (due.QuadPart < 0 && SetWaitableTimerEx(timer_.get(), &due, 0, nullptr, nullptr, nullptr, 0)) {
        WaitForSingleObject(timer_.get(), INFINITE);
        Ticks t2 = now();
        record_oversleep(static_cast<double>(t2 - start) - sleep_ticks);
        r.slept = t2 - start;
    }
    return r;
}

WaitResult WinWaiter::wait_until(Ticks target) {
    WaitResult r;
    Ticks t = now();
    if (t >= target) return r;
    const Ticks start = t;
    target = std::min(target, start + static_cast<Ticks>(kMaxWaitS * freq_));

    if (method_ == WaitMethod::LegacySleep) {
        // Conventional limiter: sleep in whole milliseconds, no spin. Typically wakes late.
        while (t < target) {
            double rem_ms = static_cast<double>(target - t) * 1e3 / freq_;
            Sleep(static_cast<DWORD>(std::max(1.0, rem_ms)));
            t = now();
        }
        r.slept = t - start;
        return r;
    }

    const double m = (method_ == WaitMethod::TimerOnly) ? 0.0 : margin();
    const double min_sleep = 50e-6 * freq_;
    while (static_cast<double>(target - t) > m + min_sleep) {
        double sleep_ticks = static_cast<double>(target - t) - m;
        LARGE_INTEGER due;
        due.QuadPart = -static_cast<LONGLONG>(sleep_ticks * 1e7 / freq_);  // relative, 100 ns units
        if (due.QuadPart >= 0) break;
        if (!SetWaitableTimerEx(timer_.get(), &due, 0, nullptr, nullptr, nullptr, 0)) break;
        WaitForSingleObject(timer_.get(), INFINITE);
        Ticks t2 = now();
        record_oversleep(static_cast<double>(t2 - t) - sleep_ticks);
        t = t2;
        if (method_ == WaitMethod::TimerOnly) break;
    }
    r.slept = t - start;
    if (method_ == WaitMethod::TimerOnly || t >= target) return r;

    int prev = THREAD_PRIORITY_ERROR_RETURN;
    if (boost_) {
        prev = GetThreadPriority(GetCurrentThread());
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    }
    Ticks spin_start = now();
    while (now() < target) _mm_pause();
    r.spun = now() - spin_start;
    if (boost_ && prev != THREAD_PRIORITY_ERROR_RETURN) SetThreadPriority(GetCurrentThread(), prev);
    return r;
}

}  // namespace cadence::win
