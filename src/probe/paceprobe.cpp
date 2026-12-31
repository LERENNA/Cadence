// paceprobe.exe - deterministic D3D11/D3D12 test load for frame-limiter benchmarking.
//
// Every run replays the same seeded CPU workload (base + uniform jitter + periodic spike), so
// each limiter sees an identical game. Per frame the probe logs the QPC time it samples for
// animation (sim), the time it calls Present and the time Present returns. Combined with
// PresentMon's display times this measures what the eye sees: whether on-screen motion steps
// match the time steps the game simulated.
//
// The adapter is chosen explicitly (high-performance GPU by default) and logged, because on
// hybrid systems the default adapter may not be the one driving the display.
#include <windows.h>
#include <shellapi.h>
#include <d3d11.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <immintrin.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "shell32.lib")

namespace {

struct Args {
    double seconds = 0, cpu_ms = 1.5, jitter_ms = 2.0, spike_ms = 2.5;
    int spike_every = 61, gpu_iters = 200, vsync = 0, windowed = 0, adapter = -1, d3d12 = 0;
    int reflex = 0, fakegen = 0;  // own NVIDIA Reflex / N presents per rendered frame from a second thread
    int width = 1280, height = 720, x = 40, y = 40;
    uint32_t seed = 1234;
    std::wstring log;
} A;

std::atomic<bool> g_quit{false};

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if ((m == WM_KEYDOWN && w == VK_ESCAPE) || m == WM_CLOSE || m == WM_DESTROY) { g_quit = true; return 0; }
    return DefWindowProcW(h, m, w, l);
}

inline int64_t qpc() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }

uint32_t rng_state;
inline double rnd01() {  // xorshift32 - identical sequence to the unit-test workload
    rng_state ^= rng_state << 13; rng_state ^= rng_state >> 17; rng_state ^= rng_state << 5;
    return (rng_state & 0xFFFFFF) / static_cast<double>(0x1000000);
}

const char* kShader = R"(
cbuffer C : register(b0) { float bar_x; float t; int iters; float aspect; };
struct V { float4 p : SV_Position; float2 uv : UV; };
V vs(uint id : SV_VertexID) {
    V o; float2 uv = float2((id << 1) & 2, id & 2);
    o.p = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); o.uv = uv; return o;
}
float4 ps(V i) : SV_Target {
    float a = 0;
    [loop] for (int k = 0; k < iters; k++) a += sin(i.uv.x * 13.0 + k * 0.37 + t) * cos(i.uv.y * 7.0 - k * 0.11);
    float3 c = float3(0.08, 0.09, 0.11) + 0.0002 * a;
    if (abs(i.uv.x - bar_x) < 0.012) c = float3(0.95, 0.95, 0.95);
    if (i.uv.y > 0.8 && frac((i.uv.x - bar_x) * 20.0) < 0.5) c = float3(0.6, 0.6, 0.65);
    return float4(c, 1);
}
)";

void parse_args() {
    int argc;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; i++) {
        auto nx = [&]() -> const wchar_t* { return i + 1 < argc ? argv[++i] : L"0"; };
        std::wstring a = argv[i];
        if (a == L"--seconds") A.seconds = _wtof(nx());
        else if (a == L"--cpu-ms") A.cpu_ms = _wtof(nx());
        else if (a == L"--jitter-ms") A.jitter_ms = _wtof(nx());
        else if (a == L"--spike-ms") A.spike_ms = _wtof(nx());
        else if (a == L"--spike-every") A.spike_every = _wtoi(nx());
        else if (a == L"--gpu-iters") A.gpu_iters = _wtoi(nx());
        else if (a == L"--seed") A.seed = static_cast<uint32_t>(_wtoi(nx()));
        else if (a == L"--vsync") A.vsync = 1;
        else if (a == L"--windowed") A.windowed = 1;
        else if (a == L"--adapter") A.adapter = _wtoi(nx());
        else if (a == L"--d3d12") A.d3d12 = 1;
        else if (a == L"--reflex") A.reflex = 1;
        else if (a == L"--fakegen") A.fakegen = _wtoi(nx());
        else if (a == L"--size") { A.width = _wtoi(nx()); A.height = _wtoi(nx()); }
        else if (a == L"--pos") { A.x = _wtoi(nx()); A.y = _wtoi(nx()); }
        else if (a == L"--log") A.log = nx();
    }
    LocalFree(argv);
}

// NVIDIA Reflex as a game uses it (nvapi.h): one sleep mode, one Sleep at the start of each frame.
struct GameReflex {
    int(__cdecl* set)(IUnknown*, void*) = nullptr;
    int(__cdecl* nap)(IUnknown*) = nullptr;
    IUnknown* dev = nullptr;
    void init(IUnknown* d) {
        HMODULE m = LoadLibraryW(sizeof(void*) == 8 ? L"nvapi64.dll" : L"nvapi.dll");
        auto q = m ? reinterpret_cast<void*(__cdecl*)(unsigned)>(GetProcAddress(m, "nvapi_QueryInterface")) : nullptr;
        if (!q || reinterpret_cast<int(__cdecl*)()>(q(0x0150E828))() != 0) return;
        set = reinterpret_cast<int(__cdecl*)(IUnknown*, void*)>(q(0xAC1CA9E0));
        nap = reinterpret_cast<int(__cdecl*)(IUnknown*)>(q(0x852CD1D2));
        struct { uint32_t version; uint8_t on, boost; uint32_t us; uint8_t markers, queue, rsvd[30]; } p = {};
        p.version = sizeof(p) | (1u << 16);
        p.on = 1;
        if (set && set(d, &p) == 0) dev = d;
    }
    void sleep() { if (dev) nap(dev); }
} g_reflex;

struct Rec { int64_t sim, call, ret; float work_us; };

// Picks the render adapter: explicit index, else the high-performance GPU.
IDXGIAdapter1* pick_adapter(IDXGIFactory6* f6, std::wstring& name) {
    IDXGIAdapter1* ad = nullptr;
    if (A.adapter >= 0) f6->EnumAdapters1(static_cast<UINT>(A.adapter), &ad);
    else f6->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, __uuidof(IDXGIAdapter1), reinterpret_cast<void**>(&ad));
    if (ad) {
        DXGI_ADAPTER_DESC1 d;
        ad->GetDesc1(&d);
        name = d.Description;
    }
    return ad;
}

// Which adapter owns the monitor the window is on (for the log: render vs. display adapter).
std::wstring display_adapter_for(IDXGIFactory6* f6, HWND hwnd) {
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY);
    IDXGIAdapter1* ad = nullptr;
    for (UINT i = 0; f6->EnumAdapters1(i, &ad) == S_OK; i++) {
        IDXGIOutput* o = nullptr;
        for (UINT k = 0; ad->EnumOutputs(k, &o) == S_OK; k++) {
            DXGI_OUTPUT_DESC od;
            o->GetDesc(&od);
            o->Release();
            if (od.Monitor == mon) {
                DXGI_ADAPTER_DESC1 d;
                ad->GetDesc1(&d);
                ad->Release();
                return d.Description;
            }
        }
        ad->Release();
    }
    return L"unknown";
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    parse_args();
    rng_state = A.seed ? A.seed : 1;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    int W = A.windowed ? A.width : GetSystemMetrics(SM_CXSCREEN);
    int H = A.windowed ? A.height : GetSystemMetrics(SM_CYSCREEN);
    WNDCLASSEXW wc = {sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"paceprobe";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);
    DWORD style = A.windowed ? WS_OVERLAPPEDWINDOW : WS_POPUP;
    RECT r = {0, 0, W, H};
    AdjustWindowRect(&r, style, FALSE);
    HWND hwnd = CreateWindowExW(A.windowed ? 0 : WS_EX_TOPMOST, wc.lpszClassName, L"paceprobe", style | WS_VISIBLE,
                                A.windowed ? A.x : 0, A.windowed ? A.y : 0, r.right - r.left, r.bottom - r.top, nullptr,
                                nullptr, inst, nullptr);
    SetForegroundWindow(hwnd);
    if (!A.windowed) ShowCursor(FALSE);

    IDXGIFactory6* f6 = nullptr;
    if (FAILED(CreateDXGIFactory2(0, __uuidof(IDXGIFactory6), reinterpret_cast<void**>(&f6)))) return 1;
    std::wstring render_name;
    IDXGIAdapter1* adapter = pick_adapter(f6, render_name);
    std::wstring display_name = display_adapter_for(f6, hwnd);
    BOOL tearing = FALSE;
    f6->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing));

    DXGI_SWAP_CHAIN_DESC1 d = {};
    d.Width = W;
    d.Height = H;
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = 2;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    d.Flags = tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    IDXGISwapChain1* sc = nullptr;

    // ---- D3D11 objects
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11Buffer* cbuf = nullptr;
    struct CB { float bar_x, t; int iters; float aspect; } cb = {0, 0, A.gpu_iters, static_cast<float>(W) / H};
    // ---- D3D12 objects
    ID3D12Device* d12 = nullptr;
    ID3D12CommandQueue* q12 = nullptr;
    ID3D12DescriptorHeap* heap = nullptr;
    ID3D12Resource* bufs[2] = {};
    ID3D12CommandAllocator* alloc[2] = {};
    ID3D12GraphicsCommandList* cl = nullptr;
    ID3D12Fence* fence = nullptr;
    HANDLE fence_ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    UINT64 fence_val[2] = {};
    UINT64 next_fence = 1;
    UINT rtv_size = 0;
    IDXGISwapChain3* sc3 = nullptr;

    if (!A.d3d12) {
        if (FAILED(D3D11CreateDevice(adapter, adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                     nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx)))
            return 1;
        if (FAILED(f6->CreateSwapChainForHwnd(dev, hwnd, &d, nullptr, nullptr, &sc))) return 2;
        ID3D11Texture2D* bb;
        sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb));
        dev->CreateRenderTargetView(bb, nullptr, &rtv);
        bb->Release();
        using PFN_Compile = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR,
                                             LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
        HMODULE dc = LoadLibraryW(L"d3dcompiler_47.dll");
        auto compile = dc ? reinterpret_cast<PFN_Compile>(GetProcAddress(dc, "D3DCompile")) : nullptr;
        if (!compile) { MessageBoxW(hwnd, L"d3dcompiler_47.dll missing", L"paceprobe", 0); return 3; }
        ID3DBlob *vsb = nullptr, *psb = nullptr, *err = nullptr;
        compile(kShader, strlen(kShader), "p", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vsb, &err);
        compile(kShader, strlen(kShader), "p", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &psb, &err);
        dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs);
        dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps);
        D3D11_BUFFER_DESC bd = {sizeof(CB), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER};
        dev->CreateBuffer(&bd, nullptr, &cbuf);
    } else {
        if (FAILED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), reinterpret_cast<void**>(&d12))))
            return 1;
        D3D12_COMMAND_QUEUE_DESC qd = {};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        d12->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), reinterpret_cast<void**>(&q12));
        if (FAILED(f6->CreateSwapChainForHwnd(q12, hwnd, &d, nullptr, nullptr, &sc))) return 2;
        sc->QueryInterface(__uuidof(IDXGISwapChain3), reinterpret_cast<void**>(&sc3));
        D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 2};
        d12->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void**>(&heap));
        rtv_size = d12->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        for (UINT i = 0; i < 2; i++) {
            sc->GetBuffer(i, __uuidof(ID3D12Resource), reinterpret_cast<void**>(&bufs[i]));
            D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart();
            h.ptr += i * rtv_size;
            d12->CreateRenderTargetView(bufs[i], nullptr, h);
            d12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), reinterpret_cast<void**>(&alloc[i]));
        }
        d12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc[0], nullptr, __uuidof(ID3D12GraphicsCommandList),
                               reinterpret_cast<void**>(&cl));
        cl->Close();
        d12->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), reinterpret_cast<void**>(&fence));
    }
    f6->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    D3D11_VIEWPORT vp = {0, 0, static_cast<float>(W), static_cast<float>(H), 0, 1};

    LARGE_INTEGER fq;
    QueryPerformanceFrequency(&fq);
    const double freq = static_cast<double>(fq.QuadPart);
    std::vector<Rec> log;
    log.reserve(400000);
    const int64_t t0 = qpc();
    uint64_t frame = 0;
    const UINT pflags = (tearing && !A.vsync) ? DXGI_PRESENT_ALLOW_TEARING : 0;

    if (A.reflex) g_reflex.init(A.d3d12 ? static_cast<IUnknown*>(d12) : static_cast<IUnknown*>(dev));

    // Imitation of frame generation: this thread presents N times per rendered frame, evenly spaced over
    // the average render interval; the game loop below only simulates and hands frames over.
    std::atomic<uint64_t> handed{0}, taken{0};
    std::thread generator;
    if (A.fakegen > 1 && !A.d3d12) generator = std::thread([&] {
        double avg = freq / 60;
        int64_t last = 0;
        while (!g_quit) {
            while (handed.load() == taken.load()) { if (g_quit) return; _mm_pause(); }
            const int64_t now = qpc();
            if (last) avg += (std::min(static_cast<double>(now - last), freq / 5) - avg) * 0.1;
            last = now;
            taken.fetch_add(1);  // the game may start its next frame
            for (int k = 0; k < A.fakegen; k++) {
                while (qpc() < now + static_cast<int64_t>(k * avg / A.fakegen)) _mm_pause();
                ctx->OMSetRenderTargets(1, &rtv, nullptr);
                ctx->RSSetViewports(1, &vp);
                ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                ctx->VSSetShader(vs, nullptr, 0);
                ctx->PSSetShader(ps, nullptr, 0);
                ctx->PSSetConstantBuffers(0, 1, &cbuf);
                ctx->Draw(3, 0);
                sc->Present(0, pflags);
            }
        }
    });

    while (!g_quit) {
        if (A.reflex) g_reflex.sleep();
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        // ---- frame start: the time a game samples for animation / input
        const int64_t sim = qpc();
        const double secs = (sim - t0) / freq;
        if (A.seconds > 0 && secs >= A.seconds) break;

        // ---- deterministic CPU work: base + uniform jitter + periodic spike
        double work_ms = A.cpu_ms + A.jitter_ms * rnd01();
        if (A.spike_every > 0 && frame % A.spike_every == static_cast<uint64_t>(A.spike_every) - 1) work_ms += A.spike_ms;
        const int64_t until = sim + static_cast<int64_t>(work_ms * 1e-3 * freq);
        while (qpc() < until) _mm_pause();
        if (generator.joinable()) {
            while (taken.load() != handed.load() && !g_quit) _mm_pause();
            handed.fetch_add(1);
            frame++;
            continue;
        }

        // ---- GPU work + moving bar (one screen width per 2 s, driven by sim time)
        const float bar = static_cast<float>(std::fmod(secs * 0.5, 1.0));
        if (!A.d3d12) {
            cb.t = static_cast<float>(secs);
            cb.bar_x = bar;
            ctx->UpdateSubresource(cbuf, 0, nullptr, &cb, 0, 0);
            ctx->OMSetRenderTargets(1, &rtv, nullptr);
            ctx->RSSetViewports(1, &vp);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(vs, nullptr, 0);
            ctx->PSSetShader(ps, nullptr, 0);
            ctx->PSSetConstantBuffers(0, 1, &cbuf);
            ctx->Draw(3, 0);
        } else {
            UINT bi = sc3->GetCurrentBackBufferIndex();
            if (fence->GetCompletedValue() < fence_val[bi]) {
                fence->SetEventOnCompletion(fence_val[bi], fence_ev);
                WaitForSingleObject(fence_ev, INFINITE);
            }
            alloc[bi]->Reset();
            cl->Reset(alloc[bi], nullptr);
            D3D12_RESOURCE_BARRIER b = {};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition.pResource = bufs[bi];
            b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            b.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
            b.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
            cl->ResourceBarrier(1, &b);
            D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart();
            h.ptr += bi * rtv_size;
            const float bg[4] = {0.08f, 0.09f, 0.11f, 1}, fg[4] = {0.95f, 0.95f, 0.95f, 1};
            cl->ClearRenderTargetView(h, bg, 0, nullptr);
            LONG bx = static_cast<LONG>(bar * W);
            D3D12_RECT rc = {bx - W / 80, 0, bx + W / 80, H};
            cl->ClearRenderTargetView(h, fg, 1, &rc);
            std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
            cl->ResourceBarrier(1, &b);
            cl->Close();
            ID3D12CommandList* lists[] = {cl};
            q12->ExecuteCommandLists(1, lists);
        }

        const int64_t call = qpc();
        sc->Present(A.vsync ? 1 : 0, pflags);
        const int64_t ret = qpc();
        if (A.d3d12) {
            UINT bi = (sc3->GetCurrentBackBufferIndex() + 1) % 2;  // buffer just presented
            q12->Signal(fence, next_fence);
            fence_val[bi] = next_fence++;
        }
        if (!A.log.empty()) log.push_back({sim, call, ret, static_cast<float>(work_ms * 1000.0)});
        frame++;
    }

    g_quit = true;
    if (generator.joinable()) generator.join();
    if (!A.log.empty()) {
        FILE* f = _wfopen(A.log.c_str(), L"w");
        if (f) {
            fprintf(f,
                    "# paceprobe qpc_freq=%.0f api=%s seed=%u cpu_ms=%.3f jitter_ms=%.3f spike_ms=%.3f spike_every=%d "
                    "gpu_iters=%d tearing=%d vsync=%d windowed=%d width=%d height=%d render_adapter=\"%ls\" "
                    "display_adapter=\"%ls\"\n",
                    freq, A.d3d12 ? "d3d12" : "d3d11", A.seed, A.cpu_ms, A.jitter_ms, A.spike_ms, A.spike_every,
                    A.gpu_iters, static_cast<int>(tearing), A.vsync, A.windowed, W, H, render_name.c_str(), display_name.c_str());
            fprintf(f, "frame,sim_qpc,call_qpc,ret_qpc,work_us\n");
            for (size_t i = 0; i < log.size(); i++)
                fprintf(f, "%zu,%lld,%lld,%lld,%.1f\n", i, static_cast<long long>(log[i].sim),
                        static_cast<long long>(log[i].call), static_cast<long long>(log[i].ret), log[i].work_us);
            fclose(f);
        }
    }
    return 0;
}
