// cadence-classic.exe - the original (v1) desktop app. Win32 + Direct3D 11 + Dear ImGui.
// Renders only while something changes: it blocks in MsgWaitForMultipleObjects when idle,
// redraws at ~30 Hz while a game is attached (live graph), and stops rendering when minimized.
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <memory>
#include "app.h"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace {

ID3D11Device* g_dev = nullptr;
ID3D11DeviceContext* g_ctx = nullptr;
IDXGISwapChain1* g_sc = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
std::unique_ptr<cadence::app::App> g_app;
UINT g_resize_w = 0, g_resize_h = 0;
bool g_minimized = false;

void create_rtv() {
    ID3D11Texture2D* bb = nullptr;
    g_sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb));
    if (bb) { g_dev->CreateRenderTargetView(bb, nullptr, &g_rtv); bb->Release(); }
}

bool create_device(HWND hwnd) {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &g_dev, nullptr, &g_ctx)) &&
        FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &g_dev, nullptr, &g_ctx)))
        return false;
    IDXGIDevice* xd = nullptr;
    IDXGIAdapter* ad = nullptr;
    IDXGIFactory2* fac = nullptr;
    g_dev->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&xd));
    xd->GetAdapter(&ad);
    ad->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(&fac));
    DXGI_SWAP_CHAIN_DESC1 d = {};
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = 2;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    HRESULT hr = fac->CreateSwapChainForHwnd(g_dev, hwnd, &d, nullptr, nullptr, &g_sc);
    fac->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    fac->Release();
    ad->Release();
    xd->Release();
    if (FAILED(hr)) return false;
    create_rtv();
    return true;
}

void apply_style(float scale) {
    ImGuiStyle& s = ImGui::GetStyle();
    ImGui::StyleColorsDark(&s);
    s.WindowRounding = 0;
    s.ChildRounding = 6;
    s.FrameRounding = 4;
    s.GrabRounding = 4;
    s.PopupRounding = 6;
    s.FramePadding = ImVec2(8, 4);
    s.ItemSpacing = ImVec2(8, 6);
    s.WindowPadding = ImVec2(14, 12);
    ImVec4* c = s.Colors;
    const ImVec4 bg(0.075f, 0.08f, 0.09f, 1), panel(0.10f, 0.105f, 0.12f, 1), accent(0.30f, 0.52f, 0.86f, 1);
    c[ImGuiCol_WindowBg] = bg;
    c[ImGuiCol_ChildBg] = panel;
    c[ImGuiCol_PopupBg] = ImVec4(0.12f, 0.125f, 0.14f, 1);
    c[ImGuiCol_Border] = ImVec4(0.2f, 0.21f, 0.24f, 1);
    c[ImGuiCol_FrameBg] = ImVec4(0.15f, 0.16f, 0.18f, 1);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.19f, 0.2f, 0.23f, 1);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.22f, 0.24f, 0.28f, 1);
    c[ImGuiCol_Button] = ImVec4(0.18f, 0.2f, 0.24f, 1);
    c[ImGuiCol_ButtonHovered] = ImVec4(accent.x, accent.y, accent.z, 0.75f);
    c[ImGuiCol_ButtonActive] = accent;
    c[ImGuiCol_Header] = ImVec4(accent.x, accent.y, accent.z, 0.35f);
    c[ImGuiCol_HeaderHovered] = ImVec4(accent.x, accent.y, accent.z, 0.55f);
    c[ImGuiCol_HeaderActive] = ImVec4(accent.x, accent.y, accent.z, 0.75f);
    c[ImGuiCol_CheckMark] = accent;
    c[ImGuiCol_SliderGrab] = accent;
    c[ImGuiCol_SliderGrabActive] = ImVec4(0.4f, 0.62f, 0.95f, 1);
    c[ImGuiCol_Separator] = ImVec4(0.22f, 0.23f, 0.26f, 1);
    c[ImGuiCol_TableHeaderBg] = ImVec4(0.14f, 0.15f, 0.17f, 1);
    s.ScaleAllSizes(scale);
}

LRESULT WINAPI WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (ImGui_ImplWin32_WndProcHandler(h, m, w, l)) return 1;
    switch (m) {
        case WM_SIZE:
            g_minimized = w == SIZE_MINIMIZED;
            if (!g_minimized) { g_resize_w = LOWORD(l); g_resize_h = HIWORD(l); }
            return 0;
        case WM_GETMINMAXINFO: {
            auto* mm = reinterpret_cast<MINMAXINFO*>(l);
            mm->ptMinTrackSize = {960, 640};
            return 0;
        }
        case WM_DISPLAYCHANGE:
            if (g_app) g_app->on_display_change();
            return 0;
        case WM_POWERBROADCAST:
            if (w == PBT_APMRESUMEAUTOMATIC && g_app) g_app->on_display_change();
            return TRUE;
        case cadence::app::WM_CADENCE_WATCH:
            if (g_app) g_app->on_watch_event();
            return 0;
        case WM_SYSCOMMAND:
            if ((w & 0xfff0) == SC_KEYMENU) return 0;
            break;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    // Single instance per user session: two GUIs would fight over the same games.
    HANDLE mtx = CreateMutexW(nullptr, TRUE, L"Local\\Cadence.App");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND other = FindWindowW(L"CadenceApp", nullptr)) { ShowWindow(other, SW_RESTORE); SetForegroundWindow(other); }
        return 0;
    }
    ImGui_ImplWin32_EnableDpiAwareness();
    WNDCLASSEXW wc = {sizeof(wc), CS_CLASSDC, WndProc, 0, 0, inst, LoadIconW(inst, MAKEINTRESOURCEW(1)), LoadCursorW(nullptr, IDC_ARROW),
                      nullptr, nullptr, L"CadenceApp", nullptr};
    RegisterClassExW(&wc);
    POINT pt = {0, 0};
    float scale = ImGui_ImplWin32_GetDpiScaleForMonitor(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY));
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Cadence Classic", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                                static_cast<int>(1180 * scale), static_cast<int>(900 * scale), nullptr, nullptr, inst, nullptr);
    if (!create_device(hwnd)) {
        MessageBoxW(hwnd, L"Direct3D 11 is not available.", L"Cadence", MB_ICONERROR);
        return 1;
    }
    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;  // layout is fixed; nothing to persist
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    wchar_t windir[MAX_PATH];
    GetWindowsDirectoryW(windir, MAX_PATH);
    std::string font = cadence::win::to_utf8(std::wstring(windir) + L"\\Fonts\\segoeui.ttf");
    if (GetFileAttributesA(font.c_str()) != INVALID_FILE_ATTRIBUTES) io.Fonts->AddFontFromFileTTF(font.c_str(), 16.0f * scale);
    else io.FontGlobalScale = scale;
    apply_style(scale);
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_dev, g_ctx);

    g_app = std::make_unique<cadence::app::App>(hwnd);

    bool running = true;
    while (running) {
        // Idle: sleep until input arrives (or 500 ms for toasts). Attached: ~30 Hz redraw.
        DWORD timeout = g_minimized ? INFINITE : (g_app->wants_animation() ? 33 : 500);
        MsgWaitForMultipleObjects(0, nullptr, FALSE, timeout, QS_ALLINPUT);
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) running = false;
        }
        if (!running) break;
        if (g_minimized) continue;
        if (g_resize_w) {
            if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
            g_sc->ResizeBuffers(0, g_resize_w, g_resize_h, DXGI_FORMAT_UNKNOWN, 0);
            g_resize_w = g_resize_h = 0;
            create_rtv();
        }
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        g_app->draw();
        ImGui::Render();
        const float clear[4] = {0.075f, 0.08f, 0.09f, 1};
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_ctx->ClearRenderTargetView(g_rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_sc->Present(1, 0);
    }
    g_app.reset();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    if (g_rtv) g_rtv->Release();
    if (g_sc) g_sc->Release();
    if (g_ctx) g_ctx->Release();
    if (g_dev) g_dev->Release();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, inst);
    if (mtx) CloseHandle(mtx);
    return 0;
}
