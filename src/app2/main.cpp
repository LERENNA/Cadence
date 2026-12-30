// cadence2.exe - Cadence 2: framepacer-style minimal UI on the Cadence engine.
// Win32 + Direct3D 11 + Dear ImGui, dark title bar, system tray.
#include <windows.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi1_2.h>
#include <shellapi.h>
#include <memory>
#include <string>
#include <vector>
#include "app2.h"
#include "diag.h"
#include "imgui.h"
#include "win/storage.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "widgets.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "version.lib")

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace {

constexpr UINT WM_TRAY = WM_APP + 2;
constexpr UINT ID_TRAY_SHOW = 1, ID_TRAY_EXIT = 2;
// Sent by a second launch to the running instance: "show your window" (same path as the tray).
const UINT WM_SHOW_INSTANCE = RegisterWindowMessageW(L"Cadence2.ShowInstance");

ID3D11Device* g_dev = nullptr;
ID3D11DeviceContext* g_ctx = nullptr;
IDXGISwapChain1* g_sc = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
std::unique_ptr<cadence::app2::App2> g_app;
UINT g_resize_w = 0, g_resize_h = 0;
bool g_hidden = false, g_quitting = false, g_warp = false;
float g_scale = 1.0f;
NOTIFYICONDATAW g_nid = {};

void create_rtv() {
    ID3D11Texture2D* bb = nullptr;
    g_sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb));
    if (bb) { g_dev->CreateRenderTargetView(bb, nullptr, &g_rtv); bb->Release(); }
}

bool create_device(HWND hwnd) {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &g_dev, nullptr, &g_ctx))) {
        g_warp = true;
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &g_dev, nullptr, &g_ctx)))
            return false;
    }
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

void dark_title_bar(HWND hwnd) {
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof dark);
    COLORREF cap = RGB(32, 32, 32), border = RGB(48, 48, 48);
    DwmSetWindowAttribute(hwnd, 35 /*DWMWA_CAPTION_COLOR*/, &cap, sizeof cap);  // Windows 11; ignored on 10
    DwmSetWindowAttribute(hwnd, 34 /*DWMWA_BORDER_COLOR*/, &border, sizeof border);
    int corner = 2;  // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/, &corner, sizeof corner);
}

std::wstring exe_path(HMODULE m) {
    wchar_t b[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(m, b, static_cast<DWORD>(std::size(b)));
    return std::wstring(b, n);
}

std::wstring exe_path_of(DWORD pid) {
    std::wstring r;
    if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t b[MAX_PATH * 2];
        DWORD n = static_cast<DWORD>(std::size(b));
        if (QueryFullProcessImageNameW(h, 0, b, &n)) r.assign(b, n);
        CloseHandle(h);
    }
    return r;
}

std::wstring file_version(const std::wstring& path) {
    DWORD dummy = 0, sz = GetFileVersionInfoSizeW(path.c_str(), &dummy);
    if (!sz) return L"?";
    std::vector<BYTE> buf(sz);
    VS_FIXEDFILEINFO* fi = nullptr;
    UINT len = 0;
    if (!GetFileVersionInfoW(path.c_str(), 0, sz, buf.data()) || !VerQueryValueW(buf.data(), L"\\", reinterpret_cast<void**>(&fi), &len) || !fi)
        return L"?";
    return std::to_wstring(HIWORD(fi->dwFileVersionMS)) + L"." + std::to_wstring(LOWORD(fi->dwFileVersionMS)) + L"." +
           std::to_wstring(HIWORD(fi->dwFileVersionLS));
}

void show_window(HWND hwnd) {
    ShowWindow(hwnd, SW_SHOW);
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    SetForegroundWindow(hwnd);
    g_hidden = false;
}

void tray_add(HWND hwnd, HINSTANCE inst) {
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = hwnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAY;
    g_nid.hIcon = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                                GetSystemMetrics(SM_CYSMICON), 0));
    wcscpy_s(g_nid.szTip, L"Cadence 2 - frame pacing");
    Shell_NotifyIconW(NIM_ADD, &g_nid);
}

LRESULT WINAPI WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    static UINT taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    if (m == taskbar_created) { Shell_NotifyIconW(NIM_ADD, &g_nid); return 0; }  // Explorer restarted
    if (m == WM_SHOW_INSTANCE) { cadence::diag::log("show requested by a second launch"); show_window(h); return 0; }
    cadence::diag::on_message(m, w, l);
    if (ImGui_ImplWin32_WndProcHandler(h, m, w, l)) return 1;
    switch (m) {
        case WM_SIZE:
            if (w != SIZE_MINIMIZED) { g_resize_w = LOWORD(l); g_resize_h = HIWORD(l); }
            return 0;
        case WM_SHOWWINDOW:
            g_hidden = (w == FALSE);  // however the window gets shown, rendering resumes
            break;
        case WM_GETMINMAXINFO: {
            auto* mm = reinterpret_cast<MINMAXINFO*>(l);
            mm->ptMinTrackSize = {static_cast<LONG>(470 * g_scale), static_cast<LONG>(420 * g_scale)};
            return 0;
        }
        case WM_DPICHANGED: {
            cadence::diag::log("WM_DPICHANGED: dpi %u", LOWORD(w));
            auto* r = reinterpret_cast<RECT*>(l);
            SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_DISPLAYCHANGE:
            if (g_app) g_app->on_display_change();
            return 0;
        case WM_POWERBROADCAST:
            if (w == PBT_APMRESUMEAUTOMATIC && g_app) g_app->on_display_change();
            return TRUE;
        case cadence::app2::WM_CADENCE2_WATCH:
            if (g_app) g_app->on_watch_event();
            return 0;
        case WM_TRAY:
            if (LOWORD(l) == WM_LBUTTONUP || LOWORD(l) == WM_LBUTTONDBLCLK) show_window(h);
            else if (LOWORD(l) == WM_RBUTTONUP || LOWORD(l) == WM_CONTEXTMENU) {
                HMENU menu = CreatePopupMenu();
                AppendMenuW(menu, MF_STRING, ID_TRAY_SHOW, L"Show Cadence 2");
                AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                AppendMenuW(menu, MF_STRING, ID_TRAY_EXIT, L"Exit");
                POINT pt;
                GetCursorPos(&pt);
                SetForegroundWindow(h);
                UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, h, nullptr);
                DestroyMenu(menu);
                if (cmd == ID_TRAY_SHOW) show_window(h);
                if (cmd == ID_TRAY_EXIT) { g_quitting = true; DestroyWindow(h); }
            }
            return 0;
        case WM_CLOSE:
            if (!g_quitting && g_app && g_app->settings().close_to_tray) {
                cadence::diag::log("closed to tray");
                ShowWindow(h, SW_HIDE);  // keep auto-attach running; tray icon brings it back
                g_hidden = true;
                return 0;
            }
            DestroyWindow(h);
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

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmdline, int show) {
    const bool start_in_tray = cmdline && wcsstr(cmdline, L"--tray");
    // --dev-instance: a developer/test copy that runs alongside the user's own Cadence 2 without
    // touching it - own single-instance lock, window class, settings, profiles file and log.
    const bool dev = cmdline && wcsstr(cmdline, L"--dev-instance");
    const wchar_t* mutex_name = dev ? L"Local\\Cadence2.App.dev" : L"Local\\Cadence2.App";
    const wchar_t* class_name = dev ? L"Cadence2AppDev" : L"Cadence2App";
    if (dev) cadence::win::set_profiles_path_override(cadence::win::app_data_dir() + L"\\profiles-dev.ini");
    // Single instance (separate from Cadence v1, so both can be compared).
    HANDLE mtx = CreateMutexW(nullptr, TRUE, mutex_name);
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = FindWindowW(class_name, nullptr);
        DWORD other_pid = 0;
        if (other) GetWindowThreadProcessId(other, &other_pid);
        const std::wstring mine = exe_path(nullptr), theirs = other_pid ? exe_path_of(other_pid) : L"";
        const std::wstring my_ver = file_version(mine), their_ver = theirs.empty() ? L"?" : file_version(theirs);
        const bool same = !theirs.empty() && _wcsicmp(mine.c_str(), theirs.c_str()) == 0 && my_ver == their_ver;
        if (same || !other_pid) {
            // Same app: ask it to show itself (it may be hidden in the tray). Showing its window
            // from here would bypass its own state and leave it not rendering.
            if (other) { AllowSetForegroundWindow(ASFW_ANY); PostMessageW(other, WM_SHOW_INSTANCE, 0, 0); }
            return 0;
        }
        // A different Cadence 2 (older version / other folder) is running, often hidden in the
        // tray. Without this, launching the new version would silently just poke the old one.
        std::wstring text = L"Cadence 2 " + their_ver + L" is already running (possibly in the system tray):\n" + theirs +
                            L"\n\nClose it and start Cadence 2 " + my_ver + L" instead?";
        if (MessageBoxW(nullptr, text.c_str(), L"Cadence 2", MB_YESNO | MB_ICONQUESTION | MB_SETFOREGROUND) != IDYES) return 0;
        if (HANDLE hp = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, other_pid)) {
            TerminateProcess(hp, 0);
            WaitForSingleObject(hp, 5000);
            CloseHandle(hp);
        }
        CloseHandle(mtx);
        mtx = CreateMutexW(nullptr, TRUE, mutex_name);
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            MessageBoxW(nullptr, L"The other Cadence 2 could not be closed. Exit it from its tray icon and try again.", L"Cadence 2",
                        MB_ICONWARNING);
            return 0;
        }
    }
    // Only the instance that keeps running owns (and rewrites) the log.
    cadence::diag::open(cadence::win::app_data_dir() + (dev ? L"\\cadence2-dev.log" : L"\\cadence2.log"));
    ImGui_ImplWin32_EnableDpiAwareness();
    WNDCLASSEXW wc = {sizeof(wc), CS_CLASSDC, WndProc, 0, 0, inst, LoadIconW(inst, MAKEINTRESOURCEW(1)), LoadCursorW(nullptr, IDC_ARROW),
                      nullptr, nullptr, class_name, nullptr};
    wc.hIconSm = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    RegisterClassExW(&wc);
    POINT pt = {0, 0};
    g_scale = ImGui_ImplWin32_GetDpiScaleForMonitor(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY));
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, dev ? L"Cadence 2 (dev)" : L"Cadence 2", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                                static_cast<int>(560 * g_scale), static_cast<int>(520 * g_scale), nullptr, nullptr, inst, nullptr);
    dark_title_bar(hwnd);
    if (!create_device(hwnd)) {
        MessageBoxW(hwnd, L"Direct3D 11 is not available.", L"Cadence 2", MB_ICONERROR);
        return 1;
    }
    tray_add(hwnd, inst);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    cadence::ui::apply_theme(g_scale);
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_dev, g_ctx);

    g_app = std::make_unique<cadence::app2::App2>(hwnd, dev);
    if (g_app->settings().always_on_top) g_app->set_always_on_top(true);
    if (start_in_tray) g_hidden = true;
    else { ShowWindow(hwnd, show); UpdateWindow(hwnd); }
    cadence::diag::log("started%s%s, nCmdShow %d", start_in_tray ? " in tray" : "", dev ? " (dev instance)" : "", show);
    cadence::diag::startup(hwnd, g_scale, g_dev, g_warp);
    cadence::diag::start_watchdog();

    bool running = true;
    while (running) {
        // Hidden in the tray: only wake for messages (auto-attach runs on its own thread).
        DWORD timeout = g_hidden ? INFINITE : (g_app->wants_animation() ? 33 : 500);
        cadence::diag::idle_begin();
        MsgWaitForMultipleObjects(0, nullptr, FALSE, timeout, QS_ALLINPUT);
        cadence::diag::idle_end();
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) running = false;
        }
        if (!running) break;
        g_hidden = !IsWindowVisible(hwnd);  // source of truth: the window itself
        if (g_hidden || IsIconic(hwnd)) { cadence::diag::tick(hwnd, g_hidden, false); continue; }
        cadence::diag::tick(hwnd, g_hidden, true);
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
        const float clear[4] = {32 / 255.0f, 32 / 255.0f, 32 / 255.0f, 1};
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_ctx->ClearRenderTargetView(g_rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_sc->Present(1, 0);
    }
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
    g_app.reset();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    if (g_rtv) g_rtv->Release();
    if (g_sc) g_sc->Release();
    if (g_ctx) g_ctx->Release();
    if (g_dev) g_dev->Release();
    UnregisterClassW(wc.lpszClassName, inst);
    if (mtx) CloseHandle(mtx);
    return 0;
}
