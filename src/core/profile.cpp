#include "profile.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <string>

namespace cadence {

bool iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++) {
        unsigned char x = static_cast<unsigned char>(a[i]), y = static_cast<unsigned char>(b[i]);
        if (x >= 'A' && x <= 'Z') x = static_cast<unsigned char>(x + 32);
        if (y >= 'A' && y <= 'Z') y = static_cast<unsigned char>(y + 32);
        if (x != y) return false;
    }
    return true;
}

Profile default_profile() {
    Profile p;
    p.name = "New profile";
    p.pacer.mode = Mode::Precision;
    p.pacer.placement = Placement::Predictive;
    p.pacer.fps = 60.0;
    return p;
}

double Profile::effective_fps(double refresh_hz) const {
    switch (pacer.mode) {
        case Mode::Off: return 0.0;
        case Mode::VrrOptimized:
            if (refresh_hz <= 0) return pacer.fps;  // rate unknown (virtual or remote display): keep the last cap
            return vrr_cap_fps(refresh_hz, headroom, headroom_fps);
        default: return pacer.fps;
    }
}

Profile* ProfileSet::find(std::string_view exe) {
    for (auto& p : profiles) if (iequals(p.exe, exe)) return &p;
    return nullptr;
}
const Profile* ProfileSet::find(std::string_view exe) const {
    for (auto& p : profiles) if (iequals(p.exe, exe)) return &p;
    return nullptr;
}
int ProfileSet::merge(const ProfileSet& other) {
    int n = 0;
    for (const auto& p : other.profiles) {
        if (p.exe.empty()) continue;
        if (Profile* e = find(p.exe)) *e = p; else profiles.push_back(p);
        n++;
    }
    return n;
}
bool ProfileSet::remove(std::string_view exe) {
    for (auto it = profiles.begin(); it != profiles.end(); ++it) {
        if (iequals(it->exe, exe)) { profiles.erase(it); return true; }
    }
    return false;
}

// ---------------------------------------------------------------- writer
static std::string num(double v) {
    char b[64];
    std::snprintf(b, sizeof b, "%.6g", v);
    return b;
}

std::string serialize_profile(const Profile& p) {
    std::string s = "[profile]\n";
    auto kv = [&](const char* k, const std::string& v) { s += k; s += " = "; s += v; s += "\n"; };
    kv("exe", p.exe);
    kv("name", p.name);
    if (!p.path.empty()) kv("path", p.path);
    if (!p.args.empty()) kv("args", p.args);
    kv("auto_attach", p.auto_attach ? "1" : "0");
    if (p.single_player) kv("single_player", "1");
    kv("mode", to_string(p.pacer.mode));
    kv("placement", to_string(p.pacer.placement));
    kv("fps", num(p.pacer.fps));
    kv("headroom", to_string(p.headroom));
    kv("headroom_fps", num(p.headroom_fps));
    if (p.fg_multiplier) kv("fg_multiplier", std::to_string(p.fg_multiplier));
    if (p.reflex_boost) kv("reflex_boost", "1");
    kv("steady", p.steady ? "1" : "0");
    kv("sync_offset_us", num(p.pacer.sync_offset_us));
    kv("auto_offset", p.pacer.auto_offset ? "1" : "0");
    kv("min_confidence", num(p.pacer.min_confidence));
    kv("guard_us", num(p.pacer.guard_us));
    kv("predictor_decay_us", num(p.pacer.predictor_decay_us));
    kv("wait", to_string(p.wait.method));
    kv("min_spin_us", num(p.wait.min_spin_us));
    kv("max_spin_us", num(p.wait.max_spin_us));
    kv("boost_priority", p.wait.boost_priority ? "1" : "0");
    kv("max_frame_latency", std::to_string(p.max_frame_latency));
    kv("frame_stats", p.frame_stats ? "1" : "0");
    kv("power_optout", p.power_optout ? "1" : "0");
    return s;
}

std::string ProfileSet::serialize() const {
    std::string s = "; Cadence profiles. Edit with care; unknown keys are ignored.\n";
    for (const auto& p : profiles) { s += "\n"; s += serialize_profile(p); }
    return s;
}

void sanitize(Profile& p) {
    const Profile d = default_profile();
    auto fix = [](double& v, double lo, double hi, double fallback) { v = std::isfinite(v) ? std::clamp(v, lo, hi) : fallback; };
    auto in = [](auto e, int last) { return static_cast<int>(e) >= 0 && static_cast<int>(e) <= last; };
    if (!in(p.pacer.mode, static_cast<int>(Mode::Reflex))) p.pacer.mode = Mode::Off;
    if (!in(p.pacer.placement, static_cast<int>(Placement::Predictive))) p.pacer.placement = d.pacer.placement;
    if (!in(p.wait.method, static_cast<int>(WaitMethod::LegacySleep))) p.wait.method = d.wait.method;
    if (!in(p.headroom, static_cast<int>(Headroom::Fixed))) p.headroom = d.headroom;
    if (!(p.pacer.fps > 0)) p.pacer.fps = 0;  // also NaN: no limit
    else fix(p.pacer.fps, 1, 1000, 0);
    fix(p.headroom_fps, 0.5, 60, d.headroom_fps);
    fix(p.pacer.guard_us, 0, 5000, d.pacer.guard_us);
    fix(p.pacer.predictor_decay_us, 0, 1000, d.pacer.predictor_decay_us);
    fix(p.pacer.sync_offset_us, 0, 8000, d.pacer.sync_offset_us);
    fix(p.pacer.min_confidence, 0, 1, d.pacer.min_confidence);
    fix(p.wait.min_spin_us, 0, 5000, d.wait.min_spin_us);
    fix(p.wait.max_spin_us, p.wait.min_spin_us, 8000, std::max(p.wait.min_spin_us, d.wait.max_spin_us));
    p.max_frame_latency = std::clamp(p.max_frame_latency, 0, 16);
    if (p.fg_multiplier < 2 || p.fg_multiplier > 6) p.fg_multiplier = 0;
}

// ---------------------------------------------------------------- parser
static std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\xEF' ||
                          s.front() == '\xBB' || s.front() == '\xBF'))
        s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}

static bool to_double(std::string_view s, double& out) {
    std::string tmp(s);
    char* end = nullptr;
    double v = std::strtod(tmp.c_str(), &end);
    if (end == tmp.c_str() || *end) return false;
    out = v;
    return true;
}

ProfileSet ProfileSet::parse(std::string_view text, std::vector<std::string>* errors) {
    ProfileSet set;
    Profile* cur = nullptr;
    int line_no = 0;
    auto err = [&](const std::string& m) {
        if (errors) errors->push_back("line " + std::to_string(line_no) + ": " + m);
    };
    while (!text.empty()) {
        size_t nl = text.find('\n');
        std::string_view line = trim(text.substr(0, nl));
        text = (nl == std::string_view::npos) ? std::string_view{} : text.substr(nl + 1);
        line_no++;
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line.front() == '[') {
            if (iequals(line, "[profile]")) {
                set.profiles.push_back(Profile{});
                cur = &set.profiles.back();
            } else {
                cur = nullptr;
                err("unknown section " + std::string(line));
            }
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string_view::npos) { err("expected key = value"); continue; }
        if (!cur) { err("key outside [profile]"); continue; }
        std::string_view k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
        double d = 0;
        bool ok = true;
        if (iequals(k, "exe")) cur->exe = std::string(v);
        else if (iequals(k, "name")) cur->name = std::string(v);
        else if (iequals(k, "path")) cur->path = std::string(v);
        else if (iequals(k, "args")) cur->args = std::string(v);
        else if (iequals(k, "auto_attach")) cur->auto_attach = (v == "1" || iequals(v, "true"));
        else if (iequals(k, "mode")) { auto m = parse_mode(v); if (m) cur->pacer.mode = *m; else ok = false; }
        else if (iequals(k, "placement")) { auto m = parse_placement(v); if (m) cur->pacer.placement = *m; else ok = false; }
        else if (iequals(k, "headroom")) { auto m = parse_headroom(v); if (m) cur->headroom = *m; else ok = false; }
        else if (iequals(k, "wait")) { auto m = parse_wait_method(v); if (m) cur->wait.method = *m; else ok = false; }
        else if (iequals(k, "auto_offset")) cur->pacer.auto_offset = (v == "1" || iequals(v, "true"));
        else if (iequals(k, "single_player")) cur->single_player = (v == "1" || iequals(v, "true"));
        else if (iequals(k, "reflex_boost")) cur->reflex_boost = (v == "1" || iequals(v, "true"));
        else if (iequals(k, "steady")) cur->steady = (v == "1" || iequals(v, "true"));
        else if (iequals(k, "boost_priority")) cur->wait.boost_priority = (v == "1" || iequals(v, "true"));
        else if (iequals(k, "frame_stats")) cur->frame_stats = (v == "1" || iequals(v, "true"));
        else if (iequals(k, "power_optout")) cur->power_optout = (v == "1" || iequals(v, "true"));
        else if (!to_double(v, d)) ok = false;
        else if (iequals(k, "fps")) cur->pacer.fps = d;
        else if (iequals(k, "headroom_fps")) cur->headroom_fps = d;
        else if (iequals(k, "sync_offset_us")) cur->pacer.sync_offset_us = d;
        else if (iequals(k, "min_confidence")) cur->pacer.min_confidence = d;
        else if (iequals(k, "guard_us")) cur->pacer.guard_us = d;
        else if (iequals(k, "predictor_decay_us")) cur->pacer.predictor_decay_us = d;
        else if (iequals(k, "min_spin_us")) cur->wait.min_spin_us = d;
        else if (iequals(k, "max_spin_us")) cur->wait.max_spin_us = d;
        else if (iequals(k, "fg_multiplier")) cur->fg_multiplier = (d >= 2 && d <= 6) ? static_cast<int>(d) : 0;
        else if (iequals(k, "max_frame_latency")) cur->max_frame_latency = (d >= 0 && d <= 16) ? static_cast<int>(d) : 0;
        if (!ok) err("bad value for " + std::string(k));
    }
    // Drop sections without an exe; they cannot match anything.
    std::erase_if(set.profiles, [](const Profile& p) { return p.exe.empty(); });
    for (auto& p : set.profiles) {
        if (p.name.empty()) p.name = p.exe;
        sanitize(p);
    }
    return set;
}

}  // namespace cadence
