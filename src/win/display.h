// Display enumeration, refresh-rate detection, and vblank observation.
#pragma once
#include <windows.h>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "core/caps.h"
#include "core/refresh_model.h"

namespace cadence::win {

struct DisplayInfo {
    std::wstring gdi_name;   // "\\.\DISPLAY1"
    std::wstring monitor;    // friendly monitor name (EDID)
    double refresh_hz = 0;   // nominal mode refresh (exact rational)
    int x = 0, y = 0, width = 0, height = 0;
    bool primary = false;
    LUID adapter{};
    VrrRange vrr;            // range the monitor declares in its EDID, empty if none
};

std::vector<DisplayInfo> enumerate_displays();
std::optional<DisplayInfo> display_for_window(HWND hwnd);
std::optional<DisplayInfo> display_by_name(const std::wstring& gdi_name);

// DXGI_FEATURE_PRESENT_ALLOW_TEARING: prerequisite for VRR / tearing in windowed flip model.
bool tearing_supported();

// Windows "Variable refresh rate" graphics setting (HKCU DirectXUserGlobalSettings, read-only):
// L"on", L"off" or L"default". This is *not* whether G-SYNC/FreeSync is active (see vrr.h).
std::wstring windows_vrr_setting();

// D3DKMT vblank access for one display output (gdi32 exports).
class VBlankSource {
public:
    VBlankSource() = default;
    ~VBlankSource();
    VBlankSource(const VBlankSource&) = delete;
    VBlankSource& operator=(const VBlankSource&) = delete;
    bool open(const std::wstring& gdi_name);
    void close();
    bool is_open() const { return adapter_ != 0; }
    bool wait_vblank();                          // blocks until the next vblank
    bool scanline(int& line, bool& in_vblank);   // current scanout position

private:
    unsigned adapter_ = 0, source_ = 0;
};

// Background thread that observes vblanks of one display and maintains a RefreshModel.
// The thread only sleeps in the kernel between vblanks.
class VBlankMonitor {
public:
    VBlankMonitor();
    ~VBlankMonitor();
    VBlankMonitor(const VBlankMonitor&) = delete;
    VBlankMonitor& operator=(const VBlankMonitor&) = delete;
    bool start(const std::wstring& gdi_name, double nominal_hz);
    void stop();
    bool running() const;
    std::wstring display() const;
    RefreshEstimate estimate() const;
    void set_nominal_hz(double hz);

private:
    struct State;
    std::shared_ptr<State> st_;
    HANDLE thread_ = nullptr;
};

}  // namespace cadence::win
