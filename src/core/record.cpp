#include "record.h"
#include <cstdio>
#include <map>
#include "pacer.h"

namespace cadence {

RecordSummary summarize_records(const std::vector<proto::FrameRecord>& r, double f, double target_fps) {
    RecordSummary s;
    s.frames = r.size();
    s.target_ms = target_fps > 0 ? 1000.0 / target_fps : 0.0;
    if (r.size() < 2) return s;
    std::vector<double> iv;
    iv.reserve(r.size());
    double spin = 0, sleep = 0, wait = 0, inp = 0;
    for (size_t i = 0; i < r.size(); i++) {
        if (i) iv.push_back((r[i].present_start - r[i - 1].present_start) * 1e3 / f);
        spin += r[i].spin_ticks;
        sleep += r[i].sleep_ticks;
        wait += static_cast<double>((r[i].present_start - r[i].present_call) + (r[i].release - r[i].present_end));
        inp += static_cast<double>(r[i].present_end - r[i].present_start);
        s.missed += (r[i].flags & kFrameMissed) != 0;
    }
    const double n = static_cast<double>(r.size());
    s.present = summarize_intervals(iv, s.target_ms);
    s.spin_us_per_frame = spin * 1e6 / f / n;
    s.sleep_us_per_frame = sleep * 1e6 / f / n;
    s.wait_ms_mean = wait * 1e3 / f / n;
    s.present_ms_mean = inp * 1e3 / f / n;
    double wall = static_cast<double>(r.back().release - r.front().present_call);
    s.spin_cpu_pct = wall > 0 ? 100.0 * spin / wall : 0;

    // Display timing: one value per distinct displayed present id (OS-reported).
    std::map<uint32_t, int64_t> disp;
    for (auto& x : r)
        if (x.flags & proto::kRecDisplayValid) disp.emplace(x.display_present_id, x.display_qpc);
    if (disp.size() > 10) {
        std::vector<double> dv;
        int64_t prev = 0;
        uint32_t prev_id = 0;
        bool first = true;
        for (auto& [id, q] : disp) {
            if (!first && id == prev_id + 1) dv.push_back((q - prev) * 1e3 / f);
            prev = q;
            prev_id = id;
            first = false;
        }
        if (dv.size() > 10) { s.display = summarize_intervals(dv, s.target_ms); s.has_display = true; }
    }
    return s;
}

std::string records_to_csv(const std::vector<proto::FrameRecord>& r, double f) {
    std::string out =
        "frame,present_call_ms,present_start_ms,present_end_ms,release_ms,deadline_ms,interval_ms,wait_ms,"
        "spin_us,sleep_us,missed,aligned,fallback,sync_interval,tearing,present_id,display_present_id,display_ms,scanline\n";
    if (r.empty()) return out;
    const int64_t t0 = r.front().present_call;
    auto ms = [&](int64_t t) { return t ? (t - t0) * 1e3 / f : 0.0; };
    char line[512];
    for (size_t i = 0; i < r.size(); i++) {
        const auto& x = r[i];
        double iv = i ? (x.present_start - r[i - 1].present_start) * 1e3 / f : 0.0;
        double wait = ((x.present_start - x.present_call) + (x.release - x.present_end)) * 1e3 / f;
        bool dv = (x.flags & proto::kRecDisplayValid) != 0;
        std::snprintf(line, sizeof line, "%zu,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.1f,%.1f,%d,%d,%d,%u,%d,%u,%u,%.4f,%d\n", i,
                      ms(x.present_call), ms(x.present_start), ms(x.present_end), ms(x.release), ms(x.deadline), iv, wait,
                      x.spin_ticks * 1e6 / f, x.sleep_ticks * 1e6 / f, (x.flags & kFrameMissed) ? 1 : 0,
                      (x.flags & kFrameAligned) ? 1 : 0, (x.flags & kFrameFallback) ? 1 : 0, x.sync_interval,
                      (x.flags & proto::kRecTearing) ? 1 : 0, x.present_id, dv ? x.display_present_id : 0,
                      dv ? ms(x.display_qpc) : 0.0, (x.flags & proto::kRecScanlineValid) ? x.scanline : -1);
        out += line;
    }
    return out;
}

std::string summary_to_text(const RecordSummary& s) {
    char b[2048];
    const auto& p = s.present;
    int n = std::snprintf(b, sizeof b,
        "frames %zu  avg %.3f fps  missed deadlines %lld\n"
        "present interval (application-side, real Present calls):\n"
        "  mean %.3f  median %.3f  p95 %.3f  p99 %.3f  p99.9 %.3f  max %.3f ms\n"
        "  sd %.4f ms  pacing dev mean %.4f / p99 %.4f / max %.3f ms  within +-0.25 ms %.2f%%\n"
        "  1%% low %.2f fps  0.1%% low %.2f fps  frame-to-frame p99 %.4f ms\n"
        "limiter cost: wait %.3f ms/frame (sleep %.0f us, spin %.0f us = %.2f%% of one core), in Present %.3f ms\n",
        s.frames, p.avg_fps, static_cast<long long>(s.missed), p.mean_ms, p.median_ms, p.p95_ms, p.p99_ms, p.p999_ms,
        p.max_ms, p.sd_ms, p.dev_mean_ms, p.dev_p99_ms, p.dev_max_ms, p.within_025_pct, p.low1_fps, p.low01_fps,
        p.f2f_p99_ms, s.wait_ms_mean, s.sleep_us_per_frame, s.spin_us_per_frame, s.spin_cpu_pct, s.present_ms_mean);
    std::string out(b, n > 0 ? static_cast<size_t>(n) : 0);
    if (s.has_display) {
        const auto& d = s.display;
        n = std::snprintf(b, sizeof b,
            "display interval (OS-reported via DXGI frame statistics, not a photon measurement):\n"
            "  mean %.3f  p99 %.3f  max %.3f ms  sd %.4f ms  within +-0.25 ms %.2f%%\n",
            d.mean_ms, d.p99_ms, d.max_ms, d.sd_ms, d.within_025_pct);
        out.append(b, n > 0 ? static_cast<size_t>(n) : 0);
    } else {
        out += "display interval: not available (DXGI frame statistics unavailable for this swap chain)\n";
    }
    return out;
}

}  // namespace cadence
