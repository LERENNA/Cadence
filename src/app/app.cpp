#include "app.h"
#include <commdlg.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include "imgui.h"
#include "win/process.h"
#include "win/storage.h"

#pragma comment(lib, "comdlg32.lib")

namespace cadence::app {

namespace {

double now_s() { return static_cast<double>(GetTickCount64()) / 1000.0; }

const ImVec4 kWarn(0.98f, 0.76f, 0.30f, 1.0f);
const ImVec4 kErr(0.96f, 0.42f, 0.40f, 1.0f);
const ImVec4 kOk(0.45f, 0.82f, 0.55f, 1.0f);
const ImVec4 kDim(0.62f, 0.64f, 0.68f, 1.0f);
const ImU32 kSeriesPresent = IM_COL32(110, 168, 254, 255);
const ImU32 kSeriesDisplay = IM_COL32(245, 166, 80, 220);
const ImU32 kTargetLine = IM_COL32(200, 200, 205, 110);

std::string u8(const std::wstring& w) { return win::to_utf8(w); }

void help_marker(const char* text) {
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

std::wstring file_dialog(HWND owner, bool save, const wchar_t* filter, const wchar_t* def_ext, const std::wstring& initial = L"") {
    wchar_t buf[MAX_PATH * 2] = {};
    if (!initial.empty()) wcsncpy_s(buf, initial.c_str(), _TRUNCATE);
    OPENFILENAMEW of = {sizeof(of)};
    of.hwndOwner = owner;
    of.lpstrFilter = filter;
    of.lpstrFile = buf;
    of.nMaxFile = static_cast<DWORD>(std::size(buf));
    of.lpstrDefExt = def_ext;
    of.Flags = OFN_NOCHANGEDIR | (save ? OFN_OVERWRITEPROMPT : (OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST));
    BOOL ok = save ? GetSaveFileNameW(&of) : GetOpenFileNameW(&of);
    return ok ? std::wstring(buf) : std::wstring();
}

const char* kModeNames[] = {"Off - uncapped (baseline)", "Precision limiter", "Refresh-aligned (experimental)", "VRR optimized", "Frame generation", "Reflex"};

}  // namespace

App::App(HWND hwnd) : hwnd_(hwnd) {
    std::vector<std::string> errs;
    profiles_ = win::load_profiles(&errs, &unread_);
    if (unread_) notify("profiles.ini cannot be read right now. Changes are not saved, so it is not overwritten. Restart Cadence Classic later.", true);
    for (auto& e : errs) notify("profiles.ini " + e, true);
    if (!profiles_.profiles.empty()) sel_ = 0;
    on_display_change();
    watcher_ = std::make_unique<Watcher>(hwnd_, WM_CADENCE_WATCH);
    watcher_->set_profiles(profiles_);
    watcher_->start();
}

App::~App() {
    watcher_.reset();
    if (dirty_) save();
}

void App::notify(const std::string& msg, bool error) { notes_.push_back({msg, error, now_s() + (error ? 12.0 : 6.0)}); }

Profile* App::selected() {
    return (sel_ >= 0 && sel_ < static_cast<int>(profiles_.profiles.size())) ? &profiles_.profiles[sel_] : nullptr;
}

const win::DisplayInfo* App::primary_display() const {
    for (auto& d : displays_) if (d.primary) return &d;
    return displays_.empty() ? nullptr : &displays_.front();
}

void App::on_display_change() {
    displays_ = win::enumerate_displays();
    tearing_ = win::tearing_supported();
    vrr_setting_ = win::windows_vrr_setting();
}

void App::save() {
    if (unread_ || win::save_profiles(profiles_)) dirty_ = false;
    else notify("Could not write " + u8(win::profiles_path()), true);
    if (watcher_) watcher_->set_profiles(profiles_);
}

void App::on_watch_event() {
    for (auto& ev : watcher_->take_events()) {
        notify(u8(ev.message), !ev.attached);
        if (ev.attached && !session_) {
            session_ = std::make_unique<Session>(std::move(ev.result), ev.exe);
            if (const Profile* p = profiles_.find(u8(ev.exe))) sel_ = static_cast<int>(p - profiles_.profiles.data());
        }
    }
}

// ---------------------------------------------------------------- actions
void App::launch_selected() {
    Profile* p = selected();
    if (!p) return;
    if (p->path.empty()) {
        std::wstring f = file_dialog(hwnd_, false, L"Programs (*.exe)\0*.exe\0", L"exe");
        if (f.empty()) return;
        p->path = u8(f);
        p->exe = u8(win::file_name_of(f));
        dirty_ = true;
    }
    if (session_) { notify("Close the current session first", true); return; }
    win::InjectResult r = win::launch(win::to_wide(p->path), win::to_wide(p->args), L"", *p);
    if (!r.ok) { notify(u8(r.error), true); return; }
    notify("Started " + p->exe + (r.error.empty() ? "" : " - " + u8(r.error)));
    watcher_->forget(r.pid);
    session_ = std::make_unique<Session>(std::move(r), win::to_wide(p->exe));
}

void App::attach_to(DWORD pid, const std::wstring& exe) {
    if (session_) { notify("Close the current session first", true); return; }
    std::string ex = u8(exe);
    Profile* p = profiles_.find(ex);
    if (!p) {  // new profile for this game, starting from the selected settings
        Profile np = selected() ? *selected() : default_profile();
        np.exe = ex;
        np.name = ex;
        np.auto_attach = false;
        if (auto path = win::process_image_path(pid)) np.path = u8(*path);
        profiles_.profiles.push_back(np);
        p = &profiles_.profiles.back();
        buf_for_ = -2;
        dirty_ = true;
    }
    sel_ = static_cast<int>(p - profiles_.profiles.data());
    win::InjectResult r = win::attach(pid, *p);
    if (!r.ok) { notify(u8(r.error), true); return; }
    notify("Attached to " + ex + (r.error.empty() ? "" : " - " + u8(r.error)));
    session_ = std::make_unique<Session>(std::move(r), exe);
}

void App::apply_live() {
    Profile* p = selected();
    if (!session_ || !p) return;
    win::publish_config(session_->shared(), win::to_wire(*p));
    session_->reset_stats();
    notify("Applied to " + u8(session_->exe()));
}

void App::stop_limiter() {
    if (!session_) return;
    Profile off = win::from_wire(session_->shared().config);
    off.pacer.mode = Mode::Off;
    win::publish_config(session_->shared(), win::to_wire(off));
    session_->reset_stats();
    notify("Limiter off (uncapped) - Cadence stays loaded as a pass-through");
}

void App::export_profiles() {
    std::wstring f = file_dialog(hwnd_, true, L"Cadence profiles (*.ini)\0*.ini\0", L"ini", L"cadence-profiles.ini");
    if (f.empty()) return;
    if (win::write_text_file(f, profiles_.serialize())) notify("Exported " + std::to_string(profiles_.profiles.size()) + " profile(s)");
    else notify("Export failed", true);
}

void App::import_profiles() {
    std::wstring f = file_dialog(hwnd_, false, L"Cadence profiles (*.ini)\0*.ini\0All files\0*.*\0", L"ini");
    if (f.empty()) return;
    auto t = win::read_text_file(f);
    if (!t) { notify("Cannot read file", true); return; }
    std::vector<std::string> errs;
    ProfileSet in = ProfileSet::parse(*t, &errs);
    int n = profiles_.merge(in);
    for (auto& e : errs) notify(e, true);
    notify("Imported " + std::to_string(n) + " profile(s)");
    buf_for_ = -2;
    dirty_ = true;
    save();
}

void App::save_recording() {
    if (!session_) return;
    auto recs = session_->stop_recording();
    if (recs.empty()) { notify("Nothing recorded", true); return; }
    std::wstring f = file_dialog(hwnd_, true, L"CSV (*.csv)\0*.csv\0", L"csv", L"cadence-recording.csv");
    if (f.empty()) return;
    double fps = session_->shared().status.effective_fps;
    RecordSummary s = summarize_records(recs, session_->qpc_freq(), fps);
    bool ok = win::write_text_file(f, records_to_csv(recs, session_->qpc_freq())) &&
              win::write_text_file(f + L".summary.txt", summary_to_text(s));
    notify(ok ? "Saved " + std::to_string(recs.size()) + " frames to " + u8(f) : "Could not write the recording", !ok);
}

// ---------------------------------------------------------------- panels
void App::draw_header() {
    ImGui::SeparatorText("Displays");
    for (auto& d : displays_) {
        ImGui::Text("%s  %s  %dx%d @ %.3f Hz%s", u8(d.gdi_name).c_str(), u8(d.monitor).c_str(), d.width, d.height,
                    d.refresh_hz, d.primary ? "  (primary)" : "");
    }
    ImGui::TextColored(kDim, "Tearing-capable present path: %s  |  Windows 'Variable refresh rate' setting: %s  |  G-SYNC/FreeSync: not exposed by Windows",
                       tearing_ ? "yes" : "no", u8(vrr_setting_).c_str());
    help_marker("Windows has no public API that reports whether G-SYNC or FreeSync is active. Confirm it in the "
                "NVIDIA/AMD control panel. 'Measure refresh' and the refresh-aligned mode can still detect a "
                "variable vblank cadence while a game drives a VRR display.");
    // On-demand refresh measurement (vblank model), so the app idles at ~0 CPU otherwise.
    const win::DisplayInfo* pd = primary_display();
    if (measuring_) {
        measured_ = measure_->estimate();
        if (now_s() >= measure_until_) { measuring_ = false; measure_.reset(); }
        ImGui::Text("Measuring %s ...", u8(measured_name_).c_str());
    } else if (pd && ImGui::SmallButton("Measure refresh (2 s)")) {
        measure_ = std::make_unique<win::VBlankMonitor>();
        measure_->start(pd->gdi_name, pd->refresh_hz);
        measured_name_ = pd->gdi_name;
        measuring_ = true;
        measure_until_ = now_s() + 2.0;
    }
    if (measured_.samples > 0) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        ImGui::SameLine();
        ImGui::Text("  vblank model (%s): %s, %.3f Hz, jitter %.1f us, confidence %.2f", u8(measured_name_).c_str(),
                    to_string(measured_.state), measured_.hz(static_cast<double>(f.QuadPart)),
                    measured_.jitter * 1e6 / static_cast<double>(f.QuadPart), measured_.confidence);
        if (measured_.state == RefreshState::Unstable)
            help_marker("Vblanks do not follow a fixed grid. Typical when VRR is active and an app drives the refresh rate.");
    }
}

void App::draw_profiles(float width) {
    ImGui::BeginChild("profiles", ImVec2(width, 0), ImGuiChildFlags_Borders);
    ImGui::SeparatorText("Games");
    for (int i = 0; i < static_cast<int>(profiles_.profiles.size()); i++) {
        auto& p = profiles_.profiles[i];
        bool live = session_ && iequals(u8(session_->exe()), p.exe);
        std::string label = (live ? "> " : "") + p.name + "##" + std::to_string(i);
        if (ImGui::Selectable(label.c_str(), sel_ == i)) sel_ = i;
        if (ImGui::IsItemHovered()) ImGui::SetItemTooltip("%s  -  %s %s", p.exe.c_str(), to_string(p.pacer.mode), p.auto_attach ? "(auto-attach)" : "");
    }
    if (profiles_.profiles.empty()) ImGui::TextColored(kDim, "No games yet.\nAdd one or attach to a\nrunning game.");
    ImGui::Spacing();
    if (ImGui::Button("Add game...")) {
        std::wstring f = file_dialog(hwnd_, false, L"Programs (*.exe)\0*.exe\0", L"exe");
        if (!f.empty()) {
            Profile p = default_profile();
            p.exe = u8(win::file_name_of(f));
            p.name = p.exe;
            p.path = u8(f);
            if (Profile* e = profiles_.find(p.exe)) sel_ = static_cast<int>(e - profiles_.profiles.data());
            else { profiles_.profiles.push_back(p); sel_ = static_cast<int>(profiles_.profiles.size()) - 1; }
            ScanVerdict v = win::scan_executable(f);
            if (v.blocked()) notify(v.reason, true);
            buf_for_ = -2;
            dirty_ = true;
            save();
        }
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!selected());
    if (ImGui::Button("Remove") && selected()) {
        profiles_.profiles.erase(profiles_.profiles.begin() + sel_);
        sel_ = std::min(sel_, static_cast<int>(profiles_.profiles.size()) - 1);
        buf_for_ = -2;  // same index may now hold another profile: reload the text fields
        dirty_ = true;
        save();
    }
    ImGui::EndDisabled();
    if (ImGui::Button("Import...")) import_profiles();
    ImGui::SameLine();
    if (ImGui::Button("Export...")) export_profiles();
    ImGui::Spacing();
    if (ImGui::Button("Attach to running game...")) {
        procs_ = win::list_processes(true);
        std::erase_if(procs_, [](auto& p) { return !p.has_window || p.pid == GetCurrentProcessId(); });
        std::sort(procs_.begin(), procs_.end(), [](auto& a, auto& b) { return _wcsicmp(a.exe.c_str(), b.exe.c_str()) < 0; });
        ImGui::OpenPopup("attach");
    }
    draw_attach_popup();
    ImGui::EndChild();
}

void App::draw_attach_popup() {
    if (!ImGui::BeginPopup("attach")) return;
    ImGui::TextColored(kDim, "Windowed processes. Protected games are refused.");
    ImGui::BeginChild("plist", ImVec2(420, 300));
    for (auto& p : procs_) {
        std::string label = u8(p.exe) + "  (pid " + std::to_string(p.pid) + ")";
        if (ImGui::Selectable(label.c_str())) {
            attach_to(p.pid, p.exe);
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::EndChild();
    ImGui::EndPopup();
}

void App::draw_editor() {
    Profile* p = selected();
    if (!p) {
        ImGui::TextColored(kDim, "Select or add a game on the left.");
        return;
    }
    if (buf_for_ != sel_) {  // load text buffers for the newly selected profile
        strncpy_s(buf_name_, p->name.c_str(), _TRUNCATE);
        strncpy_s(buf_exe_, p->exe.c_str(), _TRUNCATE);
        strncpy_s(buf_path_, p->path.c_str(), _TRUNCATE);
        strncpy_s(buf_args_, p->args.c_str(), _TRUNCATE);
        buf_for_ = sel_;
    }
    bool ch = false;
    ImGui::SeparatorText("Profile");
    ImGui::PushItemWidth(320);
    if (ImGui::InputText("Name", buf_name_, sizeof buf_name_)) { p->name = buf_name_; ch = true; }
    if (ImGui::InputText("Executable", buf_exe_, sizeof buf_exe_)) { p->exe = buf_exe_; ch = true; }
    help_marker("File name used to match the running game, e.g. Game.exe");
    if (ImGui::InputText("Launch path", buf_path_, sizeof buf_path_)) { p->path = buf_path_; ch = true; }
    ImGui::SameLine();
    if (ImGui::Button("Browse...")) {
        std::wstring f = file_dialog(hwnd_, false, L"Programs (*.exe)\0*.exe\0", L"exe");
        if (!f.empty()) {
            p->path = u8(f);
            p->exe = u8(win::file_name_of(f));
            buf_for_ = -2;
            ch = true;
        }
    }
    if (ImGui::InputText("Arguments", buf_args_, sizeof buf_args_)) { p->args = buf_args_; ch = true; }
    ImGui::PopItemWidth();
    ch |= ImGui::Checkbox("Attach automatically when this game starts", &p->auto_attach);

    ImGui::SeparatorText("Pacing");
    int mode = static_cast<int>(p->pacer.mode);
    ImGui::SetNextItemWidth(320);
    if (ImGui::Combo("Mode", &mode, kModeNames, IM_ARRAYSIZE(kModeNames))) { p->pacer.mode = static_cast<Mode>(mode); ch = true; }
    const win::DisplayInfo* pd = primary_display();
    const double hz = session_ ? session_->shared().status.refresh_hz_nominal : (pd ? pd->refresh_hz : 0.0);
    const double hz_shown = hz > 0 ? hz : (pd ? pd->refresh_hz : 0.0);

    if (p->pacer.mode == Mode::Precision || p->pacer.mode == Mode::VrrOptimized) {
        int pl = static_cast<int>(p->pacer.placement);
        ch |= ImGui::RadioButton("Front edge", &pl, static_cast<int>(Placement::FrontEdge));
        help_marker("Waits right before Present, so Present calls land on an exact time grid. Equivalent to RTSS "
                    "'Front edge sync'. The frame's input/animation sample is up to one full frame old.");
        ImGui::SameLine();
        ch |= ImGui::RadioButton("Predictive", &pl, static_cast<int>(Placement::Predictive));
        help_marker("Front-edge precision with less latency: learns the game's CPU time per frame (peak of the last "
                    "~1000 frames) and releases the game just in time, leaving a guard before the Present deadline.");
        ImGui::SameLine();
        ch |= ImGui::RadioButton("Back edge", &pl, static_cast<int>(Placement::BackEdge));
        help_marker("Waits after Present: frame *starts* are on the grid. Lowest input latency of the three, but Present "
                    "times follow the game's CPU-time jitter.");
        if (pl != static_cast<int>(p->pacer.placement)) { p->pacer.placement = static_cast<Placement>(pl); ch = true; }
    }
    if (p->pacer.mode == Mode::Precision || p->pacer.mode == Mode::RefreshAligned) {
        ImGui::SetNextItemWidth(140);
        ch |= ImGui::InputDouble("Target FPS", &p->pacer.fps, 1.0, 10.0, "%.3f");
        p->pacer.fps = std::clamp(p->pacer.fps, 1.0, 1000.0);
        ImGui::SameLine();
        ImGui::Text("= %.3f ms per frame", 1000.0 / p->pacer.fps);
        for (double f : {30.0, 40.0, 60.0, 90.0, 120.0, 144.0}) {
            char b[16];
            std::snprintf(b, sizeof b, "%g", f);
            if (ImGui::SmallButton(b)) { p->pacer.fps = f; ch = true; }
            ImGui::SameLine();
        }
        ImGui::NewLine();
    }
    if (p->pacer.mode == Mode::VrrOptimized) {
        int h = static_cast<int>(p->headroom);
        ch |= ImGui::RadioButton("Auto headroom (Hz - Hz^2/3600)", &h, 0);
        ImGui::SameLine();
        ch |= ImGui::RadioButton("Fixed", &h, 1);
        p->headroom = static_cast<Headroom>(h);
        if (p->headroom == Headroom::Fixed) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(160);
            ch |= ImGui::InputDouble("FPS below refresh", &p->headroom_fps, 0.5, 1.0, "%.1f");
            p->headroom_fps = std::clamp(p->headroom_fps, 0.5, 60.0);
        }
        double cap = p->effective_fps(hz_shown);
        ImGui::Text("Cap on this display (%.3f Hz): %.2f FPS = %.3f ms", hz_shown, cap, cap > 0 ? 1000.0 / cap : 0.0);
        ImGui::TextColored(kDim, "With G-SYNC/FreeSync: driver V-Sync ON, in-game V-Sync OFF, no other frame cap.\n"
                                 "If the game has NVIDIA Reflex, enable it. Cadence changes none of these settings.");
    }
    if (p->pacer.mode == Mode::RefreshAligned) {
        if (hz_shown > 0) {
            int n = std::max(1, static_cast<int>(std::lround(hz_shown / p->pacer.fps)));
            ImGui::Text("Presents every %d refresh(es) -> %.3f FPS on %.3f Hz", n, hz_shown / n, hz_shown);
        }
        float off = static_cast<float>(p->pacer.sync_offset_us);
        ImGui::SetNextItemWidth(320);
        if (ImGui::SliderFloat("Sync offset (us before vblank)", &off, 200.0f, 8000.0f, "%.0f us")) { p->pacer.sync_offset_us = off; ch = true; }
        help_marker("How long before the target vblank Present is issued. Must cover GPU render time plus the compositor "
                    "deadline. Too small: frames miss their refresh (judder). Too large: more latency.");
        ch |= ImGui::Checkbox("Auto-calibrate offset from display feedback", &p->pacer.auto_offset);
        help_marker("Uses DXGI frame statistics (when the OS provides them, V-Sync on) to raise the offset when a frame "
                    "misses its vblank and lower it slowly while frames hit.");
        ImGui::TextColored(kWarn, "Experimental. Needs a fixed refresh rate: with VRR active there is no refresh cycle to "
                                  "align to,\nand Cadence falls back to the precision limiter (shown below when attached).");
    }
    if (p->pacer.mode == Mode::Off)
        ImGui::TextColored(kDim, "Uncapped: Cadence stays loaded as a pass-through and only records frame timing.");

    if (ImGui::CollapsingHeader("Advanced timing")) {
        int wm = static_cast<int>(p->wait.method);
        const char* wms[] = {"Hybrid (timer + short spin)", "Timer only (lowest CPU)", "Sleep() - conventional baseline"};
        ImGui::SetNextItemWidth(280);
        if (ImGui::Combo("Wait method", &wm, wms, 3)) { p->wait.method = static_cast<WaitMethod>(wm); ch = true; }
        ImGui::SetNextItemWidth(140);
        ch |= ImGui::InputDouble("Min spin (us)", &p->wait.min_spin_us, 10, 50, "%.0f");
        ImGui::SetNextItemWidth(140);
        ch |= ImGui::InputDouble("Max spin (us)", &p->wait.max_spin_us, 50, 200, "%.0f");
        help_marker("The spin window adapts to the measured timer oversleep, never exceeds this value or 25% of the frame.");
        ch |= ImGui::Checkbox("Raise thread priority during the spin", &p->wait.boost_priority);
        ImGui::SetNextItemWidth(140);
        ch |= ImGui::InputDouble("Predictive guard (us)", &p->pacer.guard_us, 25, 100, "%.0f");
        ImGui::SetNextItemWidth(140);
        ch |= ImGui::InputDouble("Predictor decay (us/frame)", &p->pacer.predictor_decay_us, 5, 20, "%.0f");
        ImGui::SetNextItemWidth(140);
        ch |= ImGui::InputInt("D3D11 max frame latency", &p->max_frame_latency);
        p->max_frame_latency = std::clamp(p->max_frame_latency, 0, 16);
        help_marker("0 = leave the game's value. 1 = shortest render queue (D3D11 only, restored when set back to 0).");
        ImGui::SetNextItemWidth(140);
        double mc = p->pacer.min_confidence;
        if (ImGui::InputDouble("Refresh min confidence", &mc, 0.05, 0.1, "%.2f")) { p->pacer.min_confidence = std::clamp(mc, 0.0, 1.0); ch = true; }
        p->wait.min_spin_us = std::clamp(p->wait.min_spin_us, 0.0, 5000.0);
        p->wait.max_spin_us = std::clamp(p->wait.max_spin_us, p->wait.min_spin_us, 8000.0);
        p->pacer.guard_us = std::clamp(p->pacer.guard_us, 0.0, 5000.0);
        p->pacer.predictor_decay_us = std::clamp(p->pacer.predictor_decay_us, 0.0, 1000.0);
        ImGui::SeparatorText("Diagnostics");
        ch |= ImGui::Checkbox("Sample OS display timing (DXGI frame statistics)", &p->frame_stats);
        help_marker("One extra DXGI call after every Present. Needed for the display column and refresh-aligned "
                    "auto-offset. Turn off to A/B its effect.");
        ch |= ImGui::Checkbox("Opt the game out of Windows power throttling", &p->power_optout);
        help_marker("Applied when Cadence loads into the game (relaunch to change).");
        if (ImGui::Button("Reset advanced to defaults")) {
            Profile d = default_profile();
            p->wait = d.wait;
            p->pacer.guard_us = d.pacer.guard_us;
            p->pacer.predictor_decay_us = d.pacer.predictor_decay_us;
            p->pacer.min_confidence = d.pacer.min_confidence;
            p->max_frame_latency = 0;
            p->frame_stats = true;
            p->power_optout = true;
            ch = true;
        }
    }
    if (ch) dirty_ = true;

    ImGui::Spacing();
    ImGui::BeginDisabled(!dirty_);
    if (ImGui::Button("Save")) save();
    ImGui::EndDisabled();
    ImGui::SameLine();
    const bool live = session_ && iequals(u8(session_->exe()), p->exe);
    ImGui::BeginDisabled(session_ != nullptr);
    if (ImGui::Button("Launch")) launch_selected();
    ImGui::EndDisabled();
    if (live) {
        ImGui::SameLine();
        if (ImGui::Button("Apply to running game")) { save(); apply_live(); }
        ImGui::SameLine();
        if (ImGui::Button("Stop limiter")) stop_limiter();
    }
}

void App::draw_graph(const std::vector<double>& pres, const std::vector<double>& disp, double target_ms) {
    const ImVec2 size(ImGui::GetContentRegionAvail().x, 170);
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("graph", size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p1(p0.x + size.x, p0.y + size.y);
    dl->AddRectFilled(p0, p1, IM_COL32(14, 15, 18, 255), 4.0f);
    dl->AddRect(p0, p1, IM_COL32(52, 55, 62, 255), 4.0f);
    double hi = target_ms > 0 ? target_ms * 1.5 : 20.0;
    for (double v : pres) hi = std::max(hi, v * 1.05);
    hi = std::min(hi, target_ms > 0 ? target_ms * 4 : 200.0);
    auto y_of = [&](double v) { return p1.y - static_cast<float>(std::clamp(v / hi, 0.0, 1.0)) * (size.y - 8) - 4; };
    if (target_ms > 0) dl->AddLine(ImVec2(p0.x, y_of(target_ms)), ImVec2(p1.x, y_of(target_ms)), kTargetLine, 1.0f);
    auto series = [&](const std::vector<double>& v, ImU32 col) {
        if (v.size() < 2) return;
        std::vector<ImVec2> pts;
        pts.reserve(v.size());
        for (size_t i = 0; i < v.size(); i++)
            pts.emplace_back(p0.x + size.x * static_cast<float>(i) / static_cast<float>(v.size() - 1), y_of(v[i]));
        dl->AddPolyline(pts.data(), static_cast<int>(pts.size()), col, 0, 1.4f);
    };
    if (show_display_series_) series(disp, kSeriesDisplay);
    series(pres, kSeriesPresent);
    char lbl[64];
    std::snprintf(lbl, sizeof lbl, "%.1f ms", hi);
    dl->AddText(ImVec2(p0.x + 6, p0.y + 4), IM_COL32(170, 170, 175, 255), lbl);
    if (target_ms > 0) {
        std::snprintf(lbl, sizeof lbl, "target %.3f ms", target_ms);
        dl->AddText(ImVec2(p0.x + 6, y_of(target_ms) - 16), IM_COL32(170, 170, 175, 255), lbl);
    }
    ImGui::TextColored(ImColor(kSeriesPresent), "Present interval (application-side)");
    ImGui::SameLine();
    ImGui::Checkbox("##disp", &show_display_series_);
    ImGui::SameLine();
    ImGui::TextColored(ImColor(kSeriesDisplay), "Display interval (OS-reported, when available)");
}

void App::draw_session() {
    if (!session_) {
        ImGui::SeparatorText("Live");
        ImGui::TextColored(kDim, "No game attached. Launch a game, attach to a running one, or enable auto-attach.");
        return;
    }
    if (!session_->alive()) {
        notify(u8(session_->exe()) + " exited");
        if (session_->recording()) save_recording();
        watcher_->forget(session_->pid());
        session_.reset();
        return;
    }
    session_->poll();
    auto& s = session_->shared();
    const auto& st = s.status;
    Profile cfg = win::from_wire(s.config);
    ImGui::SeparatorText("Live");
    const char* init = st.init_state == proto::kInitHooked ? "hooked" : st.init_state == proto::kInitFailed ? "hook FAILED" : "loading";
    std::string api;
    if (st.api_flags & proto::kApiD3D11) api += "D3D11  ";
    if (st.api_flags & proto::kApiD3D12) api += "D3D12  ";
    if (st.api_flags & proto::kApiD3D10) api += "D3D10  ";
    api += (st.api_flags & proto::kApiFlipModel) ? "flip model  " : (st.presents ? "blt model  " : "");
    if (st.api_flags & proto::kApiFullscreen) api += "exclusive fullscreen  ";
    ImGui::Text("%s (pid %lu)  -  %s  -  %s", u8(session_->exe()).c_str(), session_->pid(), init, api.empty() ? "waiting for the first Present" : api.c_str());
    if (const Profile* sp = profiles_.find(u8(session_->exe()))) {
        proto::Config a = win::to_wire(*sp), b = s.config;
        if (std::memcmp(&a, &b, sizeof a) != 0) {
            ImGui::SameLine();
            ImGui::TextColored(kWarn, "  (running config differs from the saved profile)");
        }
    }
    ImGui::Text("Mode %s%s%s  |  target %.3f -> applied %.3f FPS  |  presents %lld  missed deadlines %lld",
                to_string(cfg.pacer.mode), cfg.pacer.mode == Mode::Precision || cfg.pacer.mode == Mode::VrrOptimized ? " / " : "",
                cfg.pacer.mode == Mode::Precision || cfg.pacer.mode == Mode::VrrOptimized ? to_string(cfg.pacer.placement) : "",
                cfg.pacer.fps, st.effective_fps, static_cast<long long>(st.presents), static_cast<long long>(st.missed));
    ImGui::TextColored(kDim, "Display %s %.3f Hz  |  game SyncInterval %d%s  |  %dx%d, %d buffers  |  spin window %.0f us, timer oversleep peak %.0f us",
                       st.monitor, st.refresh_hz_nominal, st.last_sync_interval,
                       (st.last_present_flags & 0x200) ? ", tearing allowed" : "", st.width, st.height, st.buffer_count,
                       st.spin_margin_us, st.timer_peak_us);
    if (cfg.pacer.mode == Mode::RefreshAligned) {
        auto rs = static_cast<RefreshState>(st.refresh_state);
        ImGui::TextColored(rs == RefreshState::Locked ? kOk : kWarn,
                           "Refresh model: %s, measured %.3f Hz, jitter %.1f us, confidence %.2f  |  every %d refresh(es)  |  offset %.0f us (feedback %lld hit / %lld miss)",
                           to_string(rs), st.refresh_hz_measured, st.refresh_jitter_us, st.refresh_confidence, st.refresh_divisor,
                           st.sync_offset_us, static_cast<long long>(st.offset_hits), static_cast<long long>(st.offset_misses));
    }

    // Warnings derived from what the hook actually observed.
    std::vector<std::pair<std::string, bool>> warn;
    if (st.init_state == proto::kInitFailed) warn.push_back({"DXGI hook failed - this game may use Vulkan/OpenGL/D3D9, which Cadence does not support.", true});
    if (st.init_state == proto::kInitHooked && st.presents == 0) warn.push_back({"No DXGI Present seen yet (Vulkan/OpenGL/D3D9 games are not supported).", false});
    if (st.api_flags & proto::kApiFrameGen) warn.push_back({"Frame generation (DLSS-G) detected: the cap applies to output frames, including generated ones.", false});
    if (cfg.pacer.mode == Mode::RefreshAligned) {
        auto rs = static_cast<RefreshState>(st.refresh_state);
        if (rs == RefreshState::Unstable) warn.push_back({"Refresh cadence unstable - VRR is probably active. Using the precision limiter instead of refresh alignment.", false});
        if (rs == RefreshState::NoSignal) warn.push_back({"No vblank signal (display asleep, or starting). Using the precision limiter.", false});
        if (cfg.pacer.auto_offset && !(st.api_flags & proto::kApiFrameStats)) warn.push_back({"No OS display feedback for this swap chain: offset auto-calibration is inactive (manual offset in use).", false});
        if (cfg.pacer.auto_offset && st.last_sync_interval == 0) warn.push_back({"Game presents without V-Sync: the offset positions the tear line; auto-calibration needs V-Sync.", false});
    }
    if (cfg.pacer.mode == Mode::VrrOptimized && st.last_sync_interval > 0)
        warn.push_back({"The game uses in-game V-Sync. With G-SYNC prefer driver V-Sync and in-game V-Sync off.", false});
    if (session_->lost() > 0) warn.push_back({"Some telemetry records were dropped (UI was stalled).", false});
    for (auto& [w, e] : warn) ImGui::TextColored(e ? kErr : kWarn, "%s", w.c_str());

    // Stats over the last N seconds.
    const auto& rec = session_->recent();
    const double f = session_->qpc_freq();
    std::vector<proto::FrameRecord> win_recs;
    if (!rec.empty()) {
        int64_t from = rec.back().present_start - static_cast<int64_t>(stats_window_s_ * f);
        auto it = std::lower_bound(rec.begin(), rec.end(), from, [](const proto::FrameRecord& r, int64_t t) { return r.present_start < t; });
        win_recs.assign(it, rec.end());
    }
    RecordSummary sum = summarize_records(win_recs, f, st.effective_fps);
    std::vector<double> pres, disp;
    for (size_t i = 1; i < win_recs.size(); i++) pres.push_back((win_recs[i].present_start - win_recs[i - 1].present_start) * 1e3 / f);
    {
        uint32_t prev_id = 0;
        int64_t prev_q = 0;
        for (auto& r : win_recs) {
            if (!(r.flags & proto::kRecDisplayValid) || r.display_present_id == prev_id) continue;
            if (prev_id && r.display_present_id == prev_id + 1) disp.push_back((r.display_qpc - prev_q) * 1e3 / f);
            prev_id = r.display_present_id;
            prev_q = r.display_qpc;
        }
    }
    draw_graph(pres, disp, sum.target_ms);

    ImGui::SetNextItemWidth(160);
    ImGui::SliderFloat("Stats window", &stats_window_s_, 2.0f, 60.0f, "%.0f s");
    ImGui::SameLine();
    if (ImGui::Button("Reset stats")) session_->reset_stats();
    ImGui::SameLine();
    if (!session_->recording()) {
        if (ImGui::Button("Record CSV")) session_->start_recording();
    } else {
        if (ImGui::Button("Stop + save recording")) save_recording();
        ImGui::SameLine();
        ImGui::TextColored(kWarn, "recording: %zu frames", session_->recorded());
    }
    ImGui::SameLine();
    if (ImGui::Button("Close session")) {
        watcher_->forget(session_->pid());
        session_.reset();
        return;
    }

    if (ImGui::BeginTable("stats", 3, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("metric", ImGuiTableColumnFlags_WidthFixed, 260);
        ImGui::TableSetupColumn("Present (application-side)", ImGuiTableColumnFlags_WidthFixed, 210);
        ImGui::TableSetupColumn("Display (OS-reported)", ImGuiTableColumnFlags_WidthFixed, 210);
        ImGui::TableHeadersRow();
        auto row = [&](const char* name, double a, double b, const char* fmt, bool has_b) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(name);
            ImGui::TableNextColumn();
            ImGui::Text(fmt, a);
            ImGui::TableNextColumn();
            if (has_b) ImGui::Text(fmt, b); else ImGui::TextColored(kDim, "-");
        };
        const auto& P = sum.present;
        const auto& D = sum.display;
        const bool hd = sum.has_display;
        row("Average FPS", P.avg_fps, D.avg_fps, "%.3f", hd);
        row("Frametime mean (ms)", P.mean_ms, D.mean_ms, "%.3f", hd);
        row("Median (ms)", P.median_ms, D.median_ms, "%.3f", hd);
        row("95th percentile (ms)", P.p95_ms, D.p95_ms, "%.3f", hd);
        row("99th percentile (ms)", P.p99_ms, D.p99_ms, "%.3f", hd);
        row("99.9th percentile (ms)", P.p999_ms, D.p999_ms, "%.3f", hd);
        row("Std deviation (ms)", P.sd_ms, D.sd_ms, "%.4f", hd);
        row("Variance (ms^2)", P.variance_ms2, D.variance_ms2, "%.5f", hd);
        row("Pacing deviation mean (ms)", P.dev_mean_ms, D.dev_mean_ms, "%.4f", hd);
        row("Pacing deviation p99 (ms)", P.dev_p99_ms, D.dev_p99_ms, "%.4f", hd);
        row("Within +-0.25 ms (%)", P.within_025_pct, D.within_025_pct, "%.2f", hd);
        row("1% low (FPS)", P.low1_fps, D.low1_fps, "%.2f", hd);
        row("0.1% low (FPS)", P.low01_fps, D.low01_fps, "%.2f", hd);
        ImGui::EndTable();
    }
    ImGui::Text("Missed deadlines: %lld in window  |  limiter wait %.3f ms/frame (sleep %.0f us, spin %.0f us = %.2f%% of one core)  |  in Present %.3f ms",
                static_cast<long long>(sum.missed), sum.wait_ms_mean, sum.sleep_us_per_frame, sum.spin_us_per_frame, sum.spin_cpu_pct,
                sum.present_ms_mean);
    if (cfg.pacer.placement == Placement::Predictive && (cfg.pacer.mode == Mode::Precision || cfg.pacer.mode == Mode::VrrOptimized))
        ImGui::Text("Predicted game CPU time per frame: %.2f ms", st.predicted_work_us / 1000.0);
    ImGui::TextColored(kDim, "Display timing comes from DXGI frame statistics where Windows provides them; it is not a photon measurement.\n"
                             "Use the benchmark (PresentMon) for display ground truth.");
}

void App::draw_warnings() {
    const double t = now_s();
    std::erase_if(notes_, [&](auto& n) { return n.until < t; });
    if (notes_.empty()) return;
    ImGui::Separator();
    for (auto& n : notes_) ImGui::TextColored(n.error ? kErr : kOk, "%s", n.text.c_str());
}

void App::draw() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("Cadence", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                         ImGuiWindowFlags_NoBringToFrontOnFocus);
    draw_header();
    ImGui::Spacing();
    const float left = 250.0f * ImGui::GetFontSize() / 16.0f;
    draw_profiles(left);
    ImGui::SameLine();
    ImGui::BeginChild("main", ImVec2(0, 0));
    draw_editor();
    ImGui::Spacing();
    draw_session();
    draw_warnings();
    ImGui::EndChild();
    ImGui::End();
}

}  // namespace cadence::app
