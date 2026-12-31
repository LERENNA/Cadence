// Shared-memory protocol between the injected DLL and the controller (GUI / CLI).
// One named mapping per game process: "Local\Cadence.v2.<pid>".
//
// Layout is identical for 32- and 64-bit builds (a 64-bit GUI controls 32-bit games), so only
// fixed-size types are used and the offsets are checked by static_assert.
//
// Concurrency:
//  - Config: seqlock. The controller makes config_seq odd, writes the fields, makes it even.
//    The DLL copies the config when config_seq is even and differs from the last applied
//    value, and discards the copy if config_seq changed meanwhile.
//  - Status: written by the DLL, read racily by the controller (display only).
//  - Frame ring: single producer (the game's presenting thread). write_index counts records
//    ever written; record i lives at ring[i % kRingSize]. A reader that falls more than
//    kRingSize behind skips ahead and counts the gap as lost.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace cadence::proto {

constexpr uint32_t kMagic = 0x324E4443u;  // 'CDN2'
constexpr uint32_t kVersion = 2;
constexpr uint32_t kRingSize = 16384;     // ~68 s at 240 fps

enum ConfigFlags : int32_t {
    kCfgAutoOffset = 1 << 0,
    kCfgBoostPriority = 1 << 1,
    kCfgNoFrameStats = 1 << 2,    // diagnostic: never call GetFrameStatistics (no display feedback)
    kCfgNoPowerOptOut = 1 << 3,   // diagnostic: keep Windows power throttling (applied at DLL load)
    kCfgReflexBoost = 1 << 5,
    kCfgFgShift = 8,              // bits 8..11: frame generation multiplier, 0 = automatic
    kCfgSteady = 1 << 4,          // lower the cap to a rate the game can sustain (SteadyCap)
};

struct Config {
    int32_t mode;          // cadence::Mode
    int32_t placement;     // cadence::Placement
    int32_t wait_method;   // cadence::WaitMethod
    int32_t headroom;      // cadence::Headroom
    int32_t flags;         // ConfigFlags
    int32_t max_frame_latency;  // D3D11 IDXGIDevice1 override, 0 = leave alone
    double fps;
    double headroom_fps;
    double guard_us;
    double predictor_decay_us;
    double sync_offset_us;
    double min_confidence;
    double min_spin_us;
    double max_spin_us;
};
static_assert(sizeof(Config) == 88);

enum HookFlags : int32_t {
    kHookDxgiSwapChain = 1 << 0,  // swap-chain vtable patched
    kHookDxgiFactory = 1 << 1,    // factory CreateSwapChain* patched
};

enum ApiFlags : int32_t {
    kApiD3D11 = 1 << 0,
    kApiD3D12 = 1 << 1,
    kApiD3D10 = 1 << 2,
    kApiFrameGen = 1 << 3,      // DLSS frame generation module loaded
    kApiFrameStats = 1 << 4,    // GetFrameStatistics returns data (OS display feedback)
    kApiFullscreen = 1 << 5,    // exclusive fullscreen
    kApiFlipModel = 1 << 6,
    kApiTearingFlag = 1 << 7,   // swap chain created with ALLOW_TEARING
    kApiWaitable = 1 << 8,      // frame-latency waitable object swap chain
    kApiReflexDriver = 1 << 9,   // Reflex active, called by Cadence
    kApiReflexGame = 1 << 10,    // Reflex active, called by the game
    kApiReflexNone = 1 << 11,    // Reflex asked for but not usable: own low-latency timing
    kApiFgShift = 16,            // bits 16..19: frame generation multiplier in effect
};

enum InitState : int32_t {
    kInitNotLoaded = 0,
    kInitLoading = 1,
    kInitHooked = 2,
    kInitFailed = 3,
};

struct Status {
    int32_t init_state;
    int32_t hook_flags;
    int32_t api_flags;
    int32_t last_error;
    int32_t width, height;
    int32_t buffer_count;
    int32_t swap_effect;
    int32_t last_sync_interval;
    int32_t last_present_flags;
    int32_t refresh_state;      // cadence::RefreshState (refresh-aligned mode only)
    int32_t refresh_divisor;    // present every N-th vblank
    int32_t max_frame_latency_orig;  // value before override, -1 unknown
    int32_t dll_bits;
    int64_t frames;             // paced frames
    int64_t presents;           // all presents of the primary swap chain
    int64_t missed;             // missed deadlines (re-anchored)
    int64_t offset_hits, offset_misses;  // display feedback for refresh-aligned
    double effective_fps;       // cap actually applied
    double refresh_hz_nominal;  // display mode of the game's monitor
    double refresh_hz_measured; // from the vblank model
    double refresh_confidence;
    double refresh_jitter_us;
    double sync_offset_us;      // current (possibly calibrated) offset
    double spin_margin_us;      // current adaptive spin window
    double timer_peak_us;       // peak timer oversleep of the last 128 wakes
    double predicted_work_us;
    char monitor[32];           // GDI device name, e.g. "\\.\DISPLAY1"
};
static_assert(sizeof(Status) == 56 + 40 + 72 + 32);

enum RecordFlags : uint16_t {
    // low byte: cadence::FrameFlags
    kRecTearing = 1 << 8,          // Present used DXGI_PRESENT_ALLOW_TEARING
    kRecDisplayValid = 1 << 9,     // display_qpc/display_present_id valid
    kRecScanlineValid = 1 << 10,
};

struct FrameRecord {
    int64_t present_call;   // game called Present (before Cadence's pre-wait)
    int64_t present_start;  // real Present called (after pre-wait)
    int64_t present_end;    // real Present returned
    int64_t release;        // returned to the game (after post-wait)
    int64_t deadline;       // Present deadline, 0 if none
    int64_t display_qpc;    // OS-reported display time of present `display_present_id`
    int32_t sleep_ticks;    // timer-sleep ticks in this frame's waits
    int32_t spin_ticks;     // spin ticks in this frame's waits
    uint32_t present_id;    // swap chain present count after this Present
    uint32_t display_present_id;
    int32_t scanline;       // scanline at Present start (refresh-aligned, tearing), -1 unknown
    uint16_t flags;
    uint16_t sync_interval;
};
static_assert(sizeof(FrameRecord) == 72);

struct alignas(64) Shared {
    uint32_t magic;
    uint32_t version;
    uint32_t struct_size;
    uint32_t dll_pid;
    int64_t qpc_freq;
    std::atomic<int32_t> config_seq;
    int32_t _pad0;
    Config config;
    Status status;
    alignas(64) std::atomic<int64_t> write_index;
    alignas(64) FrameRecord ring[kRingSize];
};
static_assert(sizeof(std::atomic<int64_t>) == 8 && sizeof(std::atomic<int32_t>) == 4);
static_assert(std::atomic<int64_t>::is_always_lock_free);
// Identical layout in 32- and 64-bit builds (both compile these checks).
static_assert(offsetof(Shared, config) == 32);
static_assert(offsetof(Shared, status) == 120);
static_assert(offsetof(Shared, write_index) == 320);
static_assert(offsetof(Shared, ring) == 384);
static_assert(sizeof(Shared) == 384 + sizeof(FrameRecord) * kRingSize);

inline void make_default(Shared& s) {
    s.magic = kMagic;
    s.version = kVersion;
    s.struct_size = static_cast<uint32_t>(sizeof(Shared));
    s.config = Config{};
    s.config.mode = 0;
    s.config.placement = 2;  // Placement::Predictive
    s.config.wait_method = 0;
    s.config.headroom = 0;
    s.config.flags = kCfgAutoOffset;
    s.config.max_frame_latency = 0;
    s.config.fps = 60.0;
    s.config.headroom_fps = 3.0;
    s.config.guard_us = 300.0;
    s.config.predictor_decay_us = 20.0;
    s.config.sync_offset_us = 1500.0;
    s.config.min_confidence = 0.6;
    s.config.min_spin_us = 200.0;
    s.config.max_spin_us = 1000.0;
    s.status = Status{};
    s.status.max_frame_latency_orig = -1;
}

}  // namespace cadence::proto
