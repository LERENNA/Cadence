// Turning DLL frame records into CSV and summary statistics (GUI recorder + cadencectl record).
#pragma once
#include <string>
#include <vector>
#include "protocol.h"
#include "stats.h"

namespace cadence {

struct RecordSummary {
    size_t frames = 0;
    int64_t missed = 0;
    IntervalSummary present;   // application-side: intervals between real Present calls
    IntervalSummary display;   // OS-reported display intervals (only if available)
    bool has_display = false;
    double spin_us_per_frame = 0, sleep_us_per_frame = 0;
    double spin_cpu_pct = 0;   // spin time / wall time, % of one core
    double wait_ms_mean = 0;   // total limiter wait per frame
    double present_ms_mean = 0;  // time inside the real Present
    double target_ms = 0;
};

RecordSummary summarize_records(const std::vector<proto::FrameRecord>& recs, double qpc_freq, double target_fps);
std::string records_to_csv(const std::vector<proto::FrameRecord>& recs, double qpc_freq);
std::string summary_to_text(const RecordSummary& s);

}  // namespace cadence
