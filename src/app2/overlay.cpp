#include "overlay.h"
#include <dcomp.h>
#include <dxgi1_2.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include "app2.h"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "widgets.h"

namespace cadence::overlay {
namespace {

HWND g_wnd = nullptr, g_owner = nullptr;
ID3D11Device* g_dev = nullptr;
ID3D11DeviceContext* g_ctx = nullptr;
IDXGISwapChain1* g_sc = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
IDCompositionDevice* g_dcomp = nullptr;
IDCompositionTarget* g_target = nullptr;
IDCompositionVisual* g_visual = nullptr;
int g_w = 0, g_h = 0, g_mode = Off;
bool g_shown = false, g_moved = false, g_closed = false;
ULONGLONG g_raised = 0;

template <class T> void drop(T*& p) { if (p) { p->Release(); p = nullptr; } }

LRESULT CALLBACK wnd_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case WM_NCHITTEST: return g_mode == Mini ? HTCAPTION : HTTRANSPARENT;  // the mini window drags anywhere
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_EXITSIZEMOVE: g_moved = true; return 0;
        case WM_NCLBUTTONDBLCLK: PostMessageW(g_owner, app2::WM_CADENCE2_SHOW, 0, 0); return 0;
        case WM_NCRBUTTONUP: {
            HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING, 1, L"Open Cadence");
            AppendMenuW(menu, MF_STRING, 2, L"Close mini window");
            POINT p;
            GetCursorPos(&p);
            SetForegroundWindow(h);
            const UINT c = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, h, nullptr);
            DestroyMenu(menu);
            if (c == 1) PostMessageW(g_owner, app2::WM_CADENCE2_SHOW, 0, 0);
            if (c == 2) g_closed = true;
            return 0;
        }
        case WM_CLOSE: g_closed = true; return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

bool resize(int w, int h) {
    if (g_sc && w == g_w && h == g_h) return true;
    drop(g_rtv);
    if (!g_sc) {
        IDXGIDevice* xd = nullptr;
        IDXGIAdapter* ad = nullptr;
        IDXGIFactory2* f = nullptr;
        g_dev->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&xd));
        xd->GetAdapter(&ad);
        ad->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(&f));
        DXGI_SWAP_CHAIN_DESC1 d = {};
        d.Width = static_cast<UINT>(w);
        d.Height = static_cast<UINT>(h);
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.BufferCount = 2;
        d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        d.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        HRESULT hr = f->CreateSwapChainForComposition(g_dev, &d, nullptr, &g_sc);
        if (SUCCEEDED(hr)) hr = DCompositionCreateDevice(xd, __uuidof(IDCompositionDevice), reinterpret_cast<void**>(&g_dcomp));
        if (SUCCEEDED(hr)) hr = g_dcomp->CreateTargetForHwnd(g_wnd, TRUE, &g_target);
        if (SUCCEEDED(hr)) hr = g_dcomp->CreateVisual(&g_visual);
        if (SUCCEEDED(hr)) hr = g_visual->SetContent(g_sc);
        if (SUCCEEDED(hr)) hr = g_target->SetRoot(g_visual);
        if (SUCCEEDED(hr)) hr = g_dcomp->Commit();
        f->Release();
        ad->Release();
        xd->Release();
        if (FAILED(hr)) { drop(g_visual); drop(g_target); drop(g_dcomp); drop(g_sc); return false; }
    } else if (FAILED(g_sc->ResizeBuffers(0, static_cast<UINT>(w), static_cast<UINT>(h), DXGI_FORMAT_UNKNOWN, 0))) return false;
    ID3D11Texture2D* bb = nullptr;
    g_sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb));
    if (bb) { g_dev->CreateRenderTargetView(bb, nullptr, &g_rtv); bb->Release(); }
    g_w = w;
    g_h = h;
    return g_rtv != nullptr;
}

// Always the dark style: it has to be readable on any game.
constexpr ImU32 kBack = IM_COL32(11, 12, 15, 186), kText = IM_COL32(246, 246, 248, 255), kDim = IM_COL32(186, 190, 198, 255), kAccent = IM_COL32(52, 214, 160, 255);

std::string num(double v, const char* f) { char b[32]; std::snprintf(b, sizeof b, f, v); return b; }

struct Pen {
    ImDrawList& dl;
    float k;  // px per unscaled px
    float width(ImFont* f, float size, const std::string& s) const { return f->CalcTextSizeA(size * k, FLT_MAX, 0, s.c_str()).x; }
    // x, y: left end of the baseline
    float text(float x, float y, ImFont* f, float size, ImU32 c, const std::string& s) const {
        const float px = size * k;
        dl.AddText(f, px, ImVec2(std::floor(x), std::floor(y - f->Ascent * px / f->FontSize)), c, s.c_str());
        return width(f, size, s);
    }
};

// Lays the content out; with draw == false it only measures.
ImVec2 layout(const Pen& p, const Settings& s, const Data& d, bool draw, ImVec2 size) {
    const float k = p.k;
    const std::string none = "\xE2\x80\x93";
    const std::string fps = d.live ? num(d.fps, "%.0f") : none, l1 = d.live ? num(d.low1, "%.0f") : none, l01 = d.live ? num(d.low01, "%.0f") : none,
                      ms = d.live ? num(d.frametime, "%.1f") : none;
    // Fixed column widths (three digits), so nothing moves while the numbers change.
    const float n_big = p.width(ui::num_xl(), 34, "000"), n_mid = p.width(ui::num_m(), 16, "000"), n_ms = p.width(ui::num_m(), 16, "00.0");
    auto label = [&](float x, float y, const char* t) { return draw ? p.text(x, y, ui::small_(), 12.5f, kDim, t) : p.width(ui::small_(), 12.5f, t); };
    const float pad = 12 * k;
    if (!s.graph) {
        const float h = 32 * k, base = 21.5f * k;
        float x = pad + 2 * k;
        const float w_fps = p.width(ui::num_m(), 19, "000");
        if (draw) {
            p.dl.AddRectFilled(ImVec2(0, 0), size, kBack, h * 0.5f);
            p.dl.AddCircleFilled(ImVec2(x + 3 * k, h * 0.5f), 3.2f * k, d.vrr == 2 ? kAccent : IM_COL32(140, 144, 152, 255));
        }
        x += 14 * k;
        if (draw) p.text(x + w_fps - p.width(ui::num_m(), 19, fps), base + 0.5f * k, ui::num_m(), 19, kText, fps);
        x += w_fps + 5 * k;
        x += label(x, base, "FPS") + 14 * k;
        struct C { const char* t; const std::string& v; float w; };
        for (const C& c : {C{"1%", l1, n_mid}, C{"0.1%", l01, n_mid}}) {
            x += label(x, base, c.t) + 5 * k;
            if (draw) p.text(x + c.w - p.width(ui::num_m(), 16, c.v), base, ui::num_m(), 16, kText, c.v);
            x += c.w + 13 * k;
        }
        if (draw) p.text(x + n_ms - p.width(ui::num_m(), 16, ms), base, ui::num_m(), 16, kText, ms);
        x += n_ms + 4 * k;
        x += label(x, base, "ms");
        return ImVec2(std::ceil(x + pad + 2 * k), std::ceil(h));
    }
    const float w = 226 * k, h = 126 * k;
    if (!draw) return ImVec2(std::ceil(w), std::ceil(h));
    p.dl.AddRectFilled(ImVec2(0, 0), size, kBack, 16 * k);
    p.dl.AddRect(ImVec2(0.5f, 0.5f), ImVec2(size.x - 0.5f, size.y - 0.5f), IM_COL32(255, 255, 255, 30), 16 * k);
    float base = 38 * k;
    p.text(pad + n_big - p.width(ui::num_xl(), 34, fps), base, ui::num_xl(), 34, kText, fps);
    label(pad + n_big + 5 * k, base, "FPS");
    const char* vrr = d.vrr == 2 ? "VRR on" : d.vrr == 1 ? "VRR idle" : "";
    if (*vrr) {
        const float vw = p.width(ui::small_(), 12.5f, vrr);
        label(w - pad - vw, base - 13 * k, vrr);
        p.dl.AddCircleFilled(ImVec2(w - pad - vw - 8 * k, base - 17.5f * k), 3 * k, d.vrr == 2 ? kAccent : IM_COL32(140, 144, 152, 255));
    }
    {
        const float mw = p.width(ui::small_(), 12.5f, "ms");
        label(w - pad - mw, base + 3 * k, "ms");
        p.text(w - pad - mw - 4 * k - p.width(ui::num_m(), 16, ms), base + 3 * k, ui::num_m(), 16, kText, ms);
    }
    base = 62 * k;
    float x = pad;
    x += label(x, base, "1% low") + 6 * k;
    p.text(x, base, ui::num_m(), 16, kText, l1);
    const float rw = p.width(ui::small_(), 12.5f, "0.1% low") + 6 * k + n_mid;
    x = w - pad - rw;
    x += label(x, base, "0.1% low") + 6 * k;
    p.text(w - pad - p.width(ui::num_m(), 16, l01), base, ui::num_m(), 16, kText, l01);

    // Frame times: one line that should be flat, in the middle of its box.
    const float gl = pad, gr = w - pad, gt = 72 * k, gb = h - 11 * k, gh = gb - gt;
    p.dl.AddRectFilled(ImVec2(gl, gt), ImVec2(gr, gb), IM_COL32(255, 255, 255, 16), 6 * k);
    p.dl.AddRectFilled(ImVec2(gl, std::floor(gt + gh * 0.5f)), ImVec2(gr, std::floor(gt + gh * 0.5f) + 1), IM_COL32(255, 255, 255, 40));
    if (d.live && d.target_ms > 0 && !d.graph.empty()) {
        const ImU32 c = d.limited ? kAccent : kDim;
        const float step = (gr - gl) / (d.graph.size() - 1);
        auto y = [&](float v) { return gb - std::clamp(static_cast<float>(v / (2 * d.target_ms)), 0.0f, 1.0f) * gh; };
        for (size_t i = 1; i < d.graph.size(); i++)
            if (d.graph[i - 1] > 0 && d.graph[i] > 0) p.dl.AddLine(ImVec2(gl + (i - 1) * step, y(d.graph[i - 1])), ImVec2(gl + i * step, y(d.graph[i])), c, 1.6f * k);
    }
    return ImVec2(std::ceil(w), std::ceil(h));
}

void render(const Settings& s, const Data& d, float k) {
    ImGui_ImplDX11_NewFrame();  // font texture, also when the main window has never been drawn
    ImDrawList dl(ImGui::GetDrawListSharedData());
    dl._ResetForNewFrame();
    dl.Flags = ImDrawListFlags_AntiAliasedFill | ImDrawListFlags_AntiAliasedLines;
    dl.PushTextureID(ImGui::GetIO().Fonts->TexID);
    const ImVec2 size(static_cast<float>(g_w), static_cast<float>(g_h));
    dl.PushClipRect(ImVec2(0, 0), size);
    layout({dl, k}, s, d, true, size);
    ImDrawData data;
    data.Valid = true;
    data.DisplaySize = size;
    data.FramebufferScale = ImVec2(1, 1);
    data.CmdLists.push_back(&dl);
    data.CmdListsCount = 1;
    data.TotalVtxCount = dl.VtxBuffer.Size;
    data.TotalIdxCount = dl.IdxBuffer.Size;
    const float clear[4] = {};
    g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
    g_ctx->ClearRenderTargetView(g_rtv, clear);
    ImGui_ImplDX11_RenderDrawData(&data);
    g_sc->Present(0, 0);  // never blocks on the display
}

void hide() { if (g_shown) { ShowWindow(g_wnd, SW_HIDE); g_shown = false; } }

}  // namespace

bool init(HINSTANCE inst, HWND owner, ID3D11Device* dev, ID3D11DeviceContext* ctx, bool dev_instance) {
    g_owner = owner;
    g_dev = dev;
    g_ctx = ctx;
    WNDCLASSEXW wc = {sizeof wc};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = dev_instance ? L"CadenceOverlayDev" : L"CadenceOverlay";
    RegisterClassExW(&wc);
    g_wnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED | WS_EX_TRANSPARENT, wc.lpszClassName,
                            L"Cadence overlay", WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, inst, nullptr);
    if (g_wnd) SetLayeredWindowAttributes(g_wnd, 0, 255, LWA_ALPHA);
    return g_wnd != nullptr;
}

void set_device(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    drop(g_rtv);
    drop(g_visual);
    drop(g_target);
    drop(g_dcomp);
    drop(g_sc);
    g_dev = dev;
    g_ctx = ctx;
}

void shutdown() {
    set_device(nullptr, nullptr);
    if (g_wnd) DestroyWindow(g_wnd);
    g_wnd = nullptr;
}

bool visible() { return g_shown; }

bool take_changes(Settings& s) {
    bool changed = false;
    if (g_moved) {
        RECT r;
        GetWindowRect(g_wnd, &r);
        s.x = r.left;
        s.y = r.top;
        g_moved = false;
        changed = true;
    }
    if (g_closed) { s.last_mode = s.mode ? s.mode : s.last_mode; s.mode = Off; g_closed = false; changed = true; }
    return changed;
}

unsigned update(const Settings& s, const Data& d) {
    if (!g_wnd) return INFINITE;
    if (!g_dev) { hide(); return 1000; }
    if (s.mode == Off) { hide(); g_mode = Off; return INFINITE; }
    HWND game = nullptr;
    if (s.mode == OnGame) {
        const HWND front = GetForegroundWindow();
        DWORD pid = 0;
        if (front) GetWindowThreadProcessId(front, &pid);
        if (!d.game_pid || pid != d.game_pid || IsIconic(front)) { hide(); return 250; }
        game = front;
    }
    if (g_mode != s.mode) {
        g_mode = s.mode;
        LONG_PTR ex = GetWindowLongPtrW(g_wnd, GWL_EXSTYLE);
        ex = s.mode == Mini ? ex & ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT) : ex | WS_EX_TRANSPARENT;  // clicks reach the game
        SetWindowLongPtrW(g_wnd, GWL_EXSTYLE, ex);
        g_raised = 0;
    }
    // Where: the game's client area, or the remembered place.
    MONITORINFO mi = {sizeof mi};
    const POINT at = {s.x, s.y};
    const bool placed = s.mode == Mini && s.x != INT_MIN;
    HMONITOR mon = game ? MonitorFromWindow(game, MONITOR_DEFAULTTONEAREST) : placed ? MonitorFromPoint(at, MONITOR_DEFAULTTONEAREST) : MonitorFromWindow(g_owner, MONITOR_DEFAULTTONEAREST);
    GetMonitorInfoW(mon, &mi);
    static const float sizes[] = {0.85f, 1.0f, 1.3f};
    const float k = GetDpiForWindow(game ? game : g_wnd) / 96.0f * sizes[std::clamp(s.size, 0, 2)];
    ImDrawList probe(ImGui::GetDrawListSharedData());
    const ImVec2 want = layout({probe, k}, s, d, false, ImVec2(0, 0));
    const int w = static_cast<int>(want.x), h = static_cast<int>(want.y);
    if (!resize(w, h)) return 1000;

    RECT area = mi.rcWork;
    if (game) {
        GetClientRect(game, &area);
        MapWindowPoints(game, nullptr, reinterpret_cast<POINT*>(&area), 2);
    }
    const int gap = static_cast<int>(14 * k);
    int x = (s.corner & 1) ? area.right - gap - w : area.left + gap, y = (s.corner & 2) ? area.bottom - gap - h : area.top + gap;
    if (s.mode == Mini) {
        x = placed ? s.x : area.right - gap - w;
        y = placed ? s.y : area.bottom - gap - h;
        x = std::clamp<int>(x, mi.rcWork.left, std::max<LONG>(mi.rcWork.left, mi.rcWork.right - w));
        y = std::clamp<int>(y, mi.rcWork.top, std::max<LONG>(mi.rcWork.top, mi.rcWork.bottom - h));
    }
    render(s, d, k);
    RECT now;
    GetWindowRect(g_wnd, &now);
    const bool dragging = s.mode == Mini && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) && g_shown;
    const bool moved = !dragging && !g_moved && (now.left != x || now.top != y);
    // Topmost games can cover other topmost windows, so the overlay raises itself again now and then.
    const bool raise = GetTickCount64() - g_raised > 2000;
    if (!g_shown || moved || raise || now.right - now.left != w || now.bottom - now.top != h) {
        SetWindowPos(g_wnd, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW | (dragging ? SWP_NOMOVE : 0));
        g_raised = GetTickCount64();
        g_shown = true;
    }
    return s.graph ? 50 : 250;
}

}  // namespace cadence::overlay
