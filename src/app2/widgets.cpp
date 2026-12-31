#include "widgets.h"
#include <windows.h>
#include "glass.h"
#include "resource.h"
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>
#include "imgui_internal.h"

namespace cadence::ui {

namespace {
float g_scale = 1.0f;
ImFont *g_body, *g_small, *g_semibold, *g_title, *g_icons, *g_num_xl, *g_num_l, *g_num_m;
std::unordered_map<ImGuiID, float> g_anim;
bool g_animating = false;
bool g_reduce_motion = false;
bool g_committed = false;

ImVec4 v4(ImU32 c) { return ImGui::ColorConvertU32ToFloat4(c); }
float snap(float v) { return std::floor(v + 0.5f); }

ImVec2 measure_wrapped(ImFont* f, const char* s, float wrap) { return f->CalcTextSizeA(f->FontSize, FLT_MAX, wrap, s); }

// Icons are centred on their actual ink, not on the font's line box.
void draw_icon(ImVec2 centre, const char* glyph, ImU32 c, float scale = 1.0f) {
    ImFont* f = g_icons;
    unsigned int cp = 0;
    ImTextCharFromUtf8(&cp, glyph, nullptr);
    const ImFontGlyph* g = f->FindGlyph(static_cast<ImWchar>(cp));
    if (!g) return;
    ImVec2 p(centre.x - (g->X0 + g->X1) * 0.5f * scale, centre.y - (g->Y0 + g->Y1) * 0.5f * scale);
    ImGui::GetWindowDrawList()->AddText(f, f->FontSize * scale, p, c, glyph);
}

float hover_t(bool hot) { return approach(ImGui::GetItemID() ^ 0x5a17u, hot ? 1.0f : 0.0f); }
}  // namespace

float S() { return g_scale; }
ImFont* body() { return g_body; }
ImFont* small_() { return g_small; }
ImFont* semibold() { return g_semibold; }
ImFont* title() { return g_title; }
ImFont* icons() { return g_icons; }
ImFont* num_xl() { return g_num_xl; }
ImFont* num_l() { return g_num_l; }
ImFont* num_m() { return g_num_m; }

// ================================================================ animation
void begin_frame() { g_animating = false; }
bool animating() { return g_animating; }

float approach(ImGuiID id, float target, float speed) {
    auto [it, fresh] = g_anim.try_emplace(id, target);
    float& v = it->second;
    if (fresh || g_reduce_motion) return v = target;
    const float dt = std::min(ImGui::GetIO().DeltaTime, 0.05f);
    v += (target - v) * (1.0f - std::exp(-speed * dt));
    if (std::fabs(target - v) <= 0.002f * std::max(1.0f, std::fabs(target))) v = target;
    else g_animating = true;
    return v;
}

ImU32 mix(ImU32 a, ImU32 b, float t) {
    ImVec4 x = v4(a), y = v4(b);
    auto l = [t](float p, float q) { return p + (q - p) * t; };
    return ImGui::ColorConvertFloat4ToU32(ImVec4(l(x.x, y.x), l(x.y, y.y), l(x.z, y.z), l(x.w, y.w)));
}

ImU32 alpha(ImU32 c, float a) {
    ImVec4 v = v4(c);
    v.w *= a;
    return ImGui::ColorConvertFloat4ToU32(v);
}

// Gradient under a curve. Alpha depends on height only (full at `ref_y`), so a spike's fill matches its
// neighbours at every height.
void fill_under(ImDrawList* dl, const std::vector<ImVec2>& pts, float bottom, float ref_y, ImU32 top_col) {
    const int n = static_cast<int>(pts.size());
    if (n < 2) return;
    const ImU32 clear = top_col & ~IM_COL32_A_MASK;
    const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
    dl->PrimReserve((n - 1) * 6, n * 2);
    const unsigned base = dl->_VtxCurrentIdx;
    for (const ImVec2& p : pts) {
        dl->PrimWriteVtx(p, uv, alpha(top_col, std::clamp((bottom - p.y) / std::max(1.0f, bottom - ref_y), 0.0f, 1.6f)));
        dl->PrimWriteVtx(ImVec2(p.x, bottom), uv, clear);
    }
    for (int i = 0; i < n - 1; i++) {
        const unsigned a = base + i * 2;
        for (unsigned k : {a, a + 2, a + 1, a + 1, a + 2, a + 3}) dl->PrimWriteIdx(static_cast<ImDrawIdx>(k));
    }
}

// ================================================================ theme
namespace col {
ImU32 bg, veil, surface, surface_hi, line, grid, text, dim, faint, accent, accent_hi, accent_ink, knob, frametime, latency, display, warn, error;
}

static bool g_dark = true;
bool dark() { return g_dark; }

void set_theme(bool is_dark, bool translucent) {
    g_dark = is_dark;
    using namespace col;
    knob = IM_COL32(255, 255, 255, 255);
    if (is_dark) {
        bg = IM_COL32(16, 18, 22, translucent ? 158 : 255);
        veil = IM_COL32(255, 255, 255, 255);
        surface = IM_COL32(255, 255, 255, 20);
        surface_hi = IM_COL32(255, 255, 255, 36);
        line = IM_COL32(255, 255, 255, 24);
        grid = IM_COL32(255, 255, 255, 17);
        text = IM_COL32(245, 245, 247, 255);
        dim = IM_COL32(172, 175, 183, 255);
        faint = IM_COL32(128, 131, 139, 255);
        accent = IM_COL32(52, 214, 160, 255);
        accent_hi = IM_COL32(94, 232, 184, 255);
        accent_ink = IM_COL32(3, 32, 23, 255);
        frametime = IM_COL32(31, 184, 138, 255);
        latency = IM_COL32(106, 140, 245, 255);
        display = IM_COL32(222, 133, 40, 255);
        warn = IM_COL32(255, 204, 82, 255);
        error = IM_COL32(255, 116, 108, 255);
    } else {
        bg = IM_COL32(240, 243, 248, translucent ? 206 : 255);
        veil = IM_COL32(12, 18, 30, 255);
        surface = IM_COL32(12, 18, 30, 15);
        surface_hi = IM_COL32(12, 18, 30, 28);
        line = IM_COL32(12, 18, 30, 26);
        grid = IM_COL32(12, 18, 30, 18);
        text = IM_COL32(26, 27, 31, 255);
        dim = IM_COL32(82, 85, 94, 255);
        faint = IM_COL32(134, 138, 148, 255);
        accent = IM_COL32(8, 128, 96, 255);
        accent_hi = IM_COL32(6, 146, 109, 255);
        accent_ink = IM_COL32(255, 255, 255, 255);
        frametime = IM_COL32(10, 143, 108, 255);
        latency = IM_COL32(66, 99, 214, 255);
        display = IM_COL32(194, 98, 10, 255);
        warn = IM_COL32(150, 92, 0, 255);
        error = IM_COL32(196, 38, 34, 255);
    }
    ImGuiStyle& s = ImGui::GetStyle();
    ImVec4* c = s.Colors;
    const ImVec4 none(0, 0, 0, 0);
    c[ImGuiCol_WindowBg] = c[ImGuiCol_ChildBg] = c[ImGuiCol_PopupBg] = c[ImGuiCol_ScrollbarBg] = none;  // surfaces are drawn as glass
    c[ImGuiCol_Border] = none;
    c[ImGuiCol_Text] = v4(text);
    c[ImGuiCol_TextDisabled] = v4(dim);
    c[ImGuiCol_FrameBg] = v4(surface);
    c[ImGuiCol_FrameBgHovered] = c[ImGuiCol_FrameBgActive] = v4(surface_hi);
    c[ImGuiCol_ScrollbarGrab] = v4(alpha(veil, 0.16f));
    c[ImGuiCol_ScrollbarGrabHovered] = v4(alpha(veil, 0.28f));
    c[ImGuiCol_ScrollbarGrabActive] = v4(alpha(veil, 0.38f));
    c[ImGuiCol_TextSelectedBg] = v4(alpha(accent, 0.32f));
    c[ImGuiCol_NavCursor] = v4(accent);
    c[ImGuiCol_Separator] = v4(line);
    c[ImGuiCol_ModalWindowDimBg] = is_dark ? ImVec4(0, 0, 0, 0.45f) : ImVec4(0.75f, 0.78f, 0.84f, 0.45f);
}

namespace {
constexpr ImWchar kTextRanges[] = {0x0020, 0x017F, 0x2010, 0x2027, 0x20AC, 0x20AC, 0x2122, 0x2122, 0x2190, 0x2193, 0x2212, 0x2212, 0};
std::vector<bool> g_extra;    // characters needed beyond those, by code
int g_extra_count = 0;
bool g_stale = false;

// Windows' fonts for other scripts. Only those that are needed get loaded: the Asian ones are 20 MB each.
struct Script { ImWchar from, to; int font; };
enum { kSegoe, kSymbols, kThai, kIndic, kKorean, kHan, kFallbacks };
constexpr Script kScripts[] = {{0x0180, 0x08FF, kSegoe}, {0x0900, 0x0DFF, kIndic}, {0x0E00, 0x0EFF, kThai}, {0x10A0, 0x10FF, kSegoe}, {0x1100, 0x11FF, kKorean},
                               {0x1E00, 0x20CF, kSegoe}, {0x2100, 0x2BFF, kSymbols}, {0x2E80, 0x312F, kHan}, {0x3130, 0x318F, kKorean}, {0x3190, 0x9FFF, kHan},
                               {0xAC00, 0xD7AF, kKorean}, {0xF900, 0xFAFF, kHan}, {0xFB00, 0xFDFF, kSegoe}, {0xFE30, 0xFE4F, kHan}, {0xFE70, 0xFEFE, kSegoe}, {0xFF00, 0xFFEF, kHan}};

const std::vector<char>& fallback_font(int which) {
    static std::vector<char> data[kFallbacks];
    static bool tried[kFallbacks] = {};
    std::vector<char>& d = data[which];
    if (tried[which]) return d;
    tried[which] = true;
    std::vector<const wchar_t*> names;
    switch (which) {
        case kSegoe: names = {L"segoeui.ttf"}; break;
        case kSymbols: names = {L"seguisym.ttf"}; break;
        case kThai: names = {L"LeelawUI.ttf"}; break;
        case kIndic: names = {L"Nirmala.ttc", L"Nirmala.ttf"}; break;
        case kKorean: names = {L"malgun.ttf"}; break;
        case kHan: {  // Chinese and Japanese share codes but not shapes: the user's language decides
            const LANGID lang = GetUserDefaultUILanguage();
            names = {L"msyh.ttc", L"msjh.ttc", L"YuGothR.ttc", L"msgothic.ttc", L"simsun.ttc"};
            if (PRIMARYLANGID(lang) == LANG_JAPANESE) std::swap(names[0], names[2]);
            else if (PRIMARYLANGID(lang) == LANG_CHINESE && SUBLANGID(lang) != SUBLANG_CHINESE_SIMPLIFIED) std::swap(names[0], names[1]);
        }
    }
    wchar_t dir[MAX_PATH] = L"C:\\Windows";
    GetWindowsDirectoryW(dir, MAX_PATH);
    for (const wchar_t* n : names) {
        HANDLE f = CreateFileW((std::wstring(dir) + L"\\Fonts\\" + n).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (f == INVALID_HANDLE_VALUE) continue;
        LARGE_INTEGER size = {};
        GetFileSizeEx(f, &size);
        DWORD got = 0;
        if (size.QuadPart > 0 && size.QuadPart < 64 * 1024 * 1024) {
            d.resize(static_cast<size_t>(size.QuadPart));
            if (!ReadFile(f, d.data(), static_cast<DWORD>(d.size()), &got, nullptr) || got != d.size()) d.clear();
        }
        CloseHandle(f);
        if (!d.empty()) break;
    }
    return d;
}
}  // namespace

void need_glyphs(const std::string& text) {
    const char *s = text.c_str(), *end = s + text.size();
    while (s < end) {
        unsigned c = 0;
        s += std::max(1, ImTextCharFromUtf8(&c, s, end));
        if (c < 0x180 || c >= 0xFFFD || (c >= 0xD800 && c < 0xF900)) continue;
        bool have = false;
        for (const ImWchar* r = kTextRanges; r[0]; r += 2) have |= c >= r[0] && c <= r[1];
        if (have) continue;
        if (g_extra.empty()) g_extra.resize(0x10000);
        if (g_extra[c] || g_extra_count >= 2500) continue;  // bounded, so the font texture stays small
        g_extra[c] = true;
        g_extra_count++;
        g_stale = true;
    }
}

bool fonts_stale() { return g_stale; }

void apply_theme(float scale) {
    g_stale = false;
    g_scale = scale;
    BOOL anim = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &anim, 0);
    g_reduce_motion = !anim;

    ImFontAtlas* fa = ImGui::GetIO().Fonts;
    fa->Clear();
    static std::vector<ImWchar> extra[kFallbacks];  // code ranges per font; must live until the fonts are built
    for (auto& e : extra) e.clear();
    for (size_t i = 0; i < g_extra.size(); i++) {
        if (!g_extra[i]) continue;
        const ImWchar c = static_cast<ImWchar>(i);
        for (const Script& sc : kScripts) {
            if (c < sc.from || c > sc.to) continue;
            auto& e = extra[sc.font];
            if (!e.empty() && e.back() == c - 1) e.back() = c;
            else { e.push_back(c); e.push_back(c); }
        }
    }
    for (auto& e : extra) e.push_back(0);
    static const ImWchar num_ranges[] = {0x0020, 0x007E, 0x00B5, 0x00B5, 0x2013, 0x2013, 0x2212, 0x2212, 0};
    static const ImWchar icon_ranges[] = {0xE700, 0xF8FF, 0};
    // Inter (SIL OFL), embedded: the closest free relative of Apple's system font. Its digits are
    // mapped to tabular forms (assets/make_fonts.py), so live numbers do not jitter.
    auto add = [&](int res, float size, const ImWchar* ranges) -> ImFont* {
        ImFontConfig c;
        c.FontDataOwnedByAtlas = false;
        c.OversampleH = 3;
        c.OversampleV = 2;
        HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(res), MAKEINTRESOURCEW(10) /*RT_RCDATA*/);
        HGLOBAL g = r ? LoadResource(nullptr, r) : nullptr;
        if (void* data = g ? LockResource(g) : nullptr) return fa->AddFontFromMemoryTTF(data, static_cast<int>(SizeofResource(nullptr, r)), snap(size * scale), &c, ranges);
        c.SizePixels = snap(size * scale);
        return fa->AddFontDefault(&c);
    };
    auto text_font = [&](int res, float size) {
        ImFont* f = add(res, size, kTextRanges);
        for (int k = 0; k < kFallbacks; k++) {
            if (extra[k].size() < 2 || fallback_font(k).empty()) continue;
            const std::vector<char>& data = fallback_font(k);
            ImFontConfig c;
            c.MergeMode = true;
            fa->AddFontFromMemoryTTF(const_cast<char*>(data.data()), static_cast<int>(data.size()), snap(size * scale), &c, extra[k].data());
            fa->ConfigData.back().FontDataOwnedByAtlas = false;  // ours: shared by all sizes, and not the atlas' to free
        }
        return f;
    };
    g_body = text_font(IDR_FONT_REGULAR, 16.0f);  // first font = ImGui default
    g_small = text_font(IDR_FONT_REGULAR, 14.5f);
    g_semibold = text_font(IDR_FONT_SEMIBOLD, 16.0f);
    g_title = text_font(IDR_FONT_DISPLAY, 26.0f);
    g_num_xl = add(IDR_FONT_DISPLAY, 70.0f, num_ranges);
    g_num_l = add(IDR_FONT_DISPLAY, 30.0f, num_ranges);
    g_num_m = add(IDR_FONT_MEDIUM, 18.0f, num_ranges);
    // Icon font: icons merged into a text font so a valid fallback glyph exists.
    g_icons = add(IDR_FONT_REGULAR, 16.0f, num_ranges);
    wchar_t windir[MAX_PATH] = L"C:\\Windows";
    GetWindowsDirectoryW(windir, MAX_PATH);
    for (const wchar_t* name : {L"\\Fonts\\SegoeIcons.ttf", L"\\Fonts\\segmdl2.ttf"}) {
        const std::wstring w = std::wstring(windir) + name;
        if (GetFileAttributesW(w.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        char path[MAX_PATH * 3];
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, path, sizeof path, nullptr, nullptr);
        ImFontConfig c;
        c.MergeMode = true;
        fa->AddFontFromFileTTF(path, snap(16.0f * scale), &c, icon_ranges);
        break;
    }

    ImGuiStyle& s = ImGui::GetStyle();
    s = ImGuiStyle();
    s.WindowRounding = s.ChildRounding = 0;
    s.FrameRounding = 18;
    s.PopupRounding = 18;
    s.GrabRounding = 8;
    s.ScrollbarRounding = 8;
    s.WindowBorderSize = s.ChildBorderSize = s.FrameBorderSize = s.PopupBorderSize = 0;
    s.WindowPadding = ImVec2(8, 8);
    s.FramePadding = ImVec2(12, 8);
    s.ItemSpacing = ImVec2(8, 8);
    s.ScrollbarSize = 8;
    s.GrabMinSize = 24;
    s.DisabledAlpha = 0.45f;
    s.ScaleAllSizes(scale);
}

// ================================================================ glass
static ImU32 white(float a) { return IM_COL32(255, 255, 255, static_cast<int>(a * 255)); }

void glass(ImVec2 a, ImVec2 b, float radius, Glass kind, float opacity) {
    glass::Style s;
    switch (kind) {
        case Glass::Panel:
            s.tint = g_dark ? white(0.055f) : white(0.42f);
            s.rim = g_dark ? 0.30f : 0.85f;
            s.shadow = g_dark ? 0.22f : 0.055f;
            s.shadow_size = 18;
            break;
        case Glass::Pill:
            s.tint = g_dark ? white(0.15f) : white(0.86f);
            s.rim = g_dark ? 0.42f : 0.9f;
            s.shadow = g_dark ? 0.26f : 0.13f;
            s.shadow_size = 7;
            s.bezel = 8;
            break;
        case Glass::Lens:
            s.tint = white(g_dark ? 0.02f : 0.04f);
            s.rim = g_dark ? 0.75f : 0.9f;
            s.shadow = 0;
            s.shadow_size = 1;
            s.refraction = 7;
            s.bezel = 7;
            s.blur = 0;
            s.recapture = true;
            break;
        case Glass::Accent:
            s.tint = alpha(col::accent, g_dark ? 0.94f : 0.95f);
            s.rim = 0.55f;
            s.shadow = 0.20f;
            s.shadow_size = 12;
            break;
    }
    glass::panel(ImGui::GetWindowDrawList(), a, b, radius, s, S(), opacity * ImGui::GetStyle().Alpha);
}

void popup_glass() {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetWindowPos(), z = ImGui::GetWindowSize();
    glass::Style s;
    s.tint = g_dark ? IM_COL32(34, 37, 43, 196) : IM_COL32(250, 251, 253, 190);
    s.refraction = 26;
    s.bezel = 22;
    s.rim = g_dark ? 0.42f : 0.9f;
    s.shadow = g_dark ? 0.42f : 0.22f;
    s.shadow_size = 26;
    s.recapture = true;
    dl->PushClipRectFullScreen();
    glass::panel(dl, p, ImVec2(p.x + z.x, p.y + z.y), ImGui::GetStyle().PopupRounding, s, S(), ImGui::GetStyle().Alpha);
    dl->PopClipRect();
}

void logo(ImVec2 c, float size, ImU32 color) {
    // Same shape as assets/make_icon.py: a disc cut by one leaning line, its halves slipped by one step.
    constexpr float lean = 0.42f, gap = 0.085f, slip = 0.13f, r = 0.70f;
    const float k = size / (2 * (r + slip)), len = std::sqrt(1 + lean * lean), n = std::atan2(lean, 1.0f);
    const float h = std::acos((lean * slip - gap) / len / r);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (int half = 0; half < 2; half++) {
        const float turn = half * IM_PI;
        dl->PathArcTo(ImVec2(c.x, c.y + (half ? slip : -slip) * k), r * k, n + h + turn, n + 2 * IM_PI - h + turn, 40);
        dl->PathFillConvex(color);
    }
}

// ================================================================ drawing helpers
ImVec2 measure(ImFont* f, const char* s) { return f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, s); }

void text_at(ImVec2 p, ImFont* f, ImU32 c, const char* s) {
    ImGui::GetWindowDrawList()->AddText(f, f->FontSize, ImVec2(snap(p.x), snap(p.y)), c, s);
}

float text_fit(ImVec2 p, float max_w, ImFont* f, ImU32 c, const char* s) {
    const float w = measure(f, s).x;
    if (w <= max_w) { text_at(p, f, c, s); return w; }
    const char* dots = "...";
    const float dw = measure(f, dots).x;
    const char* rest = nullptr;
    if (max_w <= dw) return 0;
    f->CalcTextSizeA(f->FontSize, max_w - dw, 0, s, nullptr, &rest);
    std::string t(s, rest);
    while (!t.empty() && t.back() == ' ') t.pop_back();
    t += dots;
    text_at(p, f, c, t.c_str());
    return measure(f, t.c_str()).x;
}

void hline(ImVec2 p, float w, ImU32 c) {
    const float y = snap(p.y);
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x, y), ImVec2(p.x + w, y + std::max(1.0f, std::floor(S()))), c);
}

// ================================================================ buttons
float button_width(const char* glyph, const char* label) {
    if (!label) return 36 * S();
    return snap(measure(g_semibold, label).x + (glyph ? 24 * S() : 0) + 32 * S());
}

bool Button(const char* id, const char* glyph, const char* label, Kind kind, ImVec2 size, bool enabled) {
    if (size.x <= 0) size.x = button_width(glyph, label);
    if (size.y <= 0) size.y = 36 * S();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::BeginDisabled(!enabled);
    const bool pressed = ImGui::InvisibleButton(id, size);
    const bool held = ImGui::IsItemActive();
    const float t = hover_t(ImGui::IsItemHovered());
    ImU32 bg = 0, ink = col::text;
    switch (kind) {
        case Kind::Primary: bg = alpha(white(1), g_dark ? 0.16f * t : 0.12f * t); ink = col::accent_ink; break;
        case Kind::Plain: bg = mix(col::surface, col::surface_hi, t); break;
        case Kind::Ghost: bg = alpha(col::veil, 0.08f * t); ink = mix(alpha(col::text, 0.85f), col::text, t); break;
        case Kind::Danger: bg = alpha(col::error, 0.14f + 0.09f * t); ink = col::error; break;
    }
    if (!enabled) { bg = kind == Kind::Ghost ? 0 : col::surface; ink = col::faint; }
    if (held && enabled) bg = alpha(bg, 0.75f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float round = std::min(size.x, size.y) * 0.5f;
    if (kind == Kind::Primary && enabled) glass(p, ImVec2(p.x + size.x, p.y + size.y), round, Glass::Accent);
    if (bg & IM_COL32_A_MASK) dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), bg, round);
    const float cy = p.y + size.y * 0.5f;
    if (!label) draw_icon(ImVec2(p.x + size.x * 0.5f, cy), glyph, ink);
    else {
        const ImVec2 ts = measure(g_semibold, label);
        const float gw = glyph ? 24 * S() : 0;
        float x = p.x + (size.x - ts.x - gw) * 0.5f;
        if (glyph) draw_icon(ImVec2(x + 8 * S(), cy), glyph, ink, 0.95f);
        text_at(ImVec2(x + gw, cy - ts.y * 0.5f - 0.5f * S()), g_semibold, ink, label);
    }
    ImGui::EndDisabled();
    return pressed && enabled;
}

bool MenuButton(const char* id, const char* label, bool open) {
    const ImVec2 ts = measure(g_semibold, label);
    const ImVec2 size(snap(ts.x + 44 * S()), 36 * S());
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(id, size);
    const float t = hover_t(ImGui::IsItemHovered() || open);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), alpha(col::veil, 0.08f * t), size.y * 0.5f);
    text_at(ImVec2(p.x + 12 * S(), p.y + (size.y - ts.y) * 0.5f - 0.5f * S()), g_semibold, col::text, label);
    draw_icon(ImVec2(p.x + size.x - 18 * S(), p.y + size.y * 0.5f + 1 * S()), icon::down, col::dim, 0.62f);
    return pressed;
}

bool Toggle(const char* id, bool* v, bool enabled) {
    const float h = 22 * S(), w = 40 * S();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::BeginDisabled(!enabled);
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(w, h));
    ImGui::EndDisabled();
    const bool hov = ImGui::IsItemHovered();
    if (pressed && enabled) *v = !*v;
    const float t = approach(ImGui::GetItemID() ^ 0x70661eu, *v ? 1.0f : 0.0f);
    ImU32 track = mix(alpha(col::veil, hov ? 0.26f : 0.18f), col::accent, t);
    ImU32 knob = col::knob;
    if (!enabled) { track = col::surface; knob = alpha(col::knob, 0.55f); }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = h * 0.5f;
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), track, r);
    const ImVec2 k(p.x + r + t * (w - h), p.y + r);
    for (int i = 3; i > 0; i--) dl->AddCircleFilled(ImVec2(k.x, k.y + 0.6f * i * S()), r - 2.5f * S() + 0.7f * i * S(), IM_COL32(0, 0, 0, 16));
    dl->AddCircleFilled(k, r - 2.5f * S(), knob);
    return pressed && enabled;
}

bool Segmented(const char* id, int* sel, const char* const* items, int n, float width) {
    ImGui::PushID(id);
    const float h = 34 * S();
    float text_w = 0;
    for (int i = 0; i < n; i++) text_w += measure(g_small, items[i]).x;
    const float w = width > 0 ? width : text_w + n * 26 * S();
    const float pad = (w - text_w) / n;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), col::surface, h * 0.5f);
    // Thumb slides to the selected segment.
    float tx = 0, tw = 0, x = 0;
    for (int i = 0; i < n; i++) {
        const float sw = measure(g_small, items[i]).x + pad;
        if (i == *sel) { tx = x; tw = sw; }
        x += sw;
    }
    const float ax = approach(ImGui::GetID("x"), tx), aw = approach(ImGui::GetID("w"), tw);
    const float m = 3 * S();
    const ImVec2 ta(p.x + ax + m, p.y + m), tb(p.x + ax + aw - m, p.y + h - m);
    if (aw > 2 * m) glass(ta, tb, h * 0.5f, Glass::Pill);
    bool changed = false;
    x = 0;
    for (int i = 0; i < n; i++) {
        const ImVec2 ts = measure(g_small, items[i]);
        const float sw = ts.x + pad;
        ImGui::SetCursorScreenPos(ImVec2(p.x + x, p.y));
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("seg", ImVec2(sw, h)) && *sel != i) { *sel = i; changed = true; }
        const float t = hover_t(ImGui::IsItemHovered());
        ImGui::PopID();
        text_at(ImVec2(p.x + x + (sw - ts.x) * 0.5f, p.y + (h - ts.y) * 0.5f - 0.5f * S()), g_small,
                i == *sel ? col::text : mix(col::dim, col::text, t), items[i]);
        x += sw;
    }
    // A clear lens slides over the labels and bends them at its edges.
    if (aw > 2 * m) glass(ta, tb, h * 0.5f, Glass::Lens);
    ImGui::SetCursorScreenPos(p);
    ImGui::Dummy(ImVec2(w, h));
    ImGui::PopID();
    return changed;
}

bool Tabs(const char* id, int* sel, const char* const* items, int n) {
    ImGui::PushID(id);
    const float h = 34 * S(), gap = 22 * S();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    bool changed = false;
    float x = 0, ux = 0, uw = 0;
    for (int i = 0; i < n; i++) {
        const ImVec2 ts = measure(g_semibold, items[i]);
        ImGui::SetCursorScreenPos(ImVec2(p.x + x - gap * 0.5f, p.y));
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("tab", ImVec2(ts.x + gap, h)) && *sel != i) { *sel = i; changed = true; }
        const float t = hover_t(ImGui::IsItemHovered());
        ImGui::PopID();
        text_at(ImVec2(p.x + x, p.y + (h - ts.y) * 0.5f - 1 * S()), g_semibold, i == *sel ? col::text : mix(col::dim, col::text, t), items[i]);
        if (i == *sel) { ux = x; uw = ts.x; }
        x += ts.x + gap;
    }
    const float ax = approach(ImGui::GetID("x"), ux), aw = approach(ImGui::GetID("w"), uw);
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x + ax, p.y + h - 2 * S()), ImVec2(p.x + ax + aw, p.y + h), col::text, S());
    ImGui::SetCursorScreenPos(p);
    ImGui::Dummy(ImVec2(x - gap, h));
    ImGui::PopID();
    return changed;
}

bool Options(const char* id, int* sel, const Option* items, int n, float width) {
    ImGui::PushID(id);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float pad = 12 * S(), mark = 30 * S(), wrap = width - pad * 2 - mark;
    bool changed = false;
    for (int i = 0; i < n; i++) {
        const ImVec2 ts = measure(g_semibold, items[i].title), ds = measure_wrapped(g_small, items[i].desc, wrap);
        const float h = snap(ts.y + ds.y + 2 * S() + 18 * S());
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("opt", ImVec2(width, h)) && *sel != i) { *sel = i; changed = true; }
        const float t = hover_t(ImGui::IsItemHovered());
        ImGui::PopID();
        const bool on = *sel == i;
        dl->AddRectFilled(p, ImVec2(p.x + width, p.y + h), alpha(col::veil, 0.06f * t + (on ? 0.055f : 0)), 12 * S());
        text_at(ImVec2(p.x + pad, p.y + 8 * S()), g_semibold, col::text, items[i].title);
        dl->AddText(g_small, g_small->FontSize, ImVec2(snap(p.x + pad), snap(p.y + 10 * S() + ts.y)), col::dim, items[i].desc, nullptr, wrap);
        if (on) draw_icon(ImVec2(p.x + width - 20 * S(), p.y + h * 0.5f), icon::check, col::accent, 0.95f);
        ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h + 2 * S()));
    }
    ImGui::Dummy(ImVec2(width, 0));
    ImGui::PopID();
    return changed;
}

bool ListRow(const char* id, const char* title, const char* sub, const char* right, bool selected, bool dot, float width, float height, bool dot_slot) {
    const float h = height > 0 ? height : 34 * S();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(width, h));
    const float t = hover_t(ImGui::IsItemHovered());
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + width, p.y + h), alpha(col::veil, 0.06f * t + (selected ? 0.055f : 0)), 12 * S());
    const float cy = p.y + h * 0.5f, pad = 12 * S();
    float x = p.x + pad, end = p.x + width - pad;
    if (dot) dl->AddCircleFilled(ImVec2(x + 3 * S(), cy), 3 * S(), col::accent);
    if (dot_slot) x += 14 * S();
    const bool off = (ImGui::GetCurrentContext()->CurrentItemFlags & ImGuiItemFlags_Disabled) != 0;
    if (right && *right) {
        const ImVec2 rs = measure(g_small, right);
        text_at(ImVec2(end - rs.x, cy - rs.y * 0.5f), g_small, off ? col::faint : col::dim, right);
        end -= rs.x + 12 * S();
    }
    x += text_fit(ImVec2(x, cy - g_body->FontSize * 0.5f), end - x, g_body, off ? col::faint : col::text, title) + 10 * S();
    if (sub && *sub && end - x > 30 * S()) text_fit(ImVec2(x, cy - g_small->FontSize * 0.5f + 1 * S()), end - x, g_small, col::dim, sub);
    return pressed;
}

// ================================================================ fields
bool NumberField(const char* id, double* v, double step, const char* fmt, const char* unit, float width, bool enabled) {
    ImGui::PushID(id);
    const float h = 36 * S(), bw = 26 * S();
    const ImVec2 p = ImGui::GetCursorScreenPos(), q(p.x + width, p.y + h);
    const ImVec2 us = unit ? measure(g_small, unit) : ImVec2(0, 0);
    const float right = (step > 0 ? bw * 2 + 4 * S() : 10 * S()) + (unit ? us.x + 6 * S() : 0);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool hov = enabled && ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(p, q);
    dl->AddRectFilled(p, q, mix(col::surface, col::surface_hi, approach(ImGui::GetID("bg"), hov ? 1.0f : 0.0f)), h * 0.5f);
    ImGui::BeginDisabled(!enabled);
    ImGui::PushFont(g_num_m);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12 * S(), (h - g_num_m->FontSize) * 0.5f + 1.5f * S()));
    for (int c : {ImGuiCol_FrameBg, ImGuiCol_FrameBgHovered, ImGuiCol_FrameBgActive}) ImGui::PushStyleColor(c, 0u);
    ImGui::SetNextItemWidth(width - right);
    bool changed = ImGui::InputDouble("##v", v, 0, 0, fmt);
    g_committed = ImGui::IsItemDeactivated() && (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter));
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar();
    ImGui::PopFont();
    if (unit) text_at(ImVec2(p.x + width - right, p.y + (h - us.y) * 0.5f), g_small, col::dim, unit);
    if (step > 0) {
        ImGui::PushItemFlag(ImGuiItemFlags_ButtonRepeat, true);
        ImGui::PushItemFlag(ImGuiItemFlags_NoTabStop, true);
        for (int i = 0; i < 2; i++) {
            const ImVec2 b(q.x - bw * (2 - i) - 2 * S(), p.y);
            ImGui::SetCursorScreenPos(b);
            if (ImGui::InvisibleButton(i ? "+" : "-", ImVec2(bw, h))) { *v += i ? step : -step; changed = true; }
            draw_icon(ImVec2(b.x + bw * 0.5f, b.y + h * 0.5f), i ? icon::add : icon::minus, mix(col::faint, col::text, hover_t(ImGui::IsItemHovered())), 0.68f);
        }
        ImGui::PopItemFlag();
        ImGui::PopItemFlag();
    }
    ImGui::EndDisabled();
    ImGui::SetCursorScreenPos(p);
    ImGui::Dummy(ImVec2(width, h));
    ImGui::PopID();
    return changed;
}

bool number_committed() { return g_committed; }

bool TextField(const char* id, char* buf, size_t n, float width, const char* hint) {
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12 * S(), (36 * S() - g_body->FontSize) * 0.5f));
    ImGui::SetNextItemWidth(width);
    const bool r = hint ? ImGui::InputTextWithHint(id, hint, buf, n) : ImGui::InputText(id, buf, n);
    ImGui::PopStyleVar();
    return r;
}

bool Slider(const char* id, float* v, float lo, float hi, float width) {
    const float h = 36 * S(), r = 7 * S();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(id, ImVec2(width, h));
    bool changed = false;
    if (ImGui::IsItemActive()) {
        const float t = std::clamp((ImGui::GetIO().MousePos.x - p.x - r) / (width - 2 * r), 0.0f, 1.0f);
        const float nv = lo + t * (hi - lo);
        changed = nv != *v;
        *v = nv;
    }
    const float t = std::clamp((*v - lo) / (hi - lo), 0.0f, 1.0f), cy = p.y + h * 0.5f, x = p.x + r + t * (width - 2 * r);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(p.x, cy - 2 * S()), ImVec2(p.x + width, cy + 2 * S()), col::surface_hi, 2 * S());
    dl->AddRectFilled(ImVec2(p.x, cy - 2 * S()), ImVec2(x, cy + 2 * S()), col::accent, 2 * S());
    const float kr = r + (1 + hover_t(ImGui::IsItemHovered())) * S();
    for (int i = 3; i > 0; i--) dl->AddCircleFilled(ImVec2(x, cy + 0.6f * i * S()), kr + 0.7f * i * S(), IM_COL32(0, 0, 0, 16));
    dl->AddCircleFilled(ImVec2(x, cy), kr, col::knob);
    return changed;
}

// ================================================================ settings layout
void Heading(const char* t, const char* desc) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    float y = p.y + 20 * S();
    text_at(ImVec2(p.x, y), g_semibold, col::text, t);
    y += g_semibold->FontSize;
    if (desc) {
        const ImVec2 ds = measure_wrapped(g_small, desc, w);
        ImGui::GetWindowDrawList()->AddText(g_small, g_small->FontSize, ImVec2(snap(p.x), snap(y + 2 * S())), col::dim, desc, nullptr, w);
        y += ds.y + 2 * S();
    }
    ImGui::Dummy(ImVec2(w, y - p.y + 4 * S()));
}

void Row(const char* t, const char* desc, float control_w, const std::function<void()>& control, float control_h) {
    if (control_h <= 0) control_h = 36 * S();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x, pad = 13 * S();
    const float wrap = std::max(120 * S(), w - control_w - 28 * S());
    const ImVec2 ts = measure_wrapped(g_body, t, wrap), ds = desc && *desc ? measure_wrapped(g_small, desc, wrap) : ImVec2(0, 0);
    const float text_h = ts.y + (ds.y > 0 ? ds.y + 2 * S() : 0);
    const float h = snap(std::max(text_h, control_h) + pad * 2);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float ty = p.y + (h - text_h) * 0.5f;
    dl->AddText(g_body, g_body->FontSize, ImVec2(snap(p.x), snap(ty)), col::text, t, nullptr, wrap);
    if (ds.y > 0) dl->AddText(g_small, g_small->FontSize, ImVec2(snap(p.x), snap(ty + ts.y + 2 * S())), col::dim, desc, nullptr, wrap);
    ImGui::SetCursorScreenPos(ImVec2(snap(p.x + w - control_w), snap(p.y + (h - control_h) * 0.5f)));
    ImGui::PushID(t);
    control();
    ImGui::PopID();
    hline(ImVec2(p.x, p.y + h), w);
    ImGui::SetCursorScreenPos(p);
    ImGui::Dummy(ImVec2(w, h + S() - ImGui::GetStyle().ItemSpacing.y));
}

void Note(int severity, const char* text) {
    const ImU32 c = severity == 2 ? col::error : severity == 1 ? col::warn : col::dim;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x, ix = 26 * S();
    const ImVec2 ts = measure_wrapped(g_small, text, w - ix);
    draw_icon(ImVec2(p.x + 8 * S(), p.y + g_small->FontSize * 0.5f + S()), severity ? icon::warning : icon::info, c, 0.9f);
    ImGui::GetWindowDrawList()->AddText(g_small, g_small->FontSize, ImVec2(snap(p.x + ix), snap(p.y)), severity ? col::text : col::dim, text, nullptr, w - ix);
    ImGui::Dummy(ImVec2(w, ts.y));
}

void Dim(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    ImGui::PushFont(g_small);
    ImGui::PushStyleColor(ImGuiCol_Text, col::dim);
    ImGui::PushTextWrapPos(0);
    ImGui::TextV(fmt, ap);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
    ImGui::PopFont();
    va_end(ap);
}

void Tip(const char* text) {
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_NoSharedDelay | ImGuiHoveredFlags_AllowWhenDisabled)) return;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12 * S(), 9 * S()));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8 * S());
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 12 * S());
    if (ImGui::BeginTooltip()) {
        popup_glass();
        ImGui::PushFont(g_small);
        ImGui::PushTextWrapPos(300 * S());
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::PopFont();
        ImGui::EndTooltip();
    }
    ImGui::PopStyleVar(3);
}

}  // namespace cadence::ui
