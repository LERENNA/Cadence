// Cadence main app: a single-surface live view plus a sectioned settings page.
//   app2.cpp          state, profiles, attach/launch jobs, actions
//   view_simple.cpp   the default view: one game, one number, one button
//   view_main.cpp     title strip, advanced view, menus, statistics, notifications
//   view_settings.cpp settings page
// Uses the same engine, profiles file, session and auto-attach watcher as Cadence Classic (v1).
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
#include "win/handle.h"
#include "win/vrr.h"
#include "overlay.h"

struct ImVec2;

namespace cadence::app2 {

constexpr UINT WM_CADENCE2_WATCH = WM_APP + 1;
constexpr UINT WM_CADENCE2_SHOW = WM_APP + 3;  // show the main window

struct AppSettings {
    bool always_on_top = false;
    bool close_to_tray = true;
    bool show_frametime = true, show_display = false, show_latency = true;
    bool stats_open = false;
    int stats_tab = 0;
    float graph_seconds = 10.0f;
    std::string selected;  // exe of the selected profile
    bool advanced = false;     // which of the two views is shown
    overlay::Settings overlay;
    int theme = 0;             // 0 follow Windows, 1 light, 2 dark
    int vrr_override = 0;      // 0 automatic, 1 variable refresh, 2 fixed refresh
    SIZE simple_size = {740, 416}, advanced_size = {1040, 640};  // unscaled window sizes
};

// Shared helpers (app2.cpp)
double now_s();
inline std::string u8(const std::wstring& w) { return win::to_utf8(w); }
std::wstring file_dialog(HWND owner, bool save, const wchar_t* filter, const wchar_t* def_ext, const std::wstring& initial = L"");
constexpr const wchar_t* kExeFilter = L"Programs (*.exe)\0*.exe\0";
extern const char* const kModeNames[6];       // index = cadence::Mode
extern const char* const kPlacementNames[3];  // UI order: front, predictive, back
Placement placement_from_ui(int i);
int placement_to_ui(Placement p);
std::string mode_label(const Profile& p);  // "Precision, predictive"
std::string display_name(const Profile& p);  // the name, without ".exe" when it is just the file name

class App2 {
public:
    // dev: developer/test instance - own settings file, never touches the Windows startup entry.
    App2(HWND hwnd, bool dev = false);
    ~App2();
    void draw();
    void on_watch_event();
    void on_display_change();
    // Keeps the overlay or mini window current, also while the main window is hidden. Returns the wait in ms.
    unsigned tick_overlay();
    // Work that must go on while the window is hidden or minimised: game closed or restarted, frames of a running
    // recording, pending saves. Cheap; call it about once a second.
    void service();
    bool needs_service() const { return session_ || job_ || dirty_ || unread_; }
    void flush();          // writes pending changes now
    void shutting_down();  // Windows ends the session: the process gets no further chance
    void toggle_overlay();
    // Milliseconds the main loop may sleep before the next frame.
    unsigned frame_interval() const;
    const AppSettings& settings() const { return cfg_; }
    void set_always_on_top(bool on);
    // Title strip hit testing (client pixels), for WM_NCHITTEST.
    enum class Hit { Client, Drag, Maximize };
    Hit hit_test(POINT client) const;
    void dismiss_popups() { dismiss_popups_ = true; }
    // Window sizes in unscaled pixels; each view remembers its own.
    SIZE view_size() const { return cfg_.advanced ? cfg_.advanced_size : cfg_.simple_size; }
    SIZE min_size() const { return cfg_.advanced ? SIZE{760, 480} : SIZE{716, 396}; }
    void on_resized();

private:
    enum class Page { Main, Settings };

    // view_simple.cpp
    void draw_simple();
    void draw_simple_graph(ImVec2 a, ImVec2 b);
    void draw_display_popup();
    void draw_overlay_popup();
    const win::DisplayInfo* game_display() const;
    DisplayCaps caps() const;
    struct VrrStatus { int level; std::string label, detail; };  // level: 0 neutral, 1 ready, 2 on, 3 needs attention
    VrrStatus vrr_status() const;
    static unsigned vrr_color(int level);
    void recommend(Profile& p) const;
    void set_target(double fps, Mode mode);
    // Limiter types, in the order people should consider them. Returns true when another one was picked.
    bool type_options(Profile& p, float width);
    void changed();  // apply now if the game is connected, otherwise just save

    // view_main.cpp
    void draw_titlebar();
    void draw_target_button(float x, float y, float max_w, float align);
    void draw_main();
    void draw_header(float x, float y, float w);
    void draw_target_popup();
    void draw_presets_popup();
    float draw_banners(float x, float y, float w);
    void draw_readouts(float x, float y, float w);
    void draw_span(float width);
    void draw_graph(ImVec2 p0, ImVec2 p1);
    void draw_empty_state(ImVec2 p0, ImVec2 p1);
    void draw_toolbar(float x, float y, float w);
    void draw_stats(float x, float y, float w, float h);
    void draw_toasts();
    std::string status_text(bool* live);
    void refresh_stats();

    // view_settings.cpp
    void draw_settings();
    void settings_pacing(Profile& p);
    void settings_game(Profile& p);
    void settings_timing(Profile& p);
    void settings_library();
    void settings_display();
    void settings_app();

    // actions
    void apply(bool quiet = false);
    void set_view(bool advanced);
    bool applied() const;
    void sync_fps_box();
    void launch_selected();
    void attach_selected();
    void stop_limiter();
    void close_session();
    void browse_for_game();
    void select(int index);
    void select_exe(const std::wstring& exe, DWORD pid_hint);
    void remove_profile(int index);
    void export_profiles();
    void import_profiles();
    void stop_recording();
    void save_recording();  // asks where; only from draw()
    std::wstring keep_recording();
    void toggle_autostart();
    void notify(const std::string& msg, int severity = 0);
    void mark_dirty() { dirty_ = true; save_at_ = GetTickCount64() + 600; }
    void save_profiles_now();
    void retry_profiles();
    void note_text();
    void load_app_settings();
    void save_app_settings();
    Profile* selected();
    double display_hz() const;
    bool session_matches(const Profile& p) const;
    bool live() { Profile* p = selected(); return p && session_matches(*p); }
    DWORD running_pid(const Profile& p);
    const std::vector<win::ProcessEntry>& processes();  // snapshot, refreshed at most once a second
    void refresh_picker();
    // Attach/launch run on a worker thread: loading the DLL into a busy game can take seconds,
    // and the window must stay responsive meanwhile.
    void start_attach(DWORD pid, const std::wstring& exe);
    void start_launch(const Profile& p);
    void poll_job();
    void draw_single_player_prompt();

    HWND hwnd_;
    bool dev_ = false;
    std::wstring settings_file_;
    Page page_ = Page::Main;
    int section_ = 0;
    AppSettings cfg_;
    ProfileSet profiles_;
    int sel_ = -1;
    bool dirty_ = false;
    ULONGLONG save_at_ = 0;
    bool unread_ = false;  // profiles.ini exists but could not be read yet: do not write over it
    ULONGLONG unread_at_ = 0;
    enum class Autostart { Off, On, OtherCopy };  // OtherCopy: the entry starts a different exe
    Autostart autostart_ = Autostart::Off;
    std::vector<win::DisplayInfo> displays_;
    bool tearing_ = false;
    std::wstring vrr_setting_;
    std::unique_ptr<app::Session> session_;
    std::unique_ptr<app::Watcher> watcher_;
    struct Recording { std::vector<proto::FrameRecord> frames; double freq = 0, fps = 0; };
    std::unique_ptr<Recording> recorded_;  // finished, not saved yet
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
    win::UniqueHandle cancel_{CreateEventW(nullptr, TRUE, FALSE, nullptr)};  // Cadence closes
    struct Note { std::string text; int severity; double born, until; int id; };
    std::vector<Note> notes_;
    int note_id_ = 0;
    // FPS box
    double fps_box_ = 60.0;
    int fps_box_for_ = -2;
    char fps_text_[24] = {};
    bool fps_editing_ = false;
    bool open_target_ = false;
    win::VrrMonitor vrr_;
    // Readouts and statistics, refreshed four times a second (readable, and cheap).
    struct Live { bool valid = false, has_display = false; double fps = 0, frametime = 0, latency = 0, display = 0; };
    Live live_;
    RecordSummary sum_;
    overlay::Data odata_;
    double lows_at_ = 0;
    double stats_at_ = 0;
    DWORD stats_pid_ = 0;
    // title strip geometry (client pixels), for hit testing
    RECT max_btn_ = {};
    std::vector<RECT> strip_controls_;
    long strip_h_ = 0;
    bool dismiss_popups_ = false;
    int confirm_remove_ = -1;
    // Question "do you use this game for single player?", asked once per game.
    std::string ask_exe_, ask_product_;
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
