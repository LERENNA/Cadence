// Cadence desktop UI (Dear ImGui). Runs in its own process - nothing here can disturb pacing,
// which happens inside the game.
#pragma once
#include <windows.h>
#include <memory>
#include <string>
#include <vector>
#include "core/profile.h"
#include "core/record.h"
#include "session.h"
#include "win/display.h"
#include "win/process.h"

namespace cadence::app {

constexpr UINT WM_CADENCE_WATCH = WM_APP + 1;

class App {
public:
    explicit App(HWND hwnd);
    ~App();
    void draw();                 // one ImGui frame
    void on_watch_event();       // watcher posted results
    void on_display_change();    // WM_DISPLAYCHANGE / resume
    bool wants_animation() const { return session_ != nullptr || measuring_; }

private:
    // panels
    void draw_header();
    void draw_profiles(float width);
    void draw_editor();
    void draw_session();
    void draw_graph(const std::vector<double>& present_ms, const std::vector<double>& display_ms, double target_ms);
    void draw_attach_popup();
    void draw_warnings();

    // actions
    void save();
    void launch_selected();
    void attach_to(DWORD pid, const std::wstring& exe);
    void apply_live();
    void stop_limiter();
    void export_profiles();
    void import_profiles();
    void save_recording();
    void notify(const std::string& msg, bool error = false);
    Profile* selected();
    const win::DisplayInfo* primary_display() const;

    HWND hwnd_;
    ProfileSet profiles_;
    int sel_ = -1;
    bool dirty_ = false, unread_ = false;  // unread_: profiles.ini exists but could not be read
    std::vector<win::DisplayInfo> displays_;
    bool tearing_ = false;
    std::wstring vrr_setting_;
    std::unique_ptr<Session> session_;
    std::unique_ptr<Watcher> watcher_;
    std::vector<win::ProcessEntry> procs_;
    struct Note { std::string text; bool error; double until; };
    std::vector<Note> notes_;
    // refresh measurement (on demand, 2 s)
    std::unique_ptr<win::VBlankMonitor> measure_;
    bool measuring_ = false;
    double measure_until_ = 0;
    RefreshEstimate measured_;
    std::wstring measured_name_;
    // UI state
    float stats_window_s_ = 10.0f;
    bool show_display_series_ = true;
    char buf_name_[128] = {}, buf_exe_[128] = {}, buf_path_[520] = {}, buf_args_[256] = {};
    int buf_for_ = -2;
};

}  // namespace cadence::app
