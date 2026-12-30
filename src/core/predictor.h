// Predicts the game's CPU time between Present returning and the next Present call.
//
// Budgeting for the recent peak (not a percentile) is deliberate: every under-prediction is a
// missed Present deadline, i.e. a pacing error, and this limiter ranks pacing above latency.
//
// The peak covers a long history (kBlocks x kBlock frames, ~17 s at 60 fps) kept as block
// maxima, because periodic heavy frames (streaming, physics, GC every N frames) are rare
// inside any short window: with a 128-frame window only two such frames are remembered and
// every heavier-than-both spike becomes a miss.
//
// The output rises at once to a new peak (fast attack) but falls by at most `decay` per frame,
// so the just-in-time release point - and with it the frame-start grid - moves smoothly
// instead of jumping when an old peak expires.
#pragma once
#include <algorithm>
#include <array>

namespace cadence {

class WorkPredictor {
public:
    static constexpr int kBlock = 128;
    static constexpr int kBlocks = 8;
    static constexpr int kHistory = kBlock * kBlocks;

    void reset() { blocks_.fill(0.0); nblocks_ = 0; bpos_ = 0; cur_max_ = 0; cur_n_ = 0; total_ = 0; out_ = 0.0; }
    void set_decay(double ticks_per_frame) { decay_ = ticks_per_frame; }

    void add(double work) {
        cur_max_ = std::max(cur_max_, work);
        if (++cur_n_ == kBlock) {
            blocks_[bpos_] = cur_max_;
            bpos_ = (bpos_ + 1) % kBlocks;
            nblocks_ = std::min(nblocks_ + 1, kBlocks);
            cur_max_ = 0;
            cur_n_ = 0;
        }
        total_++;
        double peak = cur_max_;
        for (int i = 0; i < nblocks_; i++) peak = std::max(peak, blocks_[i]);
        out_ = (peak >= out_) ? peak : std::max(peak, out_ - decay_);
    }

    long long count() const { return total_; }
    double value() const { return out_; }

private:
    std::array<double, kBlocks> blocks_{};
    int nblocks_ = 0, bpos_ = 0, cur_n_ = 0;
    double cur_max_ = 0;
    long long total_ = 0;
    double out_ = 0.0, decay_ = 0.0;
};

}  // namespace cadence
