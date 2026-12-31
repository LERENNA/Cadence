// cadence.exe - the main Cadence app (Cadence Classic, v1, is src/app).
// Win32 + Direct3D 11 + Dear ImGui, client-drawn title strip, system tray.
#include <windows.h>
#include <windowsx.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <dxgi1_2.h>
#include <shellapi.h>
#include <algorithm>
#include <memory>
#include <string>
#include <vector>
#include "app2.h"
#include "diag.h"
#include "glass.h"
#include "imgui.h"
#include "win/storage.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "widgets.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "dcomp.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "version.lib")

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace {

constexpr UINT WM_TRAY = WM_APP + 2;
constexpr UINT ID_TRAY_SHOW = 1, ID_TRAY_EXIT = 2;
// The window class, mutex and messages keep their Cadence 2 names so this version and any older
// 2.x copy recognise each other: two running copies would both attach to the same games.
// Sent by a second launch to the running instance: "show your window" (same path as the tray).
const UINT WM_SHOW_INSTANCE = RegisterWindowMessageW(L"Cadence2.ShowInstance");
// Developer instance only: synthetic input for UI tests (never touches the real mouse).
const UINT WM_DEV_INPUT = RegisterWindowMessageW(L"Cadence.DevInput");
constexpr UINT_PTR kSizeTimer = 1;
constexpr int kOverlayKey = 1;  // Ctrl+Alt+O

ID3D11Device* g_dev = nullptr;
ID3D11DeviceContext* g_ctx = nullptr;
IDXGISwapChain1* g_sc = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
IDCompositionDevice* g_dcomp = nullptr;  // composition swap chain: per-pixel alpha for the glass window
IDCompositionTarget* g_dtarget = nullptr;
IDCompositionVisual* g_dvisual = nullptr;
bool g_backdrop = false;                 // Windows draws the blurred desktop behind the window
int g_theme = -1;                        // what is applied: bit 0 dark, bit 1 translucent
std::unique_ptr<cadence::app2::App2> g_app;
UINT g_resize_w = 0, g_resize_h = 0;
bool g_hidden = false, g_quitting = false, g_warp = false;
bool g_lost = false;  // the graphics device is gone (driver update or crash): make a new one
float g_scale = 1.0f;
HWND g_hwnd = nullptr;
float g_new_scale = 0;  // set by WM_DPICHANGED, applied between frames
bool g_dev_instance = false, g_in_frame = false;
NOTIFYICONDATAW g_nid = {};

void create_rtv() {
    ID3D11Texture2D* bb = nullptr;
    g_sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb));
    if (bb) { g_dev->CreateRenderTargetView(bb, nullptr, &g_rtv); bb->Release(); }
}

void destroy_device() {
    if (g_ctx) g_ctx->ClearState();
    auto drop = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
    drop(g_rtv);
    drop(g_dvisual);
    drop(g_dtarget);
    drop(g_dcomp);
    drop(g_sc);
    if (g_ctx) g_ctx->Flush();
    drop(g_ctx);
    drop(g_dev);
}

bool create_device(HWND hwnd, bool allow_software = true) {
    g_warp = false;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2, D3D11_SDK_VERSION, &g_dev, nullptr, &g_ctx))) {
        if (!allow_software) return false;
        g_warp = true;
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2, D3D11_SDK_VERSION, &g_dev, nullptr, &g_ctx)))
            return false;
    }
    IDXGIDevice* xd = nullptr;
    IDXGIAdapter* ad = nullptr;
    IDXGIFactory2* fac = nullptr;
    g_dev->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&xd));
    xd->GetAdapter(&ad);
    ad->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(&fac));
    DXGI_SWAP_CHAIN_DESC1 d = {};
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    RECT rc = {};
    GetClientRect(hwnd, &rc);
    d.Width = static_cast<UINT>(std::max<LONG>(1, rc.right));
    d.Height = static_cast<UINT>(std::max<LONG>(1, rc.bottom));
    d.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = 2;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    HRESULT hr = fac->CreateSwapChainForComposition(g_dev, &d, nullptr, &g_sc);
    if (SUCCEEDED(hr)) hr = DCompositionCreateDevice(xd, __uuidof(IDCompositionDevice), reinterpret_cast<void**>(&g_dcomp));
    if (SUCCEEDED(hr)) hr = g_dcomp->CreateTargetForHwnd(hwnd, TRUE, &g_dtarget);
    if (SUCCEEDED(hr)) hr = g_dcomp->CreateVisual(&g_dvisual);
    if (SUCCEEDED(hr)) hr = g_dvisual->SetContent(g_sc);
    if (SUCCEEDED(hr)) hr = g_dtarget->SetRoot(g_dvisual);
    if (SUCCEEDED(hr)) hr = g_dcomp->Commit();
    fac->Release();
    ad->Release();
    xd->Release();
    if (FAILED(hr)) return false;
    create_rtv();
    return true;
}

// After a driver update or crash nothing made with the old device works any more. Returns false while Windows has no
// device to offer yet (the driver is still being installed): call again later.
bool recover_device() {
    static bool down = false, software = false;
    static ULONGLONG since = 0;
    if (!down) {
        software = g_warp;
        since = GetTickCount64();
        cadence::diag::log("graphics device lost (0x%08lX), making a new one", g_dev ? static_cast<unsigned long>(g_dev->GetDeviceRemovedReason()) : 0ul);
        cadence::overlay::set_device(nullptr, nullptr);
        cadence::glass::shutdown();
        ImGui_ImplDX11_Shutdown();
        destroy_device();
        down = true;
    }
    // A driver being replaced is back within seconds; drawing in software until the next start would be a poor deal.
    if (!create_device(g_hwnd, software || GetTickCount64() - since > 60000)) { destroy_device(); return false; }
    g_resize_w = g_resize_h = 0;
    ImGui_ImplDX11_Init(g_dev, g_ctx);
    cadence::glass::init(g_dev, g_ctx);
    cadence::overlay::set_device(g_dev, g_ctx);
    down = g_lost = false;
    cadence::diag::log("graphics device ready again%s", g_warp ? " (software)" : "");
    return true;
}

// Sizes the window for its monitor: never larger than the screen, never partly outside it.
void fit_window(HWND hwnd, SIZE unscaled) {
    RECT r;
    GetWindowRect(hwnd, &r);
    MONITORINFO mi = {sizeof mi};
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) return;
    const RECT& a = mi.rcWork;
    const LONG w = std::min<LONG>(static_cast<LONG>(unscaled.cx * g_scale), a.right - a.left), h = std::min<LONG>(static_cast<LONG>(unscaled.cy * g_scale), a.bottom - a.top);
    SetWindowPos(hwnd, nullptr, std::clamp(r.left, a.left, a.right - w), std::clamp(r.top, a.top, a.bottom - h), w, h, SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE);
}

void style_frame(HWND hwnd) {
    int corner = 2;  // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/, &corner, sizeof corner);
    // The whole client area is "frame": keeps the system shadow and lets the backdrop show through.
    MARGINS m = {-1, -1, -1, -1};
    DwmExtendFrameIntoClientArea(hwnd, &m);
    int acrylic = 3;  // DWMSBT_TRANSIENTWINDOW, Windows 11 22H2 and later
    g_backdrop = SUCCEEDED(DwmSetWindowAttribute(hwnd, 38 /*DWMWA_SYSTEMBACKDROP_TYPE*/, &acrylic, sizeof acrylic));
}

bool personalize(const wchar_t* name, bool fallback) {
    DWORD v = 0, n = sizeof v;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", name, RRF_RT_REG_DWORD, nullptr, &v, &n) != ERROR_SUCCESS) return fallback;
    return v != 0;
}

// Applies light/dark (own setting or Windows') and translucency (Windows' transparency effects).
void update_theme(HWND hwnd, bool force = false) {
    static ULONGLONG checked = 0;
    static bool sys_light = false, transparency = true;
    if (force || GetTickCount64() - checked > 1000) {
        sys_light = personalize(L"AppsUseLightTheme", false);
        transparency = personalize(L"EnableTransparency", true);
        checked = GetTickCount64();
    }
    const int pick = g_app ? g_app->settings().theme : 0;
    const bool dark = pick == 0 ? !sys_light : pick == 2, translucent = g_backdrop && transparency;
    const int want = (dark ? 1 : 0) | (translucent ? 2 : 0);
    if (want == g_theme && !force) return;
    g_theme = want;
    BOOL d = dark;
    DwmSetWindowAttribute(hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &d, sizeof d);
    cadence::ui::set_theme(dark, translucent);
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

// Does the process run as administrator? Unknown counts as yes: only an elevated one hides that from us.
bool is_elevated(DWORD pid) {
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid), t = nullptr;
    TOKEN_ELEVATION e = {1};
    DWORD n = 0;
    if (p && OpenProcessToken(p, TOKEN_QUERY, &t)) GetTokenInformation(t, TokenElevation, &e, sizeof e, &n);
    if (t) CloseHandle(t);
    if (p) CloseHandle(p);
    return e.TokenIsElevated != 0;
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
    wcscpy_s(g_nid.szTip, L"Cadence");
    Shell_NotifyIconW(NIM_ADD, &g_nid);
}

int frame_px(HWND h, int metric) { return GetSystemMetricsForDpi(metric, GetDpiForWindow(h)) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, GetDpiForWindow(h)); }

void render_frame() {
    if (g_in_frame || g_lost || !g_app || !g_sc) return;
    g_in_frame = true;
    if (cadence::ui::fonts_stale() && g_new_scale <= 0) g_new_scale = g_scale;
    if (g_new_scale > 0) {  // moved to a monitor with another DPI: rebuild fonts at the new size
        g_scale = g_new_scale;
        g_new_scale = 0;
        cadence::ui::apply_theme(g_scale);
        g_theme = -1;
        ImGui_ImplDX11_InvalidateDeviceObjects();
    }
    if (g_resize_w) {
        if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
        g_sc->ResizeBuffers(0, g_resize_w, g_resize_h, DXGI_FORMAT_UNKNOWN, 0);
        g_resize_w = g_resize_h = 0;
        create_rtv();
    }
    if (!g_rtv) create_rtv();
    if (!g_rtv) { g_lost = true; g_in_frame = false; return; }
    update_theme(g_hwnd);
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    g_app->draw();
    ImGui::Render();
    const float clear[4] = {0, 0, 0, 0};
    g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
    g_ctx->ClearRenderTargetView(g_rtv, clear);
    cadence::glass::begin_frame(g_rtv);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    const HRESULT hr = g_sc->Present(1, 0);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || hr == DXGI_ERROR_DEVICE_HUNG) g_lost = true;
    g_in_frame = false;
}

void dev_input(WPARAM kind, LPARAM l) {
    ImGuiIO& io = ImGui::GetIO();
    const float x = static_cast<float>(GET_X_LPARAM(l)), y = static_cast<float>(GET_Y_LPARAM(l));
    switch (kind) {
        case 0: io.AddMousePosEvent(x, y); break;
        case 1: io.AddMousePosEvent(x, y); io.AddMouseButtonEvent(0, true); io.AddMouseButtonEvent(0, false); break;
        case 2: io.AddMouseWheelEvent(0, x); break;
        case 3: io.AddInputCharacter(static_cast<unsigned>(l)); break;
        case 9: g_lost = true; break;  // as if the graphics driver had crashed
        case 4: io.AddKeyEvent(static_cast<ImGuiKey>(l), true); io.AddKeyEvent(static_cast<ImGuiKey>(l), false); break;
    }
}

LRESULT WINAPI WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    static UINT taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    if (m == taskbar_created) { Shell_NotifyIconW(NIM_ADD, &g_nid); return 0; }  // Explorer restarted
    if (m == WM_SHOW_INSTANCE) { cadence::diag::log("show requested by a second launch"); show_window(h); return 0; }
    cadence::diag::on_message(m, w, l);
    if (m == WM_DEV_INPUT && g_dev_instance) { dev_input(w, l); return 0; }
    // Client-drawn frame. Side and bottom borders stay the system's (resizing, snapping, shadow);
    // only the title bar is replaced.
    switch (m) {
        case WM_NCCALCSIZE:
            if (w) {
                auto* r = &reinterpret_cast<NCCALCSIZE_PARAMS*>(l)->rgrc[0];
                const LONG top = r->top;
                DefWindowProcW(h, m, w, l);
                r->top = top + (IsZoomed(h) ? frame_px(h, SM_CYSIZEFRAME) : 0);
                return 0;
            }
            break;
        case WM_NCHITTEST: {
            const LRESULT def = DefWindowProcW(h, m, w, l);
            if (def != HTCLIENT || !g_app) return def;
            POINT p = {GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            ScreenToClient(h, &p);
            const auto hit = g_app->hit_test(p);
            if (!IsZoomed(h) && p.y < frame_px(h, SM_CYSIZEFRAME) / 2 && hit == cadence::app2::App2::Hit::Drag) return HTTOP;
            if (hit == cadence::app2::App2::Hit::Maximize) return HTMAXBUTTON;  // shows the Windows 11 snap menu
            return hit == cadence::app2::App2::Hit::Drag ? HTCAPTION : HTCLIENT;
        }
        case WM_NCLBUTTONDOWN:
            if (g_app) g_app->dismiss_popups();
            if (w == HTMAXBUTTON) return 0;
            break;
        case WM_NCLBUTTONUP:
            if (w == HTMAXBUTTON) { PostMessageW(h, WM_SYSCOMMAND, IsZoomed(h) ? SC_RESTORE : SC_MAXIMIZE, 0); return 0; }
            break;
        case WM_ERASEBKGND:
            return 1;
        case WM_ENTERSIZEMOVE:
            SetTimer(h, kSizeTimer, 16, nullptr);  // the modal move/size loop blocks ours: draw from it
            break;
        case WM_EXITSIZEMOVE:
            KillTimer(h, kSizeTimer);
            break;
        case WM_TIMER:
            if (w == kSizeTimer) { render_frame(); return 0; }
            break;
    }
    if (m == WM_CHAR && w >= 0x180) cadence::ui::need_glyphs(cadence::win::to_utf8(std::wstring(1, static_cast<wchar_t>(w))));
    if (ImGui_ImplWin32_WndProcHandler(h, m, w, l)) return 1;
    switch (m) {
        case WM_SIZE:
            if (w != SIZE_MINIMIZED) {
                g_resize_w = LOWORD(l);
                g_resize_h = HIWORD(l);
                if (g_app) g_app->on_resized();
                if (IsWindowVisible(h)) render_frame();
            } else if (g_app) g_app->flush();
            return 0;
        case WM_ENDSESSION:  // Windows shuts down: the process ends without further notice
            if (w && g_app) g_app->shutting_down();
            return 0;
        case WM_SHOWWINDOW:
            g_hidden = (w == FALSE);  // however the window gets shown, rendering resumes
            break;
        case WM_GETMINMAXINFO: {
            auto* mm = reinterpret_cast<MINMAXINFO*>(l);
            const SIZE min = g_app ? g_app->min_size() : SIZE{716, 396};
            MONITORINFO mi = {sizeof mi};
            GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi);
            mm->ptMinTrackSize = {std::min(static_cast<LONG>(min.cx * g_scale), mi.rcWork.right - mi.rcWork.left),
                                  std::min(static_cast<LONG>(min.cy * g_scale), mi.rcWork.bottom - mi.rcWork.top)};
            return 0;
        }
        case WM_DPICHANGED: {
            cadence::diag::log("WM_DPICHANGED: dpi %u", LOWORD(w));
            g_new_scale = LOWORD(w) / 96.0f;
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
        case cadence::app2::WM_CADENCE2_SHOW:
            show_window(h);
            return 0;
        case WM_HOTKEY:
            if (w == kOverlayKey && g_app) g_app->toggle_overlay();
            return 0;
        case cadence::app2::WM_CADENCE2_WATCH:
            if (g_app) g_app->on_watch_event();
            return 0;
        case WM_TRAY:
            if (LOWORD(l) == WM_LBUTTONUP || LOWORD(l) == WM_LBUTTONDBLCLK) show_window(h);
            else if (LOWORD(l) == WM_RBUTTONUP || LOWORD(l) == WM_CONTEXTMENU) {
                HMENU menu = CreatePopupMenu();
                AppendMenuW(menu, MF_STRING, ID_TRAY_SHOW, L"Show Cadence");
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
                g_app->flush();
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
    // --dev-instance: a developer/test copy that runs alongside the user's own copy without
    // touching it - own single-instance lock, window class, settings, profiles file and log.
    const bool dev = g_dev_instance = cmdline && wcsstr(cmdline, L"--dev-instance");
    const wchar_t* mutex_name = dev ? L"Local\\Cadence2.App.dev" : L"Local\\Cadence2.App";
    const wchar_t* class_name = dev ? L"Cadence2AppDev" : L"Cadence2App";
    if (dev) cadence::win::set_profiles_path_override(cadence::win::app_data_dir() + L"\\profiles-dev.ini");
    // Single instance (separate from Cadence Classic, so both can be compared).
    // A copy that runs as administrator may keep its lock out of our reach: "access denied" also means "running".
    HANDLE mtx = CreateMutexW(nullptr, TRUE, mutex_name);
    const DWORD mtx_err = GetLastError();
    HWND other = nullptr;
    bool taken = mtx_err == ERROR_ALREADY_EXISTS || (!mtx && mtx_err == ERROR_ACCESS_DENIED);
    // No window: that copy is just starting or closing. Wait for either.
    for (int i = 0; taken && i < 48; i++) {
        if ((other = FindWindowW(class_name, nullptr)) != nullptr) break;
        if (mtx) {
            const DWORD r = WaitForSingleObject(mtx, 250);
            taken = r != WAIT_OBJECT_0 && r != WAIT_ABANDONED;
        } else {
            Sleep(250);
            mtx = CreateMutexW(nullptr, TRUE, mutex_name);
            taken = !mtx || GetLastError() == ERROR_ALREADY_EXISTS;
        }
    }
    if (taken && !other) {
        MessageBoxW(nullptr, L"Cadence is still closing. Please try again in a moment.", L"Cadence", MB_ICONINFORMATION | MB_SETFOREGROUND);
        return 0;
    }
    if (taken) {
        DWORD other_pid = 0;
        GetWindowThreadProcessId(other, &other_pid);
        const std::wstring mine = exe_path(nullptr), theirs = other_pid ? exe_path_of(other_pid) : L"";
        const std::wstring my_ver = file_version(mine), their_ver = theirs.empty() ? L"?" : file_version(theirs);
        const bool same = theirs.empty() || (_wcsicmp(mine.c_str(), theirs.c_str()) == 0 && my_ver == their_ver);
        const bool raise = is_elevated(GetCurrentProcessId()) && other_pid && !is_elevated(other_pid);  // "Run as administrator"
        if ((same && !raise) || !other_pid) {
            // Same app: ask it to show itself (it may be hidden in the tray). Showing its window
            // from here would bypass its own state and leave it not rendering.
            AllowSetForegroundWindow(ASFW_ANY);
            PostMessageW(other, WM_SHOW_INSTANCE, 0, 0);
            return 0;
        }
        // A different copy (older version / other folder) is running, often hidden in the
        // tray. Without this, launching the new version would silently just poke the old one.
        std::wstring text = same ? std::wstring(L"Cadence is already running without administrator rights.\n\nRestart it as administrator?")
                            : L"Cadence " + their_ver + L" is already running (possibly in the system tray):\n" + theirs +
                            L"\n\nClose it and start Cadence " + my_ver + L" instead?";
        if (MessageBoxW(nullptr, text.c_str(), L"Cadence", MB_YESNO | MB_ICONQUESTION | MB_SETFOREGROUND) != IDYES) return 0;
        if (HANDLE hp = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, other_pid)) {
            TerminateProcess(hp, 0);
            WaitForSingleObject(hp, 5000);
            CloseHandle(hp);
        }
        if (mtx) CloseHandle(mtx);
        mtx = CreateMutexW(nullptr, TRUE, mutex_name);
        if (!mtx || GetLastError() == ERROR_ALREADY_EXISTS) {
            MessageBoxW(nullptr, L"The other Cadence could not be closed. Exit it from its tray icon and try again.", L"Cadence",
                        MB_ICONWARNING);
            return 0;
        }
    }
    // Only the instance that keeps running owns (and rewrites) the log.
    cadence::diag::open(cadence::win::app_data_dir() + (dev ? L"\\cadence-dev.log" : L"\\cadence.log"));
    ImGui_ImplWin32_EnableDpiAwareness();
    WNDCLASSEXW wc = {sizeof(wc), CS_CLASSDC, WndProc, 0, 0, inst, LoadIconW(inst, MAKEINTRESOURCEW(1)), LoadCursorW(nullptr, IDC_ARROW),
                      nullptr, nullptr, class_name, nullptr};
    wc.hIconSm = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    RegisterClassExW(&wc);
    POINT pt = {0, 0};
    g_scale = ImGui_ImplWin32_GetDpiScaleForMonitor(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY));
    // No WS_SYSMENU: Windows would draw its own caption buttons under ours.
    HWND hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, wc.lpszClassName, dev ? L"Cadence (dev)" : L"Cadence",
                                WS_OVERLAPPEDWINDOW & ~WS_SYSMENU, CW_USEDEFAULT, CW_USEDEFAULT,
                                static_cast<int>(740 * g_scale), static_cast<int>(416 * g_scale), nullptr, nullptr, inst, nullptr);
    g_hwnd = hwnd;
    g_scale = GetDpiForWindow(hwnd) / 96.0f;  // it may have opened on another monitor than the primary one
    ChangeWindowMessageFilterEx(hwnd, WM_SHOW_INSTANCE, MSGFLT_ALLOW, nullptr);  // from a normal copy to an elevated one
    style_frame(hwnd);
    if (!create_device(hwnd)) {
        MessageBoxW(hwnd, L"Direct3D 11 is not available.", L"Cadence", MB_ICONERROR);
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
    if (!cadence::glass::init(g_dev, g_ctx)) cadence::diag::log("glass shaders unavailable, using plain surfaces");

    g_app = std::make_unique<cadence::app2::App2>(hwnd, dev);
    fit_window(hwnd, g_app->view_size());  // also applies the client-drawn frame
    if (g_app->settings().always_on_top) g_app->set_always_on_top(true);
    if (start_in_tray) g_hidden = true;
    else { ShowWindow(hwnd, show); UpdateWindow(hwnd); }
    cadence::diag::log("started%s%s, nCmdShow %d", start_in_tray ? " in tray" : "", dev ? " (dev instance)" : "", show);
    cadence::diag::startup(hwnd, g_scale, g_dev, g_warp);
    cadence::diag::start_watchdog();

    // One empty frame: sets up ImGui's drawing tables, so the overlay works when starting in the tray.
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    ImGui::EndFrame();
    cadence::overlay::init(inst, hwnd, g_dev, g_ctx, dev);
    bool key = false;  // the shortcut is only taken while the overlay is in use
    unsigned overlay_wait = 0;

    bool running = true;
    while (running) {
        // Hidden in the tray: only wake for messages (auto-attach runs on its own thread).
        DWORD timeout = std::min<DWORD>(g_hidden ? (g_app->needs_service() ? 1000 : INFINITE) : g_app->frame_interval(), overlay_wait);
        if (g_lost) timeout = 500;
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
        if (!g_lost && g_dev->GetDeviceRemovedReason() != S_OK) g_lost = true;
        static ULONGLONG recover_at = 0;
        if (g_lost && GetTickCount64() >= recover_at && !recover_device()) recover_at = GetTickCount64() + 1000;
        const auto& os = g_app->settings().overlay;
        if (!key && os.mode) key = RegisterHotKey(hwnd, kOverlayKey, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'O') != 0;
        static ULONGLONG overlay_at = 0;
        if (const ULONGLONG t = GetTickCount64(); t >= overlay_at || !os.mode) {
            overlay_wait = g_app->tick_overlay();
            overlay_at = overlay_wait == INFINITE ? 0 : t + overlay_wait;
        } else overlay_wait = static_cast<unsigned>(overlay_at - t);
        g_hidden = !IsWindowVisible(hwnd);  // source of truth: the window itself
        if (g_hidden || IsIconic(hwnd) || g_lost) {
            static ULONGLONG service_at = 0;
            if (GetTickCount64() >= service_at) { g_app->service(); service_at = GetTickCount64() + 900; }
            cadence::diag::tick(hwnd, g_hidden, false);
            continue;
        }
        cadence::diag::tick(hwnd, g_hidden, true);
        render_frame();
    }
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
    cadence::overlay::shutdown();
    g_app.reset();
    cadence::glass::shutdown();
    if (g_dev) ImGui_ImplDX11_Shutdown();  // not while a lost device is still missing
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    destroy_device();
    UnregisterClassW(wc.lpszClassName, inst);
    if (mtx) CloseHandle(mtx);
    return 0;
}
