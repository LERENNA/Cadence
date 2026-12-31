// The live view: title strip, game + target, readouts, graph, toolbar, statistics.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include "app2.h"
#include "glass.h"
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

constexpr double kPresets[] = {30, 40, 60, 90, 120, 144};
constexpr float kWideView = 640;  // content width (unscaled) from which the range control fits above the graph
const float kSpans[] = {5, 10, 30, 60};
const char* const kSpanNames[] = {"5 s", "10 s", "30 s", "60 s"};

std::string fmt(const char* f, double v) {
    char b[64];
    std::snprintf(b, sizeof b, f, v);
    return b;
}

std::string lower(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return s;
}

RECT to_rect(ImVec2 a, ImVec2 b) {
    return {static_cast<LONG>(a.x), static_cast<LONG>(a.y), static_cast<LONG>(b.x), static_cast<LONG>(b.y)};
}

void begin_menu_style() {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8 * S(), 8 * S()));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
}
void end_menu_style() { ImGui::PopStyleVar(2); }

}  // namespace

// ================================================================ frame
unsigned App2::frame_interval() const {
    if (ui::animating() || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) return 8;
    if (session_ || measuring_ || job_) return GetForegroundWindow() == hwnd_ ? 16 : 33;  // lighter while the game has focus
    if (!notes_.empty()) return 100;
    return 500;
}

App2::Hit App2::hit_test(POINT p) const {
    if (p.y < 0 || p.y >= strip_h_) return Hit::Client;
    if (PtInRect(&max_btn_, p)) return Hit::Maximize;
    for (const RECT& r : strip_controls_) if (PtInRect(&r, p)) return Hit::Client;
    return Hit::Drag;
}

void App2::draw() {
    ui::begin_frame();
    poll_job();
    // Debounced auto-save of profile edits.
    if (dirty_ && GetTickCount64() - dirty_at_ > 600) save_profiles_now();
    if (session_ && !session_->alive()) {
        notify(u8(session_->exe()) + " closed");
        close_session();
    }
    if (session_) session_->poll();
    refresh_stats();
    if (const auto* d = game_display()) vrr_.watch(d->gdi_name, session_ ? session_->pid() : 0);
    if (dismiss_popups_) { ImGui::ClosePopupsOverWindow(nullptr, false); dismiss_popups_ = false; }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("Cadence", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                         ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    glass::ambient(ImGui::GetWindowDrawList(), vp->Size, col::bg, ui::dark(), S());
    draw_titlebar();
    if (page_ != Page::Main) draw_settings();
    else if (cfg_.advanced) draw_main();
    else draw_simple();
    draw_single_player_prompt();
    draw_toasts();
    ImGui::End();
}

// Asked once per game that ships with anti-cheat which is not running.
void App2::draw_single_player_prompt() {
    if (ask_exe_.empty()) return;
    Profile* p = profiles_.find(ask_exe_);
    if (!p) { ask_exe_.clear(); return; }
    if (!ImGui::IsPopupOpen("single_player")) ImGui::OpenPopup("single_player");
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float w = std::min(400 * S(), vp->Size.x - 40 * S()), pad = 22 * S();
    ImGui::SetNextWindowPos(ImVec2(vp->Size.x * 0.5f, vp->Size.y * 0.46f), 0, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(w, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 24 * S());
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 24 * S());
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 10 * S()));
    if (ImGui::BeginPopupModal("single_player", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
        ui::popup_glass();
        ImGui::PushFont(ui::semibold());
        ImGui::PushTextWrapPos(0);
        ImGui::TextUnformatted(("Playing " + display_name(*p) + " in single player?").c_str());
        ImGui::PopTextWrapPos();
        ImGui::PopFont();
        ui::Dim("This game comes with %s for online play. It is not running now, so Cadence can limit the game.", ask_product_.c_str());
        ui::Dim("Do not go online while Cadence is active: you could be banned. Close the game first, then start it again for online play.");
        ImGui::Dummy(ImVec2(0, 2 * S()));
        const float bw = (w - pad * 2 - 10 * S()) * 0.5f;
        bool close = false, yes = false;
        if (ui::Button("##no", nullptr, "Cancel", Kind::Plain, ImVec2(bw, 40 * S()))) close = true;
        ImGui::SameLine(0, 10 * S());
        if (ui::Button("##yes", nullptr, "Yes, single player", Kind::Primary, ImVec2(bw, 40 * S()))) close = yes = true;
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) close = true;
        if (close) { ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
        if (close) {
            const std::string exe = ask_exe_;
            ask_exe_.clear();
            if (yes) {
                p->single_player = true;
                save_profiles_now();
                if (DWORD pid = running_pid(*p); pid && !session_) start_attach(pid, win::to_wide(exe));
            }
        }
    }
    ImGui::PopStyleVar(4);
}

// ================================================================ title strip
void App2::draw_titlebar() {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float W = ImGui::GetWindowWidth(), h = 44 * S(), bw = 44 * S();
    strip_h_ = static_cast<long>(h);
    strip_controls_.clear();
    auto claim = [&] { strip_controls_.push_back(to_rect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax())); };
    if (page_ == Page::Settings) {
        ImGui::SetCursorPos(ImVec2(12 * S(), 4 * S()));
        if (ui::Button("##back", icon::back, nullptr, Kind::Ghost)) { page_ = Page::Main; if (dirty_) save_profiles_now(); }
        claim();
        ui::Tip("Back (Esc)");
        ui::text_at(ImVec2(56 * S(), (h - ui::semibold()->FontSize) * 0.5f), ui::semibold(), col::text, "Settings");
    } else {
        ui::logo(ImVec2(31 * S(), h * 0.5f), 20 * S(), col::text);
        ui::text_at(ImVec2(49 * S(), (h - ui::semibold()->FontSize) * 0.5f), ui::semibold(), col::text, "Cadence");
    }
    // Window buttons.
    const bool zoomed = IsZoomed(hwnd_);
    const char* glyphs[] = {icon::win_min, zoomed ? icon::win_restore : icon::win_max, icon::win_close};
    for (int i = 0; i < 3; i++) {
        const ImVec2 a(W - bw * (3 - i), 0), b(a.x + bw, h);
        ImGui::SetCursorPos(a);
        ImGui::PushID(i);
        ImGui::PushItemFlag(ImGuiItemFlags_NoTabStop, true);
        const bool pressed = ImGui::InvisibleButton("caption", ImVec2(b.x - a.x, b.y));
        ImGui::PopItemFlag();
        const float t = ui::approach(ImGui::GetItemID(), ImGui::IsItemHovered() ? 1.0f : 0.0f);
        ImGui::PopID();
        dl->AddRectFilled(a, b, i == 2 ? ui::alpha(IM_COL32(214, 48, 38, 255), t) : ui::alpha(col::veil, 0.09f * t));
        ImFont* f = ui::icons();
        const float sz = 10.5f * S();
        const ImVec2 ts = f->CalcTextSizeA(sz, FLT_MAX, 0, glyphs[i]);
        dl->AddText(f, sz, ImVec2(std::floor((a.x + b.x - ts.x) * 0.5f), std::floor((b.y - ts.y) * 0.5f)),
                    ui::mix(col::dim, i == 2 ? IM_COL32(255, 255, 255, 255) : col::text, t), glyphs[i]);
        // Posted, not sent: these start window-manager work that must not run inside a frame.
        if (pressed) PostMessageW(hwnd_, WM_SYSCOMMAND, i == 0 ? SC_MINIMIZE : i == 1 ? (zoomed ? SC_RESTORE : SC_MAXIMIZE) : SC_CLOSE, 0);
        if (i == 1) max_btn_ = to_rect(a, b); else strip_controls_.push_back(to_rect(a, b));
    }
    float bx = W - bw * 3 - 6 * S();
    auto tool = [&](const char* id, const char* glyph, const char* tip) {
        bx -= 36 * S();
        ImGui::SetCursorPos(ImVec2(bx, 4 * S()));
        const bool hit = ui::Button(id, glyph, nullptr, Kind::Ghost);
        claim();
        ui::Tip(tip);
        return hit;
    };
    if (page_ == Page::Settings) {
        if (tool("##theme", ui::dark() ? icon::sun : icon::moon, ui::dark() ? "Light mode" : "Dark mode")) { cfg_.theme = ui::dark() ? 1 : 2; save_app_settings(); }
        if (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::IsAnyItemActive() && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
            page_ = Page::Main;
            if (dirty_) save_profiles_now();
        }
        return;
    }
    if (tool("##settings", icon::gear, "Settings")) page_ = Page::Settings;
    if (tool("##theme", ui::dark() ? icon::sun : icon::moon, ui::dark() ? "Light mode" : "Dark mode")) { cfg_.theme = ui::dark() ? 1 : 2; save_app_settings(); }
    if (tool("##overlay", icon::overlay, cfg_.overlay.mode ? "Overlay is on" : "Show FPS and lows while you play")) ImGui::OpenPopup("overlay");
    {
        const RECT r = strip_controls_.back();
        if (cfg_.overlay.mode) dl->AddCircleFilled(ImVec2((r.left + r.right) * 0.5f, r.bottom - 3.0f * S()), 2 * S(), col::accent);
        ImGui::SetNextWindowPos(ImVec2(static_cast<float>(r.right), r.bottom + 6 * S()), 0, ImVec2(1, 0));
        draw_overlay_popup();
    }
    if (cfg_.advanced) {
        if (tool("##pin", cfg_.always_on_top ? icon::pinned : icon::pin, cfg_.always_on_top ? "Staying on top of other windows. Click to turn off." : "Keep on top of your game"))
            set_always_on_top(!cfg_.always_on_top);
        const RECT r = strip_controls_.back();
        const float mx = (r.left + r.right) * 0.5f;
        if (cfg_.always_on_top) dl->AddCircleFilled(ImVec2(mx, r.bottom - 3.0f * S()), 2 * S(), col::accent);
    }
    // View switch, in the middle of the window.
    const char* views[] = {"Simple", "Advanced"};
    int view = cfg_.advanced ? 1 : 0;
    const float vw = 178 * S(), vx = std::floor((W - vw) * 0.5f);
    ImGui::SetCursorPos(ImVec2(vx, 5 * S()));
    const bool switched = ui::Segmented("view", &view, views, 2, vw);
    strip_controls_.push_back(to_rect(ImVec2(vx, 5 * S()), ImVec2(vx + vw, 39 * S())));
    if (switched) set_view(view == 1);
}

// ================================================================ live view
void App2::draw_main() {
    sync_fps_box();
    const float W = ImGui::GetWindowWidth(), H = ImGui::GetWindowHeight(), m = 24 * S(), w = W - m * 2;
    float y = 56 * S();
    draw_header(m, y, w);
    y += 58 * S();
    y += draw_banners(m, y, w);
    y += 14 * S();
    draw_readouts(m, y, w);
    y += 90 * S();

    const float toolbar_y = H - 52 * S();
    // Statistics slide up from the toolbar. In a short window they take the graph's place instead of
    // squeezing both; the panel scrolls when its cells do not fit.
    const float open = ui::approach(ImGui::GetID("stats_open"), cfg_.stats_open ? 1.0f : 0.0f, 16.0f);
    const float room = toolbar_y - y - 8 * S();
    const float full = room > 310 * S() ? std::clamp(236 * S(), 0.0f, room - 150 * S()) : std::max(0.0f, room);
    const float stats_h = std::floor(full * open);
    const ImVec2 ga(m, y), gb(W - m, toolbar_y - 8 * S() - stats_h);
    if (gb.y - ga.y > 60 * S()) {
        ui::glass(ga, gb, 20 * S(), ui::Glass::Panel);
        draw_graph(ImVec2(ga.x + 18 * S(), ga.y + 14 * S()), ImVec2(gb.x - 10 * S(), gb.y - 8 * S()));
    }
    if (stats_h > 1) draw_stats(m + 4 * S(), toolbar_y - stats_h + 2 * S(), w - 8 * S(), stats_h - 6 * S());
    draw_toolbar(m, toolbar_y + 4 * S(), w);
}

std::string App2::status_text(bool* is_live) {
    Profile* p = selected();
    *is_live = false;
    if (job_) return job_->what;
    if (!p) return cfg_.advanced ? "Choose a game, set a frame rate, press Apply." : "Pick a game to get started.";
    if (live()) {
        const auto& st = session_->shared().status;
        if (st.effective_fps > 0) {
            *is_live = true;
            const Profile c = win::from_wire(session_->shared().config);
            if (c.steady && c.pacer.mode != Mode::RefreshAligned && st.effective_fps < c.effective_fps(st.refresh_hz_nominal) - 0.5)
                return "Holding " + fmt("%.0f", st.effective_fps) + " FPS, the rate this game can keep";
            return "Limiting to " + fmt("%.4g", std::round(st.effective_fps * 100) / 100) + " FPS";
        }
        return "Attached, not limiting";
    }
    if (session_) return "Connected to " + u8(session_->exe()) + ". Select it to see its graph.";
    if (running_pid(*p)) return cfg_.advanced ? "Running. Press Apply to start limiting." : "Running, not limited yet";
    if (p->auto_attach) return "Waiting for the game. The limit starts with it.";
    return cfg_.advanced ? "Not running. Apply arms the limit for the next launch." : "Not running";
}

// Game name with a chevron, opens the picker. x is the left edge (align 0) or the centre (align 0.5).
void App2::draw_target_button(float x, float y, float max_w, float align) {
    const Profile* p = selected();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const std::string name = p ? display_name(*p) : "Choose a game";
    const float tw = std::min(ui::measure(ui::title(), name.c_str()).x, max_w - 30 * S());
    x = std::floor(x - (tw + 24 * S()) * align);
    ImGui::SetCursorPos(ImVec2(x - 8 * S(), y));
    const bool open_picker = ImGui::InvisibleButton("##target", ImVec2(tw + 40 * S(), 36 * S())) || open_target_;
    open_target_ = false;
    const float t = ui::approach(ImGui::GetItemID(), ImGui::IsItemHovered() || ImGui::IsPopupOpen("target") ? 1.0f : 0.0f);
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    dl->AddRectFilled(a, b, ui::alpha(col::veil, 0.08f * t), 18 * S());
    ui::text_fit(ImVec2(x, a.y + (b.y - a.y - ui::title()->FontSize) * 0.5f - S()), tw + S(), ui::title(), col::text, name.c_str());
    dl->AddText(ui::icons(), 11 * S(), ImVec2(b.x - 22 * S(), (a.y + b.y) * 0.5f - 4 * S()), col::dim, icon::down);
    if (open_picker) {
        refresh_picker();
        search_[0] = 0;
        focus_search_ = true;
        ImGui::OpenPopup("target");
    }
    ImGui::SetNextWindowPos(ImVec2(align > 0 ? ImGui::GetWindowWidth() * 0.5f : x - 8 * S(), b.y + 6 * S()), 0, ImVec2(align, 0));
    draw_target_popup();
}

void App2::draw_header(float x, float y, float w) {
    Profile* p = selected();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float field_w = 176 * S(), apply_w = 112 * S(), h = 42 * S(), gap = 8 * S();
    const float left_w = w - field_w - apply_w - gap - 24 * S();

    draw_target_button(x, y - 4 * S(), left_w, 0);

    // Status line.
    bool is_live = false;
    const std::string status = status_text(&is_live);
    const float sy = y + 34 * S();
    const bool armed = !is_live && p && p->auto_attach && !session_;
    const ImVec2 dot(x + 4 * S(), sy + ui::small_()->FontSize * 0.5f + S());
    if (is_live) dl->AddCircleFilled(dot, 3.5f * S(), col::accent);
    else dl->AddCircle(dot, 3.5f * S(), armed ? col::accent : col::faint, 0, 1.4f * S());
    const VrrStatus v = vrr_status();
    const float vw = ui::measure(ui::small_(), v.label.c_str()).x + 16 * S();
    const float sw = ui::text_fit(ImVec2(x + 16 * S(), sy), left_w - 40 * S() - vw, ui::small_(), col::dim, status.c_str());
    // Is VRR really on in this game? Click for details.
    const float vx = x + 16 * S() + sw + 20 * S();
    ImGui::SetCursorPos(ImVec2(vx - 6 * S(), sy - 4 * S()));
    if (ImGui::InvisibleButton("##vrr", ImVec2(vw + 10 * S(), ui::small_()->FontSize + 9 * S()))) ImGui::OpenPopup("display");
    const float vt = ui::approach(ImGui::GetItemID(), ImGui::IsItemHovered() || ImGui::IsPopupOpen("display") ? 1.0f : 0.0f);
    dl->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), ui::alpha(col::veil, 0.08f * vt), 12 * S());
    const float vb = ImGui::GetItemRectMax().y;
    ui::Tip(v.detail.c_str());
    dl->AddCircleFilled(ImVec2(vx + 3 * S(), sy + ui::small_()->FontSize * 0.5f + S()), 3 * S(), vrr_color(v.level));
    ui::text_at(ImVec2(vx + 12 * S(), sy), ui::small_(), v.level >= 2 ? vrr_color(v.level) : col::dim, v.label.c_str());
    ImGui::SetNextWindowPos(ImVec2(vx - 6 * S(), vb + 6 * S()));
    draw_display_popup();

    // Target field + primary action.
    const float fx = x + w - apply_w - gap - field_w;
    ImGui::SetCursorPos(ImVec2(fx, y));
    const bool vrr = p && p->pacer.mode == Mode::VrrOptimized;
    const ImVec2 fa(fx, y), fb(fx + field_w, y + h);
    const bool fhov = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(fa, fb);
    dl->AddRectFilled(fa, fb, ui::mix(col::surface, col::surface_hi, ui::approach(ImGui::GetID("fieldbg"), fhov && !vrr ? 1.0f : 0.0f)), h * 0.5f);
    const float unit_w = ui::measure(ui::small_(), "FPS").x, drop_w = vrr ? 16 * S() : 34 * S();
    bool enter = false;
    ImGui::PushFont(ui::num_l());
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(18 * S(), (h - ui::num_l()->FontSize) * 0.5f + S()));
    for (int c : {ImGuiCol_FrameBg, ImGuiCol_FrameBgHovered, ImGuiCol_FrameBgActive}) ImGui::PushStyleColor(c, 0u);
    ImGui::SetNextItemWidth(field_w - unit_w - drop_w - 4 * S());
    if (vrr) {
        std::string cap = fmt("%.2f", p->effective_fps(display_hz()));
        ImGui::InputText("##fpsv", cap.data(), cap.size() + 1, ImGuiInputTextFlags_ReadOnly);
    } else {
        ImGui::InputDouble("##fps", &fps_box_, 0, 0, "%g");
        enter = ImGui::IsItemDeactivated() && (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter));
        fps_box_ = std::clamp(fps_box_, 0.0, 1000.0);
    }
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar();
    ImGui::PopFont();
    ui::Tip(vrr ? "VRR optimized: the cap follows your display. Adjust the headroom in Settings, Pacing."
                : "Target frame rate. 0 means uncapped, fractions like 59.94 work. Press Enter to apply.");
    ui::text_at(ImVec2(fb.x - drop_w - unit_w, y + (h - ui::small_()->FontSize) * 0.5f + S()), ui::small_(), col::dim, "FPS");
    if (!vrr) {
        ImGui::SetCursorPos(ImVec2(fb.x - drop_w, y));
        if (ImGui::InvisibleButton("##presets", ImVec2(drop_w, h))) ImGui::OpenPopup("presets");
        const float pt = ui::approach(ImGui::GetItemID(), ImGui::IsItemHovered() || ImGui::IsPopupOpen("presets") ? 1.0f : 0.0f);
        dl->AddText(ui::icons(), 10 * S(), ImVec2(fb.x - drop_w + 10 * S(), y + h * 0.5f - 4 * S()), ui::mix(col::dim, col::text, pt), icon::down);
        ui::Tip("Common frame rates");
        ImGui::SetNextWindowPos(ImVec2(fa.x, fb.y + 6 * S()));
        draw_presets_popup();
    }
    if (enter) apply();

    ImGui::SetCursorPos(ImVec2(x + w - apply_w, y));
    const ImVec2 bs(apply_w, h);
    if (job_) ui::Button("##apply", nullptr, "Working", Kind::Plain, bs, false);
    else if (!applied()) { if (ui::Button("##apply", nullptr, "Apply", Kind::Primary, bs, p != nullptr)) apply(); }
    else if (live()) {
        const bool on = p->pacer.mode != Mode::Off;
        if (ui::Button("##apply", nullptr, "Stop", Kind::Plain, bs, on)) stop_limiter();
        ui::Tip(on ? "Remove the limit. Cadence keeps measuring." : "Nothing to stop: this game runs uncapped.");
    } else {
        if (ui::Button("##apply", nullptr, "Disarm", Kind::Plain, bs)) { p->auto_attach = false; save_profiles_now(); }
        ui::Tip("Armed for the next launch. Click to stop waiting for this game.");
    }
}

void App2::draw_overlay_popup() {
    begin_menu_style();
    if (ImGui::BeginPopup("overlay")) {
        ui::popup_glass();
        auto& o = cfg_.overlay;
        static const ui::Option items[] = {{"Off", "Nothing on top of your game."},
                                           {"In-game overlay", "In a corner of the game. Clicks go through to the game."},
                                           {"Mini window", "Always on top. Drag it anywhere, also to another screen."}};
        const float w = std::min(392 * S(), ImGui::GetMainViewport()->Size.x - 60 * S());
        int mode = o.mode;
        if (ui::Options("mode", &mode, items, 3, w)) {
            if (o.mode) o.last_mode = o.mode;
            o.mode = mode;
            if (mode) o.last_mode = mode;
            save_app_settings();
        }
        auto row = [&](const char* label, const char* id, int* v, const char* const* names, int n) {
            ImGui::Dummy(ImVec2(0, 4 * S()));
            const ImVec2 p = ImGui::GetCursorScreenPos();
            ui::text_at(ImVec2(p.x + 12 * S(), p.y + (34 * S() - ui::small_()->FontSize) * 0.5f), ui::small_(), col::dim, label);
            ImGui::SetCursorScreenPos(ImVec2(p.x + 76 * S(), p.y));
            if (ui::Segmented(id, v, names, n, w - 84 * S())) save_app_settings();
            ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + 34 * S()));
        };
        if (o.mode) {
            static const char* const looks[] = {"One line", "With graph"};
            static const char* const sizes[] = {"Small", "Medium", "Large"};
            static const char* const corners[] = {"Top left", "Top right", "Low left", "Low right"};
            row("Look", "look", &o.graph, looks, 2);
            row("Size", "size", &o.size, sizes, 3);
            if (o.mode == overlay::OnGame) row("Corner", "corner", &o.corner, corners, 4);
        }
        ImGui::Dummy(ImVec2(0, 6 * S()));
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ui::text_at(ImVec2(p.x + 12 * S(), p.y), ui::small_(), col::dim, "Ctrl+Alt+O shows or hides it while you play.");
        ImGui::Dummy(ImVec2(w, ui::small_()->FontSize + 4 * S()));
        ImGui::EndPopup();
    }
    end_menu_style();
}

void App2::draw_presets_popup() {
    begin_menu_style();
    if (ImGui::BeginPopup("presets")) {
        ui::popup_glass();
        const float bw = 62 * S(), bh = 36 * S(), g = 4 * S();
        const ImVec2 o = ImGui::GetCursorScreenPos();
        for (int i = 0; i < 6; i++) {
            ImGui::SetCursorScreenPos(ImVec2(o.x + (i % 3) * (bw + g), o.y + (i / 3) * (bh + g)));
            const std::string s = fmt("%g", kPresets[i]);
            if (ui::Button(s.c_str(), nullptr, s.c_str(), std::fabs(fps_box_ - kPresets[i]) < 1e-6 ? Kind::Plain : Kind::Ghost, ImVec2(bw, bh))) {
                fps_box_ = kPresets[i];
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::SetCursorScreenPos(ImVec2(o.x, o.y + 2 * (bh + g)));
        if (ui::Button("uncapped", nullptr, "Uncapped", fps_box_ == 0 ? Kind::Plain : Kind::Ghost, ImVec2(bw * 3 + g * 2, bh))) {
            fps_box_ = 0;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    end_menu_style();
}

void App2::draw_target_popup() {
    begin_menu_style();
    if (ImGui::BeginPopup("target")) {
        ui::popup_glass();
        // Live: the list refreshes every 2 s while open (a game started meanwhile shows up).
        if (GetTickCount64() - picker_at_ > 2000) refresh_picker();
        const float w = std::min(460 * S(), ImGui::GetMainViewport()->Size.x - 48 * S());
        const float list_h = std::clamp(ImGui::GetMainViewport()->Size.y - 260 * S(), 140 * S(), 400 * S());
        if (focus_search_) { ImGui::SetKeyboardFocusHere(); focus_search_ = false; }
        ui::TextField("##search", search_, sizeof search_, w, "Search games and running programs");
        const bool enter = ImGui::IsItemDeactivated() && ImGui::IsKeyPressed(ImGuiKey_Enter);
        ImGui::Dummy(ImVec2(0, 6 * S()));
        const std::string q = lower(search_);
        auto match = [&](const std::string& a, const std::string& b) {
            return q.empty() || lower(a).find(q) != std::string::npos || lower(b).find(q) != std::string::npos;
        };
        bool first = true, done = false;
        // Enter picks the first match.
        auto row = [&](const char* id, const char* title, const char* sub, const char* right, bool sel, bool dot) {
            const float rw = ImGui::GetContentRegionAvail().x - 4 * S();
            const bool hit = ui::ListRow(id, title, sub, right, sel, dot, rw) || (first && enter && !q.empty());
            first = false;
            return hit && !done;
        };
        auto header = [&](const char* text) {
            const ImVec2 p = ImGui::GetCursorScreenPos();
            ui::text_at(ImVec2(p.x + 12 * S(), p.y + 9 * S()), ui::small_(), col::dim, text);
            ImGui::Dummy(ImVec2(1, 32 * S()));
        };
        ImGui::BeginChild("##list", ImVec2(w, list_h));
        bool head = false;
        for (int i = 0; i < static_cast<int>(profiles_.profiles.size()) && !done; i++) {
            auto& pr = profiles_.profiles[i];
            if (!match(pr.name, pr.exe)) continue;
            if (!head) { header("Your games"); head = true; }
            const bool running = running_pid(pr) != 0;
            if (row(("p" + std::to_string(i)).c_str(), display_name(pr).c_str(), pr.exe.c_str(), running ? "running" : nullptr, i == sel_, running)) {
                select(i);
                done = true;
            }
        }
        const char* headers[] = {"Open windows", "Background programs", "Windows"};
        bool any = head;
        for (int group = 0; group < 3 && !done; group++) {
            head = false;
            for (size_t i = 0; i < picker_.size() && !done; i++) {
                const auto& e = picker_[i];
                const int g = e.has_window ? 0 : (e.system ? 2 : 1);
                const std::string exe = u8(e.exe), title = u8(e.title);
                if (g != group || profiles_.find(exe) || !match(exe, title)) continue;
                if (!head) { header(headers[group]); head = any = true; }
                if (row(("r" + std::to_string(e.pid)).c_str(), exe.c_str(), title.c_str(), nullptr, false, false)) {
                    const std::wstring ex = e.exe;
                    select_exe(ex, e.pid);
                    done = true;
                } else if (!e.path.empty()) ui::Tip(u8(e.path).c_str());
            }
        }
        if (!any) header("Nothing matches. Browse for the game's .exe instead.");
        ImGui::EndChild();
        ImGui::Dummy(ImVec2(0, 6 * S()));
        ui::hline(ImGui::GetCursorScreenPos(), w);
        ImGui::Dummy(ImVec2(0, 6 * S()));
        if (ui::Button("browse", icon::folder, "Browse for a game", Kind::Ghost)) { done = true; ImGui::CloseCurrentPopup(); browse_for_game(); }
        const std::string count = std::to_string(picker_.size()) + " programs running";
        const ImVec2 ls = ImGui::GetItemRectMin();
        ui::text_at(ImVec2(ls.x + w - ui::measure(ui::small_(), count.c_str()).x - 8 * S(), ls.y + 10 * S()), ui::small_(), col::dim, count.c_str());
        if (done) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    end_menu_style();
}

// Conditions the hook observed. They stay while true, so they sit in the layout (toasts do not).
float App2::draw_banners(float x, float y, float w) {
    if (!live()) return 0;
    const auto& st = session_->shared().status;
    const Profile cfg = win::from_wire(session_->shared().config);
    struct B { int sev; const char* text; };
    std::vector<B> bs;
    if (st.init_state == proto::kInitFailed) bs.push_back({2, "Could not hook this game. It may use Vulkan, OpenGL or D3D9, which Cadence does not support."});
    else if (st.init_state == proto::kInitHooked && st.presents == 0) bs.push_back({1, "No frames seen yet. Vulkan, OpenGL and D3D9 games are not supported."});
    if (st.api_flags & proto::kApiFrameGen) {
        const int fg = (st.api_flags >> proto::kApiFgShift) & 15;
        if (cfg.pacer.mode == Mode::FrameGen) { if (fg < 2) bs.push_back({0, "This game has frame generation, but it is off right now. The limit works like Precision until you turn it on."}); }
        else if (cfg.pacer.mode != Mode::Off) bs.push_back({0, "This game has frame generation. While you use it, pick the limiter type Frame generation."});
    }
    if (st.api_flags & proto::kApiReflexNone) bs.push_back({0, "NVIDIA Reflex is not available here. Cadence keeps input delay low with its own timing."});
    if (cfg.pacer.mode == Mode::RefreshAligned) {
        const auto rs = static_cast<RefreshState>(st.refresh_state);
        if (rs == RefreshState::Unstable) bs.push_back({1, "Refresh rate is not steady, so VRR is probably active. Using the precision limiter instead."});
        if (rs == RefreshState::NoSignal) bs.push_back({1, "No signal from the display's refresh. Using the precision limiter instead."});
        if (cfg.pacer.auto_offset && st.presents > 0 && !(st.api_flags & proto::kApiFrameStats))
            bs.push_back({1, "Windows gives no display feedback for this game, so the offset is not calibrated. Your manual offset is in use."});
        else if (cfg.pacer.auto_offset && st.presents > 0 && st.last_sync_interval == 0)
            bs.push_back({1, "The game runs without V-Sync: the offset moves the tear line, and calibration needs V-Sync."});
    }
    if (cfg.pacer.mode == Mode::VrrOptimized && st.last_sync_interval > 0)
        bs.push_back({0, "In-game V-Sync is on. With G-SYNC, prefer driver V-Sync on and in-game V-Sync off."});
    if (session_->lost() > 0) bs.push_back({0, "Some frame records were missed while this window was busy. Pacing in the game is not affected."});
    float h = 0;
    for (const B& b : bs) {
        ImGui::SetCursorPos(ImVec2(x, y + h + 6 * S()));
        ImGui::BeginChild(b.text, ImVec2(w, 0), ImGuiChildFlags_AutoResizeY);
        ui::Note(b.sev, b.text);
        ImGui::EndChild();
        h += ImGui::GetItemRectSize().y + 6 * S();
    }
    return h;
}

// ================================================================ readouts (they are the legend)
void App2::refresh_stats() {
    if (!session_) { live_ = {}; return; }
    if (stats_pid_ == session_->pid() && now_s() - stats_at_ < 0.25) return;
    stats_at_ = now_s();
    stats_pid_ = session_->pid();
    const auto& rec = session_->recent();
    const double f = session_->qpc_freq();
    live_ = {};
    if (rec.size() < 3) { sum_ = {}; return; }
    auto since = [&](double seconds) {
        const int64_t from = rec.back().present_start - static_cast<int64_t>(seconds * f);
        return std::lower_bound(rec.begin(), rec.end(), from, [](const proto::FrameRecord& r, int64_t t) { return r.present_start < t; });
    };
    std::vector<proto::FrameRecord> win(since(cfg_.graph_seconds), rec.end());
    sum_ = summarize_records(win, f, session_->shared().status.effective_fps);
    // Last second: FPS, frametime, frame start -> Present, display interval.
    size_t i0 = std::max<size_t>(1, since(1.0) - rec.begin());
    double ft = 0, lat = 0, disp = 0;
    size_t n = 0, nd = 0;
    uint32_t prev_id = 0;
    int64_t prev_q = 0;
    for (size_t i = i0; i < rec.size(); i++, n++) {
        ft += (rec[i].present_start - rec[i - 1].present_start) * 1e3 / f;
        lat += (rec[i].present_start - rec[i - 1].release) * 1e3 / f;
        if ((rec[i].flags & proto::kRecDisplayValid) && rec[i].display_present_id != prev_id) {
            if (prev_id && rec[i].display_present_id == prev_id + 1) { disp += (rec[i].display_qpc - prev_q) * 1e3 / f; nd++; }
            prev_id = rec[i].display_present_id;
            prev_q = rec[i].display_qpc;
        }
    }
    const int api = session_->shared().status.api_flags;
    const bool hidden = (api & proto::kApiReflexGame) || ((api >> proto::kApiFgShift) & 15) > 1;  // frame start not visible from Present
    if (n) live_ = {true, nd > 0, ft > 0 ? 1000.0 * n / ft : 0, ft / n, hidden ? 0 : lat / n, nd ? disp / nd : 0};
}

void App2::draw_readouts(float x, float y, float w) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool on = live() && live_.valid;
    const float base = y + 62 * S();  // common baseline of all figures
    auto figure = [&](float px, ImFont* f, const std::string& v, const char* unit, ImU32 c) {
        ui::text_at(ImVec2(px, base - f->Ascent), f, c, v.c_str());
        const float vw = ui::measure(f, v.c_str()).x;
        if (unit) ui::text_at(ImVec2(px + vw + 5 * S(), base - ui::small_()->Ascent), ui::small_(), col::dim, unit);
    };
    const std::string none = "\xE2\x80\x93";
    if (on) figure(x - 2 * S(), ui::num_xl(), fmt("%.0f", live_.fps), "FPS", col::text);
    else figure(x, ui::num_l(), none, "FPS", col::faint);

    // Series readouts double as the legend: click to show or hide the line.
    const bool vrr_on = vrr_status().level == 2;
    struct Series { const char* id; const char* label; ImU32 color; bool* show; std::string value; const char* tip; };
    Series ss[] = {
        {"ft", "Frametime", col::frametime, &cfg_.show_frametime, on ? fmt("%.2f", live_.frametime) : none,
         "Time between frames handed to Windows, averaged over the last second. Click to show or hide its line."},
        {"lat", "Latency", col::latency, &cfg_.show_latency, on && live_.latency > 0 ? fmt("%.1f", live_.latency) : none,
         "Frame start to Present: how old the frame's input is when it is submitted. It is not click-to-photon latency. Click to show or hide its line."},
        {"disp", "Display", col::display, &cfg_.show_display, on && live_.has_display ? fmt("%.2f", live_.display) : none,
         vrr_on ? "Not reliable while VRR is on: Windows reports display times as if the refresh rate were fixed. Judge smoothness by Frametime instead. Click to show or hide its line."
                : "Time between frames reaching the display, as reported by Windows. Not available in every game. Click to show or hide its line."},
    };
    const float seg_w = 176 * S();
    const bool wide = w > kWideView * S();
    const float x0 = x + 190 * S(), cw = std::min(132 * S(), (w - 190 * S() - (wide ? seg_w + 12 * S() : 0)) / 3);
    for (int i = 0; i < 3; i++) {
        Series& s = ss[i];
        const float px = x0 + cw * i;
        ImGui::SetCursorPos(ImVec2(px - 10 * S(), y + 8 * S()));
        if (ImGui::InvisibleButton(s.id, ImVec2(cw - 6 * S(), 62 * S()))) { *s.show = !*s.show; save_app_settings(); }
        const float t = ui::approach(ImGui::GetItemID(), ImGui::IsItemHovered() ? 1.0f : 0.0f);
        const float vis = ui::approach(ImGui::GetItemID() + 1, *s.show ? 1.0f : 0.0f);
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        dl->AddRectFilled(a, b, ui::alpha(col::veil, 0.06f * t), 14 * S());
        ui::Tip(s.tip);
        // Line key: solid when shown, a faint stub when hidden.
        const float ky = y + 22 * S();
        dl->AddRectFilled(ImVec2(px, ky - 1.25f * S()), ImVec2(px + (5 + 9 * vis) * S(), ky + 1.25f * S()), ui::mix(col::faint, s.color, vis), 1.25f * S());
        ui::text_at(ImVec2(px + 20 * S(), ky - ui::small_()->FontSize * 0.5f - S()), ui::small_(), col::dim, s.label);
        const bool has = s.value != none;
        figure(px, ui::num_l(), s.value, has ? "ms" : nullptr, has ? ui::mix(col::dim, col::text, vis) : col::faint);
    }
    // Time range of the graph and the statistics.
    if (wide) {
        ImGui::SetCursorPos(ImVec2(x + w - seg_w, base - 28 * S()));
        draw_span(seg_w);
    }
}

void App2::draw_span(float width) {
    int cur = 1;
    for (int i = 0; i < 4; i++) if (std::fabs(cfg_.graph_seconds - kSpans[i]) < 0.5f) cur = i;
    if (ui::Segmented("span", &cur, kSpanNames, 4, width)) { cfg_.graph_seconds = kSpans[cur]; stats_at_ = 0; save_app_settings(); }
}

// ================================================================ graph
void App2::draw_empty_state(ImVec2 p0, ImVec2 p1) {
    Profile* p = selected();
    const char *head, *sub;
    if (job_) { head = "Connecting"; sub = "The game may pause for a moment. This window stays usable."; }
    else if (!p) { head = "No game selected"; sub = "Pick one from the list, or start it first and find it under Open windows."; }
    else if (session_) { head = "Another game is connected"; sub = "Select it at the top to see its graph."; }
    else if (running_pid(*p)) { head = "Ready"; sub = "Press Apply to connect and start limiting."; }
    else { head = "Nothing to show yet"; sub = "Frame timing appears here while the game runs."; }
    const bool can_launch = p && !session_ && !job_ && !running_pid(*p) && !p->path.empty();
    const float block = 52 * S() + (can_launch ? 50 * S() : 0), cx = (p0.x + p1.x) * 0.5f;
    float y = (p0.y + p1.y - block) * 0.5f;
    const float hw = ui::measure(ui::semibold(), head).x, sw = std::min(ui::measure(ui::small_(), sub).x, p1.x - p0.x);
    ui::text_at(ImVec2(cx - hw * 0.5f, y), ui::semibold(), col::text, head);
    ui::text_fit(ImVec2(cx - sw * 0.5f, y + 24 * S()), p1.x - p0.x, ui::small_(), col::dim, sub);
    if (can_launch) {
        const float bw = ui::button_width(icon::play, "Launch game");
        ImGui::SetCursorScreenPos(ImVec2(cx - bw * 0.5f, y + 60 * S()));
        if (ui::Button("##launch", icon::play, "Launch game", Kind::Plain)) launch_selected();
    }
}

void App2::draw_graph(ImVec2 p0, ImVec2 p1) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float axis_h = 22 * S(), gutter = 46 * S();
    const float left = p0.x, right = p1.x - gutter, top = p0.y, bot = p1.y - axis_h, pw = right - left;
    if (bot - top < 40 * S() || pw < 60 * S()) return;

    const bool has = live() && session_->recent().size() > 2;
    if (!has) {
        draw_empty_state(ImVec2(p0.x, top), ImVec2(p1.x, bot));
        return;
    }

    const auto& rec = session_->recent();
    const double f = session_->qpc_freq(), span = cfg_.graph_seconds;
    const int64_t end = rec.back().present_start, from = end - static_cast<int64_t>(span * f);
    size_t i0 = std::lower_bound(rec.begin(), rec.end(), from, [](const proto::FrameRecord& r, int64_t t) { return r.present_start < t; }) - rec.begin();
    i0 = std::max<size_t>(i0, 1);
    const size_t n = rec.size() - i0;
    // Per frame: frametime (Present to Present), latency (frame start to Present), display interval
    // (reported by Windows, only for consecutive displayed presents). All in ms, one axis.
    std::vector<float> ft(n), lat(n), disp(n, NAN);
    uint32_t prev_id = 0;
    int64_t prev_q = 0;
    for (size_t k = 0; k < n; k++) {
        const auto &r = rec[i0 + k], &q = rec[i0 + k - 1];
        ft[k] = static_cast<float>((r.present_start - q.present_start) * 1e3 / f);
        lat[k] = static_cast<float>((r.present_start - q.release) * 1e3 / f);
        if ((r.flags & proto::kRecDisplayValid) && r.display_present_id != prev_id) {
            if (prev_id && r.display_present_id == prev_id + 1) disp[k] = static_cast<float>((r.display_qpc - prev_q) * 1e3 / f);
            prev_id = r.display_present_id;
            prev_q = r.display_qpc;
        }
    }
    if (live_.latency <= 0) std::fill(lat.begin(), lat.end(), NAN);  // not measurable with the game's own Reflex or frame generation
    // Scale: target in the middle, stretched for spikes up to 4x target.
    const double eff = session_->shared().status.effective_fps;
    double target = eff > 0 ? 1000.0 / eff : 0.0;
    if (target <= 0 && n) { std::vector<float> s = ft; std::nth_element(s.begin(), s.begin() + s.size() / 2, s.end()); target = s[s.size() / 2]; }
    if (target <= 0) target = 16.667;
    double want = target * 2.0;
    for (float v : ft) want = std::max(want, static_cast<double>(v) * 1.08);
    if (cfg_.show_display) for (float v : disp) if (!std::isnan(v)) want = std::max(want, static_cast<double>(v) * 1.08);
    want = std::min(want, target * 4.0);
    const double hi = ui::approach(ImGui::GetID("yscale"), static_cast<float>(want), 10.0f);
    auto ys = [&](double v) { return bot - static_cast<float>(std::clamp(v / hi, 0.0, 1.0)) * (bot - top); };
    auto xs = [&](size_t k) { return left + static_cast<float>((rec[i0 + k].present_start - from) / (span * f)) * pw; };

    // Grid and axis labels. The target gets its own, brighter rule.
    const float ty = ys(target), lh = ui::small_()->FontSize;
    double step = 0.5;
    for (double c : {0.5, 1.0, 2.0, 2.5, 5.0, 10.0, 20.0, 25.0, 50.0, 100.0, 200.0, 500.0}) { step = c; if (hi / c <= 5.0) break; }
    for (double v = 0; v <= hi + 1e-6; v += step) {
        const float gy = ys(v);
        ui::hline(ImVec2(left, gy), pw, col::grid);
        if (std::fabs(gy - ty) > lh * 1.1f || eff <= 0)
            ui::text_at(ImVec2(right + 10 * S(), gy - lh * 0.5f), ui::small_(), col::dim, fmt("%g", v).c_str());
    }
    if (eff > 0) {
        ui::hline(ImVec2(left, ty), pw, ui::alpha(col::veil, 0.26f));
        ui::text_at(ImVec2(right + 10 * S(), ty - lh * 0.5f), ui::small_(), col::text, fmt(target < 100 ? "%.2f" : "%.0f", target).c_str());
    }
    for (int i = 0; i <= 2; i++) {
        const std::string s = i == 2 ? "now" : fmt("\xE2\x88\x92%g s", span * (2 - i) / 2);
        const float sw = ui::measure(ui::small_(), s.c_str()).x;
        ui::text_at(ImVec2(left + pw * i / 2.0f - (i == 0 ? 0 : i == 1 ? sw * 0.5f : sw), bot + 6 * S()), ui::small_(), col::dim, s.c_str());
    }
    ui::text_at(ImVec2(right + 10 * S(), bot + 6 * S()), ui::small_(), col::dim, "ms");

    // One point per pixel column holding the column's maximum, so no spike is averaged away.
    auto curve = [&](const std::vector<float>& v) {
        std::vector<ImVec2> pts;
        int col_now = -1;
        float peak = 0;
        for (size_t k = 0; k < n; k++) {
            if (std::isnan(v[k])) continue;
            const float x = xs(k);
            const int c = static_cast<int>(x);
            if (c != col_now) { pts.emplace_back(x, ys(v[k])); col_now = c; peak = v[k]; }
            else if (v[k] > peak) { peak = v[k]; pts.back().y = ys(peak); }
        }
        return pts;
    };
    dl->PushClipRect(ImVec2(left, top - 2 * S()), ImVec2(right + 1, bot + 1), true);
    auto draw = [&](const std::vector<float>& v, ImU32 c, bool show, bool fill) {
        const float vis = ui::approach(ImGui::GetID(static_cast<int>(c)), show ? 1.0f : 0.0f);
        if (vis <= 0.01f) return;
        const auto pts = curve(v);
        if (pts.size() < 2) return;
        if (fill) ui::fill_under(dl, pts, bot, ty, ui::alpha(c, 0.20f * vis));
        // Segment by segment: a polyline averages normals at sharp corners, which thins spikes to nothing.
        const ImU32 lc = ui::alpha(c, vis);
        const float gap = std::max(3 * S(), static_cast<float>(0.12 / span) * pw);  // do not bridge missing data
        for (size_t i = 1; i < pts.size(); i++) if (pts[i].x - pts[i - 1].x <= gap) dl->AddLine(pts[i - 1], pts[i], lc, 1.75f * S());
    };
    draw(ft, col::frametime, cfg_.show_frametime, true);
    draw(lat, col::latency, cfg_.show_latency, false);
    draw(disp, col::display, cfg_.show_display, false);
    dl->PopClipRect();

    // Crosshair + tooltip: snaps to the nearest frame, lists every series.
    ImGui::SetCursorScreenPos(ImVec2(left, top));
    ImGui::PushItemFlag(ImGuiItemFlags_NoTabStop, true);
    ImGui::InvisibleButton("##graph", ImVec2(pw, bot - top));
    ImGui::PopItemFlag();
    if (!ImGui::IsItemHovered() || !n) return;
    const float mx = ImGui::GetIO().MousePos.x;
    const int64_t tq = from + static_cast<int64_t>((mx - left) / pw * span * f);
    size_t k = std::lower_bound(rec.begin() + i0, rec.end(), tq, [](const proto::FrameRecord& r, int64_t t) { return r.present_start < t; }) - rec.begin() - i0;
    if (k >= n) k = n - 1;
    if (k > 0 && std::fabs(xs(k - 1) - mx) < std::fabs(xs(k) - mx)) k--;
    const float hx = xs(k);
    if (std::fabs(hx - mx) > 40 * S()) return;  // before the first recorded frame
    dl->AddRectFilled(ImVec2(std::floor(hx), top), ImVec2(std::floor(hx) + std::max(1.0f, std::floor(S())), bot), ui::alpha(col::veil, 0.30f));
    struct R { const char* label; float v; ImU32 c; const char* f; };
    const R rows[] = {{"Frametime", ft[k], col::frametime, "%.3f ms"}, {"Latency", lat[k], col::latency, "%.2f ms"}, {"Display", disp[k], col::display, "%.3f ms"}};
    const bool shown[] = {cfg_.show_frametime, cfg_.show_latency, cfg_.show_display};
    for (int i = 0; i < 3; i++) if (shown[i] && !std::isnan(rows[i].v)) {
        dl->AddCircleFilled(ImVec2(hx, ys(rows[i].v)), 5.5f * S(), col::bg | IM_COL32_A_MASK);
        dl->AddCircleFilled(ImVec2(hx, ys(rows[i].v)), 3.5f * S(), rows[i].c);
    }
    const float tw = 176 * S(), rh = 22 * S(), th = 3 * rh + 40 * S();
    ImVec2 a(hx + 14 * S(), top + 8 * S());
    if (a.x + tw > right) a.x = hx - 14 * S() - tw;
    if (th > bot - top) a.y = top - (th - (bot - top)) * 0.5f;
    glass::Style gs;
    gs.tint = ui::dark() ? IM_COL32(34, 37, 43, 190) : IM_COL32(250, 251, 253, 200);
    gs.rim = ui::dark() ? 0.42f : 0.9f;
    gs.recapture = true;
    glass::panel(dl, a, ImVec2(a.x + tw, a.y + th), 14 * S(), gs, S());
    const std::string when = fmt("%.0f FPS", ft[k] > 0 ? 1000.0 / ft[k] : 0) + fmt(", %.2f s ago", (end - rec[i0 + k].present_start) / f);
    ui::text_at(ImVec2(a.x + 12 * S(), a.y + 9 * S()), ui::small_(), col::dim, when.c_str());
    for (int i = 0; i < 3; i++) {
        const float ry = a.y + 32 * S() + rh * i;
        dl->AddRectFilled(ImVec2(a.x + 12 * S(), ry + rh * 0.5f - 1.25f * S()), ImVec2(a.x + 22 * S(), ry + rh * 0.5f + 1.25f * S()), rows[i].c, S());
        ui::text_at(ImVec2(a.x + 30 * S(), ry + (rh - lh) * 0.5f), ui::small_(), col::dim, rows[i].label);
        const std::string v = std::isnan(rows[i].v) ? "\xE2\x80\x93" : fmt(rows[i].f, rows[i].v);
        ui::text_at(ImVec2(a.x + tw - 12 * S() - ui::measure(ui::small_(), v.c_str()).x, ry + (rh - lh) * 0.5f), ui::small_(), col::text, v.c_str());
    }
}

// ================================================================ toolbar
void App2::draw_toolbar(float x, float y, float w) {
    Profile* p = selected();
    const float menu_w = std::min(400 * S(), ImGui::GetMainViewport()->Size.x - 48 * S());
    // Left: pacing mode and wait placement.
    if (p) {
        static const ui::Option places[] = {
            {"Front edge", "Waits right before Present. Steadiest output, input up to one frame old. Like RTSS front edge."},
            {"Predictive", "Front-edge steadiness with less latency: learns the game's CPU time and releases it just in time."},
            {"Back edge", "Waits after Present. Lowest latency, but output follows the game's own jitter."}};
        int place = placement_to_ui(p->pacer.placement);
        auto menu = [&](const char* pop, const char* label, int* v, const ui::Option* items, int n, const char* tip) {
            const ImVec2 at = ImGui::GetCursorScreenPos();
            const bool open = ImGui::IsPopupOpen(pop);
            if (ui::MenuButton((std::string("##b") + pop).c_str(), label, open)) ImGui::OpenPopup(pop);
            if (!open) ui::Tip(tip);
            bool ch = false;
            begin_menu_style();
            ImGui::SetNextWindowPos(ImVec2(at.x, at.y - 8 * S()), 0, ImVec2(0, 1));
            if (ImGui::BeginPopup(pop)) {
                ui::popup_glass();
                if (ui::Options(pop, v, items, n, menu_w)) { ch = true; ImGui::CloseCurrentPopup(); }
                ImGui::EndPopup();
            }
            end_menu_style();
            return ch;
        };
        ImGui::SetCursorPos(ImVec2(x - 12 * S(), y));
        {
            const ImVec2 at = ImGui::GetCursorScreenPos();
            const bool open = ImGui::IsPopupOpen("type");
            if (ui::MenuButton("##btype", kModeNames[static_cast<int>(p->pacer.mode)], open)) ImGui::OpenPopup("type");
            if (!open) ui::Tip("Limiter type");
            begin_menu_style();
            ImGui::SetNextWindowPos(ImVec2(at.x, at.y - 8 * S()), 0, ImVec2(0, 1));
            if (ImGui::BeginPopup("type")) {
                ui::popup_glass();
                if (type_options(*p, std::min(460 * S(), ImGui::GetMainViewport()->Size.x - 48 * S()))) { mark_dirty(); ImGui::CloseCurrentPopup(); }
                ImGui::EndPopup();
            }
            end_menu_style();
        }
        if (p->pacer.mode == Mode::Precision || p->pacer.mode == Mode::VrrOptimized || p->pacer.mode == Mode::Reflex) {
            ImGui::SameLine(0, 2 * S());
            if (menu("place", kPlacementNames[place], &place, places, 3, "Where the limiter waits")) {
                p->pacer.placement = placement_from_ui(place);
                mark_dirty();
            }
        }
    }
    // Right: more, statistics, record.
    float rx = x + w - 36 * S() + 8 * S();
    ImGui::SetCursorPos(ImVec2(rx, y));
    if (ui::Button("##more", icon::more, nullptr, Kind::Ghost)) ImGui::OpenPopup("more");
    const ImVec2 mr = ImGui::GetItemRectMax(), mt = ImGui::GetItemRectMin();
    ui::Tip("More actions");
    begin_menu_style();
    ImGui::SetNextWindowPos(ImVec2(mr.x, mt.y - 8 * S()), 0, ImVec2(1, 1));
    if (ImGui::BeginPopup("more")) {
        ui::popup_glass();
        auto item = [&](const char* label, const char* right, bool enabled) {
            ImGui::BeginDisabled(!enabled);
            const bool r = ui::ListRow(label, label, nullptr, enabled ? right : nullptr, false, false, 236 * S(), 0, false);
            ImGui::EndDisabled();
            if (r) ImGui::CloseCurrentPopup();
            return r;
        };
        if (w <= kWideView * S()) {  // no room for the range control above the graph
            const ImVec2 o = ImGui::GetCursorScreenPos();
            ImGui::SetCursorScreenPos(ImVec2(o.x + 4 * S(), o.y + 4 * S()));
            draw_span(228 * S());
            ImGui::Dummy(ImVec2(0, 6 * S()));
        }
        const DWORD pid = p ? running_pid(*p) : 0;
        if (item("Launch game", nullptr, p && !session_ && !job_ && !pid)) launch_selected();
        if (item("Connect to running game", nullptr, p && !session_ && !job_ && pid)) attach_selected();
        if (item("Reset statistics", nullptr, session_ != nullptr)) { session_->reset_stats(); stats_at_ = 0; }
        if (item("Stop limiter", nullptr, session_ && session_->shared().status.effective_fps > 0)) stop_limiter();
        if (item("Disconnect", "limit stays on", session_ != nullptr)) close_session();
        ImGui::EndPopup();
    }
    end_menu_style();

    const bool compact = w < 600 * S();
    const char* stats_label = compact ? nullptr : "Statistics";
    rx -= ui::button_width(icon::stats, stats_label) + 4 * S();
    ImGui::SetCursorPos(ImVec2(rx, y));
    if (ui::Button("##stats", icon::stats, stats_label, cfg_.stats_open ? Kind::Plain : Kind::Ghost)) { cfg_.stats_open = !cfg_.stats_open; save_app_settings(); }
    if (compact) ui::Tip("Statistics");

    const bool rec = session_ && session_->recording();
    const std::string rl = rec ? "Save " + std::to_string(session_->recorded()) + " frames" : "Record";
    const float rw = std::max(ui::button_width(nullptr, rl.c_str()) + 18 * S(), rec ? 170 * S() : 0.0f);
    rx -= rw + 4 * S();
    ImGui::SetCursorPos(ImVec2(rx, y));
    // The label is padded for a drawn record dot (icon fonts have no solid one).
    const bool pressed = ui::Button("##rec", nullptr, ("    " + rl).c_str(), rec ? Kind::Danger : Kind::Ghost, ImVec2(rw, 0), session_ != nullptr);
    const ImVec2 a = ImGui::GetItemRectMin();
    const float lw = ui::measure(ui::semibold(), ("    " + rl).c_str()).x;
    ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(a.x + (rw - lw) * 0.5f + 4 * S(), a.y + 18 * S()), 4 * S(), session_ ? col::error : col::faint);
    ui::Tip(rec ? "Stop and save the recording as CSV" : "Record every frame's timing to a CSV file");
    if (pressed) { if (rec) save_recording(); else session_->start_recording(); }
}

// ================================================================ statistics
void App2::draw_stats(float x, float y, float w, float h) {
    ImGui::SetCursorPos(ImVec2(x, y));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    ImGui::BeginChild("##stats", ImVec2(w, h));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 o = ImGui::GetCursorScreenPos();
    const char* tabs[] = {"Pacing", "Limiter", "Session"};
    if (ui::Tabs("stats", &cfg_.stats_tab, tabs, 3)) save_app_settings();
    const bool on = live();
    if (cfg_.stats_tab == 0 && on) {
        // Key: large figure = frames as presented, small figure = as displayed.
        const char *a = "presented", *b = "displayed";
        const float bw = ui::measure(ui::small_(), b).x, aw = ui::measure(ui::small_(), a).x;
        float kx = o.x + w - bw - 4 * S();
        const float ky = o.y + 8 * S(), my = ky + ui::small_()->FontSize * 0.5f + S();
        ui::text_at(ImVec2(kx, ky), ui::small_(), col::dim, b);
        dl->AddRectFilled(ImVec2(kx - 16 * S(), my - 1.25f * S()), ImVec2(kx - 6 * S(), my + 1.25f * S()), col::display, S());
        kx -= 34 * S() + aw;
        ui::text_at(ImVec2(kx, ky), ui::small_(), col::dim, a);
        dl->AddRectFilled(ImVec2(kx - 16 * S(), my - 1.25f * S()), ImVec2(kx - 6 * S(), my + 1.25f * S()), col::frametime, S());
    }
    ImGui::SetCursorScreenPos(ImVec2(o.x, o.y + 46 * S()));
    if (!on) {
        ui::Dim("Statistics appear while the selected game is connected.");
        ImGui::EndChild();
        ImGui::PopStyleVar();
        return;
    }
    const auto& st = session_->shared().status;
    const Profile cfg = win::from_wire(session_->shared().config);
    struct Cell { const char* label; std::string a, b; };
    std::vector<Cell> cells;
    if (cfg_.stats_tab == 0) {
        const auto &P = sum_.present, &D = sum_.display;
        auto add = [&](const char* label, double a, double b, const char* f) { cells.push_back({label, fmt(f, a), sum_.has_display ? fmt(f, b) : "\xE2\x80\x93"}); };
        add("Average FPS", P.avg_fps, D.avg_fps, "%.2f");
        add("1% low FPS", P.low1_fps, D.low1_fps, "%.1f");
        add("0.1% low FPS", P.low01_fps, D.low01_fps, "%.1f");
        add("Mean ms", P.mean_ms, D.mean_ms, "%.3f");
        add("Median ms", P.median_ms, D.median_ms, "%.3f");
        add("p95 ms", P.p95_ms, D.p95_ms, "%.3f");
        add("p99 ms", P.p99_ms, D.p99_ms, "%.3f");
        add("p99.9 ms", P.p999_ms, D.p999_ms, "%.3f");
        add("Std deviation ms", P.sd_ms, D.sd_ms, "%.4f");
        add("Variance ms\xC2\xB2", P.variance_ms2, D.variance_ms2, "%.5f");
        add("Mean off target ms", P.dev_mean_ms, D.dev_mean_ms, "%.4f");
        add("p99 off target ms", P.dev_p99_ms, D.dev_p99_ms, "%.4f");
        add("Within \xC2\xB1" "0.25 ms", P.within_025_pct, D.within_025_pct, "%.1f%%");
    } else if (cfg_.stats_tab == 1) {
        auto add = [&](const char* label, std::string v) { cells.push_back({label, std::move(v), {}}); };
        add("Applied limit FPS", st.effective_fps > 0 ? fmt("%.3f", st.effective_fps) : "off");
        add("Missed deadlines", fmt("%.0f", static_cast<double>(sum_.missed)));
        add("Missed in total", fmt("%.0f", static_cast<double>(st.missed)));
        add("Wait per frame ms", fmt("%.3f", sum_.wait_ms_mean));
        add("Asleep per frame \xC2\xB5s", fmt("%.0f", sum_.sleep_us_per_frame));
        add("Spin per frame \xC2\xB5s", fmt("%.0f", sum_.spin_us_per_frame));
        add("Spin CPU, one core", fmt("%.2f%%", sum_.spin_cpu_pct));
        if (cfg.pacer.mode == Mode::Reflex || cfg.pacer.mode == Mode::FrameGen) {
            const int fg = (st.api_flags >> proto::kApiFgShift) & 15;
            add("Reflex", st.api_flags & proto::kApiReflexGame ? "game's own" : st.api_flags & proto::kApiReflexDriver ? "by Cadence" : "not used");
            add("Frame generation", fg > 1 ? std::to_string(fg) + "x" : "off");
        }
        add("Spin window \xC2\xB5s", fmt("%.0f", st.spin_margin_us));
        add("Timer overshoot \xC2\xB5s", fmt("%.0f", st.timer_peak_us));
        add("In Present ms", fmt("%.3f", sum_.present_ms_mean));
        const bool pred = cfg.pacer.placement == Placement::Predictive && (cfg.pacer.mode == Mode::Precision || cfg.pacer.mode == Mode::VrrOptimized || cfg.pacer.mode == Mode::Reflex);
        add("Predicted CPU ms", pred ? fmt("%.2f", st.predicted_work_us / 1000.0) : "\xE2\x80\x93");
        if (cfg.pacer.mode == Mode::RefreshAligned) {
            add("Refresh lock", to_string(static_cast<RefreshState>(st.refresh_state)));
            add("Measured Hz", fmt("%.3f", st.refresh_hz_measured));
            add("Refresh jitter \xC2\xB5s", fmt("%.1f", st.refresh_jitter_us));
            add("Lock confidence", fmt("%.2f", st.refresh_confidence));
            add("Refreshes per frame", fmt("%.0f", st.refresh_divisor));
            add("Offset \xC2\xB5s", fmt("%.0f", st.sync_offset_us));
            add("On-time refreshes", fmt("%.0f", static_cast<double>(st.offset_hits)) + " / " + fmt("%.0f", static_cast<double>(st.offset_hits + st.offset_misses)));
        }
    } else {
        auto add = [&](const char* label, std::string v) { cells.push_back({label, std::move(v), {}}); };
        add("Process", "pid " + std::to_string(session_->pid()));
        add("Hook", st.init_state == proto::kInitHooked ? "active" : st.init_state == proto::kInitFailed ? "failed" : "loading");
        add("Graphics API", (st.api_flags & proto::kApiD3D12) ? "D3D12" : (st.api_flags & proto::kApiD3D11) ? "D3D11" : (st.api_flags & proto::kApiD3D10) ? "D3D10" : "waiting");
        add("Game build", std::to_string(st.dll_bits) + "-bit");
        add("Resolution", std::to_string(st.width) + "x" + std::to_string(st.height));
        add("Buffers", std::to_string(st.buffer_count));
        add("Present model", (st.api_flags & proto::kApiFlipModel) ? "flip" : st.presents ? "blt" : "waiting");
        add("Fullscreen", (st.api_flags & proto::kApiFullscreen) ? "exclusive" : "no");
        add("In-game V-Sync", st.last_sync_interval ? "interval " + std::to_string(st.last_sync_interval) : "off");
        add("VRR", vrr_.reading().now == VrrState::Active || vrr_.reading().in_game == VrrState::Active ? "on" : vrr_.reading().in_game == VrrState::Ready ? "not used" : vrr_.reading().now == VrrState::Unknown ? "unknown" : vrr_.reading().now == VrrState::Ready ? "ready" : "off");
        add("Tearing", (st.last_present_flags & 0x200) ? "allowed" : "no");
        add("Display Hz", fmt("%.3f", st.refresh_hz_nominal));
        const std::string mon = st.monitor;
        add("Display", mon.rfind("\\\\.\\", 0) == 0 ? mon.substr(4) : mon);
        add("Frames presented", fmt("%.0f", static_cast<double>(st.presents)));
        const Profile* sp = selected();
        const proto::Config a = win::to_wire(*sp), b = session_->shared().config;
        add("Settings in game", std::memcmp(&a, &b, sizeof a) == 0 ? "current" : "not applied yet");
    }
    const bool dual = cfg_.stats_tab == 0;
    const float avail = w - ImGui::GetStyle().ScrollbarSize;
    const int cols = std::clamp(static_cast<int>(avail / (128 * S())), 2, 7);
    const float cw = avail / cols, rh = (dual ? 62 : 52) * S();
    const ImVec2 g = ImGui::GetCursorScreenPos();
    for (size_t i = 0; i < cells.size(); i++) {
        const ImVec2 c(g.x + cw * (i % cols), g.y + rh * (i / cols));
        ui::text_fit(c, cw - 8 * S(), ui::small_(), col::dim, cells[i].label);
        ui::text_at(ImVec2(c.x, c.y + 18 * S()), ui::num_m(), col::text, cells[i].a.c_str());
        if (dual) ui::text_at(ImVec2(c.x, c.y + 37 * S()), ui::small_(), col::dim, cells[i].b.c_str());
    }
    ImGui::Dummy(ImVec2(1, rh * ((cells.size() + cols - 1) / cols)));
    ImGui::EndChild();
    ImGui::PopStyleVar();
}

// ================================================================ notifications
void App2::draw_toasts() {
    const double t = now_s();
    std::erase_if(notes_, [&](auto& n) { return n.until < t; });
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    float y = 50 * S();
    int dismiss = -1;
    for (int i = static_cast<int>(notes_.size()) - 1; i >= 0; i--) {
        const Note& n = notes_[i];
        const float maxw = std::min(460 * S(), vp->Size.x - 48 * S()), pad = 16 * S(), ix = 26 * S();
        const ImVec2 ts = ui::small_()->CalcTextSizeA(ui::small_()->FontSize, FLT_MAX, maxw - pad * 2 - ix, n.text.c_str());
        const ImVec2 size(std::ceil(ts.x) + pad * 2 + ix + 4 * S(), ts.y + 24 * S());
        const ImGuiID id = ImGui::GetID("toast") + n.id;
        // Slides in from the top (approach() starts at its first target, so seed it on the first frame).
        const float in = ui::approach(id, t - n.born < 0.02 ? 0.0f : n.until - t < 0.25 ? 0.0f : 1.0f, 14.0f);
        ImGui::SetNextWindowPos(ImVec2(std::floor((vp->Size.x - size.x) * 0.5f), std::floor(y - (1 - in) * 14 * S())));
        ImGui::SetNextWindowSize(size);
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, std::max(in, 0.01f));
        ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, std::min(20 * S(), size.y * 0.5f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, 12 * S()));
        ImGui::Begin(("##toast" + std::to_string(n.id)).c_str(), nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
        ui::popup_glass();
        ImGui::BeginChild("t", ImVec2(size.x - pad * 2, 0), 0, ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoScrollbar);
        ui::Note(n.severity, n.text.c_str());
        ImGui::EndChild();
        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && ImGui::IsMouseClicked(0)) dismiss = i;
        ImGui::End();
        ImGui::PopStyleVar(3);
        y += (size.y + 8 * S()) * in;
    }
    if (dismiss >= 0) notes_.erase(notes_.begin() + dismiss);
}

}  // namespace cadence::app2
