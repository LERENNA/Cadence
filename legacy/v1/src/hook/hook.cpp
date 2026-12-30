// cadence.dll - injected frame pacer. Hooks IDXGISwapChain::Present / Present1
// (covers D3D10/11/12 titles) by patching the swap chain vtables in dxgi.dll.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include "../common/shared.h"
#include "pacer.h"
#include "waiter_win.h"

using namespace cadence;

typedef HRESULT(STDMETHODCALLTYPE* PFN_Present)(IDXGISwapChain*, UINT, UINT);
typedef HRESULT(STDMETHODCALLTYPE* PFN_Present1)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);

static const int VT_PRESENT = 8;    // IDXGISwapChain::Present
static const int VT_PRESENT1 = 22;  // IDXGISwapChain1::Present1

static CadenceShared* g_sh = nullptr;
static HANDLE g_map = nullptr;
static WinClock* g_clock = nullptr;
static Pacer* g_pacer = nullptr;
static CRITICAL_SECTION g_cs;
static LONG g_seen_seq = -1;
static void* g_primary = nullptr;
static int64_t g_primary_last = 0;
static int64_t g_last_present_qpc = 0;
static thread_local int t_depth = 0;

// ---------------------------------------------------------------- shared memory
static void open_shared() {
    wchar_t name[64];
    cadence_mapping_name(GetCurrentProcessId(), name, 64);
    g_map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name);
    bool created = false;
    if (!g_map) {
        g_map = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                   sizeof(CadenceShared), name);
        created = true;
    }
    if (g_map) g_sh = (CadenceShared*)MapViewOfFile(g_map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(CadenceShared));
    if (!g_sh) {  // last resort: private block
        static CadenceShared local;
        g_sh = &local;
        created = true;
    }
    if (created || g_sh->magic != CADENCE_MAGIC) {
        cadence_defaults(g_sh);
        // Optional env overrides (inherited when started through cadence.exe run).
        wchar_t buf[64];
        if (GetEnvironmentVariableW(L"CADENCE_FPS", buf, 64)) g_sh->target_fps = _wtof(buf);
        if (GetEnvironmentVariableW(L"CADENCE_MODE", buf, 64)) g_sh->mode = _wtoi(buf);
        InterlockedIncrement(&g_sh->config_seq);
    }
}

static void disable_power_throttling() {
    // Opt this process out of EcoQoS and timer-resolution throttling (Win10 21H2+/Win11),
    // which otherwise coarsens timers when the game window loses focus.
    typedef struct { ULONG Version, ControlMask, StateMask; } PPTS;
    typedef BOOL(WINAPI* PFN)(HANDLE, int, LPVOID, DWORD);
    PFN spi = (PFN)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetProcessInformation");
    if (!spi) return;
    PPTS s = {1, 0x1 | 0x4, 0};  // EXECUTION_SPEED | IGNORE_TIMER_RESOLUTION, state off
    spi(GetCurrentProcess(), 4 /*ProcessPowerThrottling*/, &s, sizeof(s));
}

// ---------------------------------------------------------------- pacing
static void apply_config_if_changed() {
    LONG seq = g_sh->config_seq;
    if (seq == g_seen_seq) return;
    g_seen_seq = seq;
    g_clock->set_min_spin_us(g_sh->min_spin_us > 0 ? g_sh->min_spin_us : 250.0);
    g_clock->set_flags((g_sh->flags & CADENCE_FLAG_BOOST_SPIN) != 0,
                       (g_sh->flags & CADENCE_FLAG_NO_SPIN) != 0);
    g_pacer->configure(g_sh->target_fps, g_sh->mode, g_sh->guard_us);
}

// Returns true if this swap chain is the one we pace (games occasionally own more
// than one; pacing all of them would divide the frame rate).
static bool is_primary(void* sc, int64_t now) {
    if (sc == g_primary) { g_primary_last = now; return true; }
    if (!g_primary || (double)(now - g_primary_last) > 0.5 * g_clock->freq) {
        g_primary = sc; g_primary_last = now; g_pacer->configure(g_sh->target_fps, g_sh->mode, g_sh->guard_us);
        return true;
    }
    return false;
}

static void record_present(int64_t t) {
    if (g_last_present_qpc) {
        float ms = (float)((double)(t - g_last_present_qpc) * 1000.0 / g_clock->freq);
        LONG p = g_sh->ring_pos;
        g_sh->ring_ms[p % CADENCE_RING] = ms;
        g_sh->ring_pos = (p + 1) % CADENCE_RING;
    }
    g_last_present_qpc = t;
}

template <typename F>
static HRESULT paced(void* sc, UINT flags, F&& call_real) {
    if ((flags & DXGI_PRESENT_TEST) || t_depth > 0 || !g_pacer) return call_real();
    t_depth++;
    HRESULT hr;
    EnterCriticalSection(&g_cs);
    int64_t now = g_clock->now();
    if (!is_primary(sc, now)) {
        LeaveCriticalSection(&g_cs);
        hr = call_real();
        t_depth--;
        return hr;
    }
    apply_config_if_changed();
    g_pacer->pre_present();
    record_present(g_clock->now());
    hr = call_real();
    g_pacer->post_present();
    const PacerStats& st = g_pacer->stats();
    g_sh->frames = st.frames;
    g_sh->late_frames = st.late;
    g_sh->spin_margin_us = g_clock->margin_us();
    g_sh->oversleep_peak_us = g_clock->peak_us();
    g_sh->predicted_work_us = st.predicted_work_ticks * 1e6 / g_clock->freq;
    LeaveCriticalSection(&g_cs);
    t_depth--;
    return hr;
}

// One set of trampolines per patched vtable (D3D11-created and D3D12-created swap
// chains can live in different vtables).
template <int K>
struct Hooks {
    static PFN_Present o_present;
    static PFN_Present1 o_present1;
    static HRESULT STDMETHODCALLTYPE Present(IDXGISwapChain* sc, UINT si, UINT fl) {
        return paced(sc, fl, [&] { return o_present(sc, si, fl); });
    }
    static HRESULT STDMETHODCALLTYPE Present1(IDXGISwapChain1* sc, UINT si, UINT fl,
                                              const DXGI_PRESENT_PARAMETERS* pp) {
        return paced(sc, fl, [&] { return o_present1(sc, si, fl, pp); });
    }
};
template <int K> PFN_Present Hooks<K>::o_present = nullptr;
template <int K> PFN_Present1 Hooks<K>::o_present1 = nullptr;

static void** g_patched_vt[2] = {nullptr, nullptr};

static bool patch_slot(void** vt, int idx, void* fn, void** orig) {
    DWORD old;
    if (!VirtualProtect(&vt[idx], sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) return false;
    *orig = vt[idx];
    vt[idx] = fn;
    VirtualProtect(&vt[idx], sizeof(void*), old, &old);
    FlushInstructionCache(GetCurrentProcess(), &vt[idx], sizeof(void*));
    return true;
}

template <int K>
static bool hook_vtable(void** vt, bool has_present1) {
    for (int i = 0; i < 2; i++) if (g_patched_vt[i] == vt) return true;  // already done
    if (!patch_slot(vt, VT_PRESENT, (void*)&Hooks<K>::Present, (void**)&Hooks<K>::o_present)) return false;
    if (has_present1)
        patch_slot(vt, VT_PRESENT1, (void*)&Hooks<K>::Present1, (void**)&Hooks<K>::o_present1);
    g_patched_vt[K] = vt;
    return true;
}

// ---------------------------------------------------------------- dummy devices
static HWND make_window() {
    WNDCLASSEXW wc = {sizeof(wc)};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"CadenceDummy";
    RegisterClassExW(&wc);
    return CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64,
                           nullptr, nullptr, wc.hInstance, nullptr);
}

static DXGI_SWAP_CHAIN_DESC1 flip_desc() {
    DXGI_SWAP_CHAIN_DESC1 d = {};
    d.Width = 64; d.Height = 64;
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = 2;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    return d;
}

static bool hook_d3d11(HWND hwnd, IDXGIFactory2* fac) {
    ID3D11Device* dev = nullptr;
    D3D_FEATURE_LEVEL fl;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                 D3D11_SDK_VERSION, &dev, &fl, nullptr))) {
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                     D3D11_SDK_VERSION, &dev, &fl, nullptr)))
            return false;
    }
    DXGI_SWAP_CHAIN_DESC1 d = flip_desc();
    IDXGISwapChain1* sc = nullptr;
    bool ok = false;
    if (SUCCEEDED(fac->CreateSwapChainForHwnd(dev, hwnd, &d, nullptr, nullptr, &sc)) && sc) {
        ok = hook_vtable<0>(*(void***)sc, true);
        sc->Release();
    }
    dev->Release();
    return ok;
}

static bool hook_d3d12(HWND hwnd, IDXGIFactory2* fac) {
    HMODULE m = LoadLibraryW(L"d3d12.dll");
    if (!m) return false;
    typedef HRESULT(WINAPI * PFN_CD)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
    PFN_CD create = (PFN_CD)GetProcAddress(m, "D3D12CreateDevice");
    if (!create) return false;
    ID3D12Device* dev = nullptr;
    if (FAILED(create(nullptr, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), (void**)&dev))) return false;
    D3D12_COMMAND_QUEUE_DESC qd = {};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ID3D12CommandQueue* q = nullptr;
    bool ok = false;
    if (SUCCEEDED(dev->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), (void**)&q))) {
        DXGI_SWAP_CHAIN_DESC1 d = flip_desc();
        IDXGISwapChain1* sc = nullptr;
        if (SUCCEEDED(fac->CreateSwapChainForHwnd(q, hwnd, &d, nullptr, nullptr, &sc)) && sc) {
            ok = hook_vtable<1>(*(void***)sc, true);
            sc->Release();
        }
        q->Release();
    }
    dev->Release();
    return ok;
}

static DWORD WINAPI init_thread(LPVOID) {
    disable_power_throttling();
    g_clock = new WinClock();
    g_pacer = new Pacer(g_clock);
    HWND hwnd = make_window();
    IDXGIFactory2* fac = nullptr;
    LONG mask = 0;
    if (hwnd && SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory2), (void**)&fac))) {
        if (hook_d3d11(hwnd, fac)) mask |= 1;
        if (hook_d3d12(hwnd, fac)) mask |= 2;
        fac->Release();
    }
    if (hwnd) DestroyWindow(hwnd);
    g_sh->hooked = mask;
    if (!mask) g_sh->last_error = (LONG)GetLastError();
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(h);
        InitializeCriticalSection(&g_cs);
        open_shared();
        // Device creation is not allowed under the loader lock: do it on a thread.
        HANDLE th = CreateThread(nullptr, 0, init_thread, nullptr, 0, nullptr);
        if (th) CloseHandle(th);
    }
    return TRUE;
}
