// Hardware/OS tests: real timer precision, display detection, vblank observation, shared memory.
// Numbers depend on the machine and its load; thresholds are deliberately loose and every
// measured value is printed so regressions are visible.
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <vector>
#include "check.h"
#include "core/stats.h"
#include "core/telemetry.h"
#include "win/display.h"
#include "win/handle.h"
#include "win/shm.h"
#include "win/waiter.h"

using namespace cadence;
using namespace cadence::win;

namespace {

struct WaitStats { double p50_us, p99_us, max_us, spin_us_avg, sleep_us_avg; };

// Waits on an absolute grid (like the limiter) with some CPU work between waits.
WaitStats measure(WaitMethod m, double period_ms, int n) {
    WinWaiter w;
    WaitConfig wc;
    wc.method = m;
    double period = period_ms * 1e-3 * w.freq();
    w.configure(wc, period);
    std::vector<double> late;
    double spin = 0, sleep = 0;
    Ticks next = w.now() + static_cast<Ticks>(period);
    for (int i = 0; i < n; i++) {
        Ticks busy_until = w.now() + static_cast<Ticks>(0.3 * period);  // "game work"
        while (w.now() < busy_until) {}
        WaitResult r = w.wait_until(next);
        Ticks t = w.now();
        late.push_back(w.to_us(static_cast<double>(t - next)));
        spin += w.to_us(static_cast<double>(r.spun));
        sleep += w.to_us(static_cast<double>(r.slept));
        next += static_cast<Ticks>(period);
        if (t > next) next = t + static_cast<Ticks>(period);
    }
    std::sort(late.begin(), late.end());
    return {percentile_sorted(late, 0.5), percentile_sorted(late, 0.99), late.back(), spin / n, sleep / n};
}

}  // namespace

TEST(waiter_hybrid_precision) {
    for (double ms : {33.333, 16.667, 6.944}) {
        WaitStats s = measure(WaitMethod::Hybrid, ms, ms > 20 ? 150 : 400);
        std::printf("    hybrid  %6.3f ms: late p50 %6.1f us  p99 %7.1f us  max %7.1f us | spin %6.1f us/frame (%4.1f%%)\n",
                    ms, s.p50_us, s.p99_us, s.max_us, s.spin_us_avg, 100.0 * s.spin_us_avg / (ms * 1000));
        CHECK_LE(s.p50_us, 5.0);
        CHECK_LE(s.p99_us, 300.0);
        CHECK_LE(s.spin_us_avg, 0.25 * ms * 1000 + 1);
    }
}

TEST(waiter_timer_only_and_legacy) {
    WaitStats t = measure(WaitMethod::TimerOnly, 16.667, 200);
    std::printf("    timer   16.667 ms: late p50 %6.1f us  p99 %7.1f us  max %7.1f us | spin %.1f us\n", t.p50_us,
                t.p99_us, t.max_us, t.spin_us_avg);
    CHECK_LE(t.spin_us_avg, 0.0);
    WaitStats l = measure(WaitMethod::LegacySleep, 16.667, 200);
    std::printf("    sleep   16.667 ms: late p50 %6.1f us  p99 %7.1f us  max %7.1f us\n", l.p50_us, l.p99_us, l.max_us);
    CHECK_LE(t.p50_us, 2000.0);
}

TEST(displays_detected) {
    auto ds = enumerate_displays();
    CHECK(!ds.empty());
    for (auto& d : ds) {
        std::printf("    %ls  %-24ls %4dx%-4d @ %.3f Hz%s\n", d.gdi_name.c_str(), d.monitor.c_str(), d.width, d.height,
                    d.refresh_hz, d.primary ? "  (primary)" : "");
        CHECK(d.refresh_hz > 20);
    }
    std::printf("    tearing supported: %s, Windows VRR setting: %ls\n", tearing_supported() ? "yes" : "no",
                windows_vrr_setting().c_str());
}

TEST(vblank_monitor_locks_on_primary) {
    auto ds = enumerate_displays();
    if (ds.empty()) return;
    auto& d = *std::find_if(ds.begin(), ds.end(), [](auto& x) { return x.primary; });
    VBlankMonitor m;
    CHECK(m.start(d.gdi_name, d.refresh_hz));
    Sleep(2000);
    auto e = m.estimate();
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    std::printf("    %ls: state %s, measured %.3f Hz (nominal %.3f), jitter %.1f us, confidence %.2f, %d samples\n",
                d.gdi_name.c_str(), to_string(e.state), e.hz(static_cast<double>(f.QuadPart)), d.refresh_hz,
                e.jitter * 1e6 / static_cast<double>(f.QuadPart), e.confidence, e.samples);
    CHECK(e.state != RefreshState::NoSignal);
    m.stop();
}

TEST(shared_block_and_ring_reader) {
    DWORD fake_pid = 0x7FFF0000u + GetCurrentProcessId() % 1000;
    auto a = SharedBlock::create(fake_pid);
    CHECK(a != nullptr);
    if (!a) return;
    CHECK(a->fresh());
    auto b = SharedBlock::open(fake_pid);
    CHECK(b != nullptr);
    if (!b) return;
    Profile p = default_profile();
    p.pacer.fps = 87.5;
    publish_config(a->get(), to_wire(p));
    CHECK_NEAR(b->get().config.fps, 87.5, 0);
    CHECK(b->get().config_seq.load() % 2 == 0);
    // Producer writes 3 * ring size records; a slow reader must report the gap as lost.
    RingReader rr;
    rr.sync_to_end(b->get());
    std::vector<proto::FrameRecord> got;
    auto& s = a->get();
    for (int64_t i = 0; i < 100; i++) {
        s.ring[i % proto::kRingSize].present_call = i;
        s.write_index.store(i + 1, std::memory_order_release);
    }
    CHECK(rr.read(b->get(), got) == 100);
    CHECK(got.back().present_call == 99);
    for (int64_t i = 100; i < 100 + 3 * proto::kRingSize; i++) {
        s.ring[i % proto::kRingSize].present_call = i;
        s.write_index.store(i + 1, std::memory_order_release);
    }
    got.clear();
    rr.read(b->get(), got);
    CHECK(rr.lost() > 0);
    CHECK(got.back().present_call == 100 + 3 * proto::kRingSize - 1);
    CHECK(got.size() + static_cast<size_t>(rr.lost()) == 3 * proto::kRingSize);
}

int main(int argc, char** argv) { return check::run_all(argc, argv); }
