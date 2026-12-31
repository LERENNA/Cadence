// The default view: one game, one number, one button. Everything here is also in the advanced view.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include "app2.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "widgets.h"
#include "win/inject.h"

namespace cadence::app2 {

using ui::Kind;
using ui::S;
namespace col = ui::col;
namespace icon = ui::icon;

namespace {

std::string num(double v, const char* f = "%.6g") {
    char b[48];
    std::snprintf(b, sizeof b, f, v);
    return b;
}

}  // namespace

// ================================================================ what the display can do
const win::DisplayInfo* App2::game_display() const {
    if (session_) {
        const std::string mon = session_->shared().status.monitor;
        for (auto& d : displays_) if (!mon.empty() && u8(d.gdi_name) == mon) return &d;
    }
    for (auto& d : displays_) if (d.primary) return &d;
    return displays_.empty() ? nullptr : &displays_.front();
}

DisplayCaps App2::caps() const {
    DisplayCaps c;
    if (const auto* d = game_display()) {
        c.hz = d->refresh_hz;
        c.range = d->vrr;
        const VrrState v = vrr_.reading().now;
        c.vrr = cfg_.vrr_override == 1 ||
                (cfg_.vrr_override == 0 && (v == VrrState::Ready || v == VrrState::Active || (v == VrrState::Unknown && c.range.valid())));
    }
    return c;
}

App2::VrrStatus App2::vrr_status() const {
    const DisplayCaps c = caps();
    const win::VrrReading r = vrr_.reading();
    const std::string range = c.range.valid() ? num(c.range.min_hz) + "\xE2\x80\x93" + num(c.range.max_hz) + " Hz" : "";
    if (cfg_.vrr_override == 2) return {0, "Fixed refresh", "Set by you. VRR is ignored for the suggestions."};
    if (r.now == VrrState::Unknown) {
        if (c.vrr) return {0, "VRR display", "This graphics driver does not report whether VRR is on." + (range.empty() ? "" : " Range " + range + ".")};
        return {0, "Fixed refresh", "No VRR range found for this display."};
    }
    if (session_) {
        if (r.now == VrrState::Active) return {2, "VRR on", "The display is following this game" + (range.empty() ? "." : ", " + range + ".")};
        if (r.in_game == VrrState::Active) return {2, "VRR on", "It was on while you were in the game."};
        if (r.in_game == VrrState::Ready)
            return {3, "VRR not used", "This game runs without VRR. Try fullscreen or borderless, or allow G-SYNC for windowed games in the NVIDIA app."};
        if (r.now == VrrState::Ready) return {1, "VRR ready", "Switch to the game for a few seconds to check that it is used."};
    } else {
        if (r.now == VrrState::Active) return {2, "VRR on", "Something on this display is using it now."};
        if (r.now == VrrState::Ready) return {1, "VRR ready", range.empty() ? "Starts with your game." : "Starts with your game, " + range + "."};
    }
    return {range.empty() ? 0 : 3, "VRR off", range.empty() ? "Not available on this display." : "Your display supports " + range + ". Turn on G-SYNC in the NVIDIA app."};
}

ImU32 App2::vrr_color(int level) { return level == 2 ? col::accent : level == 3 ? col::warn : col::dim; }

void App2::recommend(Profile& p) const {
    const DisplayCaps c = caps();
    const auto o = cap_options(c);
    if (o.empty()) return;
    p.pacer.mode = o[0].mode;
    p.pacer.fps = o[0].fps;
    p.headroom = Headroom::Auto;
    p.steady = c.vrr;
}

void App2::set_target(double fps, Mode mode) {
    Profile* p = selected();
    if (!p) return;
    // Another rate, same limiter type: only VRR optimized and Precision swap, since the first has no free rate.
    if (p->pacer.mode == Mode::Reflex || p->pacer.mode == Mode::FrameGen) mode = p->pacer.mode;
    if (fps <= 0) p->pacer.mode = Mode::Off;
    else {
        p->pacer.fps = std::clamp(fps, 1.0, 1000.0);
        p->pacer.mode = mode;
        if (mode == Mode::VrrOptimized) p->headroom = Headroom::Auto;
    }
    fps_box_ = fps <= 0 ? 0 : p->pacer.fps;
    fps_box_for_ = sel_;
    changed();
}

bool App2::type_options(Profile& p, float width) {
    static const Mode order[] = {Mode::VrrOptimized, Mode::Reflex, Mode::FrameGen, Mode::Precision, Mode::RefreshAligned, Mode::Off};
    static const ui::Option items[] = {
        {"VRR optimized", "Follows your G-SYNC or FreeSync display. Best for most games."},
        {"Reflex", "Low input delay, with NVIDIA Reflex."},
        {"Frame generation", "For DLSS or FSR frame generation. Limits the final rate."},
        {"Precision", "A fixed rate on an exact time grid. Works everywhere."},
        {"Refresh-aligned", "For displays without VRR. Experimental."},
        {"Uncapped", "No limit. Cadence only measures."}};
    int sel = 0;
    for (int i = 0; i < 6; i++) if (order[i] == p.pacer.mode) sel = i;
    if (!ui::Options("type", &sel, items, 6, width)) return false;
    const Mode was = p.pacer.mode, now = order[sel];
    // VRR optimized takes its rate from the display; the others start from that same rate.
    if (was == Mode::VrrOptimized && now != Mode::Off) p.pacer.fps = std::round(p.effective_fps(display_hz()) * 100) / 100;
    if (now == Mode::VrrOptimized) p.headroom = Headroom::Auto;
    p.pacer.mode = now;
    fps_box_for_ = -2;
    return true;
}

void App2::changed() {
    if (live()) apply(true);
    else save_profiles_now();
}

void App2::draw_display_popup() {
    static const ui::Option items[] = {{"Automatic", "Cadence asks the graphics driver and the display."},
                                       {"Variable refresh", "G-SYNC, FreeSync or HDMI VRR is on."},
                                       {"Fixed refresh", "Suggest frame rates for a display without VRR."}};
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8 * S(), 8 * S()));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    if (ImGui::BeginPopup("display")) {
        ui::popup_glass();
        const float w = std::min(360 * S(), ImGui::GetMainViewport()->Size.x - 64 * S());
        if (const auto* d = game_display()) {
            const ImVec2 o = ImGui::GetCursorScreenPos();
            const std::string name = (d->monitor.empty() ? "Display" : u8(d->monitor)) + ", " + (d->refresh_hz > 0 ? num(d->refresh_hz, "%.2f") + " Hz" : "refresh rate unknown");
            ui::text_at(ImVec2(o.x + 12 * S(), o.y + 8 * S()), ui::semibold(), col::text, name.c_str());
            ImGui::SetCursorScreenPos(ImVec2(o.x + 12 * S(), o.y + 32 * S()));
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + w - 24 * S());
            ImGui::PushFont(ui::small_());
            ImGui::PushStyleColor(ImGuiCol_Text, col::dim);
            ImGui::TextUnformatted(vrr_status().detail.c_str());
            ImGui::PopStyleColor();
            ImGui::PopFont();
            ImGui::PopTextWrapPos();
            ImGui::Dummy(ImVec2(w, 10 * S()));
        }
        if (ui::Options("vrrmode", &cfg_.vrr_override, items, 3, w)) { save_app_settings(); ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);
}

// ================================================================ the view
// Controls on the left, what the game does on the right; everything fits 16:9.
void App2::draw_simple() {
    sync_fps_box();
    Profile* p = selected();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float W = ImGui::GetWindowWidth(), H = ImGui::GetWindowHeight();
    const float m = 22 * S(), top = 54 * S(), bar_h = 44 * S(), by = H - m - bar_h;
    const float lw = std::clamp(W * 0.37f, 264 * S(), 340 * S()), x = m, rx = m + lw + 22 * S(), rw = W - m - rx;
    const DisplayCaps dc = caps();
    const auto opts = cap_options(dc);

    // ---- left: game, number, suggestions, button
    draw_target_button(x, top - 2 * S(), lw, 0);
    p = selected();  // the picker may have added a game: the old pointer is gone
    bool is_live = false;
    const std::string status = status_text(&is_live);
    const float sy = top + 34 * S();
    const ImVec2 dot(x + 4 * S(), sy + ui::small_()->FontSize * 0.5f);
    if (is_live) dl->AddCircleFilled(dot, 3.5f * S(), col::accent);
    else dl->AddCircle(dot, 3.2f * S(), p && p->auto_attach && !session_ ? col::accent : col::faint, 0, 1.4f * S());
    const float stw = ui::text_fit(ImVec2(x + 15 * S(), sy), lw - 15 * S(), ui::small_(), col::dim, status.c_str());
    ImGui::SetCursorPos(ImVec2(x, sy - 2 * S()));
    ImGui::InvisibleButton("##status", ImVec2(stw + 15 * S(), ui::small_()->FontSize + 4 * S()));
    ui::Tip(status.c_str());

    // The number. Click it to type any rate, decimals included.
    const bool vrr_mode = p && p->pacer.mode == Mode::VrrOptimized;
    const double target = !p ? (opts.empty() ? 60.0 : opts[0].fps) : vrr_mode ? p->effective_fps(display_hz()) : fps_box_;
    if (!fps_editing_) std::snprintf(fps_text_, sizeof fps_text_, vrr_mode ? "%.2f" : "%.6g", target);
    const float gap_total = by - (sy + 18 * S()) - (72 + 34 + 40 + 30) * S();  // spare height, shared out
    const float ny = sy + 18 * S() + std::max(4 * S(), gap_total * 0.30f), nh = 72 * S(), pad = 12 * S();
    const float tw = std::max(ui::measure(ui::num_xl(), fps_text_).x, 30 * S()), uw = ui::measure(ui::small_(), "FPS").x;
    const float nx = x - 2 * S();
    ImGui::SetCursorPos(ImVec2(nx - pad, ny));
    ImGui::PushFont(ui::num_xl());
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(pad, (nh - ui::num_xl()->FontSize) * 0.5f));
    for (int c : {ImGuiCol_FrameBg, ImGuiCol_FrameBgHovered, ImGuiCol_FrameBgActive}) ImGui::PushStyleColor(c, 0u);
    ImGui::SetNextItemWidth(tw + pad * 2 + 3 * S());
    ImGui::BeginDisabled(!p);
    ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, 1.0f);
    const ImVec2 na(nx - pad, ny), nb(nx + tw + 8 * S() + uw + pad, ny + nh);
    const float nt = ui::approach(ImGui::GetID("numbg"), p && (fps_editing_ || (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(na, nb))) ? 1.0f : 0.0f);
    dl->AddRectFilled(na, nb, ui::alpha(col::veil, 0.06f * nt), 20 * S());
    ImGui::InputText("##target_fps", fps_text_, sizeof fps_text_, ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_AutoSelectAll);
    ImGui::PopStyleVar();
    ImGui::EndDisabled();
    const bool commit = ImGui::IsItemDeactivatedAfterEdit();
    const bool enter = ImGui::IsItemDeactivated() && (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter));
    fps_editing_ = ImGui::IsItemActive();
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar();
    ImGui::PopFont();
    if (!fps_editing_) ui::Tip("Click to type any frame rate, for example 59.94. 0 means no limit.");
    ui::text_at(ImVec2(nx + tw + 8 * S(), ny + (nh - ui::num_xl()->FontSize) * 0.5f + ui::num_xl()->Ascent - ui::small_()->Ascent), ui::small_(), col::dim, "FPS");
    if (commit) {
        const double v = std::clamp(std::atof(fps_text_), 0.0, 1000.0);
        const bool best = !opts.empty() && std::fabs(v - opts[0].fps) < 0.005;
        set_target(v, best ? opts[0].mode : Mode::Precision);
    }

    // Suggestions for this display. The first one is the recommendation.
    float y = ny + nh + std::max(4 * S(), gap_total * 0.18f);
    if (!opts.empty()) {
        std::string labels[6];
        const char* names[6];
        int sel = -1;
        const int n = std::min<int>(static_cast<int>(opts.size()), 6);
        for (int i = 0; i < n; i++) {
            labels[i] = num(opts[i].fps);
            names[i] = labels[i].c_str();
            if (p && std::fabs(opts[i].fps - target) < 0.02) sel = i;
        }
        ImGui::BeginDisabled(!p);
        ImGui::SetCursorPos(ImVec2(x, y));
        if (ui::Segmented("caps", &sel, names, n, lw)) set_target(opts[sel].fps, opts[sel].mode);
        ImGui::EndDisabled();
        y += 42 * S();
    }
    int nth = 1;
    const CapFit fit = cap_fit(dc, target, &nth);
    const std::string hz = num(std::round(dc.hz));
    const bool rec = !opts.empty() && std::fabs(target - opts[0].fps) < 0.02;
    std::string why, more;
    switch (fit) {
        case CapFit::VrrBest: why = "Best for your " + hz + " Hz VRR display"; more = "Just under the display's limit, so motion stays smooth and input delay low."; break;
        case CapFit::VrrInRange: why = "The display follows at " + num(target) + " Hz"; more = "Inside the VRR range: one refresh per frame."; break;
        case CapFit::VrrRepeated: why = "Each frame is shown " + std::to_string(nth) + " times"; more = "Below your display's VRR range, so it repeats frames."; break;
        case CapFit::VrrCeiling: why = num(opts.empty() ? 0 : opts[0].fps) + " is safer, VRR can drop out here"; more = "Very close to the display's " + hz + " Hz."; break;
        case CapFit::AboveRefresh: why = "More than your " + hz + " Hz display can show"; more = "Expect tearing or extra delay."; break;
        case CapFit::EveryRefresh: why = rec ? "Best for your " + hz + " Hz display" : "One frame per refresh"; more = "One frame per refresh, a hair slower to avoid V-Sync delay."; break;
        case CapFit::EveryNth: why = "One frame every " + std::to_string(nth) + " refreshes"; more = "Divides evenly, so motion stays even."; break;
        case CapFit::Uneven: why = "Can judder without VRR"; more = "Does not divide evenly into " + hz + " Hz."; break;
        case CapFit::Uncapped: why = "No limit. Cadence only measures."; break;
        case CapFit::Unknown: break;
    }
    // What the running limiter really does, where that is worth knowing.
    if (is_live && p) {
        const int api = session_->shared().status.api_flags, fg = (api >> proto::kApiFgShift) & 15;
        if (p->pacer.mode == Mode::FrameGen) {
            why = fg > 1 ? "Game renders " + num(std::round(target / fg)) + ", shown as " + num(std::round(target)) : "Frame generation is off in the game";
            more = fg > 1 ? "Cadence limits the final rate. Generated frames keep their own even spacing." : "Turn it on in the game's graphics settings. Until then this works like Precision.";
        } else if (p->pacer.mode == Mode::Reflex && (api & (proto::kApiReflexGame | proto::kApiReflexDriver | proto::kApiReflexNone))) {
            why = api & proto::kApiReflexGame ? "Using the game's own Reflex" : api & proto::kApiReflexDriver ? "Reflex added by Cadence" : "No Reflex here, using own timing";
            more = api & proto::kApiReflexNone ? "NVIDIA Reflex needs an NVIDIA graphics card. Cadence keeps input delay low by itself instead."
                                               : "Reflex keeps the frame queue empty, Cadence keeps the rate exact.";
        }
    }
    if (!why.empty()) {
        float tx = x + 2 * S();
        if (rec) { dl->AddCircleFilled(ImVec2(tx + 3 * S(), y + ui::small_()->FontSize * 0.5f), 3 * S(), col::accent); tx += 13 * S(); }
        const float ww = ui::text_fit(ImVec2(tx, y), x + lw - tx, ui::small_(), col::dim, why.c_str());
        ImGui::SetCursorPos(ImVec2(x, y - 2 * S()));
        ImGui::InvisibleButton("##why", ImVec2(tx - x + ww, ui::small_()->FontSize + 4 * S()));
        if (!more.empty()) ui::Tip(more.c_str());
        y += 24 * S();
    }
    if (p) {  // limiter type
        ImGui::SetCursorPos(ImVec2(x - 12 * S(), std::min(y, by - 40 * S())));
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const bool open = ImGui::IsPopupOpen("type");
        if (ui::MenuButton("##type", kModeNames[static_cast<int>(p->pacer.mode)], open)) ImGui::OpenPopup("type");
        if (!open) ui::Tip("Limiter type");
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8 * S(), 8 * S()));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
        ImGui::SetNextWindowPos(ImVec2(at.x + 8 * S(), H - 10 * S()), 0, ImVec2(0, 1));
        ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(FLT_MAX, H - 56 * S()));
        if (ImGui::BeginPopup("type")) {
            ui::popup_glass();
            if (type_options(*p, std::min(440 * S(), W - 80 * S()))) { changed(); ImGui::CloseCurrentPopup(); }
            ImGui::EndPopup();
        }
        ImGui::PopStyleVar(2);
    }

    // One button, always the next sensible step.
    ImGui::SetCursorPos(ImVec2(x, by));
    const ImVec2 bs(lw, bar_h);
    const bool running = p && running_pid(*p) != 0;
    if (job_) ui::Button("##go", nullptr, job_->launch ? "Starting" : "Connecting", Kind::Plain, bs, false);
    else if (!p) {
        if (ui::Button("##go", nullptr, "Choose a game", Kind::Primary, bs)) open_target_ = true;
    } else if (live()) {
        const bool on = session_->shared().status.effective_fps > 0 && p->pacer.mode != Mode::Off;
        if (p->pacer.mode == Mode::Off) ui::Button("##go", nullptr, "Measuring only", Kind::Plain, bs, false);
        else if (!on) { if (ui::Button("##go", nullptr, "Start", Kind::Primary, bs)) apply(); }
        else if (!applied()) { if (ui::Button("##go", nullptr, "Apply", Kind::Primary, bs)) apply(); }
        else if (ui::Button("##go", nullptr, "Stop", Kind::Plain, bs)) stop_limiter();
    } else if (session_) {
        if (ui::Button("##go", nullptr, "Switch to this game", Kind::Primary, bs, running)) { close_session(); apply(); }
        ui::Tip(running ? "Disconnects from the other game first. Its limit stays on." : "This game is not running.");
    } else if (running) {
        if (ui::Button("##go", nullptr, fps_box_ > 0 ? "Start" : "Measure", Kind::Primary, bs) || enter) apply();
    } else if (!p->path.empty()) {
        if (ui::Button("##go", icon::play, "Launch game", Kind::Primary, bs)) launch_selected();
    } else if (p->auto_attach) {
        ui::Button("##go", nullptr, "Waiting for the game", Kind::Plain, bs, false);
    } else if (ui::Button("##go", nullptr, "Start when the game opens", Kind::Primary, bs)) apply();

    // ---- right: graph, then three options
    draw_simple_graph(ImVec2(rx, top), ImVec2(rx + rw, by - 12 * S()));
    const VrrStatus v = vrr_status();
    // Widths follow the labels; what is left over is shared.
    const float g = 8 * S(), tog = 40 * S();
    auto label_w = [](const char* t) { return ui::measure(ui::small_(), t).x; };
    float vw = label_w(v.label.c_str()) + 46 * S(), cw = label_w("Less flicker") + tog + 34 * S();
    const float spare = std::max(0.0f, rw - vw - (dc.vrr ? cw + g : 0) - g - (label_w("Auto") + tog + 34 * S()));
    vw += spare / 3;
    cw += spare / 3;
    float cx = rx;
    auto chip = [&](float w) { ui::glass(ImVec2(cx, by), ImVec2(cx + w, by + bar_h), bar_h * 0.5f, ui::Glass::Panel); };
    {   // VRR: is it really on in this game?
        chip(vw);
        ImGui::SetCursorPos(ImVec2(cx, by));
        if (ImGui::InvisibleButton("##vrr", ImVec2(vw, bar_h))) ImGui::OpenPopup("display");
        const float t = ui::approach(ImGui::GetItemID(), ImGui::IsItemHovered() || ImGui::IsPopupOpen("display") ? 1.0f : 0.0f);
        dl->AddRectFilled(ImVec2(cx, by), ImVec2(cx + vw, by + bar_h), ui::alpha(col::veil, 0.06f * t), bar_h * 0.5f);
        ui::Tip(v.detail.c_str());
        const float cy = by + bar_h * 0.5f;
        const float vx = cx + (vw - label_w(v.label.c_str()) - 14 * S()) * 0.5f;
        if (v.level == 2) dl->AddCircleFilled(ImVec2(vx + 4 * S(), cy), 7 * S(), ui::alpha(col::accent, 0.24f));
        dl->AddCircleFilled(ImVec2(vx + 4 * S(), cy), 4 * S(), vrr_color(v.level));
        ui::text_at(ImVec2(vx + 15 * S(), cy - ui::small_()->FontSize * 0.5f), ui::small_(), col::text, v.label.c_str());
        ImGui::SetNextWindowPos(ImVec2(cx, by - 8 * S()), 0, ImVec2(0, 1));
        draw_display_popup();
        cx += vw + g;
    }
    auto toggle_chip = [&](const char* id, const char* title, bool* val, float w, const char* tip) {
        const Profile* p = val ? selected() : nullptr;  // null value: shown, but not available
        chip(w);
        ImGui::SetCursorPos(ImVec2(cx, by));
        ImGui::BeginDisabled(!p);
        ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, 1.0f);
        ImGui::PushItemFlag(ImGuiItemFlags_NoTabStop, true);
        ImGui::SetNextItemAllowOverlap();
        bool hit = ImGui::InvisibleButton((std::string("##area") + id).c_str(), ImVec2(w, bar_h));
        ImGui::PopItemFlag();
        ImGui::PopStyleVar();
        ImGui::EndDisabled();
        ui::Tip(tip);
        if (hit && p) *val = !*val;
        ui::text_fit(ImVec2(cx + 16 * S(), by + (bar_h - ui::small_()->FontSize) * 0.5f), w - tog - 28 * S(), ui::small_(), p ? col::text : col::faint, title);
        ImGui::SetCursorPos(ImVec2(cx + w - tog - 12 * S(), by + (bar_h - 22 * S()) * 0.5f));
        bool none = false;
        hit |= ui::Toggle(id, p ? val : &none, p != nullptr);
        cx += w + g;
        return hit && p;
    };
    // Not with frame generation (the driver holds the rate there) and not without a rate to lower.
    const bool steady_ok = p && (p->pacer.mode == Mode::VrrOptimized || p->pacer.mode == Mode::Precision || p->pacer.mode == Mode::Reflex);
    if (dc.vrr && toggle_chip("steady", "Less flicker", steady_ok ? &p->steady : nullptr, cw,
                              "Reduces VRR flicker. OLED screens shift slightly in brightness when their refresh rate swings. When a game cannot "
                              "hold the target, Cadence lowers the limit to a rate it can hold, and raises it again when there is room. "
                              "Flicker in loading screens and menus can remain."))
        changed();
    if (toggle_chip("auto", "Auto", p ? &p->auto_attach : nullptr, rx + rw - cx, "Limits this game automatically whenever it runs. Cadence must be running, for example in the system tray."))
        save_profiles_now();
}

// framepacer's idea of a graph: one box, an even grid, one line that should be flat.
void App2::draw_simple_graph(ImVec2 a, ImVec2 b) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = 20 * S();
    ui::glass(a, b, r, ui::Glass::Panel);
    const bool here = live();
    // The history empties whenever settings are applied, while the last figures are still shown.
    const bool on = here && live_.valid && session_->recent().size() > 2;
    const bool limited = on && session_->shared().status.effective_fps > 0;
    const float left = a.x + 14 * S(), right = b.x - 14 * S(), top = a.y + 50 * S(), bot = b.y - 14 * S(), pw = right - left, ph = bot - top;

    // Figures on one line above the box.
    const float base = a.y + 34 * S();
    float fx = left + 4 * S();
    auto figure = [&](const std::string& val, const char* unit, ImU32 c) {
        ui::text_at(ImVec2(fx, base - ui::num_l()->Ascent), ui::num_l(), c, val.c_str());
        fx += ui::measure(ui::num_l(), val.c_str()).x + 5 * S();
        ui::text_at(ImVec2(fx, base - ui::small_()->Ascent), ui::small_(), col::dim, unit);
        fx += ui::measure(ui::small_(), unit).x + 20 * S();
    };
    const std::string none = "\xE2\x80\x93";
    figure(on ? num(live_.fps, "%.0f") : none, "FPS", on ? col::text : col::faint);
    figure(on ? num(live_.frametime, "%.2f") : none, "ms", on ? col::text : col::faint);
    if (on) {
        const auto& st = session_->shared().status;
        const char* api = (st.api_flags & proto::kApiD3D12) ? "DirectX 12" : (st.api_flags & proto::kApiD3D11) ? "DirectX 11" : (st.api_flags & proto::kApiD3D10) ? "DirectX 10" : "";
        const float aw = ui::measure(ui::small_(), api).x;
        if (fx + aw < right) ui::text_at(ImVec2(right - 4 * S() - aw, base - ui::small_()->Ascent), ui::small_(), col::dim, api);
    }
    if (ph < 30 * S()) return;

    const float gr = 10 * S();
    dl->AddRectFilled(ImVec2(left, top), ImVec2(right, bot), ui::alpha(col::veil, ui::dark() ? 0.035f : 0.04f), gr);
    const float px = std::max(1.0f, std::floor(S()));
    for (int i = 1; i < 10; i++) { const float gx = std::floor(left + pw * i / 10); dl->AddRectFilled(ImVec2(gx, top), ImVec2(gx + px, bot), col::grid); }
    for (int i = 1; i < 4; i++) { const float gy = std::floor(top + ph * i / 4); dl->AddRectFilled(ImVec2(left, gy), ImVec2(right, gy + px), col::grid); }
    if (!on) {
        const char* s = here ? "Waiting for frames" : !selected() ? "Your frame times appear here" : "Start the limit to see frame times";
        const ImVec2 ts = ui::measure(ui::small_(), s);
        ui::text_at(ImVec2((left + right - ts.x) * 0.5f, (top + bot - ts.y) * 0.5f), ui::small_(), col::dim, s);
        return;
    }
    const auto& rec = session_->recent();
    const double f = session_->qpc_freq(), span = 10.0, eff = session_->shared().status.effective_fps;
    const double mid = eff > 0 ? 1000.0 / eff : live_.frametime;
    const int64_t from = rec.back().present_start - static_cast<int64_t>(span * f);
    size_t i = std::lower_bound(rec.begin(), rec.end(), from, [](const proto::FrameRecord& q, int64_t t) { return q.present_start < t; }) - rec.begin();
    auto ys = [&](double ms) { return bot - static_cast<float>(std::clamp(ms / (mid * 2), 0.0, 1.0)) * ph; };
    // One point per pixel column, keeping each column's worst frame.
    std::vector<ImVec2> pts;
    int column = -1;
    for (i = std::max<size_t>(i, 1); i < rec.size(); i++) {
        const float qx = left + static_cast<float>((rec[i].present_start - from) / (span * f)) * pw;
        const float qy = ys((rec[i].present_start - rec[i - 1].present_start) * 1e3 / f);
        if (static_cast<int>(qx) != column) { pts.emplace_back(qx, qy); column = static_cast<int>(qx); }
        else pts.back().y = std::min(pts.back().y, qy);
    }
    if (pts.size() < 2) return;
    // Green while limited, neutral while the game runs free.
    const ImU32 c = limited ? col::frametime : col::dim;
    dl->PushClipRect(ImVec2(left, top), ImVec2(right, bot), true);
    ui::fill_under(dl, pts, bot, ys(mid), ui::alpha(c, ui::dark() ? 0.26f : 0.20f));
    for (size_t k = 1; k < pts.size(); k++) dl->AddLine(pts[k - 1], pts[k], c, 2.0f * S());
    dl->PopClipRect();
}

}  // namespace cadence::app2
