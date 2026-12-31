// Unit tests for the platform-independent core: pacer, predictor, refresh model, calibrator,
// statistics, profiles, anti-cheat matcher, benchmark analysis.
//
// The simulated clock models realistic waiter error (spin exit jitter, preemption, timer
// oversleep) rather than an ideal waiter, so the tests exercise the scheduling logic's
// response to real-world lateness - not just arithmetic.
#include <algorithm>
#include <cmath>
#include <limits>
#include <functional>
#include <numeric>
#include <random>
#include <string>
#include <vector>
#include "check.h"
#include "core/anticheat.h"
#include "core/bench_analysis.h"
#include "core/caps.h"
#include "core/pacer.h"
#include "core/profile.h"
#include "core/refresh_model.h"
#include "core/stats.h"

using namespace cadence;

namespace {

enum class Noise { Ideal, Hybrid, Timer };

class SimClock : public Clock {
public:
    explicit SimClock(Noise n = Noise::Hybrid, uint64_t seed = 42) : noise_(n), rng_(seed) { freq_ = 1e9; }
    Ticks now() override { return t_; }
    WaitResult wait_until(Ticks tgt) override {
        WaitResult r;
        if (tgt <= t_) return r;
        Ticks start = t_;
        t_ = tgt + lateness();
        r.slept = t_ - start;
        return r;
    }
    void advance(double ns) { t_ += static_cast<Ticks>(ns); }
    double uniform() { return std::uniform_real_distribution<double>(0, 1)(rng_); }

private:
    Ticks lateness() {
        switch (noise_) {
            case Noise::Ideal: return 0;
            case Noise::Hybrid: {  // spin exit jitter + rare preemption + very rare long stall
                double l = uniform() * 400.0;
                if (uniform() < 0.003) l += std::exponential_distribution<double>(1.0 / 150e3)(rng_);
                if (uniform() < 0.0005) l += 0.5e6 + uniform() * 1.5e6;
                return static_cast<Ticks>(l);
            }
            case Noise::Timer:  // timer-only: always late by 50 us + exp(150 us)
                return static_cast<Ticks>(50e3 + std::min(2e6, std::exponential_distribution<double>(1.0 / 150e3)(rng_)));
        }
        return 0;
    }
    Noise noise_;
    std::mt19937_64 rng_;
    Ticks t_ = 1'000'000'000;
};

// Simulated display: true vblank grid with drift vs. the QPC clock, observed by a waiting
// thread with exponential wake latency and occasional preemption.
class SimDisplay {
public:
    SimDisplay(double hz, double drift_ppm, uint64_t seed = 7) : rng_(seed) {
        period_ = 1e9 / hz * (1.0 + drift_ppm * 1e-6);
        t0_ = 1'000'000'000.0 - 3'210'000.0;
        next_k_ = 0;
        model_ = std::make_unique<RefreshModel>(1e9);
        model_->set_nominal_hz(hz);
    }
    double vblank(int64_t k) const { return t0_ + k * period_; }
    double period() const { return period_; }
    // Feed every vblank observed up to `now`.
    const RefreshEstimate& feed(Ticks now) {
        for (;;) {
            double vb = vblank(next_k_);
            double lat = std::exponential_distribution<double>(1.0 / 20e3)(rng_);
            if (std::uniform_real_distribution<double>(0, 1)(rng_) < 0.01) lat += 500e3;
            if (vb + lat > static_cast<double>(now)) break;
            model_->add_sample(static_cast<Ticks>(vb + lat));
            next_k_++;
        }
        est_ = model_->estimate(now);
        return est_;
    }
    RefreshModel& model() { return *model_; }

private:
    std::mt19937_64 rng_;
    double period_, t0_;
    int64_t next_k_;
    std::unique_ptr<RefreshModel> model_;
    RefreshEstimate est_;
};

struct Sim {
    std::vector<double> start, present, release, deadline, target_vblank;
    std::vector<uint16_t> flags;
    std::vector<WaitResult> waits;
};

// The game loop: frame start -> CPU work -> [pre-wait] Present [post-wait] -> next frame.
Sim run_loop(Pacer& p, SimClock& c, int frames, const std::function<double(int)>& work_ns,
             SimDisplay* display = nullptr, double present_ns = 100e3) {
    Sim s;
    for (int k = 0; k < frames; k++) {
        s.start.push_back(static_cast<double>(c.now()));
        c.advance(work_ns(k));
        const RefreshEstimate* est = display ? &display->feed(c.now()) : nullptr;
        FrameTiming ft;
        p.before_present(ft, est);
        s.present.push_back(static_cast<double>(c.now()));
        c.advance(present_ns);
        p.after_present(ft);
        s.release.push_back(static_cast<double>(c.now()));
        s.deadline.push_back(static_cast<double>(ft.deadline));
        s.target_vblank.push_back(ft.target_vblank);
        s.flags.push_back(ft.flags);
        WaitResult w = ft.pre;
        w += ft.post;
        s.waits.push_back(w);
    }
    return s;
}

// paceprobe's workload: 1.5 ms + U(0, 2 ms) + 2.5 ms spike every 61 frames.
std::function<double(int)> probe_work(uint32_t seed = 1234) {
    auto state = std::make_shared<uint32_t>(seed);
    return [state](int k) {
        uint32_t& s = *state;
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        double r = (s & 0xFFFFFF) / static_cast<double>(0x1000000);
        return (1.5 + 2.0 * r + ((k % 61) == 60 ? 2.5 : 0.0)) * 1e6;
    };
}

std::vector<double> diffs_ms(const std::vector<double>& t, size_t skip = 50) {
    std::vector<double> d;
    for (size_t i = std::max<size_t>(1, skip); i < t.size(); i++) d.push_back((t[i] - t[i - 1]) / 1e6);
    return d;
}

PacerConfig cfg(Mode m, Placement p, double fps) {
    PacerConfig c;
    c.mode = m;
    c.placement = p;
    c.fps = fps;
    return c;
}

const double kRates[] = {30, 40, 60, 90, 120, 144};

}  // namespace

// ============================================================== pacer: precision limiter
TEST(precision_average_rate_is_exact) {
    for (Placement pl : {Placement::FrontEdge, Placement::BackEdge, Placement::Predictive}) {
        for (double fps : kRates) {
            SimClock c(Noise::Hybrid);
            Pacer p(c);
            p.configure(cfg(Mode::Precision, pl, fps), fps);
            Sim s = run_loop(p, c, 6000, probe_work());
            const auto& t = (pl == Placement::BackEdge) ? s.start : s.present;
            double span = (t.back() - t[100]) / 1e9;
            double avg = (t.size() - 101) / span;
            // Rare long stalls cost a frame each; the average stays within 0.2 %.
            CHECK_NEAR(avg, fps, fps * 0.002);
        }
    }
}

TEST(front_edge_presents_on_grid_with_hybrid_noise) {
    for (double fps : kRates) {
        SimClock c(Noise::Hybrid);
        Pacer p(c);
        p.configure(cfg(Mode::Precision, Placement::FrontEdge, fps), fps);
        Sim s = run_loop(p, c, 8000, probe_work());
        auto iv = diffs_ms(s.present);
        auto sum = summarize_intervals(iv, 1000.0 / fps);
        // Waiter noise is 0.4 us; preemption hits ~0.35 % of frames -> p99 deviation tiny.
        CHECK_LE(sum.dev_p99_ms, 0.01);
        CHECK(sum.within_025_pct > 99.0);
    }
}

TEST(deadlines_never_drift) {
    // With a noisy waiter (always late), absolute scheduling must keep deadline k exactly at
    // deadline_0 + k * period: lateness must not accumulate.
    SimClock c(Noise::Timer);
    Pacer p(c);
    const double fps = 144;
    p.configure(cfg(Mode::Precision, Placement::FrontEdge, fps), fps);
    Sim s = run_loop(p, c, 3000, [](int) { return 2e6; });
    const double P = 1e9 / fps;
    double max_err = 0;
    for (size_t i = 1; i < s.deadline.size(); i++) {
        if (s.flags[i] & kFrameMissed) continue;
        max_err = std::max(max_err, std::fabs(s.deadline[i] - (s.deadline[0] + i * P)));
    }
    CHECK_LE(max_err, 2.0);  // ticks (ns): rounding only
}

TEST(missed_deadline_reanchors_without_catchup) {
    SimClock c(Noise::Ideal);
    Pacer p(c);
    const double fps = 60, P = 1e9 / fps;
    p.configure(cfg(Mode::Precision, Placement::FrontEdge, fps), fps);
    Sim s = run_loop(p, c, 400, [&](int k) { return k == 200 ? 3.0 * P : 3e6; });
    auto iv = diffs_ms(s.present, 1);
    int missed = 0;
    for (auto f : s.flags) missed += (f & kFrameMissed) != 0;
    CHECK(missed == 1);
    // After the stall, no interval may be shorter than the period (no burst).
    for (size_t i = 199; i < iv.size(); i++) CHECK_LE(P / 1e6 - 0.001, iv[i]);
    // And the cadence is restored immediately.
    for (size_t i = 202; i < iv.size(); i++) CHECK_NEAR(iv[i], P / 1e6, 0.001);
}

TEST(long_pause_does_not_burst) {
    SimClock c(Noise::Ideal);
    Pacer p(c);
    const double fps = 120, P = 1e9 / fps;
    p.configure(cfg(Mode::Precision, Placement::Predictive, fps), fps);
    Sim s = run_loop(p, c, 600, [&](int k) { return k == 300 ? 2e9 : 2e6; });  // 2 s pause
    auto iv = diffs_ms(s.present, 1);
    for (size_t i = 299; i < iv.size(); i++) CHECK_LE(P / 1e6 - 0.001, iv[i]);
}

TEST(overload_runs_at_natural_rate_without_bursts) {
    SimClock c(Noise::Hybrid);
    Pacer p(c);
    const double fps = 144, P = 1e9 / fps;
    p.configure(cfg(Mode::Precision, Placement::Predictive, fps), fps);
    Sim s = run_loop(p, c, 3000, [](int k) { return (8.0 + (k % 3)) * 1e6; });  // 8-10 ms work
    auto iv = diffs_ms(s.present);
    double mn = *std::min_element(iv.begin(), iv.end());
    CHECK_LE(P / 1e6 - 0.06, mn);
    double avg = std::accumulate(iv.begin(), iv.end(), 0.0) / iv.size();
    CHECK_NEAR(avg, 9.1, 0.2);
}

TEST(back_edge_puts_frame_starts_on_grid) {
    for (double fps : kRates) {
        SimClock c(Noise::Hybrid);
        Pacer p(c);
        p.configure(cfg(Mode::Precision, Placement::BackEdge, fps), fps);
        Sim s = run_loop(p, c, 6000, probe_work());
        auto sum = summarize_intervals(diffs_ms(s.start), 1000.0 / fps);
        CHECK_LE(sum.dev_p99_ms, 0.01);
    }
}

TEST(predictive_cuts_latency_and_keeps_present_precision) {
    for (double fps : kRates) {
        double lat[2] = {0, 0};
        int missed[2] = {0, 0};
        double p99[2] = {0, 0};
        Placement pls[2] = {Placement::FrontEdge, Placement::Predictive};
        for (int i = 0; i < 2; i++) {
            SimClock c(Noise::Hybrid);
            Pacer p(c);
            p.configure(cfg(Mode::Precision, pls[i], fps), fps);
            Sim s = run_loop(p, c, 6000, probe_work());
            for (size_t k = 200; k < s.start.size(); k++) lat[i] += (s.present[k] - s.start[k]) / 1e6;
            lat[i] /= (s.start.size() - 200);
            for (size_t k = 200; k < s.flags.size(); k++) missed[i] += (s.flags[k] & kFrameMissed) != 0;
            p99[i] = summarize_intervals(diffs_ms(s.present, 200), 1000.0 / fps).dev_p99_ms;
        }
        if (check::verbose())
            std::printf("    %5.0f fps: start->present front %.2f ms, predictive %.2f ms; missed %d/%d\n",
                        fps, lat[0], lat[1], missed[0], missed[1]);
        CHECK(lat[1] < lat[0]);
        CHECK_LE(p99[1], 0.01);
        CHECK_LE(missed[1], missed[0] + 10);
    }
}

TEST(predictive_frame_start_moves_smoothly) {
    // Once warmed up, a spike leaving the predictor window must not jolt the frame-start grid:
    // the release point may only move by `predictor_decay_us` per frame.
    SimClock c(Noise::Ideal);
    Pacer p(c);
    const double fps = 60, P = 1e9 / fps;
    PacerConfig pc = cfg(Mode::Precision, Placement::Predictive, fps);
    pc.predictor_decay_us = 20;
    p.configure(pc, fps);
    // 2 ms steady work with a single 8 ms spike at frame 300; it expires from the history
    // ~1000 frames later and the release point then slews back.
    Sim s = run_loop(p, c, 2000, [](int k) { return k == 300 ? 8e6 : 2e6; });
    CHECK(p.stats().predicted_work < 3e6);  // decayed back by the end
    double worst = 0;
    for (size_t i = 302; i < s.start.size(); i++) {
        worst = std::max(worst, std::fabs((s.start[i] - s.start[i - 1]) - P));
    }
    CHECK_LE(worst, 20e3 + 1.0);  // ns
}

TEST(off_mode_never_waits) {
    SimClock c(Noise::Hybrid);
    Pacer p(c);
    p.configure(cfg(Mode::Off, Placement::FrontEdge, 60), 0);
    Sim s = run_loop(p, c, 500, [](int) { return 1e6; });
    for (auto& w : s.waits) CHECK(w.slept == 0 && w.spun == 0);
}

// ============================================================== refresh model
TEST(refresh_model_locks_and_estimates_phase) {
    for (double hz : {60.0, 120.0, 144.0, 239.76}) {
        SimDisplay d(hz, -40.0);
        SimClock c(Noise::Ideal);
        RefreshEstimate e;
        for (int i = 0; i < 600; i++) { c.advance(1e9 / hz); e = d.feed(c.now()); }
        CHECK(e.state == RefreshState::Locked);
        CHECK(e.confidence > 0.8);
        CHECK_NEAR(e.period, d.period(), d.period() * 2e-5);
        // Phase: the estimated grid point nearest a true vblank (lower envelope cancels most of
        // the 20 us mean wake latency).
        double tv = d.vblank(590);
        double err = e.nearest_vblank(tv) - tv;
        if (check::verbose()) std::printf("    %.2f Hz: phase err %.1f us, jitter %.1f us\n", hz, err / 1e3, e.jitter / 1e3);
        CHECK_LE(std::fabs(err), 15e3);
    }
}

TEST(refresh_model_flags_vrr_like_cadence) {
    RefreshModel m(1e9);
    m.set_nominal_hz(240);
    std::mt19937 rng(3);
    double t = 1e9;
    for (int i = 0; i < 400; i++) {  // game-driven VRR: refreshes every 4.2 .. 12 ms
        t += std::uniform_real_distribution<double>(4.2e6, 12e6)(rng);
        m.add_sample(static_cast<Ticks>(t));
    }
    auto e = m.estimate(static_cast<Ticks>(t));
    CHECK(e.state == RefreshState::Unstable);
    CHECK(!e.usable(0.1));
}

TEST(refresh_model_no_signal_when_stale) {
    SimDisplay d(144, 0);
    SimClock c(Noise::Ideal);
    for (int i = 0; i < 300; i++) { c.advance(1e9 / 144); d.feed(c.now()); }
    auto e = d.model().estimate(c.now() + 500'000'000);  // display asleep for 0.5 s
    CHECK(e.state == RefreshState::NoSignal);
}

TEST(refresh_model_relocks_after_mode_change) {
    RefreshModel m(1e9);
    m.set_nominal_hz(60);
    double t = 1e9;
    for (int i = 0; i < 300; i++) { t += 1e9 / 60; m.add_sample(static_cast<Ticks>(t)); }
    CHECK(m.estimate(static_cast<Ticks>(t)).state == RefreshState::Locked);
    m.set_nominal_hz(144);  // display mode change reported -> model resets
    for (int i = 0; i < 400; i++) { t += 1e9 / 144; m.add_sample(static_cast<Ticks>(t)); }
    auto e = m.estimate(static_cast<Ticks>(t));
    CHECK(e.state == RefreshState::Locked);
    CHECK_NEAR(e.hz(1e9), 144, 0.01);
}

// ============================================================== refresh-aligned pacing
TEST(refresh_aligned_presents_hit_vblank_minus_offset) {
    struct Case { double hz, fps; int divisor; };
    for (Case cs : {Case{120, 60, 2}, Case{144, 144, 1}, Case{240, 60, 4}, Case{60, 30, 2}, Case{144, 72, 2}}) {
        SimDisplay d(cs.hz, 35.0);
        SimClock c(Noise::Hybrid, 11);
        Pacer p(c);
        PacerConfig pc = cfg(Mode::RefreshAligned, Placement::FrontEdge, cs.fps);
        pc.sync_offset_us = 1000;
        p.configure(pc, cs.fps);
        Sim s = run_loop(p, c, 3000, [&](int) { return 0.25e9 / cs.hz; }, &d);
        CHECK(p.stats().refresh_divisor == cs.divisor);
        int aligned = 0, fallback = 0, checked = 0;
        double worst = 0;
        for (size_t i = 400; i < s.flags.size(); i++) {
            aligned += (s.flags[i] & kFrameAligned) != 0;
            fallback += (s.flags[i] & kFrameFallback) != 0;
            if (!(s.flags[i] & kFrameAligned)) continue;
            // Distance of the target to the nearest *true* vblank.
            double k = std::round((s.target_vblank[i] - d.vblank(0)) / d.period());
            worst = std::max(worst, std::fabs(s.target_vblank[i] - d.vblank(static_cast<int64_t>(k))));
            checked++;
        }
        if (check::verbose())
            std::printf("    %g Hz @%g: aligned %d fallback %d, worst target err %.1f us\n", cs.hz, cs.fps, aligned,
                        fallback, worst / 1e3);
        CHECK(aligned > (int)(s.flags.size() - 400) * 0.99);
        CHECK_LE(worst, 15e3);
        // Present intervals are N refreshes.
        auto sum = summarize_intervals(diffs_ms(s.present, 400), cs.divisor * d.period() / 1e6);
        CHECK_LE(sum.dev_p99_ms, 0.02);
    }
}

TEST(refresh_aligned_survives_signal_dropouts_without_phase_jumps) {
    // Regression: re-entering alignment after a fallback frame used to pick "the next vblank
    // after now", shifting the cadence by one or more refreshes (seen live as +-4 ms spikes on
    // a 240 Hz display while the model's confidence hovered at the threshold).
    SimDisplay d(240, 20.0);
    SimClock c(Noise::Ideal);
    Pacer p(c);
    PacerConfig pc = cfg(Mode::RefreshAligned, Placement::FrontEdge, 60);
    pc.sync_offset_us = 1000;
    p.configure(pc, 60);
    RefreshEstimate none;
    Sim s;
    for (int k = 0; k < 1500; k++) {
        s.start.push_back(static_cast<double>(c.now()));
        c.advance(3.5e6);
        const RefreshEstimate& real = d.feed(c.now());
        bool drop = k > 400 && (k / 7) % 3 == 0;  // repeated short dropouts
        FrameTiming ft;
        p.before_present(ft, drop ? &none : &real);
        s.present.push_back(static_cast<double>(c.now()));
        s.flags.push_back(ft.flags);
        c.advance(1e5);
        p.after_present(ft);
    }
    int fallbacks = 0;
    for (size_t i = 400; i < s.flags.size(); i++) fallbacks += (s.flags[i] & kFrameFallback) != 0;
    CHECK(fallbacks > 100);
    auto iv = diffs_ms(s.present, 400);
    double worst = 0;
    for (double x : iv) worst = std::max(worst, std::fabs(x - 4 * d.period() / 1e6));
    if (check::verbose()) std::printf("    fallbacks %d, worst interval error %.3f ms\n", fallbacks, worst);
    CHECK_LE(worst, 0.05);  // never a refresh-sized (4.17 ms) jump
}

TEST(refresh_aligned_falls_back_without_signal) {
    SimClock c(Noise::Hybrid);
    Pacer p(c);
    p.configure(cfg(Mode::RefreshAligned, Placement::FrontEdge, 60), 60);
    RefreshEstimate none;  // NoSignal
    Sim s;
    for (int k = 0; k < 600; k++) {
        c.advance(3e6);
        FrameTiming ft;
        p.before_present(ft, &none);
        s.present.push_back(static_cast<double>(c.now()));
        s.flags.push_back(ft.flags);
        c.advance(1e5);
        p.after_present(ft);
    }
    for (auto f : s.flags) CHECK((f & kFrameFallback) != 0);
    auto sum = summarize_intervals(diffs_ms(s.present), 1000.0 / 60);
    CHECK_LE(sum.dev_p99_ms, 0.01);
}

TEST(offset_calibrator_raises_on_miss_and_decays_slowly) {
    OffsetCalibrator oc;
    oc.configure(1000, 200, 3000);
    oc.on_result(false);
    CHECK_NEAR(oc.offset_us(), 1250, 1e-9);
    for (int i = 0; i < 240; i++) oc.on_result(true);
    CHECK_NEAR(oc.offset_us(), 1225, 1e-9);
    for (int i = 0; i < 100; i++) oc.on_result(false);
    CHECK_NEAR(oc.offset_us(), 3000, 1e-9);
    for (int i = 0; i < 240 * 200; i++) oc.on_result(true);
    CHECK_NEAR(oc.offset_us(), 200, 1e-9);
}

TEST(offset_calibrator_ignores_constant_compositor_delay) {
    // Windowed (DWM) presentation shows every frame one refresh after the targeted vblank.
    // That constant delay must not be scored as misses (it used to push the offset to max).
    OffsetCalibrator oc;
    oc.configure(1500, 200, 8000);
    for (int i = 0; i < 240 * 10; i++) oc.on_display_delay(1);
    CHECK(oc.misses() == 0);
    CHECK_NEAR(oc.offset_us(), 1500 - 10 * 25, 1e-9);  // lowered while frames keep their slot
    oc.on_display_delay(2);  // one frame slipped a refresh beyond the baseline
    CHECK(oc.misses() == 1);
    CHECK_NEAR(oc.offset_us(), 1250 + 250, 1e-9);
    oc.on_display_delay(-3);  // stats of an unrelated present: ignored
    oc.on_display_delay(12);
    CHECK(oc.misses() == 1);
}

// ============================================================== predictor / helpers
TEST(predictor_fast_attack_slow_decay) {
    WorkPredictor w;
    w.set_decay(10);
    for (int i = 0; i < WorkPredictor::kBlock; i++) w.add(100);  // one full block
    CHECK_NEAR(w.value(), 100, 0);
    w.add(500);  // first frame of block 2
    CHECK_NEAR(w.value(), 500, 0);
    // The spike is remembered for the whole history...
    int i = 1;
    for (; i < WorkPredictor::kHistory + WorkPredictor::kBlock; i++) { w.add(100); if (w.value() != 500) break; }
    CHECK(i >= WorkPredictor::kHistory - WorkPredictor::kBlock);
    CHECK(i < WorkPredictor::kHistory + WorkPredictor::kBlock);
    // ...then decays 10 per frame instead of dropping at once.
    CHECK_NEAR(w.value(), 490, 0);
    for (int k = 0; k < 100; k++) w.add(100);
    CHECK_NEAR(w.value(), 100, 0);
}

TEST(vrr_cap_formula) {
    CHECK_NEAR(vrr_cap_fps(144, Headroom::Auto, 0), 138.24, 1e-9);
    CHECK_NEAR(vrr_cap_fps(240, Headroom::Auto, 0), 224, 1e-9);
    CHECK_NEAR(vrr_cap_fps(165, Headroom::Fixed, 3), 162, 1e-9);
    CHECK_NEAR(vrr_cap_fps(0, Headroom::Fixed, 3), 0, 0);
}

// ============================================================== display caps
namespace {
// A minimal EDID: base block plus one CTA extension holding one data block.
std::vector<uint8_t> edid_with(std::vector<uint8_t> payload, int tag = 3) {
    std::vector<uint8_t> e(256, 0);
    for (int i = 1; i < 7; i++) e[i] = 0xFF;
    e[128] = 2;
    e[129] = 3;
    e[130] = static_cast<uint8_t>(4 + 1 + payload.size());
    e[132] = static_cast<uint8_t>(tag << 5 | payload.size());
    std::copy(payload.begin(), payload.end(), e.begin() + 133);
    return e;
}
VrrRange range_of(const std::vector<uint8_t>& e) { return edid_vrr_range(e.data(), e.size()); }
}  // namespace

TEST(edid_vrr_range_from_real_blocks) {
    // HDMI Forum blocks as sent by a Samsung S90F (48-144), S95H (48-165) and G95SC (48-240).
    VrrRange r = range_of(edid_with({0xd8, 0x5d, 0xc4, 0x01, 0x78, 0x80, 0x6b, 0x02, 0x30, 0x90, 0xc3, 0x34, 0x05}));
    CHECK_NEAR(r.min_hz, 48, 0); CHECK_NEAR(r.max_hz, 144, 0);
    r = range_of(edid_with({0xd8, 0x5d, 0xc4, 0x01, 0x78, 0x88, 0x6b, 0x02, 0x30, 0xa5, 0xc3, 0x34, 0x05}));
    CHECK_NEAR(r.max_hz, 165, 0);
    r = range_of(edid_with({0xd8, 0x5d, 0xc4, 0x01, 0x78, 0x80, 0x5b, 0x02, 0x30, 0xf0, 0xc3, 0x54, 0x1d}));
    CHECK_NEAR(r.max_hz, 240, 0);
    // The same TV with VRR switched off in its menu declares no range.
    CHECK(!range_of(edid_with({0xd8, 0x5d, 0xc4, 0x01, 0x78, 0x80, 0x6b, 0x00, 0x00, 0x00, 0xc3, 0x34, 0x05})).valid());
    // Above 255 Hz the maximum uses the two extra bits.
    r = range_of(edid_with({0xd8, 0x5d, 0xc4, 0x01, 0x78, 0x80, 0x6b, 0x02, 0x40 | 48, 0x68}));
    CHECK_NEAR(r.min_hz, 48, 0); CHECK_NEAR(r.max_hz, 360, 0);
    // AMD FreeSync block.
    r = range_of(edid_with({0x1a, 0x00, 0x00, 0x01, 0x01, 0x28, 0x90, 0xe6}));
    CHECK_NEAR(r.min_hz, 40, 0); CHECK_NEAR(r.max_hz, 144, 0);
}

TEST(edid_damaged_data_is_safe) {
    CHECK(!edid_vrr_range(nullptr, 0).valid());
    std::vector<uint8_t> junk(512, 0xFF);
    CHECK(!range_of(junk).valid());
    auto e = edid_with({0xd8, 0x5d, 0xc4, 0x01, 0x78, 0x80, 0x6b, 0x02, 0x30, 0x90});
    CHECK(!edid_vrr_range(e.data(), 200).valid());  // cut off inside the extension
    e[130] = 255;                                    // bad offset
    for (size_t i = 143; i < 256; i++) e[i] = 0x7F;
    range_of(e);
}

TEST(cap_options_vrr_and_fixed) {
    auto v = cap_options({143.988, true, {48, 144}});
    CHECK(v.size() == 4);
    CHECK(v[0].best && v[0].mode == Mode::VrrOptimized);
    CHECK_NEAR(v[0].fps, 138.23, 0.01);
    CHECK_NEAR(v[1].fps, 120, 0); CHECK_NEAR(v[2].fps, 90, 0); CHECK_NEAR(v[3].fps, 60, 0);
    v = cap_options({120, true, {48, 120}});
    CHECK_NEAR(v[0].fps, 116, 1e-9);
    CHECK_NEAR(cap_options({240, true, {48, 240}})[0].fps, 224, 1e-9);
    v = cap_options({60, true, {40, 60}});
    CHECK_NEAR(v[0].fps, 59, 1e-9);
    CHECK(v.size() >= 2);
    v = cap_options({143.988, false, {}});
    CHECK_NEAR(v[0].fps, 143.978, 1e-9);
    CHECK(v[0].mode == Mode::Precision);
    CHECK_NEAR(v[1].fps, 71.994, 1e-9);
    CHECK_NEAR(v[2].fps, 47.996, 1e-9);
    CHECK(cap_options({0, true, {}}).empty());
    // A virtual display without a refresh rate must not turn "VRR optimized" into 1 FPS.
    Profile p = default_profile();
    p.pacer.mode = Mode::VrrOptimized;
    p.pacer.fps = 60;
    CHECK_NEAR(p.effective_fps(0), 60, 0);
    CHECK_NEAR(p.effective_fps(120), 116, 1e-9);
    for (double hz : {60.0, 75.0, 120.0, 144.0, 165.0, 240.0, 360.0})
        for (bool vrr : {false, true}) {
            v = cap_options({hz, vrr, {48, hz}});
            CHECK(!v.empty() && v[0].best);
            for (size_t i = 1; i < v.size(); i++) CHECK(v[i].fps < v[i - 1].fps && !v[i].best);
        }
}

TEST(cap_fit_explains_rates) {
    const DisplayCaps vrr{143.988, true, {48, 144}}, fixed{143.988, false, {}};
    int n = 0;
    CHECK(cap_fit(vrr, 138.23) == CapFit::VrrBest);
    CHECK(cap_fit(vrr, 100) == CapFit::VrrInRange);
    CHECK(cap_fit(vrr, 40, &n) == CapFit::VrrRepeated); CHECK(n == 2);
    CHECK(cap_fit(vrr, 20, &n) == CapFit::VrrRepeated); CHECK(n == 3);
    CHECK(cap_fit(vrr, 142) == CapFit::VrrCeiling);
    CHECK(cap_fit(vrr, 200) == CapFit::AboveRefresh);
    CHECK(cap_fit(fixed, 143.978) == CapFit::EveryRefresh);
    CHECK(cap_fit(fixed, 72, &n) == CapFit::EveryNth); CHECK(n == 2);
    CHECK(cap_fit(fixed, 60) == CapFit::Uneven);
    CHECK(cap_fit(fixed, 200) == CapFit::AboveRefresh);
    CHECK(cap_fit(fixed, 0) == CapFit::Uncapped);
}

namespace {
// Drives SteadyCap with a game that needs `need(t)` seconds per frame.
struct SteadyRun {
    SteadyCap cap;
    double t = 0;
    uint32_t rng = 77;
    int changes = 0;
    double rnd() { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return (rng & 0xFFFFFF) / 16777216.0; }
    // Returns the intervals of the last `keep` seconds.
    std::vector<double> run(double seconds, const std::function<double(double)>& need, double keep = 5) {
        std::vector<double> tail;
        const double end = t + seconds;
        while (t < end) {
            const double busy = need(t), interval = std::max(1.0 / cap.fps(), busy);
            t += interval;
            changes += cap.on_frame(interval, busy);
            if (t > end - keep) tail.push_back(interval);
        }
        return tail;
    }
};
double sd(const std::vector<double>& v) {
    double m = 0, s = 0;
    for (double x : v) m += x / v.size();
    for (double x : v) s += (x - m) * (x - m) / v.size();
    return std::sqrt(s);
}
}  // namespace

TEST(steady_cap_leaves_a_capable_game_alone) {
    SteadyRun r;
    r.cap.configure(138.24, 48);
    int k = 0;
    // 5 ms of work, a 30 ms hitch every 200 frames, one 2 s loading pause.
    r.run(60, [&](double t) { return (t > 30 && t < 30.1) ? 2.0 : (++k % 200 == 0) ? 0.030 : 0.005; });
    CHECK_NEAR(r.cap.fps(), 138.24, 0);
    CHECK(r.changes == 0);
}

TEST(steady_cap_stops_refresh_swings) {
    SteadyRun r;
    r.cap.configure(138.24, 48);
    auto heavy = [&](double) { return (1.0 / 105) * (0.88 + 0.24 * r.rnd()); };  // 94-119 FPS, uncapped by the limiter
    std::vector<double> swinging;
    for (int i = 0; i < 500; i++) swinging.push_back(heavy(0));
    const auto tail = r.run(20, heavy);
    CHECK(r.cap.fps() > 85 && r.cap.fps() < 101);
    CHECK(sd(tail) < sd(swinging) * 0.35);
    // Load gone: back at the target within two minutes.
    r.run(120, [](double) { return 0.005; });
    CHECK_NEAR(r.cap.fps(), 138.24, 0);
}

TEST(steady_cap_returns_quickly_after_a_loading_screen) {
    SteadyRun r;
    r.cap.configure(138.24, 48);
    auto play = [&](double) { return 0.004 + (r.rnd() < 0.02 ? 0.02 : 0); };  // easy scene with a hitch in 2 % of frames
    r.run(20, play);
    CHECK_NEAR(r.cap.fps(), 138.24, 0);
    r.run(6, [&](double) { return 0.030 + 0.02 * r.rnd(); });  // 20-33 FPS while loading
    CHECK(r.cap.fps() < 60);
    r.run(6, play);
    CHECK_NEAR(r.cap.fps(), 138.24, 0);
    // A second loading screen soon after: still back within half a minute.
    r.run(6, [&](double) { return 0.030 + 0.02 * r.rnd(); });
    r.run(30, play);
    CHECK_NEAR(r.cap.fps(), 138.24, 0);
}

TEST(steady_cap_does_not_oscillate) {
    SteadyRun r;
    r.cap.configure(138.24, 48);
    // GPU-bound at 100 FPS but reporting little busy time: every raise fails.
    double hidden = 0.010;
    std::vector<double> fps;
    while (r.t < 600) {
        const double interval = std::max(1.0 / r.cap.fps(), hidden);
        r.t += interval;
        r.changes += r.cap.on_frame(interval, 0.004);
    }
    CHECK(r.changes < 30);
    CHECK(r.cap.fps() > 80 && r.cap.fps() < 110);
}

TEST(steady_cap_avoids_the_frame_repeat_boundary) {
    // 48 Hz minimum: the cap may rest at or below 44.2 or at or above 52.8, never in between.
    auto outside = [](double f) { return f <= 48 * 0.92 + 1e-9 || f >= 48 * 1.1 - 1e-9; };
    for (double natural = 30; natural < 80; natural += 2.5) {
        SteadyRun r;
        r.cap.configure(138.24, 48);
        for (int s = 0; s < 40; s++) {
            r.run(1, [&](double) { return (1.0 / natural) * (0.96 + 0.08 * r.rnd()); });
            CHECK(outside(r.cap.fps()));
        }
        CHECK(r.cap.fps() < natural * 1.001);   // a rate the game holds
        CHECK(r.cap.fps() > natural * 0.80);    // without giving away more than it must
    }
    // Climbing back crosses the band in one step.
    SteadyRun r;
    r.cap.configure(60, 48);
    r.run(20, [](double) { return 1.0 / 40; });
    CHECK(r.cap.fps() < 40);
    r.run(90, [](double) { return 0.004; });
    CHECK_NEAR(r.cap.fps(), 60, 0);
    // A target chosen inside the band is the user's decision.
    r.cap.configure(48, 48);
    r.run(20, [](double) { return 0.004; });
    CHECK_NEAR(r.cap.fps(), 48, 0);
}

TEST(pacer_set_fps_keeps_the_cadence) {
    SimClock c(Noise::Ideal);  // no injected stalls: only the rate change is under test
    Pacer p(c);
    p.configure(cfg(Mode::Precision, Placement::Predictive, 120), 120);
    run_loop(p, c, 300, [](int) { return 3e6; });
    p.set_fps(90);
    Sim s = run_loop(p, c, 300, [](int) { return 3e6; });
    auto d = diffs_ms(s.present, 2);
    for (double x : d) CHECK_NEAR(x, 1000.0 / 90, 0.001);
    CHECK_NEAR(p.stats().effective_fps, 90, 1e-9);
    CHECK(p.stats().missed == 0);
}

// ============================================================== stats
TEST(percentiles_and_summary) {
    std::vector<double> v(100);
    std::iota(v.begin(), v.end(), 1.0);  // 1..100
    CHECK_NEAR(percentile(v, 0.5), 50.5, 1e-9);
    CHECK_NEAR(percentile(v, 0.99), 99.01, 1e-9);
    CHECK_NEAR(percentile(v, 0.0), 1, 0);
    std::vector<double> flat(1000, 16.6667);
    auto s = summarize_intervals(flat, 16.6667);
    CHECK_NEAR(s.sd_ms, 0, 1e-9);
    CHECK_NEAR(s.within_025_pct, 100, 0);
    CHECK_NEAR(s.avg_fps, 60, 0.01);
    // One 50 ms hitch among 999 x 10 ms: 1% low averages the 10 worst = (50 + 9*10)/10 = 14 ms.
    std::vector<double> h(1000, 10.0);
    h[500] = 50.0;
    auto sh = summarize_intervals(h, 10.0);
    CHECK_NEAR(sh.low1_fps, 1000.0 / 14.0, 1e-6);
    CHECK_NEAR(sh.low01_fps, 20.0, 1e-9);
    CHECK_NEAR(sh.max_ms, 50, 0);
    CHECK(sh.stutters_per_min > 0);
}

// ============================================================== profiles
TEST(profiles_roundtrip_and_merge) {
    ProfileSet set;
    Profile a = default_profile();
    a.exe = "Game.exe";
    a.name = "My Game";
    a.pacer.mode = Mode::VrrOptimized;
    a.pacer.placement = Placement::Predictive;
    a.headroom = Headroom::Fixed;
    a.headroom_fps = 4;
    a.pacer.sync_offset_us = 1234.5;
    a.wait.method = WaitMethod::TimerOnly;
    a.max_frame_latency = 1;
    a.auto_attach = true;
    a.frame_stats = false;
    a.power_optout = false;
    a.steady = true;
    a.single_player = true;
    a.path = "C:\\Games\\My Game\\Game.exe";
    a.args = "-dx12 -windowed";
    set.profiles.push_back(a);
    std::vector<std::string> errs;
    ProfileSet back = ProfileSet::parse(set.serialize(), &errs);
    CHECK(errs.empty());
    CHECK(back.profiles.size() == 1);
    const Profile* b = back.find("game.EXE");
    CHECK(b != nullptr);
    if (b) {
        CHECK(b->name == "My Game");
        CHECK(b->pacer.mode == Mode::VrrOptimized);
        CHECK(b->pacer.placement == Placement::Predictive);
        CHECK(b->headroom == Headroom::Fixed);
        CHECK_NEAR(b->headroom_fps, 4, 0);
        CHECK_NEAR(b->pacer.sync_offset_us, 1234.5, 1e-9);
        CHECK(b->wait.method == WaitMethod::TimerOnly);
        CHECK(b->max_frame_latency == 1);
        CHECK(b->auto_attach);
        CHECK(b->path == "C:\\Games\\My Game\\Game.exe");
        CHECK(b->args == "-dx12 -windowed");
        CHECK(!b->frame_stats && !b->power_optout);
        CHECK(b->steady && b->single_player);
        CHECK_NEAR(b->effective_fps(144), 140, 1e-9);
    }
    ProfileSet other = ProfileSet::parse("[profile]\nexe=game.exe\nfps=90\n[profile]\nexe=b.exe\n");
    CHECK(set.merge(other) == 2);
    CHECK(set.profiles.size() == 2);
    CHECK_NEAR(set.find("GAME.exe")->pacer.fps, 90, 0);
    CHECK(!other.profiles[0].single_player);  // never on by default
    errs.clear();
    ProfileSet::parse("[profile]\nexe=x.exe\nmode=warp\nfps=abc\nnot a line\n[weird]\n", &errs);
    CHECK(errs.size() == 4);
}

// ============================================================== anti-cheat
TEST(anticheat_running_is_refused_installed_is_not) {
    using A = AntiCheat;
    const ScanInput clean{"witcher3.exe", {"kernel32.dll", "dxgi.dll", "d3d11.dll"}, {"bin", "content"}, "steam.exe", {"steam.exe", "explorer.exe"}};
    auto level = [](const ScanInput& i) { return scan_for_anticheat(i).level; };
    CHECK(level(clean) == A::None);
    ScanInput i = clean;
    i.modules.push_back("EasyAntiCheat_x64.dll");
    CHECK(level(i) == A::Active);
    i = clean; i.parent_name = "start_protected_game.exe";
    CHECK(level(i) == A::Active);
    i = clean; i.exe_name = "VALORANT-Win64-Shipping.exe";
    CHECK(level(i) == A::Active);
    i = clean; i.unreadable = true;
    CHECK(level(i) == A::Active);
    // Another game's anti-cheat service is running, but this game has none.
    i = clean; i.processes.push_back("BEService.exe");
    CHECK(level(i) == A::None);

    // GTA V Enhanced as seen on a real PC. Story mode with BattlEye off:
    ScanInput gta{"GTA5_Enhanced.exe", {"dxgi.dll"}, {"BattlEye", "GTA5_Enhanced_BE.exe", "PlayGTAV.exe"}, "PlayGTAV.exe", {"steam.exe", "PlayGTAV.exe", "GTA5_Enhanced.exe"}};
    ScanVerdict v = scan_for_anticheat(gta);
    CHECK(v.level == A::Installed && !v.blocked() && v.product == "BattlEye");
    // BattlEye on: each sign alone is enough.
    i = gta; i.processes.push_back("BEService.exe");
    CHECK(level(i) == A::Active);
    i = gta; i.processes.push_back("GTA5_Enhanced_BE.exe");
    CHECK(level(i) == A::Active);
    i = gta; i.modules.push_back("BEClient_x64.dll");
    CHECK(level(i) == A::Active);
    i = gta; i.unreadable = true;
    v = scan_for_anticheat(i);
    CHECK(v.blocked() && v.product == "BattlEye" && v.reason.find("-nobattleye") != std::string::npos);
    // Single-player games with an online part, anti-cheat not running.
    CHECK(level({"eldenring.exe", {}, {"EasyAntiCheat", "start_protected_game.exe"}, "steam.exe", {}}) == A::Installed);
    CHECK(level({"bf4.exe", {}, {"pbsvc.exe"}, "steam.exe", {}}) == A::Installed);
    // Two products in the folder: the running one counts, whichever is found first.
    i = {"game.exe", {}, {"EasyAntiCheat", "BattlEye"}, "steam.exe", {"BEService.exe"}};
    v = scan_for_anticheat(i);
    CHECK(v.blocked() && v.product == "BattlEye");
    // Anti-cheat runs, but nothing ties it to this game: not refused, only looked at again later.
    i = clean; i.processes.push_back("EasyAntiCheat_EOS.exe");
    v = scan_for_anticheat(i);
    CHECK(v.level == A::None && v.other_running);
    CHECK(!scan_for_anticheat(clean).other_running);
}

TEST(profile_values_are_forced_into_range) {
    const double inf = std::numeric_limits<double>::infinity(), nan = std::numeric_limits<double>::quiet_NaN();
    Profile p = default_profile();
    p.pacer.fps = 0.01; p.pacer.guard_us = -1e12; p.pacer.sync_offset_us = -inf; p.wait.max_spin_us = nan; p.max_frame_latency = 999;
    p.pacer.mode = static_cast<Mode>(77);
    sanitize(p);
    CHECK_NEAR(p.pacer.fps, 1, 0);  // never waits longer than a second
    CHECK_NEAR(p.pacer.guard_us, 0, 0);
    CHECK(std::isfinite(p.pacer.sync_offset_us) && p.pacer.sync_offset_us >= 0);
    CHECK(std::isfinite(p.wait.max_spin_us) && p.wait.max_spin_us >= p.wait.min_spin_us);
    CHECK(p.max_frame_latency == 16 && p.pacer.mode == Mode::Off);
    for (double bad : {nan, -5.0, 0.0, -inf}) { p.pacer.fps = bad; sanitize(p); CHECK_NEAR(p.pacer.fps, 0, 0); }
    p.pacer.fps = 47.952; sanitize(p);
    CHECK_NEAR(p.pacer.fps, 47.952, 0);  // good values stay exactly as they are
    const ProfileSet set = ProfileSet::parse("[profile]\nexe=a.exe\nmode=precision\nfps=0.001\nguard_us=1e300\n");
    CHECK(set.profiles.size() == 1);
    CHECK_NEAR(set.profiles[0].pacer.fps, 1, 0);
    CHECK_NEAR(set.profiles[0].pacer.guard_us, 5000, 0);
}

// ============================================================== benchmark analysis
TEST(bench_analysis_perfect_pacing) {
    // Synthetic probe log at 60 fps with QPC 10 MHz, plus a matching PresentMon v1 CSV in which
    // every frame is displayed 5 ms after Present: anim error must be 0, latency known.
    const double f = 1e7, P = f / 60;
    std::string probe = "# paceprobe qpc_freq=10000000 seed=1\nframe,sim_qpc,call_qpc,ret_qpc,work_us\n";
    std::string pm = "Application,ProcessID,SwapChainAddress,Runtime,SyncInterval,PresentFlags,Dropped,TimeInQPC,"
                     "msInPresentAPI,msUntilRenderComplete,msUntilDisplayed,PresentMode,AllowsTearing\n";
    for (int i = 0; i < 600; i++) {
        long long sim = 1'000'000 + static_cast<long long>(i * P);
        long long call = sim + 30000, ret = call + 1000;
        probe += std::to_string(i) + "," + std::to_string(sim) + "," + std::to_string(call) + "," + std::to_string(ret) + ",3000\n";
        pm += "paceprobe.exe,1,0x1,DXGI,0,512," + std::string(i == 300 ? "1" : "0") + "," + std::to_string(call + 500) +
              ",0.1,1.0," + (i == 300 ? "0.0" : "5.0") + ",Hardware: Independent Flip,1\n";
    }
    ProbeLog pl = parse_probe_log(probe);
    PmLog l = parse_presentmon_csv(pm);
    CHECK(pl.error.empty() && l.error.empty());
    CHECK(l.qpc && l.frames.size() == 600);
    RunResult r = analyze_run(pl, &l, "test", 60, 1);
    CHECK(r.has_display);
    CHECK_NEAR(r.matched_pct, 100, 1e-9);
    CHECK_NEAR(r.dropped_pct, 100.0 / 600, 1e-9);
    CHECK_NEAR(r.present.avg_fps, 60, 0.01);
    CHECK_NEAR(r.latency_ms, 3.0 + 0.05 + 5.0, 0.01);
    CHECK_LE(r.anim_err_mean_ms, 0.001);  // the dropped frame spans 2 steps on both clocks
    CHECK(r.present_mode == "Hardware: Independent Flip");
    // PresentMon 2.x writes the QPC column as "QPCTime" (and also TimeInSeconds).
    std::string pm2 = "Application,ProcessID,SwapChainAddress,Runtime,SyncInterval,PresentFlags,Dropped,TimeInSeconds,"
                      "msInPresentAPI,msBetweenPresents,AllowsTearing,PresentMode,msUntilRenderComplete,msUntilDisplayed,"
                      "msBetweenDisplayChange,QPCTime\n"
                      "paceprobe.exe,1,0x1,DXGI,0,512,0,0.04,0.04,16.67,1,Hardware: Independent Flip,2.3,2.4,16.6,47610572743\n";
    PmLog l2 = parse_presentmon_csv(pm2);
    CHECK(l2.qpc && l2.frames.size() == 1);
    if (!l2.frames.empty()) CHECK_NEAR(l2.frames[0].time, 47610572743.0, 0);
    // Application-side only (no PresentMon).
    RunResult a = analyze_run(pl, nullptr, "test", 60, 1);
    CHECK(!a.has_display);
    CHECK_NEAR(a.present.avg_fps, 60, 0.01);
    CHECK_NEAR(a.latency_ms, 3.1, 0.01);
}

TEST(telemetry_csv_analysis) {
    // 60 fps predictive-like run: Present every 16.667 ms, released 10 ms before each Present.
    std::string csv = "frame,present_call_ms,present_start_ms,present_end_ms,release_ms,deadline_ms,interval_ms,wait_ms,"
                      "spin_us,sleep_us,missed,aligned,fallback,sync_interval,tearing,present_id,display_present_id,display_ms,scanline\n";
    for (int i = 0; i < 400; i++) {
        double ps = 2000 + i * (1000.0 / 60);
        double rel = ps + 1000.0 / 60 - 10.0;  // next frame starts 10 ms before the next Present
        char b[256];
        std::snprintf(b, sizeof b, "%d,%.4f,%.4f,%.4f,%.4f,%.4f,0,0,400,9000,%d,0,0,0,1,%d,0,0,-1\n", i, ps - 0.1, ps, ps + 0.04, rel,
                      ps, i == 200 ? 1 : 0, i + 1);
        csv += b;
    }
    TelemetryResult t = analyze_telemetry_csv(csv, 60, 1.0);
    CHECK(t.ok);
    CHECK_NEAR(t.avg_fps, 60, 0.01);
    CHECK_LE(t.present.sd_ms, 1e-3);
    CHECK_NEAR(t.latency_ms, 10.0, 1e-3);
    CHECK(t.missed == 1);
    CHECK_NEAR(t.spin_cpu_pct, 100.0 * 0.4 / (1000.0 / 60), 0.05);
    CHECK_NEAR(reference_fps(144, 120), 0, 0);   // refresh snap: measure against the mean
    CHECK_NEAR(reference_fps(60, 59.99), 60, 0);
}

int main(int argc, char** argv) { return check::run_all(argc, argv); }
