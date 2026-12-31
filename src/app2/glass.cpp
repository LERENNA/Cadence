#include "glass.h"
#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <cstring>

#pragma comment(lib, "d3dcompiler.lib")

namespace cadence::glass {
namespace {

const char kShader[] = R"(
cbuffer P : register(b0) {
    float4 rect;    // min.xy, max.xy (px)
    float4 view;    // target size, corner radius, mode (0 panel, 1 ambient)
    float4 tint;    // straight alpha
    float4 a;       // refraction px, bezel px, rim, shadow
    float4 b;       // shadow size px, blur, opacity, px per 100 % px
};
Texture2D blurred : register(t0);
Texture2D sharp : register(t1);
SamplerState smp : register(s0);

struct V { float4 pos : SV_Position; };
V vs(uint id : SV_VertexID) {
    float2 k = float2(id & 1, id >> 1);
    float pad = view.w > 0.5 ? 0 : b.x * 2.5 + 2;
    float2 p = lerp(rect.xy - pad, rect.zw + pad, k);
    V o; o.pos = float4(p / view.xy * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float sd(float2 p, float2 h, float r) { float2 q = abs(p) - h + r; return min(max(q.x, q.y), 0) + length(max(q, 0)) - r; }
float noise(float2 p) { return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715)))) - 0.5; }

struct O { float4 c : SV_Target0; float4 k : SV_Target1; };  // k: how much of the destination is replaced
O ps(V i) {
    O o;
    float2 p = i.pos.xy;
    if (view.w > 0.5) {  // window background
        float2 u = p / view.xy, asp = float2(view.x / view.y, 1);
        float3 c = tint.rgb;
        float g1 = exp(-dot((u - float2(0.12, 0.05)) * asp, (u - float2(0.12, 0.05)) * asp) * 2.6);
        float g2 = exp(-dot((u - float2(0.95, 1.05)) * asp, (u - float2(0.95, 1.05)) * asp) * 1.9);
        c = lerp(c, float3(0.24, 0.84, 0.70), g1 * a.x);
        c = lerp(c, float3(0.36, 0.48, 0.98), g2 * a.y);
        float al = saturate(tint.a + (g1 + g2) * 0.05);
        o.c = float4(c * al + noise(p) / 255.0, al);
        o.k = 1;
        return o;
    }
    float2 c = (rect.xy + rect.zw) * 0.5, h = (rect.zw - rect.xy) * 0.5, q = p - c;
    float r = min(view.z, min(h.x, h.y));
    float d = sd(q, h, r);
    // Outward direction of the nearest edge.
    float2 e = abs(q) - h + r, s = float2(q.x < 0 ? -1 : 1, q.y < 0 ? -1 : 1);
    float2 n = (e.x > 0 && e.y > 0) ? normalize(e) * s : (e.x > e.y ? float2(s.x, 0) : float2(0, s.y));
    float edge = saturate(1 + d / max(a.y, 0.01));
    float2 bend = -n * edge * edge * edge * a.x;
    float3 B; float ba;
    if (b.y > 0.5) { float4 t = blurred.Sample(smp, (p + bend) / view.xy); B = t.rgb; ba = t.a; }
    else {  // clear lens: slight colour split at the edge, like thick glass
        float4 t = sharp.Sample(smp, (p + bend) / view.xy);
        B = float3(sharp.Sample(smp, (p + bend * 1.08) / view.xy).r, t.g, sharp.Sample(smp, (p + bend * 0.92) / view.xy).b); ba = t.a;
    }
    float3 g = tint.rgb * tint.a + B * (1 - tint.a);
    float ga = tint.a + ba * (1 - tint.a);
    // Light from the top left: a thin rim, and a faint glow inside the bezel.
    float lit = pow(abs(dot(n, float2(-0.53, -0.85))), 1.6);
    float rim = smoothstep(-1.9 * b.w, -0.5 * b.w, d) * (0.12 + 0.88 * lit) * a.z;
    rim += pow(edge, 3) * 0.10 * a.z * (0.4 + 0.6 * lit);
    rim = saturate(rim);
    g = lerp(g, 1, rim); ga = lerp(ga, 1, rim);
    g += noise(p) / 255.0;
    float cov = saturate(0.5 - d);
    float sdw = sd(q - float2(0, b.x * 0.35), h, r);
    float sh = a.w * exp(-pow(max(sdw, 0) / max(b.x, 0.01), 2)) * (1 - cov);
    float k = b.z;
    o.c = float4(g * cov, ga * cov + sh) * k;
    o.k = (cov + sh) * k;
    return o;
}

V vfull(uint id : SV_VertexID) { V o; o.pos = float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1); return o; }
float4 down(V i) : SV_Target {
    float2 u = i.pos.xy / view.xy, t = 0.5 / view.xy;
    return (blurred.Sample(smp, u) * 4 + blurred.Sample(smp, u - t) + blurred.Sample(smp, u + t) + blurred.Sample(smp, u + float2(t.x, -t.y)) + blurred.Sample(smp, u - float2(t.x, -t.y))) / 8;
}
float4 up(V i) : SV_Target {
    float2 u = i.pos.xy / view.xy, t = 0.5 / view.xy;
    float4 s = blurred.Sample(smp, u + float2(-t.x * 2, 0)) + blurred.Sample(smp, u + float2(t.x * 2, 0)) + blurred.Sample(smp, u + float2(0, t.y * 2)) + blurred.Sample(smp, u + float2(0, -t.y * 2));
    s += 2 * (blurred.Sample(smp, u + float2(-t.x, t.y)) + blurred.Sample(smp, u + t) + blurred.Sample(smp, u + float2(t.x, -t.y)) + blurred.Sample(smp, u - t));
    return s / 12;
}
)";

template <class T> void drop(T*& p) { if (p) { p->Release(); p = nullptr; } }

struct Constants { float rect[4], view[4], tint[4], a[4], b[4]; };
struct Command { Constants c; int capture; };  // capture: 0 reuse, 1 sharp + blur, 2 sharp only
struct Surface {
    ID3D11Texture2D* tex = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    UINT w = 0, h = 0;
    void release() { drop(srv); drop(rtv); drop(tex); w = h = 0; }
};
constexpr int kLevels = 4;

ID3D11Device* g_dev = nullptr;
ID3D11DeviceContext* g_ctx = nullptr;
ID3D11VertexShader *g_vs = nullptr, *g_vfull = nullptr;
ID3D11PixelShader *g_ps = nullptr, *g_down = nullptr, *g_up = nullptr;
ID3D11Buffer* g_cb = nullptr;
ID3D11BlendState *g_blend = nullptr, *g_copy = nullptr;
ID3D11SamplerState* g_smp = nullptr;
ID3D11RasterizerState* g_raster = nullptr;
ID3D11DepthStencilState* g_depth = nullptr;
ID3D11RenderTargetView* g_target = nullptr;  // not owned
Surface g_sharp, g_mip[kLevels];
UINT g_w = 0, g_h = 0;
bool g_ok = false, g_blur_ready = false, g_sharp_ready = false;

ID3DBlob* compile(const char* entry, const char* profile) {
    ID3DBlob *code = nullptr, *err = nullptr;
    D3DCompile(kShader, sizeof kShader - 1, "glass", nullptr, nullptr, entry, profile, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (err) { OutputDebugStringA(static_cast<const char*>(err->GetBufferPointer())); err->Release(); }
    return code;
}

bool make(Surface& s, UINT w, UINT h, DXGI_FORMAT f) {
    s.release();
    D3D11_TEXTURE2D_DESC d = {};
    d.Width = s.w = std::max(1u, w);
    d.Height = s.h = std::max(1u, h);
    d.MipLevels = d.ArraySize = 1;
    d.Format = f;
    d.SampleDesc.Count = 1;
    d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    return SUCCEEDED(g_dev->CreateTexture2D(&d, nullptr, &s.tex)) && SUCCEEDED(g_dev->CreateRenderTargetView(s.tex, nullptr, &s.rtv)) &&
           SUCCEEDED(g_dev->CreateShaderResourceView(s.tex, nullptr, &s.srv));
}

void set_constants(const Constants& c) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(g_ctx->Map(g_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { memcpy(m.pData, &c, sizeof c); g_ctx->Unmap(g_cb, 0); }
    g_ctx->VSSetConstantBuffers(0, 1, &g_cb);
    g_ctx->PSSetConstantBuffers(0, 1, &g_cb);
}

void set_size(UINT w, UINT h) {
    const D3D11_VIEWPORT v = {0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
    const D3D11_RECT r = {0, 0, static_cast<LONG>(w), static_cast<LONG>(h)};
    g_ctx->RSSetViewports(1, &v);
    g_ctx->RSSetScissorRects(1, &r);
}

void capture(bool blur) {
    ID3D11ShaderResourceView* none[2] = {};
    g_ctx->PSSetShaderResources(0, 2, none);
    g_ctx->OMSetRenderTargets(0, nullptr, nullptr);
    ID3D11Resource* src = nullptr;
    g_target->GetResource(&src);
    g_ctx->CopyResource(g_sharp.tex, src);
    src->Release();
    g_sharp_ready = true;
    if (!blur) return;
    g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g_ctx->VSSetShader(g_vfull, nullptr, 0);
    g_ctx->OMSetBlendState(g_copy, nullptr, 0xffffffff);
    auto pass = [&](const Surface& from, const Surface& to, ID3D11PixelShader* ps) {
        g_ctx->PSSetShaderResources(0, 1, none);
        g_ctx->OMSetRenderTargets(1, &to.rtv, nullptr);
        Constants c = {};
        c.view[0] = static_cast<float>(to.w);
        c.view[1] = static_cast<float>(to.h);
        set_constants(c);
        set_size(to.w, to.h);
        g_ctx->PSSetShader(ps, nullptr, 0);
        g_ctx->PSSetShaderResources(0, 1, &from.srv);
        g_ctx->Draw(3, 0);
    };
    pass(g_sharp, g_mip[0], g_down);
    for (int i = 1; i < kLevels; i++) pass(g_mip[i - 1], g_mip[i], g_down);
    for (int i = kLevels - 1; i > 0; i--) pass(g_mip[i], g_mip[i - 1], g_up);
    g_blur_ready = true;
}

void execute(const ImDrawList*, const ImDrawCmd* cmd) {
    if (!g_ok || !g_target) return;
    const Command& k = *static_cast<const Command*>(cmd->UserCallbackData);
    g_ctx->IASetInputLayout(nullptr);
    g_ctx->RSSetState(g_raster);
    g_ctx->OMSetDepthStencilState(g_depth, 0);
    g_ctx->PSSetSamplers(0, 1, &g_smp);
    const bool panel = k.c.view[3] < 0.5f;
    if (panel) {
        const bool blur = k.c.b[1] > 0.5f;
        if (k.capture || (blur ? !g_blur_ready : !g_sharp_ready)) capture(blur);
    }
    ID3D11ShaderResourceView* none[2] = {};
    g_ctx->PSSetShaderResources(0, 2, none);
    g_ctx->OMSetRenderTargets(1, &g_target, nullptr);
    set_size(g_w, g_h);
    const D3D11_RECT r = {static_cast<LONG>(std::max(0.0f, cmd->ClipRect.x)), static_cast<LONG>(std::max(0.0f, cmd->ClipRect.y)),
                          static_cast<LONG>(cmd->ClipRect.z), static_cast<LONG>(cmd->ClipRect.w)};
    g_ctx->RSSetScissorRects(1, &r);
    ID3D11ShaderResourceView* in[2] = {g_mip[0].srv, g_sharp.srv};
    g_ctx->PSSetShaderResources(0, 2, in);
    set_constants(k.c);
    g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    g_ctx->VSSetShader(g_vs, nullptr, 0);
    g_ctx->PSSetShader(g_ps, nullptr, 0);
    g_ctx->OMSetBlendState(g_blend, nullptr, 0xffffffff);
    g_ctx->Draw(4, 0);
    g_ctx->PSSetShaderResources(0, 2, none);
}

void queue(ImDrawList* dl, const Command& k) {
    dl->AddCallback(execute, const_cast<Command*>(&k), sizeof k);
    dl->AddCallback(ImDrawCallback_ResetRenderState, nullptr);
}

void color(float* f, ImU32 c) { const ImVec4 v = ImGui::ColorConvertU32ToFloat4(c); f[0] = v.x; f[1] = v.y; f[2] = v.z; f[3] = v.w; }

}  // namespace

bool init(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    g_dev = dev;
    g_ctx = ctx;
    ID3DBlob *a = compile("vs", "vs_4_0"), *b = compile("vfull", "vs_4_0"), *c = compile("ps", "ps_4_0"), *d = compile("down", "ps_4_0"), *e = compile("up", "ps_4_0");
    g_ok = a && b && c && d && e && SUCCEEDED(dev->CreateVertexShader(a->GetBufferPointer(), a->GetBufferSize(), nullptr, &g_vs)) &&
           SUCCEEDED(dev->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &g_vfull)) &&
           SUCCEEDED(dev->CreatePixelShader(c->GetBufferPointer(), c->GetBufferSize(), nullptr, &g_ps)) &&
           SUCCEEDED(dev->CreatePixelShader(d->GetBufferPointer(), d->GetBufferSize(), nullptr, &g_down)) &&
           SUCCEEDED(dev->CreatePixelShader(e->GetBufferPointer(), e->GetBufferSize(), nullptr, &g_up));
    for (ID3DBlob* x : {a, b, c, d, e}) if (x) x->Release();
    D3D11_BUFFER_DESC bd = {sizeof(Constants), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
    D3D11_BLEND_DESC bl = {};
    auto& t = bl.RenderTarget[0];
    t.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    g_ok = g_ok && SUCCEEDED(dev->CreateBuffer(&bd, nullptr, &g_cb)) && SUCCEEDED(dev->CreateBlendState(&bl, &g_copy));
    // Dual-source blending: glass replaces what is under it (it has already sampled it), the shadow blends.
    t.BlendEnable = TRUE;
    t.SrcBlend = t.SrcBlendAlpha = D3D11_BLEND_ONE;
    t.DestBlend = D3D11_BLEND_INV_SRC1_COLOR;
    t.DestBlendAlpha = D3D11_BLEND_INV_SRC1_ALPHA;
    t.BlendOp = t.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.ScissorEnable = TRUE;
    rd.DepthClipEnable = TRUE;
    D3D11_DEPTH_STENCIL_DESC dd = {};
    g_ok = g_ok && SUCCEEDED(dev->CreateBlendState(&bl, &g_blend)) && SUCCEEDED(dev->CreateSamplerState(&sd, &g_smp)) &&
           SUCCEEDED(dev->CreateRasterizerState(&rd, &g_raster)) && SUCCEEDED(dev->CreateDepthStencilState(&dd, &g_depth));
    return g_ok;
}

void shutdown() {
    g_ok = false;
    g_sharp.release();
    for (Surface& s : g_mip) s.release();
    drop(g_vs); drop(g_vfull); drop(g_ps); drop(g_down); drop(g_up); drop(g_cb); drop(g_blend); drop(g_copy); drop(g_smp); drop(g_raster); drop(g_depth);
    g_w = g_h = 0;
}

void begin_frame(ID3D11RenderTargetView* target) {
    g_target = target;
    g_blur_ready = g_sharp_ready = false;
    if (!g_ok || !target) return;
    ID3D11Resource* r = nullptr;
    target->GetResource(&r);
    D3D11_TEXTURE2D_DESC d;
    static_cast<ID3D11Texture2D*>(r)->GetDesc(&d);
    r->Release();
    if (d.Width == g_w && d.Height == g_h) return;
    g_w = d.Width;
    g_h = d.Height;
    bool ok = make(g_sharp, g_w, g_h, d.Format);
    for (int i = 0; i < kLevels; i++) ok = ok && make(g_mip[i], g_w >> (i + 1), g_h >> (i + 1), d.Format);
    if (!ok) g_w = g_h = 0;
}

void panel(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius, const Style& s, float k, float opacity) {
    if (b.x - a.x < 1 || b.y - a.y < 1 || opacity <= 0.004f) return;
    if (!g_ok) {  // no shaders: plain translucent shape
        dl->AddRectFilled(a, b, s.tint, radius);
        return;
    }
    const ImVec2 o = ImGui::GetMainViewport()->Pos, z = ImGui::GetMainViewport()->Size;
    Command c = {};
    c.c = {{a.x - o.x, a.y - o.y, b.x - o.x, b.y - o.y}, {z.x, z.y, radius, 0}, {}, {s.refraction * k, s.bezel * k, s.rim, s.shadow}, {s.shadow_size * k, s.blur, opacity, k}};
    color(c.c.tint, s.tint);
    c.capture = s.recapture ? (s.blur > 0.5f ? 1 : 2) : 0;
    queue(dl, c);
}

void ambient(ImDrawList* dl, ImVec2 size, ImU32 base, bool dark, float k) {
    if (!g_ok) { dl->AddRectFilled(ImVec2(0, 0), size, base | IM_COL32_A_MASK); return; }
    Command c = {};
    c.c = {{0, 0, size.x, size.y}, {size.x, size.y, 0, 1}, {}, {dark ? 0.13f : 0.20f, dark ? 0.13f : 0.20f, 0, 0}, {0, 0, 1, k}};
    color(c.c.tint, base);
    queue(dl, c);
}

}  // namespace cadence::glass
