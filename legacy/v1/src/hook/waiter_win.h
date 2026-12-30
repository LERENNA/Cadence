// Hybrid precise waiter for Windows: high-resolution waitable timer for the bulk of the
// wait, then a QPC spin for the last stretch. The spin margin adapts to the timer's
// observed oversleep so we never wake late, but don't burn more CPU than needed.
#pragma once
#include <windows.h>
#include <immintrin.h>
#include "pacer.h"

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace cadence {

class WinClock : public Clock {
public:
    WinClock() {
        LARGE_INTEGER f; QueryPerformanceFrequency(&f);
        freq = (double)f.QuadPart;
        timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                        TIMER_ALL_ACCESS);
        if (!timer_) {
            // Pre-1803 fallback: classic timer with 1 ms system resolution.
            timeBeginPeriod_ = true;
            HMODULE w = LoadLibraryW(L"winmm.dll");
            if (w) {
                auto tbp = (UINT(WINAPI*)(UINT))GetProcAddress(w, "timeBeginPeriod");
                if (tbp) tbp(1);
            }
            timer_ = CreateWaitableTimerW(nullptr, FALSE, nullptr);
        }
        peak_ = 0.0;
        set_min_spin_us(250.0);
    }
    ~WinClock() { if (timer_) CloseHandle(timer_); }

    void set_min_spin_us(double us) { min_spin_ = us * 1e-6 * freq; }
    void set_flags(int boost, int nospin) { boost_ = boost; nospin_ = nospin; }
    double margin_us() const { return margin() * 1e6 / freq; }
    double peak_us() const { return peak_ * 1e6 / freq; }

    int64_t now() override {
        LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart;
    }

    void wait_until(int64_t target) override {
        int64_t t = now();
        const double m = nospin_ ? 0.0 : margin();
        // Timer phase.
        while ((double)(target - t) > m + 0.00005 * freq) {
            double sleep_ticks = (double)(target - t) - m;
            LARGE_INTEGER due;
            due.QuadPart = -(LONGLONG)(sleep_ticks * 1e7 / freq);  // 100 ns units, relative
            if (due.QuadPart >= 0) break;
            if (!SetWaitableTimerEx(timer_, &due, 0, nullptr, nullptr, nullptr, 0)) break;
            WaitForSingleObject(timer_, INFINITE);
            int64_t t2 = now();
            double over = (double)(t2 - t) - sleep_ticks;  // how late the timer fired
            if (over < 0) over = 0;
            peak_ = (over > peak_) ? over : peak_ * 0.985;  // decaying peak
            t = t2;
            if (nospin_) break;
        }
        if (nospin_) return;
        // Spin phase.
        int prev = 0;
        if (boost_) {
            HANDLE th = GetCurrentThread();
            prev = GetThreadPriority(th);
            SetThreadPriority(th, THREAD_PRIORITY_TIME_CRITICAL);
        }
        while (now() < target) _mm_pause();
        if (boost_) SetThreadPriority(GetCurrentThread(), prev);
    }

private:
    double margin() const {
        double m = peak_ * 1.25 + min_spin_;
        double cap = 0.004 * freq;  // never spin more than 4 ms
        return m > cap ? cap : m;
    }
    HANDLE timer_ = nullptr;
    bool timeBeginPeriod_ = false;
    double peak_ = 0, min_spin_ = 0;
    int boost_ = 1, nospin_ = 0;
};

}  // namespace cadence
