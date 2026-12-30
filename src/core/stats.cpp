#include "stats.h"
#include <algorithm>
#include <cmath>
#include <numeric>

namespace cadence {

double percentile_sorted(std::span<const double> s, double p) {
    if (s.empty()) return 0.0;
    if (p <= 0) return s.front();
    if (p >= 1) return s.back();
    double pos = p * static_cast<double>(s.size() - 1);
    size_t i = static_cast<size_t>(pos);
    double frac = pos - static_cast<double>(i);
    if (i + 1 >= s.size()) return s.back();
    return s[i] + (s[i + 1] - s[i]) * frac;
}

double percentile(std::span<const double> v, double p) {
    std::vector<double> s(v.begin(), v.end());
    std::sort(s.begin(), s.end());
    return percentile_sorted(s, p);
}

static double mean_of_worst(const std::vector<double>& sorted, double fraction) {
    size_t n = std::max<size_t>(1, static_cast<size_t>(std::floor(sorted.size() * fraction)));
    n = std::min(n, sorted.size());
    double sum = std::accumulate(sorted.end() - static_cast<ptrdiff_t>(n), sorted.end(), 0.0);
    return sum / static_cast<double>(n);
}

IntervalSummary summarize_intervals(std::span<const double> iv, double target_ms) {
    IntervalSummary r;
    std::vector<double> v;
    v.reserve(iv.size());
    for (double x : iv) if (std::isfinite(x) && x >= 0) v.push_back(x);
    r.count = v.size();
    if (v.size() < 2) return r;

    const double n = static_cast<double>(v.size());
    const double sum = std::accumulate(v.begin(), v.end(), 0.0);
    r.mean_ms = sum / n;
    r.avg_fps = r.mean_ms > 0 ? 1000.0 / r.mean_ms : 0;
    double var = 0;
    for (double x : v) var += (x - r.mean_ms) * (x - r.mean_ms);
    r.variance_ms2 = var / n;
    r.sd_ms = std::sqrt(r.variance_ms2);

    const double ref = target_ms > 0 ? target_ms : r.mean_ms;
    std::vector<double> dev(v.size());
    size_t w025 = 0, w1 = 0, stutters = 0;
    for (size_t i = 0; i < v.size(); i++) {
        dev[i] = std::fabs(v[i] - ref);
        w025 += dev[i] <= 0.25;
        w1 += dev[i] <= 1.0;
        stutters += v[i] > 1.5 * ref;
    }
    r.within_025_pct = 100.0 * static_cast<double>(w025) / n;
    r.within_1_pct = 100.0 * static_cast<double>(w1) / n;
    r.dev_mean_ms = std::accumulate(dev.begin(), dev.end(), 0.0) / n;
    std::sort(dev.begin(), dev.end());
    r.dev_p99_ms = percentile_sorted(dev, 0.99);
    r.dev_max_ms = dev.back();
    r.stutters_per_min = sum > 0 ? static_cast<double>(stutters) / (sum / 60000.0) : 0;

    std::vector<double> f2f;
    f2f.reserve(v.size() - 1);
    for (size_t i = 1; i < v.size(); i++) f2f.push_back(std::fabs(v[i] - v[i - 1]));
    r.f2f_mean_ms = std::accumulate(f2f.begin(), f2f.end(), 0.0) / static_cast<double>(f2f.size());
    std::sort(f2f.begin(), f2f.end());
    r.f2f_p99_ms = percentile_sorted(f2f, 0.99);

    std::vector<double> s = v;
    std::sort(s.begin(), s.end());
    r.median_ms = percentile_sorted(s, 0.5);
    r.p95_ms = percentile_sorted(s, 0.95);
    r.p99_ms = percentile_sorted(s, 0.99);
    r.p999_ms = percentile_sorted(s, 0.999);
    r.max_ms = s.back();
    double w1m = mean_of_worst(s, 0.01), w01m = mean_of_worst(s, 0.001);
    r.low1_fps = w1m > 0 ? 1000.0 / w1m : 0;
    r.low01_fps = w01m > 0 ? 1000.0 / w01m : 0;
    return r;
}

}  // namespace cadence
