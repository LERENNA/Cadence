// Cadence - shared-memory control block between the injected DLL and cadence.exe
#pragma once
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>

#define CADENCE_MAGIC   0x434E4443u  // 'CDNC'
#define CADENCE_VERSION 1u
#define CADENCE_RING    2048

enum CadenceMode : int32_t {
    CADENCE_OFF      = 0,
    CADENCE_FRONT    = 1,  // wait before Present: presents land exactly on the grid
    CADENCE_BALANCED = 2,  // predictive: presents on the grid AND minimal queued wait (default)
    CADENCE_LATENCY  = 3,  // wait after Present: frame *starts* on the grid (lowest latency)
};

enum CadenceFlags : int32_t {
    CADENCE_FLAG_BOOST_SPIN = 1 << 0,  // raise thread priority during the final spin
    CADENCE_FLAG_NO_SPIN    = 1 << 1,  // timer-only wait (low CPU, less precise)
};

#pragma pack(push, 8)
struct CadenceShared {
    uint32_t magic;
    uint32_t version;

    // ---- config (written by cadence.exe, read every frame by the DLL) ----
    volatile LONG config_seq;     // bump after changing any config field
    int32_t  mode;
    int32_t  flags;
    int32_t  _pad0;
    double   target_fps;          // fractional allowed, e.g. 59.94
    double   guard_us;            // balanced-mode safety margin (default 300 us)
    double   min_spin_us;         // floor for adaptive spin margin (default 250 us)

    // ---- status (written by the DLL) ----
    volatile LONG hooked;         // bitmask: 1 = DXGI(D3D11 vtable) 2 = DXGI(D3D12 vtable)
    volatile LONG last_error;
    volatile LONG64 frames;       // paced presents
    volatile LONG64 late_frames;  // presents that missed the deadline by > tolerance
    double   spin_margin_us;      // current adaptive spin margin
    double   oversleep_peak_us;   // decayed peak timer oversleep
    double   predicted_work_us;   // balanced mode: predicted CPU work per frame
    volatile LONG ring_pos;       // index of next write
    float    ring_ms[CADENCE_RING]; // real Present-to-Present intervals, ms
};
#pragma pack(pop)

static inline void cadence_mapping_name(DWORD pid, wchar_t* out, size_t n) {
    _snwprintf(out, n, L"Local\\Cadence.%lu", (unsigned long)pid);
}

static inline void cadence_defaults(CadenceShared* s) {
    ZeroMemory(s, sizeof(*s));
    s->magic = CADENCE_MAGIC;
    s->version = CADENCE_VERSION;
    s->mode = CADENCE_BALANCED;
    s->flags = CADENCE_FLAG_BOOST_SPIN;
    s->target_fps = 60.0;
    s->guard_us = 300.0;
    s->min_spin_us = 250.0;
}
