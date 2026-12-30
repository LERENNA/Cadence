// Fluent-style (Windows 11 dark) widgets drawn with Dear ImGui, for the Cadence 2 UI.
#pragma once
#include "imgui.h"

namespace cadence::ui {

// Palette
namespace col {
constexpr ImU32 bg = IM_COL32(32, 32, 32, 255);          // window
constexpr ImU32 card = IM_COL32(43, 43, 43, 255);        // settings cards / graph panel
constexpr ImU32 control = IM_COL32(45, 45, 45, 255);     // buttons, boxes
constexpr ImU32 control_hover = IM_COL32(52, 52, 52, 255);
constexpr ImU32 control_down = IM_COL32(39, 39, 39, 255);
constexpr ImU32 control_on = IM_COL32(62, 62, 62, 255);  // toggled icon button
constexpr ImU32 border = IM_COL32(58, 58, 58, 255);
constexpr ImU32 divider = IM_COL32(48, 48, 48, 255);
constexpr ImU32 text = IM_COL32(255, 255, 255, 255);
constexpr ImU32 text_dim = IM_COL32(160, 160, 160, 255);
constexpr ImU32 accent = IM_COL32(52, 211, 153, 255);    // mint (framepacer-like)
constexpr ImU32 accent_fill = IM_COL32(52, 211, 153, 60);
constexpr ImU32 accent_text = IM_COL32(16, 24, 20, 255);
constexpr ImU32 idle_line = IM_COL32(150, 150, 150, 255);
constexpr ImU32 idle_fill = IM_COL32(150, 150, 150, 40);
constexpr ImU32 display = IM_COL32(245, 166, 80, 230);
constexpr ImU32 latency = IM_COL32(96, 165, 250, 230);
constexpr ImU32 warn = IM_COL32(252, 196, 25, 255);
constexpr ImU32 error = IM_COL32(255, 99, 99, 255);
constexpr ImU32 grid = IM_COL32(255, 255, 255, 14);
}  // namespace col

// Segoe Fluent Icons / MDL2 code points (UTF-8)
namespace icon {
constexpr const char* menu = "\xEE\x9C\x80";        // E700
constexpr const char* pin = "\xEE\x9C\x98";         // E718
constexpr const char* unpin = "\xEE\x9D\xBA";       // E77A
constexpr const char* back = "\xEE\x9C\xAB";        // E72B
constexpr const char* add = "\xEE\x9C\x90";         // E710
constexpr const char* del = "\xEE\x9D\x8D";         // E74D
constexpr const char* play = "\xEE\x9D\xA8";        // E768
constexpr const char* stop = "\xEE\x9C\x9A";        // E71A
constexpr const char* refresh = "\xEE\x9C\xAC";     // E72C
constexpr const char* down = "\xEE\x9C\x8D";        // E70D
constexpr const char* up = "\xEE\x9C\x8E";          // E70E
constexpr const char* right = "\xEE\x9D\xAC";       // E76C
constexpr const char* folder = "\xEE\xA3\xA5";      // E8E5
constexpr const char* import_ = "\xEE\xA2\xB5";     // E8B5
constexpr const char* export_ = "\xEE\xB7\xA1";     // EDE1
constexpr const char* record = "\xEE\x9F\x88";      // E7C8
constexpr const char* game = "\xEE\x9F\xBC";        // E7FC
constexpr const char* info = "\xEE\xA5\x86";        // E946
constexpr const char* warning = "\xEE\x9E\xBA";     // E7BA
constexpr const char* monitor = "\xEE\x9F\xB4";     // E7F4
constexpr const char* shield = "\xEE\xA0\xBD";      // E83D
constexpr const char* link = "\xEE\x9C\x9B";        // E71B
constexpr const char* check = "\xEE\xA3\xBB";       // E8FB
}  // namespace icon

void apply_theme(float scale);
float S();  // current UI scale

// Square icon button (glyph from the icon font). `on` draws the toggled state.
bool IconButton(const char* id, const char* glyph, bool on = false, const char* tip = nullptr);
// Square button with a drawn Windows logo (no reliable glyph in the icon fonts).
bool WindowsButton(const char* id, bool on, const char* tip);
// Standard / accent buttons.
bool Button(const char* label, float width = 0, bool enabled = true);
bool AccentButton(const char* label, float width = 0, bool enabled = true);
// Flat text button (link style) with an optional trailing chevron.
bool LinkButton(const char* label, bool chevron = true);
// Fluent toggle switch (no label). Returns true when toggled.
bool Toggle(const char* id, bool* v, bool enabled = true);
// Segmented control. Returns true when the selection changed.
bool Segmented(const char* id, int* sel, const char* const* items, int n, float width = 0);
// Chip used as a graph legend toggle.
bool LegendChip(const char* label, ImU32 color, bool* on);

// Settings card: title + description on the left, a control on the right.
// Usage: if (CardRow("Title", "Description", width_of_control)) { ...control...; } EndCardRow();
void BeginCardRow(const char* title, const char* desc, float control_width);
void EndCardRow();
// Plain card container for free-form content.
void BeginCard(const char* id);
void EndCard();
// Section header (small, dim, semibold).
void SectionHeader(const char* text);
// InfoBar (severity 0 info, 1 warning, 2 error).
void InfoBar(int severity, const char* text);
// Small helper: dim text.
void TextDim(const char* fmt, ...);
void HelpTip(const char* text);

ImFont* semibold();
ImFont* large();
ImFont* icons();

}  // namespace cadence::ui
