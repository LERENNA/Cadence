#include "bench_analysis.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <map>
#include <string>

namespace cadence {

namespace {

std::string lower(std::string_view s) {
    std::string r(s);
    for (char& c : r) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return r;
}

// Splits one CSV line (PresentMon and paceprobe never quote fields).
void split(std::string_view line, std::vector<std::string_view>& out) {
    out.clear();
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.remove_suffix(1);
    size_t s = 0;
    for (size_t i = 0; i <= line.size(); i++) {
        if (i == line.size() || line[i] == ',') { out.push_back(line.substr(s, i - s)); s = i + 1; }
    }
}

bool num(std::string_view s, double& v) {
    while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
    if (s.empty()) return false;
    auto r = std::from_chars(s.data(), s.data() + s.size(), v);
    return r.ec == std::errc{};
}

template <typename F>
void for_lines(std::string_view text, F&& f) {
    while (!text.empty()) {
        size_t nl = text.find('\n');
        f(text.substr(0, nl));
        if (nl == std::string_view::npos) break;
        text.remove_prefix(nl + 1);
    }
}

}  // namespace

ProbeLog parse_probe_log(std::string_view text) {
    ProbeLog log;
    std::vector<std::string_view> f;
    bool have_cols = false;
    int c_sim = -1, c_call = -1, c_ret = -1, c_work = -1;
    for_lines(text, [&](std::string_view line) {
        if (line.empty()) return;
        if (line[0] == '#') {
            log.header = std::string(line);
            size_t p = line.find("qpc_freq=");
            if (p != std::string_view::npos) {
                double v;
                std::string_view rest = line.substr(p + 9);
                rest = rest.substr(0, rest.find(' '));
                if (num(rest, v) && v > 0) log.qpc_freq = v;
            }
            return;
        }
        split(line, f);
        if (!have_cols) {
            for (int i = 0; i < static_cast<int>(f.size()); i++) {
                std::string n = lower(f[i]);
                if (n == "sim_qpc") c_sim = i;
                else if (n == "call_qpc") c_call = i;
                else if (n == "ret_qpc") c_ret = i;
                else if (n == "work_us") c_work = i;
            }
            have_cols = true;
            if (c_sim < 0 || c_call < 0 || c_ret < 0) log.error = "probe log: missing columns";
            return;
        }
        if (c_sim < 0 || c_call < 0 || c_ret < 0) return;
        int need = std::max({c_sim, c_call, c_ret});
        if (static_cast<int>(f.size()) <= need) return;
        double a, b, c, w = 0;
        if (!num(f[c_sim], a) || !num(f[c_call], b) || !num(f[c_ret], c)) return;
        if (c_work >= 0 && c_work < static_cast<int>(f.size())) num(f[c_work], w);
        log.frames.push_back({static_cast<int64_t>(a), static_cast<int64_t>(b), static_cast<int64_t>(c), w});
    });
    if (log.frames.empty() && log.error.empty()) log.error = "probe log: no frames";
    return log;
}

PmLog parse_presentmon_csv(std::string_view text) {
    PmLog log;
    std::vector<std::string_view> f;
    std::map<std::string, int> col;
    bool header = false;
    int c_time = -1, c_drop = -1, c_until = -1, c_inp = -1, c_sync = -1, c_tear = -1, c_mode = -1, c_sc = -1;
    std::map<std::string, size_t> sc_count;
    std::vector<std::string> sc_of;
    for_lines(text, [&](std::string_view line) {
        if (line.empty()) return;
        split(line, f);
        if (!header) {
            for (int i = 0; i < static_cast<int>(f.size()); i++) col[lower(f[i])] = i;
            auto get = [&](std::initializer_list<const char*> names) {
                for (auto n : names) { auto it = col.find(n); if (it != col.end()) return it->second; }
                return -1;
            };
            c_time = get({"qpctime", "timeinqpc"});  // PresentMon 2.x v1 CSV: QPCTime; 1.x: TimeInQPC
            if (c_time >= 0) log.qpc = true;
            else c_time = get({"timeinseconds"});
            c_drop = get({"dropped"});
            c_until = get({"msuntildisplayed"});
            c_inp = get({"msinpresentapi"});
            c_sync = get({"syncinterval"});
            c_tear = get({"allowstearing"});
            c_mode = get({"presentmode"});
            c_sc = get({"swapchainaddress"});
            header = true;
            if (c_time < 0) log.error = "PresentMon CSV: no TimeInQPC/TimeInSeconds column (use --v1_metrics --qpc_time)";
            return;
        }
        if (c_time < 0 || c_time >= static_cast<int>(f.size())) return;
        PmFrame fr;
        if (!num(f[c_time], fr.time)) return;
        double v;
        if (c_until >= 0 && c_until < static_cast<int>(f.size()) && num(f[c_until], v)) {
            fr.ms_until_displayed = v;
            fr.displayed = true;
        }
        // v1 reports dropped frames with Dropped=1 (and MsUntilDisplayed 0, not NA).
        if (c_drop >= 0 && c_drop < static_cast<int>(f.size()) && num(f[c_drop], v)) fr.displayed = fr.displayed && v == 0;
        if (c_inp >= 0 && c_inp < static_cast<int>(f.size()) && num(f[c_inp], v)) fr.ms_in_present = v;
        if (c_sync >= 0 && c_sync < static_cast<int>(f.size()) && num(f[c_sync], v)) fr.sync_interval = static_cast<int>(v);
        if (c_tear >= 0 && c_tear < static_cast<int>(f.size()) && num(f[c_tear], v)) fr.allows_tearing = static_cast<int>(v);
        if (c_mode >= 0 && c_mode < static_cast<int>(f.size())) fr.present_mode = std::string(f[c_mode]);
        std::string sc = (c_sc >= 0 && c_sc < static_cast<int>(f.size())) ? std::string(f[c_sc]) : "";
        sc_count[sc]++;
        sc_of.push_back(sc);
        log.frames.push_back(std::move(fr));
    });
    // Keep only the busiest swap chain (the game's), as PresentMon may see helper swap chains.
    if (sc_count.size() > 1) {
        auto best = std::max_element(sc_count.begin(), sc_count.end(),
                                     [](auto& a, auto& b) { return a.second < b.second; })->first;
        std::vector<PmFrame> keep;
        for (size_t i = 0; i < log.frames.size(); i++) if (sc_of[i] == best) keep.push_back(log.frames[i]);
        log.frames.swap(keep);
    }
    std::sort(log.frames.begin(), log.frames.end(), [](auto& a, auto& b) { return a.time < b.time; });
    if (log.frames.empty() && log.error.empty()) log.error = "PresentMon CSV: no frames";
    return log;
}

void trim_probe_warmup(ProbeLog& log, double seconds) {
    if (log.frames.empty()) return;
    int64_t cut = log.frames.front().sim + static_cast<int64_t>(seconds * log.qpc_freq);
    auto it = std::find_if(log.frames.begin(), log.frames.end(), [&](auto& f) { return f.sim >= cut; });
    log.frames.erase(log.frames.begin(), it);
}

double reference_fps(double nominal, double measured) {
    if (nominal <= 0 || measured <= 0) return 0.0;
    return std::fabs(measured - nominal) / nominal > 0.02 ? 0.0 : nominal;
}

TelemetryResult analyze_telemetry_csv(std::string_view text, double nominal_fps, double skip_seconds) {
    TelemetryResult r;
    std::vector<std::string_view> f;
    int c_start = -1, c_rel = -1, c_missed = -1, c_spin = -1;
    bool header = false;
    std::vector<double> start_ms, rel_ms, spin_us;
    int64_t missed = 0;
    for_lines(text, [&](std::string_view line) {
        if (line.empty()) return;
        split(line, f);
        if (!header) {
            for (int i = 0; i < static_cast<int>(f.size()); i++) {
                std::string n = lower(f[i]);
                if (n == "present_start_ms") c_start = i;
                else if (n == "release_ms") c_rel = i;
                else if (n == "missed") c_missed = i;
                else if (n == "spin_us") c_spin = i;
            }
            header = true;
            return;
        }
        int need = std::max({c_start, c_rel, c_missed, c_spin});
        if (c_start < 0 || c_rel < 0 || need >= static_cast<int>(f.size())) return;
        double s, rl, m = 0, sp = 0;
        if (!num(f[c_start], s) || !num(f[c_rel], rl)) return;
        if (c_missed >= 0) num(f[c_missed], m);
        if (c_spin >= 0) num(f[c_spin], sp);
        if (s < skip_seconds * 1000.0) return;
        start_ms.push_back(s);
        rel_ms.push_back(rl);
        spin_us.push_back(sp);
        missed += m > 0;
    });
    if (start_ms.size() < 10) return r;
    r.ok = true;
    r.frames = start_ms.size();
    r.missed = missed;
    const double dur = start_ms.back() - start_ms.front();
    r.avg_fps = dur > 0 ? (start_ms.size() - 1) * 1000.0 / dur : 0;
    const double ref = reference_fps(nominal_fps, r.avg_fps);
    const double target_ms = ref > 0 ? 1000.0 / ref : 0.0;
    std::vector<double> iv, sv, lat;
    double spin = 0;
    for (size_t i = 1; i < start_ms.size(); i++) {
        iv.push_back(start_ms[i] - start_ms[i - 1]);
        sv.push_back(rel_ms[i] - rel_ms[i - 1]);
        lat.push_back(start_ms[i] - rel_ms[i - 1]);
        spin += spin_us[i];
    }
    r.present = summarize_intervals(iv, target_ms);
    r.start = summarize_intervals(sv, target_ms);
    double s = 0;
    for (double x : lat) s += x;
    r.latency_ms = s / lat.size();
    r.latency_p99_ms = percentile(lat, 0.99);
    r.spin_cpu_pct = dur > 0 ? 100.0 * (spin / 1000.0) / dur : 0;
    return r;
}

RunResult analyze_run(const ProbeLog& probe, const PmLog* pm, std::string limiter, double fps, int repeat,
                      double reference) {
    RunResult r;
    r.limiter = std::move(limiter);
    r.fps = fps;
    r.repeat = repeat;
    const double ref = reference < 0 ? fps : reference;
    const double target_ms = ref > 0 ? 1000.0 / ref : 0.0;
    const double freq = probe.qpc_freq;
    const auto& pf = probe.frames;

    std::vector<double> iv;
    if (!pf.empty()) {
        iv.clear();
        for (size_t i = 1; i < pf.size(); i++) iv.push_back((pf[i].sim - pf[i - 1].sim) * 1e3 / freq);
        r.start = summarize_intervals(iv, target_ms);
    }

    const bool use_pm = pm && !pm->frames.empty() && pm->qpc && !pf.empty();
    if (!use_pm) {
        // Application-side only: Present-return intervals and sim -> Present-return latency.
        iv.clear();
        for (size_t i = 1; i < pf.size(); i++) iv.push_back((pf[i].ret - pf[i - 1].ret) * 1e3 / freq);
        r.present = summarize_intervals(iv, target_ms);
        r.frames = pf.size();
        r.avg_fps = r.present.avg_fps;
        std::vector<double> lat;
        for (auto& f : pf) lat.push_back((f.ret - f.sim) * 1e3 / freq);
        if (!lat.empty()) {
            double s = 0;
            for (double x : lat) s += x;
            r.latency_ms = s / lat.size();
            r.latency_p99_ms = percentile(lat, 0.99);
        }
        return r;
    }

    // Restrict PresentMon frames to the probe's time span (after warm-up trimming).
    std::vector<const PmFrame*> fr;
    const double t_lo = static_cast<double>(pf.front().call), t_hi = static_cast<double>(pf.back().ret);
    for (auto& f : pm->frames) if (f.time >= t_lo && f.time <= t_hi) fr.push_back(&f);
    if (fr.size() < 10) return r;
    r.has_display = true;
    r.frames = fr.size();
    double dur = (fr.back()->time - fr.front()->time) / freq;
    r.avg_fps = dur > 0 ? (fr.size() - 1) / dur : 0;

    iv.clear();
    for (size_t i = 1; i < fr.size(); i++) iv.push_back((fr[i]->time - fr[i - 1]->time) * 1e3 / freq);
    r.present = summarize_intervals(iv, target_ms);

    std::vector<double> disp_t;
    size_t shown = 0;
    std::map<std::string, size_t> modes;
    std::map<int, size_t> syncs;
    for (auto* f : fr) {
        modes[f->present_mode]++;
        syncs[f->sync_interval]++;
        if (f->displayed) { disp_t.push_back(f->time + f->ms_until_displayed * freq / 1e3); shown++; }
    }
    r.present_mode = std::max_element(modes.begin(), modes.end(), [](auto& a, auto& b) { return a.second < b.second; })->first;
    r.sync_interval = std::max_element(syncs.begin(), syncs.end(), [](auto& a, auto& b) { return a.second < b.second; })->first;
    r.dropped_pct = 100.0 * (1.0 - static_cast<double>(shown) / fr.size());
    if (disp_t.size() > 10) {
        iv.clear();
        for (size_t i = 1; i < disp_t.size(); i++) iv.push_back((disp_t[i] - disp_t[i - 1]) * 1e3 / freq);
        r.display = summarize_intervals(iv, target_ms);
    }

    // Match each PresentMon present to the probe frame whose [call, ret] window contains it.
    std::vector<double> sims, disps;
    size_t matched = 0;
    for (auto* f : fr) {
        auto it = std::upper_bound(pf.begin(), pf.end(), f->time,
                                   [](double t, const ProbeFrame& p) { return t < static_cast<double>(p.call); });
        if (it == pf.begin()) continue;
        --it;
        if (f->time > static_cast<double>(it->ret) + 0.0005 * freq) continue;
        matched++;
        if (f->displayed) {
            sims.push_back(static_cast<double>(it->sim));
            disps.push_back(f->time + f->ms_until_displayed * freq / 1e3);
        }
    }
    r.matched_pct = 100.0 * matched / fr.size();
    if (sims.size() > 10) {
        std::vector<double> err, lat;
        double se = 0, se2 = 0, sl = 0;
        for (size_t i = 1; i < sims.size(); i++) {
            double ds = (sims[i] - sims[i - 1]) * 1e3 / freq;
            double dd = (disps[i] - disps[i - 1]) * 1e3 / freq;
            double e = std::fabs(ds - dd);
            err.push_back(e);
            se += e;
            se2 += e * e;
        }
        for (size_t i = 0; i < sims.size(); i++) {
            double l = (disps[i] - sims[i]) * 1e3 / freq;
            lat.push_back(l);
            sl += l;
        }
        r.anim_err_mean_ms = se / err.size();
        r.anim_err_rms_ms = std::sqrt(se2 / err.size());
        r.anim_err_p99_ms = percentile(err, 0.99);
        r.latency_ms = sl / lat.size();
        r.latency_p99_ms = percentile(lat, 0.99);
    }
    return r;
}

}  // namespace cadence
