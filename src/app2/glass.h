// GPU glass: panels that blur and refract what is behind them, drawn between Dear ImGui commands.
// The window itself is translucent; Windows supplies the blurred desktop (acrylic) underneath.
#pragma once
#include <d3d11.h>
#include "imgui.h"

namespace cadence::glass {

struct Style {
    ImU32 tint = 0;           // laid over the blurred backdrop
    float refraction = 10;    // how far the edge bends the backdrop, px at 100 %
    float bezel = 14;         // width of the bent edge, px at 100 %
    float rim = 0.6f;         // strength of the edge highlight
    float shadow = 0.25f;     // strength of the drop shadow
    float shadow_size = 16;   // px at 100 %
    float blur = 1;           // 1 = frosted, 0 = clear lens
    bool recapture = false;   // see content drawn so far (menus, lenses) instead of only the background
};

bool init(ID3D11Device* dev, ID3D11DeviceContext* ctx);
void shutdown();
void begin_frame(ID3D11RenderTargetView* target);

// Queue drawing into a draw list. Coordinates are pixels, like everything in ImGui here.
void panel(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius, const Style& s, float scale, float opacity = 1);
// Window background: base colour with alpha, plus soft light.
void ambient(ImDrawList* dl, ImVec2 size, ImU32 base, bool dark, float scale);

}  // namespace cadence::glass
