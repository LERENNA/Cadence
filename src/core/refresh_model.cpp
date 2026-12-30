#include "refresh_model.h"
#include <algorithm>
#include <cmath>

namespace cadence {

const char* to_string(RefreshState s) {
    switch (s) {
        case RefreshState::NoSignal: return "no signal";
        case RefreshState::Learning: return "learning";
        case RefreshState::Locked: return "locked";
        case RefreshState::Unstable: return "unstable";
    }
    return "?";
}

double RefreshEstimate::next_vblank_at_or_after(double t) const {
    if (period <= 0) return t;
    double k = std::ceil((t - t0) / period);
    return t0 + k * period;
}

double RefreshEstimate::nearest_vblank(double t) const {
    if (period <= 0) return t;
    double k = std::round((t - t0) / period);
    return t0 + k * period;
}

RefreshModel::RefreshModel(double freq) : freq_(freq) { samples_.reserve(max_samples_ + 1); }

void RefreshModel::set_nominal_hz(double hz) {
    double p = hz > 0 ? freq_ / hz : 0.0;
    if (nominal_period_ > 0 && p > 0 && std::fabs(p - nominal_period_) / nominal_period_ > 0.001) reset();
    nominal_period_ = p;
    fit_.nominal_period = p;
}

void RefreshModel::reset() {
    samples_.clear();
    fit_ = RefreshEstimate{};
    fit_.nominal_period = nominal_period_;
    bad_streak_ = 0;
}

static double percentile_inplace(std::vector<double>& v, double p) {
    if (v.empty()) return 0.0;
    size_t k = static_cast<size_t>(p * (v.size() - 1) + 0.5);
    std::nth_element(v.begin(), v.begin() + k, v.end());
    return v[k];
}

void RefreshModel::add_sample(Ticks t) {
    if (!samples_.empty() && t <= samples_.back()) return;  // out of order / duplicate
    // A locked model that suddenly stops matching (refresh change, VRR kicking in): count it.
    if (fit_.state == RefreshState::Locked && fit_.period > 0) {
        double r = static_cast<double>(t) - fit_.nearest_vblank(static_cast<double>(t));
        bad_streak_ = (std::fabs(r) > 0.25 * fit_.period) ? bad_streak_ + 1 : 0;
    }
    samples_.push_back(t);
    if (samples_.size() > max_samples_) samples_.erase(samples_.begin());
    if (bad_streak_ >= 8) {  // the grid moved: start over from the recent samples only
        std::vector<Ticks> recent(samples_.end() - 8, samples_.end());
        reset();
        samples_ = recent;
    }
    refit();
    fit_.last_sample = t;
}

void RefreshModel::refit() {
    const size_t n = samples_.size();
    fit_.samples = static_cast<int>(n);
    if (n < 16) { fit_.state = RefreshState::Learning; fit_.confidence = 0; return; }

    // Period guess for index assignment: previous fit, else nominal, else median spacing.
    double P = fit_.period > 0 ? fit_.period : nominal_period_;
    if (P <= 0) {
        std::vector<double> d;
        d.reserve(n - 1);
        for (size_t i = 1; i < n; i++) d.push_back(static_cast<double>(samples_[i] - samples_[i - 1]));
        P = percentile_inplace(d, 0.5);
        if (P <= 0) return;
    }

    const Ticks ref = samples_.front();
    std::vector<double> x(n), y(n);
    for (size_t i = 0; i < n; i++) {
        y[i] = static_cast<double>(samples_[i] - ref);
        x[i] = std::round(y[i] / P);
    }
    auto fit_line = [&](const std::vector<char>& use, double& a, double& b) {
        double sx = 0, sy = 0, m = 0;
        for (size_t i = 0; i < n; i++) if (use[i]) { sx += x[i]; sy += y[i]; m++; }
        if (m < 8) return false;
        double mx = sx / m, my = sy / m, sxx = 0, sxy = 0;
        for (size_t i = 0; i < n; i++) if (use[i]) { sxx += (x[i] - mx) * (x[i] - mx); sxy += (x[i] - mx) * (y[i] - my); }
        if (sxx <= 0) return false;
        b = sxy / sxx;
        a = my - b * mx;
        return true;
    };
    std::vector<char> use(n, 1);
    double a = 0, b = P;
    if (!fit_line(use, a, b)) return;
    // Second pass without the upper 20% of residuals (preempted wake-ups).
    std::vector<double> res(n);
    for (size_t i = 0; i < n; i++) res[i] = y[i] - (a + b * x[i]);
    std::vector<double> tmp = res;
    double cut = percentile_inplace(tmp, 0.8);
    for (size_t i = 0; i < n; i++) use[i] = res[i] <= cut;
    fit_line(use, a, b);
    for (size_t i = 0; i < n; i++) res[i] = y[i] - (a + b * x[i]);
    tmp = res;
    double p05 = percentile_inplace(tmp, 0.05);
    double p10 = percentile_inplace(tmp, 0.10);
    double p90 = percentile_inplace(tmp, 0.90);

    fit_.period = b;
    fit_.t0 = static_cast<double>(ref) + a + p05;
    fit_.jitter = p90 - p10;

    bool period_off = nominal_period_ > 0 && std::fabs(b - nominal_period_) / nominal_period_ > 0.01;
    bool spread = fit_.jitter > 0.15 * b;
    double c_samples = std::min(1.0, static_cast<double>(n) / 120.0);
    double c_jitter = std::clamp(1.0 - fit_.jitter / (0.10 * b), 0.0, 1.0);
    fit_.confidence = (period_off || spread) ? 0.0 : c_samples * c_jitter;
    if (period_off || spread) {
        fit_.state = RefreshState::Unstable;
        fit_.period = nominal_period_ > 0 ? nominal_period_ : b;  // keep indexing sane next time
    } else {
        fit_.state = fit_.confidence >= 0.5 ? RefreshState::Locked : RefreshState::Learning;
    }
}

RefreshEstimate RefreshModel::estimate(Ticks now) const {
    RefreshEstimate e = fit_;
    // Stale: no vblank for 100 ms or 4 periods, whichever is longer.
    double stale = std::max(0.1 * freq_, 4.0 * (e.period > 0 ? e.period : 0.0));
    if (samples_.empty() || static_cast<double>(now - e.last_sample) > stale) {
        e.state = RefreshState::NoSignal;
        e.confidence = 0.0;
    }
    return e;
}

}  // namespace cadence
