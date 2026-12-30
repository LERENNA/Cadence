#include "widgets.h"
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <string>
#include "imgui_internal.h"

namespace cadence::ui {

namespace {
float g_scale = 1.0f;
ImFont* g_semibold = nullptr;
ImFont* g_large = nullptr;
ImFont* g_icons = nullptr;

ImVec4 v4(ImU32 c) { return ImGui::ColorConvertU32ToFloat4(c); }

// Hover/press colour for custom-drawn controls.
ImU32 control_color(bool hovered, bool held, bool on) {
    if (held) return col::control_down;
    if (on) return hovered ? IM_COL32(70, 70, 70, 255) : col::control_on;
    return hovered ? col::control_hover : col::control;
}
}  // namespace

float S() { return g_scale; }
ImFont* semibold() { return g_semibold ? g_semibold : ImGui::GetFont(); }
ImFont* large() { return g_large ? g_large : ImGui::GetFont(); }
ImFont* icons() { return g_icons ? g_icons : ImGui::GetFont(); }

void apply_theme(float scale) {
    g_scale = scale;
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();
    // Segoe UI (+ semibold) with the Fluent icon font merged in, so icons sit inline with text.
    std::string windir = "C:\\Windows";
    if (const char* w = std::getenv("WINDIR")) windir = w;
    auto font_path = [&](const char* f) { return windir + "\\Fonts\\" + f; };
    auto exists = [](const std::string& p) { FILE* f = std::fopen(p.c_str(), "rb"); if (f) std::fclose(f); return f != nullptr; };
    const float base = 15.0f * scale;
    static const ImWchar icon_ranges[] = {0xE700, 0xF8FF, 0};
    // Latin + the few symbols the UI uses: bullets/dashes, arrows, superscripts, "●".
    static const ImWchar text_ranges[] = {0x0020, 0x00FF, 0x2010, 0x2027, 0x2190, 0x2193, 0x25CF, 0x25CF, 0};
    const std::string icon_file = exists(font_path("SegoeIcons.ttf")) ? font_path("SegoeIcons.ttf") : font_path("segmdl2.ttf");
    const bool have_icons = exists(icon_file);
    auto add = [&](const char* file, float size) -> ImFont* {
        const std::string path = font_path(file);
        ImFont* f = exists(path) ? io.Fonts->AddFontFromFileTTF(path.c_str(), size, nullptr, text_ranges) : io.Fonts->AddFontDefault();
        if (have_icons) {
            ImFontConfig cfg;
            cfg.MergeMode = true;
            cfg.GlyphOffset = ImVec2(0, 2.0f * scale);
            io.Fonts->AddFontFromFileTTF(icon_file.c_str(), size * 0.95f, &cfg, icon_ranges);
        }
        return f;
    };
    add("segoeui.ttf", base);                  // default font (first added)
    g_semibold = add("seguisb.ttf", base);
    g_large = add("seguisb.ttf", 20.0f * scale);
    // Icon-only font for icon buttons. It has no '?' glyph, so give it a regular text font
    // underneath (merge the icons into a copy of Segoe UI) to keep a valid fallback glyph.
    g_icons = nullptr;
    if (have_icons) {
        const std::string text = font_path("segoeui.ttf");
        g_icons = exists(text) ? io.Fonts->AddFontFromFileTTF(text.c_str(), 16.0f * scale) : io.Fonts->AddFontDefault();
        ImFontConfig cfg;
        cfg.MergeMode = true;
        io.Fonts->AddFontFromFileTTF(icon_file.c_str(), 16.0f * scale, &cfg, icon_ranges);
    }

    ImGuiStyle& s = ImGui::GetStyle();
    s = ImGuiStyle();
    ImGui::StyleColorsDark(&s);
    s.WindowRounding = 0;
    s.ChildRounding = 7;
    s.FrameRounding = 5;
    s.PopupRounding = 7;
    s.GrabRounding = 5;
    s.ScrollbarRounding = 6;
    s.WindowBorderSize = 0;
    s.ChildBorderSize = 1;
    s.FrameBorderSize = 1;
    s.PopupBorderSize = 1;
    s.FramePadding = ImVec2(10, 6);
    s.ItemSpacing = ImVec2(8, 8);
    s.ItemInnerSpacing = ImVec2(8, 6);
    s.WindowPadding = ImVec2(14, 12);
    s.ScrollbarSize = 10;
    s.GrabMinSize = 14;
    ImVec4* c = s.Colors;
    c[ImGuiCol_WindowBg] = v4(col::bg);
    c[ImGuiCol_ChildBg] = v4(col::card);
    c[ImGuiCol_PopupBg] = ImVec4(0.17f, 0.17f, 0.17f, 0.98f);
    c[ImGuiCol_Border] = v4(col::border);
    c[ImGuiCol_Text] = v4(col::text);
    c[ImGuiCol_TextDisabled] = v4(col::text_dim);
    c[ImGuiCol_FrameBg] = v4(col::control);
    c[ImGuiCol_FrameBgHovered] = v4(col::control_hover);
    c[ImGuiCol_FrameBgActive] = v4(col::control_down);
    c[ImGuiCol_Button] = v4(col::control);
    c[ImGuiCol_ButtonHovered] = v4(col::control_hover);
    c[ImGuiCol_ButtonActive] = v4(col::control_down);
    c[ImGuiCol_Header] = v4(col::control_on);
    c[ImGuiCol_HeaderHovered] = v4(col::control_hover);
    c[ImGuiCol_HeaderActive] = v4(col::control_down);
    c[ImGuiCol_CheckMark] = v4(col::accent);
    c[ImGuiCol_SliderGrab] = v4(col::accent);
    c[ImGuiCol_SliderGrabActive] = v4(col::accent);
    c[ImGuiCol_Separator] = v4(col::divider);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(1, 1, 1, 0.18f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(1, 1, 1, 0.28f);
    c[ImGuiCol_ScrollbarGrabActive] = ImVec4(1, 1, 1, 0.35f);
    c[ImGuiCol_TextSelectedBg] = ImVec4(0.2f, 0.83f, 0.6f, 0.35f);
    c[ImGuiCol_NavHighlight] = v4(col::accent);
    c[ImGuiCol_TableHeaderBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableBorderLight] = v4(col::divider);
    c[ImGuiCol_TableBorderStrong] = v4(col::divider);
    s.ScaleAllSizes(scale);
}

// ---------------------------------------------------------------- buttons
static bool square_button(const char* id, bool on, const char* tip, ImVec2& out_min, ImVec2& out_max) {
    const float h = ImGui::GetFrameHeight() + 4 * S();
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool pressed = ImGui::InvisibleButton(id, ImVec2(h + 4 * S(), h));
    bool hov = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
    out_min = p;
    out_max = ImVec2(p.x + h + 4 * S(), p.y + h);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(out_min, out_max, control_color(hov, held, on), 5 * S());
    dl->AddRect(out_min, out_max, col::border, 5 * S());
    if (tip && hov) ImGui::SetTooltip("%s", tip);
    return pressed;
}

bool IconButton(const char* id, const char* glyph, bool on, const char* tip) {
    ImVec2 a, b;
    bool r = square_button(id, on, tip, a, b);
    ImFont* f = icons();
    ImVec2 ts = f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, glyph);
    ImGui::GetWindowDrawList()->AddText(f, f->FontSize, ImVec2((a.x + b.x - ts.x) * 0.5f, (a.y + b.y - ts.y) * 0.5f),
                                        on ? col::text : IM_COL32(225, 225, 225, 255), glyph);
    return r;
}

bool WindowsButton(const char* id, bool on, const char* tip) {
    ImVec2 a, b;
    bool r = square_button(id, on, tip, a, b);
    const float q = 6.0f * S(), gap = 1.5f * S();
    ImVec2 c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
    ImU32 cl = on ? col::accent : IM_COL32(225, 225, 225, 255);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(c.x - q - gap, c.y - q - gap), ImVec2(c.x - gap, c.y - gap), cl);
    dl->AddRectFilled(ImVec2(c.x + gap, c.y - q - gap), ImVec2(c.x + q + gap, c.y - gap), cl);
    dl->AddRectFilled(ImVec2(c.x - q - gap, c.y + gap), ImVec2(c.x - gap, c.y + q + gap), cl);
    dl->AddRectFilled(ImVec2(c.x + gap, c.y + gap), ImVec2(c.x + q + gap, c.y + q + gap), cl);
    return r;
}

static bool text_button(const char* label, float width, bool enabled, bool accent) {
    ImGui::BeginDisabled(!enabled);
    const float h = ImGui::GetFrameHeight() + 4 * S();
    ImVec2 ts = ImGui::CalcTextSize(label, nullptr, true);
    float w = width > 0 ? width : ts.x + 28 * S();
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool pressed = ImGui::InvisibleButton(label, ImVec2(w, h));
    bool hov = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
    ImU32 bgc, txt;
    if (accent) {
        bgc = held ? IM_COL32(40, 170, 125, 255) : hov ? IM_COL32(72, 222, 168, 255) : col::accent;
        txt = col::accent_text;
    } else {
        bgc = control_color(hov, held, false);
        txt = col::text;
    }
    if (!enabled) { bgc = IM_COL32(40, 40, 40, 255); txt = col::text_dim; }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), bgc, 5 * S());
    if (!accent) dl->AddRect(p, ImVec2(p.x + w, p.y + h), col::border, 5 * S());
    const char* end = ImGui::FindRenderedTextEnd(label);
    dl->AddText(ImVec2(p.x + (w - ts.x) * 0.5f, p.y + (h - ts.y) * 0.5f), txt, label, end);
    ImGui::EndDisabled();
    return pressed && enabled;
}

bool Button(const char* label, float width, bool enabled) { return text_button(label, width, enabled, false); }
bool AccentButton(const char* label, float width, bool enabled) { return text_button(label, width, enabled, true); }

bool LinkButton(const char* label, bool chevron) {
    ImVec2 ts = ImGui::CalcTextSize(label, nullptr, true);
    ImFont* f = icons();
    float cw = chevron ? f->FontSize + 4 * S() : 0;
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool pressed = ImGui::InvisibleButton(label, ImVec2(ts.x + cw + 8 * S(), ts.y + 6 * S()));
    bool hov = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (hov) dl->AddRectFilled(p, ImVec2(p.x + ts.x + cw + 8 * S(), p.y + ts.y + 6 * S()), IM_COL32(255, 255, 255, 16), 4 * S());
    dl->AddText(ImVec2(p.x + 4 * S(), p.y + 3 * S()), col::text, label, ImGui::FindRenderedTextEnd(label));
    if (chevron) dl->AddText(f, f->FontSize * 0.7f, ImVec2(p.x + ts.x + 8 * S(), p.y + 5 * S()), col::text_dim, icon::down);
    return pressed;
}

bool Toggle(const char* id, bool* v, bool enabled) {
    const float h = 20 * S(), w = 40 * S();
    ImVec2 p = ImGui::GetCursorScreenPos();
    p.y += (ImGui::GetFrameHeight() - h) * 0.5f;
    ImGui::BeginDisabled(!enabled);
    bool pressed = ImGui::InvisibleButton(id, ImVec2(w, ImGui::GetFrameHeight()));
    ImGui::EndDisabled();
    bool hov = ImGui::IsItemHovered();
    if (pressed && enabled) *v = !*v;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float r = h * 0.5f;
    if (*v) {
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), enabled ? (hov ? IM_COL32(72, 222, 168, 255) : col::accent) : IM_COL32(80, 80, 80, 255), r);
        dl->AddCircleFilled(ImVec2(p.x + w - r, p.y + r), r - 4.5f * S(), col::accent_text);
    } else {
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), hov ? IM_COL32(255, 255, 255, 14) : IM_COL32(0, 0, 0, 40), r);
        dl->AddRect(p, ImVec2(p.x + w, p.y + h), IM_COL32(160, 160, 160, 255), r, 0, 1.2f * S());
        dl->AddCircleFilled(ImVec2(p.x + r, p.y + r), r - 5.5f * S(), IM_COL32(200, 200, 200, 255));
    }
    return pressed && enabled;
}

bool Segmented(const char* id, int* sel, const char* const* items, int n, float width) {
    ImGui::PushID(id);
    const float h = ImGui::GetFrameHeight() + 2 * S();
    float w = width;
    if (w <= 0) {
        w = 0;
        for (int i = 0; i < n; i++) w += ImGui::CalcTextSize(items[i]).x + 24 * S();
    }
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(28, 28, 28, 255), 6 * S());
    dl->AddRect(p, ImVec2(p.x + w, p.y + h), col::border, 6 * S());
    // Segment widths proportional to text so long labels fit.
    float total_text = 0;
    for (int i = 0; i < n; i++) total_text += ImGui::CalcTextSize(items[i]).x;
    const float pad = (w - total_text) / n;
    bool changed = false;
    float x = p.x;
    for (int i = 0; i < n; i++) {
        float sw = ImGui::CalcTextSize(items[i]).x + pad;
        ImGui::SetCursorScreenPos(ImVec2(x, p.y));
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("seg", ImVec2(sw, h))) { if (*sel != i) changed = true; *sel = i; }
        bool hov = ImGui::IsItemHovered();
        ImGui::PopID();
        ImVec2 a(x + 3 * S(), p.y + 3 * S()), b(x + sw - 3 * S(), p.y + h - 3 * S());
        if (*sel == i) {
            dl->AddRectFilled(a, b, IM_COL32(62, 62, 62, 255), 4 * S());
            dl->AddLine(ImVec2(a.x + sw * 0.3f, b.y - 1), ImVec2(b.x - sw * 0.3f, b.y - 1), col::accent, 2.5f * S());
        } else if (hov) {
            dl->AddRectFilled(a, b, IM_COL32(255, 255, 255, 12), 4 * S());
        }
        ImVec2 ts = ImGui::CalcTextSize(items[i]);
        dl->AddText(ImVec2(x + (sw - ts.x) * 0.5f, p.y + (h - ts.y) * 0.5f), *sel == i ? col::text : col::text_dim, items[i]);
        x += sw;
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h));
    ImGui::Dummy(ImVec2(w, 0));
    ImGui::PopID();
    return changed;
}

bool LegendChip(const char* label, ImU32 color, bool* on) {
    ImVec2 ts = ImGui::CalcTextSize(label);
    const float h = ts.y + 8 * S(), dot = 4 * S();
    const float w = ts.x + 26 * S();
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool pressed = ImGui::InvisibleButton(label, ImVec2(w, h));
    if (pressed) *on = !*on;
    bool hov = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), hov ? IM_COL32(255, 255, 255, 18) : IM_COL32(255, 255, 255, 8), h * 0.5f);
    ImVec2 c(p.x + 11 * S(), p.y + h * 0.5f);
    if (*on) dl->AddCircleFilled(c, dot, color);
    else dl->AddCircle(c, dot, IM_COL32(140, 140, 140, 255), 0, 1.2f * S());
    dl->AddText(ImVec2(p.x + 20 * S(), p.y + 4 * S()), *on ? col::text : col::text_dim, label);
    return pressed;
}

// ---------------------------------------------------------------- cards
static float g_row_control_w = 0;
static ImVec2 g_row_start;

void BeginCardRow(const char* title, const char* desc, float control_width) {
    g_row_control_w = control_width;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16 * S(), 12 * S()));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.11f, 0.11f, 0.11f, 1));
    ImGui::BeginChild(title, ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);
    const float avail = ImGui::GetContentRegionAvail().x;
    const float text_w = std::max(80.0f * S(), avail - control_width - 16 * S());
    g_row_start = ImGui::GetCursorPos();
    ImGui::BeginGroup();
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + text_w);
    ImGui::TextUnformatted(title);
    if (desc && *desc) {
        ImGui::PushStyleColor(ImGuiCol_Text, v4(col::text_dim));
        ImGui::PushFont(ImGui::GetFont());
        ImGui::TextWrapped("%s", desc);
        ImGui::PopFont();
        ImGui::PopStyleColor();
    }
    ImGui::PopTextWrapPos();
    ImGui::EndGroup();
    float text_h = ImGui::GetItemRectSize().y;
    // Control column, vertically centred on the text block.
    float ctrl_y = g_row_start.y + std::max(0.0f, (text_h - ImGui::GetFrameHeight()) * 0.5f);
    ImGui::SetCursorPos(ImVec2(g_row_start.x + avail - control_width, ctrl_y));
    ImGui::BeginGroup();
}

void EndCardRow() {
    ImGui::EndGroup();
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    // Windows 11 Settings stacks related cards with a ~3 px gap.
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y + 3 * S());
}

void BeginCard(const char* id) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16 * S(), 12 * S()));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.11f, 0.11f, 0.11f, 1));
    ImGui::BeginChild(id, ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);
}

void EndCard() {
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y + 3 * S());
}

void SectionHeader(const char* text) {
    ImGui::Dummy(ImVec2(0, 14 * S()));
    ImGui::PushFont(semibold());
    ImGui::TextUnformatted(text);
    ImGui::PopFont();
}

void InfoBar(int severity, const char* text) {
    ImU32 stripe = severity == 2 ? col::error : severity == 1 ? col::warn : IM_COL32(96, 165, 250, 255);
    ImU32 bgc = severity == 2 ? IM_COL32(68, 39, 38, 255) : severity == 1 ? IM_COL32(67, 53, 25, 255) : IM_COL32(39, 45, 58, 255);
    const char* glyph = severity == 0 ? icon::info : icon::warning;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = ImGui::GetContentRegionAvail().x;
    ImVec2 p = ImGui::GetCursorScreenPos();
    const float pad = 10 * S(), icon_w = 22 * S();
    ImVec2 ts = ImGui::CalcTextSize(text, nullptr, false, w - pad * 2 - icon_w);
    const float h = ts.y + pad * 1.6f;
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), bgc, 5 * S());
    dl->AddRectFilled(p, ImVec2(p.x + 3 * S(), p.y + h), stripe, 5 * S(), ImDrawFlags_RoundCornersLeft);
    ImFont* f = icons();
    dl->AddText(f, f->FontSize * 0.9f, ImVec2(p.x + pad, p.y + pad * 0.8f - 1 * S()), stripe, glyph);
    ImGui::SetCursorScreenPos(ImVec2(p.x + pad + icon_w, p.y + pad * 0.8f));
    ImGui::PushTextWrapPos(p.x + w - pad - ImGui::GetWindowPos().x + ImGui::GetScrollX());
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h + 6 * S()));
    ImGui::Dummy(ImVec2(w, 0));
}

void TextDim(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    ImGui::PushStyleColor(ImGuiCol_Text, v4(col::text_dim));
    ImGui::TextV(fmt, ap);
    ImGui::PopStyleColor();
    va_end(ap);
}

void HelpTip(const char* text) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

}  // namespace cadence::ui
