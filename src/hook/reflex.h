// NVIDIA Reflex from outside the game: limits the frame rate through the driver's own sleep.
// Uses NVIDIA's public NVAPI entry points (nvapi.h, MIT). Present thread only.
#pragma once
#include <windows.h>
#include <cstdint>

struct IUnknown;

namespace cadence::hook {

class Reflex {
public:
    struct Status {
        bool ok = false;              // the driver answered
        bool low_latency = false;     // Reflex is on
        bool sleep_called = false;    // someone calls NvAPI_D3D_Sleep every frame
        uint32_t interval_us = 0;
        int fg_multiplier = 0;        // DLSS frame generation: 2, 3, 4...; 0 or 1 = off or not reported
    };
    ~Reflex();
    void set_device(IUnknown* dev);   // keeps a reference
    bool available();                 // loads NVAPI on first use
    Status status();
    // interval_us 0 = no limit. markers: the game sends latency markers (it has its own Reflex).
    bool set_mode(bool low_latency, bool boost, uint32_t interval_us, bool markers);
    bool sleep();

private:
    IUnknown* dev_ = nullptr;
};

}  // namespace cadence::hook
