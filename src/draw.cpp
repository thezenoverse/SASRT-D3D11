// Draw calls: D3D9 state -> D3D11 objects, then the draw.
#include "device.h"
#define XXH_INLINE_ALL
#include "../deps/xxhash.h"

static float DW2F(DWORD d) { float f; memcpy(&f, &d, 4); return f; }

template<class T>
static UINT64 HashOf(const T& v) { return XXH64(&v, sizeof(T), 0); }

// ---------------------------------------------------------------- internal shaders

static const char* const BLIT_VS = R"(
cbuffer cb : register(b0) { float4 uvRect; float4 color; float4 depth; }
void main(uint id : SV_VertexID, out float4 pos : SV_Position, out float2 uv : TEXCOORD0)
{
    float2 t = float2((id << 1) & 2, id & 2);
    pos = float4(t * float2(2, -2) + float2(-1, 1), depth.x, 1);
    uv = uvRect.xy + t * uvRect.zw;
}
)";

static const char* const BLIT_PS = R"(
Texture2D<float4> t0 : register(t0);
SamplerState s0 : register(s0);
float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target { return t0.Sample(s0, uv); }
)";

static const char* const CLEAR_PS = R"(
cbuffer cb : register(b0) { float4 uvRect; float4 color; float4 depth; }
void main(float4 pos : SV_Position, float2 uv : TEXCOORD0,
    out float4 o0 : SV_Target0, out float4 o1 : SV_Target1, out float4 o2 : SV_Target2, out float4 o3 : SV_Target3)
{
    o0 = color; o1 = color; o2 = color; o3 = color;
}
)";

static const char* const FF_COMMON = R"(
cbuffer cbShared : register(b1) {
    uint g_Booleans; uint g_AlphaFunc; float g_AlphaRef; uint g_DepthMask;
    float4 g_HalfPixel;
    uint g_ShadowMask; uint3 g_Pad;
    int4 g_IntVS[16];
    int4 g_IntPS[16];
}
cbuffer cbFF : register(b2) {
    row_major float4x4 g_WVP;
    float4 g_Viewport;
    float4 g_TFactor;
    uint4 g_Stage[4];
    uint4 g_Stage2[4];
    uint4 g_Flags;
}
)";

// Pixel shader inputs / vertex shader outputs: the same fixed list the translator uses.
static std::string LinkageParams(const char* dir)
{
    std::string s = std::string("\t") + dir + " float4 svPos : SV_Position,\n";
    for (int i = 0; i < 16; i++)
        s += std::string("\t") + dir + " float4 texCoord" + std::to_string(i) + " : TEXCOORD" + std::to_string(i) + ",\n";
    s += std::string("\t") + dir + " float4 color0 : COLOR,\n";
    s += std::string("\t") + dir + " float4 color1 : COLOR1";
    return s;
}

// key: bit 0 pretransformed, 1 diffuse, 2 specular, bits 4-7 texture coordinates present
static std::string FFVertexShader(UINT key)
{
    bool rhw = key & 1;
    std::string s = FF_COMMON;
    s += "void main(\n";
    s += rhw ? "\tin float4 inPos : POSITIONT,\n" : "\tin float4 inPos : POSITION,\n";
    if (key & 2) s += "\tin float4 inColor0 : COLOR0,\n";
    if (key & 4) s += "\tin float4 inColor1 : COLOR1,\n";
    for (int t = 0; t < 4; t++)
        if (key & (16 << t))
            s += "\tin float4 inTex" + std::to_string(t) + " : TEXCOORD" + std::to_string(t) + ",\n";
    s += LinkageParams("out") + ")\n{\n";
    for (int i = 0; i < 16; i++)
        s += "\ttexCoord" + std::to_string(i) + " = 0;\n";
    for (int t = 0; t < 4; t++)
        if (key & (16 << t))
            s += "\ttexCoord" + std::to_string(t) + " = inTex" + std::to_string(t) + ";\n";
    s += (key & 2) ? "\tcolor0 = inColor0;\n" : "\tcolor0 = 1;\n";
    s += (key & 4) ? "\tcolor1 = inColor1;\n" : "\tcolor1 = 0;\n";
    if (rhw)
        s += "\tfloat w = inPos.w != 0 ? 1.0 / inPos.w : 1.0;\n"
             "\tsvPos = float4(((inPos.x + 0.5 - g_Viewport.x) * g_Viewport.z * 2 - 1) * w, (1 - (inPos.y + 0.5 - g_Viewport.y) * g_Viewport.w * 2) * w, inPos.z * w, w);\n";
    else
        s += "\tsvPos = mul(float4(inPos.xyz, 1), g_WVP);\n"
             "\tsvPos.xy += g_HalfPixel.xy * svPos.w;\n";
    s += "}\n";
    return s;
}

static std::string FFPixelShader()
{
    std::string s = FF_COMMON;
    for (int t = 0; t < 4; t++)
        s += "Texture2D<float4> tex" + std::to_string(t) + " : register(t" + std::to_string(t) + ");\nSamplerState samp" +
            std::to_string(t) + " : register(s" + std::to_string(t) + ");\n";
    s += R"(
float4 Arg(uint a, float4 tex, float4 diff, float4 spec, float4 cur, float4 temp)
{
    float4 v;
    switch (a & 7) { case 0: v = diff; break; case 1: v = cur; break; case 2: v = tex; break; case 3: v = g_TFactor; break; case 4: v = spec; break; case 5: v = temp; break; default: v = diff; break; }
    if (a & 0x10) v = 1 - v;
    if (a & 0x20) v = v.wwww;
    return v;
}
float4 Op(uint op, float4 a1, float4 a2, float4 tex, float4 diff, float4 cur)
{
    switch (op)
    {
    case 2: return a1;
    case 3: return a2;
    case 4: return a1 * a2;
    case 5: return a1 * a2 * 2;
    case 6: return a1 * a2 * 4;
    case 7: return a1 + a2;
    case 8: return a1 + a2 - 0.5;
    case 9: return (a1 + a2 - 0.5) * 2;
    case 10: return a1 - a2;
    case 11: return a1 + a2 - a1 * a2;
    case 12: return lerp(a2, a1, diff.w);
    case 13: return lerp(a2, a1, tex.w);
    case 14: return lerp(a2, a1, g_TFactor.w);
    case 15: return a1 + a2 * (1 - tex.w);
    case 16: return lerp(a2, a1, cur.w);
    case 24: return dot(a1.rgb - 0.5, a2.rgb - 0.5).xxxx * 4;
    default: return a1 * a2;
    }
}
float4 TexCoord(uint i, float4 t0, float4 t1, float4 t2, float4 t3)
{
    switch (i & 3) { case 1: return t1; case 2: return t2; case 3: return t3; default: return t0; }
}
void main(
)";
    s += LinkageParams("in");
    s += R"(,
    out float4 oC0 : SV_Target0)
{
    float4 diff = g_Flags.x ? color0 : 1;
    float4 spec = g_Flags.y ? color1 : 0;
    float4 cur = diff, temp = 0, tex;
)";
    s += "\tbool on = true;\n";
    for (int t = 0; t < 4; t++)
    {
        std::string n = std::to_string(t);
        s += "\tif (on && g_Stage[" + n + "].x != 1) {\n"
             "\t\ttex = g_Stage2[" + n + "].w ? tex" + n + ".Sample(samp" + n + ", TexCoord(g_Stage2[" + n + "].z, texCoord0, texCoord1, texCoord2, texCoord3).xy) : 1;\n"
             "\t\tfloat4 c = cur;\n"
             "\t\tc.rgb = Op(g_Stage[" + n + "].x, Arg(g_Stage[" + n + "].y, tex, diff, spec, cur, temp), Arg(g_Stage[" + n + "].z, tex, diff, spec, cur, temp), tex, diff, cur).rgb;\n"
             "\t\tif (g_Stage[" + n + "].w != 1)\n"
             "\t\t\tc.a = Op(g_Stage[" + n + "].w, Arg(g_Stage2[" + n + "].x, tex, diff, spec, cur, temp), Arg(g_Stage2[" + n + "].y, tex, diff, spec, cur, temp), tex, diff, cur).a;\n"
             "\t\tcur = saturate(c);\n"
             "\t} else on = false;\n";
    }
    s += R"(    if (g_Flags.z)
        cur.rgb = saturate(cur.rgb + spec.rgb);
    oC0 = cur;
    if (g_AlphaFunc != 0)
    {
        float a = oC0.w; bool alphaPass = true;
        switch (g_AlphaFunc)
        {
        case 1: alphaPass = false; break;
        case 2: alphaPass = a < g_AlphaRef; break;
        case 3: alphaPass = abs(a - g_AlphaRef) < 0.5 / 255.0; break;
        case 4: alphaPass = a <= g_AlphaRef + 0.5 / 255.0; break;
        case 5: alphaPass = a > g_AlphaRef; break;
        case 6: alphaPass = abs(a - g_AlphaRef) >= 0.5 / 255.0; break;
        case 7: alphaPass = a >= g_AlphaRef - 0.5 / 255.0; break;
        }
        if (!alphaPass) discard;
    }
}
)";
    return s;
}

static bool MakeShader(Device* d, const std::string& hlsl, bool pixel, ShaderVariant& out)
{
    out.id = NextObjectId();
    if (!CompileCached(hlsl, pixel, out.code))
    {
        out.failed = true;
        return false;
    }
    HRESULT hr = pixel ? d->dev->CreatePixelShader(out.code.data(), out.code.size(), nullptr, out.ps.GetAddressOf())
                       : d->dev->CreateVertexShader(out.code.data(), out.code.size(), nullptr, out.vs.GetAddressOf());
    out.failed = FAILED(hr);
    return !out.failed;
}

bool Device::InitInternalShaders()
{
    bool ok = MakeShader(this, BLIT_VS, false, blitVS) && MakeShader(this, BLIT_PS, true, blitPS) &&
        MakeShader(this, CLEAR_PS, true, clearPS) && MakeShader(this, FFPixelShader(), true, ffPS);
    if (!ok)
        Log("Internal shaders failed to compile");
    return ok;
}

// ---------------------------------------------------------------- state objects

static D3D11_BLEND Blend(DWORD b, bool alpha)
{
    switch (b)
    {
    case D3DBLEND_ZERO: return D3D11_BLEND_ZERO;
    case D3DBLEND_ONE: return D3D11_BLEND_ONE;
    case D3DBLEND_SRCCOLOR: return alpha ? D3D11_BLEND_SRC_ALPHA : D3D11_BLEND_SRC_COLOR;
    case D3DBLEND_INVSRCCOLOR: return alpha ? D3D11_BLEND_INV_SRC_ALPHA : D3D11_BLEND_INV_SRC_COLOR;
    case D3DBLEND_SRCALPHA: return D3D11_BLEND_SRC_ALPHA;
    case D3DBLEND_INVSRCALPHA: return D3D11_BLEND_INV_SRC_ALPHA;
    case D3DBLEND_DESTALPHA: return D3D11_BLEND_DEST_ALPHA;
    case D3DBLEND_INVDESTALPHA: return D3D11_BLEND_INV_DEST_ALPHA;
    case D3DBLEND_DESTCOLOR: return alpha ? D3D11_BLEND_DEST_ALPHA : D3D11_BLEND_DEST_COLOR;
    case D3DBLEND_INVDESTCOLOR: return alpha ? D3D11_BLEND_INV_DEST_ALPHA : D3D11_BLEND_INV_DEST_COLOR;
    case D3DBLEND_SRCALPHASAT: return D3D11_BLEND_SRC_ALPHA_SAT;
    case D3DBLEND_BLENDFACTOR: return D3D11_BLEND_BLEND_FACTOR;
    case D3DBLEND_INVBLENDFACTOR: return D3D11_BLEND_INV_BLEND_FACTOR;
    default: return D3D11_BLEND_ONE;
    }
}

static D3D11_BLEND_OP BlendOp(DWORD op)
{
    switch (op)
    {
    case D3DBLENDOP_SUBTRACT: return D3D11_BLEND_OP_SUBTRACT;
    case D3DBLENDOP_REVSUBTRACT: return D3D11_BLEND_OP_REV_SUBTRACT;
    case D3DBLENDOP_MIN: return D3D11_BLEND_OP_MIN;
    case D3DBLENDOP_MAX: return D3D11_BLEND_OP_MAX;
    default: return D3D11_BLEND_OP_ADD;
    }
}

static D3D11_COMPARISON_FUNC Cmp(DWORD c)
{
    return (c >= 1 && c <= 8) ? (D3D11_COMPARISON_FUNC)c : D3D11_COMPARISON_ALWAYS;
}

static D3D11_STENCIL_OP StencilOp(DWORD o)
{
    return (o >= 1 && o <= 8) ? (D3D11_STENCIL_OP)o : D3D11_STENCIL_OP_KEEP;
}

void Device::FlushStates()
{
    const DWORD* rs = state.rs;
    if (dirty & DIRTY_BLEND)
    {
        D3D11_BLEND_DESC desc{};
        desc.IndependentBlendEnable = TRUE;
        DWORD src = rs[D3DRS_SRCBLEND], dst = rs[D3DRS_DESTBLEND];
        if (src == D3DBLEND_BOTHSRCALPHA) { src = D3DBLEND_SRCALPHA; dst = D3DBLEND_INVSRCALPHA; }
        if (src == D3DBLEND_BOTHINVSRCALPHA) { src = D3DBLEND_INVSRCALPHA; dst = D3DBLEND_SRCALPHA; }
        DWORD srcA = src, dstA = dst, opA = rs[D3DRS_BLENDOP];
        if (rs[D3DRS_SEPARATEALPHABLENDENABLE])
        {
            srcA = rs[D3DRS_SRCBLENDALPHA];
            dstA = rs[D3DRS_DESTBLENDALPHA];
            opA = rs[D3DRS_BLENDOPALPHA];
        }
        static const D3DRENDERSTATETYPE writes[4] = { D3DRS_COLORWRITEENABLE, D3DRS_COLORWRITEENABLE1, D3DRS_COLORWRITEENABLE2, D3DRS_COLORWRITEENABLE3 };
        for (int i = 0; i < 4; i++)
        {
            auto& t = desc.RenderTarget[i];
            t.BlendEnable = rs[D3DRS_ALPHABLENDENABLE] ? TRUE : FALSE;
            t.SrcBlend = Blend(src, false);
            t.DestBlend = Blend(dst, false);
            t.BlendOp = BlendOp(rs[D3DRS_BLENDOP]);
            t.SrcBlendAlpha = Blend(srcA, true);
            t.DestBlendAlpha = Blend(dstA, true);
            t.BlendOpAlpha = BlendOp(opA);
            t.RenderTargetWriteMask = (UINT8)(rs[writes[i]] & 0xF);
        }
        UINT64 key = HashOf(desc);
        auto& slot = blendStates[key];
        if (!slot)
            dev->CreateBlendState(&desc, slot.GetAddressOf());
        float factor[4];
        DWORD bf = rs[D3DRS_BLENDFACTOR];
        factor[0] = ((bf >> 16) & 0xFF) / 255.0f;
        factor[1] = ((bf >> 8) & 0xFF) / 255.0f;
        factor[2] = (bf & 0xFF) / 255.0f;
        factor[3] = ((bf >> 24) & 0xFF) / 255.0f;
        if (slot.Get() != bound.blend || memcmp(factor, bound.blendFactor, sizeof(factor)))
        {
            ctx->OMSetBlendState(slot.Get(), factor, rs[D3DRS_MULTISAMPLEMASK]);
            bound.blend = slot.Get();
            memcpy(bound.blendFactor, factor, sizeof(factor));
        }
    }
    if (dirty & DIRTY_DEPTH)
    {
        D3D11_DEPTH_STENCIL_DESC desc{};
        desc.DepthEnable = (rs[D3DRS_ZENABLE] != D3DZB_FALSE && ds) ? TRUE : FALSE;
        desc.DepthWriteMask = rs[D3DRS_ZWRITEENABLE] ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
        desc.DepthFunc = Cmp(rs[D3DRS_ZFUNC]);
        desc.StencilEnable = (rs[D3DRS_STENCILENABLE] && ds) ? TRUE : FALSE;
        desc.StencilReadMask = (UINT8)rs[D3DRS_STENCILMASK];
        desc.StencilWriteMask = (UINT8)rs[D3DRS_STENCILWRITEMASK];
        desc.FrontFace.StencilFailOp = StencilOp(rs[D3DRS_STENCILFAIL]);
        desc.FrontFace.StencilDepthFailOp = StencilOp(rs[D3DRS_STENCILZFAIL]);
        desc.FrontFace.StencilPassOp = StencilOp(rs[D3DRS_STENCILPASS]);
        desc.FrontFace.StencilFunc = Cmp(rs[D3DRS_STENCILFUNC]);
        if (rs[D3DRS_TWOSIDEDSTENCILMODE])
        {
            desc.BackFace.StencilFailOp = StencilOp(rs[D3DRS_CCW_STENCILFAIL]);
            desc.BackFace.StencilDepthFailOp = StencilOp(rs[D3DRS_CCW_STENCILZFAIL]);
            desc.BackFace.StencilPassOp = StencilOp(rs[D3DRS_CCW_STENCILPASS]);
            desc.BackFace.StencilFunc = Cmp(rs[D3DRS_CCW_STENCILFUNC]);
        }
        else
            desc.BackFace = desc.FrontFace;
        UINT64 key = HashOf(desc);
        auto& slot = depthStates[key];
        if (!slot)
            dev->CreateDepthStencilState(&desc, slot.GetAddressOf());
        UINT ref = rs[D3DRS_STENCILREF] & 0xFF;
        if (slot.Get() != bound.depth || ref != bound.stencilRef)
        {
            ctx->OMSetDepthStencilState(slot.Get(), ref);
            bound.depth = slot.Get();
            bound.stencilRef = ref;
        }
    }
    if (dirty & DIRTY_RASTER)
    {
        D3D11_RASTERIZER_DESC desc{};
        desc.FillMode = rs[D3DRS_FILLMODE] == D3DFILL_WIREFRAME ? D3D11_FILL_WIREFRAME : D3D11_FILL_SOLID;
        desc.CullMode = rs[D3DRS_CULLMODE] == D3DCULL_CW ? D3D11_CULL_FRONT : rs[D3DRS_CULLMODE] == D3DCULL_CCW ? D3D11_CULL_BACK : D3D11_CULL_NONE;
        desc.FrontCounterClockwise = FALSE;
        float bias = DW2F(rs[D3DRS_DEPTHBIAS]);
        bool d16 = ds && ds->storage->fi.rtv == DXGI_FORMAT_D16_UNORM;
        desc.DepthBias = (INT)(bias * (d16 ? 65535.0f : 16777215.0f));
        desc.SlopeScaledDepthBias = DW2F(rs[D3DRS_SLOPESCALEDEPTHBIAS]);
        desc.DepthClipEnable = TRUE;
        desc.ScissorEnable = rs[D3DRS_SCISSORTESTENABLE] ? TRUE : FALSE;
        desc.MultisampleEnable = rs[D3DRS_MULTISAMPLEANTIALIAS] ? TRUE : FALSE;
        desc.AntialiasedLineEnable = rs[D3DRS_ANTIALIASEDLINEENABLE] ? TRUE : FALSE;
        UINT64 key = HashOf(desc);
        auto& slot = rasterStates[key];
        if (!slot)
            dev->CreateRasterizerState(&desc, slot.GetAddressOf());
        if (slot.Get() != bound.raster)
        {
            ctx->RSSetState(slot.Get());
            bound.raster = slot.Get();
        }
    }
    if (dirty & DIRTY_VIEWPORT)
    {
        const D3DVIEWPORT9& v = state.viewport;
        D3D11_VIEWPORT vp{ (float)v.X, (float)v.Y, (float)v.Width, (float)v.Height, v.MinZ, v.MaxZ };
        if (memcmp(&vp, &bound.viewport, sizeof(vp)))
        {
            ctx->RSSetViewports(1, &vp);
            bound.viewport = vp;
        }
    }
    if (dirty & DIRTY_SCISSOR)
    {
        D3D11_RECT r{ state.scissor.left, state.scissor.top, state.scissor.right, state.scissor.bottom };
        if (memcmp(&r, &bound.scissor, sizeof(r)))
        {
            ctx->RSSetScissorRects(1, &r);
            bound.scissor = r;
        }
    }
}

ID3D11SamplerState* Device::GetSampler(UINT slot)
{
    const DWORD* s = state.samp[slot];
    D3D11_SAMPLER_DESC desc{};
    DWORD mag = s[D3DSAMP_MAGFILTER], min = s[D3DSAMP_MINFILTER], mip = s[D3DSAMP_MIPFILTER];
    if (mag == D3DTEXF_ANISOTROPIC || min == D3DTEXF_ANISOTROPIC)
    {
        desc.Filter = D3D11_FILTER_ANISOTROPIC;
        desc.MaxAnisotropy = std::max(1u, std::min(16u, (UINT)s[D3DSAMP_MAXANISOTROPY]));
    }
    else
    {
        UINT f = 0;
        if (min >= D3DTEXF_LINEAR) f |= 0x10;
        if (mag >= D3DTEXF_LINEAR) f |= 0x04;
        if (mip >= D3DTEXF_LINEAR) f |= 0x01;
        desc.Filter = (D3D11_FILTER)f;
        desc.MaxAnisotropy = 1;
    }
    auto addr = [](DWORD a) { return (a >= 1 && a <= 5) ? (D3D11_TEXTURE_ADDRESS_MODE)a : D3D11_TEXTURE_ADDRESS_WRAP; };
    desc.AddressU = addr(s[D3DSAMP_ADDRESSU]);
    desc.AddressV = addr(s[D3DSAMP_ADDRESSV]);
    desc.AddressW = addr(s[D3DSAMP_ADDRESSW]);
    desc.MipLODBias = DW2F(s[D3DSAMP_MIPMAPLODBIAS]);
    desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    DWORD bc = s[D3DSAMP_BORDERCOLOR];
    desc.BorderColor[0] = ((bc >> 16) & 0xFF) / 255.0f;
    desc.BorderColor[1] = ((bc >> 8) & 0xFF) / 255.0f;
    desc.BorderColor[2] = (bc & 0xFF) / 255.0f;
    desc.BorderColor[3] = ((bc >> 24) & 0xFF) / 255.0f;
    desc.MinLOD = (float)s[D3DSAMP_MAXMIPLEVEL];
    desc.MaxLOD = mip == D3DTEXF_NONE ? desc.MinLOD : D3D11_FLOAT32_MAX;
    UINT64 key = HashOf(desc);
    auto& slotObj = samplerStates[key];
    if (!slotObj)
        dev->CreateSamplerState(&desc, slotObj.GetAddressOf());
    return slotObj.Get();
}

// ---------------------------------------------------------------- textures and targets

static bool IsShadowFormat(D3DFORMAT f)
{
    return f != D3DFMT_INTZ_ && f != D3DFMT_RAWZ_ && f != D3DFMT_DF16_ && f != D3DFMT_DF24_;
}

// D3D9 allows a depth buffer bigger than the render targets; D3D11 needs them the same size. Such
// a render target is drawn through a depth-sized stand-in, copied back when the game moves on.
ID3D11RenderTargetView* Device::ProxyFor(int i, bool srgb)
{
    Surface* real = rt[i].Get();
    Proxy& p = proxies[i];
    if (p.active && p.real.Get() == real && p.storage->width == ds->Width() && p.storage->height == ds->Height())
        return p.storage->GetRTV(0, srgb);
    if (p.active)
        WriteBackProxy(i);
    UINT w = ds->Width(), h = ds->Height();
    // the stand-in must have the same D3D11 format as the target, or nothing can be copied between
    // them (the back buffer is stored as A8R8G8B8 whatever the game asked for)
    D3DFORMAT fmt = real->storage.get() == backBuffer->storage.get() ? D3DFMT_A8R8G8B8 : real->storage->format;
    std::shared_ptr<Storage> st;
    for (auto& c : proxyPool)
        if (c.use_count() == 1 && c->format == fmt && c->fi.resource == real->storage->fi.resource && c->width == w && c->height == h)
        {
            st = c;
            break;
        }
    if (!st)
    {
        st = std::make_shared<Storage>();
        if (FAILED(st->Create(this, D3DRTYPE_SURFACE, w, h, 1, 1, D3DUSAGE_RENDERTARGET, fmt, D3DPOOL_DEFAULT)) ||
            st->fi.resource != real->storage->fi.resource)
            return nullptr;
        proxyPool.push_back(st);
        if (!loggedProxy)
            Log("Render target %ux%u is used with a %ux%u depth buffer; drawing it through a stand-in", real->Width(), real->Height(), w, h);
        loggedProxy = true;
    }
    D3D11_BOX box{ 0, 0, 0, real->Width(), real->Height(), 1 };
    ctx->CopySubresourceRegion(st->resource.Get(), 0, 0, 0, 0, real->storage->resource.Get(), real->sub, &box);
    p.real = real;
    p.storage = st;
    p.active = true;
    return st->GetRTV(0, srgb);
}

void Device::WriteBackProxy(int i)
{
    Proxy& p = proxies[i];
    if (!p.active)
        return;
    Surface* real = p.real.Get();
    D3D11_BOX box{ 0, 0, 0, real->Width(), real->Height(), 1 };
    ctx->CopySubresourceRegion(real->storage->resource.Get(), real->sub, 0, 0, 0, p.storage->resource.Get(), 0, &box);
    if (real->level == 0)
        real->storage->mipsDirty = true;
    p.active = false;
    p.real.Reset();
    p.storage.reset();
}

// Before anything reads or writes render targets outside a draw (clears, copies, Present).
void Device::FlushProxies()
{
    bool any = false;
    for (int i = 0; i < 4; i++)
        if (proxies[i].active)
        {
            WriteBackProxy(i);
            any = true;
        }
    if (any)
    {
        for (auto& v : bound.rtv) v = (ID3D11RenderTargetView*)(intptr_t)1;
        dirty |= DIRTY_TEXTURES;
    }
}

void Device::FlushTextures()
{
    if (!(dirty & DIRTY_TEXTURES) && !samplerDirty)
        return;
    ID3D11Resource* rtRes[4] = {};
    for (int i = 0; i < 4; i++)
        if (rt[i])
            rtRes[i] = rt[i]->storage->resource.Get();
    ID3D11Resource* dsRes = ds ? ds->storage->resource.Get() : nullptr;
    bool depthWrites = state.rs[D3DRS_ZENABLE] && state.rs[D3DRS_ZWRITEENABLE];
    bool stencilWrites = state.rs[D3DRS_STENCILENABLE] && (state.rs[D3DRS_STENCILWRITEMASK] & 0xFF);

    ID3D11ShaderResourceView* srv[MAX_SAMPLERS] = {};
    UINT newDepthMask = 0, newShadowMask = 0;
    UINT readOnly = 0;
    for (UINT i = 0; i < MAX_SAMPLERS; i++)
    {
        IDirect3DBaseTexture9* t = state.tex[i].Get();
        if (!t)
            continue;
        Storage* s = StoragePtr(t);
        if (!s || !s->resource)
            continue;
        ID3D11Resource* r = s->resource.Get();
        if (r == rtRes[0] || r == rtRes[1] || r == rtRes[2] || r == rtRes[3])
            continue;   // can't read a texture being drawn to
        if (r == dsRes)
        {
            if (depthWrites)
                continue;
            readOnly |= 1;
            if (!stencilWrites)
                readOnly |= 2;
        }
        s->GenerateMipsIfNeeded();
        srv[i] = s->GetSRV(state.samp[i][D3DSAMP_SRGBTEXTURE] != 0);
        if (s->fi.depth && srv[i])
        {
            UINT bit = i < 16 ? i : 16 + (i - 16);
            newDepthMask |= 1u << bit;
            if (i < 16 && IsShadowFormat(s->format))
                newShadowMask |= 1u << i;
        }
    }
    if (newDepthMask != depthMask || newShadowMask != shadowMask)
    {
        depthMask = newDepthMask;
        shadowMask = newShadowMask;
        dirty |= DIRTY_SHARED | DIRTY_SHADERS;
        samplerDirty |= 1u << 15;
    }

    // render targets
    bool srgb = state.rs[D3DRS_SRGBWRITEENABLE] != 0;
    ID3D11RenderTargetView* rtv[4] = {};
    ID3D11DepthStencilView* dsv = ds ? ds->DSV(readOnly) : nullptr;
    UINT dsW = ds ? ds->Width() : 0, dsH = ds ? ds->Height() : 0, dsSamples = ds ? ds->storage->samples : 0;
    for (int i = 0; i < 4; i++)
    {
        Surface* r = rt[i].Get();
        bool mismatch = r && dsv && !r->storage->nullFormat && (r->Width() != dsW || r->Height() != dsH);
        if (mismatch && r->Width() <= dsW && r->Height() <= dsH && r->storage->samples == 1 && dsSamples == 1)
            rtv[i] = ProxyFor(i, srgb);
        else
        {
            if (proxies[i].active)
                WriteBackProxy(i);
            if (mismatch)
                dsv = nullptr;   // a depth buffer smaller than the target: not valid in D3D9 either
            if (r)
                rtv[i] = r->RTV(srgb);
        }
    }
    if (memcmp(rtv, bound.rtv, sizeof(rtv)) || dsv != bound.dsv)
    {
        ctx->OMSetRenderTargets(4, rtv, dsv);
        memcpy(bound.rtv, rtv, sizeof(rtv));
        bound.dsv = dsv;
        for (int i = 0; i < 4; i++)
            if (rt[i] && rt[i]->level == 0)
                rt[i]->storage->mipsDirty = true;
    }

    // shader resources (pixel 0-15, vertex 16-19)
    for (UINT i = 0; i < 16; i++)
        if (srv[i] != bound.srv[i])
        {
            UINT first = i, last = i;
            while (last + 1 < 16 && srv[last + 1] != bound.srv[last + 1])
                last++;
            ctx->PSSetShaderResources(first, last - first + 1, &srv[first]);
            for (UINT k = first; k <= last; k++)
                bound.srv[k] = srv[k];
            i = last;
        }
    if (memcmp(&srv[16], &bound.srv[16], 4 * sizeof(void*)))
    {
        ctx->VSSetShaderResources(0, 4, &srv[16]);
        memcpy(&bound.srv[16], &srv[16], 4 * sizeof(void*));
    }

    // samplers
    if (samplerDirty)
    {
        for (UINT i = 0; i < MAX_SAMPLERS; i++)
        {
            if (!(samplerDirty & (1u << i)))
                continue;
            ID3D11SamplerState* s = (i == 15 && shadowMask) ? shadowSampler.Get() : GetSampler(i);
            if (s != bound.samp[i])
            {
                if (i < 16)
                    ctx->PSSetSamplers(i, 1, &s);
                else
                    ctx->VSSetSamplers(i - 16, 1, &s);
                bound.samp[i] = s;
            }
        }
        samplerDirty = 0;
    }
}

// ---------------------------------------------------------------- shaders and input layout

static UINT64 s_layoutFailures;

bool Device::FlushShaders()
{
    if (!(dirty & DIRTY_SHADERS))
        return shadersOk;
    shadersOk = FlushShadersNow();
    return shadersOk;
}

bool Device::FlushShadersNow()
{
    VertexDeclaration* decl = state.decl.Get();
    if (!decl)
    {
        skipReason = "no vertex declaration";
        return false;
    }

    ShaderVariant* vsVar;
    if (state.vs)
        vsVar = state.vs->GetVariant(decl);
    else
    {
        bool hasPos = false;
        for (auto& e : decl->elements)
            if (e.Usage == D3DDECLUSAGE_POSITION && e.UsageIndex == 0)
                hasPos = true;
        if (!hasPos && !decl->hasPositionT)
        {
            skipReason = "fixed-function draw without a position";
            return false;
        }
        UINT key = decl->hasPositionT ? 1 : 0;
        for (auto& e : decl->elements)
        {
            if (e.Usage == D3DDECLUSAGE_COLOR && e.UsageIndex < 2) key |= 2u << e.UsageIndex;
            if (e.Usage == D3DDECLUSAGE_TEXCOORD && e.UsageIndex < 4) key |= 16u << e.UsageIndex;
        }
        ShaderVariant& v = ffVS[key];
        if (v.id == 0 && !v.failed)
            MakeShader(this, FFVertexShader(key), false, v);
        vsVar = v.failed ? nullptr : &v;
    }
    ShaderVariant* psVar = state.ps ? state.ps->Get(shadowMask != 0) : &ffPS;
    if (!vsVar || !psVar)
    {
        skipReason = !vsVar ? "vertex shader failed" : "pixel shader failed";
        return false;
    }

    UINT instanceMask = 0;
    for (UINT i = 0; i < MAX_STREAMS; i++)
        if (state.streams[i].freq & D3DSTREAMSOURCE_INSTANCEDATA)
            instanceMask |= 1u << i;
    UINT64 key = (vsVar->id << 16) | instanceMask;
    auto& layout = decl->layouts[key];
    if (!layout)
    {
        std::vector<D3D11_INPUT_ELEMENT_DESC> elems;
        for (auto& e : decl->elements)
        {
            DXGI_FORMAT f = DeclTypeFormat((D3DDECLTYPE)e.Type);
            if (f == DXGI_FORMAT_UNKNOWN)
                continue;
            D3D11_INPUT_ELEMENT_DESC d{};
            d.SemanticName = DeclUsageName(e.Usage);
            d.SemanticIndex = e.UsageIndex;
            d.Format = f;
            d.InputSlot = e.Stream;
            d.AlignedByteOffset = e.Offset;
            bool inst = (instanceMask >> e.Stream) & 1;
            d.InputSlotClass = inst ? D3D11_INPUT_PER_INSTANCE_DATA : D3D11_INPUT_PER_VERTEX_DATA;
            d.InstanceDataStepRate = inst ? std::max(1u, state.streams[e.Stream].freq & 0x3FFFFFFF) : 0;
            elems.push_back(d);
        }
        HRESULT hr = dev->CreateInputLayout(elems.data(), (UINT)elems.size(), vsVar->code.data(), vsVar->code.size(), layout.GetAddressOf());
        if (FAILED(hr))
        {
            if (s_layoutFailures++ < 32)
                Log("CreateInputLayout failed %08X (%u elements)", (UINT)hr, (UINT)elems.size());
            skipReason = "input layout failed";
            return false;
        }
    }
    if (vsVar->vs.Get() != bound.vs)
    {
        ctx->VSSetShader(vsVar->vs.Get(), nullptr, 0);
        bound.vs = vsVar->vs.Get();
    }
    if (psVar->ps.Get() != bound.ps)
    {
        ctx->PSSetShader(psVar->ps.Get(), nullptr, 0);
        bound.ps = psVar->ps.Get();
    }
    if (layout.Get() != bound.layout)
    {
        ctx->IASetInputLayout(layout.Get());
        bound.layout = layout.Get();
    }
    if (!state.vs || !state.ps)
        dirty |= DIRTY_FF;
    vsConstNeeded = state.vs ? state.vs->data->translated.constCount : 0;
    psConstNeeded = state.ps ? state.ps->data->translated.constCount : 0;
    return true;
}

// ---------------------------------------------------------------- constants

static void Upload(ID3D11DeviceContext* ctx, ID3D11Buffer* b, const void* data, size_t size)
{
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ctx->Map(b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
    {
        memcpy(m.pData, data, size);
        ctx->Unmap(b, 0);
    }
}

// Uploads the constants a shader reads, when they differ from what the buffer holds. (A
// discarding map leaves the rest of the buffer undefined, so a shader reading more than was last
// uploaded needs an upload too.)
static void UploadConstants(ID3D11DeviceContext* ctx, ID3D11Buffer* b, const float (*src)[4], UINT need,
    std::vector<float>& last, UINT& lastCount, bool changed)
{
    if (need == 0)
        return;
    size_t bytes = (size_t)need * 16;
    if (!changed && need <= lastCount)
        return;
    if (need <= lastCount && memcmp(last.data(), src, bytes) == 0)
        return;
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx->Map(b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
        return;
    memcpy(m.pData, src, bytes);
    ctx->Unmap(b, 0);
    last.assign((const float*)src, (const float*)src + need * 4);
    lastCount = need;
}

void Device::FlushConstants()
{
    UploadConstants(ctx.Get(), cbVS.Get(), state.vsF, vsConstNeeded, lastVS, lastVSCount, (dirty & DIRTY_VSCONST) != 0);
    UploadConstants(ctx.Get(), cbPS.Get(), state.psF, psConstNeeded, lastPS, lastPSCount, (dirty & DIRTY_PSCONST) != 0);
    if (dirty & DIRTY_SHARED)
    {
        SharedConstants c{};
        for (int i = 0; i < 16; i++)
        {
            if (state.vsB[i]) c.booleans |= 1u << i;
            if (state.psB[i]) c.booleans |= 1u << (16 + i);
        }
        DWORD func = state.rs[D3DRS_ALPHAFUNC];
        c.alphaFunc = (state.rs[D3DRS_ALPHATESTENABLE] && func != D3DCMP_ALWAYS && func >= 1 && func <= 8) ? func : 0;
        c.alphaRef = (state.rs[D3DRS_ALPHAREF] & 0xFF) / 255.0f;
        c.depthMask = depthMask;
        c.shadowMask = shadowMask;
        float w = (float)std::max(1u, (UINT)state.viewport.Width), h = (float)std::max(1u, (UINT)state.viewport.Height);
        c.halfPixel[0] = 1.0f / w;
        c.halfPixel[1] = -1.0f / h;
        memcpy(c.intVS, state.vsI, sizeof(c.intVS));
        memcpy(c.intPS, state.psI, sizeof(c.intPS));
        if (!sharedValid || memcmp(&c, &lastShared, sizeof(c)))
        {
            Upload(ctx.Get(), cbShared.Get(), &c, sizeof(c));
            lastShared = c;
            sharedValid = true;
        }
    }
    if ((dirty & DIRTY_FF) && (!state.vs || !state.ps))
    {
        FFConstants c{};
        D3DMATRIX wv, wvp;
        const D3DMATRIX* t = state.transforms;
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++)
                wv.m[i][j] = t[24].m[i][0] * t[D3DTS_VIEW].m[0][j] + t[24].m[i][1] * t[D3DTS_VIEW].m[1][j] +
                    t[24].m[i][2] * t[D3DTS_VIEW].m[2][j] + t[24].m[i][3] * t[D3DTS_VIEW].m[3][j];
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++)
                wvp.m[i][j] = wv.m[i][0] * t[D3DTS_PROJECTION].m[0][j] + wv.m[i][1] * t[D3DTS_PROJECTION].m[1][j] +
                    wv.m[i][2] * t[D3DTS_PROJECTION].m[2][j] + wv.m[i][3] * t[D3DTS_PROJECTION].m[3][j];
        memcpy(c.wvp, &wvp, 64);
        const D3DVIEWPORT9& v = state.viewport;
        c.viewport[0] = (float)v.X;
        c.viewport[1] = (float)v.Y;
        c.viewport[2] = 1.0f / std::max(1u, (UINT)v.Width);
        c.viewport[3] = 1.0f / std::max(1u, (UINT)v.Height);
        DWORD tf = state.rs[D3DRS_TEXTUREFACTOR];
        c.tfactor[0] = ((tf >> 16) & 0xFF) / 255.0f;
        c.tfactor[1] = ((tf >> 8) & 0xFF) / 255.0f;
        c.tfactor[2] = (tf & 0xFF) / 255.0f;
        c.tfactor[3] = ((tf >> 24) & 0xFF) / 255.0f;
        for (int t = 0; t < 4; t++)
        {
            const DWORD* ts = state.tss[t];
            c.stage[t][0] = ts[D3DTSS_COLOROP];
            c.stage[t][1] = ts[D3DTSS_COLORARG1];
            c.stage[t][2] = ts[D3DTSS_COLORARG2];
            c.stage[t][3] = ts[D3DTSS_ALPHAOP];
            c.stage2[t][0] = ts[D3DTSS_ALPHAARG1];
            c.stage2[t][1] = ts[D3DTSS_ALPHAARG2];
            c.stage2[t][2] = ts[D3DTSS_TEXCOORDINDEX] & 0xFFFF;
            c.stage2[t][3] = state.tex[t] ? 1 : 0;
        }
        bool spec = false;
        if (state.decl)
            for (auto& e : state.decl->elements)
                if (e.Usage == D3DDECLUSAGE_COLOR && e.UsageIndex == 1)
                    spec = true;
        c.flags[0] = (state.decl && state.decl->hasColor0) ? 1 : 0;
        c.flags[1] = spec ? 1 : 0;
        c.flags[2] = (spec && state.rs[D3DRS_SPECULARENABLE]) ? 1 : 0;
        Upload(ctx.Get(), cbFF.Get(), &c, sizeof(c));
    }
}

// ---------------------------------------------------------------- vertex buffers

static ID3D11Buffer* s_upOverride;
static UINT s_upOffset, s_upStride;

void Device::FlushVertexBuffers()
{
    for (UINT i = 0; i < MAX_STREAMS; i++)
    {
        auto& s = state.streams[i];
        ID3D11Buffer* b = s.vb ? s.vb->core.buffer.Get() : nullptr;
        UINT offset = s.offset, stride = s.stride;
        if (i == 0 && s_upOverride)
        {
            b = s_upOverride;
            offset = s_upOffset;
            stride = s_upStride;
        }
        if (b != bound.vb[i] || offset != bound.vbOffset[i] || stride != bound.vbStride[i])
        {
            ctx->IASetVertexBuffers(i, 1, &b, &stride, &offset);
            bound.vb[i] = b;
            bound.vbOffset[i] = offset;
            bound.vbStride[i] = stride;
        }
    }
}

bool Device::PrepareDraw(const char* kind, UINT type, UINT count, UINT)
{
    FlushTextures();
    if (!FlushShaders())
    {
        if (capturing)
            CaptureDraw(kind, type, count, false);
        return false;
    }
    if (capturing)
        CaptureDraw(kind, type, count, true);
    if (rt[0] && rt[0].Get() == backBuffer.Get())
        backBufferDraws++;
    FlushStates();
    FlushConstants();
    FlushVertexBuffers();
    dirty = 0;
    return true;
}

static UINT VertexCount(D3DPRIMITIVETYPE t, UINT prims)
{
    switch (t)
    {
    case D3DPT_POINTLIST: return prims;
    case D3DPT_LINELIST: return prims * 2;
    case D3DPT_LINESTRIP: return prims + 1;
    case D3DPT_TRIANGLELIST: return prims * 3;
    case D3DPT_TRIANGLESTRIP:
    case D3DPT_TRIANGLEFAN: return prims + 2;
    default: return 0;
    }
}

void Device::SetTopology(D3DPRIMITIVETYPE type)
{
    D3D11_PRIMITIVE_TOPOLOGY t = type == D3DPT_TRIANGLEFAN ? D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST : (D3D11_PRIMITIVE_TOPOLOGY)type;
    if (t != bound.topology)
    {
        ctx->IASetPrimitiveTopology(t);
        bound.topology = t;
    }
}

UINT Device::UploadUP(ComPtr<ID3D11Buffer>& buffer, UINT& pos, UINT capacity, const void* data, UINT size, UINT align)
{
    if (size > capacity)
        return ~0u;
    UINT offset = align ? (pos + align - 1) / align * align : pos;
    D3D11_MAP type = D3D11_MAP_WRITE_NO_OVERWRITE;
    if (offset + size > capacity)
    {
        offset = 0;
        type = D3D11_MAP_WRITE_DISCARD;
    }
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx->Map(buffer.Get(), 0, type, 0, &m)))
        return ~0u;
    memcpy((BYTE*)m.pData + offset, data, size);
    ctx->Unmap(buffer.Get(), 0);
    pos = offset + size;
    return offset;
}

static void SetIndexBuffer(Device* d, ID3D11Buffer* b, DXGI_FORMAT f, UINT offset)
{
    if (b != d->bound.ib || f != d->bound.ibFormat || offset != d->bound.ibOffset)
    {
        d->ctx->IASetIndexBuffer(b, f, offset);
        d->bound.ib = b;
        d->bound.ibFormat = f;
        d->bound.ibOffset = offset;
    }
}

// Fan -> list indices.
template<class T>
static std::vector<T> FanIndices(UINT prims, const T* src)
{
    std::vector<T> out(prims * 3);
    for (UINT i = 0; i < prims; i++)
    {
        out[i * 3] = src ? src[0] : 0;
        out[i * 3 + 1] = src ? src[i + 1] : (T)(i + 1);
        out[i * 3 + 2] = src ? src[i + 2] : (T)(i + 2);
    }
    return out;
}

// ---------------------------------------------------------------- draw calls

HRESULT STDMETHODCALLTYPE Device::DrawPrimitive(D3DPRIMITIVETYPE type, UINT start, UINT count)
{
    UINT vc = VertexCount(type, count);
    if (!vc)
        return D3D_OK;
    LOCK_DEVICE(this);
    ScopedTimer drawTimer(g_frame.draw);
    g_frame.draws++;
    if (type == D3DPT_TRIANGLEFAN)
    {
        auto idx = FanIndices<UINT>(count, nullptr);
        UINT off = UploadUP(upIB, upIBPos, UP_IB_SIZE, idx.data(), (UINT)(idx.size() * 4), 4);
        if (off == ~0u || !PrepareDraw("DrawPrimitive", type, count))
            return D3D_OK;
        SetIndexBuffer(this, upIB.Get(), DXGI_FORMAT_R32_UINT, off);
        SetTopology(type);
        ctx->DrawIndexed((UINT)idx.size(), 0, start);
        return D3D_OK;
    }
    if (!PrepareDraw("DrawPrimitive", type, count))
        return D3D_OK;
    SetTopology(type);
    ctx->Draw(vc, start);
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::DrawIndexedPrimitive(D3DPRIMITIVETYPE type, INT base, UINT minIndex, UINT numVertices, UINT start, UINT count)
{
    UINT ic = VertexCount(type, count);
    if (!ic)
        return D3D_OK;
    LOCK_DEVICE(this);
    ScopedTimer drawTimer(g_frame.draw);
    g_frame.draws++;
    IndexBuffer* ib = state.ib.Get();
    if (!ib || !ib->core.buffer)
        return D3D_OK;
    if (type == D3DPT_TRIANGLEFAN)
    {
        // read the fan's indices back and draw them as a list (rare, so a staging copy is fine)
        UINT isz = ib->format == D3DFMT_INDEX32 ? 4 : 2;
        UINT bytes = (count + 2) * isz, offset = start * isz;
        if (offset + bytes > ib->core.size)
            return D3D_OK;
        D3D11_BUFFER_DESC sd{};
        sd.ByteWidth = (bytes + 15) & ~15u;
        sd.Usage = D3D11_USAGE_STAGING;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Buffer> staging;
        if (FAILED(dev->CreateBuffer(&sd, nullptr, staging.GetAddressOf())))
            return D3D_OK;
        D3D11_BOX box{ offset, 0, 0, offset + bytes, 1, 1 };
        ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, ib->core.buffer.Get(), 0, &box);
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
            return D3D_OK;
        UINT ioff;
        if (isz == 4)
        {
            auto idx = FanIndices<UINT>(count, (const UINT*)m.pData);
            ctx->Unmap(staging.Get(), 0);
            ioff = UploadUP(upIB, upIBPos, UP_IB_SIZE, idx.data(), (UINT)(idx.size() * 4), 4);
        }
        else
        {
            auto idx = FanIndices<WORD>(count, (const WORD*)m.pData);
            ctx->Unmap(staging.Get(), 0);
            ioff = UploadUP(upIB, upIBPos, UP_IB_SIZE, idx.data(), (UINT)(idx.size() * 2), 4);
        }
        if (ioff == ~0u || !PrepareDraw("DrawIndexedPrimitive", type, count))
            return D3D_OK;
        SetIndexBuffer(this, upIB.Get(), isz == 4 ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT, ioff);
        SetTopology(type);
        ctx->DrawIndexed(count * 3, 0, base);
        return D3D_OK;
    }
    UINT instances = 1;
    if (state.streams[0].freq & D3DSTREAMSOURCE_INDEXEDDATA)
        instances = std::max(1u, state.streams[0].freq & 0x3FFFFFFF);
    if (!PrepareDraw("DrawIndexedPrimitive", type, count, instances))
        return D3D_OK;
    SetIndexBuffer(this, ib->core.buffer.Get(), ib->format == D3DFMT_INDEX32 ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT, 0);
    SetTopology(type);
    if (instances > 1)
        ctx->DrawIndexedInstanced(ic, instances, start, base, 0);
    else
        ctx->DrawIndexed(ic, start, base);
    if (capturing && count <= 64)
        CaptureVertices(base, minIndex, numVertices, start, ic);
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::DrawPrimitiveUP(D3DPRIMITIVETYPE type, UINT count, const void* data, UINT stride)
{
    UINT vc = VertexCount(type, count);
    if (!vc || !data || !stride)
        return D3D_OK;
    LOCK_DEVICE(this);
    ScopedTimer drawTimer(g_frame.draw);
    g_frame.draws++;
    UINT off = UploadUP(upVB, upVBPos, UP_VB_SIZE, data, vc * stride, stride);
    // D3D9 leaves stream 0 unset after a UP draw
    state.streams[0].vb.Reset();
    state.streams[0].offset = 0;
    state.streams[0].stride = 0;
    if (off == ~0u)
        return D3D_OK;
    s_upOverride = upVB.Get();
    s_upOffset = off;
    s_upStride = stride;
    if (type == D3DPT_TRIANGLEFAN)
    {
        auto idx = FanIndices<UINT>(count, nullptr);
        UINT ioff = UploadUP(upIB, upIBPos, UP_IB_SIZE, idx.data(), (UINT)(idx.size() * 4), 4);
        if (ioff != ~0u && PrepareDraw("DrawPrimitiveUP", type, count))
        {
            SetIndexBuffer(this, upIB.Get(), DXGI_FORMAT_R32_UINT, ioff);
            SetTopology(type);
            ctx->DrawIndexed((UINT)idx.size(), 0, 0);
        }
    }
    else if (PrepareDraw("DrawPrimitiveUP", type, count))
    {
        SetTopology(type);
        ctx->Draw(vc, 0);
    }
    s_upOverride = nullptr;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE type, UINT minIndex, UINT numVertices, UINT count,
    const void* indices, D3DFORMAT fmt, const void* data, UINT stride)
{
    UINT ic = VertexCount(type, count);
    if (!ic || !indices || !data || !stride)
        return D3D_OK;
    LOCK_DEVICE(this);
    ScopedTimer drawTimer(g_frame.draw);
    g_frame.draws++;
    UINT vbytes = (minIndex + numVertices) * stride;
    UINT off = UploadUP(upVB, upVBPos, UP_VB_SIZE, data, vbytes, stride);
    state.streams[0].vb.Reset();
    state.streams[0].offset = 0;
    state.streams[0].stride = 0;
    state.ib.Reset();
    if (off == ~0u)
        return D3D_OK;
    bool i32 = fmt == D3DFMT_INDEX32;
    UINT ioff;
    if (type == D3DPT_TRIANGLEFAN)
    {
        if (i32)
        {
            auto idx = FanIndices<UINT>(count, (const UINT*)indices);
            ioff = UploadUP(upIB, upIBPos, UP_IB_SIZE, idx.data(), (UINT)(idx.size() * 4), 4);
        }
        else
        {
            auto idx = FanIndices<WORD>(count, (const WORD*)indices);
            ioff = UploadUP(upIB, upIBPos, UP_IB_SIZE, idx.data(), (UINT)(idx.size() * 2), 4);
        }
        ic = count * 3;
    }
    else
        ioff = UploadUP(upIB, upIBPos, UP_IB_SIZE, indices, ic * (i32 ? 4 : 2), 4);
    if (ioff == ~0u)
        return D3D_OK;
    s_upOverride = upVB.Get();
    s_upOffset = off;
    s_upStride = stride;
    if (PrepareDraw("DrawIndexedPrimitiveUP", type, count))
    {
        SetIndexBuffer(this, upIB.Get(), i32 ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT, ioff);
        SetTopology(type);
        ctx->DrawIndexed(ic, 0, 0);
    }
    s_upOverride = nullptr;
    return D3D_OK;
}

// ---------------------------------------------------------------- clears and blits

void Device::ClearRect(const D3D11_RECT& r, DWORD flags, D3DCOLOR color, float z, DWORD stencil)
{
    FlushProxies();
    // Colour: ClearView takes rectangles. Depth separately (with no colour target bound), so a
    // depth buffer of a different size than the targets is fine.
    float c[4] = { ((color >> 16) & 0xFF) / 255.0f, ((color >> 8) & 0xFF) / 255.0f, (color & 0xFF) / 255.0f, ((color >> 24) & 0xFF) / 255.0f };
    bool colorDone = false;
    if ((flags & D3DCLEAR_TARGET) && ctx1)
    {
        for (int i = 0; i < 4; i++)
            if (rt[i])
                if (auto* v = rt[i]->RTV(false))
                    ctx1->ClearView(v, c, &r, 1);
        colorDone = true;
    }
    if (colorDone)
        flags &= ~D3DCLEAR_TARGET;
    if (!flags)
        return;

    ID3D11RenderTargetView* rtv[4] = {};
    if (flags & D3DCLEAR_TARGET)
        for (int i = 0; i < 4; i++)
            if (rt[i])
                rtv[i] = rt[i]->RTV(false);
    ID3D11DepthStencilView* dsv = ((flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL)) && ds) ? ds->DSV(0) : nullptr;
    if (flags & D3DCLEAR_TARGET)
        dsv = nullptr;   // only without ClearView (D3D11.0): colour and depth in separate passes
    ctx->OMSetRenderTargets(4, rtv, dsv);

    float cb[12] = {};
    memcpy(cb + 4, c, sizeof(c));
    cb[8] = z;
    Upload(ctx.Get(), cbBlit.Get(), cb, sizeof(cb));

    D3D11_BLEND_DESC bd{};
    for (auto& t : bd.RenderTarget)
    {
        t.SrcBlend = t.SrcBlendAlpha = D3D11_BLEND_ONE;
        t.DestBlend = t.DestBlendAlpha = D3D11_BLEND_ZERO;
        t.BlendOp = t.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        t.RenderTargetWriteMask = (flags & D3DCLEAR_TARGET) ? 0xF : 0;
    }
    auto& bs = blendStates[HashOf(bd)];
    if (!bs) dev->CreateBlendState(&bd, bs.GetAddressOf());
    D3D11_DEPTH_STENCIL_DESC dd{};
    dd.DepthEnable = (dsv && (flags & D3DCLEAR_ZBUFFER)) ? TRUE : FALSE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dd.DepthFunc = D3D11_COMPARISON_ALWAYS;
    dd.StencilEnable = (dsv && (flags & D3DCLEAR_STENCIL)) ? TRUE : FALSE;
    dd.StencilReadMask = 0xFF;
    dd.StencilWriteMask = 0xFF;
    dd.FrontFace = { D3D11_STENCIL_OP_REPLACE, D3D11_STENCIL_OP_REPLACE, D3D11_STENCIL_OP_REPLACE, D3D11_COMPARISON_ALWAYS };
    dd.BackFace = dd.FrontFace;
    auto& dss = depthStates[HashOf(dd)];
    if (!dss) dev->CreateDepthStencilState(&dd, dss.GetAddressOf());
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    auto& rss = rasterStates[HashOf(rd)];
    if (!rss) dev->CreateRasterizerState(&rd, rss.GetAddressOf());

    ctx->OMSetBlendState(bs.Get(), nullptr, 0xFFFFFFFF);
    ctx->OMSetDepthStencilState(dss.Get(), stencil & 0xFF);
    ctx->RSSetState(rss.Get());
    D3D11_VIEWPORT vp{ (float)r.left, (float)r.top, (float)(r.right - r.left), (float)(r.bottom - r.top), 0.0f, 1.0f };
    ctx->RSSetViewports(1, &vp);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(blitVS.vs.Get(), nullptr, 0);
    ctx->PSSetShader(clearPS.ps.Get(), nullptr, 0);
    ID3D11Buffer* b = cbBlit.Get();
    ctx->VSSetConstantBuffers(0, 1, &b);
    ctx->PSSetConstantBuffers(0, 1, &b);
    ctx->Draw(3, 0);
    if ((flags & D3DCLEAR_TARGET) && (flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL)) && ds)
    {
        // second pass: depth / stencil alone
        ID3D11RenderTargetView* none[4] = {};
        ctx->OMSetRenderTargets(4, none, ds->DSV(0));
        D3D11_BLEND_DESC bd2 = bd;
        for (auto& t : bd2.RenderTarget) t.RenderTargetWriteMask = 0;
        auto& bs2 = blendStates[HashOf(bd2)];
        if (!bs2) dev->CreateBlendState(&bd2, bs2.GetAddressOf());
        dd.DepthEnable = (flags & D3DCLEAR_ZBUFFER) ? TRUE : FALSE;
        dd.StencilEnable = (flags & D3DCLEAR_STENCIL) ? TRUE : FALSE;
        auto& dss2 = depthStates[HashOf(dd)];
        if (!dss2) dev->CreateDepthStencilState(&dd, dss2.GetAddressOf());
        ctx->OMSetBlendState(bs2.Get(), nullptr, 0xFFFFFFFF);
        ctx->OMSetDepthStencilState(dss2.Get(), stencil & 0xFF);
        ctx->Draw(3, 0);
    }
    InvalidateBound();
}

void Device::Blit(Surface* src, const RECT& sr, Surface* dst, const RECT& dr, bool linear)
{
    FlushProxies();
    ID3D11RenderTargetView* rtv = dst->RTV(false);
    ID3D11ShaderResourceView* srv = src->storage->GetSRV(false);
    if (!rtv || !srv)
        return;
    // a single-level view of the source mip
    ComPtr<ID3D11ShaderResourceView> levelView;
    if (src->storage->levels > 1 || src->storage->layers > 1)
    {
        D3D11_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = src->storage->fi.srv;
        if (src->storage->layers > 1)
        {
            d.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
            d.Texture2DArray.MostDetailedMip = src->level;
            d.Texture2DArray.MipLevels = 1;
            d.Texture2DArray.FirstArraySlice = src->layer;
            d.Texture2DArray.ArraySize = 1;
        }
        else
        {
            d.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            d.Texture2D.MostDetailedMip = src->level;
            d.Texture2D.MipLevels = 1;
        }
        if (src->storage->layers > 1 || FAILED(dev->CreateShaderResourceView(src->storage->resource.Get(), &d, levelView.GetAddressOf())))
            return;   // cube faces as blit sources aren't needed
        srv = levelView.Get();
    }
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    float sw = (float)src->Width(), sh = (float)src->Height();
    float cb[12] = { sr.left / sw, sr.top / sh, (sr.right - sr.left) / sw, (sr.bottom - sr.top) / sh, 0, 0, 0, 0, 0, 0, 0, 0 };
    Upload(ctx.Get(), cbBlit.Get(), cb, sizeof(cb));
    D3D11_BLEND_DESC bd{};
    for (auto& t : bd.RenderTarget)
    {
        t.SrcBlend = t.SrcBlendAlpha = D3D11_BLEND_ONE;
        t.DestBlend = t.DestBlendAlpha = D3D11_BLEND_ZERO;
        t.BlendOp = t.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        t.RenderTargetWriteMask = 0xF;
    }
    auto& bs = blendStates[HashOf(bd)];
    if (!bs) dev->CreateBlendState(&bd, bs.GetAddressOf());
    D3D11_DEPTH_STENCIL_DESC dd{};
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    dd.DepthFunc = D3D11_COMPARISON_ALWAYS;
    auto& dss = depthStates[HashOf(dd)];
    if (!dss) dev->CreateDepthStencilState(&dd, dss.GetAddressOf());
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    auto& rss = rasterStates[HashOf(rd)];
    if (!rss) dev->CreateRasterizerState(&rd, rss.GetAddressOf());
    ctx->OMSetBlendState(bs.Get(), nullptr, 0xFFFFFFFF);
    ctx->OMSetDepthStencilState(dss.Get(), 0);
    ctx->RSSetState(rss.Get());
    D3D11_VIEWPORT vp{ (float)dr.left, (float)dr.top, (float)(dr.right - dr.left), (float)(dr.bottom - dr.top), 0.0f, 1.0f };
    ctx->RSSetViewports(1, &vp);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(blitVS.vs.Get(), nullptr, 0);
    ctx->PSSetShader(blitPS.ps.Get(), nullptr, 0);
    ID3D11Buffer* b = cbBlit.Get();
    ctx->VSSetConstantBuffers(0, 1, &b);
    ctx->PSSetShaderResources(0, 1, &srv);
    ID3D11SamplerState* s = linear ? linearSampler.Get() : pointSampler.Get();
    ctx->PSSetSamplers(0, 1, &s);
    ctx->Draw(3, 0);
    ID3D11ShaderResourceView* none = nullptr;
    ctx->PSSetShaderResources(0, 1, &none);
    if (dst->level == 0)
        dst->storage->mipsDirty = true;
    InvalidateBound();
}
