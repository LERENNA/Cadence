// Diagnostic log for Cadence 2 (%APPDATA%\Cadence\cadence2.log, rewritten at each start).
// Records the display / DPI / window / GPU setup and, for the first minutes, whether frames are
// rendered and mouse input reaches the app - enough to diagnose "the window doesn't respond" on
// a tester's machine without guessing.
#pragma once
#include <windows.h>
#include <unknwn.h>
#include <atomic>
#include <string>

namespace cadence::diag {

struct Counters {
    std::atomic<long> frames{0}, mouse_move{0}, lbutton_down{0}, lbutton_up{0}, wheel{0}, keys{0}, pointer{0};
    std::atomic<long> last_x{-1}, last_y{-1};
};
Counters& counters();

// Opens the log; the previous session's log is kept as <name>.prev.log (so a restart after a
// problem does not erase the evidence).
void open(const std::wstring& path);
void log(const char* fmt, ...);
// What the UI is busy with (shown in stall reports). Empty = idle.
void set_action(const std::string& what);
// Watchdog: logs when the UI loop stops iterating for >1.5 s (and when it recovers).
void start_watchdog();
// Call around the loop's idle wait: idle waiting (e.g. hidden in the tray) is not a stall.
void idle_begin();
void idle_end();
// One-time environment dump (call after the device and ImGui are initialised).
void startup(HWND hwnd, float scale, IUnknown* d3d_device, bool warp);
// Call once per main-loop iteration (cheap); writes a status line every few seconds early on.
void tick(HWND hwnd, bool hidden, bool rendered);
// Call from the window procedure for every message.
void on_message(UINT msg, WPARAM w, LPARAM l);

}  // namespace cadence::diag
