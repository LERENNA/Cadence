// cadence64.dll / cadence32.dll - injected frame pacer.
//
// Hooks IDXGISwapChain::Present / IDXGISwapChain1::Present1 (D3D10/11/12 titles) by patching
// swap-chain vtables in dxgi.dll:
//  - The vtable is located with a WARP (CPU-only) D3D11 device and a hidden-window swap chain,
//    so hook installation never touches the game's GPU device or the GPU driver.
//  - IDXGIFactory::CreateSwapChain* are hooked too: any swap chain whose class has a different
//    vtable gets patched the moment the game creates it.
// The module pins itself (it is never unloaded: unhooking safely under a running game is not
// possible); Mode::Off turns every hook into a pass-through.
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <atomic>
#include <memory>
#include "runtime.h"

using namespace cadence;

namespace {

std::atomic<hook::Runtime*> g_rt{nullptr};
thread_local int t_depth = 0;

using PFN_Present = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using PFN_Present1 = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
using PFN_CreateSC = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
using PFN_CreateSCHwnd = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                                                     const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**);
using PFN_CreateSCCore = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, IUnknown*, const DXGI_SWAP_CHAIN_DESC1*,
                                                     IDXGIOutput*, IDXGISwapChain1**);
using PFN_CreateSCComp = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, const DXGI_SWAP_CHAIN_DESC1*,
                                                     IDXGIOutput*, IDXGISwapChain1**);

// vtable slots
constexpr int kVtPresent = 8, kVtPresent1 = 22;
constexpr int kVtCreateSC = 10, kVtCreateSCHwnd = 15, kVtCreateSCCore = 16, kVtCreateSCComp = 24;

bool patch_slot(void** vt, int idx, void* fn, void** orig) {
    DWORD old;
    if (!VirtualProtect(&vt[idx], sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) return false;
    *orig = vt[idx];
    InterlockedExchangePointer(&vt[idx], fn);
    VirtualProtect(&vt[idx], sizeof(void*), old, &old);
    FlushInstructionCache(GetCurrentProcess(), &vt[idx], sizeof(void*));
    return true;
}

// ---------------------------------------------------------------- swap-chain hooks
template <typename F>
HRESULT paced(IDXGISwapChain* sc, UINT sync, UINT flags, F& real) {
    hook::Runtime* rt = g_rt.load(std::memory_order_acquire);
    if (!rt || t_depth > 0) return real();  // re-entrant Present (overlays) passes through
    t_depth++;
    HRESULT hr = rt->on_present(sc, sync, flags, hook::PresentFn(real));
    t_depth--;
    return hr;
}

// One trampoline set per patched swap-chain vtable.
template <int K>
struct ScHooks {
    static inline PFN_Present o_present = nullptr;
    static inline PFN_Present1 o_present1 = nullptr;
    static HRESULT STDMETHODCALLTYPE Present(IDXGISwapChain* sc, UINT si, UINT fl) {
        auto real = [&] { return o_present(sc, si, fl); };
        return paced(sc, si, fl, real);
    }
    static HRESULT STDMETHODCALLTYPE Present1(IDXGISwapChain1* sc, UINT si, UINT fl, const DXGI_PRESENT_PARAMETERS* pp) {
        auto real = [&] { return o_present1(sc, si, fl, pp); };
        return paced(sc, si, fl, real);
    }
};

constexpr int kMaxVtables = 4;
SRWLOCK g_vt_lock = SRWLOCK_INIT;
void** g_vtables[kMaxVtables] = {};
int g_nvt = 0;

template <int K>
bool install_sc(void** vt, bool has_present1) {
    if (!patch_slot(vt, kVtPresent, reinterpret_cast<void*>(&ScHooks<K>::Present), reinterpret_cast<void**>(&ScHooks<K>::o_present)))
        return false;
    if (has_present1)
        patch_slot(vt, kVtPresent1, reinterpret_cast<void*>(&ScHooks<K>::Present1), reinterpret_cast<void**>(&ScHooks<K>::o_present1));
    return true;
}

bool is_our_present(void* fn) {
    return fn == reinterpret_cast<void*>(&ScHooks<0>::Present) || fn == reinterpret_cast<void*>(&ScHooks<1>::Present) ||
           fn == reinterpret_cast<void*>(&ScHooks<2>::Present) || fn == reinterpret_cast<void*>(&ScHooks<3>::Present);
}

// Patches the vtable of `sc` if it is new. Safe to call from any thread.
bool hook_swapchain_object(IUnknown* obj) {
    if (!obj) return false;
    IDXGISwapChain* sc = nullptr;
    if (FAILED(obj->QueryInterface(__uuidof(IDXGISwapChain), reinterpret_cast<void**>(&sc))) || !sc) return false;
    IDXGISwapChain1* sc1 = nullptr;
    bool has1 = SUCCEEDED(sc->QueryInterface(__uuidof(IDXGISwapChain1), reinterpret_cast<void**>(&sc1))) && sc1;
    if (sc1) sc1->Release();
    void** vt = *reinterpret_cast<void***>(sc);
    sc->Release();
    AcquireSRWLockExclusive(&g_vt_lock);
    bool ok = true;
    bool known = is_our_present(vt[kVtPresent]);
    for (int i = 0; i < g_nvt && !known; i++) known = g_vtables[i] == vt;
    if (!known && g_nvt < kMaxVtables) {
        switch (g_nvt) {
            case 0: ok = install_sc<0>(vt, has1); break;
            case 1: ok = install_sc<1>(vt, has1); break;
            case 2: ok = install_sc<2>(vt, has1); break;
            default: ok = install_sc<3>(vt, has1); break;
        }
        if (ok) g_vtables[g_nvt++] = vt;
    }
    ReleaseSRWLockExclusive(&g_vt_lock);
    return ok;
}

// ---------------------------------------------------------------- factory hooks
PFN_CreateSC o_create_sc = nullptr;
PFN_CreateSCHwnd o_create_sc_hwnd = nullptr;
PFN_CreateSCCore o_create_sc_core = nullptr;
PFN_CreateSCComp o_create_sc_comp = nullptr;

HRESULT STDMETHODCALLTYPE CreateSwapChain_hook(IDXGIFactory* f, IUnknown* dev, DXGI_SWAP_CHAIN_DESC* d, IDXGISwapChain** out) {
    HRESULT hr = o_create_sc(f, dev, d, out);
    if (SUCCEEDED(hr) && out && *out) hook_swapchain_object(*out);
    return hr;
}
HRESULT STDMETHODCALLTYPE CreateSwapChainForHwnd_hook(IDXGIFactory2* f, IUnknown* dev, HWND h, const DXGI_SWAP_CHAIN_DESC1* d,
                                                      const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fd, IDXGIOutput* o, IDXGISwapChain1** out) {
    HRESULT hr = o_create_sc_hwnd(f, dev, h, d, fd, o, out);
    if (SUCCEEDED(hr) && out && *out) hook_swapchain_object(*out);
    return hr;
}
HRESULT STDMETHODCALLTYPE CreateSwapChainForCoreWindow_hook(IDXGIFactory2* f, IUnknown* dev, IUnknown* w,
                                                            const DXGI_SWAP_CHAIN_DESC1* d, IDXGIOutput* o, IDXGISwapChain1** out) {
    HRESULT hr = o_create_sc_core(f, dev, w, d, o, out);
    if (SUCCEEDED(hr) && out && *out) hook_swapchain_object(*out);
    return hr;
}
HRESULT STDMETHODCALLTYPE CreateSwapChainForComposition_hook(IDXGIFactory2* f, IUnknown* dev, const DXGI_SWAP_CHAIN_DESC1* d,
                                                             IDXGIOutput* o, IDXGISwapChain1** out) {
    HRESULT hr = o_create_sc_comp(f, dev, d, o, out);
    if (SUCCEEDED(hr) && out && *out) hook_swapchain_object(*out);
    return hr;
}

bool hook_factory(IDXGIFactory2* fac) {
    void** vt = *reinterpret_cast<void***>(fac);
    if (vt[kVtCreateSC] == reinterpret_cast<void*>(&CreateSwapChain_hook)) return true;
    bool ok = patch_slot(vt, kVtCreateSC, reinterpret_cast<void*>(&CreateSwapChain_hook), reinterpret_cast<void**>(&o_create_sc));
    ok &= patch_slot(vt, kVtCreateSCHwnd, reinterpret_cast<void*>(&CreateSwapChainForHwnd_hook), reinterpret_cast<void**>(&o_create_sc_hwnd));
    ok &= patch_slot(vt, kVtCreateSCCore, reinterpret_cast<void*>(&CreateSwapChainForCoreWindow_hook), reinterpret_cast<void**>(&o_create_sc_core));
    ok &= patch_slot(vt, kVtCreateSCComp, reinterpret_cast<void*>(&CreateSwapChainForComposition_hook), reinterpret_cast<void**>(&o_create_sc_comp));
    return ok;
}

// ---------------------------------------------------------------- install
HWND make_hidden_window() {
    WNDCLASSEXW wc = {sizeof(wc)};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"CadenceHookProbe";
    RegisterClassExW(&wc);
    return CreateWindowExW(0, wc.lpszClassName, L"", WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, wc.hInstance, nullptr);
}

int32_t install_hooks(int32_t& err) {
    int32_t mask = 0;
    IDXGIFactory2* fac = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(&fac))) || !fac) {
        err = static_cast<int32_t>(GetLastError());
        return 0;
    }
    ID3D11Device* dev = nullptr;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, nullptr);
    HWND hwnd = make_hidden_window();
    if (SUCCEEDED(hr) && dev && hwnd) {
        DXGI_SWAP_CHAIN_DESC1 d = {};
        d.Width = d.Height = 16;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.BufferCount = 2;
        d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        IDXGISwapChain1* sc = nullptr;
        hr = fac->CreateSwapChainForHwnd(dev, hwnd, &d, nullptr, nullptr, &sc);
        if (SUCCEEDED(hr) && sc) {
            if (hook_swapchain_object(sc)) mask |= proto::kHookDxgiSwapChain;
            sc->Release();
        } else {
            err = static_cast<int32_t>(hr);
        }
    } else {
        err = static_cast<int32_t>(hr);
    }
    if (dev) dev->Release();
    if (hwnd) DestroyWindow(hwnd);
    if (hook_factory(fac)) mask |= proto::kHookDxgiFactory;
    fac->Release();
    return mask;
}

void disable_power_throttling() {
    // Opt this process out of EcoQoS and timer-resolution throttling (Win10 21H2+/Win11), which
    // otherwise coarsens timers when the game window loses focus. Process-scoped.
    PROCESS_POWER_THROTTLING_STATE s = {};
    s.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    s.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
    s.StateMask = 0;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &s, sizeof(s));
}

DWORD WINAPI init_thread(LPVOID param) {
    SetThreadDescription(GetCurrentThread(), L"Cadence init");
    std::unique_ptr<win::SharedBlock> block(static_cast<win::SharedBlock*>(param));
    // The injector publishes the config before loading the DLL, so the diagnostic switch is
    // already visible here (load-time only: it cannot be undone safely while running).
    if (!(block->get().config.flags & proto::kCfgNoPowerOptOut)) disable_power_throttling();
    auto* rt = new hook::Runtime(std::move(block));  // lives for the process lifetime
    g_rt.store(rt, std::memory_order_release);
    int32_t err = 0;
    int32_t mask = install_hooks(err);
    auto& st = rt->shared().status;
    st.hook_flags = mask;
    st.last_error = err;
    st.init_state = (mask & proto::kHookDxgiSwapChain) ? proto::kInitHooked
                  : (mask & proto::kHookDxgiFactory)   ? proto::kInitHooked  // swap chains hooked on creation
                                                       : proto::kInitFailed;
    // Maintenance loop: display changes and the vblank monitor, off the game's threads.
    SetThreadDescription(GetCurrentThread(), L"Cadence maintenance");
    for (;;) {
        WaitForSingleObject(rt->wake_event(), 1000);
        rt->maintain();
    }
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        // One Cadence hook per game. A second copy (another install folder or version) would hook
        // Present again and stack two limiters, so it refuses to load (LoadLibrary fails) before
        // touching anything. The marker lives as long as the process (handle never closed).
        wchar_t marker[64];
        swprintf_s(marker, L"Local\\Cadence.Hook.%lu", GetCurrentProcessId());
        HANDLE m = CreateMutexW(nullptr, FALSE, marker);
        if (m && GetLastError() == ERROR_ALREADY_EXISTS) { CloseHandle(m); return FALSE; }
        HMODULE pinned = nullptr;  // never unload while vtables point into this module
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&DllMain), &pinned);
        // Map the control block synchronously (allowed under the loader lock), so the injector
        // may close its handle as soon as LoadLibrary returns without losing the config.
        auto block = win::SharedBlock::create(GetCurrentProcessId());
        if (!block) return TRUE;  // stay loaded but inert
        block->get().status.init_state = proto::kInitLoading;
        // Device creation is not allowed under the loader lock: do the rest on a thread.
        HANDLE th = CreateThread(nullptr, 0, init_thread, block.get(), 0, nullptr);
        if (th) { block.release(); CloseHandle(th); }
    }
    return TRUE;
}
