// Cadence pacing core. Platform-independent: all time is in clock ticks supplied by
// a Clock (QPC on Windows, a simulated clock in tests).
//
// Design rules (what makes pacing flat):
//  1. Absolute deadlines on a fixed grid: next = previous_deadline + period, never
//     now + period. Wake-up error never accumulates into the cadence.
//  2. Fractional period kept in double ticks, so 144 fps averages exactly 144.000.
//  3. Miss handling re-anchors the grid instead of "catching up" with short frames:
//     one late frame costs one long interval, not a long+short pair.
//  4. Waiting = high-resolution timer sleep up to an *adaptive* margin before the
//     deadline, then a QPC spin for the last few hundred microseconds (see waiter).
//  5. Balanced mode predicts the game's CPU work per frame (peak of recent frames)
//     and releases the game thread just in time, so the pre-Present wait is tiny:
//     front-edge present precision with much less input latency.
#pragma once
#include <stdint.h>
#include <string.h>
#include <algorithm>

namespace cadence {

struct Clock {
    virtual ~Clock() {}
    virtual int64_t now() = 0;
    virtual void wait_until(int64_t t) = 0;  // precise wait; may return slightly late
    double freq = 1.0;                         // ticks per second
};

enum Mode { MODE_OFF = 0, MODE_FRONT = 1, MODE_BALANCED = 2, MODE_LATENCY = 3 };

// Work predictor: peak of the last N frames' CPU work. A percentile (p95/p99) predictor
// gives lower latency but misses on periodic spikes, and every miss is a pacing error;
// since this limiter puts pacing first, balanced mode budgets for the recent worst case.
class WorkPredictor {
public:
    static const int N = 128;
    void reset() { n_ = 0; pos_ = 0; }
    void add(double v) { buf_[pos_] = v; pos_ = (pos_ + 1) % N; if (n_ < N) n_++; }
    int count() const { return n_; }
    double peak() const {
        double m = 0;
        for (int i = 0; i < n_; i++) m = buf_[i] > m ? buf_[i] : m;
        return m;
    }
    double p95() const {
        if (n_ == 0) return 0.0;
        double tmp[N];
        memcpy(tmp, buf_, sizeof(double) * n_);
        int k = (int)(0.95 * (n_ - 1) + 0.5);
        std::nth_element(tmp, tmp + k, tmp + n_);
        return tmp[k];
    }
private:
    double buf_[N] = {};
    int n_ = 0, pos_ = 0;
};

struct PacerStats {
    int64_t frames = 0;
    int64_t late = 0;
    double predicted_work_ticks = 0;
};

class Pacer {
public:
    explicit Pacer(Clock* c) : clk_(c) {}

    void configure(double fps, int mode, double guard_us) {
        mode_ = mode;
        period_ = (fps > 0.0) ? clk_->freq / fps : 0.0;
        guard_ = guard_us * 1e-6 * clk_->freq;
        // Lateness below this is treated as on time (keeps the average rate exact);
        // anything more re-anchors the grid.
        tol_ = 50e-6 * clk_->freq;
        anchored_ = false;
        have_post_ = false;
        wp_.reset();
    }

    int mode() const { return mode_; }
    const PacerStats& stats() const { return st_; }

    // Called immediately before the real Present.
    void pre_present() {
        if (mode_ == MODE_OFF || period_ <= 0.0) return;
        int64_t t = clk_->now();
        if (mode_ == MODE_BALANCED && have_post_) {
            wp_.add((double)(t - post_exit_));
        }
        if (mode_ == MODE_FRONT || mode_ == MODE_BALANCED) {
            hit_deadline(t);
            st_.frames++;
        }
    }

    // Called immediately after the real Present returns.
    void post_present() {
        if (mode_ == MODE_OFF || period_ <= 0.0) return;
        int64_t t = clk_->now();
        if (mode_ == MODE_LATENCY) {
            // The *next frame start* is what sits on the grid.
            hit_deadline(t);
            st_.frames++;
        } else if (mode_ == MODE_BALANCED) {
            // next_ is the upcoming present deadline. Release the game so that its
            // predicted (recent peak) work finishes `guard` before that deadline.
            if (wp_.count() >= 8) {
                double w = wp_.peak();
                double maxw = period_ - guard_;
                if (w > maxw) w = maxw;
                st_.predicted_work_ticks = w;
                double release = next_ - w - guard_;
                if ((double)t < release) clk_->wait_until((int64_t)release);
            }
            post_exit_ = clk_->now();
            have_post_ = true;
        }
    }

private:
    // Wait for the grid deadline (or re-anchor if late), then advance the grid.
    void hit_deadline(int64_t t) {
        if (!anchored_) {
            anchored_ = true;
            next_ = (double)t;
        } else if ((double)t < next_) {
            clk_->wait_until((int64_t)next_);
        } else if ((double)t - next_ > tol_) {
            st_.late++;
            next_ = (double)t;  // re-anchor: no catch-up burst
        }
        next_ += period_;
    }

    Clock* clk_;
    int mode_ = MODE_OFF;
    double period_ = 0, guard_ = 0, tol_ = 0, next_ = 0;
    bool anchored_ = false, have_post_ = false;
    int64_t post_exit_ = 0;
    WorkPredictor wp_;
    PacerStats st_;
};

}  // namespace cadence
