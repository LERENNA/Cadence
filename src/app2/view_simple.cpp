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

// Centred, word-wrapped small text. Returns its height.
float centred(float cx, float y, float max_w, ImU32 c, const std::string& s) {
    ImFont* f = ui::small_();
    const char *p = s.c_str(), *end = p + s.size();
    float h = 0;
    while (p < end) {
        const char* e = f->CalcWordWrapPositionA(1.0f, p, end, max_w);
        if (e == p) e = end;
        const std::string line(p, e);
        ui::text_at(ImVec2(cx - ui::measure(f, line.c_str()).x * 0.5f, y + h), f, c, line.c_str());
        h += f->FontSize + 3 * S();
        p = e;
        while (p < end && *p == ' ') p++;
    }
    return h;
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
    if (fps <= 0) p->pacer.mode = Mode::Off;
    else {
        p->pacer.fps = std::clamp(fps, 1.0, 1000.0);
        p->pacer.mode = mode;
        if (mode == Mode::VrrOptimized) p->headroom = Headroom::Auto;
    }
    fps_box_ = fps <= 0 ? 0 : p->pacer.fps;
    fps_box_for_ = sel_;
    resume_for_ = -2;
    changed();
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
        const float w = std::min(360 * S(), ImGui::GetMainViewport()->Size.x - 64 * S());
        if (const auto* d = game_display()) {
            const ImVec2 o = ImGui::GetCursorScreenPos();
            const std::string name = (d->monitor.empty() ? "Display" : u8(d->monitor)) + ", " + num(d->refresh_hz, "%.2f") + " Hz";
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
void App2::draw_simple() {
    sync_fps_box();
    Profile* p = selected();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float W = ImGui::GetWindowWidth(), H = ImGui::GetWindowHeight();
    const float w = std::min(W - 48 * S(), 440 * S()), x = std::floor((W - w) * 0.5f), cx = std::floor(W * 0.5f);
    const DisplayCaps dc = caps();
    const auto opts = cap_options(dc);

    // Game and state.
    draw_target_button(cx, 56 * S(), w, 0.5f);
    bool is_live = false;
    const std::string status = status_text(&is_live);
    const float stw = std::min(ui::measure(ui::small_(), status.c_str()).x, w - 16 * S()), sx = cx - (stw + 14 * S()) * 0.5f, sy = 95 * S();
    const ImVec2 dot(sx + 3 * S(), sy + ui::small_()->FontSize * 0.5f + S());
    if (is_live) dl->AddCircleFilled(dot, 3.5f * S(), col::accent);
    else dl->AddCircle(dot, 3.5f * S(), p && p->auto_attach && !session_ ? col::accent : col::faint, 0, 1.4f * S());
    ui::text_fit(ImVec2(sx + 14 * S(), sy), stw + S(), ui::small_(), col::dim, status.c_str());

    // The number. Click it to type any rate, decimals included.
    const bool vrr_mode = p && p->pacer.mode == Mode::VrrOptimized;
    const double target = !p ? (opts.empty() ? 60.0 : opts[0].fps) : vrr_mode ? p->effective_fps(display_hz()) : fps_box_;
    if (!fps_editing_) std::snprintf(fps_text_, sizeof fps_text_, vrr_mode ? "%.2f" : "%.6g", target);
    const float ny = 122 * S(), nh = 70 * S(), pad = 12 * S();
    const float tw = std::max(ui::measure(ui::num_xl(), fps_text_).x, 30 * S()), uw = ui::measure(ui::small_(), "FPS").x;
    const float nx = std::floor(cx - (tw + 8 * S() + uw) * 0.5f);
    ImGui::SetCursorPos(ImVec2(nx - pad, ny));
    ImGui::PushFont(ui::num_xl());
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(pad, (nh - ui::num_xl()->FontSize) * 0.5f + 2 * S()));
    for (int c : {ImGuiCol_FrameBg, ImGuiCol_FrameBgHovered, ImGuiCol_FrameBgActive}) ImGui::PushStyleColor(c, 0u);
    ImGui::SetNextItemWidth(tw + pad * 2 + 3 * S());
    ImGui::BeginDisabled(!p);
    ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, 1.0f);
    const ImVec2 na(nx - pad, ny), nb(nx + tw + 8 * S() + uw + pad, ny + nh);
    const float nt = ui::approach(ImGui::GetID("numbg"), p && (fps_editing_ || (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(na, nb))) ? 1.0f : 0.0f);
    dl->AddRectFilled(na, nb, ui::alpha(col::surface, nt), 12 * S());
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
    ui::text_at(ImVec2(nx + tw + 8 * S(), ny + (nh - ui::num_xl()->FontSize) * 0.5f + 2 * S() + ui::num_xl()->Ascent - ui::small_()->Ascent), ui::small_(), col::dim, "FPS");
    if (commit) {
        const double v = std::clamp(std::atof(fps_text_), 0.0, 1000.0);
        const bool best = !opts.empty() && std::fabs(v - opts[0].fps) < 0.005;
        set_target(v, best ? opts[0].mode : Mode::Precision);
    }

    // Suggestions for this display. The first one is the recommendation.
    float y = 204 * S();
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
        const ImVec2 sp = ImGui::GetCursorScreenPos();
        if (ui::Segmented("caps", &sel, names, n, w)) set_target(opts[sel].fps, opts[sel].mode);
        // The recommendation carries a small mark.
        dl->AddCircleFilled(ImVec2(sp.x + 12 * S(), sp.y + 17 * S()), 2.5f * S(), p ? col::accent : col::faint);
        ImGui::EndDisabled();
        y += 46 * S();
    }
    int nth = 1;
    const CapFit fit = cap_fit(dc, target, &nth);
    const std::string hz = num(std::round(dc.hz));
    const bool rec = !opts.empty() && std::fabs(target - opts[0].fps) < 0.02;
    std::string why;
    switch (fit) {
        case CapFit::VrrBest: why = "Recommended for your " + hz + " Hz VRR display. Just under its limit, so motion stays smooth and input delay low."; break;
        case CapFit::VrrInRange: why = "Your display will refresh " + num(target) + " times a second, in step with the game."; break;
        case CapFit::VrrRepeated: why = "Below your display's VRR range, so it shows each frame " + std::to_string(nth) + " times."; break;
        case CapFit::VrrCeiling: why = "Very close to " + hz + " Hz, where VRR can drop out. " + num(opts.empty() ? 0 : opts[0].fps) + " is safer."; break;
        case CapFit::AboveRefresh: why = "More than your " + hz + " Hz display can show. Expect tearing or extra delay."; break;
        case CapFit::EveryRefresh: why = rec ? "Recommended for your " + hz + " Hz display. One frame per refresh, a hair slower to avoid V-Sync delay." : "One frame per refresh."; break;
        case CapFit::EveryNth: why = "One frame every " + std::to_string(nth) + " refreshes, so motion stays even."; break;
        case CapFit::Uneven: why = "Does not divide evenly into " + hz + " Hz, so motion can judder without VRR."; break;
        case CapFit::Uncapped: why = "No limit. Cadence only measures."; break;
        case CapFit::Unknown: break;
    }
    centred(cx, y, w - 16 * S(), col::dim, why);
    y += 44 * S();

    // Bottom up: button, options, graph in what is left.
    const float by = H - 24 * S() - 46 * S();
    const int rows = 1 + (dc.vrr ? 1 : 0) + 1;
    const float rh = 54 * S(), card_y = by - 14 * S() - rh * rows;
    if (card_y - 12 * S() - y > 76 * S()) draw_simple_graph(ImVec2(x, y), ImVec2(x + w, card_y - 12 * S()));

    dl->AddRectFilled(ImVec2(x, card_y), ImVec2(x + w, card_y + rh * rows), col::surface, 12 * S());
    float ry = card_y;
    auto row = [&](const char* title, const std::string& sub, float right_w) {
        if (ry > card_y) ui::hline(ImVec2(x + 16 * S(), ry), w - 32 * S());
        const float mw = w - 32 * S() - right_w - 10 * S();
        ui::text_fit(ImVec2(x + 16 * S(), ry + 8 * S()), mw, ui::body(), p || ry == card_y ? col::text : col::faint, title);
        ui::text_fit(ImVec2(x + 16 * S(), ry + 29 * S()), mw, ui::small_(), col::dim, sub.c_str());
        ry += rh;
    };
    {   // VRR: is it really on in this game?
        const VrrStatus v = vrr_status();
        ImGui::SetCursorPos(ImVec2(x, card_y));
        if (ImGui::InvisibleButton("##vrr", ImVec2(w, rh))) ImGui::OpenPopup("display");
        const float t = ui::approach(ImGui::GetItemID(), ImGui::IsItemHovered() || ImGui::IsPopupOpen("display") ? 1.0f : 0.0f);
        dl->AddRectFilled(ImVec2(x, card_y), ImVec2(x + w, card_y + rh), ui::alpha(IM_COL32(255, 255, 255, 10), t), 12 * S());
        ui::Tip(v.detail.c_str());
        const float cy = card_y + rh * 0.5f;
        const ImU32 c = vrr_color(v.level);
        const float lw = ui::measure(ui::semibold(), v.label.c_str()).x, pw = lw + 34 * S(), px = x + w - 38 * S() - pw;
        dl->AddRectFilled(ImVec2(px, cy - 14 * S()), ImVec2(px + pw, cy + 14 * S()), ui::alpha(c, 0.14f), 14 * S());
        dl->AddCircleFilled(ImVec2(px + 14 * S(), cy), 3.5f * S(), c);
        ui::text_at(ImVec2(px + 23 * S(), cy - ui::semibold()->FontSize * 0.5f - S()), ui::semibold(), v.level ? c : col::text, v.label.c_str());
        dl->AddText(ui::icons(), 11 * S(), ImVec2(x + w - 26 * S(), cy - 4 * S()), col::dim, icon::down);
        const auto* d = game_display();
        row(d && !d->monitor.empty() ? u8(d->monitor).c_str() : "Display",
            hz + " Hz" + (dc.range.valid() ? ", VRR " + num(dc.range.min_hz) + "\xE2\x80\x93" + num(dc.range.max_hz) : ""), pw + 26 * S());
        ImGui::SetNextWindowPos(ImVec2(x + w, card_y - 6 * S()), 0, ImVec2(1, 1));
        draw_display_popup();
    }
    auto toggle_row = [&](const char* id, const char* title, const char* sub, bool* v, const char* tip) {
        ImGui::SetCursorPos(ImVec2(x + w - 56 * S(), ry + (rh - 22 * S()) * 0.5f));
        bool none = false;
        const bool hit = ui::Toggle(id, p ? v : &none, p != nullptr);
        ui::Tip(tip);
        row(title, sub, 44 * S());
        return hit && p;
    };
    if (dc.vrr && toggle_row("steady", "Reduce VRR flicker", "Holds a rate the game can keep, so refresh stays even.", p ? &p->steady : nullptr,
                             "OLED screens shift slightly in brightness when their refresh rate swings. When a game cannot hold the "
                             "target, Cadence lowers the limit to a rate it can hold, and raises it again when there is room. "
                             "Flicker in loading screens and menus can remain."))
        changed();
    if (toggle_row("auto", "Limit automatically", "Starts whenever this game runs.", p ? &p->auto_attach : nullptr, "Cadence must be running, for example in the system tray."))
        save_profiles_now();

    // One button, always the next sensible step.
    ImGui::SetCursorPos(ImVec2(x, by));
    const ImVec2 bs(w, 46 * S());
    const bool running = p && running_pid(*p) != 0;
    if (job_) ui::Button("##go", nullptr, job_->launch ? "Starting" : "Connecting", Kind::Plain, bs, false);
    else if (!p) {
        if (ui::Button("##go", nullptr, "Choose a game", Kind::Primary, bs)) open_target_ = true;
    } else if (live()) {
        const bool on = session_->shared().status.effective_fps > 0 && p->pacer.mode != Mode::Off;
        if (!on) { if (ui::Button("##go", nullptr, "Start", Kind::Primary, bs, fps_box_ > 0)) apply(); }
        else if (!applied()) { if (ui::Button("##go", nullptr, "Apply", Kind::Primary, bs)) apply(); }
        else if (ui::Button("##go", nullptr, "Stop", Kind::Plain, bs)) stop_limiter();
    } else if (session_) {
        if (ui::Button("##go", nullptr, "Switch to this game", Kind::Primary, bs, running)) { close_session(); apply(); }
        ui::Tip(running ? "Disconnects from the other game first. Its limit stays on." : "This game is not running.");
    } else if (running) {
        if (ui::Button("##go", nullptr, "Start", Kind::Primary, bs) || enter) apply();
    } else if (!p->path.empty()) {
        if (ui::Button("##go", icon::play, "Launch game", Kind::Primary, bs)) launch_selected();
    } else if (p->auto_attach) {
        ui::Button("##go", nullptr, "Waiting for the game", Kind::Plain, bs, false);
    } else if (ui::Button("##go", nullptr, "Start when the game opens", Kind::Primary, bs)) apply();
}

void App2::draw_simple_graph(ImVec2 a, ImVec2 b) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, col::surface, 12 * S());
    // The history empties whenever settings are applied, while the last figures are still shown.
    const bool on = live() && live_.valid && session_->recent().size() > 2;
    if (!on) {
        const float cy = (a.y + b.y) * 0.5f;
        ui::hline(ImVec2(a.x + 16 * S(), cy + 16 * S()), b.x - a.x - 32 * S());
        centred((a.x + b.x) * 0.5f, cy - 12 * S(), b.x - a.x - 32 * S(), col::dim, live() ? "Waiting for frames." : "Your frame times appear here while you play.");
        return;
    }
    // Live figures on one baseline: what the game runs at now.
    const float base = a.y + 36 * S();
    auto figure = [&](float x, const std::string& v, const char* unit, bool right) {
        const float vw = ui::measure(ui::num_l(), v.c_str()).x, uw = ui::measure(ui::small_(), unit).x;
        if (right) x -= vw + 5 * S() + uw;
        ui::text_at(ImVec2(x, base - ui::num_l()->Ascent), ui::num_l(), col::text, v.c_str());
        ui::text_at(ImVec2(x + vw + 5 * S(), base - ui::small_()->Ascent), ui::small_(), col::dim, unit);
    };
    figure(a.x + 16 * S(), num(live_.fps, "%.0f"), "FPS now", false);
    figure(b.x - 16 * S(), num(live_.frametime, "%.2f"), "ms", true);

    const float top = base + 12 * S(), bot = b.y - 12 * S(), left = a.x + 16 * S(), pw = b.x - a.x - 32 * S();
    if (bot - top < 16 * S()) return;
    const auto& rec = session_->recent();
    const double f = session_->qpc_freq(), span = 10.0, eff = session_->shared().status.effective_fps;
    const double mid = eff > 0 ? 1000.0 / eff : live_.frametime;
    const int64_t from = rec.back().present_start - static_cast<int64_t>(span * f);
    size_t i = std::lower_bound(rec.begin(), rec.end(), from, [](const proto::FrameRecord& r, int64_t t) { return r.present_start < t; }) - rec.begin();
    auto ys = [&](double ms) { return bot - static_cast<float>(std::clamp(ms / (mid * 2), 0.0, 1.0)) * (bot - top); };
    // One point per pixel column, keeping each column's worst frame.
    std::vector<ImVec2> pts;
    int column = -1;
    for (i = std::max<size_t>(i, 1); i < rec.size(); i++) {
        const float px = left + static_cast<float>((rec[i].present_start - from) / (span * f)) * pw;
        const float py = ys((rec[i].present_start - rec[i - 1].present_start) * 1e3 / f);
        if (static_cast<int>(px) != column) { pts.emplace_back(px, py); column = static_cast<int>(px); }
        else pts.back().y = std::min(pts.back().y, py);
    }
    if (pts.size() < 2) return;
    ui::fill_under(dl, pts, bot, ys(mid), ui::alpha(col::frametime, 0.22f));
    for (size_t k = 1; k < pts.size(); k++) dl->AddLine(pts[k - 1], pts[k], col::frametime, 1.75f * S());
}

}  // namespace cadence::app2
