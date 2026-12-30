#include "diag.h"
#include <dxgi.h>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <thread>
#include "imgui.h"
#include "imgui_impl_win32.h"

namespace cadence::diag {

namespace {
FILE* g_f = nullptr;
std::mutex g_mu;  // log writes come from the UI thread and the watchdog
std::string g_action;
std::atomic<ULONGLONG> g_last_beat{0};
std::atomic<bool> g_idle{false};
ULONGLONG g_t0 = 0, g_next = 0;
long g_frames_at_last = 0;
int g_ticks_logged = 0;

BOOL CALLBACK monitor_cb(HMONITOR m, HDC, LPRECT, LPARAM) {
    MONITORINFOEXW mi = {};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(m, &mi);
    char name[64];
    WideCharToMultiByte(CP_UTF8, 0, mi.szDevice, -1, name, sizeof name, nullptr, nullptr);
    log("monitor %s rect (%ld,%ld)-(%ld,%ld) work (%ld,%ld)-(%ld,%ld) scale %.2f%s", name, mi.rcMonitor.left, mi.rcMonitor.top,
        mi.rcMonitor.right, mi.rcMonitor.bottom, mi.rcWork.left, mi.rcWork.top, mi.rcWork.right, mi.rcWork.bottom,
        ImGui_ImplWin32_GetDpiScaleForMonitor(m), (mi.dwFlags & MONITORINFOF_PRIMARY) ? " PRIMARY" : "");
    return TRUE;
}
}  // namespace

Counters& counters() { static Counters c; return c; }

void open(const std::wstring& path) {
    // Keep the previous session: after "end task + relaunch" the evidence is in .prev.log.
    std::wstring prev = path;
    size_t dot = prev.rfind(L".log");
    prev = (dot == std::wstring::npos ? prev : prev.substr(0, dot)) + L".prev.log";
    MoveFileExW(path.c_str(), prev.c_str(), MOVEFILE_REPLACE_EXISTING);
    g_f = _wfopen(path.c_str(), L"w");
    g_t0 = GetTickCount64();
    g_next = g_t0 + 1000;
    g_last_beat = g_t0;
}

void log(const char* fmt, ...) {
    std::lock_guard lk(g_mu);
    if (!g_f) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    std::fprintf(g_f, "[%02d:%02d:%02d %7.2f] ", st.wHour, st.wMinute, st.wSecond, (GetTickCount64() - g_t0) / 1000.0);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(g_f, fmt, ap);
    va_end(ap);
    std::fputc('\n', g_f);
    std::fflush(g_f);
}

void set_action(const std::string& what) {
    {
        std::lock_guard lk(g_mu);
        g_action = what;
    }
    if (!what.empty()) log("action: %s", what.c_str());
}

void idle_begin() { g_idle = true; g_last_beat = GetTickCount64(); }
void idle_end() { g_idle = false; g_last_beat = GetTickCount64(); }

void start_watchdog() {
    std::thread([] {
        bool stalled = false;
        ULONGLONG since = 0;
        for (;;) {
            Sleep(250);
            ULONGLONG now = GetTickCount64(), beat = g_last_beat;
            bool busy = !g_idle && now - beat > 1500;
            if (busy && !stalled) {
                stalled = true;
                since = beat;
                std::string a;
                {
                    std::lock_guard lk(g_mu);
                    a = g_action;
                }
                log("UI NOT RESPONDING for %.1f s (current action: %s)", (now - beat) / 1000.0, a.empty() ? "none" : a.c_str());
            } else if (!busy && stalled) {
                stalled = false;
                log("UI responsive again after %.1f s", (now - since) / 1000.0);
            }
        }
    }).detach();
}

void startup(HWND hwnd, float scale, IUnknown* dev, bool warp) {
    // Windows version (RtlGetVersion is not affected by compatibility shims).
    using RtlGetVersion_t = LONG(WINAPI*)(OSVERSIONINFOW*);
    OSVERSIONINFOW ov = {sizeof(ov)};
    if (auto f = reinterpret_cast<RtlGetVersion_t>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"))) f(&ov);
    log("Cadence 2 %s, Windows %lu.%lu build %lu", CADENCE_VERSION, ov.dwMajorVersion, ov.dwMinorVersion, ov.dwBuildNumber);
    DPI_AWARENESS_CONTEXT ctx = GetThreadDpiAwarenessContext();
    log("DPI: awareness %d (2 = per-monitor), system dpi %u, window dpi %u, UI scale %.2f",
        static_cast<int>(GetAwarenessFromDpiAwarenessContext(ctx)), GetDpiForSystem(), GetDpiForWindow(hwnd), scale);
    EnumDisplayMonitors(nullptr, nullptr, monitor_cb, 0);
    RECT wr, cr;
    GetWindowRect(hwnd, &wr);
    GetClientRect(hwnd, &cr);
    log("window rect (%ld,%ld)-(%ld,%ld), client %ldx%ld, visible %d", wr.left, wr.top, wr.right, wr.bottom, cr.right, cr.bottom,
        IsWindowVisible(hwnd));
    IDXGIDevice* xd = nullptr;
    if (dev && SUCCEEDED(dev->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&xd)))) {
        IDXGIAdapter* ad = nullptr;
        if (SUCCEEDED(xd->GetAdapter(&ad))) {
            DXGI_ADAPTER_DESC d;
            ad->GetDesc(&d);
            char n[128];
            WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, n, sizeof n, nullptr, nullptr);
            log("GPU for the UI: %s%s", n, warp ? " (WARP software fallback)" : "");
            ad->Release();
        }
        xd->Release();
    }
    int touch = GetSystemMetrics(SM_DIGITIZER);
    log("input: mouse present %d, buttons %d, digitizer flags 0x%X, remote session %d", GetSystemMetrics(SM_MOUSEPRESENT),
        GetSystemMetrics(SM_CMOUSEBUTTONS), touch, GetSystemMetrics(SM_REMOTESESSION));
    ImFontAtlas* fa = ImGui::GetIO().Fonts;
    log("fonts loaded: %d", fa ? fa->Fonts.Size : 0);
}

void on_message(UINT m, WPARAM, LPARAM l) {
    auto& c = counters();
    switch (m) {
        case WM_MOUSEMOVE:
            c.mouse_move++;
            c.last_x = static_cast<short>(LOWORD(l));
            c.last_y = static_cast<short>(HIWORD(l));
            break;
        case WM_LBUTTONDOWN:
            if (c.lbutton_down++ < 20) log("WM_LBUTTONDOWN at client (%d,%d)", static_cast<short>(LOWORD(l)), static_cast<short>(HIWORD(l)));
            break;
        case WM_LBUTTONUP: c.lbutton_up++; break;
        case WM_MOUSEWHEEL: c.wheel++; break;
        case WM_KEYDOWN: c.keys++; break;
        case WM_POINTERDOWN: case WM_POINTERUPDATE: c.pointer++; break;
    }
}

void tick(HWND hwnd, bool hidden, bool rendered) {
    g_last_beat = GetTickCount64();
    auto& c = counters();
    if (rendered) {
        long f = ++c.frames;
        if (f == 2) {
            ImGuiIO& io = ImGui::GetIO();
            log("first frames: ImGui display %.0fx%.0f, framebuffer scale %.2f", io.DisplaySize.x, io.DisplaySize.y,
                io.DisplayFramebufferScale.x);
        }
    }
    ULONGLONG now = GetTickCount64();
    if (now < g_next) return;
    // Every 2 s for the first minute, then every 30 s, stop after 15 minutes.
    double age = (now - g_t0) / 1000.0;
    g_next = now + (age < 60 ? 2000 : 30000);
    if (age > 900) return;
    ImGuiIO& io = ImGui::GetIO();
    RECT cr;
    GetClientRect(hwnd, &cr);
    long frames = c.frames;
    log("frames %ld (+%ld) | hidden %d visible %d iconic %d foreground %d | client %ldx%ld | mouse: moves %ld down %ld up %ld "
        "wheel %ld pointer %ld last (%ld,%ld) | ImGui mouse (%.0f,%.0f) wantCapture %d hovered %d",
        frames, frames - g_frames_at_last, hidden, IsWindowVisible(hwnd), IsIconic(hwnd), GetForegroundWindow() == hwnd, cr.right,
        cr.bottom, c.mouse_move.load(), c.lbutton_down.load(), c.lbutton_up.load(), c.wheel.load(), c.pointer.load(), c.last_x.load(),
        c.last_y.load(), io.MousePos.x, io.MousePos.y, io.WantCaptureMouse, ImGui::IsAnyItemHovered());
    g_frames_at_last = frames;
    g_ticks_logged++;
}

}  // namespace cadence::diag
