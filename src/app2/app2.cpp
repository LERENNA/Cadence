#include "app2.h"
#include "widgets.h"
#include <commdlg.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include "diag.h"
#include "imgui.h"
#include "win/inject.h"
#include "win/storage.h"

#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "advapi32.lib")

namespace cadence::app2 {

namespace {

// "Start with Windows": HKCU Run value (per user, reversible, only changed by the user's toggle).
const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const wchar_t* kRunValue = L"Cadence2";
std::wstring own_exe() {
    wchar_t exe[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
    return exe;
}
// The command in the startup entry ("" = none). The value keeps its Cadence 2 name so an entry made
// by an older version is recognised instead of leaving two copies starting with Windows.
std::wstring autostart_command() {
    wchar_t buf[1024];
    DWORD sz = sizeof(buf);
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, RRF_RT_REG_SZ, nullptr, buf, &sz) == ERROR_SUCCESS ? buf : L"";
}
bool set_autostart(bool on) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return false;
    LONG r;
    if (on) {
        std::wstring cmd = L"\"" + own_exe() + L"\" --tray";
        r = RegSetValueExW(k, kRunValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()),
                           static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        r = RegDeleteValueW(k, kRunValue);
        if (r == ERROR_FILE_NOT_FOUND) r = ERROR_SUCCESS;
    }
    RegCloseKey(k);
    return r == ERROR_SUCCESS;
}

}  // namespace

double now_s() { return static_cast<double>(GetTickCount64()) / 1000.0; }

std::wstring file_dialog(HWND owner, bool save, const wchar_t* filter, const wchar_t* def_ext, const std::wstring& initial) {
    wchar_t buf[MAX_PATH * 2] = {};
    if (!initial.empty()) wcsncpy_s(buf, initial.c_str(), _TRUNCATE);
    OPENFILENAMEW of = {sizeof(of)};
    of.hwndOwner = owner;
    of.lpstrFilter = filter;
    of.lpstrFile = buf;
    of.nMaxFile = static_cast<DWORD>(std::size(buf));
    of.lpstrDefExt = def_ext;
    of.Flags = OFN_NOCHANGEDIR | (save ? OFN_OVERWRITEPROMPT : (OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST));
    const BOOL ok = save ? GetSaveFileNameW(&of) : GetOpenFileNameW(&of);
    return ok ? std::wstring(buf) : std::wstring();
}

const char* const kModeNames[6] = {"Uncapped", "Precision", "Refresh-aligned", "VRR optimized", "Frame generation", "Reflex"};
const char* const kPlacementNames[3] = {"Front edge", "Predictive", "Back edge"};
Placement placement_from_ui(int i) { return i == 0 ? Placement::FrontEdge : i == 1 ? Placement::Predictive : Placement::BackEdge; }
int placement_to_ui(Placement p) { return p == Placement::FrontEdge ? 0 : p == Placement::Predictive ? 1 : 2; }

std::string mode_label(const Profile& p) {
    std::string s = kModeNames[static_cast<int>(p.pacer.mode)];
    if (p.pacer.mode == Mode::Precision || p.pacer.mode == Mode::VrrOptimized || p.pacer.mode == Mode::Reflex)
        s += std::string(", ") + (p.pacer.placement == Placement::FrontEdge ? "front edge" : p.pacer.placement == Placement::Predictive ? "predictive" : "back edge");
    return s;
}

std::string display_name(const Profile& p) {
    if (p.name.empty()) return p.exe;
    if (p.name == p.exe && p.name.size() > 4 && iequals(std::string_view(p.name).substr(p.name.size() - 4), ".exe")) return p.name.substr(0, p.name.size() - 4);
    return p.name;
}

// ================================================================ lifecycle
App2::App2(HWND hwnd, bool dev) : hwnd_(hwnd), dev_(dev) {
    settings_file_ = win::app_data_dir() + (dev ? L"\\cadence-dev.ini" : L"\\cadence.ini");
    std::vector<std::string> errs;
    profiles_ = win::load_profiles(&errs, &unread_);
    for (auto& e : errs) notify("profiles.ini " + e, 2);
    load_app_settings();
    sel_ = -1;
    if (const Profile* p = profiles_.find(cfg_.selected)) sel_ = static_cast<int>(p - profiles_.profiles.data());
    if (sel_ < 0 && !profiles_.profiles.empty()) sel_ = 0;
    if (std::wstring cmd = autostart_command(); !cmd.empty())
        autostart_ = cmd.find(own_exe()) != std::wstring::npos ? Autostart::On : Autostart::OtherCopy;
    if (unread_) notify("Your saved games cannot be read right now. Cadence keeps trying and does not overwrite them.", 1);
    on_display_change();
    note_text();
    watcher_ = std::make_unique<app::Watcher>(hwnd_, WM_CADENCE2_WATCH);
    watcher_->set_profiles(profiles_);
    watcher_->start();
}

App2::~App2() {
    SetEvent(cancel_.get());  // a worker may be waiting for the game to settle
    if (job_ && job_->th.joinable()) job_->th.join();
    watcher_.reset();
    const std::wstring kept = keep_recording();
    if (unread_) retry_profiles();
    flush();
    if (!kept.empty()) MessageBoxW(nullptr, (L"Your recording was saved to\n" + kept).c_str(), L"Cadence", MB_ICONINFORMATION | MB_SETFOREGROUND);
}

// A recording nobody was asked about yet, because Cadence ends: into its own folder. Returns the file.
std::wstring App2::keep_recording() {
    if (session_ && session_->recording()) { session_->poll(); stop_recording(); }
    const auto r = std::move(recorded_);
    if (!r) return {};
    const std::wstring dir = win::app_data_dir() + L"\\recordings";
    CreateDirectoryW(dir.c_str(), nullptr);
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t name[64];
    swprintf_s(name, L"\\%04d-%02d-%02d %02d.%02d.%02d.csv", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    if (!win::write_text_file(dir + name, records_to_csv(r->frames, r->freq))) return {};
    win::write_text_file(dir + name + L".summary.txt", summary_to_text(summarize_records(r->frames, r->freq, r->fps)));
    return dir + name;
}

void App2::shutting_down() {
    keep_recording();
    flush();
}

void App2::flush() {
    if (dirty_) save_profiles_now();
    save_app_settings();
}

void App2::service() {
    poll_job();
    const ULONGLONG t = GetTickCount64();
    if (unread_ && t >= unread_at_) retry_profiles();
    // Debounced auto-save of profile edits.
    if (dirty_ && t >= save_at_) save_profiles_now();
    if (session_ && !session_->alive()) {
        notify(u8(session_->exe()) + " closed");
        close_session();
    }
    if (session_) session_->poll();
}

void App2::retry_profiles() {
    unread_at_ = GetTickCount64() + 2000;
    bool still = false;
    ProfileSet disk = win::load_profiles(nullptr, &still);
    if (still) return;
    unread_ = false;
    const std::string sel = selected() ? selected()->exe : cfg_.selected;
    disk.merge(profiles_);  // games added meanwhile win
    profiles_ = std::move(disk);
    const Profile* p = profiles_.find(sel);
    sel_ = p ? static_cast<int>(p - profiles_.profiles.data()) : profiles_.profiles.empty() ? -1 : 0;
    buf_for_ = fps_box_for_ = -2;
    note_text();
    if (watcher_) watcher_->set_profiles(profiles_);
    if (dirty_) save_profiles_now();
    diag::log("profiles read after all: %d", static_cast<int>(profiles_.profiles.size()));
}

// Tells the font code which characters the window will show (names can be in any script).
void App2::note_text() {
    for (auto& p : profiles_.profiles) for (auto* s : {&p.name, &p.exe, &p.path, &p.args}) ui::need_glyphs(*s);
    for (auto& d : displays_) ui::need_glyphs(u8(d.monitor));
}

void App2::load_app_settings() {
    auto t = win::read_text_file(settings_file_);
    // First run after Cadence 2: take over its window settings (its own file is left alone).
    if (!t && !dev_) t = win::read_text_file(win::app_data_dir() + L"\\cadence2.ini");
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
        else if (k == "stats_open") cfg_.stats_open = b;
        else if (k == "stats_tab") cfg_.stats_tab = std::clamp(std::atoi(v.c_str()), 0, 2);
        else if (k == "graph_seconds") cfg_.graph_seconds = std::clamp(static_cast<float>(std::atof(v.c_str())), 2.0f, 60.0f);
        else if (k == "selected") cfg_.selected = v;
        else if (k == "advanced") cfg_.advanced = b;
        else if (k == "overlay") cfg_.overlay.mode = std::clamp(std::atoi(v.c_str()), 0, 2);
        else if (k == "overlay_last") cfg_.overlay.last_mode = std::clamp(std::atoi(v.c_str()), 1, 2);
        else if (k == "overlay_corner") cfg_.overlay.corner = std::clamp(std::atoi(v.c_str()), 0, 3);
        else if (k == "overlay_graph") cfg_.overlay.graph = b;
        else if (k == "overlay_size") cfg_.overlay.size = std::clamp(std::atoi(v.c_str()), 0, 2);
        else if (k == "overlay_pos") { int ox = 0, oy = 0; if (std::sscanf(v.c_str(), "%d,%d", &ox, &oy) == 2) { cfg_.overlay.x = ox; cfg_.overlay.y = oy; } }
        else if (k == "theme") cfg_.theme = std::clamp(std::atoi(v.c_str()), 0, 2);
        else if (k == "vrr_override") cfg_.vrr_override = std::clamp(std::atoi(v.c_str()), 0, 2);
        else if (k == "simple_size_wide" || k == "advanced_size_wide") {
            int sw = 0, sh = 0;
            if (std::sscanf(v.c_str(), "%dx%d", &sw, &sh) == 2 && sw >= 300 && sh >= 300 && sw < 10000 && sh < 10000)
                (k[0] == 's' ? cfg_.simple_size : cfg_.advanced_size) = {sw, sh};
        }
    }
}

void App2::save_app_settings() {
    if (const Profile* p = selected()) cfg_.selected = p->exe;
    char b[64];
    std::snprintf(b, sizeof b, "%.0f", cfg_.graph_seconds);
    std::string s = "; Cadence window settings\n";
    s += "always_on_top=" + std::string(cfg_.always_on_top ? "1" : "0") + "\n";
    s += "close_to_tray=" + std::string(cfg_.close_to_tray ? "1" : "0") + "\n";
    s += "show_frametime=" + std::string(cfg_.show_frametime ? "1" : "0") + "\n";
    s += "show_display=" + std::string(cfg_.show_display ? "1" : "0") + "\n";
    s += "show_latency=" + std::string(cfg_.show_latency ? "1" : "0") + "\n";
    s += "stats_open=" + std::string(cfg_.stats_open ? "1" : "0") + "\n";
    s += "stats_tab=" + std::to_string(cfg_.stats_tab) + "\n";
    s += "graph_seconds=" + std::string(b) + "\n";
    s += "advanced=" + std::string(cfg_.advanced ? "1" : "0") + "\n";
    const auto& o = cfg_.overlay;
    s += "overlay=" + std::to_string(o.mode) + "\noverlay_last=" + std::to_string(o.last_mode) + "\noverlay_corner=" + std::to_string(o.corner) +
         "\noverlay_graph=" + std::to_string(o.graph) + "\noverlay_size=" + std::to_string(o.size) + "\n";
    if (o.x != INT_MIN) s += "overlay_pos=" + std::to_string(o.x) + "," + std::to_string(o.y) + "\n";
    s += "theme=" + std::to_string(cfg_.theme) + "\n";
    s += "vrr_override=" + std::to_string(cfg_.vrr_override) + "\n";
    s += "simple_size_wide=" + std::to_string(cfg_.simple_size.cx) + "x" + std::to_string(cfg_.simple_size.cy) + "\n";
    s += "advanced_size_wide=" + std::to_string(cfg_.advanced_size.cx) + "x" + std::to_string(cfg_.advanced_size.cy) + "\n";
    s += "selected=" + cfg_.selected + "\n";
    win::write_text_file(settings_file_, s);
}

void App2::set_always_on_top(bool on) {
    cfg_.always_on_top = on;
    SetWindowPos(hwnd_, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    save_app_settings();
}

void App2::toggle_overlay() {
    auto& o = cfg_.overlay;
    if (o.mode) { o.last_mode = o.mode; o.mode = overlay::Off; }
    else o.mode = o.last_mode;
    save_app_settings();
}

unsigned App2::tick_overlay() {
    if (overlay::take_changes(cfg_.overlay)) save_app_settings();
    if (!cfg_.overlay.mode) return overlay::update(cfg_.overlay, odata_);
    service();
    overlay::Data& d = odata_;
    if (!session_) d = {};
    else {
        refresh_stats();
        if (const auto* g = game_display()) vrr_.watch(g->gdi_name, session_->pid());
        const auto& rec = session_->recent();
        const auto& st = session_->shared().status;
        const double f = session_->qpc_freq();
        d.game_pid = session_->pid();
        d.live = live_.valid && rec.size() > 2;
        d.limited = st.effective_fps > 0;
        d.fps = live_.fps;
        d.frametime = live_.frametime;
        d.target_ms = st.effective_fps > 0 ? 1000.0 / st.effective_fps : live_.frametime;
        const VrrState v = vrr_.reading().now;
        d.vrr = v == VrrState::Active ? 2 : v == VrrState::Ready ? 1 : 0;
        if (d.live && now_s() - lows_at_ > 0.5) {  // lows over the last minute
            lows_at_ = now_s();
            const int64_t from = rec.back().present_start - static_cast<int64_t>(60 * f);
            std::vector<double> iv;
            iv.reserve(rec.size());
            for (size_t i = rec.size() - 1; i > 0 && rec[i].present_start >= from; i--) iv.push_back((rec[i].present_start - rec[i - 1].present_start) * 1e3 / f);
            const IntervalSummary s = summarize_intervals(iv, 0);
            d.low1 = s.low1_fps;
            d.low01 = s.low01_fps;
        }
        d.graph.assign(overlay::kGraphColumns, 0.0f);
        if (d.live && cfg_.overlay.graph) {
            // Columns are tied to absolute time, so the line slides instead of shimmering.
            const double span = 6.0 * f / overlay::kGraphColumns;
            const int64_t last = static_cast<int64_t>(rec.back().present_start / span);
            for (size_t i = rec.size() - 1; i > 0; i--) {
                const int64_t c = overlay::kGraphColumns - 1 - (last - static_cast<int64_t>(rec[i].present_start / span));
                if (c < 0) break;
                d.graph[c] = std::max(d.graph[c], static_cast<float>((rec[i].present_start - rec[i - 1].present_start) * 1e3 / f));
            }
        }
    }
    return overlay::update(cfg_.overlay, d);
}

void App2::set_view(bool advanced) {
    if (cfg_.advanced == advanced) return;
    cfg_.advanced = advanced;
    fps_box_for_ = -2;
    fps_editing_ = false;
    save_app_settings();
    if (IsZoomed(hwnd_)) return;
    // Resize around the window's top centre, inside the monitor's work area.
    const float k = GetDpiForWindow(hwnd_) / 96.0f;
    RECT r;
    GetWindowRect(hwnd_, &r);
    MONITORINFO mi = {sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi);
    const LONG w = std::min<LONG>(std::lround(view_size().cx * k), mi.rcWork.right - mi.rcWork.left);
    const LONG h = std::min<LONG>(std::lround(view_size().cy * k), mi.rcWork.bottom - mi.rcWork.top);
    const LONG x = std::clamp<LONG>((r.left + r.right - w) / 2, mi.rcWork.left, mi.rcWork.right - w);
    const LONG y = std::clamp<LONG>(r.top, mi.rcWork.top, mi.rcWork.bottom - h);
    SetWindowPos(hwnd_, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

void App2::on_resized() {
    if (IsZoomed(hwnd_) || IsIconic(hwnd_)) return;
    RECT r;
    if (!GetWindowRect(hwnd_, &r)) return;
    const float k = GetDpiForWindow(hwnd_) / 96.0f;
    (cfg_.advanced ? cfg_.advanced_size : cfg_.simple_size) = {std::lround((r.right - r.left) / k), std::lround((r.bottom - r.top) / k)};
}

void App2::notify(const std::string& msg, int severity) {
    ui::need_glyphs(msg);
    diag::log("message (%d): %s", severity, msg.c_str());
    const double t = now_s();
    std::erase_if(notes_, [&](auto& n) { return n.until < t; });
    for (auto& n : notes_) if (n.text == msg) { n.until = t + (severity ? 14.0 : 4.0); return; }  // still shown: stays longer
    notes_.push_back({msg, severity, now_s(), now_s() + (severity ? 14.0 : 4.0), ++note_id_});
    if (notes_.size() > 3) notes_.erase(notes_.begin());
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
    note_text();
    if (unread_) dirty_ = true;  // saved once the existing file could be read
    else if (win::save_profiles(profiles_)) dirty_ = false;
    else {
        dirty_ = true;
        save_at_ = GetTickCount64() + 10000;  // try again, but not on every frame
        notify("Could not write " + u8(win::profiles_path()), 2);
    }
    if (watcher_) watcher_->set_profiles(profiles_);  // gone while Cadence closes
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
    for (auto& p : picker_) {
        // Invisible marks that some programs put into their titles would show as "?".
        std::erase_if(p.title, [](wchar_t c) { return (c >= 0x200B && c <= 0x200F) || (c >= 0x202A && c <= 0x202E) || (c >= 0x2060 && c <= 0x206F) || (c >= 0xFE00 && c <= 0xFE0F) || c == 0xFEFF; });
        ui::need_glyphs(u8(p.exe));
        ui::need_glyphs(u8(p.title));
    }
    picker_at_ = GetTickCount64();
}

void App2::on_watch_event() {
    for (auto& ev : watcher_->take_events()) {
        if (ev.result.needs_confirm) { ask_exe_ = u8(ev.exe); ask_product_ = ev.result.anticheat; continue; }
        notify(u8(ev.message), ev.attached ? 0 : 2);
        if (session_ && !session_->alive()) close_session();  // the same game, started again before we looked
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

void App2::apply(bool quiet) {
    Profile* p = selected();
    if (!p) { notify("Choose a game first", 1); return; }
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
        if (!quiet) notify("Applied to " + display_name(*p));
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
    notify("Armed. Cadence limits " + display_name(*p) + " when it starts.");
}

void App2::sync_fps_box() {
    if (fps_box_for_ == sel_) return;
    const Profile* p = selected();
    fps_box_ = p ? (p->pacer.mode == Mode::Off ? 0.0 : p->pacer.fps) : 60.0;
    fps_box_for_ = sel_;
}

void App2::attach_selected() {
    Profile* p = selected();
    if (!p) return;
    if (DWORD pid = running_pid(*p)) { save_profiles_now(); start_attach(pid, win::to_wide(p->exe)); }
}

void App2::start_attach(DWORD pid, const std::wstring& exe) {
    if (session_) { notify("Already attached to " + u8(session_->exe()) + ". Disconnect it first.", 1); return; }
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
    j->th = std::thread([j, pid, prof, hwnd, test_delay, cancel = cancel_.get()] {
        if (test_delay) Sleep(test_delay);
        j->result = win::attach(pid, prof, cancel);
        j->done = true;
        PostMessageW(hwnd, WM_NULL, 0, 0);  // wake the UI loop
    });
}

void App2::start_launch(const Profile& p) {
    if (session_) { notify("Disconnect the current game first", 1); return; }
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
    if (r.needs_confirm) { ask_exe_ = u8(j->exe); ask_product_ = r.anticheat; return; }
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

// Pauses the limit in the running game. The profile keeps its type and rate, so Start resumes it.
void App2::stop_limiter() {
    if (!session_) return;
    Profile off = win::from_wire(session_->shared().config);
    off.pacer.mode = Mode::Off;
    win::publish_config(session_->shared(), win::to_wire(off));
    session_->reset_stats();
    fps_box_for_ = -2;
    notify("Limiter off. Cadence keeps measuring.");
}

void App2::close_session() {
    if (!session_) return;
    if (session_->recording()) stop_recording();
    // The hook DLL stays in the game and keeps the last applied limit; only the view disconnects.
    watcher_->forget(session_->pid());
    session_.reset();
    live_ = {};
    sum_ = {};
}

void App2::browse_for_game() {
    std::wstring f = file_dialog(hwnd_, false, kExeFilter, L"exe");
    if (f.empty()) return;
    select_exe(win::file_name_of(f), 0);
    if (Profile* p = selected(); p && p->path.empty()) { p->path = u8(f); buf_for_ = -2; save_profiles_now(); }
    if (const ScanVerdict v = win::scan_executable(f); v.blocked()) notify(v.reason, 2);
}

void App2::remove_profile(int i) {
    if (i < 0 || i >= static_cast<int>(profiles_.profiles.size())) return;
    profiles_.profiles.erase(profiles_.profiles.begin() + i);
    if (sel_ > i || sel_ >= static_cast<int>(profiles_.profiles.size())) sel_--;
    select(sel_);
    save_profiles_now();
}

void App2::toggle_autostart() {
    if (dev_) return;
    const bool on = autostart_ != Autostart::On;
    if (set_autostart(on)) autostart_ = on ? Autostart::On : Autostart::Off;
    else notify("Could not change the Windows startup entry", 2);
}

// Selects (creating if needed) the profile for an executable.
void App2::select_exe(const std::wstring& exe, DWORD pid_hint) {
    std::string ex = u8(exe);
    Profile* p = profiles_.find(ex);
    if (!p) {
        Profile np = default_profile();
        recommend(np);  // the best cap for this display
        np.exe = ex;
        np.name = ex;
        if (pid_hint) if (auto path = win::process_image_path(pid_hint)) np.path = u8(*path);
        profiles_.profiles.push_back(np);
        p = &profiles_.profiles.back();
        ScanVerdict v = pid_hint ? win::scan_process(pid_hint) : win::scan_executable(win::to_wide(np.path));
        if (v.blocked()) notify(v.reason, 2);
        save_profiles_now();
    }
    select(static_cast<int>(p - profiles_.profiles.data()));
}

void App2::export_profiles() {
    std::wstring f = file_dialog(hwnd_, true, L"Cadence profiles (*.ini)\0*.ini\0", L"ini", L"cadence-profiles.ini");
    if (f.empty()) return;
    if (win::write_text_file(f, profiles_.serialize())) notify("Exported " + std::to_string(profiles_.profiles.size()) + " profiles");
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
    notify("Imported " + std::to_string(n) + " profiles");
}

void App2::stop_recording() {
    if (!session_) return;
    auto r = std::make_unique<Recording>();
    r->frames = session_->stop_recording();
    r->freq = session_->qpc_freq();
    r->fps = session_->shared().status.effective_fps;
    if (r->frames.empty()) { notify("Nothing recorded", 1); return; }
    recorded_ = std::move(r);  // draw() asks where to save it
}

void App2::save_recording() {
    const auto r = std::move(recorded_);
    if (!r) return;
    std::wstring f = file_dialog(hwnd_, true, L"CSV (*.csv)\0*.csv\0", L"csv", L"cadence-recording.csv");
    if (f.empty()) return;
    RecordSummary s = summarize_records(r->frames, r->freq, r->fps);
    bool ok = win::write_text_file(f, records_to_csv(r->frames, r->freq)) &&
              win::write_text_file(f + L".summary.txt", summary_to_text(s));
    notify(ok ? "Saved " + std::to_string(r->frames.size()) + " frames" : "Could not write the recording", ok ? 0 : 2);
}

}  // namespace cadence::app2
