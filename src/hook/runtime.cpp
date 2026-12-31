#include "runtime.h"
#include <d3d10_1.h>
#include <d3d11.h>
#include <d3d12.h>
#include <algorithm>
#include <cmath>

namespace cadence::hook {

namespace {
template <typename T>
struct ComPtr {
    T* p = nullptr;
    ~ComPtr() { if (p) p->Release(); }
    T** put() { return &p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

// Our notes on the game's objects (they vanish with the object, unlike a remembered address).
constexpr GUID kTagGuid = {0x3f0b8a52, 0x7c1d, 0x4e0e, {0x9a, 0x41, 0x5c, 0xad, 0xe2, 0xce, 0x00, 0x01}};
constexpr GUID kLatencyGuid = {0x3f0b8a52, 0x7c1d, 0x4e0e, {0x9a, 0x41, 0x5c, 0xad, 0xe2, 0xce, 0x00, 0x02}};

bool uses_driver(Mode m) { return m == Mode::Reflex || m == Mode::FrameGen; }

int64_t area_of(IDXGISwapChain* sc) {
    DXGI_SWAP_CHAIN_DESC d = {};
    return SUCCEEDED(sc->GetDesc(&d)) ? static_cast<int64_t>(d.BufferDesc.Width) * d.BufferDesc.Height : 0;
}
}  // namespace

Runtime::Runtime(std::unique_ptr<win::SharedBlock> block) : block_(std::move(block)) {
    auto& st = shared().status;
    st.dll_bits = static_cast<int32_t>(sizeof(void*) * 8);
    st.max_frame_latency_orig = -1;
    shared().dll_pid = GetCurrentProcessId();
    shared().qpc_freq = static_cast<int64_t>(clock_.freq());
}

Runtime::~Runtime() = default;

bool Runtime::is_primary(void* sc, Ticks now) {
    void* p = primary_.load(std::memory_order_acquire);
    if (p == sc) {
        primary_last_.store(now, std::memory_order_relaxed);
        primary_presents_.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    // Take over when there is no primary or it stopped presenting for 0.5 s (games sometimes
    // own several swap chains; pacing all of them would divide the frame rate).
    int64_t last = primary_last_.load(std::memory_order_relaxed);
    if (p == nullptr || static_cast<double>(now - last) > 0.5 * clock_.freq()) {
        if (primary_.compare_exchange_strong(p, sc)) {
            primary_last_.store(now, std::memory_order_relaxed);
            return true;
        }
    }
    return take_over(static_cast<IDXGISwapChain*>(sc), now);
}

// A small window (launcher, pop-out, web view) can become primary while the game's main window pauses for a loading
// screen. When a clearly larger swap chain presents steadily next to the primary one, it gets the limiter. A large but slow
// one is an overlay, not the game.
bool Runtime::take_over(IDXGISwapChain* sc, Ticks now) {
    std::unique_lock lk(rivals_mu_, std::try_to_lock);
    if (!lk) return false;
    Rival* r = nullptr;
    for (auto& x : rivals_) if (x.sc == sc) r = &x;
    if (!r) {
        r = std::min_element(std::begin(rivals_), std::end(rivals_), [](auto& a, auto& b) { return a.last < b.last; });
        *r = {sc, 0, now, primary_presents_.load()};
    }
    if (static_cast<double>(now - r->last) > 0.5 * clock_.freq()) r->presents = 0;
    r->last = now;
    if (r->presents == 0) r->primary_from = primary_presents_.load();
    if (++r->presents < 30) return false;
    r->presents = 0;
    if (primary_presents_.load() - r->primary_from > 60) return false;  // less than half the primary's rate
    if (static_cast<double>(area_of(sc)) < 1.2 * static_cast<double>(primary_area_.load())) return false;
    primary_.store(sc);
    primary_last_.store(now);
    return true;
}

// Is this still the swap chain we inspected? A new one can live at the address of an old one.
bool Runtime::tagged(IDXGISwapChain* sc) {
    if (sc != inspected_) return false;
    if (!tag_) return true;
    uint32_t v = 0;
    UINT n = sizeof v;
    return SUCCEEDED(sc->GetPrivateData(kTagGuid, &n, &v)) && n == sizeof v && v == tag_;
}

void Runtime::hold_device(IDXGISwapChain* sc) {
    ComPtr<IUnknown> dev;
    if (FAILED(sc->GetDevice(__uuidof(ID3D12Device), reinterpret_cast<void**>(dev.put())))) sc->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(dev.put()));
    reflex_.set_device(dev.p);
}

void Runtime::inspect(IDXGISwapChain* sc) {
    inspected_ = sc;
    static uint32_t next_tag = 0;
    tag_ = ++next_tag;
    if (FAILED(sc->SetPrivateData(kTagGuid, sizeof tag_, &tag_)) || !tagged(sc)) tag_ = 0;
    retry_ = false;
    auto& st = shared().status;
    int32_t api = 0;
    DXGI_SWAP_CHAIN_DESC d = {};
    if (SUCCEEDED(sc->GetDesc(&d))) {
        st.width = static_cast<int32_t>(d.BufferDesc.Width);
        st.height = static_cast<int32_t>(d.BufferDesc.Height);
        st.buffer_count = static_cast<int32_t>(d.BufferCount);
        st.swap_effect = static_cast<int32_t>(d.SwapEffect);
        hwnd_ = d.OutputWindow;
        primary_area_.store(static_cast<int64_t>(d.BufferDesc.Width) * d.BufferDesc.Height);
        flip_model_ = d.SwapEffect == DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL || d.SwapEffect == DXGI_SWAP_EFFECT_FLIP_DISCARD;
        if (flip_model_) api |= proto::kApiFlipModel;
        if (d.Flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) api |= proto::kApiTearingFlag;
        if (d.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) api |= proto::kApiWaitable;
    }
    BOOL fs = FALSE;
    if (SUCCEEDED(sc->GetFullscreenState(&fs, nullptr)) && fs) api |= proto::kApiFullscreen;
    {
        ComPtr<ID3D11Device> d11;
        ComPtr<ID3D12CommandQueue> q12;
        ComPtr<ID3D12Device> dev12;
        ComPtr<ID3D10Device> d10;
        ComPtr<IUnknown> unk;
        if (SUCCEEDED(sc->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(d11.put())))) api |= proto::kApiD3D11;
        else if (SUCCEEDED(sc->GetDevice(__uuidof(ID3D10Device), reinterpret_cast<void**>(d10.put())))) api |= proto::kApiD3D10;
        else if (SUCCEEDED(sc->GetDevice(__uuidof(IUnknown), reinterpret_cast<void**>(unk.put())))) {
            // D3D12 swap chains are created on a command queue; GetDevice may only hand out
            // IUnknown, so ask the object itself.
            if (SUCCEEDED(unk->QueryInterface(__uuidof(ID3D12CommandQueue), reinterpret_cast<void**>(q12.put()))) ||
                SUCCEEDED(unk->QueryInterface(__uuidof(ID3D12Device), reinterpret_cast<void**>(dev12.put()))))
                api |= proto::kApiD3D12;
        }
    }
    d3d11_ = (api & proto::kApiD3D11) != 0;
    reflex_set_ = false;
    if (GetModuleHandleW(L"sl.dlss_g.dll") || GetModuleHandleW(L"nvngx_dlssg.dll")) api |= proto::kApiFrameGen;
    st.api_flags = api;
    frame_stats_ok_ = false;
    frame_stats_fail_ = 0;
    last_eval_present_ = 0;
    frame_latency_orig_ = -1;

    // Resolve the display once here (rare: new swap chain); later changes come from maintain().
    if (hwnd_) {
        if (auto di = win::display_for_window(hwnd_)) {
            std::lock_guard lk(disp_mu_);
            display_name_ = di->gdi_name;
            refresh_hz_.store(di->refresh_hz);
            vrr_min_hz_.store(di->vrr.min_hz);
            std::string n = win::to_utf8(di->gdi_name);
            strncpy_s(st.monitor, n.c_str(), _TRUNCATE);
        }
    }
    hwnd_shared_.store(hwnd_);
}

void Runtime::apply_frame_latency(IDXGISwapChain* sc) {
    if (!d3d11_) return;
    ComPtr<IDXGIDevice1> dev;
    if (FAILED(sc->GetDevice(__uuidof(IDXGIDevice1), reinterpret_cast<void**>(dev.put())))) return;
    // The game's own value is noted on the device: it outlives the swap chain.
    int32_t noted = -1;
    UINT n = sizeof noted;
    if (SUCCEEDED(dev->GetPrivateData(kLatencyGuid, &n, &noted)) && n == sizeof noted) frame_latency_orig_ = noted;
    if (prof_.max_frame_latency > 0) {
        if (frame_latency_orig_ < 0) {
            UINT o = 0;
            if (SUCCEEDED(dev->GetMaximumFrameLatency(&o))) {
                frame_latency_orig_ = static_cast<int>(o);
                dev->SetPrivateData(kLatencyGuid, sizeof frame_latency_orig_, &frame_latency_orig_);
            }
        }
        dev->SetMaximumFrameLatency(static_cast<UINT>(std::clamp(prof_.max_frame_latency, 1, 16)));
    } else if (frame_latency_orig_ >= 0) {  // override switched off: restore the game's value
        dev->SetMaximumFrameLatency(static_cast<UINT>(frame_latency_orig_));
        dev->SetPrivateData(kLatencyGuid, 0, nullptr);
        frame_latency_orig_ = -1;
    }
    shared().status.max_frame_latency_orig = frame_latency_orig_;
}

void Runtime::reconfigure(IDXGISwapChain* sc) {
    const double hz = refresh_hz_.load();
    applied_refresh_ = hz;
    double fps = prof_.effective_fps(hz);
    if (prof_.pacer.mode == Mode::RefreshAligned) fps = prof_.pacer.fps;  // pacer snaps to Hz/N
    clock_.configure(prof_.wait, fps > 0 ? clock_.freq() / fps : 0.0);
    target_fps_ = fps;
    begin_control();
    cal_.configure(prof_.pacer.sync_offset_us);
    const bool steady = prof_.steady && fps > 0 && prof_.pacer.mode != Mode::RefreshAligned && prof_.pacer.mode != Mode::FrameGen;
    steady_.configure(steady ? fps : 0.0, vrr_min_hz_.load());
    last_start_ = 0;
    if (mode_shared_.exchange(static_cast<int32_t>(prof_.pacer.mode)) != static_cast<int32_t>(prof_.pacer.mode))
        SetEvent(wake_.get());  // start/stop the vblank monitor now, not at the next 1 s tick
    if (sc) apply_frame_latency(sc);
}

// Reflex empties the render queue; the rate stays with the pacer, whose clock is far more even than
// the driver's (measured on an RTX 4090, target 138.23: driver interval 133 fps, SD 1.7 ms).
// Exception: with frame generation the driver's interval limits the *rendered* frames, and the
// generated ones are left alone, because holding presents back works against the generator's own spacing.
void Runtime::begin_control() {
    const Mode mode = prof_.pacer.mode;
    control_ = Control::Own;
    multiplier_ = 1;
    reflex_failed_ = false;
    checks_over_ = check_frames_ = 0;
    check_since_ = 0;
    // Whether the game calls Reflex itself only shows once we have stopped doing so for a while.
    probe_ = mode == Mode::Reflex || mode == Mode::FrameGen ? 40 : 0;
    if (reflex_set_) {  // hand the driver back as we found it
        reflex_.set_mode(reflex_game_, false, 0, reflex_game_);
        reflex_set_ = false;
    }
    configure_pacer();
}

void Runtime::configure_pacer() {
    PacerConfig pc = prof_.pacer;
    if (pc.mode == Mode::Reflex) pc.mode = Mode::Precision;
    if (pc.mode == Mode::FrameGen) {
        pc.mode = Mode::Precision;
        // A wait after Present would stall the frame generator's own thread.
        if (multiplier_ > 1) pc.placement = Placement::FrontEdge;
    }
    pacer_.configure(pc, target_fps_);
}

void Runtime::set_rate(double fps) {
    if (fps <= 0) return;
    if (control_ != Control::Own) {
        const bool rendered = multiplier_ > 1;
        const uint32_t us = rendered ? static_cast<uint32_t>(1e6 * multiplier_ / fps + 0.5) : 0;
        reflex_set_ = reflex_.set_mode(true, prof_.reflex_boost, us, control_ == Control::GameReflex) || reflex_set_;
    }
    pacer_.set_fps(fps);
    clock_.configure(prof_.wait, clock_.freq() / fps);
}

// Every 32 presents while the Reflex or frame generation type is selected.
void Runtime::update_control() {
    if (probe_ > 0) return;
    const Mode mode = prof_.pacer.mode;
    const Reflex::Status s = reflex_.status();
    if (control_ == Control::Own) reflex_game_ = s.ok && s.sleep_called;

    int n = 1;
    if (mode == Mode::FrameGen) {
        n = s.fg_multiplier > 1 ? s.fg_multiplier : prof_.fg_multiplier;
        // FSR 3 has no driver report; two is the ratio it offers.
        if (n < 2 && (GetModuleHandleW(L"amd_fidelityfx_framegeneration_dx12.dll") || GetModuleHandleW(L"ffx_frameinterpolation_x64.dll"))) n = 2;
        n = std::clamp(n, 1, 6);
    }
    Control want = Control::Own;
    if (s.ok && !reflex_failed_) {
        if (mode == Mode::Reflex) want = reflex_game_ ? Control::GameReflex : Control::Driver;
        else if (n > 1 && reflex_game_) want = Control::GameReflex;
    }
    if (want != control_ || n != multiplier_) {
        if (reflex_set_ && want == Control::Own) {
            reflex_.set_mode(reflex_game_, false, 0, reflex_game_);
            reflex_set_ = false;
        }
        control_ = want;
        multiplier_ = n;
        check_since_ = 0;
        checks_over_ = 0;
        configure_pacer();
        set_rate(target_fps_);
        return;
    }
    if (control_ == Control::Own) return;
    // Games may set their own sleep mode at any time, so ours is repeated.
    set_rate(steady_.target() > 0 ? steady_.fps() : target_fps_);
    if (multiplier_ < 2) return;
    // Here the driver alone holds the rate. If it runs away, the game keeps overriding it.
    const Ticks now = clock_.now();
    if (check_since_) {
        const double t = static_cast<double>(now - check_since_) / clock_.freq();
        if (t < 1.0) return;
        checks_over_ = check_frames_ / t > target_fps_ * 1.04 ? checks_over_ + 1 : 0;
        if (checks_over_ >= 3) reflex_failed_ = true;
    }
    check_since_ = now;
    check_frames_ = 0;
}

void Runtime::apply_config_if_changed(IDXGISwapChain* sc, bool force) {
    auto& s = shared();
    int32_t seq = s.config_seq.load(std::memory_order_acquire);
    bool cfg_changed = false;
    if ((seq & 1) == 0 && seq != applied_seq_) {
        proto::Config c = s.config;
        std::atomic_thread_fence(std::memory_order_acquire);
        if (s.config_seq.load(std::memory_order_acquire) == seq) {
            applied_seq_ = seq;
            prof_ = win::from_wire(c);
            if (uses_driver(prof_.pacer.mode)) hold_device(sc);
            cfg_changed = true;
        }
    }
    const bool refresh_changed = refresh_hz_.load() != applied_refresh_;
    if (cfg_changed || force || refresh_changed) reconfigure(sc);
}

void Runtime::sample_display_feedback(IDXGISwapChain* sc, uint32_t present_id, proto::FrameRecord& rec) {
    // OS-reported display timing. Available for flip-model / exclusive-fullscreen swap chains
    // in most configurations; probed once per second while unavailable.
    if (!frame_stats_ok_ && (frame_stats_fail_++ % 240) != 0) return;
    DXGI_FRAME_STATISTICS fs = {};
    HRESULT hr = sc->GetFrameStatistics(&fs);
    if (FAILED(hr) || fs.SyncQPCTime.QuadPart == 0) {
        if (hr != DXGI_ERROR_FRAME_STATISTICS_DISJOINT) frame_stats_ok_ = false;
        return;
    }
    frame_stats_ok_ = true;
    RefreshEstimate e = vblank_estimate();
    double P = e.period > 0 ? e.period : (refresh_hz_.load() > 0 ? clock_.freq() / refresh_hz_.load() : 0.0);
    double disp = static_cast<double>(fs.SyncQPCTime.QuadPart) +
                  (static_cast<double>(fs.PresentRefreshCount) - static_cast<double>(fs.SyncRefreshCount)) * P;
    rec.display_present_id = fs.PresentCount;
    rec.display_qpc = static_cast<int64_t>(disp);
    rec.flags |= proto::kRecDisplayValid;
    (void)present_id;

    // Refresh-aligned calibration: did present `PresentCount` reach the vblank it aimed for?
    if (prof_.pacer.mode == Mode::RefreshAligned && prof_.pacer.auto_offset && P > 0 &&
        fs.PresentCount != last_eval_present_ && rec.sync_interval > 0) {
        last_eval_present_ = fs.PresentCount;
        const Pending& pd = pending_[fs.PresentCount % 128];
        if (pd.id == fs.PresentCount && pd.vblank > 0) {
            // Refreshes between the targeted vblank and the OS-reported one (see OffsetCalibrator).
            cal_.on_display_delay(static_cast<int>(std::lround((disp - pd.vblank) / P)));
            pacer_.set_sync_offset_us(cal_.offset_us());
            shared().status.offset_hits = cal_.hits();
            shared().status.offset_misses = cal_.misses();
        }
    }
}

void Runtime::publish_status(const FrameTiming& ft) {
    auto& st = shared().status;
    const auto& ps = pacer_.stats();
    st.frames = ps.frames;
    st.missed = ps.missed;
    st.effective_fps = ps.effective_fps;
    st.refresh_divisor = ps.refresh_divisor;
    st.predicted_work_us = clock_.to_us(ps.predicted_work);
    st.spin_margin_us = clock_.margin_us();
    st.timer_peak_us = clock_.timer_peak_us();
    st.sync_offset_us = pacer_.sync_offset_us();
    st.refresh_hz_nominal = refresh_hz_.load();
    int32_t api = st.api_flags;
    api = frame_stats_ok_ ? (api | proto::kApiFrameStats) : (api & ~proto::kApiFrameStats);
    api &= ~(proto::kApiReflexDriver | proto::kApiReflexGame | proto::kApiReflexNone | (15 << proto::kApiFgShift));
    if (control_ == Control::Driver) api |= proto::kApiReflexDriver;
    if (control_ == Control::GameReflex) api |= proto::kApiReflexGame;
    if (prof_.pacer.mode == Mode::Reflex && control_ == Control::Own && !probe_) api |= proto::kApiReflexNone;
    if (multiplier_ > 1) api |= multiplier_ << proto::kApiFgShift;
    st.api_flags = api;
    (void)ft;
}

HRESULT Runtime::on_present(IDXGISwapChain* sc, UINT sync_interval, UINT flags, PresentFn real) {
    if (flags & DXGI_PRESENT_TEST) return real();
    const Ticks call = clock_.now();
    if (!is_primary(sc, call)) return real();

    // Busy only while the previous primary swap chain is inside its own Present. Never wait for that: it may be waiting
    // for this thread.
    std::unique_lock lk(mu_, std::try_to_lock);
    if (!lk) return real();
    const bool new_sc = !tagged(sc);
    if (new_sc) inspect(sc);
    struct Release { Reflex& r; ~Release() { r.set_device(nullptr); } } release_device{reflex_};
    if (uses_driver(prof_.pacer.mode) || reflex_set_) hold_device(sc);
    apply_config_if_changed(sc, new_sc);

    auto& s = shared();
    s.status.presents++;
    if ((s.status.presents & 63) == 0) primary_area_.store(area_of(sc));  // the game may have resized
    s.status.last_sync_interval = static_cast<int32_t>(sync_interval);
    s.status.last_present_flags = static_cast<int32_t>(flags);

    RefreshEstimate est;
    const RefreshEstimate* pe = nullptr;
    if (prof_.pacer.mode == Mode::RefreshAligned) {
        est = vblank_estimate();  // NoSignal until the monitor runs -> pacer falls back to the grid
        pe = &est;
    }
    FrameTiming ft;
    if (prof_.pacer.mode == Mode::Reflex || prof_.pacer.mode == Mode::FrameGen) {
        if (probe_ > 0) probe_--;
        if (probe_ == 0 && (s.status.presents & 31) == 0) update_control();
        check_frames_++;
    }
    const bool own = !(control_ == Control::GameReflex && multiplier_ > 1);
    if (retry_) ft = retry_ft_;  // same frame, presented again: it has already waited for its turn
    else if (own) pacer_.before_present(ft, pe);
    else ft.flags |= kFramePaced;

    proto::FrameRecord rec = {};
    rec.scanline = -1;
    rec.sync_interval = static_cast<uint16_t>(sync_interval);
    // Tear-line position for refresh-aligned presents without V-Sync.
    if (prof_.pacer.mode == Mode::RefreshAligned && sync_interval == 0) {
        std::wstring name;
        {
            std::lock_guard dl(disp_mu_);
            name = display_name_;
        }
        if (name != scan_src_name_) { scan_src_.open(name); scan_src_name_ = name; }
        int line = 0;
        bool vb = false;
        if (scan_src_.scanline(line, vb)) { rec.scanline = vb ? 0 : line; rec.flags |= proto::kRecScanlineValid; }
    }

    const Ticks start = clock_.now();
    HRESULT hr = real();
    const Ticks end = clock_.now();
    retry_ = hr == DXGI_ERROR_WAS_STILL_DRAWING;
    if (retry_) { retry_ft_ = ft; return hr; }  // DXGI_PRESENT_DO_NOT_WAIT and a busy GPU: nothing was shown
    if (control_ == Control::Driver) {  // first let the queue drain, then wait for the frame's turn
        const Ticks t0 = clock_.now();
        if (!reflex_.sleep()) reflex_failed_ = true;
        ft.post.slept += clock_.now() - t0;
    }
    if (own) pacer_.after_present(ft);
    const Ticks release = clock_.now();

    UINT pid = 0;
    sc->GetLastPresentCount(&pid);
    rec.present_id = pid;
    if (ft.flags & kFrameAligned) pending_[pid % 128] = {pid, ft.target_vblank};
    if (prof_.frame_stats && (flip_model_ || (s.status.api_flags & proto::kApiFullscreen)))
        sample_display_feedback(sc, pid, rec);

    rec.present_call = call;
    rec.present_start = start;
    rec.present_end = end;
    rec.release = release;
    rec.deadline = ft.deadline;
    WaitResult w = ft.pre;
    w += ft.post;
    rec.sleep_ticks = static_cast<int32_t>(std::min<Ticks>(w.slept, INT32_MAX));
    rec.spin_ticks = static_cast<int32_t>(std::min<Ticks>(w.spun, INT32_MAX));
    rec.flags |= static_cast<uint16_t>(ft.flags & 0xFF);
    if (flags & DXGI_PRESENT_ALLOW_TEARING) rec.flags |= proto::kRecTearing;

    // The game's own Reflex sleeps where it cannot be measured from here, so no steady cap there.
    if (steady_.target() > 0 && control_ != Control::GameReflex) {
        if (last_start_) {
            const double f = clock_.freq();
            // What the frame cost the game: its own work plus time blocked inside Present.
            const double busy = static_cast<double>((call - last_release_) + (last_end_ - last_start_)) / f;
            if (steady_.on_frame(static_cast<double>(start - last_start_) / f, busy)) {
                set_rate(steady_.fps());
            }
        }
        last_start_ = start;
        last_end_ = end;
        last_release_ = release;
    }

    int64_t wi = s.write_index.load(std::memory_order_relaxed);
    s.ring[static_cast<size_t>(wi % proto::kRingSize)] = rec;
    s.write_index.store(wi + 1, std::memory_order_release);
    publish_status(ft);
    return hr;
}

void Runtime::maintain() {
    auto& st = shared().status;
    HWND h = hwnd_shared_.load();
    if (h && IsWindow(h)) {
        if (auto di = win::display_for_window(h)) {
            bool changed;
            {
                std::lock_guard lk(disp_mu_);
                changed = di->gdi_name != display_name_;
                display_name_ = di->gdi_name;
            }
            if (changed || di->refresh_hz != refresh_hz_.load()) {
                vrr_min_hz_.store(di->vrr.min_hz);
                refresh_hz_.store(di->refresh_hz);  // present path reconfigures on next frame
                std::string n = win::to_utf8(di->gdi_name);
                strncpy_s(st.monitor, n.c_str(), _TRUNCATE);
            }
        }
    }
    // The vblank thread runs only while refresh alignment is requested.
    std::wstring name;
    {
        std::lock_guard lk(disp_mu_);
        name = display_name_;
    }
    const bool want = mode_shared_.load() == static_cast<int32_t>(Mode::RefreshAligned) && !name.empty();
    if (want) {
        bool restart;
        {
            std::lock_guard lk(vb_mu_);
            restart = !vblank_ || vblank_->display() != name;
        }
        if (restart) {
            // Build the new monitor outside the lock; swap it in; stop the old one outside too,
            // so the present thread never waits for a monitor thread to exit.
            auto fresh = std::make_unique<win::VBlankMonitor>();
            fresh->start(name, refresh_hz_.load());
            std::unique_ptr<win::VBlankMonitor> old;
            {
                std::lock_guard lk(vb_mu_);
                old = std::move(vblank_);
                vblank_ = std::move(fresh);
            }
        } else {
            std::lock_guard lk(vb_mu_);
            vblank_->set_nominal_hz(refresh_hz_.load());
        }
        RefreshEstimate e = vblank_estimate();
        st.refresh_state = static_cast<int32_t>(e.state);
        st.refresh_hz_measured = e.hz(clock_.freq());
        st.refresh_confidence = e.confidence;
        st.refresh_jitter_us = clock_.to_us(e.jitter);
    } else {
        std::unique_ptr<win::VBlankMonitor> old;
        {
            std::lock_guard lk(vb_mu_);
            old = std::move(vblank_);
        }
        st.refresh_state = static_cast<int32_t>(RefreshState::NoSignal);
        st.refresh_confidence = 0;
    }
}

RefreshEstimate Runtime::vblank_estimate() {
    std::lock_guard lk(vb_mu_);
    return vblank_ ? vblank_->estimate() : RefreshEstimate{};
}

}  // namespace cadence::hook
