#include "pacer.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace cadence {

// ---------------------------------------------------------------- enum names
const char* to_string(Mode m) {
    switch (m) {
        case Mode::Off: return "off";
        case Mode::Precision: return "precision";
        case Mode::RefreshAligned: return "refresh";
        case Mode::VrrOptimized: return "vrr";
        case Mode::FrameGen: return "framegen";
        case Mode::Reflex: return "reflex";
    }
    return "?";
}
const char* to_string(Placement p) {
    switch (p) {
        case Placement::FrontEdge: return "front";
        case Placement::BackEdge: return "back";
        case Placement::Predictive: return "predictive";
    }
    return "?";
}
const char* to_string(WaitMethod w) {
    switch (w) {
        case WaitMethod::Hybrid: return "hybrid";
        case WaitMethod::TimerOnly: return "timer";
        case WaitMethod::LegacySleep: return "sleep";
    }
    return "?";
}
const char* to_string(Headroom h) { return h == Headroom::Auto ? "auto" : "fixed"; }

static bool ieq(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = static_cast<char>(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = static_cast<char>(y - 'A' + 'a');
        if (x != y) return false;
    }
    return true;
}
std::optional<Mode> parse_mode(std::string_view s) {
    if (ieq(s, "off") || ieq(s, "uncapped")) return Mode::Off;
    if (ieq(s, "precision")) return Mode::Precision;
    if (ieq(s, "refresh") || ieq(s, "refresh-aligned")) return Mode::RefreshAligned;
    if (ieq(s, "vrr")) return Mode::VrrOptimized;
    if (ieq(s, "framegen")) return Mode::FrameGen;
    if (ieq(s, "reflex")) return Mode::Reflex;
    return std::nullopt;
}
std::optional<Placement> parse_placement(std::string_view s) {
    if (ieq(s, "front")) return Placement::FrontEdge;
    if (ieq(s, "back")) return Placement::BackEdge;
    if (ieq(s, "predictive")) return Placement::Predictive;
    return std::nullopt;
}
std::optional<WaitMethod> parse_wait_method(std::string_view s) {
    if (ieq(s, "hybrid")) return WaitMethod::Hybrid;
    if (ieq(s, "timer")) return WaitMethod::TimerOnly;
    if (ieq(s, "sleep")) return WaitMethod::LegacySleep;
    return std::nullopt;
}
std::optional<Headroom> parse_headroom(std::string_view s) {
    if (ieq(s, "auto")) return Headroom::Auto;
    if (ieq(s, "fixed")) return Headroom::Fixed;
    return std::nullopt;
}

// ---------------------------------------------------------------- pacer
void Pacer::configure(const PacerConfig& cfg, double fps) {
    cfg_ = cfg;
    const double f = clk_.freq();
    period_ = (fps > 0.0) ? f / fps : 0.0;
    guard_ = cfg.guard_us * 1e-6 * f;
    offset_ = cfg.sync_offset_us * 1e-6 * f;
    // Lateness below this is treated as on time (keeps the average rate exact).
    tol_ = 50e-6 * f;
    wp_.reset();
    wp_.set_decay(cfg.predictor_decay_us * 1e-6 * f);
    st_.effective_fps = active() ? fps : 0.0;
    st_.refresh_divisor = 0;
    st_.predicted_work = 0;
    reset_grid();
}

void Pacer::set_fps(double fps) {
    if (fps <= 0.0 || period_ <= 0.0) return;
    period_ = clk_.freq() / fps;
    st_.effective_fps = active() ? fps : 0.0;
}

void Pacer::reset_grid() {
    anchored_ = false;
    aligned_last_ = false;
    have_post_ = false;
}

void Pacer::hit_grid(Ticks t, FrameTiming& ft, WaitResult& w) {
    if (!anchored_) {
        anchored_ = true;
        next_ = static_cast<double>(t);
    } else if (static_cast<double>(t) < next_) {
        w += clk_.wait_until(static_cast<Ticks>(next_));
    } else if (static_cast<double>(t) - next_ > tol_) {
        st_.missed++;
        ft.flags |= kFrameMissed;
        next_ = static_cast<double>(t);  // re-anchor: no catch-up burst
    }
    ft.deadline = static_cast<Ticks>(next_);
    next_ += period_;
}

void Pacer::hit_refresh(Ticks t, FrameTiming& ft, const RefreshEstimate& e) {
    const double P = e.period;
    const int N = std::max(1, static_cast<int>(std::lround(period_ / P)));
    st_.refresh_divisor = N;
    st_.effective_fps = clk_.freq() / (N * P);
    const double now = static_cast<double>(t);
    double want;
    if (aligned_last_) {
        // Advance N refreshes from the last target, re-snapped to the current model so the
        // schedule follows display-clock drift and phase refinements.
        want = e.nearest_vblank(last_vblank_ + N * P);
    } else if (anchored_) {
        // (Re-)entering alignment while a grid is running (start-up, after a fallback frame):
        // take the vblank nearest the running grid, so the cadence does not jump by a refresh.
        want = e.nearest_vblank(next_ + offset_);
    } else {
        want = e.next_vblank_at_or_after(now + offset_);
    }
    if (want - offset_ < now - tol_) {
        if (aligned_last_ || anchored_) { st_.missed++; ft.flags |= kFrameMissed; }
        want = e.next_vblank_at_or_after(now + offset_);
    }
    double deadline = want - offset_;
    if (now < deadline) ft.pre += clk_.wait_until(static_cast<Ticks>(deadline));
    last_vblank_ = want;
    aligned_last_ = true;
    ft.deadline = static_cast<Ticks>(deadline);
    ft.target_vblank = want;
    ft.flags |= kFrameAligned;
    // Provisional grid for the predictive release and for a fallback that keeps the cadence.
    anchored_ = true;
    next_ = want + N * P - offset_;
}

void Pacer::before_present(FrameTiming& ft, const RefreshEstimate* refresh) {
    if (!active()) return;
    ft.flags |= kFramePaced;
    Ticks t = clk_.now();
    if (placement() == Placement::Predictive && have_post_) {
        wp_.add(static_cast<double>(t - post_exit_));
    }
    if (cfg_.mode == Mode::RefreshAligned) {
        // Hysteresis: start aligning at min_confidence, keep aligning down to 70 % of it, so a
        // confidence value hovering at the threshold cannot toggle alignment every frame.
        bool ok = false;
        if (refresh && refresh->state == RefreshState::Locked) {
            double need = aligned_last_ ? 0.7 * cfg_.min_confidence : cfg_.min_confidence;
            ok = refresh->confidence >= need && refresh->period > 0;
        }
        if (ok) {
            hit_refresh(t, ft, *refresh);
            st_.frames++;
            return;
        }
        ft.flags |= kFrameFallback;
        aligned_last_ = false;
        st_.effective_fps = clk_.freq() / period_;
        st_.refresh_divisor = 0;
    }
    if (placement() == Placement::FrontEdge || placement() == Placement::Predictive) {
        hit_grid(t, ft, ft.pre);
        st_.frames++;
    }
}

void Pacer::after_present(FrameTiming& ft) {
    if (!active()) return;
    Ticks t = clk_.now();
    if (placement() == Placement::BackEdge) {
        hit_grid(t, ft, ft.post);  // the next frame *start* sits on the grid
        st_.frames++;
    } else if (placement() == Placement::Predictive) {
        // next_ is the upcoming Present deadline. Release the game so its predicted work
        // finishes `guard` before that deadline. The release point needs no microsecond
        // precision (the guard and the precise pre-Present wait absorb it), so it uses the
        // coarse wait: timer only, waking slightly early - no spin. Measured: the precise
        // release wait cost 17 % of a core at 144 FPS for no pacing benefit.
        if (wp_.count() >= 8) {
            double w = std::min(wp_.value(), period_ - guard_);
            st_.predicted_work = w;
            double release = next_ - w - guard_;
            if (static_cast<double>(t) < release) ft.post += clk_.wait_until_coarse(static_cast<Ticks>(release));
        }
        post_exit_ = clk_.now();
        have_post_ = true;
    }
}

}  // namespace cadence
