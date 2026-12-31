// A small always-on-top readout: either an overlay on the game (clicks pass through, only shown while
// the game is in front) or a mini window that can be dragged anywhere. It is an ordinary window of
// Cadence, drawn by Windows' compositor: nothing is drawn inside the game.
#pragma once
#include <windows.h>
#include <d3d11.h>
#include <vector>

namespace cadence::overlay {

enum Mode { Off = 0, OnGame = 1, Mini = 2 };

struct Settings {
    int mode = Off, last_mode = OnGame;  // last_mode: what the shortcut switches back to
    int corner = 0;                      // 0 top left, 1 top right, 2 bottom left, 3 bottom right
    int graph = 1;                       // 0 one line, 1 card with graph
    int size = 1;                        // 0 small, 1 medium, 2 large
    int x = INT_MIN, y = INT_MIN;        // mini window position
};

struct Data {
    bool live = false, limited = false;
    double fps = 0, low1 = 0, low01 = 0, frametime = 0, target_ms = 0;
    int vrr = 0;                      // 0 unknown or off, 1 ready, 2 on
    std::vector<float> graph;         // worst frame time per column, oldest first, 0 = none
    DWORD game_pid = 0;
};

constexpr int kGraphColumns = 110;

bool init(HINSTANCE inst, HWND owner, ID3D11Device* dev, ID3D11DeviceContext* ctx, bool dev_instance);
void shutdown();
// The graphics device was lost (nullptr) or made anew.
void set_device(ID3D11Device* dev, ID3D11DeviceContext* ctx);
// Places, shows or hides the window for the settings. Returns the wait in ms until the next update.
unsigned update(const Settings& s, const Data& d);
bool visible();
// Set when the user moved the mini window (position) or closed it from its own menu.
bool take_changes(Settings& s);

}  // namespace cadence::overlay
