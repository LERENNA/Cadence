// Cadence UI toolkit: a small set of flat, animated controls drawn with Dear ImGui.
//
// Conventions: ids are separate from visible labels; every control works with the mouse and the
// keyboard (they are InvisibleButtons underneath, so ImGui draws the focus ring); colours come
// from ui::col only.
#pragma once
#include <functional>
#include <string>
#include <vector>
#include "imgui.h"

namespace cadence::ui {

// Theme colours. They change with set_theme(), so never copy them into constants.
namespace col {
extern ImU32 bg;          // window base (its alpha lets the blurred desktop through)
extern ImU32 veil;        // white (dark theme) or black (light theme), for hover and selection fills
extern ImU32 surface;     // fields, resting buttons
extern ImU32 surface_hi;  // hovered
extern ImU32 line;        // hairlines
extern ImU32 grid;
extern ImU32 text, dim, faint;  // faint: decoration and disabled only
extern ImU32 accent, accent_hi, accent_ink;  // primary action, "on"
extern ImU32 knob;
// Graph series. Checked for lightness, contrast and colour-blind separation (all pairs) in both themes.
extern ImU32 frametime, latency, display;
extern ImU32 warn, error;
}  // namespace col

// Segoe Fluent Icons / MDL2 code points (UTF-8)
namespace icon {
constexpr const char* gear = "\xEE\x9C\x93";        // E713
constexpr const char* pin = "\xEE\x9C\x98";         // E718
constexpr const char* pinned = "\xEE\xA1\x80";      // E840
constexpr const char* back = "\xEE\x9C\xAB";        // E72B
constexpr const char* add = "\xEE\x9C\x90";         // E710
constexpr const char* minus = "\xEE\x9C\xB8";       // E738
constexpr const char* del = "\xEE\x9D\x8D";         // E74D
constexpr const char* play = "\xEE\x9D\xA8";        // E768
constexpr const char* refresh = "\xEE\x9C\xAC";     // E72C
constexpr const char* down = "\xEE\x9C\x8D";        // E70D
constexpr const char* folder = "\xEE\xA0\xB8";      // E838
constexpr const char* import_ = "\xEE\xA2\x96";     // E896 (download)
constexpr const char* export_ = "\xEE\xA2\x98";     // E898 (upload)
constexpr const char* info = "\xEE\xA5\x86";        // E946
constexpr const char* warning = "\xEE\x9E\xBA";     // E7BA
constexpr const char* link = "\xEE\x9C\x9B";        // E71B
constexpr const char* check = "\xEE\x9C\xBE";       // E73E
constexpr const char* search = "\xEE\x9C\xA1";      // E721
constexpr const char* stats = "\xEE\xA7\x92";       // E9D2
constexpr const char* more = "\xEE\x9C\x92";        // E712
constexpr const char* overlay = "\xEE\xB9\x89";     // EE49
constexpr const char* sun = "\xEE\x9C\x86";         // E706
constexpr const char* moon = "\xEE\x9C\x88";        // E708
constexpr const char* win_min = "\xEE\xA4\xA1";     // E921
constexpr const char* win_max = "\xEE\xA4\xA2";     // E922
constexpr const char* win_restore = "\xEE\xA4\xA3"; // E923
constexpr const char* win_close = "\xEE\xA2\xBB";   // E8BB
}  // namespace icon

// (Re)builds fonts and style for a UI scale. Call again when the DPI changes.
void apply_theme(float scale);
// Inter covers Latin only. Text from outside (window titles, paths, Windows' messages) is announced here; characters
// it lacks are then taken from Windows' own fonts. fonts_stale(): call apply_theme() again before the next frame.
void need_glyphs(const std::string& text);
bool fonts_stale();
// translucent: the window lets the desktop show through (needs Windows 11 and transparency effects).
void set_theme(bool dark, bool translucent);
bool dark();
float S();

// ---- animation. Values ease towards their target; begin_frame() resets the "still moving" flag.
void begin_frame();
bool animating();
float approach(ImGuiID id, float target, float speed = 18.0f);
ImU32 mix(ImU32 a, ImU32 b, float t);
ImU32 alpha(ImU32 c, float a);  // multiplies the colour's alpha

// ---- fonts
ImFont* body();
ImFont* small_();
ImFont* semibold();
ImFont* title();
ImFont* icons();
ImFont* num_xl();  // hero readout
ImFont* num_l();   // secondary readouts
ImFont* num_m();   // fields, table values

// ---- drawing helpers (window draw list)
ImVec2 measure(ImFont* f, const char* s);
void text_at(ImVec2 p, ImFont* f, ImU32 c, const char* s);
// Clips with an ellipsis at max_w. Returns the drawn width.
float text_fit(ImVec2 p, float max_w, ImFont* f, ImU32 c, const char* s);
void hline(ImVec2 p, float w, ImU32 c = col::line);
void fill_under(ImDrawList* dl, const std::vector<ImVec2>& pts, float bottom, float ref_y, ImU32 top_col);

// ---- glass (see glass.h)
enum class Glass {
    Panel,   // resting surface on the window background
    Pill,    // small raised surface: selected segment, chips
    Lens,    // clear lens over content that is already drawn
    Accent,  // primary action
};
void glass(ImVec2 a, ImVec2 b, float radius, Glass kind, float opacity = 1);
void popup_glass();  // call right after BeginPopup / BeginPopupModal / BeginTooltip
// The mark: a disc cut by one leaning line, its halves slipped by one step.
void logo(ImVec2 centre, float size, ImU32 color);

// ---- controls
enum class Kind { Primary, Plain, Ghost, Danger };
// glyph may be null; label may be null (icon only). size 0 = automatic.
bool Button(const char* id, const char* glyph, const char* label, Kind kind, ImVec2 size = ImVec2(0, 0), bool enabled = true);
float button_width(const char* glyph, const char* label);
// Ghost button with a trailing chevron that opens a menu.
bool MenuButton(const char* id, const char* label, bool open);
bool Toggle(const char* id, bool* v, bool enabled = true);
bool Segmented(const char* id, int* sel, const char* const* items, int n, float width = 0);
// Text tabs with an underline.
bool Tabs(const char* id, int* sel, const char* const* items, int n);
struct Option { const char* title; const char* desc; };
// Vertical list of choices with descriptions (used in menus and settings).
bool Options(const char* id, int* sel, const Option* items, int n, float width);
// Full-width list row. right/sub may be null. dot = running marker.
bool ListRow(const char* id, const char* title, const char* sub, const char* right, bool selected, bool dot, float width, float height = 0, bool dot_slot = true);
// Number field with a unit and - / + buttons. Returns true when the value changed.
bool NumberField(const char* id, double* v, double step, const char* fmt, const char* unit, float width, bool enabled = true);
// True in the frame Enter was pressed in the last NumberField.
bool number_committed();
bool TextField(const char* id, char* buf, size_t n, float width, const char* hint = nullptr);
bool Slider(const char* id, float* v, float lo, float hi, float width);

// ---- settings layout
void Heading(const char* title, const char* desc = nullptr);
// Title + description on the left, control on the right, hairline below.
void Row(const char* title, const char* desc, float control_w, const std::function<void()>& control, float control_h = 0);
void Note(int severity, const char* text);  // 0 info, 1 warning, 2 error
void Dim(const char* fmt, ...);
void Tip(const char* text);  // tooltip for the previous item

}  // namespace cadence::ui
