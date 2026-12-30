// Cadence 2 UI: framepacer-style minimal main window + Windows 11 style settings page.
// Uses the same engine, profiles file, session and auto-attach watcher as Cadence v1.
#pragma once
#include <windows.h>
#include <atomic>
#include <memory>
#include <thread>
#include <string>
#include <vector>
#include "../app/session.h"
#include "core/profile.h"
#include "core/record.h"
#include "win/display.h"
#include "win/process.h"

namespace cadence::app2 {

constexpr UINT WM_CADENCE2_WATCH = WM_APP + 1;

struct AppSettings {
    bool always_on_top = false;
    bool close_to_tray = true;
    bool show_frametime = true, show_display = false, show_latency = true;
    bool details_open = false;
    float graph_seconds = 10.0f;
    std::string selected;  // exe of the selected profile
};

class App2 {
public:
    // dev: developer/test instance - own settings file, never touches the Windows startup entry.
    App2(HWND hwnd, bool dev = false);
    ~App2();
    void draw();
    void on_watch_event();
    void on_display_change();
    bool wants_animation() const { return session_ != nullptr || measuring_ || anim_until_ > 0 || job_ != nullptr; }
    const AppSettings& settings() const { return cfg_; }
    void set_always_on_top(bool on);

private:
    enum class Page { Main, Settings };

    // pages
    void draw_main();
    void draw_settings();
    void draw_top_row();
    void draw_target_popup();
    void draw_status_line();
    void draw_warnings();
    void draw_graph(float height);
    void draw_details();
    void settings_game(Profile& p);
    void settings_pacing(Profile& p);
    void settings_advanced(Profile& p);
    void settings_profiles();
    void settings_display();
    void settings_app();

    // actions
    void apply();
    bool applied() const;
    void launch_selected();
    void attach_to(DWORD pid, const std::wstring& exe);
    void stop_limiter();
    void select(int index);
    void select_exe(const std::wstring& exe, DWORD pid_hint);
    void export_profiles();
    void import_profiles();
    void save_recording();
    void notify(const std::string& msg, int severity = 0);
    void mark_dirty() { dirty_ = true; dirty_at_ = GetTickCount64(); }
    void save_profiles_now();
    void load_app_settings();
    void save_app_settings();
    Profile* selected();
    double display_hz() const;
    bool session_matches(const Profile& p) const;
    DWORD running_pid(const Profile& p);
    const std::vector<win::ProcessEntry>& processes();  // snapshot, refreshed at most once a second
    void refresh_picker();
    // Attach/launch run on a worker thread: loading the DLL into a busy game can take seconds,
    // and the window must stay responsive meanwhile.
    void start_attach(DWORD pid, const std::wstring& exe);
    void start_launch(const Profile& p);
    void poll_job();

    HWND hwnd_;
    bool dev_ = false;
    std::wstring settings_file_;
    Page page_ = Page::Main;
    AppSettings cfg_;
    ProfileSet profiles_;
    int sel_ = -1;
    bool dirty_ = false;
    ULONGLONG dirty_at_ = 0;
    bool start_with_windows_ = false;
    std::vector<win::DisplayInfo> displays_;
    bool tearing_ = false;
    std::wstring vrr_setting_;
    std::unique_ptr<app::Session> session_;
    std::unique_ptr<app::Watcher> watcher_;
    std::vector<win::ProcessEntry> proc_cache_;
    ULONGLONG proc_cache_at_ = 0;
    std::vector<win::SessionProcess> picker_;
    ULONGLONG picker_at_ = 0;
    char search_[96] = {};
    bool focus_search_ = false;
    struct Job {
        std::thread th;
        std::atomic<bool> done{false};
        win::InjectResult result;
        std::wstring exe;
        bool launch = false;
        std::string what;
    };
    std::unique_ptr<Job> job_;
    struct Note { std::string text; int severity; double until; };
    std::vector<Note> notes_;
    double anim_until_ = 0;
    // FPS box
    double fps_box_ = 60.0;
    int fps_box_for_ = -2;
    // refresh measurement
    std::unique_ptr<win::VBlankMonitor> measure_;
    bool measuring_ = false;
    double measure_until_ = 0;
    RefreshEstimate measured_;
    std::wstring measured_name_;
    // text buffers for the selected profile
    char buf_name_[128] = {}, buf_exe_[128] = {}, buf_path_[520] = {}, buf_args_[256] = {};
    int buf_for_ = -2;
};

}  // namespace cadence::app2
