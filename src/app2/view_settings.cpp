// Settings: section list on the left (tabs on top when narrow), one section at a time.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include "app2.h"
#include "imgui.h"
#include "widgets.h"
#include "win/inject.h"
#include "win/storage.h"

namespace cadence::app2 {

using ui::Kind;
using ui::S;
namespace col = ui::col;
namespace icon = ui::icon;

namespace {
const char* const kSections[] = {"Pacing", "Game", "Timing", "Library", "Display", "App"};
constexpr int kSectionCount = 6;
}

void App2::draw_settings() {
    sync_fps_box();
    const float W = ImGui::GetWindowWidth(), H = ImGui::GetWindowHeight(), m = 24 * S(), top = 56 * S();
    Profile* p = selected();
    if (p && buf_for_ != sel_) {  // load text buffers for the newly selected profile
        strncpy_s(buf_name_, p->name.c_str(), _TRUNCATE);
        strncpy_s(buf_exe_, p->exe.c_str(), _TRUNCATE);
        strncpy_s(buf_path_, p->path.c_str(), _TRUNCATE);
        strncpy_s(buf_args_, p->args.c_str(), _TRUNCATE);
        buf_for_ = sel_;
    }
    const int before = section_;
    float cx = m, cy = top;
    if (W >= 680 * S()) {
        const float nw = 132 * S();
        for (int i = 0; i < kSectionCount; i++) {
            ImGui::SetCursorPos(ImVec2(m - 12 * S(), top + i * 38 * S()));
            const ImVec2 a = ImGui::GetCursorScreenPos();
            if (ImGui::InvisibleButton(kSections[i], ImVec2(nw, 36 * S()))) section_ = i;
            const float t = ui::approach(ImGui::GetItemID(), ImGui::IsItemHovered() ? 1.0f : 0.0f);
            const float on = ui::approach(ImGui::GetItemID() + 1, section_ == i ? 1.0f : 0.0f);
            ImGui::GetWindowDrawList()->AddRectFilled(a, ImVec2(a.x + nw, a.y + 36 * S()), ui::alpha(col::veil, 0.05f * t + 0.07f * on), 18 * S());
            ui::text_at(ImVec2(a.x + 12 * S(), a.y + (36 * S() - ui::semibold()->FontSize) * 0.5f - S()), ui::semibold(), ui::mix(col::dim, col::text, std::max(t, on)), kSections[i]);
        }
        cx = m + nw + 20 * S();
    } else {
        ImGui::SetCursorPos(ImVec2(m, top - 4 * S()));
        ui::Tabs("sections", &section_, kSections, kSectionCount);
        cy = top + 42 * S();
    }
    if (section_ != before) confirm_remove_ = -1;

    // Per-game sections can be applied from here while the game runs.
    const bool per_game = section_ <= 2;
    const bool offer = per_game && p && live() && !applied();
    const float foot = ui::approach(ImGui::GetID("foot"), offer ? 1.0f : 0.0f) * 60 * S();
    ImGui::SetCursorPos(ImVec2(cx, cy));
    ImGui::PushID(section_);
    ImGui::BeginChild("##section", ImVec2(W - cx - 8 * S(), H - cy - foot));
    ImGui::PushID("body");
    const float cw = std::min(ImGui::GetContentRegionAvail().x - 16 * S(), 660 * S());
    ImGui::BeginChild("##col", ImVec2(cw, 0), ImGuiChildFlags_AutoResizeY);
    if (per_game && !p) {
        ui::Heading("No game selected", "These settings belong to a game. Add one in Library, or pick one on the main view.");
        ImGui::Dummy(ImVec2(0, 8 * S()));
        if (ui::Button("##golib", nullptr, "Open Library", Kind::Plain)) section_ = 3;
    } else switch (section_) {
        case 0: settings_pacing(*p); break;
        case 1: settings_game(*p); break;
        case 2: settings_timing(*p); break;
        case 3: settings_library(); break;
        case 4: settings_display(); break;
        case 5: settings_app(); break;
    }
    ImGui::Dummy(ImVec2(0, 20 * S()));
    ImGui::EndChild();
    ImGui::PopID();
    ImGui::EndChild();
    ImGui::PopID();
    if (foot > 2) {
        ui::hline(ImVec2(cx, H - foot), W - cx);
        if (foot > 50 * S()) {
            ui::text_at(ImVec2(cx, H - foot * 0.5f - ui::small_()->FontSize * 0.5f), ui::small_(), col::dim, "The running game still uses the previous settings.");
            ImGui::SetCursorPos(ImVec2(W - m - 112 * S(), H - foot * 0.5f - 18 * S()));
            if (ui::Button("##applynow", nullptr, "Apply now", Kind::Primary, ImVec2(112 * S(), 0))) apply();
        }
    }
}

void App2::settings_pacing(Profile& p) {
    bool ch = false;
    const float w = ImGui::GetContentRegionAvail().x;
    ui::text_fit(ImGui::GetCursorScreenPos(), w, ui::title(), col::text, display_name(p).c_str());
    ImGui::Dummy(ImVec2(w, ui::title()->FontSize - 4 * S()));

    ui::Heading("Limiter type");
    ch |= type_options(p, w);

    if (p.pacer.mode != Mode::Off && p.pacer.mode != Mode::VrrOptimized) {
        char d[96];
        std::snprintf(d, sizeof d, "%.3f ms per frame. The same value as on the main view.", 1000.0 / std::max(1.0, p.pacer.fps));
        ui::Row("Target frame rate", d, 150 * S(), [&] {
            if (ui::NumberField("fps", &p.pacer.fps, 1, "%g", "FPS", 150 * S())) { p.pacer.fps = std::clamp(p.pacer.fps, 1.0, 1000.0); fps_box_for_ = -2; ch = true; }
        });
    }
    if (p.pacer.mode == Mode::VrrOptimized) {
        char d[200];
        const double cap = p.effective_fps(display_hz());
        std::snprintf(d, sizeof d, "Automatic uses Hz \xE2\x88\x92 Hz\xC2\xB2/3600, the known rule of thumb for Reflex. On this display (%.2f Hz) the cap is %.2f FPS, %.3f ms.", display_hz(), cap, cap > 0 ? 1000.0 / cap : 0.0);
        const bool fixed = p.headroom == Headroom::Fixed;
        ui::Row("Headroom below refresh", d, 180 * S(), [&] {
            static const char* items[] = {"Automatic", "Fixed"};
            int h = static_cast<int>(p.headroom);
            if (ui::Segmented("headroom", &h, items, 2, 180 * S())) { p.headroom = static_cast<Headroom>(h); ch = true; }
        }, 34 * S());
        if (fixed) ui::Row("Fixed headroom", "How far below the refresh rate to cap.", 150 * S(), [&] {
            if (ui::NumberField("hfps", &p.headroom_fps, 0.5, "%.1f", "FPS", 150 * S())) { p.headroom_fps = std::clamp(p.headroom_fps, 0.5, 60.0); ch = true; }
        });
        ImGui::Dummy(ImVec2(0, 6 * S()));
        ui::Note(0, "For G-SYNC or FreeSync: driver V-Sync on, in-game V-Sync off, no other frame cap, Reflex on if the game has it. Cadence changes none of these for you.");
    }
    if (p.pacer.mode == Mode::Reflex) {
        ui::Row("Boost", "Keeps the graphics card at high clocks even when it has little to do. Slightly lower input delay, more power.", 40 * S(),
                [&] { ch |= ui::Toggle("boost", &p.reflex_boost); }, 22 * S());
        ImGui::Dummy(ImVec2(0, 6 * S()));
        ui::Note(0, "If the game has Reflex, turn it on there: Cadence then works with it. If not, Cadence adds it. NVIDIA graphics cards only; elsewhere Cadence uses its own low-delay timing. After changing Reflex in the game, press Apply again.");
    }
    if (p.pacer.mode == Mode::FrameGen) {
        ui::Row("Multiplier", "Automatic asks the NVIDIA driver. Set it yourself if the game uses another kind of frame generation.", 290 * S(), [&] {
            static const char* items[] = {"Automatic", "2x", "3x", "4x"};
            int m = p.fg_multiplier >= 2 && p.fg_multiplier <= 4 ? p.fg_multiplier - 1 : 0;
            if (ui::Segmented("fgm", &m, items, 4, 290 * S())) { p.fg_multiplier = m ? m + 1 : 0; ch = true; }
        }, 34 * S());
        ImGui::Dummy(ImVec2(0, 6 * S()));
        ui::Note(0, "The target is the final rate, generated frames included. With DLSS, Cadence limits the rendered frames through the game's Reflex, so keep Reflex on in the game.");
    }
    if (p.pacer.mode == Mode::RefreshAligned) {
        const double hz = display_hz();
        char d[200];
        const int nref = std::max(1, static_cast<int>(std::lround(hz / std::max(1.0, p.pacer.fps))));
        std::snprintf(d, sizeof d, "Time between Present and the refresh. Here: one frame every %s, %.3f FPS on %.3f Hz.", nref == 1 ? "refresh" : (std::to_string(nref) + " refreshes").c_str(), hz / nref, hz);
        ui::Row("Sync offset", d, 290 * S(), [&] {
            float off = static_cast<float>(p.pacer.sync_offset_us);
            if (ui::Slider("off", &off, 200.0f, 8000.0f, 150 * S())) { p.pacer.sync_offset_us = std::round(off / 10.0f) * 10.0; ch = true; }
            ImGui::SameLine(0, 14 * S());
            if (ui::NumberField("offn", &p.pacer.sync_offset_us, 0, "%.0f", "\xC2\xB5s", 126 * S())) { p.pacer.sync_offset_us = std::clamp(p.pacer.sync_offset_us, 200.0, 8000.0); ch = true; }
        });
        ui::Row("Calibrate the offset automatically", "Uses display feedback from Windows to find the smallest offset that still hits every refresh. Needs in-game V-Sync.", 40 * S(),
                [&] { ch |= ui::Toggle("autooff", &p.pacer.auto_offset); }, 22 * S());
        ImGui::Dummy(ImVec2(0, 6 * S()));
        ui::Note(1, "Needs a fixed refresh rate. With VRR active, Cadence falls back to the precision limiter.");
    }
    if (p.pacer.mode == Mode::Precision || p.pacer.mode == Mode::VrrOptimized || p.pacer.mode == Mode::Reflex) {
        ui::Row("Reduce VRR flicker", "When the game cannot hold the target, lowers the limit to a rate it can hold, so the refresh rate stops swinging. Raises it again when there is room.",
                40 * S(), [&] { ch |= ui::Toggle("steady", &p.steady); }, 22 * S());
        ui::Heading("Wait placement", "Where the limiter holds the game back.");
        static const ui::Option places[] = {
            {"Front edge", "Waits right before Present, so frames leave on an exact grid. Input is up to one frame old. Equivalent to RTSS front edge."},
            {"Predictive", "Front-edge steadiness with less latency: learns the game's CPU time and releases it just in time."},
            {"Back edge", "Waits after Present, so frames start on the grid. Lowest latency; output follows the game's CPU jitter."}};
        int pl = placement_to_ui(p.pacer.placement);
        if (ui::Options("placement", &pl, places, 3, w)) { p.pacer.placement = placement_from_ui(pl); ch = true; }
    }
    if (ch) mark_dirty();
}

void App2::settings_game(Profile& p) {
    bool ch = false;
    const float fw = std::min(300 * S(), ImGui::GetContentRegionAvail().x * 0.55f);
    ui::Row("Name", nullptr, fw, [&] { if (ui::TextField("##name", buf_name_, sizeof buf_name_, fw)) { p.name = buf_name_; ch = true; } });
    ui::Row("Program", "File name that identifies the running game.", fw, [&] { if (ui::TextField("##exe", buf_exe_, sizeof buf_exe_, fw)) { p.exe = buf_exe_; ch = true; } });
    ui::Row("Location", "Only needed to launch the game from Cadence.", fw, [&] {
        if (ui::TextField("##path", buf_path_, sizeof buf_path_, fw - 42 * S())) { p.path = buf_path_; ch = true; }
        ImGui::SameLine(0, 6 * S());
        if (ui::Button("##browse", icon::folder, nullptr, Kind::Plain)) {
            std::wstring f = file_dialog(hwnd_, false, kExeFilter, L"exe");
            if (!f.empty()) { p.path = u8(f); p.exe = u8(win::file_name_of(f)); buf_for_ = -2; ch = true; }
        }
        ui::Tip("Browse");
    });
    ui::Row("Launch options", nullptr, fw, [&] { if (ui::TextField("##args", buf_args_, sizeof buf_args_, fw)) { p.args = buf_args_; ch = true; } });
    ui::Row("Single player only", "Allows Cadence although the game comes with anti-cheat, as long as that is not running. Never go online with Cadence active.", 40 * S(),
            [&] { ch |= ui::Toggle("sp", &p.single_player); }, 22 * S());
    ui::Row("Limit automatically", "Cadence connects 3 seconds after this game starts.", 40 * S(), [&] { ch |= ui::Toggle("auto", &p.auto_attach); }, 22 * S());
    ImGui::Dummy(ImVec2(0, 14 * S()));
    const DWORD pid = running_pid(p);
    if (ui::Button("##launch", icon::play, "Launch", Kind::Plain, ImVec2(0, 0), !session_ && !job_ && !pid)) launch_selected();
    ImGui::SameLine();
    if (ui::Button("##attach", icon::link, "Connect now", Kind::Plain, ImVec2(0, 0), pid != 0 && !session_ && !job_)) attach_selected();
    ImGui::SameLine(0, 14 * S());
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 9 * S());
    if (pid) ui::Dim("Running, pid %lu", pid); else ui::Dim("Not running");
    if (ch) mark_dirty();
}

void App2::settings_timing(Profile& p) {
    bool ch = false;
    const float nw = 150 * S(), tw = 40 * S();
    auto num = [&](const char* title, const char* desc, double* v, double lo, double hi, double step, const char* f, const char* unit) {
        ui::Row(title, desc, nw, [&] { if (ui::NumberField("n", v, step, f, unit, nw)) { *v = std::clamp(*v, lo, hi); ch = true; } });
    };
    auto toggle = [&](const char* title, const char* desc, bool* v) { ui::Row(title, desc, tw, [&] { ch |= ui::Toggle("t", v); }, 22 * S()); };
    ui::Heading("Waiting");
    ui::Row("Wait method", "Hybrid sleeps, then spins briefly for precision. Timer uses the least CPU. Sleep() mimics a conventional limiter, for comparison.", 210 * S(), [&] {
        static const char* wms[] = {"Hybrid", "Timer", "Sleep()"};
        int wm = static_cast<int>(p.wait.method);
        if (ui::Segmented("wait", &wm, wms, 3, 210 * S())) { p.wait.method = static_cast<WaitMethod>(wm); ch = true; }
    }, 34 * S());
    num("Shortest spin", "The adaptive spin never goes below this.", &p.wait.min_spin_us, 0, 5000, 10, "%.0f", "\xC2\xB5s");
    num("Longest spin", "The adaptive spin never exceeds this, or 25% of a frame.", &p.wait.max_spin_us, p.wait.min_spin_us, 8000, 50, "%.0f", "\xC2\xB5s");
    toggle("Raise thread priority while spinning", "Boosts the game's thread during the final spin.", &p.wait.boost_priority);
    ui::Heading("Prediction");
    num("Safety margin", "Slack left before the Present deadline in predictive placement.", &p.pacer.guard_us, 0, 5000, 25, "%.0f", "\xC2\xB5s");
    num("Forget rate", "How fast the learned CPU-time peak may fall, per frame.", &p.pacer.predictor_decay_us, 0, 1000, 5, "%.0f", "\xC2\xB5s");
    ui::Heading("Game and display");
    ui::Row("D3D11 frame queue", "Most frames the game may queue. 0 leaves the game's own value, 1 is the shortest.", nw, [&] {
        double v = p.max_frame_latency;
        if (ui::NumberField("mfl", &v, 1, "%.0f", nullptr, nw)) { p.max_frame_latency = static_cast<int>(std::clamp(v, 0.0, 16.0)); ch = true; }
    });
    num("Minimum refresh confidence", "Refresh-aligned mode falls back to the precision grid below this.", &p.pacer.min_confidence, 0, 1, 0.05, "%.2f", nullptr);
    toggle("Read display timing from Windows", "One extra call after each frame. Feeds the Display line and offset calibration.", &p.frame_stats);
    toggle("Exempt the game from power throttling", "Affects only this game. Takes effect the next time Cadence connects.", &p.power_optout);
    ImGui::Dummy(ImVec2(0, 14 * S()));
    if (ui::Button("##reset", nullptr, "Restore defaults", Kind::Plain)) {
        const Profile d = default_profile();
        p.wait = d.wait;
        p.pacer.guard_us = d.pacer.guard_us;
        p.pacer.predictor_decay_us = d.pacer.predictor_decay_us;
        p.pacer.min_confidence = d.pacer.min_confidence;
        p.max_frame_latency = 0;
        p.frame_stats = true;
        p.power_optout = true;
        ch = true;
    }
    if (ch) mark_dirty();
}

void App2::settings_library() {
    if (ui::Button("##add", icon::add, "Add game", Kind::Plain)) browse_for_game();
    ImGui::SameLine();
    if (ui::Button("##import", nullptr, "Import", Kind::Ghost)) import_profiles();
    ImGui::SameLine(0, 0);
    if (ui::Button("##export", nullptr, "Export", Kind::Ghost, ImVec2(0, 0), !profiles_.profiles.empty())) export_profiles();
    ImGui::Dummy(ImVec2(0, 6 * S()));
    const float w = ImGui::GetContentRegionAvail().x;
    int remove = -1;
    for (int i = 0; i < static_cast<int>(profiles_.profiles.size()); i++) {
        auto& pr = profiles_.profiles[i];
        ImGui::PushID(i);
        const bool asking = confirm_remove_ == i;
        const float del_w = asking ? 84 * S() : 36 * S();
        std::string right = mode_label(pr);
        if (pr.pacer.mode != Mode::Off && pr.pacer.mode != Mode::VrrOptimized) {
            char b[32];
            std::snprintf(b, sizeof b, "%g FPS, ", pr.pacer.fps);
            right = b + right;
        }
        if (pr.auto_attach) right += ", automatic";
        if (ui::ListRow("row", display_name(pr).c_str(), pr.exe.c_str(), right.c_str(), i == sel_, running_pid(pr) != 0, w - del_w - 6 * S(), 40 * S())) select(i);
        ImGui::SameLine(0, 6 * S());
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 2 * S());
        if (asking) { if (ui::Button("del", nullptr, "Remove", Kind::Danger, ImVec2(del_w, 0))) remove = i; }
        else if (ui::Button("del", icon::del, nullptr, Kind::Ghost)) confirm_remove_ = i;
        ui::Tip(asking ? "Click again to remove this profile" : "Remove profile");
        ImGui::PopID();
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 4 * S());
    }
    if (remove >= 0) { confirm_remove_ = -1; remove_profile(remove); }
    if (profiles_.profiles.empty()) ui::Heading("No games yet", "Add a game's .exe here, or pick a running program on the main view.");
    ImGui::Dummy(ImVec2(0, 10 * S()));
    ui::Dim("Profiles are stored in %s", u8(win::profiles_path()).c_str());
}

void App2::settings_display() {
    const float w = ImGui::GetContentRegionAvail().x;
    for (auto& d : displays_) {
        char a[160], b[160];
        std::snprintf(a, sizeof a, "%s", d.monitor.empty() ? u8(d.gdi_name).c_str() : u8(d.monitor).c_str());
        std::string dev = u8(d.gdi_name);
        if (dev.rfind("\\\\.\\", 0) == 0) dev = dev.substr(4);
        int len = std::snprintf(b, sizeof b, "%s, %dx%d%s", dev.c_str(), d.width, d.height, d.primary ? ", primary" : "");
        if (d.vrr.valid()) std::snprintf(b + len, sizeof b - len, ", VRR %.0f\xE2\x80\x93%.0f Hz", d.vrr.min_hz, d.vrr.max_hz);
        char hz[32];
        if (d.refresh_hz > 0) std::snprintf(hz, sizeof hz, "%.3f Hz", d.refresh_hz);
        else std::snprintf(hz, sizeof hz, "Unknown");
        const float hw = ui::measure(ui::num_m(), hz).x;
        ImGui::PushID(b);
        ui::Row(a, b, hw, [&] { ui::text_at(ImGui::GetCursorScreenPos(), ui::num_m(), col::text, hz); }, ui::num_m()->FontSize);
        ImGui::PopID();
    }
    auto fact = [&](const char* t, const char* d, const std::string& v) {
        const float vw = ui::measure(ui::body(), v.c_str()).x;
        ui::Row(t, d, vw, [&] { ui::text_at(ImGui::GetCursorScreenPos(), ui::body(), col::text, v.c_str()); }, ui::body()->FontSize);
    };
    const VrrStatus vs = vrr_status();
    fact("Variable refresh", vs.detail.c_str(), vs.label);
    ui::Row("Treat this display as", "Decides which frame rates Cadence suggests.", 250 * S(), [&] {
        static const char* items[] = {"Automatic", "VRR", "Fixed"};
        if (ui::Segmented("vrrmode", &cfg_.vrr_override, items, 3, 250 * S())) save_app_settings();
    }, 34 * S());
    fact("Tearing support", "Whether games can present without waiting for the display.", tearing_ ? "Yes" : "No");
    fact("Windows variable refresh setting", "Windows' own switch for games that do not support VRR themselves.", u8(vrr_setting_));

    const win::DisplayInfo* pd = nullptr;
    for (auto& d : displays_) if (d.primary) pd = &d;
    if (!pd && !displays_.empty()) pd = &displays_.front();
    ui::Heading("Measured refresh", "Times the primary display's real refresh for two seconds.");
    ImGui::Dummy(ImVec2(0, 6 * S()));
    if (measuring_) {
        measured_ = measure_->estimate();
        if (now_s() >= measure_until_) { measuring_ = false; measure_.reset(); }
    }
    if (ui::Button("##measure", icon::refresh, measuring_ ? "Measuring" : "Measure", Kind::Plain, ImVec2(140 * S(), 0), pd && !measuring_)) {
        measure_ = std::make_unique<win::VBlankMonitor>();
        measure_->start(pd->gdi_name, pd->refresh_hz);
        measured_name_ = pd->gdi_name;
        measuring_ = true;
        measure_until_ = now_s() + 2.0;
    }
    if (measured_.samples > 0) {
        LARGE_INTEGER fq;
        QueryPerformanceFrequency(&fq);
        const double freq = static_cast<double>(fq.QuadPart);
        char v[4][48];
        std::snprintf(v[0], 48, "%.3f Hz", measured_.hz(freq));
        std::snprintf(v[1], 48, "%s", to_string(measured_.state));
        std::snprintf(v[2], 48, "%.1f \xC2\xB5s", measured_.jitter * 1e6 / freq);
        std::snprintf(v[3], 48, "%.2f", measured_.confidence);
        const char* names[] = {"Refresh rate", "Lock", "Jitter", "Confidence"};
        ImGui::Dummy(ImVec2(0, 8 * S()));
        const ImVec2 o = ImGui::GetCursorScreenPos();
        const float cw = std::min(w / 4, 140 * S());
        for (int i = 0; i < 4; i++) {
            ui::text_at(ImVec2(o.x + cw * i, o.y), ui::small_(), col::dim, names[i]);
            ui::text_at(ImVec2(o.x + cw * i, o.y + 19 * S()), ui::num_m(), col::text, v[i]);
        }
        ImGui::Dummy(ImVec2(w, 42 * S()));
        if (measured_.state == RefreshState::Unstable) ui::Note(1, "The refresh does not follow a fixed grid. That is normal while VRR is active.");
    }
}

void App2::settings_app() {
    const float tw = 40 * S(), th = 22 * S();
    bool sw = autostart_ == Autostart::On;
    ui::Row("Appearance", "Automatic follows the Windows setting.", 264 * S(), [&] {
        static const char* items[] = {"Automatic", "Light", "Dark"};
        if (ui::Segmented("theme", &cfg_.theme, items, 3, 264 * S())) save_app_settings();
    }, 34 * S());
    ui::Row("Start with Windows", autostart_ == Autostart::OtherCopy ? "Another copy of Cadence is set to start with Windows. Turn this on to start this one instead."
                                                                     : "Starts hidden in the system tray, ready to limit your games.",
            tw, [&] { if (ui::Toggle("sww", &sw, !dev_)) toggle_autostart(); }, th);
    ui::Row("Keep running when closed", "Closing the window leaves Cadence in the system tray, so games are still limited automatically.", tw,
            [&] { if (ui::Toggle("tray", &cfg_.close_to_tray)) save_app_settings(); }, th);
    bool top = cfg_.always_on_top;
    ui::Row("Always on top", "Keeps this window above your game.", tw, [&] { if (ui::Toggle("top", &top)) set_always_on_top(top); }, th);
    ImGui::Dummy(ImVec2(0, 18 * S()));
    ui::Dim("Cadence %s", CADENCE_VERSION);
    ui::Dim("Cadence never loads into a game while its anti-cheat is running.");
}

}  // namespace cadence::app2
