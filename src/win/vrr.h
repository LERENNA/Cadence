// Live VRR state from the graphics driver (read-only).
#pragma once
#include <windows.h>
#include <memory>
#include <string>
#include "core/caps.h"

namespace cadence::win {

// NVIDIA: NvAPI_Disp_GetVRRInfo (driver 525 or later). Other vendors: Unknown.
VrrState driver_vrr_state(const std::wstring& gdi_name);

struct VrrReading {
    VrrState now = VrrState::Unknown;      // the display at this moment
    // What happened while the game itself was in front. Switching to another window usually ends
    // VRR, so `now` alone would always look "off" to someone checking from the desktop.
    VrrState in_game = VrrState::Unknown;  // Active, Ready (= the game did not use it), Unknown (not seen yet)
};

// Polls the driver once a second on its own thread (a driver call must never stall the UI).
class VrrMonitor {
public:
    VrrMonitor();
    ~VrrMonitor();
    VrrMonitor(const VrrMonitor&) = delete;
    VrrMonitor& operator=(const VrrMonitor&) = delete;
    // game_pid 0 = no game. A different game or display starts a fresh in-game reading.
    void watch(const std::wstring& gdi_name, DWORD game_pid);
    VrrReading reading() const;

private:
    struct State;
    std::shared_ptr<State> st_;
    HANDLE thread_ = nullptr;
};

}  // namespace cadence::win
