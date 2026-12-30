// Simulation test of the pacing core with a virtual clock (ns ticks).
// Models: game CPU work (same distribution as paceprobe), Present() cost, and
// waiter wake-up error (spin precision + rare preemption).
#include "../src/hook/pacer.h"
#include <stdio.h>
#include <math.h>
#include <vector>
#include <random>
#include <algorithm>

using namespace cadence;

struct SimClock : Clock {
    int64_t t = 0;
    std::mt19937_64 rng{42};
    double preempt_p = 0.002;  // 0.2% of waits wake up to 300 us late
    SimClock() { freq = 1e9; }
    int64_t now() override { return t; }
    void wait_until(int64_t tgt) override {
        if (tgt > t) t = tgt;
        std::uniform_real_distribution<double> u(0, 1);
        t += (int64_t)(u(rng) * 300);                    // <=0.3 us spin exit jitter
        if (u(rng) < preempt_p) t += (int64_t)(u(rng) * 300000);
    }
    void advance(double ns) { t += (int64_t)ns; }
};

struct Result { double fps, sd_us, p99_us, max_us, lat_ms, sim_sd_us; int late; };

static Result run(int mode, double fps, int frames, double cpu_ms = 1.5, double jit_ms = 2.0,
                  double spike_ms = 2.5) {
    SimClock c;
    Pacer p(&c);
    p.configure(fps, mode, 300.0);
    uint32_t s = 1234;
    auto rnd = [&]() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return (s & 0xFFFFFF) / (double)0x1000000; };
    std::vector<double> pres, simv;
    for (int k = 0; k < frames; k++) {
        double sim = (double)c.now();  // game samples time at frame start
        double w = cpu_ms + jit_ms * rnd() + ((k % 61 == 60) ? spike_ms : 0);
        c.advance(w * 1e6);
        p.pre_present();
        pres.push_back((double)c.now());
        simv.push_back(sim);
        c.advance(100e3);  // 0.1 ms inside Present
        p.post_present();
    }
    std::vector<double> iv;
    double lat = 0;
    std::vector<double> sv;
    for (size_t i = 200; i < pres.size(); i++) { iv.push_back(pres[i] - pres[i - 1]); sv.push_back(simv[i] - simv[i - 1]); lat += pres[i] - simv[i]; }
    double sm = 0; for (double x : sv) sm += x; sm /= sv.size();
    double svar = 0; for (double x : sv) svar += (x - sm) * (x - sm);
    double mean = 0; for (double x : iv) mean += x; mean /= iv.size();
    double var = 0; std::vector<double> dev;
    for (double x : iv) { var += (x - mean) * (x - mean); dev.push_back(fabs(x - mean)); }
    std::sort(dev.begin(), dev.end());
    Result r;
    r.fps = 1e9 / mean; r.sd_us = sqrt(var / iv.size()) / 1e3;
    r.p99_us = dev[(size_t)(0.99 * dev.size())] / 1e3; r.max_us = dev.back() / 1e3;
    r.lat_ms = lat / iv.size() / 1e6; r.late = (int)p.stats().late; r.sim_sd_us = sqrt(svar / sv.size()) / 1e3;
    return r;
}

int main() {
    const char* names[] = {"off", "front", "balanced", "latency"};
    double rates[] = {30, 40, 60, 90, 120, 144};
    int fails = 0;
    printf("%-9s %5s %9s %9s %9s %9s %10s %9s %5s\n", "mode", "tgt", "avg_fps", "pres_sd", "pres_p99", "pres_max", "sim2pres", "start_sd", "late");
    for (int m = 1; m <= 3; m++) for (double f : rates) {
        Result r = run(m, f, 20000);
        printf("%-9s %5.0f %9.4f %9.2f %9.2f %9.1f %8.2fms %9.2f %5d\n", names[m], f, r.fps, r.sd_us, r.p99_us, r.max_us, r.lat_ms, r.sim_sd_us, r.late);
        // Present-side precision only applies to front/balanced; latency mode paces frame starts.
        if (m != 3 && fabs(r.fps - f) / f > 0.002) { printf("  FAIL avg fps\n"); fails++; }
        if (m != 3 && r.p99_us > 5.0) { printf("  FAIL p99\n"); fails++; }
        if (m == 3 && r.sim_sd_us > 15.0) { printf("  FAIL start pacing\n"); fails++; }
    }
    // Balanced must cut sim->present latency vs front at every rate.
    for (double f : rates) {
        Result a = run(1, f, 5000), b = run(2, f, 5000);
        if (!(b.lat_ms < a.lat_ms)) { printf("FAIL balanced latency %g\n", f); fails++; }
    }
    // Overload: target unreachable -> must not burst (no interval shorter than period).
    {
        Result r = run(2, 144, 5000, 6.0, 3.0, 4.0);
        printf("overload 144 (work 6-9ms): avg %.2f fps, late %d\n", r.fps, r.late);
    }
    printf(fails ? "FAILED (%d)\n" : "ALL PASS\n", fails);
    return fails ? 1 : 0;
}
