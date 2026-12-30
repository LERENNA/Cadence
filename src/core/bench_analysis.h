// Benchmark analysis: paceprobe frame logs + (optional) PresentMon v1 CSV captures.
//
// Three clocks of the same frame are compared:
//   sim     - paceprobe's frame start (when a game samples input / animation time)
//   present - PresentMon's Present start (after any limiter hook), or the probe's Present
//             return when PresentMon is not available (application-side only)
//   display - PresentMon's on-screen time (ground truth for what the display showed)
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include "stats.h"

namespace cadence {

struct ProbeFrame { int64_t sim = 0, call = 0, ret = 0; double work_us = 0; };
struct ProbeLog {
    double qpc_freq = 1e7;
    std::string header;  // raw "# paceprobe ..." line (test conditions)
    std::vector<ProbeFrame> frames;
    std::string error;
};
ProbeLog parse_probe_log(std::string_view text);

struct PmFrame {
    double time = 0;  // QPC ticks if PmLog::qpc, else seconds
    bool displayed = false;
    double ms_until_displayed = 0;
    double ms_in_present = 0;
    int sync_interval = -1;
    int allows_tearing = -1;
    std::string present_mode;
};
struct PmLog {
    bool qpc = false;
    std::vector<PmFrame> frames;
    std::string error;
};
PmLog parse_presentmon_csv(std::string_view text);

struct RunResult {
    std::string limiter;
    double fps = 0;
    int repeat = 0;
    bool has_display = false;  // PresentMon data present
    size_t frames = 0;
    double avg_fps = 0;
    IntervalSummary present;   // Present intervals (PresentMon) or probe present-return intervals
    IntervalSummary display;   // display-change intervals (PresentMon only)
    IntervalSummary start;     // frame-start intervals (probe sim clock)
    double dropped_pct = 0;
    double matched_pct = 0;
    double anim_err_mean_ms = 0, anim_err_p99_ms = 0, anim_err_rms_ms = 0;
    double latency_ms = 0, latency_p99_ms = 0;  // sim -> display (or sim -> present return)
    std::string present_mode;  // most common PresentMon PresentMode
    int sync_interval = -1;
};

// Either log may be empty; `fps` <= 0 means uncapped (reference = mean interval).
// `reference_fps` (< 0: same as fps, 0: use the mean) sets what pacing deviation is measured
// against - e.g. the snapped rate of a refresh-aligned run.
RunResult analyze_run(const ProbeLog& probe, const PmLog* pm, std::string limiter, double fps, int repeat,
                      double reference_fps = -1.0);

// Reference rate for pacing deviation: the nominal target, unless the run deliberately ran at a
// different rate (refresh-aligned snapping, or a limiter that could not reach the target), in
// which case 0 (= measure against the mean).
double reference_fps(double nominal_fps, double measured_avg_fps);

// Cadence in-game telemetry (cadencectl record / GUI CSV): true Present calls, measured inside
// the game. Frame start of frame k = release of frame k-1 (when Present returned to the game).
struct TelemetryResult {
    bool ok = false;
    size_t frames = 0;
    IntervalSummary present;  // intervals between real Present calls
    IntervalSummary start;    // intervals between frame starts (game released)
    double latency_ms = 0, latency_p99_ms = 0;  // frame start -> real Present call
    double spin_cpu_pct = 0;  // limiter spin time, % of one core
    int64_t missed = 0;
    double avg_fps = 0;
};
TelemetryResult analyze_telemetry_csv(std::string_view text, double nominal_fps, double skip_seconds);

// Skips the first `seconds` of probe frames (warm-up) - applied before analysis.
void trim_probe_warmup(ProbeLog& log, double seconds);

}  // namespace cadence
