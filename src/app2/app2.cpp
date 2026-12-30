#include "app2.h"
#include <commdlg.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include "diag.h"
#include "imgui.h"
#include "widgets.h"
#include "win/inject.h"
#include "win/storage.h"

#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "advapi32.lib")

namespace cadence::app2 {

namespace {

double now_s() { return static_cast<double>(GetTickCount64()) / 1000.0; }
std::string u8(const std::wstring& w) { return win::to_utf8(w); }
float S() { return ui::S(); }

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

// "Start with Windows": HKCU Run value (per user, reversible, only changed by the user's toggle).
const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const wchar_t* kRunValue = L"Cadence2";
bool autostart_enabled() {
    wchar_t buf[1024];
    DWORD sz = sizeof(buf);
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, RRF_RT_REG_SZ, nullptr, buf, &sz) == ERROR_SUCCESS;
}
bool set_autostart(bool on) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return false;
    LONG r;
    if (on) {
        wchar_t exe[MAX_PATH * 2];
        GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
        std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --tray";
        r = RegSetValueExW(k, kRunValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()),
                           static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        r = RegDeleteValueW(k, kRunValue);
        if (r == ERROR_FILE_NOT_FOUND) r = ERROR_SUCCESS;
    }
    RegCloseKey(k);
    return r == ERROR_SUCCESS;
}

const char* kModes[] = {"Off", "Precision", "Refresh-aligned", "VRR optimized"};
const char* kPlacements[] = {"Front edge", "Predictive", "Back edge"};
const int kPlacementOrder[] = {0, 2, 1};  // UI order -> Placement enum (front, predictive, back)

int placement_to_ui(Placement p) { return p == Placement::FrontEdge ? 0 : p == Placement::Predictive ? 1 : 2; }

std::string mode_label(const Profile& p) {
    if (p.pacer.mode == Mode::Off) return "Uncapped";
    std::string s = kModes[static_cast<int>(p.pacer.mode)];
    if (p.pacer.mode == Mode::Precision || p.pacer.mode == Mode::VrrOptimized)
        s += std::string("  \xC2\xB7  ") + kPlacements[placement_to_ui(p.pacer.placement)];
    return s;
}

}  // namespace

// ================================================================ lifecycle
App2::App2(HWND hwnd, bool dev) : hwnd_(hwnd), dev_(dev) {
    settings_file_ = win::app_data_dir() + (dev ? L"\\cadence2-dev.ini" : L"\\cadence2.ini");
    std::vector<std::string> errs;
    profiles_ = win::load_profiles(&errs);
    for (auto& e : errs) notify("profiles.ini " + e, 2);
    load_app_settings();
    sel_ = -1;
    if (const Profile* p = profiles_.find(cfg_.selected)) sel_ = static_cast<int>(p - profiles_.profiles.data());
    if (sel_ < 0 && !profiles_.profiles.empty()) sel_ = 0;
    start_with_windows_ = autostart_enabled();
    on_display_change();
    watcher_ = std::make_unique<app::Watcher>(hwnd_, WM_CADENCE2_WATCH);
    watcher_->set_profiles(profiles_);
    watcher_->start();
}

App2::~App2() {
    if (job_ && job_->th.joinable()) job_->th.join();
    watcher_.reset();
    if (dirty_) save_profiles_now();
    save_app_settings();
}

void App2::load_app_settings() {
    auto t = win::read_text_file(settings_file_);
    if (!t) return;
    std::string s = *t;
    size_t pos = 0;
    while (pos < s.size()) {
        size_t nl = s.find('\n', pos);
        std::string line = s.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = nl == std::string::npos ? s.size() : nl + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        bool b = v == "1";
        if (k == "always_on_top") cfg_.always_on_top = b;
        else if (k == "close_to_tray") cfg_.close_to_tray = b;
        else if (k == "show_frametime") cfg_.show_frametime = b;
        else if (k == "show_display") cfg_.show_display = b;
        else if (k == "show_latency") cfg_.show_latency = b;
        else if (k == "details_open") cfg_.details_open = b;
        else if (k == "graph_seconds") cfg_.graph_seconds = std::clamp(static_cast<float>(std::atof(v.c_str())), 2.0f, 60.0f);
        else if (k == "selected") cfg_.selected = v;
    }
}

void App2::save_app_settings() {
    if (const Profile* p = selected()) cfg_.selected = p->exe;
    char b[64];
    std::snprintf(b, sizeof b, "%.0f", cfg_.graph_seconds);
    std::string s = "; Cadence 2 window settings\n";
    s += "always_on_top=" + std::string(cfg_.always_on_top ? "1" : "0") + "\n";
    s += "close_to_tray=" + std::string(cfg_.close_to_tray ? "1" : "0") + "\n";
    s += "show_frametime=" + std::string(cfg_.show_frametime ? "1" : "0") + "\n";
    s += "show_display=" + std::string(cfg_.show_display ? "1" : "0") + "\n";
    s += "show_latency=" + std::string(cfg_.show_latency ? "1" : "0") + "\n";
    s += "details_open=" + std::string(cfg_.details_open ? "1" : "0") + "\n";
    s += "graph_seconds=" + std::string(b) + "\n";
    s += "selected=" + cfg_.selected + "\n";
    win::write_text_file(settings_file_, s);
}

void App2::set_always_on_top(bool on) {
    cfg_.always_on_top = on;
    SetWindowPos(hwnd_, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    save_app_settings();
}

void App2::notify(const std::string& msg, int severity) {
    notes_.push_back({msg, severity, now_s() + (severity ? 10.0 : 5.0)});
    anim_until_ = now_s() + 0.5;
}

Profile* App2::selected() {
    return (sel_ >= 0 && sel_ < static_cast<int>(profiles_.profiles.size())) ? &profiles_.profiles[sel_] : nullptr;
}

void App2::select(int index) {
    sel_ = index;
    buf_for_ = -2;
    fps_box_for_ = -2;
    save_app_settings();
}

void App2::save_profiles_now() {
    if (win::save_profiles(profiles_)) dirty_ = false;
    else notify("Could not write " + u8(win::profiles_path()), 2);
    watcher_->set_profiles(profiles_);
}

void App2::on_display_change() {
    displays_ = win::enumerate_displays();
    tearing_ = win::tearing_supported();
    vrr_setting_ = win::windows_vrr_setting();
}

double App2::display_hz() const {
    if (session_ && session_->shared().status.refresh_hz_nominal > 0) return session_->shared().status.refresh_hz_nominal;
    for (auto& d : displays_) if (d.primary) return d.refresh_hz;
    return displays_.empty() ? 0.0 : displays_.front().refresh_hz;
}

bool App2::session_matches(const Profile& p) const {
    return session_ && iequals(u8(session_->exe()), p.exe);
}

const std::vector<win::ProcessEntry>& App2::processes() {
    // One process snapshot per second at most; the UI asks "is X running?" every frame.
    if (GetTickCount64() - proc_cache_at_ > 1000) {
        proc_cache_ = win::list_processes();
        proc_cache_at_ = GetTickCount64();
    }
    return proc_cache_;
}

DWORD App2::running_pid(const Profile& p) {
    if (p.exe.empty()) return 0;
    const std::wstring exe = win::to_wide(p.exe);
    for (auto& e : processes()) if (_wcsicmp(e.exe.c_str(), exe.c_str()) == 0) return e.pid;
    return 0;
}

void App2::refresh_picker() {
    picker_ = win::list_session_processes();
    // Apps with a window first (most likely the game), then the rest; Windows' own last.
    std::sort(picker_.begin(), picker_.end(), [](const win::SessionProcess& a, const win::SessionProcess& b) {
        if (a.has_window != b.has_window) return a.has_window;
        if (a.system != b.system) return !a.system;
        return _wcsicmp(a.exe.c_str(), b.exe.c_str()) < 0;
    });
    // One row per exe name (games often run several processes with the same name).
    std::vector<win::SessionProcess> unique;
    for (auto& p : picker_) {
        bool dup = false;
        for (auto& u : unique) if (_wcsicmp(u.exe.c_str(), p.exe.c_str()) == 0) { dup = true; break; }
        if (!dup) unique.push_back(std::move(p));
    }
    picker_.swap(unique);
    picker_at_ = GetTickCount64();
}

void App2::on_watch_event() {
    for (auto& ev : watcher_->take_events()) {
        notify(u8(ev.message), ev.attached ? 0 : 2);
        if (ev.attached && !session_) {
            session_ = std::make_unique<app::Session>(std::move(ev.result), ev.exe);
            if (const Profile* p = profiles_.find(u8(ev.exe))) select(static_cast<int>(p - profiles_.profiles.data()));
        }
    }
}

// ================================================================ actions
bool App2::applied() const {
    const Profile* p = (sel_ >= 0 && sel_ < static_cast<int>(profiles_.profiles.size())) ? &profiles_.profiles[sel_] : nullptr;
    if (!p) return false;
    // The FPS box must agree with the profile (0 = uncapped).
    double want = p->pacer.mode == Mode::Off ? 0.0 : p->pacer.fps;
    if (p->pacer.mode != Mode::VrrOptimized && std::fabs(fps_box_ - want) > 1e-6) return false;
    if (dirty_) return false;
    if (session_matches(*p)) {
        proto::Config a = win::to_wire(*p), b = session_->shared().config;
        return std::memcmp(&a, &b, sizeof a) == 0;
    }
    return p->auto_attach;  // armed for the next launch
}

void App2::apply() {
    Profile* p = selected();
    if (!p) { notify("Pick a game first (Limiting \xE2\x96\xBE)", 1); return; }
    // FPS box: 0 = uncapped (like framepacer); any other value runs the limiter.
    if (p->pacer.mode != Mode::VrrOptimized) {
        if (fps_box_ <= 0.0) p->pacer.mode = Mode::Off;
        else {
            p->pacer.fps = std::clamp(fps_box_, 1.0, 1000.0);
            if (p->pacer.mode == Mode::Off) p->pacer.mode = Mode::Precision;
        }
    }
    if (session_matches(*p)) {
        save_profiles_now();
        win::publish_config(session_->shared(), win::to_wire(*p));
        session_->reset_stats();
        notify("Applied to " + p->exe);
        return;
    }
    if (DWORD pid = running_pid(*p); pid && !session_) {
        save_profiles_now();
        start_attach(pid, win::to_wide(p->exe));
        return;
    }
    // Not running: arm auto-attach so the setting applies when the game starts.
    p->auto_attach = true;
    save_profiles_now();
    notify("Saved. Cadence will limit " + p->exe + " when it starts.");
}

void App2::attach_to(DWORD pid, const std::wstring& exe) { start_attach(pid, exe); }

void App2::start_attach(DWORD pid, const std::wstring& exe) {
    if (session_) { notify("Already attached to " + u8(session_->exe()) + ". Close that session first.", 1); return; }
    if (job_) { notify("Busy: " + job_->what, 1); return; }
    Profile* p = profiles_.find(u8(exe));
    if (!p) return;
    job_ = std::make_unique<Job>();
    job_->exe = exe;
    job_->what = "Attaching to " + u8(exe) + "...";
    Profile prof = *p;  // the worker gets its own copy
    Job* j = job_.get();
    HWND hwnd = hwnd_;
    // Developer instance only: simulate a slow game (DLL load taking seconds) to test that the
    // UI stays responsive. Never active in a normal launch.
    DWORD test_delay = 0;
    if (dev_) {
        wchar_t v[16] = {};
        if (GetEnvironmentVariableW(L"CADENCE_TEST_ATTACH_DELAY_MS", v, 16)) test_delay = static_cast<DWORD>(_wtoi(v));
    }
    diag::set_action(j->what);
    j->th = std::thread([j, pid, prof, hwnd, test_delay] {
        if (test_delay) Sleep(test_delay);
        j->result = win::attach(pid, prof);
        j->done = true;
        PostMessageW(hwnd, WM_NULL, 0, 0);  // wake the UI loop
    });
}

void App2::start_launch(const Profile& p) {
    if (session_) { notify("Close the current session first", 1); return; }
    if (job_) { notify("Busy: " + job_->what, 1); return; }
    job_ = std::make_unique<Job>();
    job_->exe = win::to_wide(p.exe);
    job_->launch = true;
    job_->what = "Starting " + p.exe + "...";
    Profile prof = p;
    Job* j = job_.get();
    HWND hwnd = hwnd_;
    diag::set_action(j->what);
    j->th = std::thread([j, prof, hwnd] {
        j->result = win::launch(win::to_wide(prof.path), win::to_wide(prof.args), L"", prof);
        j->done = true;
        PostMessageW(hwnd, WM_NULL, 0, 0);
    });
}

void App2::poll_job() {
    if (!job_ || !job_->done) return;
    job_->th.join();
    std::unique_ptr<Job> j = std::move(job_);
    diag::set_action("");
    win::InjectResult& r = j->result;
    if (!r.ok) { notify(u8(r.error), 2); return; }
    notify((j->launch ? "Started " : "Attached to ") + u8(j->exe) + (r.error.empty() ? "" : " - " + u8(r.error)));
    watcher_->forget(r.pid);
    proc_cache_at_ = 0;
    if (!session_) session_ = std::make_unique<app::Session>(std::move(r), j->exe);
}

void App2::launch_selected() {
    Profile* p = selected();
    if (!p) return;
    if (p->path.empty()) {
        std::wstring f = file_dialog(hwnd_, false, L"Programs (*.exe)\0*.exe\0", L"exe");
        if (f.empty()) return;
        p->path = u8(f);
        p->exe = u8(win::file_name_of(f));
        buf_for_ = -2;
    }
    save_profiles_now();
    start_launch(*p);
}

void App2::stop_limiter() {
    if (!session_) return;
    Profile off = win::from_wire(session_->shared().config);
    off.pacer.mode = Mode::Off;
    win::publish_config(session_->shared(), win::to_wire(off));
    session_->reset_stats();
    fps_box_ = 0.0;
    if (Profile* p = selected(); p && session_matches(*p)) { p->pacer.mode = Mode::Off; save_profiles_now(); }
    notify("Limiter off (uncapped). Cadence stays loaded as a pass-through.");
}

// Selects (creating if needed) the profile for an executable.
void App2::select_exe(const std::wstring& exe, DWORD pid_hint) {
    std::string ex = u8(exe);
    Profile* p = profiles_.find(ex);
    if (!p) {
        Profile np = selected() ? *selected() : default_profile();
        np.exe = ex;
        np.name = ex;
        np.path.clear();
        np.args.clear();
        np.auto_attach = false;
        if (pid_hint) if (auto path = win::process_image_path(pid_hint)) np.path = u8(*path);
        profiles_.profiles.push_back(np);
        p = &profiles_.profiles.back();
        ScanVerdict v = pid_hint ? win::scan_process(pid_hint) : win::scan_executable(win::to_wide(np.path));
        if (v.protected_game) notify("Protected game - Cadence will refuse to load into it: " + v.reason, 2);
        save_profiles_now();
    }
    select(static_cast<int>(p - profiles_.profiles.data()));
}

void App2::export_profiles() {
    std::wstring f = file_dialog(hwnd_, true, L"Cadence profiles (*.ini)\0*.ini\0", L"ini", L"cadence-profiles.ini");
    if (f.empty()) return;
    if (win::write_text_file(f, profiles_.serialize())) notify("Exported " + std::to_string(profiles_.profiles.size()) + " profile(s)");
    else notify("Export failed", 2);
}

void App2::import_profiles() {
    std::wstring f = file_dialog(hwnd_, false, L"Cadence profiles (*.ini)\0*.ini\0All files\0*.*\0", L"ini");
    if (f.empty()) return;
    auto t = win::read_text_file(f);
    if (!t) { notify("Cannot read file", 2); return; }
    std::vector<std::string> errs;
    int n = profiles_.merge(ProfileSet::parse(*t, &errs));
    for (auto& e : errs) notify(e, 1);
    buf_for_ = -2;
    save_profiles_now();
    notify("Imported " + std::to_string(n) + " profile(s)");
}

void App2::save_recording() {
    if (!session_) return;
    auto recs = session_->stop_recording();
    if (recs.empty()) { notify("Nothing recorded", 1); return; }
    std::wstring f = file_dialog(hwnd_, true, L"CSV (*.csv)\0*.csv\0", L"csv", L"cadence-recording.csv");
    if (f.empty()) return;
    RecordSummary s = summarize_records(recs, session_->qpc_freq(), session_->shared().status.effective_fps);
    bool ok = win::write_text_file(f, records_to_csv(recs, session_->qpc_freq())) &&
              win::write_text_file(f + L".summary.txt", summary_to_text(s));
    notify(ok ? "Saved " + std::to_string(recs.size()) + " frames" : "Could not write the recording", ok ? 0 : 2);
}

// ================================================================ main page
void App2::draw() {
    poll_job();
    // Debounced auto-save of profile edits.
    if (dirty_ && GetTickCount64() - dirty_at_ > 600) save_profiles_now();
    if (session_ && !session_->alive()) {
        notify(u8(session_->exe()) + " exited");
        if (session_->recording()) save_recording();
        watcher_->forget(session_->pid());
        session_.reset();
    }
    if (session_) session_->poll();
    if (anim_until_ > 0 && now_s() > anim_until_) anim_until_ = 0;

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("Cadence2", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                          ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
    if (page_ == Page::Main) draw_main(); else draw_settings();
    ImGui::End();
}

void App2::draw_main() {
    Profile* p = selected();
    if (fps_box_for_ != sel_) {
        fps_box_ = p ? (p->pacer.mode == Mode::Off ? 0.0 : p->pacer.fps) : 60.0;
        fps_box_for_ = sel_;
    }
    draw_top_row();
    // "Limiting: game.exe v"   ...   mode chip
    ui::TextDim("Limiting:");
    ImGui::SameLine(0, 4 * S());
    std::string target = p ? p->exe : "choose a game";
    if (session_ && p && session_matches(*p)) target += "  \xE2\x97\x8F";  // running dot
    float y = ImGui::GetCursorPosY();
    ImGui::SetCursorPosY(y - 3 * S());
    if (ui::LinkButton((target + "##target").c_str())) {
        refresh_picker();
        search_[0] = 0;
        focus_search_ = true;
        ImGui::OpenPopup("target");
    }
    draw_target_popup();
    if (p) {
        std::string ml = mode_label(*p) + "##mode";
        float w = ImGui::CalcTextSize(ml.c_str(), nullptr, true).x + 26 * S();
        ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - w);
        if (ui::LinkButton(ml.c_str())) page_ = Page::Settings;
        ui::HelpTip("Pacing mode - click to change (Settings)");
    }
    draw_status_line();
    if (job_) ui::InfoBar(0, (job_->what + "  The window stays usable; the game may pause for a moment.").c_str());
    draw_warnings();

    // Graph fills the remaining height; details (if open) get a fixed share below it.
    const float legend_h = ImGui::GetFrameHeight() + 8 * S();
    const float details_h = cfg_.details_open ? 330 * S() : ImGui::GetFrameHeight() + 6 * S();
    float graph_h = ImGui::GetContentRegionAvail().y - legend_h - details_h - 10 * S();
    graph_h = std::max(graph_h, 140 * S());
    draw_graph(graph_h);
    draw_details();
}

void App2::draw_top_row() {
    if (ui::IconButton("##menu", ui::icon::menu, false, "Settings")) page_ = Page::Settings;
    ImGui::SameLine(0, 6 * S());
    if (ui::WindowsButton("##autostart", start_with_windows_,
                          dev_ ? "Disabled in the developer instance"
                          : start_with_windows_ ? "Starts with Windows in the system tray (click to turn off)"
                                                : "Start with Windows in the system tray") && !dev_) {
        if (set_autostart(!start_with_windows_)) start_with_windows_ = !start_with_windows_;
        else notify("Could not change the Windows startup entry", 2);
    }
    ImGui::SameLine(0, 6 * S());
    if (ui::IconButton("##pin", cfg_.always_on_top ? ui::icon::pin : ui::icon::unpin, cfg_.always_on_top,
                       cfg_.always_on_top ? "Always on top (click to turn off)" : "Keep this window on top of your game"))
        set_always_on_top(!cfg_.always_on_top);

    // FPS box + Apply, right aligned (framepacer layout).
    const float apply_w = 104 * S(), box_w = 78 * S();
    const float bh = ImGui::GetFrameHeight() + 4 * S();
    ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - apply_w - box_w - 8 * S());
    Profile* p = selected();
    const bool vrr = p && p->pacer.mode == Mode::VrrOptimized;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10 * S(), (bh - ImGui::GetFontSize()) * 0.5f));
    ImGui::PushFont(ui::semibold());
    ImGui::SetNextItemWidth(box_w);
    if (vrr) {
        double cap = p->effective_fps(display_hz());
        char b[32];
        std::snprintf(b, sizeof b, "%.1f", cap);
        ImGui::BeginDisabled();
        ImGui::InputText("##fpsv", b, sizeof b, ImGuiInputTextFlags_ReadOnly);
        ImGui::EndDisabled();
        ui::HelpTip("VRR optimized: the cap follows the display (change headroom in Settings).");
    } else {
        ImGui::InputDouble("##fps", &fps_box_, 0, 0, "%g");
        ui::HelpTip("Target FPS. 0 = uncapped. Fractions allowed (e.g. 59.94). Enter applies.");
        if (ImGui::IsItemDeactivatedAfterEdit() && ImGui::IsKeyPressed(ImGuiKey_Enter)) apply();
        fps_box_ = std::clamp(fps_box_, 0.0, 1000.0);
    }
    ImGui::PopFont();
    ImGui::PopStyleVar();
    ImGui::SameLine(0, 8 * S());
    const bool ok = applied();
    if (job_) ui::Button("Working...", apply_w, false);
    else if (ok) { if (ui::Button("Applied", apply_w)) apply(); }
    else if (ui::AccentButton("Apply", apply_w)) apply();
    ImGui::Dummy(ImVec2(0, 2 * S()));
}

void App2::draw_target_popup() {
    ImGui::SetNextWindowSizeConstraints(ImVec2(420 * S(), 0), ImVec2(560 * S(), 560 * S()));
    if (!ImGui::BeginPopup("target")) return;
    // Live: the list refreshes every 2 s while open (a game started meanwhile shows up).
    if (GetTickCount64() - picker_at_ > 2000) refresh_picker();
    if (focus_search_) { ImGui::SetKeyboardFocusHere(); focus_search_ = false; }
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##search", "Search running programs (name or window title)", search_, sizeof search_);
    auto lower = [](std::string s) { for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32); return s; };
    const std::string q = lower(search_);
    auto match = [&](const std::string& a, const std::string& b) {
        return q.empty() || lower(a).find(q) != std::string::npos || lower(b).find(q) != std::string::npos;
    };
    ImGui::BeginChild("##plist", ImVec2(0, 380 * S()), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
    ui::TextDim("Your games");
    int shown_games = 0;
    for (int i = 0; i < static_cast<int>(profiles_.profiles.size()); i++) {
        auto& pr = profiles_.profiles[i];
        if (!match(pr.name, pr.exe)) continue;
        bool running = running_pid(pr) != 0;
        std::string label = std::string(running ? "\xE2\x97\x8F  " : "    ") + pr.name + "##p" + std::to_string(i);
        if (ImGui::Selectable(label.c_str(), i == sel_)) { select(i); ImGui::CloseCurrentPopup(); }
        if (pr.exe != pr.name) { ImGui::SameLine(); ui::TextDim("%s", pr.exe.c_str()); }
        shown_games++;
    }
    if (!shown_games) ui::TextDim(profiles_.profiles.empty() ? "    none yet" : "    no match");
    // Running processes, three groups.
    const char* headers[] = {"Apps with a window", "Background processes", "Windows processes"};
    for (int group = 0; group < 3; group++) {
        bool header_done = false;
        for (auto& e : picker_) {
            int g = e.has_window ? 0 : (e.system ? 2 : 1);
            if (g != group || profiles_.find(u8(e.exe))) continue;
            const std::string exe = u8(e.exe), title = u8(e.title);
            if (!match(exe, title)) continue;
            if (!header_done) { ImGui::Dummy(ImVec2(0, 2 * S())); ui::TextDim("%s", headers[group]); header_done = true; }
            std::string label = "    " + exe + "##r" + std::to_string(e.pid);
            if (ImGui::Selectable(label.c_str())) { select_exe(e.exe, e.pid); ImGui::CloseCurrentPopup(); }
            if (!title.empty()) {
                ImGui::SameLine();
                std::string t = title.size() > 48 ? title.substr(0, 45) + "..." : title;
                ui::TextDim("%s", t.c_str());
            }
            if (ImGui::IsItemHovered() && !e.path.empty()) ImGui::SetTooltip("%s", u8(e.path).c_str());
        }
    }
    ImGui::EndChild();
    ImGui::Separator();
    ui::TextDim("%zu programs running  \xC2\xB7  updates every 2 s", picker_.size());
    if (ImGui::Selectable("    Browse for a game (.exe)...")) {
        std::wstring f = file_dialog(hwnd_, false, L"Programs (*.exe)\0*.exe\0", L"exe");
        if (!f.empty()) {
            select_exe(win::file_name_of(f), 0);
            if (Profile* p = selected(); p && p->path.empty()) { p->path = u8(f); buf_for_ = -2; save_profiles_now(); }
            ScanVerdict v = win::scan_executable(f);
            if (v.protected_game) notify("Protected game - Cadence will refuse to load into it: " + v.reason, 2);
        }
    }
    ImGui::EndPopup();
}

void App2::draw_status_line() {
    Profile* p = selected();
    char line[256];
    if (session_ && p && session_matches(*p)) {
        const auto& st = session_->shared().status;
        const auto& rec = session_->recent();
        // FPS / frametime over the last second; latency = frame start -> real Present.
        double fps = 0, ft = 0, lat = 0;
        const double f = session_->qpc_freq();
        if (rec.size() > 2) {
            int64_t from = rec.back().present_start - static_cast<int64_t>(f);
            size_t n = 0, i0 = rec.size() - 1;
            while (i0 > 0 && rec[i0 - 1].present_start >= from) i0--;
            for (size_t i = std::max<size_t>(i0, 1); i < rec.size(); i++) {
                ft += (rec[i].present_start - rec[i - 1].present_start) * 1e3 / f;
                lat += (rec[i].present_start - rec[i - 1].release) * 1e3 / f;
                n++;
            }
            if (n) { ft /= n; lat /= n; fps = ft > 0 ? 1000.0 / ft : 0; }
        }
        std::string api = (st.api_flags & proto::kApiD3D12) ? "D3D12" : (st.api_flags & proto::kApiD3D11) ? "D3D11"
                        : (st.api_flags & proto::kApiD3D10) ? "D3D10" : "DXGI";
        std::snprintf(line, sizeof line, "FPS: %.0f  |  Time: %.2f ms  |  Latency: %.1f ms  |  API: %s (%d-bit)", fps, ft, lat,
                      api.c_str(), st.dll_bits);
    } else if (p && session_) {
        std::snprintf(line, sizeof line, "Attached to %s - select it to see its graph", u8(session_->exe()).c_str());
    } else if (p && running_pid(*p)) {
        std::snprintf(line, sizeof line, "%s is running - press Apply to start limiting", p->exe.c_str());
    } else if (p) {
        std::snprintf(line, sizeof line, p->auto_attach ? "Waiting for %s - limits automatically when it starts"
                                                         : "%s is not running - Apply arms it for the next launch", p->exe.c_str());
    } else {
        std::snprintf(line, sizeof line, "Pick a game with Limiting, set the FPS, press Apply.");
    }
    ui::TextDim("%s", line);
}

void App2::draw_warnings() {
    const double t = now_s();
    std::erase_if(notes_, [&](auto& n) { return n.until < t; });
    for (auto& n : notes_) ui::InfoBar(n.severity, n.text.c_str());
    if (!session_) return;
    const auto& st = session_->shared().status;
    Profile cfg = win::from_wire(session_->shared().config);
    if (st.init_state == proto::kInitFailed)
        ui::InfoBar(2, "DXGI hook failed - this game may use Vulkan/OpenGL/D3D9, which Cadence does not support.");
    else if (st.init_state == proto::kInitHooked && st.presents == 0)
        ui::InfoBar(1, "No DXGI Present seen yet (Vulkan/OpenGL/D3D9 games are not supported).");
    if (st.api_flags & proto::kApiFrameGen)
        ui::InfoBar(1, "Frame generation (DLSS-G) detected: the cap applies to output frames, including generated ones.");
    if (cfg.pacer.mode == Mode::RefreshAligned) {
        auto rs = static_cast<RefreshState>(st.refresh_state);
        if (rs == RefreshState::Unstable) ui::InfoBar(1, "Refresh cadence unstable - VRR is probably active. Using the precision limiter.");
        if (rs == RefreshState::NoSignal) ui::InfoBar(1, "No vblank signal (display asleep or starting). Using the precision limiter.");
    }
    if (cfg.pacer.mode == Mode::VrrOptimized && st.last_sync_interval > 0)
        ui::InfoBar(0, "The game uses in-game V-Sync. With G-SYNC prefer driver V-Sync and in-game V-Sync off.");
}

// ---------------------------------------------------------------- graph
void App2::draw_graph(float height) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = ImGui::GetContentRegionAvail().x;
    ImVec2 p0 = ImGui::GetCursorScreenPos(), p1(p0.x + w, p0.y + height);
    ImGui::InvisibleButton("##graph", ImVec2(w, height));
    const bool hovered = ImGui::IsItemHovered();
    dl->AddRectFilled(p0, p1, ui::col::card, 7 * S());
    dl->AddRect(p0, p1, IM_COL32(56, 56, 56, 255), 7 * S());
    // Grid: framepacer-style vertical lines + a few horizontal ones.
    const float pad = 1.0f;
    for (int i = 1; i < 12; i++) {
        float x = p0.x + w * i / 12.0f;
        dl->AddLine(ImVec2(x, p0.y + pad), ImVec2(x, p1.y - pad), ui::col::grid);
    }

    Profile* sel = selected();
    if (!session_ || !sel || !session_matches(*sel)) {
        const char* msg = session_ ? "Select the attached game to see its graph" : "No game attached";
        ImVec2 ts = ImGui::CalcTextSize(msg);
        dl->AddText(ImVec2(p0.x + (w - ts.x) * 0.5f, p0.y + (height - ts.y) * 0.5f), ui::col::text_dim, msg);
        ImGui::Dummy(ImVec2(0, 2 * S()));
        // legend row still shown for consistency
        ui::LegendChip("Frametime", ui::col::accent, &cfg_.show_frametime);
        ImGui::SameLine(0, 6 * S());
        ui::LegendChip("Display", ui::col::display, &cfg_.show_display);
        ImGui::SameLine(0, 6 * S());
        ui::LegendChip("Latency", ui::col::latency, &cfg_.show_latency);
        return;
    }

    const auto& rec = session_->recent();
    const auto& st = session_->shared().status;
    const double f = session_->qpc_freq();
    const bool limiting = st.effective_fps > 0;
    // Series over the window: frametime (Present-to-Present), latency (frame start -> Present),
    // display interval (OS-reported, only for consecutive displayed presents).
    std::vector<float> ft, lat, disp;
    if (rec.size() > 2) {
        int64_t from = rec.back().present_start - static_cast<int64_t>(cfg_.graph_seconds * f);
        size_t i0 = rec.size() - 1;
        while (i0 > 1 && rec[i0 - 1].present_start >= from) i0--;
        uint32_t prev_id = 0;
        int64_t prev_q = 0;
        for (size_t i = std::max<size_t>(i0, 1); i < rec.size(); i++) {
            ft.push_back(static_cast<float>((rec[i].present_start - rec[i - 1].present_start) * 1e3 / f));
            lat.push_back(static_cast<float>((rec[i].present_start - rec[i - 1].release) * 1e3 / f));
            float d = NAN;
            if ((rec[i].flags & proto::kRecDisplayValid) && rec[i].display_present_id != prev_id) {
                if (prev_id && rec[i].display_present_id == prev_id + 1) d = static_cast<float>((rec[i].display_qpc - prev_q) * 1e3 / f);
                prev_id = rec[i].display_present_id;
                prev_q = rec[i].display_qpc;
            }
            disp.push_back(d);
        }
    }
    const size_t n = ft.size();
    // Y scale: target in the middle (framepacer-like), stretched for spikes up to 4x target.
    double target = limiting ? 1000.0 / st.effective_fps : 0.0;
    if (target <= 0 && n) { std::vector<float> s = ft; std::nth_element(s.begin(), s.begin() + s.size() / 2, s.end()); target = s[s.size() / 2]; }
    if (target <= 0) target = 16.667;
    double hi = target * 2.0;
    for (float v : ft) hi = std::max(hi, static_cast<double>(v) * 1.08);
    hi = std::min(hi, target * 4.0);
    const float top = p0.y + 8 * S(), bot = p1.y - 4 * S();
    auto ys = [&](double v) { return bot - static_cast<float>(std::clamp(v / hi, 0.0, 1.0)) * (bot - top); };
    dl->AddLine(ImVec2(p0.x + 1, ys(target)), ImVec2(p1.x - 1, ys(target)), IM_COL32(255, 255, 255, 36));

    if (n >= 2) {
        // One column per pixel: max frametime in the column (keeps spikes visible).
        const int cols = std::max(2, static_cast<int>(w - 2));
        auto col_of = [&](size_t i) { return static_cast<int>(static_cast<double>(i) * (cols - 1) / (n - 1)); };
        std::vector<float> cft(cols, NAN), clat(cols, NAN), cdisp(cols, NAN);
        for (size_t i = 0; i < n; i++) {
            int c = col_of(i);
            cft[c] = std::isnan(cft[c]) ? ft[i] : std::max(cft[c], ft[i]);
            clat[c] = std::isnan(clat[c]) ? lat[i] : std::max(clat[c], lat[i]);
            if (!std::isnan(disp[i])) cdisp[c] = std::isnan(cdisp[c]) ? disp[i] : std::max(cdisp[c], disp[i]);
        }
        for (int c = 1; c < cols; c++) {  // fill gaps (fewer frames than pixels)
            if (std::isnan(cft[c])) cft[c] = cft[c - 1];
            if (std::isnan(clat[c])) clat[c] = clat[c - 1];
        }
        const ImU32 line = limiting ? ui::col::accent : ui::col::idle_line;
        const ImU32 fill = limiting ? ui::col::accent_fill : ui::col::idle_fill;
        auto x_of = [&](int c) { return p0.x + 1 + static_cast<float>(c); };
        if (cfg_.show_frametime) {
            for (int c = 1; c < cols; c++) {
                ImVec2 a(x_of(c - 1), ys(cft[c - 1])), b(x_of(c), ys(cft[c]));
                dl->AddQuadFilled(a, b, ImVec2(b.x, bot), ImVec2(a.x, bot), fill);
            }
            std::vector<ImVec2> pts(cols);
            for (int c = 0; c < cols; c++) pts[c] = ImVec2(x_of(c), ys(cft[c]));
            dl->AddPolyline(pts.data(), cols, line, 0, 1.6f * S());
        }
        if (cfg_.show_latency) {
            std::vector<ImVec2> pts(cols);
            for (int c = 0; c < cols; c++) pts[c] = ImVec2(x_of(c), ys(clat[c]));
            dl->AddPolyline(pts.data(), cols, ui::col::latency, 0, 1.3f * S());
        }
        if (cfg_.show_display) {
            std::vector<ImVec2> seg;
            for (int c = 0; c < cols; c++) {
                if (std::isnan(cdisp[c])) continue;
                seg.push_back(ImVec2(x_of(c), ys(cdisp[c])));
            }
            if (seg.size() >= 2) dl->AddPolyline(seg.data(), static_cast<int>(seg.size()), ui::col::display, 0, 1.3f * S());
        }
        // Hover readout.
        if (hovered) {
            float mx = ImGui::GetIO().MousePos.x;
            size_t i = static_cast<size_t>(std::clamp((mx - p0.x) / w, 0.0f, 1.0f) * (n - 1));
            dl->AddLine(ImVec2(mx, p0.y + 2), ImVec2(mx, p1.y - 2), IM_COL32(255, 255, 255, 60));
            ImGui::BeginTooltip();
            ImGui::Text("Frametime  %.3f ms  (%.1f FPS)", ft[i], ft[i] > 0 ? 1000.0f / ft[i] : 0.0f);
            ImGui::Text("Latency    %.2f ms  (frame start \xE2\x86\x92 Present)", lat[i]);
            if (!std::isnan(disp[i])) ImGui::Text("Display    %.3f ms  (OS-reported)", disp[i]);
            ImGui::EndTooltip();
        }
    }
    // Axis labels.
    char b[32];
    std::snprintf(b, sizeof b, "%.1f ms", hi);
    dl->AddText(ImVec2(p0.x + 8 * S(), p0.y + 4 * S()), IM_COL32(170, 170, 170, 200), b);
    std::snprintf(b, sizeof b, "%.2f ms", target);
    dl->AddText(ImVec2(p0.x + 8 * S(), ys(target) - ImGui::GetFontSize() - 2 * S()), IM_COL32(170, 170, 170, 200), b);

    // Legend / series toggles + window length.
    ImGui::Dummy(ImVec2(0, 2 * S()));
    ui::LegendChip("Frametime", ui::col::accent, &cfg_.show_frametime);
    ImGui::SameLine(0, 6 * S());
    ui::LegendChip("Display", ui::col::display, &cfg_.show_display);
    ui::HelpTip("Display interval as reported by Windows (DXGI frame statistics). Not available in every mode.");
    ImGui::SameLine(0, 6 * S());
    ui::LegendChip("Latency", ui::col::latency, &cfg_.show_latency);
    ui::HelpTip("Frame start \xE2\x86\x92 Present: how old the frame's input/animation sample is when it is submitted.");
    ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - 92 * S());
    ImGui::SetNextItemWidth(92 * S());
    const char* spans[] = {"5 s", "10 s", "30 s", "60 s"};
    const float vals[] = {5, 10, 30, 60};
    int cur = 1;
    for (int i = 0; i < 4; i++) if (std::fabs(cfg_.graph_seconds - vals[i]) < 0.5f) cur = i;
    if (ImGui::Combo("##span", &cur, spans, 4)) { cfg_.graph_seconds = vals[cur]; save_app_settings(); }
}

// ---------------------------------------------------------------- details
void App2::draw_details() {
    ImGui::Dummy(ImVec2(0, 2 * S()));
    std::string hdr = std::string(cfg_.details_open ? ui::icon::up : ui::icon::down) + "  Details";
    ImGui::PushFont(ui::semibold());
    bool toggle = ui::LinkButton((hdr + "##details").c_str(), false);
    ImGui::PopFont();
    if (toggle) { cfg_.details_open = !cfg_.details_open; save_app_settings(); }
    if (!cfg_.details_open) return;
    Profile* sel = selected();
    if (!session_ || !sel || !session_matches(*sel)) {
        ui::TextDim("Statistics appear while the selected game is attached.");
        return;
    }
    const auto& rec = session_->recent();
    const double f = session_->qpc_freq();
    std::vector<proto::FrameRecord> win_recs;
    if (!rec.empty()) {
        int64_t from = rec.back().present_start - static_cast<int64_t>(cfg_.graph_seconds * f);
        auto it = std::lower_bound(rec.begin(), rec.end(), from, [](const proto::FrameRecord& r, int64_t t) { return r.present_start < t; });
        win_recs.assign(it, rec.end());
    }
    const auto& st = session_->shared().status;
    RecordSummary sum = summarize_records(win_recs, f, st.effective_fps);
    if (ImGui::BeginTable("stats", 3, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch, 1.4f);
        ImGui::TableSetupColumn("Present", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Display", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableNextRow();
        ImGui::TableNextColumn(); ui::TextDim("last %.0f s", cfg_.graph_seconds);
        ImGui::TableNextColumn(); ui::TextDim("Present");
        ImGui::TableNextColumn(); ui::TextDim("Display (OS)");
        auto row = [&](const char* name, double a, double b, const char* fmt) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn(); ImGui::TextUnformatted(name);
            ImGui::TableNextColumn(); ImGui::Text(fmt, a);
            ImGui::TableNextColumn();
            if (sum.has_display) ImGui::Text(fmt, b); else ui::TextDim("-");
        };
        const auto& P = sum.present;
        const auto& D = sum.display;
        row("Average FPS", P.avg_fps, D.avg_fps, "%.2f");
        row("1% low FPS", P.low1_fps, D.low1_fps, "%.1f");
        row("0.1% low FPS", P.low01_fps, D.low01_fps, "%.1f");
        row("Median ms", P.median_ms, D.median_ms, "%.3f");
        row("p95 ms", P.p95_ms, D.p95_ms, "%.3f");
        row("p99 ms", P.p99_ms, D.p99_ms, "%.3f");
        row("p99.9 ms", P.p999_ms, D.p999_ms, "%.3f");
        row("Std deviation ms", P.sd_ms, D.sd_ms, "%.4f");
        row("Pacing deviation p99 ms", P.dev_p99_ms, D.dev_p99_ms, "%.4f");
        row("Within \xC2\xB1" "0.25 ms %", P.within_025_pct, D.within_025_pct, "%.1f");
        ImGui::EndTable();
    }
    ui::TextDim("Missed deadlines %lld  \xC2\xB7  wait %.2f ms/frame  \xC2\xB7  spin %.0f us = %.2f%% of a core  \xC2\xB7  spin window %.0f us",
                static_cast<long long>(sum.missed), sum.wait_ms_mean, sum.spin_us_per_frame, sum.spin_cpu_pct, st.spin_margin_us);
    if (!session_->recording()) {
        if (ui::Button((std::string(ui::icon::record) + "  Record CSV").c_str())) session_->start_recording();
    } else {
        if (ui::AccentButton((std::string(ui::icon::stop) + "  Stop & save").c_str())) save_recording();
        ImGui::SameLine();
        ui::TextDim("recording %zu frames", session_->recorded());
    }
    ImGui::SameLine();
    if (ui::Button("Reset stats")) session_->reset_stats();
    ImGui::SameLine();
    if (ui::Button("Stop limiter")) stop_limiter();
    ImGui::SameLine();
    if (ui::Button("Close session")) { watcher_->forget(session_->pid()); session_.reset(); }
}

// ================================================================ settings page
void App2::draw_settings() {
    if (ui::IconButton("##back", ui::icon::back, false, "Back")) { page_ = Page::Main; if (dirty_) save_profiles_now(); }
    ImGui::SameLine(0, 10 * S());
    ImGui::PushFont(ui::large());
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 2 * S());
    ImGui::TextUnformatted("Settings");
    ImGui::PopFont();
    ImGui::BeginChild("##settings_scroll", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
    Profile* p = selected();
    if (p) {
        if (buf_for_ != sel_) {
            strncpy_s(buf_name_, p->name.c_str(), _TRUNCATE);
            strncpy_s(buf_exe_, p->exe.c_str(), _TRUNCATE);
            strncpy_s(buf_path_, p->path.c_str(), _TRUNCATE);
            strncpy_s(buf_args_, p->args.c_str(), _TRUNCATE);
            buf_for_ = sel_;
        }
        settings_pacing(*p);
        settings_game(*p);
        settings_advanced(*p);
    } else {
        ui::SectionHeader("Game");
        ui::InfoBar(0, "No game selected. Add one under Profiles, or use Limiting on the main page.");
    }
    settings_profiles();
    settings_display();
    settings_app();
    ImGui::Dummy(ImVec2(0, 12 * S()));
    ImGui::EndChild();
}

void App2::settings_pacing(Profile& p) {
    ui::SectionHeader(("Pacing  \xC2\xB7  " + p.name).c_str());
    bool ch = false;
    int mode = static_cast<int>(p.pacer.mode);
    const char* mode_items[] = {"Off", "Precision", "Refresh", "VRR"};
    ui::BeginCardRow("Mode",
                     mode == 1 ? "Fixed FPS on an exact time grid." :
                     mode == 2 ? "Experimental: presents placed a set time before a measured vblank (fixed-refresh displays)." :
                     mode == 3 ? "Precision limiter capped just below the VRR ceiling of the game's display." :
                                 "Uncapped: Cadence only measures.",
                     300 * S());
    if (ui::Segmented("mode", &mode, mode_items, 4, 300 * S())) { p.pacer.mode = static_cast<Mode>(mode); ch = true; fps_box_for_ = -2; }
    ui::EndCardRow();

    if (p.pacer.mode == Mode::Precision || p.pacer.mode == Mode::VrrOptimized) {
        int pl = placement_to_ui(p.pacer.placement);
        const char* desc[] = {
            "Waits right before Present: Present calls on an exact grid. RTSS front-edge equivalent; input is up to one frame old.",
            "Front-edge precision with less latency: learns the game's CPU time and releases it just in time.",
            "Waits after Present: frame starts on the grid. Lowest latency; Present times follow the game's CPU jitter."};
        ui::BeginCardRow("Wait placement", desc[pl], 300 * S());
        if (ui::Segmented("placement", &pl, kPlacements, 3, 300 * S())) {
            p.pacer.placement = static_cast<Placement>(kPlacementOrder[pl]);
            ch = true;
        }
        ui::EndCardRow();
    }
    if (p.pacer.mode == Mode::Precision || p.pacer.mode == Mode::RefreshAligned) {
        char d[96];
        std::snprintf(d, sizeof d, "= %.3f ms per frame. Same as the box on the main page.", 1000.0 / std::max(1.0, p.pacer.fps));
        ui::BeginCardRow("Target FPS", d, 120 * S());
        ImGui::SetNextItemWidth(120 * S());
        if (ImGui::InputDouble("##fps2", &p.pacer.fps, 1, 10, "%g")) { p.pacer.fps = std::clamp(p.pacer.fps, 1.0, 1000.0); ch = true; fps_box_for_ = -2; }
        ui::EndCardRow();
    }
    if (p.pacer.mode == Mode::VrrOptimized) {
        int h = static_cast<int>(p.headroom);
        const char* hi[] = {"Auto", "Fixed"};
        char d[160];
        double cap = p.effective_fps(display_hz());
        std::snprintf(d, sizeof d, "Auto = Hz - Hz\xC2\xB2/3600 (Reflex formula). On this display (%.2f Hz): cap %.2f FPS.", display_hz(), cap);
        ui::BeginCardRow("Headroom below refresh", d, 220 * S());
        if (ui::Segmented("headroom", &h, hi, 2, p.headroom == Headroom::Fixed ? 120 * S() : 220 * S())) { p.headroom = static_cast<Headroom>(h); ch = true; }
        if (p.headroom == Headroom::Fixed) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(92 * S());
            if (ImGui::InputDouble("##hfps", &p.headroom_fps, 0.5, 1, "%.1f")) { p.headroom_fps = std::clamp(p.headroom_fps, 0.5, 60.0); ch = true; }
        }
        ui::EndCardRow();
        ui::InfoBar(0, "With G-SYNC/FreeSync: driver V-Sync on, in-game V-Sync off, no other frame cap. Enable Reflex if the game has it. Cadence changes none of these settings.");
    }
    if (p.pacer.mode == Mode::RefreshAligned) {
        double hz = display_hz();
        char d[160];
        int nref = std::max(1, static_cast<int>(std::lround(hz / std::max(1.0, p.pacer.fps))));
        std::snprintf(d, sizeof d, "Presents every %d refresh(es) \xE2\x86\x92 %.3f FPS on %.3f Hz. Present this long before the vblank.", nref,
                      hz / nref, hz);
        ui::BeginCardRow("Sync offset", d, 220 * S());
        float off = static_cast<float>(p.pacer.sync_offset_us);
        ImGui::SetNextItemWidth(220 * S());
        if (ImGui::SliderFloat("##off", &off, 200.0f, 8000.0f, "%.0f us")) { p.pacer.sync_offset_us = off; ch = true; }
        ui::EndCardRow();
        ui::BeginCardRow("Auto-calibrate offset", "Uses OS display feedback (needs in-game V-Sync) to keep frames on their vblank with the smallest offset.", 48 * S());
        ch |= ui::Toggle("##autooff", &p.pacer.auto_offset);
        ui::EndCardRow();
        ui::InfoBar(1, "Experimental. Needs a fixed refresh rate; with VRR active Cadence falls back to the precision limiter.");
    }
    if (ch) mark_dirty();
}

void App2::settings_game(Profile& p) {
    ui::SectionHeader("Game");
    bool ch = false;
    const float fw = 300 * S();
    ui::BeginCardRow("Name", nullptr, fw);
    ImGui::SetNextItemWidth(fw);
    if (ImGui::InputText("##name", buf_name_, sizeof buf_name_)) { p.name = buf_name_; ch = true; }
    ui::EndCardRow();
    ui::BeginCardRow("Executable", "File name used to recognise the running game.", fw);
    ImGui::SetNextItemWidth(fw);
    if (ImGui::InputText("##exe", buf_exe_, sizeof buf_exe_)) { p.exe = buf_exe_; ch = true; }
    ui::EndCardRow();
    ui::BeginCardRow("Launch path", "Used by Launch. Optional when you start the game yourself.", fw);
    ImGui::SetNextItemWidth(fw - 44 * S());
    if (ImGui::InputText("##path", buf_path_, sizeof buf_path_)) { p.path = buf_path_; ch = true; }
    ImGui::SameLine(0, 6 * S());
    if (ui::IconButton("##browse", ui::icon::folder, false, "Browse")) {
        std::wstring f = file_dialog(hwnd_, false, L"Programs (*.exe)\0*.exe\0", L"exe");
        if (!f.empty()) { p.path = u8(f); p.exe = u8(win::file_name_of(f)); buf_for_ = -2; ch = true; }
    }
    ui::EndCardRow();
    ui::BeginCardRow("Launch arguments", nullptr, fw);
    ImGui::SetNextItemWidth(fw);
    if (ImGui::InputText("##args", buf_args_, sizeof buf_args_)) { p.args = buf_args_; ch = true; }
    ui::EndCardRow();
    ui::BeginCardRow("Attach automatically", "Cadence loads itself into this game 3 s after it starts.", 48 * S());
    ch |= ui::Toggle("##auto", &p.auto_attach);
    ui::EndCardRow();
    ui::BeginCard("##gameactions");
    if (ui::AccentButton((std::string(ui::icon::play) + "  Launch").c_str(), 0, !session_ && !job_)) launch_selected();
    ImGui::SameLine();
    DWORD pid = running_pid(p);
    if (ui::Button((std::string(ui::icon::link) + "  Attach now").c_str(), 0, pid != 0 && !session_ && !job_)) start_attach(pid, win::to_wide(p.exe));
    if (session_matches(p)) {
        ImGui::SameLine();
        if (ui::Button("Apply to running game")) { save_profiles_now(); win::publish_config(session_->shared(), win::to_wire(p)); session_->reset_stats(); notify("Applied to " + p.exe); }
    }
    ImGui::SameLine();
    ui::TextDim(pid ? "running (pid %lu)" : "not running", pid);
    ui::EndCard();
    if (ch) mark_dirty();
}

void App2::settings_advanced(Profile& p) {
    ui::SectionHeader("Advanced timing");
    bool ch = false;
    int wm = static_cast<int>(p.wait.method);
    const char* wms[] = {"Hybrid", "Timer", "Sleep()"};
    ui::BeginCardRow("Wait method", "Hybrid: timer + short adaptive spin (precise). Timer: lowest CPU. Sleep(): conventional limiter, for comparison.", 240 * S());
    if (ui::Segmented("wait", &wm, wms, 3, 240 * S())) { p.wait.method = static_cast<WaitMethod>(wm); ch = true; }
    ui::EndCardRow();
    auto num = [&](const char* title, const char* desc, const char* id, double* v, double lo, double hi, double step, const char* fmt) {
        ui::BeginCardRow(title, desc, 140 * S());
        ImGui::SetNextItemWidth(140 * S());
        if (ImGui::InputDouble(id, v, step, step * 4, fmt)) { *v = std::clamp(*v, lo, hi); ch = true; }
        ui::EndCardRow();
    };
    num("Min spin (us)", "Floor of the adaptive spin window.", "##minspin", &p.wait.min_spin_us, 0, 5000, 10, "%.0f");
    num("Max spin (us)", "Ceiling of the spin window (also never more than 25% of a frame).", "##maxspin", &p.wait.max_spin_us,
        p.wait.min_spin_us, 8000, 50, "%.0f");
    ui::BeginCardRow("Raise priority while spinning", "Boosts the game's thread during the final spin. Off by default.", 48 * S());
    ch |= ui::Toggle("##boost", &p.wait.boost_priority);
    ui::EndCardRow();
    num("Predictive guard (us)", "Margin left before the Present deadline in predictive mode.", "##guard", &p.pacer.guard_us, 0, 5000, 25, "%.0f");
    num("Predictor decay (us/frame)", "How fast the learned CPU-time peak may fall.", "##decay", &p.pacer.predictor_decay_us, 0, 1000, 5, "%.0f");
    ui::BeginCardRow("D3D11 max frame latency", "0 = leave the game's value. 1 = shortest render queue (restored when set back to 0).", 140 * S());
    ImGui::SetNextItemWidth(140 * S());
    if (ImGui::InputInt("##mfl", &p.max_frame_latency)) { p.max_frame_latency = std::clamp(p.max_frame_latency, 0, 16); ch = true; }
    ui::EndCardRow();
    num("Refresh min confidence", "Refresh-aligned mode falls back to the precision grid below this.", "##conf", &p.pacer.min_confidence, 0, 1, 0.05, "%.2f");
    ui::SectionHeader("Diagnostics");
    ui::BeginCardRow("Sample OS display timing", "One DXGI frame-statistics call after each Present. Feeds the Display series and refresh auto-offset.", 48 * S());
    ch |= ui::Toggle("##fs", &p.frame_stats);
    ui::EndCardRow();
    ui::BeginCardRow("Opt the game out of power throttling", "Process-scoped, applied when Cadence loads into the game.", 48 * S());
    ch |= ui::Toggle("##pow", &p.power_optout);
    ui::EndCardRow();
    ui::BeginCard("##resetadv");
    if (ui::Button("Reset advanced settings to defaults")) {
        Profile d = default_profile();
        p.wait = d.wait;
        p.pacer.guard_us = d.pacer.guard_us;
        p.pacer.predictor_decay_us = d.pacer.predictor_decay_us;
        p.pacer.min_confidence = d.pacer.min_confidence;
        p.max_frame_latency = 0;
        p.frame_stats = true;
        p.power_optout = true;
        ch = true;
    }
    ui::EndCard();
    if (ch) mark_dirty();
}

void App2::settings_profiles() {
    ui::SectionHeader("Profiles");
    ui::BeginCard("##profiles");
    int remove = -1;
    for (int i = 0; i < static_cast<int>(profiles_.profiles.size()); i++) {
        auto& pr = profiles_.profiles[i];
        ImGui::PushID(i);
        // One row: [name  exe ............ mode · auto] [delete]
        const float row_w = ImGui::GetContentRegionAvail().x - 36 * S();
        const ImVec2 row = ImGui::GetCursorPos();
        if (ImGui::Selectable("##row", i == sel_, ImGuiSelectableFlags_AllowOverlap, ImVec2(row_w, 0))) select(i);
        ImGui::SetCursorPos(ImVec2(row.x + 6 * S(), row.y));
        ImGui::TextUnformatted(pr.name.c_str());
        if (pr.exe != pr.name) { ImGui::SameLine(); ui::TextDim("%s", pr.exe.c_str()); }
        std::string ml = mode_label(pr) + (pr.auto_attach ? "  \xC2\xB7  auto" : "");
        ImGui::SameLine(row.x + row_w - ImGui::CalcTextSize(ml.c_str()).x - 8 * S());
        ui::TextDim("%s", ml.c_str());
        ImGui::SameLine(row.x + row_w + 6 * S());
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4 * S(), 1 * S()));
        if (ImGui::SmallButton(ui::icon::del)) remove = i;
        ImGui::PopStyleVar();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Remove profile");
        ImGui::PopID();
    }
    if (profiles_.profiles.empty()) ui::TextDim("No games yet.");
    if (remove >= 0) {
        profiles_.profiles.erase(profiles_.profiles.begin() + remove);
        if (sel_ >= static_cast<int>(profiles_.profiles.size())) sel_ = static_cast<int>(profiles_.profiles.size()) - 1;
        select(sel_);
        save_profiles_now();
    }
    ImGui::Dummy(ImVec2(0, 4 * S()));
    if (ui::Button((std::string(ui::icon::add) + "  Add game").c_str())) {
        std::wstring f = file_dialog(hwnd_, false, L"Programs (*.exe)\0*.exe\0", L"exe");
        if (!f.empty()) {
            select_exe(win::file_name_of(f), 0);
            if (Profile* p = selected(); p && p->path.empty()) { p->path = u8(f); buf_for_ = -2; save_profiles_now(); }
        }
    }
    ImGui::SameLine();
    if (ui::Button((std::string(ui::icon::import_) + "  Import").c_str())) import_profiles();
    ImGui::SameLine();
    if (ui::Button((std::string(ui::icon::export_) + "  Export").c_str())) export_profiles();
    ui::TextDim("Shared with Cadence v1: %s", u8(win::profiles_path()).c_str());
    ui::EndCard();
}

void App2::settings_display() {
    ui::SectionHeader("Display");
    ui::BeginCard("##display");
    for (auto& d : displays_)
        ImGui::Text("%s %s   %s   %dx%d @ %.3f Hz%s", ui::icon::monitor, u8(d.gdi_name).c_str(), u8(d.monitor).c_str(), d.width,
                    d.height, d.refresh_hz, d.primary ? "   (primary)" : "");
    ui::TextDim("Tearing-capable present path: %s   \xC2\xB7   Windows VRR setting: %s", tearing_ ? "yes" : "no", u8(vrr_setting_).c_str());
    ui::TextDim("G-SYNC / FreeSync state is not exposed by Windows - confirm it in the driver control panel.");
    const win::DisplayInfo* pd = nullptr;
    for (auto& d : displays_) if (d.primary) pd = &d;
    if (!pd && !displays_.empty()) pd = &displays_.front();
    if (measuring_) {
        measured_ = measure_->estimate();
        if (now_s() >= measure_until_) { measuring_ = false; measure_.reset(); }
        ui::TextDim("Measuring %s ...", u8(measured_name_).c_str());
    } else if (pd && ui::Button((std::string(ui::icon::refresh) + "  Measure refresh (2 s)").c_str())) {
        measure_ = std::make_unique<win::VBlankMonitor>();
        measure_->start(pd->gdi_name, pd->refresh_hz);
        measured_name_ = pd->gdi_name;
        measuring_ = true;
        measure_until_ = now_s() + 2.0;
    }
    if (measured_.samples > 0) {
        LARGE_INTEGER fq;
        QueryPerformanceFrequency(&fq);
        ImGui::Text("vblank model: %s, %.3f Hz, jitter %.1f us, confidence %.2f", to_string(measured_.state),
                    measured_.hz(static_cast<double>(fq.QuadPart)), measured_.jitter * 1e6 / static_cast<double>(fq.QuadPart),
                    measured_.confidence);
    }
    ui::EndCard();
}

void App2::settings_app() {
    ui::SectionHeader("App");
    bool sw = start_with_windows_;
    ui::BeginCardRow("Start with Windows", "Starts Cadence 2 in the system tray when you sign in (per-user startup entry).", 48 * S());
    if (ui::Toggle("##sww", &sw, !dev_)) {
        if (set_autostart(sw)) start_with_windows_ = sw; else notify("Could not change the Windows startup entry", 2);
    }
    ui::EndCardRow();
    ui::BeginCardRow("Keep running in the tray when closed", "Closing the window keeps auto-attach working in the background.", 48 * S());
    if (ui::Toggle("##tray", &cfg_.close_to_tray)) save_app_settings();
    ui::EndCardRow();
    bool top = cfg_.always_on_top;
    ui::BeginCardRow("Always on top", "Keep the window above the game to watch the graph.", 48 * S());
    if (ui::Toggle("##top", &top)) set_always_on_top(top);
    ui::EndCardRow();
    ui::BeginCard("##about");
    ImGui::Text("Cadence 2  \xC2\xB7  version %s", CADENCE_VERSION);
    ui::TextDim("Same engine and profiles as Cadence v1 (cadence.exe). Cadence never loads into games with anti-cheat.");
    ui::EndCard();
}

}  // namespace cadence::app2
