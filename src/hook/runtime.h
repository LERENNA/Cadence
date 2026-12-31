// In-game pacing runtime: owns the pacer, the waiter, the vblank monitor and the telemetry
// producer. Present hooks call Runtime::on_present on the game's presenting thread.
#pragma once
#include <dxgi1_2.h>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include "core/caps.h"
#include "core/pacer.h"
#include "core/profile.h"
#include "win/display.h"
#include "win/shm.h"
#include "win/waiter.h"
#include "reflex.h"

namespace cadence::hook {

// Non-owning callable reference (no allocation on the present path).
class PresentFn {
public:
    template <typename F>
    PresentFn(F& f) : obj_(&f), call_([](void* o) { return (*static_cast<F*>(o))(); }) {}
    HRESULT operator()() const { return call_(obj_); }

private:
    void* obj_;
    HRESULT (*call_)(void*);
};

class Runtime {
public:
    explicit Runtime(std::unique_ptr<win::SharedBlock> block);
    ~Runtime();

    HRESULT on_present(IDXGISwapChain* sc, UINT sync_interval, UINT flags, PresentFn real);
    proto::Shared& shared() { return block_->get(); }

    // Background maintenance (display changes, vblank monitor lifecycle). Called ~1 Hz, or when
    // wake_event() is signalled (mode change), on a worker thread - never on the game's thread.
    void maintain();
    HANDLE wake_event() const { return wake_.get(); }

private:
    bool is_primary(void* sc, Ticks now);
    bool take_over(IDXGISwapChain* sc, Ticks now);
    bool tagged(IDXGISwapChain* sc);
    void hold_device(IDXGISwapChain* sc);
    void inspect(IDXGISwapChain* sc);
    void apply_config_if_changed(IDXGISwapChain* sc, bool force);
    void reconfigure(IDXGISwapChain* sc);
    void apply_frame_latency(IDXGISwapChain* sc);
    // Limiter types that involve the driver (Reflex, frame generation).
    void begin_control();
    void configure_pacer();
    void update_control();
    void set_rate(double fps);
    void sample_display_feedback(IDXGISwapChain* sc, uint32_t present_id, proto::FrameRecord& rec);
    void publish_status(const FrameTiming& ft);
    RefreshEstimate vblank_estimate();

    std::unique_ptr<win::SharedBlock> block_;
    win::UniqueHandle wake_{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    win::WinWaiter clock_;
    Pacer pacer_{clock_};
    OffsetCalibrator cal_;
    SteadyCap steady_;
    // Who limits this frame.
    enum class Control {
        Own,         // the pacer, every present
        Driver,      // the pacer, plus Reflex called here after Present
        GameReflex,  // the pacer plus the game's own Reflex; with frame generation only the latter, with our interval
    };
    Reflex reflex_;
    Control control_ = Control::Own;
    bool reflex_set_ = false, reflex_game_ = false;  // our sleep mode is active / the game had Reflex before
    bool reflex_failed_ = false;                     // it did not hold the rate: own timing for this configuration
    int probe_ = 0;                                  // frames left before deciding who calls Reflex
    int multiplier_ = 1;
    double target_fps_ = 0;
    Ticks check_since_ = 0;
    int check_frames_ = 0, checks_over_ = 0;
    Ticks last_start_ = 0, last_end_ = 0, last_release_ = 0;
    std::mutex vb_mu_;  // guards vblank_ (swapped by maintain(), read by the present path)
    std::unique_ptr<win::VBlankMonitor> vblank_;
    win::VBlankSource scan_src_;  // scanline reads on the present thread
    std::wstring scan_src_name_;

    std::atomic<void*> primary_{nullptr};
    std::atomic<int64_t> primary_last_{0};
    std::atomic<int64_t> primary_area_{0}, primary_presents_{0};
    std::mutex mu_;  // serialises the primary path (normally a single thread)
    // Other swap chains that present meanwhile: the game's main window among them gets the limiter back.
    struct Rival { void* sc; int presents; Ticks last; int64_t primary_from; };
    std::mutex rivals_mu_;
    Rival rivals_[4] = {};

    // Swap chain / display state (primary path only).
    void* inspected_ = nullptr;
    uint32_t tag_ = 0;       // written into the inspected swap chain; 0 = it does not take tags
    bool retry_ = false;     // the last present was refused as "still drawing": the next one is the same frame
    FrameTiming retry_ft_;
    HWND hwnd_ = nullptr;
    bool flip_model_ = false, d3d11_ = false;
    int32_t applied_seq_ = -1;
    Profile prof_;
    double applied_refresh_ = -1;
    int frame_latency_orig_ = -1;
    bool frame_stats_ok_ = false;
    uint32_t frame_stats_fail_ = 0;
    uint32_t last_eval_present_ = 0;
    struct Pending { uint32_t id; double vblank; };
    Pending pending_[128] = {};

    // Written by maintain(), read by the present path.
    std::mutex disp_mu_;
    std::wstring display_name_;
    std::atomic<double> refresh_hz_{0.0};
    std::atomic<double> vrr_min_hz_{0.0};  // lower end of the display's VRR range, 0 = unknown
    std::atomic<HWND> hwnd_shared_{nullptr};
    std::atomic<int32_t> mode_shared_{0};
};

}  // namespace cadence::hook
