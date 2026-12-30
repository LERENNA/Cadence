// Frame-time statistics shared by the GUI, the CLI recorder and the benchmark analyzer.
#pragma once
#include <span>
#include <vector>

namespace cadence {

// Linear-interpolated percentile (p in [0,1]) of an unsorted sample. Copies the input.
double percentile(std::span<const double> v, double p);
// Same, on data already sorted ascending.
double percentile_sorted(std::span<const double> sorted, double p);

struct IntervalSummary {
    size_t count = 0;
    double avg_fps = 0;
    double mean_ms = 0, median_ms = 0, p95_ms = 0, p99_ms = 0, p999_ms = 0, max_ms = 0;
    double sd_ms = 0, variance_ms2 = 0;
    // Pacing: deviation from the target interval (or from the mean if no target).
    double dev_mean_ms = 0, dev_p99_ms = 0, dev_max_ms = 0;
    double within_025_pct = 0, within_1_pct = 0;  // % of intervals within +-0.25 / +-1 ms
    // Frame-to-frame change |iv[i] - iv[i-1]|: what the eye sees as judder.
    double f2f_mean_ms = 0, f2f_p99_ms = 0;
    double low1_fps = 0, low01_fps = 0;  // 1% / 0.1% low: 1000 / mean of the worst 1% / 0.1%
    double stutters_per_min = 0;         // intervals > 1.5x reference
};

// intervals in milliseconds; target_ms <= 0 means "use the mean as reference".
IntervalSummary summarize_intervals(std::span<const double> intervals_ms, double target_ms);

}  // namespace cadence
