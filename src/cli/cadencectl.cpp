// cadencectl - command-line control, recording and benchmark analysis for Cadence.
#include <windows.h>
#include <shlwapi.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>
#include "core/bench_analysis.h"
#include "core/record.h"
#include "core/telemetry.h"
#include "win/display.h"
#include "win/inject.h"
#include "win/process.h"
#include "win/storage.h"

using namespace cadence;
using namespace cadence::win;

namespace {

void usage() {
    std::printf(
        "cadencectl " CADENCE_VERSION " - Cadence frame pacer control\n\n"
        "  cadencectl run    [options] -- <game.exe> [args]   start a game with Cadence\n"
        "  cadencectl attach [options] <target>               load Cadence into a running game\n"
        "  cadencectl set    [options] <target>               change settings live\n"
        "  cadencectl status [--watch] <target>               show pacing status\n"
        "  cadencectl record --seconds N --out f.csv <target> per-frame CSV + summary\n"
        "  cadencectl scan   <target> | --exe <path>          anti-cheat check only\n"
        "  cadencectl displays                                displays, refresh, vblank model\n"
        "  cadencectl ps [filter]                             running programs (what the game picker lists)\n"
        "  cadencectl analyze <results-dir>                   benchmark summary (paceprobe/PresentMon)\n\n"
        "target:  --pid N | --name game.exe\n"
        "options:\n"
        "  --profile             start from the saved profile for the game's exe\n"
        "  --mode M              off | precision | refresh | vrr | framegen | reflex\n"
        "  --placement P         front | back | predictive          (precision / vrr)\n"
        "  --fps F               target FPS (fractional ok)\n"
        "  --fg N                framegen: multiplier (default: ask the driver)\n"
        "  --reflex-boost        reflex: keep GPU clocks up\n"
        "  --single-player       you use this game for single player: load although anti-cheat is\n"
        "                        installed. It must not be running.\n"
        "  --steady              lower the cap to a rate the game can hold (less VRR flicker)\n"
        "  --no-steady\n"
        "  --headroom auto|N     vrr: Reflex-style formula or N FPS below the refresh rate\n"
        "  --offset US           refresh: present US microseconds before the vblank\n"
        "  --no-auto-offset      refresh: keep the offset fixed\n"
        "  --guard US            predictive: safety margin before the deadline (default 300)\n"
        "  --wait W              hybrid | timer | sleep\n"
        "  --min-spin US / --max-spin US\n"
        "  --boost               raise thread priority during the final spin\n"
        "  --max-frame-latency N D3D11 only: IDXGIDevice1::SetMaximumFrameLatency (0 = leave)\n"
        "  --no-frame-stats      diagnostic: don't sample DXGI frame statistics after Present\n"
        "  --no-power-optout     diagnostic: keep Windows power throttling for the game (run/attach only)\n"
        "  --wait-exit           run: wait for the game to exit\n");
}

struct Args {
    std::string cmd;
    DWORD pid = 0;
    std::wstring name, exe_path, out, dir;
    double seconds = 10;
    bool watch = false, wait_exit = false, use_profile = false;
    std::vector<std::pair<std::string, std::string>> opts;  // applied in order onto a profile
    std::wstring game_cmd;
};

std::string narrow(const wchar_t* w) { return to_utf8(w); }

bool parse(int argc, wchar_t** argv, Args& a) {
    if (argc < 2) return false;
    a.cmd = narrow(argv[1]);
    for (int i = 2; i < argc; i++) {
        std::wstring s = argv[i];
        auto next = [&]() -> std::wstring { return i + 1 < argc ? argv[++i] : L""; };
        if (s == L"--") {
            // Rebuild the game command from the raw command line to keep its quoting.
            const wchar_t* raw = GetCommandLineW();
            const wchar_t* p = wcsstr(raw, L" -- ");
            a.game_cmd = p ? p + 4 : L"";
            break;
        }
        if (s == L"--pid") a.pid = static_cast<DWORD>(_wtoi(next().c_str()));
        else if (s == L"--name") a.name = next();
        else if (s == L"--exe") a.exe_path = next();
        else if (s == L"--out") a.out = next();
        else if (s == L"--seconds") a.seconds = _wtof(next().c_str());
        else if (s == L"--watch") a.watch = true;
        else if (s == L"--wait-exit") a.wait_exit = true;
        else if (s == L"--profile") a.use_profile = true;
        else if (s == L"--no-auto-offset" || s == L"--boost" || s == L"--no-frame-stats" || s == L"--steady" || s == L"--single-player" || s == L"--reflex-boost" || s == L"--no-steady" || s == L"--no-power-optout")
            a.opts.push_back({narrow(s.c_str()), ""});
        else if (s.rfind(L"--", 0) == 0) a.opts.push_back({narrow(s.c_str()), narrow(next().c_str())});
        else if (a.cmd == "analyze" || a.cmd == "ps") a.dir = s;
        else { std::fprintf(stderr, "unexpected argument %ls\n", s.c_str()); return false; }
    }
    return true;
}

bool apply_opts(Profile& p, const Args& a) {
    for (auto& [k, v] : a.opts) {
        double d = std::atof(v.c_str());
        if (k == "--mode") { auto m = parse_mode(v); if (!m) return false; p.pacer.mode = *m; }
        else if (k == "--placement") { auto m = parse_placement(v); if (!m) return false; p.pacer.placement = *m; }
        else if (k == "--wait") { auto m = parse_wait_method(v); if (!m) return false; p.wait.method = *m; }
        else if (k == "--fps") p.pacer.fps = d;
        else if (k == "--headroom") {
            if (v == "auto") p.headroom = Headroom::Auto;
            else { p.headroom = Headroom::Fixed; p.headroom_fps = d; }
        }
        else if (k == "--offset") p.pacer.sync_offset_us = d;
        else if (k == "--no-auto-offset") p.pacer.auto_offset = false;
        else if (k == "--guard") p.pacer.guard_us = d;
        else if (k == "--min-spin") p.wait.min_spin_us = d;
        else if (k == "--max-spin") p.wait.max_spin_us = d;
        else if (k == "--boost") p.wait.boost_priority = true;
        else if (k == "--steady") p.steady = true;
        else if (k == "--single-player") p.single_player = true;
        else if (k == "--reflex-boost") p.reflex_boost = true;
        else if (k == "--fg") p.fg_multiplier = static_cast<int>(d);
        else if (k == "--no-steady") p.steady = false;
        else if (k == "--no-frame-stats") p.frame_stats = false;
        else if (k == "--no-power-optout") p.power_optout = false;
        else if (k == "--max-frame-latency") p.max_frame_latency = static_cast<int>(d);
        else { std::fprintf(stderr, "unknown option %s\n", k.c_str()); return false; }
    }
    return true;
}

DWORD resolve_pid(const Args& a) {
    if (a.pid) return a.pid;
    if (a.name.empty()) return 0;
    auto pids = find_processes(a.name);
    if (pids.size() > 1) std::fprintf(stderr, "note: %zu processes named %ls, using pid %lu\n", pids.size(), a.name.c_str(), pids.front());
    return pids.empty() ? 0 : pids.front();
}

Profile base_profile(const Args& a, const std::wstring& exe) {
    Profile p = default_profile();
    if (a.use_profile) {
        ProfileSet set = load_profiles();
        if (const Profile* sp = set.find(to_utf8(file_name_of(exe)))) p = *sp;
        else std::fprintf(stderr, "note: no saved profile for %ls, using defaults\n", file_name_of(exe).c_str());
    }
    return p;
}

const char* init_name(int s) {
    switch (s) {
        case proto::kInitLoading: return "loading";
        case proto::kInitHooked: return "hooked";
        case proto::kInitFailed: return "hook failed";
        default: return "not loaded";
    }
}

void print_status(const proto::Shared& s) {
    const auto& st = s.status;
    const auto& c = s.config;
    Profile p = from_wire(c);
    std::string api;
    if (st.api_flags & proto::kApiD3D11) api += "D3D11 ";
    if (st.api_flags & proto::kApiD3D12) api += "D3D12 ";
    if (st.api_flags & proto::kApiD3D10) api += "D3D10 ";
    if (st.api_flags & proto::kApiFlipModel) api += "flip ";
    if (st.api_flags & proto::kApiFullscreen) api += "exclusive-fullscreen ";
    if (st.api_flags & proto::kApiTearingFlag) api += "tearing-capable ";
    if (st.api_flags & proto::kApiWaitable) api += "waitable ";
    if (st.api_flags & proto::kApiFrameStats) api += "display-feedback ";
    std::printf("%s | %s | mode %s/%s target %.3f fps -> applied %.3f fps | presents %lld paced %lld missed %lld\n",
                init_name(st.init_state), api.empty() ? "no swap chain yet" : api.c_str(), to_string(p.pacer.mode),
                to_string(p.pacer.placement), c.fps, st.effective_fps, static_cast<long long>(st.presents),
                static_cast<long long>(st.frames), static_cast<long long>(st.missed));
    std::printf("  display %s %.3f Hz | sync interval %d | %dx%d %d buffers | spin window %.0f us, timer oversleep peak %.0f us",
                st.monitor, st.refresh_hz_nominal, st.last_sync_interval, st.width, st.height, st.buffer_count,
                st.spin_margin_us, st.timer_peak_us);
    if (p.pacer.placement == Placement::Predictive) std::printf(" | predicted work %.2f ms", st.predicted_work_us / 1000);
    std::printf("\n");
    if (p.pacer.mode == Mode::RefreshAligned)
        std::printf("  refresh model: %s, measured %.3f Hz, jitter %.1f us, confidence %.2f, every %d vblank(s), offset %.0f us"
                    " (feedback hits %lld / misses %lld)\n",
                    to_string(static_cast<RefreshState>(st.refresh_state)), st.refresh_hz_measured, st.refresh_jitter_us,
                    st.refresh_confidence, st.refresh_divisor, st.sync_offset_us, static_cast<long long>(st.offset_hits),
                    static_cast<long long>(st.offset_misses));
    const int fg = (st.api_flags >> proto::kApiFgShift) & 15;
    if (p.pacer.mode == Mode::Reflex || p.pacer.mode == Mode::FrameGen)
        std::printf("  limited by: %s | frame generation: %s\n",
                    (st.api_flags & proto::kApiReflexGame) && fg > 1 ? "the game's Reflex, rendered frames only" : st.api_flags & proto::kApiReflexGame ? "Cadence + the game's Reflex"
                    : st.api_flags & proto::kApiReflexDriver ? "Cadence + Reflex" : "Cadence",
                    fg > 1 ? (std::to_string(fg) + "x").c_str() : "off");
    else if (st.api_flags & proto::kApiFrameGen)
        std::printf("  note: frame generation (DLSS-G) loaded - use --mode framegen while it is on\n");
    if (st.max_frame_latency_orig >= 0) std::printf("  D3D11 max frame latency overridden (game value %d)\n", st.max_frame_latency_orig);
}

int cmd_record(const Args& a, DWORD pid) {
    auto b = SharedBlock::open(pid);
    if (!b) { std::fprintf(stderr, "Cadence is not loaded in pid %lu\n", pid); return 2; }
    RingReader rr;
    rr.sync_to_end(b->get());
    std::vector<proto::FrameRecord> recs;
    ULONGLONG end = GetTickCount64() + static_cast<ULONGLONG>(a.seconds * 1000);
    while (GetTickCount64() < end) { Sleep(200); rr.read(b->get(), recs); }
    rr.read(b->get(), recs);
    double f = static_cast<double>(b->get().qpc_freq);
    double fps = b->get().status.effective_fps;
    RecordSummary s = summarize_records(recs, f, fps);
    std::string txt = summary_to_text(s);
    if (rr.lost()) txt += "WARNING: " + std::to_string(rr.lost()) + " records lost (reader too slow)\n";
    std::printf("%s", txt.c_str());
    if (!a.out.empty()) {
        if (!write_text_file(a.out, records_to_csv(recs, f))) { std::fprintf(stderr, "cannot write %ls\n", a.out.c_str()); return 3; }
        write_text_file(a.out + L".summary.txt", txt);
        std::printf("wrote %ls\n", a.out.c_str());
    }
    return 0;
}

int cmd_displays() {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    std::printf("tearing (ALLOW_TEARING) supported: %s\n", tearing_supported() ? "yes" : "no");
    std::printf("Windows 'Variable refresh rate' setting: %ls (G-SYNC/FreeSync state is not exposed by Windows)\n",
                windows_vrr_setting().c_str());
    for (auto& d : enumerate_displays()) {
        VBlankMonitor m;
        m.start(d.gdi_name, d.refresh_hz);
        Sleep(1500);
        RefreshEstimate e = m.estimate();
        std::printf("%ls  %ls  %dx%d  mode %.3f Hz | vblank model: %s %.3f Hz, jitter %.1f us, confidence %.2f%s\n",
                    d.gdi_name.c_str(), d.monitor.c_str(), d.width, d.height, d.refresh_hz, to_string(e.state),
                    e.hz(static_cast<double>(f.QuadPart)), e.jitter * 1e6 / static_cast<double>(f.QuadPart), e.confidence,
                    d.primary ? "  (primary)" : "");
    }
    return 0;
}

// ---------------------------------------------------------------- analyze
struct Run {
    RunResult probe;      // game-observed clock (+ PresentMon if captured)
    TelemetryResult tel;  // Cadence in-game telemetry (Cadence-hosted runs only)
};
struct Agg { std::vector<Run> runs; };

template <typename F>
std::pair<double, double> ms(const std::vector<Run>& v, F f) {
    double s = 0, s2 = 0;
    for (auto& r : v) { double x = f(r); s += x; s2 += x * x; }
    double n = static_cast<double>(v.size());
    double m = n ? s / n : 0;
    return {m, n > 1 ? std::sqrt(std::max(0.0, s2 / n - m * m)) : 0.0};
}

const char* kPm = " \xC2\xB1 ";  // " ± " in UTF-8

std::string r_mode(const std::vector<Run>& v) {  // PresentMon present mode of the runs
    std::map<std::string, int> c;
    for (auto& r : v) c[r.probe.present_mode]++;
    std::string best;
    int n = 0;
    for (auto& [k, cnt] : c) if (cnt > n) { best = k; n = cnt; }
    return best;
}

int cmd_analyze(const Args& a) {
    if (a.dir.empty()) { usage(); return 1; }
    // probe_<limiter>_<fps>_r<rep>.csv  +  optional pm_<same>.csv
    std::map<std::pair<double, std::string>, Agg> groups;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((a.dir + L"\\probe_*.csv").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) { std::fprintf(stderr, "no probe_*.csv in %ls\n", a.dir.c_str()); return 2; }
    std::string csv =
        "limiter,fps,repeat,avg_fps,start_sd_ms,start_p99_dev_ms,start_low1_fps,ret_sd_ms,"
        "tel_ok,tel_present_sd_ms,tel_present_p99_dev_ms,tel_present_within_025,tel_low1_fps,tel_low01_fps,tel_missed,"
        "tel_latency_ms,tel_latency_p99_ms,tel_spin_cpu_pct,"
        "has_display,pm_present_sd_ms,display_sd_ms,display_p99_dev_ms,display_within_025,display_low1_fps,dropped_pct,"
        "anim_err_mean_ms,anim_err_p99_ms,latency_display_ms,latency_display_p99_ms,present_mode,sync_interval\n";
    do {
        std::wstring fn = fd.cFileName;
        std::wstring tag = fn.substr(6, fn.size() - 10);  // strip "probe_" and ".csv"
        size_t r = tag.rfind(L"_r");
        size_t f = tag.rfind(L'_', r == std::wstring::npos ? std::wstring::npos : r - 1);
        if (f == std::wstring::npos) continue;
        std::string limiter = to_utf8(tag.substr(0, f));
        double fps = _wtof(tag.substr(f + 1).c_str());
        int rep = r != std::wstring::npos ? _wtoi(tag.substr(r + 2).c_str()) : 1;
        auto ptxt = read_text_file(a.dir + L"\\" + fn);
        if (!ptxt) continue;
        ProbeLog pl = parse_probe_log(*ptxt);
        if (!pl.error.empty()) { std::fprintf(stderr, "skip %ls: %s\n", fn.c_str(), pl.error.c_str()); continue; }
        trim_probe_warmup(pl, 3.0);
        // Pacing deviation is measured against the rate the limiter was supposed to deliver:
        // the target, or the mean if the run deliberately ran at another rate (refresh snap).
        double avg = 0;
        if (pl.frames.size() > 2)
            avg = (pl.frames.size() - 1) * pl.qpc_freq / static_cast<double>(pl.frames.back().sim - pl.frames.front().sim);
        double ref = reference_fps(fps, avg);
        std::optional<PmLog> pm;
        if (auto t = read_text_file(a.dir + L"\\pm_" + tag + L".csv")) pm = parse_presentmon_csv(*t);
        Run run;
        run.probe = analyze_run(pl, pm ? &*pm : nullptr, limiter, fps, rep, ref);
        if (auto t = read_text_file(a.dir + L"\\cadence_" + tag + L".csv")) run.tel = analyze_telemetry_csv(*t, fps, 1.0);
        const RunResult& rr = run.probe;
        const TelemetryResult& tl = run.tel;
        char line[2048];
        std::snprintf(line, sizeof line,
                      "%s,%g,%d,%.3f,%.4f,%.4f,%.2f,%.4f,%d,%.4f,%.4f,%.2f,%.2f,%.2f,%lld,%.3f,%.3f,%.2f,"
                      "%d,%.4f,%.4f,%.4f,%.2f,%.2f,%.3f,%.4f,%.4f,%.3f,%.3f,%s,%d\n",
                      rr.limiter.c_str(), rr.fps, rr.repeat, avg, rr.start.sd_ms, rr.start.dev_p99_ms, rr.start.low1_fps,
                      rr.has_display ? 0.0 : rr.present.sd_ms, tl.ok ? 1 : 0, tl.present.sd_ms, tl.present.dev_p99_ms,
                      tl.present.within_025_pct, tl.present.low1_fps, tl.present.low01_fps, static_cast<long long>(tl.missed),
                      tl.latency_ms, tl.latency_p99_ms, tl.spin_cpu_pct, rr.has_display ? 1 : 0,
                      rr.has_display ? rr.present.sd_ms : 0.0, rr.display.sd_ms, rr.display.dev_p99_ms, rr.display.within_025_pct,
                      rr.display.low1_fps, rr.dropped_pct, rr.anim_err_mean_ms, rr.anim_err_p99_ms,
                      rr.has_display ? rr.latency_ms : 0.0, rr.has_display ? rr.latency_p99_ms : 0.0, rr.present_mode.c_str(),
                      rr.sync_interval);
        csv += line;
        groups[{fps, rr.limiter}].runs.push_back(std::move(run));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    write_text_file(a.dir + L"\\summary.csv", csv);

    // Markdown: mean ± sd across repeats, three clearly separated measurement sources.
    char row[2048];
    auto cell = [&](const std::vector<Run>& v, auto f, const char* fmt) {
        auto r = ms(v, f);
        char a1[32], a2[32];
        std::snprintf(a1, sizeof a1, fmt, r.first);
        std::snprintf(a2, sizeof a2, fmt, r.second);
        return std::string(a1) + (v.size() > 1 ? kPm + std::string(a2) : "");
    };
    std::string t1, t2, t3;
    bool any_tel = false, any_pm = false;
    for (auto& [key, g] : groups) {
        auto& v = g.runs;
        const bool tel = std::all_of(v.begin(), v.end(), [](auto& r) { return r.tel.ok; });
        const bool disp = std::all_of(v.begin(), v.end(), [](auto& r) { return r.probe.has_display; });
        std::snprintf(row, sizeof row, "| %g | %s | %zu | %s | %s | %s | %s |\n", key.first, key.second.c_str(), v.size(),
                      cell(v, [](auto& r) { return r.probe.start.avg_fps; }, "%.3f").c_str(),
                      cell(v, [](auto& r) { return r.probe.start.sd_ms; }, "%.3f").c_str(),
                      cell(v, [](auto& r) { return r.probe.start.dev_p99_ms; }, "%.3f").c_str(),
                      cell(v, [](auto& r) { return r.probe.start.low1_fps; }, "%.2f").c_str());
        t1 += row;
        if (tel) {
            any_tel = true;
            std::snprintf(row, sizeof row, "| %g | %s | %zu | %s | %s | %s | %s | %s | %s | %s | %s |\n", key.first,
                          key.second.c_str(), v.size(), cell(v, [](auto& r) { return r.tel.present.sd_ms; }, "%.3f").c_str(),
                          cell(v, [](auto& r) { return r.tel.present.dev_p99_ms; }, "%.3f").c_str(),
                          cell(v, [](auto& r) { return r.tel.present.within_025_pct; }, "%.1f").c_str(),
                          cell(v, [](auto& r) { return r.tel.present.low1_fps; }, "%.2f").c_str(),
                          cell(v, [](auto& r) { return r.tel.present.low01_fps; }, "%.2f").c_str(),
                          cell(v, [](auto& r) { return static_cast<double>(r.tel.missed); }, "%.1f").c_str(),
                          cell(v, [](auto& r) { return r.tel.latency_ms; }, "%.2f").c_str(),
                          cell(v, [](auto& r) { return r.tel.spin_cpu_pct; }, "%.2f").c_str());
            t2 += row;
        }
        if (disp) {
            any_pm = true;
            std::snprintf(row, sizeof row, "| %g | %s | %zu | %s | %s | %s | %s | %s | %s | %s | %s |\n", key.first,
                          key.second.c_str(), v.size(), cell(v, [](auto& r) { return r.probe.present.sd_ms; }, "%.3f").c_str(),
                          cell(v, [](auto& r) { return r.probe.display.sd_ms; }, "%.3f").c_str(),
                          cell(v, [](auto& r) { return r.probe.display.dev_p99_ms; }, "%.3f").c_str(),
                          cell(v, [](auto& r) { return r.probe.display.within_025_pct; }, "%.1f").c_str(),
                          cell(v, [](auto& r) { return r.probe.anim_err_p99_ms; }, "%.3f").c_str(),
                          cell(v, [](auto& r) { return r.probe.latency_ms; }, "%.2f").c_str(),
                          cell(v, [](auto& r) { return r.probe.dropped_pct; }, "%.2f").c_str(),
                          r_mode(v).c_str());
            t3 += row;
        }
    }
    std::string md;
    if (any_tel)
        md += "### Present timing - Cadence in-game telemetry (real Present calls, QPC; Cadence-hosted runs)\n\n"
              "| FPS | limiter | runs | Present SD ms | Present p99 dev ms | within ±0.25 ms % | 1% low FPS | 0.1% low FPS "
              "| missed deadlines | frame start → Present ms | spin CPU % |\n|---|---|---|---|---|---|---|---|---|---|---|\n" + t2 + "\n";
    md += "### Game-observed frame starts (paceprobe clock; every limiter)\n\n"
          "| FPS | limiter | runs | avg FPS | frame-start SD ms | frame-start p99 dev ms | 1% low FPS |\n|---|---|---|---|---|---|---|\n" + t1 + "\n";
    if (any_pm)
        md += "### Display - PresentMon (ground truth)\n\n"
              "| FPS | limiter | runs | Present SD ms | display SD ms | display p99 dev ms | within ±0.25 ms % "
              "| anim err p99 ms | frame start → display ms | dropped % | present mode |\n|---|---|---|---|---|---|---|---|---|---|---|\n" + t3 + "\n";
    else
        md += "No PresentMon data: display-side metrics are not available for this run set.\n";
    md += "\nValues are mean ± sd across repeats. Pacing deviation is measured against the target rate, or against the "
          "mean when a run deliberately ran at another rate (refresh-aligned snaps to refresh/N).\n";
    write_text_file(a.dir + L"\\summary.md", md);
    std::printf("%s", md.c_str());
    return 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    Args a;
    if (!parse(argc, argv, a)) { usage(); return 1; }

    if (a.cmd == "displays") return cmd_displays();
    if (a.cmd == "ps") {
        auto list = list_session_processes();
        std::sort(list.begin(), list.end(), [](auto& x, auto& y) {
            if (x.has_window != y.has_window) return x.has_window;
            return _wcsicmp(x.exe.c_str(), y.exe.c_str()) < 0;
        });
        size_t shown = 0;
        for (auto& p : list) {
            std::wstring hay = p.exe + L" " + p.title;
            if (!a.dir.empty() && StrStrIW(hay.c_str(), a.dir.c_str()) == nullptr) continue;
            std::printf("%-8lu %-6s %-32ls %ls%s\n", p.pid, p.has_window ? "window" : (p.system ? "system" : "bg"), p.exe.c_str(),
                        p.title.c_str(), p.path.empty() ? "  (path not accessible)" : "");
            shown++;
        }
        std::printf("%zu of %zu programs in this session\n", shown, list.size());
        return 0;
    }
    if (a.cmd == "analyze") return cmd_analyze(a);

    if (a.cmd == "run") {
        if (a.game_cmd.empty()) { usage(); return 1; }
        std::wstring exe, args;
        if (a.game_cmd[0] == L'"') {
            size_t q = a.game_cmd.find(L'"', 1);
            exe = a.game_cmd.substr(1, q - 1);
            args = q + 1 < a.game_cmd.size() ? a.game_cmd.substr(q + 1) : L"";
        } else {
            size_t sp = a.game_cmd.find(L' ');
            exe = a.game_cmd.substr(0, sp);
            args = sp == std::wstring::npos ? L"" : a.game_cmd.substr(sp + 1);
        }
        while (!args.empty() && args.front() == L' ') args.erase(0, 1);
        Profile p = base_profile(a, exe);
        if (!apply_opts(p, a)) { usage(); return 1; }
        InjectResult r = launch(exe, args, L"", p);
        if (!r.ok) { std::fprintf(stderr, "error: %ls\n", r.error.c_str()); return 3; }
        std::printf("started pid %lu%s%ls\n", r.pid, r.error.empty() ? "" : " - ", r.error.c_str());
        if (a.wait_exit && r.process) {
            WaitForSingleObject(r.process.get(), INFINITE);
            DWORD ec = 0;
            GetExitCodeProcess(r.process.get(), &ec);
            return static_cast<int>(ec);
        }
        return 0;
    }

    if (a.cmd == "scan" && !a.exe_path.empty()) {
        ScanVerdict v = scan_executable(a.exe_path);
        std::printf("%s%s\n", v.blocked() ? "REFUSED: " : v.level == AntiCheat::Installed ? "single player only: " : "ok: no anti-cheat found", v.reason.c_str());
        return v.blocked() ? 4 : v.level == AntiCheat::Installed ? 3 : 0;
    }

    DWORD pid = resolve_pid(a);
    if (!pid) { std::fprintf(stderr, "need --pid or --name of a running process\n"); return 2; }

    if (a.cmd == "scan") {
        ScanVerdict v = scan_process(pid);
        std::printf("%s%s\n", v.blocked() ? "REFUSED: " : v.level == AntiCheat::Installed ? "single player only: " : "ok: no anti-cheat found", v.reason.c_str());
        return v.blocked() ? 4 : v.level == AntiCheat::Installed ? 3 : 0;
    }
    if (a.cmd == "attach") {
        auto path = process_image_path(pid);
        Profile p = base_profile(a, path ? *path : L"");
        if (!apply_opts(p, a)) { usage(); return 1; }
        InjectResult r = attach(pid, p);
        if (!r.ok) { std::fprintf(stderr, "error: %ls\n", r.error.c_str()); return 3; }
        std::printf("attached to pid %lu%s%ls\n", pid, r.error.empty() ? "" : " - ", r.error.c_str());
        Sleep(300);  // the DLL holds its own mapping handle by now; this block may close
        print_status(r.block->get());
        return 0;
    }
    auto b = SharedBlock::open(pid);
    if (!b) { std::fprintf(stderr, "Cadence is not loaded in pid %lu\n", pid); return 2; }
    if (a.cmd == "set") {
        Profile p = from_wire(b->get().config);
        if (!apply_opts(p, a)) { usage(); return 1; }
        publish_config(b->get(), to_wire(p));
        Sleep(200);
        print_status(b->get());
        return 0;
    }
    if (a.cmd == "status") {
        do {
            print_status(b->get());
            if (a.watch) Sleep(1000);
        } while (a.watch && process_alive(pid));
        return 0;
    }
    if (a.cmd == "record") return cmd_record(a, pid);
    usage();
    return 1;
}
