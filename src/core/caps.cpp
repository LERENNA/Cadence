#include "caps.h"
#include <algorithm>
#include <cmath>

namespace cadence {

// ---------------------------------------------------------------- EDID
static VrrRange cta_vrr_range(const uint8_t* b) {
    // CTA-861 extension: data blocks from byte 4 up to the offset in byte 2.
    VrrRange hdmi, amd;
    const size_t end = std::min<size_t>(b[2], 127);
    for (size_t p = 4; p < end;) {
        const int tag = b[p] >> 5;
        const size_t len = b[p] & 31;
        const uint8_t* d = b + p + 1;
        if (p + 1 + len > 127) break;
        if (tag == 3 && len >= 3) {
            const uint32_t oui = d[0] | (d[1] << 8) | (static_cast<uint32_t>(d[2]) << 16);
            if (oui == 0xC45DD8 && len >= 10) {  // HDMI Forum: VRRmin (6 bits), VRRmax (10 bits)
                hdmi.min_hz = d[8] & 0x3F;
                hdmi.max_hz = ((d[8] & 0xC0) << 2) | d[9];
            } else if (oui == 0x00001A && len >= 7) {  // AMD FreeSync
                amd.min_hz = d[5];
                amd.max_hz = d[6];
            }
        }
        p += 1 + len;
    }
    return hdmi.valid() ? hdmi : amd.valid() ? amd : VrrRange{};
}

VrrRange edid_vrr_range(const uint8_t* e, size_t n) {
    static const uint8_t magic[8] = {0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0};
    if (n < 128 || !std::equal(magic, magic + 8, e)) return {};
    for (size_t x = 128; x + 128 <= n; x += 128)
        if (e[x] == 0x02)
            if (VrrRange r = cta_vrr_range(e + x); r.valid()) return r;
    // Range limits describe VRR only for digital, continuous-frequency monitors on DisplayPort
    // (TVs also fill this descriptor in, with the span of their fixed modes).
    const bool display_port = (e[20] & 0x8F) == 0x85, continuous = (e[24] & 1) != 0;
    if (display_port && continuous) {
        for (size_t o : {54, 72, 90, 108}) {
            if (e[o] || e[o + 1] || e[o + 2] || e[o + 3] != 0xFD) continue;
            VrrRange r{e[o + 5] + (((e[o + 4] & 3) == 3) ? 255.0 : 0.0), e[o + 6] + ((e[o + 4] & 2) ? 255.0 : 0.0)};
            if (r.valid()) return r;
        }
    }
    return {};
}

// ---------------------------------------------------------------- recommendations
static double round2(double v) { return std::round(v * 100.0) / 100.0; }
static double fixed_best(double hz) { return std::floor((hz - 0.01) * 1000.0 + 0.5) / 1000.0; }

std::vector<CapOption> cap_options(const DisplayCaps& d) {
    std::vector<CapOption> v;
    if (d.hz < 20) return v;
    if (d.vrr) {
        const double best = round2(vrr_cap_fps(d.hz, Headroom::Auto, 0));
        v.push_back({best, Mode::VrrOptimized, true});
        for (double f : {120.0, 90.0, 60.0, 40.0, 30.0}) {
            if (v.size() >= 4) break;
            if (f > best * 0.9) continue;
            // 40 and 30 sit below most ranges; offer them only where little else fits.
            if (f < 60 && v.size() >= 3) break;
            v.push_back({f, Mode::Precision, false});
        }
    } else {
        v.push_back({fixed_best(d.hz), Mode::Precision, true});
        for (int n = 2; n <= 4; n++) {
            const double f = std::round(d.hz / n * 1000.0) / 1000.0;
            if (f >= 29.0) v.push_back({f, Mode::Precision, false});
        }
    }
    return v;
}

CapFit cap_fit(const DisplayCaps& d, double fps, int* repeat) {
    int dummy;
    int& r = repeat ? *repeat : dummy;
    r = 1;
    if (fps <= 0) return CapFit::Uncapped;
    if (d.hz <= 0) return CapFit::Unknown;
    if (d.vrr) {
        const double best = vrr_cap_fps(d.hz, Headroom::Auto, 0);
        if (std::fabs(fps - best) < 0.02) return CapFit::VrrBest;
        if (fps > best) return fps > d.hz ? CapFit::AboveRefresh : CapFit::VrrCeiling;
        if (d.range.valid() && fps < d.range.min_hz) {
            r = static_cast<int>(std::ceil(d.range.min_hz / fps - 1e-9));
            return CapFit::VrrRepeated;
        }
        return CapFit::VrrInRange;
    }
    if (fps > d.hz * 1.0005) return CapFit::AboveRefresh;
    const double ratio = d.hz / fps;
    const int n = static_cast<int>(std::lround(ratio));
    if (std::fabs(ratio - n) > 0.004 * n) return CapFit::Uneven;
    r = n;
    return n == 1 ? CapFit::EveryRefresh : CapFit::EveryNth;
}

// ---------------------------------------------------------------- steady cap
void SteadyCap::configure(double target, double vrr_min) {
    *this = SteadyCap{};
    target_ = cap_ = target;
    band_lo_ = vrr_min * 0.92;
    band_hi_ = vrr_min * 1.1;
}

bool SteadyCap::on_frame(double interval, double busy) {
    if (target_ <= 0 || interval <= 0) return false;
    since_change_ += interval;
    since_raise_ += interval;
    since_full_ += interval;
    if (interval > 0.25) {  // loading pause, alt-tab: says nothing about the sustainable rate
        n_ = late_ = 0;
        window_s_ = 0;
        return false;
    }
    interval_[n_] = static_cast<float>(interval);
    busy_[n_] = static_cast<float>(busy);
    late_ += interval > 1.03 / cap_;
    n_++;
    window_s_ += interval;
    if (window_s_ < 1.0 && n_ < kMax) return false;
    const bool changed = end_window();
    n_ = late_ = 0;
    window_s_ = 0;
    return changed;
}

bool SteadyCap::end_window() {
    if (n_ < 10) return false;
    auto pct = [this](float* v, double p) {
        const int k = std::min(n_ - 1, static_cast<int>(p * n_));
        std::nth_element(v, v + k, v + n_);
        return static_cast<double>(v[k]);
    };
    const double late = static_cast<double>(late_) / n_;
    bad_ = late > 0.15 ? bad_ + 1 : 0;
    good_ = late < 0.06 ? good_ + 1 : 0;  // a few hitches a second are the game's, not a matter of rate
    if (since_raise_ > 15.0) hold_ = std::max(kBaseHold, hold_ * (good_ >= 15 ? 0.995 : 1.0));
    if (full_try_ && since_raise_ > 4.0 && late < 0.06) {  // back at the target and holding: a success
        full_try_ = false;
        since_full_ = 1e9;
        full_hold_ = 20;
    }
    // A failed raise is undone after one bad second; anything else needs two in a row.
    const bool failed_raise = since_raise_ < 15.0;
    if (bad_ >= (failed_raise ? 1 : 2) && cap_ > kFloor) {
        const double sustainable = 0.98 / pct(interval_, 0.88);
        cap_ = std::min(cap_ * 0.96, sustainable);
        if (in_band(cap_)) cap_ = band_lo_;
        cap_ = std::min(target_, std::max(kFloor, cap_));
        if (failed_raise && full_try_) full_hold_ = std::min(kMaxHold, full_hold_ * 2);
        else if (failed_raise) hold_ = std::min(kMaxHold, hold_ * 2);
        full_try_ = false;
        since_change_ = 0;
        since_raise_ = 1e9;
        bad_ = good_ = 0;
        return true;
    }
    if (cap_ < target_ && good_ >= 3 && since_full_ >= full_hold_ && pct(busy_, 0.95) < 0.92 / target_) {
        cap_ = target_;
        since_change_ = since_raise_ = since_full_ = 0;
        full_try_ = true;
        good_ = 0;
        return true;
    }
    if (cap_ < target_ && good_ >= 3 && since_change_ >= hold_) {
        double next = cap_ * 1.06;
        if (in_band(next)) next = band_hi_;
        next = std::min(target_, next);
        if (pct(busy_, 0.95) < 0.92 / next) {
            cap_ = next;
            since_change_ = since_raise_ = 0;
            good_ = 0;
            return true;
        }
    }
    return false;
}

}  // namespace cadence
