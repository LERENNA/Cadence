// paceprobe.exe - deterministic D3D11 test load for frame-limiter benchmarking.
//
// Every run replays the same pseudo-random CPU work sequence (seeded), so each limiter
// sees an identical workload. The app logs, per frame, the QPC time it sampled for
// animation (sim), the time it called Present and the time Present returned. Combined
// with PresentMon's display times this measures what the eye actually sees: whether
// on-screen motion steps match the time steps the game simulated.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <d3d11.h>
#include <dxgi1_5.h>
#include <d3dcompiler.h>
#include <stdio.h>
#include <stdint.h>
#include <math.h>
#include <vector>
#include <immintrin.h>

struct Args {
    double seconds = 0, cpu_ms = 1.5, jitter_ms = 2.0, spike_ms = 2.5;
    int spike_every = 61, gpu_iters = 200, vsync = 0, windowed = 0;
    uint32_t seed = 1234;
    const wchar_t* log = nullptr;
};

static Args A;
static bool g_quit = false;

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_KEYDOWN && w == VK_ESCAPE) { g_quit = true; return 0; }
    if (m == WM_CLOSE || m == WM_DESTROY) { g_quit = true; return 0; }
    return DefWindowProcW(h, m, w, l);
}

static inline int64_t qpc() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }

static uint32_t rng_state;
static inline double rnd01() {  // xorshift32
    rng_state ^= rng_state << 13; rng_state ^= rng_state >> 17; rng_state ^= rng_state << 5;
    return (rng_state & 0xFFFFFF) / (double)0x1000000;
}

static const char* kShader = R"(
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
    // moving bar: judder is visible as uneven steps
    if (abs(i.uv.x - bar_x) < 0.012) c = float3(0.95, 0.95, 0.95);
    // checker strip for motion clarity
    if (i.uv.y > 0.8 && frac((i.uv.x - bar_x) * 20.0) < 0.5) c = float3(0.6, 0.6, 0.65);
    return float4(c, 1);
}
)";

static void parse_args() {
    int argc; wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; i++) {
        auto nx = [&]() { return i + 1 < argc ? argv[++i] : (wchar_t*)L"0"; };
        if (!wcscmp(argv[i], L"--seconds")) A.seconds = _wtof(nx());
        else if (!wcscmp(argv[i], L"--cpu-ms")) A.cpu_ms = _wtof(nx());
        else if (!wcscmp(argv[i], L"--jitter-ms")) A.jitter_ms = _wtof(nx());
        else if (!wcscmp(argv[i], L"--spike-ms")) A.spike_ms = _wtof(nx());
        else if (!wcscmp(argv[i], L"--spike-every")) A.spike_every = _wtoi(nx());
        else if (!wcscmp(argv[i], L"--gpu-iters")) A.gpu_iters = _wtoi(nx());
        else if (!wcscmp(argv[i], L"--seed")) A.seed = (uint32_t)_wtoi(nx());
        else if (!wcscmp(argv[i], L"--vsync")) A.vsync = 1;
        else if (!wcscmp(argv[i], L"--windowed")) A.windowed = 1;
        else if (!wcscmp(argv[i], L"--log")) A.log = nx();
    }
}

struct Rec { int64_t sim, call, ret; float work_us; };

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    parse_args();
    rng_state = A.seed ? A.seed : 1;
    SetProcessDPIAware();

    int W = A.windowed ? 1280 : GetSystemMetrics(SM_CXSCREEN);
    int H = A.windowed ? 720 : GetSystemMetrics(SM_CYSCREEN);
    WNDCLASSEXW wc = {sizeof(wc)};
    wc.lpfnWndProc = WndProc; wc.hInstance = inst; wc.lpszClassName = L"paceprobe";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);
    DWORD style = A.windowed ? WS_OVERLAPPEDWINDOW : WS_POPUP;
    RECT r = {0, 0, W, H}; AdjustWindowRect(&r, style, FALSE);
    HWND hwnd = CreateWindowExW(A.windowed ? 0 : WS_EX_TOPMOST, wc.lpszClassName, L"paceprobe",
                                style | WS_VISIBLE, 0, 0, r.right - r.left, r.bottom - r.top,
                                nullptr, nullptr, inst, nullptr);

    SetForegroundWindow(hwnd);
    ShowCursor(FALSE);
    ID3D11Device* dev; ID3D11DeviceContext* ctx; D3D_FEATURE_LEVEL fl;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                 D3D11_SDK_VERSION, &dev, &fl, &ctx))) return 1;
    IDXGIDevice* xd; dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&xd);
    IDXGIAdapter* ad; xd->GetAdapter(&ad);
    IDXGIFactory2* fac; ad->GetParent(__uuidof(IDXGIFactory2), (void**)&fac);
    BOOL tearing = FALSE;
    IDXGIFactory5* f5 = nullptr;
    if (SUCCEEDED(fac->QueryInterface(__uuidof(IDXGIFactory5), (void**)&f5))) {
        f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing));
        f5->Release();
    }
    DXGI_SWAP_CHAIN_DESC1 d = {};
    d.Width = W; d.Height = H; d.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; d.BufferCount = 2;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    d.Flags = tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    IDXGISwapChain1* sc;
    if (FAILED(fac->CreateSwapChainForHwnd(dev, hwnd, &d, nullptr, nullptr, &sc))) return 2;
    fac->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);

    ID3D11Texture2D* bb; sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb);
    ID3D11RenderTargetView* rtv; dev->CreateRenderTargetView(bb, nullptr, &rtv); bb->Release();

    typedef HRESULT(WINAPI * PFN_Compile)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*,
                                          LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
    HMODULE dc = LoadLibraryW(L"d3dcompiler_47.dll");
    PFN_Compile compile = dc ? (PFN_Compile)GetProcAddress(dc, "D3DCompile") : nullptr;
    if (!compile) { MessageBoxW(hwnd, L"d3dcompiler_47.dll missing", L"paceprobe", 0); return 3; }
    ID3DBlob *vsb, *psb, *err;
    compile(kShader, strlen(kShader), "p", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vsb, &err);
    compile(kShader, strlen(kShader), "p", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &psb, &err);
    ID3D11VertexShader* vs; ID3D11PixelShader* ps;
    dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs);
    dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps);
    struct CB { float bar_x, t; int iters; float aspect; } cb = {0, 0, A.gpu_iters, (float)W / H};
    D3D11_BUFFER_DESC bd = {sizeof(CB), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER};
    ID3D11Buffer* cbuf; dev->CreateBuffer(&bd, nullptr, &cbuf);
    D3D11_VIEWPORT vp = {0, 0, (float)W, (float)H, 0, 1};

    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    const double freq = (double)fq.QuadPart;
    std::vector<Rec> log; log.reserve(200000);
    const int64_t t0 = qpc();
    uint64_t frame = 0;
    UINT pflags = (tearing && !A.vsync) ? DXGI_PRESENT_ALLOW_TEARING : 0;

    while (!g_quit) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        // ---- frame start: the time a game would sample for animation/input
        int64_t sim = qpc();
        double secs = (sim - t0) / freq;
        if (A.seconds > 0 && secs >= A.seconds) break;

        // ---- deterministic CPU work: base + uniform jitter + periodic spike
        double work_ms = A.cpu_ms + A.jitter_ms * rnd01();
        if (A.spike_every > 0 && frame % A.spike_every == (uint64_t)A.spike_every - 1) work_ms += A.spike_ms;
        int64_t until = sim + (int64_t)(work_ms * 1e-3 * freq);
        while (qpc() < until) _mm_pause();

        // ---- GPU work + moving bar (one screen width per 2 seconds, driven by sim time)
        cb.t = (float)secs;
        cb.bar_x = (float)fmod(secs * 0.5, 1.0);
        ctx->UpdateSubresource(cbuf, 0, nullptr, &cb, 0, 0);
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ctx->RSSetViewports(1, &vp);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vs, nullptr, 0);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, &cbuf);
        ctx->Draw(3, 0);

        int64_t call = qpc();
        sc->Present(A.vsync ? 1 : 0, pflags);
        int64_t ret = qpc();
        if (A.log) log.push_back({sim, call, ret, (float)(work_ms * 1000.0)});
        frame++;
    }

    if (A.log) {
        FILE* f = _wfopen(A.log, L"w");
        if (f) {
            fprintf(f, "# paceprobe qpc_freq=%.0f seed=%u cpu_ms=%.3f jitter_ms=%.3f spike_ms=%.3f spike_every=%d gpu_iters=%d tearing=%d vsync=%d width=%d height=%d\n",
                    freq, A.seed, A.cpu_ms, A.jitter_ms, A.spike_ms, A.spike_every, A.gpu_iters, (int)tearing, A.vsync, W, H);
            fprintf(f, "frame,sim_qpc,call_qpc,ret_qpc,work_us\n");
            for (size_t i = 0; i < log.size(); i++)
                fprintf(f, "%zu,%lld,%lld,%lld,%.1f\n", i, (long long)log[i].sim, (long long)log[i].call,
                        (long long)log[i].ret, log[i].work_us);
            fclose(f);
        }
    }
    return 0;
}
