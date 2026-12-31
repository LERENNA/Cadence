#include "display.h"
#include <dxgi1_5.h>
#include <atomic>
#include "handle.h"

#pragma comment(lib, "dxgi.lib")

namespace cadence::win {

// ---------------------------------------------------------------- enumeration
// EDID of a monitor from its device path "\\?\DISPLAY#MODEL#INSTANCE#{guid}" (read-only registry).
static VrrRange vrr_range_of(const wchar_t* device_path) {
    std::wstring p = device_path;
    if (p.rfind(L"\\\\?\\", 0) == 0) p.erase(0, 4);
    const size_t guid = p.rfind(L"#{");
    if (guid == std::wstring::npos) return {};
    p.resize(guid);
    for (wchar_t& c : p) if (c == L'#') c = L'\\';
    BYTE edid[1024];
    DWORD size = sizeof edid;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, (L"SYSTEM\\CurrentControlSet\\Enum\\" + p + L"\\Device Parameters").c_str(), L"EDID", RRF_RT_REG_BINARY,
                     nullptr, edid, &size) != ERROR_SUCCESS)
        return {};
    return edid_vrr_range(edid, size);
}

std::vector<DisplayInfo> enumerate_displays() {
    std::vector<DisplayInfo> out;
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS) return out;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) != ERROR_SUCCESS)
        return out;
    paths.resize(np);
    modes.resize(nm);
    for (const auto& p : paths) {
        DisplayInfo d;
        DISPLAYCONFIG_SOURCE_DEVICE_NAME src = {};
        src.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        src.header.size = sizeof(src);
        src.header.adapterId = p.sourceInfo.adapterId;
        src.header.id = p.sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&src.header) == ERROR_SUCCESS) d.gdi_name = src.viewGdiDeviceName;
        DISPLAYCONFIG_TARGET_DEVICE_NAME tgt = {};
        tgt.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        tgt.header.size = sizeof(tgt);
        tgt.header.adapterId = p.targetInfo.adapterId;
        tgt.header.id = p.targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&tgt.header) == ERROR_SUCCESS) {
            d.monitor = tgt.monitorFriendlyDeviceName;
            d.vrr = vrr_range_of(tgt.monitorDevicePath);
        }
        if (d.monitor.empty()) d.monitor = L"(unnamed monitor)";
        d.adapter = p.sourceInfo.adapterId;
        // Prefer the target mode's exact vSyncFreq; fall back to the path's refresh rate.
        const auto& rr = p.targetInfo.refreshRate;
        if (rr.Denominator) d.refresh_hz = static_cast<double>(rr.Numerator) / rr.Denominator;
        if (p.targetInfo.modeInfoIdx != DISPLAYCONFIG_PATH_MODE_IDX_INVALID && p.targetInfo.modeInfoIdx < nm) {
            const auto& tm = modes[p.targetInfo.modeInfoIdx];
            if (tm.infoType == DISPLAYCONFIG_MODE_INFO_TYPE_TARGET) {
                const auto& v = tm.targetMode.targetVideoSignalInfo.vSyncFreq;
                if (v.Denominator) d.refresh_hz = static_cast<double>(v.Numerator) / v.Denominator;
            }
        }
        if (p.sourceInfo.modeInfoIdx != DISPLAYCONFIG_PATH_MODE_IDX_INVALID && p.sourceInfo.modeInfoIdx < nm) {
            const auto& sm = modes[p.sourceInfo.modeInfoIdx];
            if (sm.infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) {
                d.x = sm.sourceMode.position.x;
                d.y = sm.sourceMode.position.y;
                d.width = static_cast<int>(sm.sourceMode.width);
                d.height = static_cast<int>(sm.sourceMode.height);
                d.primary = d.x == 0 && d.y == 0;
            }
        }
        // Virtual and remote displays report 0 or 1 Hz, which means "default", not a rate.
        if (d.refresh_hz < 10) d.refresh_hz = 0;
        out.push_back(std::move(d));
    }
    return out;
}

std::optional<DisplayInfo> display_by_name(const std::wstring& gdi_name) {
    for (auto& d : enumerate_displays()) if (_wcsicmp(d.gdi_name.c_str(), gdi_name.c_str()) == 0) return d;
    return std::nullopt;
}

std::optional<DisplayInfo> display_for_window(HWND hwnd) {
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFOEXW mi = {};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return std::nullopt;
    return display_by_name(mi.szDevice);
}

bool tearing_supported() {
    IDXGIFactory5* f5 = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory5), reinterpret_cast<void**>(&f5))) || !f5) return false;
    BOOL t = FALSE;
    bool ok = SUCCEEDED(f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &t, sizeof(t))) && t;
    f5->Release();
    return ok;
}

std::wstring windows_vrr_setting() {
    wchar_t buf[512];
    DWORD sz = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\DirectX\\UserGpuPreferences",
                     L"DirectXUserGlobalSettings", RRF_RT_REG_SZ, nullptr, buf, &sz) != ERROR_SUCCESS)
        return L"default";
    std::wstring s(buf);
    if (s.find(L"VRROptimizeEnable=1") != std::wstring::npos) return L"on";
    if (s.find(L"VRROptimizeEnable=0") != std::wstring::npos) return L"off";
    return L"default";
}

// ---------------------------------------------------------------- D3DKMT
namespace {
using KmtHandle = UINT;
struct KmtOpenAdapterFromGdiName { WCHAR DeviceName[32]; KmtHandle hAdapter; LUID AdapterLuid; UINT VidPnSourceId; };
struct KmtCloseAdapter { KmtHandle hAdapter; };
struct KmtWaitVBlank { KmtHandle hAdapter; KmtHandle hDevice; UINT VidPnSourceId; };
struct KmtGetScanLine { KmtHandle hAdapter; UINT VidPnSourceId; BOOLEAN InVerticalBlank; UINT ScanLine; };
using PFN_Open = LONG(APIENTRY*)(KmtOpenAdapterFromGdiName*);
using PFN_Close = LONG(APIENTRY*)(const KmtCloseAdapter*);
using PFN_Wait = LONG(APIENTRY*)(const KmtWaitVBlank*);
using PFN_Scan = LONG(APIENTRY*)(KmtGetScanLine*);

struct Kmt {
    PFN_Open open = nullptr;
    PFN_Close close = nullptr;
    PFN_Wait wait = nullptr;
    PFN_Scan scan = nullptr;
    Kmt() {
        HMODULE g = GetModuleHandleW(L"gdi32.dll");
        if (!g) g = LoadLibraryW(L"gdi32.dll");
        if (!g) return;
        open = reinterpret_cast<PFN_Open>(GetProcAddress(g, "D3DKMTOpenAdapterFromGdiDisplayName"));
        close = reinterpret_cast<PFN_Close>(GetProcAddress(g, "D3DKMTCloseAdapter"));
        wait = reinterpret_cast<PFN_Wait>(GetProcAddress(g, "D3DKMTWaitForVerticalBlankEvent"));
        scan = reinterpret_cast<PFN_Scan>(GetProcAddress(g, "D3DKMTGetScanLine"));
    }
};
const Kmt& kmt() { static Kmt k; return k; }
}  // namespace

VBlankSource::~VBlankSource() { close(); }

bool VBlankSource::open(const std::wstring& gdi_name) {
    close();
    if (!kmt().open || gdi_name.size() >= 32) return false;
    KmtOpenAdapterFromGdiName o = {};
    wcsncpy_s(o.DeviceName, gdi_name.c_str(), _TRUNCATE);
    if (kmt().open(&o) != 0) return false;
    adapter_ = o.hAdapter;
    source_ = o.VidPnSourceId;
    return true;
}

void VBlankSource::close() {
    if (adapter_ && kmt().close) {
        KmtCloseAdapter c = {adapter_};
        kmt().close(&c);
    }
    adapter_ = 0;
}

bool VBlankSource::wait_vblank() {
    if (!adapter_ || !kmt().wait) return false;
    KmtWaitVBlank w = {adapter_, 0, source_};
    return kmt().wait(&w) == 0;
}

bool VBlankSource::scanline(int& line, bool& in_vblank) {
    if (!adapter_ || !kmt().scan) return false;
    KmtGetScanLine s = {};
    s.hAdapter = adapter_;
    s.VidPnSourceId = source_;
    if (kmt().scan(&s) != 0) return false;
    line = static_cast<int>(s.ScanLine);
    in_vblank = s.InVerticalBlank != 0;
    return true;
}

// ---------------------------------------------------------------- monitor thread
struct VBlankMonitor::State {
    std::atomic<bool> stop{false};
    std::atomic<bool> running{false};
    mutable std::mutex mu;
    std::wstring name;
    double nominal = 0;
    std::unique_ptr<RefreshModel> model;
};

VBlankMonitor::VBlankMonitor() = default;
VBlankMonitor::~VBlankMonitor() { stop(); }

bool VBlankMonitor::start(const std::wstring& gdi_name, double nominal_hz) {
    if (running() && display() == gdi_name) { set_nominal_hz(nominal_hz); return true; }
    stop();
    auto st = std::make_shared<State>();
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    st->model = std::make_unique<RefreshModel>(static_cast<double>(f.QuadPart));
    st->model->set_nominal_hz(nominal_hz);
    st->name = gdi_name;
    st->nominal = nominal_hz;
    // The thread owns a reference: if stop() times out (driver wait stuck while the display is
    // asleep) the state stays alive until the thread exits.
    auto* ref = new std::shared_ptr<State>(st);
    thread_ = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD {
        std::unique_ptr<std::shared_ptr<State>> holder(static_cast<std::shared_ptr<State>*>(p));
        State& s = **holder;
        // Normal priority: an A/B on the dev machine (refresh-aligned 60 FPS, 2 x 2 runs) showed
        // no pacing difference vs. HIGHEST, and the model's lower-envelope fit absorbs wake
        // jitter - so don't preempt the game's threads 240 times a second.
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
        SetThreadDescription(GetCurrentThread(), L"Cadence vblank monitor");
        VBlankSource src;
        s.running = true;
        while (!s.stop) {
            if (!src.is_open() && !src.open(s.name)) { Sleep(250); continue; }
            if (!src.wait_vblank()) { src.close(); Sleep(50); continue; }
            LARGE_INTEGER t;
            QueryPerformanceCounter(&t);
            std::lock_guard lk(s.mu);
            s.model->add_sample(t.QuadPart);
        }
        s.running = false;
        return 0;
    }, ref, 0, nullptr);
    if (!thread_) { delete ref; return false; }
    st_ = std::move(st);
    return true;
}

void VBlankMonitor::stop() {
    if (!st_) return;
    st_->stop = true;
    if (thread_) {
        WaitForSingleObject(thread_, 500);  // one refresh at most, unless the display is off
        CloseHandle(thread_);
        thread_ = nullptr;
    }
    st_.reset();
}

bool VBlankMonitor::running() const { return st_ && st_->running; }

std::wstring VBlankMonitor::display() const {
    if (!st_) return {};
    std::lock_guard lk(st_->mu);
    return st_->name;
}

void VBlankMonitor::set_nominal_hz(double hz) {
    if (!st_) return;
    std::lock_guard lk(st_->mu);
    if (hz != st_->nominal) { st_->nominal = hz; st_->model->set_nominal_hz(hz); }
}

RefreshEstimate VBlankMonitor::estimate() const {
    if (!st_) return {};
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    std::lock_guard lk(st_->mu);
    return st_->model->estimate(t.QuadPart);
}

}  // namespace cadence::win
