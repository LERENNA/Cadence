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
    if (p == sc) { primary_last_.store(now, std::memory_order_relaxed); return true; }
    // Take over when there is no primary or it stopped presenting for 0.5 s (games sometimes
    // own several swap chains; pacing all of them would divide the frame rate).
    int64_t last = primary_last_.load(std::memory_order_relaxed);
    if (p == nullptr || static_cast<double>(now - last) > 0.5 * clock_.freq()) {
        if (primary_.compare_exchange_strong(p, sc)) {
            primary_last_.store(now, std::memory_order_relaxed);
            return true;
        }
    }
    return false;
}

void Runtime::inspect(IDXGISwapChain* sc) {
    inspected_ = sc;
    auto& st = shared().status;
    int32_t api = 0;
    DXGI_SWAP_CHAIN_DESC d = {};
    if (SUCCEEDED(sc->GetDesc(&d))) {
        st.width = static_cast<int32_t>(d.BufferDesc.Width);
        st.height = static_cast<int32_t>(d.BufferDesc.Height);
        st.buffer_count = static_cast<int32_t>(d.BufferCount);
        st.swap_effect = static_cast<int32_t>(d.SwapEffect);
        hwnd_ = d.OutputWindow;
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
    if (prof_.max_frame_latency > 0) {
        if (frame_latency_orig_ < 0) {
            UINT o = 0;
            if (SUCCEEDED(dev->GetMaximumFrameLatency(&o))) frame_latency_orig_ = static_cast<int>(o);
        }
        dev->SetMaximumFrameLatency(static_cast<UINT>(std::clamp(prof_.max_frame_latency, 1, 16)));
    } else if (frame_latency_orig_ >= 0) {  // override switched off: restore the game's value
        dev->SetMaximumFrameLatency(static_cast<UINT>(frame_latency_orig_));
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
    pacer_.configure(prof_.pacer, fps);
    cal_.configure(prof_.pacer.sync_offset_us);
    const bool steady = prof_.steady && fps > 0 && prof_.pacer.mode != Mode::RefreshAligned;
    steady_.configure(steady ? fps : 0.0, vrr_min_hz_.load());
    last_start_ = 0;
    if (mode_shared_.exchange(static_cast<int32_t>(prof_.pacer.mode)) != static_cast<int32_t>(prof_.pacer.mode))
        SetEvent(wake_.get());  // start/stop the vblank monitor now, not at the next 1 s tick
    if (sc) apply_frame_latency(sc);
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
    st.api_flags = frame_stats_ok_ ? (api | proto::kApiFrameStats) : (api & ~proto::kApiFrameStats);
    (void)ft;
}

HRESULT Runtime::on_present(IDXGISwapChain* sc, UINT sync_interval, UINT flags, PresentFn real) {
    if (flags & DXGI_PRESENT_TEST) return real();
    const Ticks call = clock_.now();
    if (!is_primary(sc, call)) return real();

    std::lock_guard lk(mu_);
    const bool new_sc = sc != inspected_;
    if (new_sc) inspect(sc);
    apply_config_if_changed(sc, new_sc);

    auto& s = shared();
    s.status.presents++;
    s.status.last_sync_interval = static_cast<int32_t>(sync_interval);
    s.status.last_present_flags = static_cast<int32_t>(flags);

    RefreshEstimate est;
    const RefreshEstimate* pe = nullptr;
    if (prof_.pacer.mode == Mode::RefreshAligned) {
        est = vblank_estimate();  // NoSignal until the monitor runs -> pacer falls back to the grid
        pe = &est;
    }
    FrameTiming ft;
    pacer_.before_present(ft, pe);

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
    pacer_.after_present(ft);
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

    if (steady_.target() > 0) {
        if (last_start_) {
            const double f = clock_.freq();
            // What the frame cost the game: its own work plus time blocked inside Present.
            const double busy = static_cast<double>((call - last_release_) + (last_end_ - last_start_)) / f;
            if (steady_.on_frame(static_cast<double>(start - last_start_) / f, busy)) {
                pacer_.set_fps(steady_.fps());
                clock_.configure(prof_.wait, f / steady_.fps());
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
