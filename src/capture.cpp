// F10 frame capture: logs every target change, clear and draw of one frame, and saves each render
// target (when the game moves on from it) and the final back buffer as .bmp files in Capture\.
#include "device.h"
#include <cmath>

static float HalfToFloat(WORD h)
{
    UINT sign = (h >> 15) & 1, exp = (h >> 10) & 0x1F, mant = h & 0x3FF;
    float v;
    if (exp == 0) v = std::ldexp((float)mant, -24);
    else if (exp == 31) v = mant ? 0.0f : 65504.0f;
    else v = std::ldexp((float)(mant | 0x400), (int)exp - 25);
    return sign ? -v : v;
}

static BYTE ToByte(float f)
{
    if (!(f > 0)) return 0;
    if (f >= 1) return 255;
    return (BYTE)(f * 255.0f + 0.5f);
}

// One texel of the formats render targets use, as BGRA.
static bool Texel(DXGI_FORMAT f, const BYTE* p, BYTE* out)
{
    switch (f)
    {
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_TYPELESS: case DXGI_FORMAT_B8G8R8X8_UNORM: case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        out[0] = p[0]; out[1] = p[1]; out[2] = p[2]; out[3] = 255; return true;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        out[0] = p[2]; out[1] = p[1]; out[2] = p[0]; out[3] = 255; return true;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    {
        const WORD* h = (const WORD*)p;
        out[0] = ToByte(HalfToFloat(h[2])); out[1] = ToByte(HalfToFloat(h[1])); out[2] = ToByte(HalfToFloat(h[0])); out[3] = 255;
        return true;
    }
    case DXGI_FORMAT_R16G16_FLOAT:
    {
        const WORD* h = (const WORD*)p;
        out[0] = 0; out[1] = ToByte(HalfToFloat(h[1])); out[2] = ToByte(HalfToFloat(h[0])); out[3] = 255;
        return true;
    }
    case DXGI_FORMAT_R16_FLOAT:
        out[0] = out[1] = out[2] = ToByte(HalfToFloat(*(const WORD*)p)); out[3] = 255; return true;
    case DXGI_FORMAT_R32_FLOAT:
        out[0] = out[1] = out[2] = ToByte(*(const float*)p); out[3] = 255; return true;
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
    {
        const float* v = (const float*)p;
        out[0] = ToByte(v[2]); out[1] = ToByte(v[1]); out[2] = ToByte(v[0]); out[3] = 255;
        return true;
    }
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    {
        UINT v = *(const UINT*)p;
        out[2] = (BYTE)((v & 0x3FF) >> 2); out[1] = (BYTE)(((v >> 10) & 0x3FF) >> 2); out[0] = (BYTE)(((v >> 20) & 0x3FF) >> 2); out[3] = 255;
        return true;
    }
    case DXGI_FORMAT_R24G8_TYPELESS:
    {
        // depth, brightened so near/far differences are visible
        float d = (*(const UINT*)p & 0xFFFFFF) / 16777215.0f;
        BYTE b = ToByte(1.0f - (1.0f - d) * 20.0f);
        out[0] = out[1] = out[2] = b; out[3] = 255;
        return true;
    }
    default:
        return false;
    }
}

static UINT TexelSize(DXGI_FORMAT f)
{
    switch (f)
    {
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return 8;
    case DXGI_FORMAT_R32G32B32A32_FLOAT: return 16;
    case DXGI_FORMAT_R16_FLOAT: return 2;
    default: return 4;
    }
}

void Device::CaptureSurface(Surface* s, const char* what)
{
    if (!s || !s->storage->resource || s->storage->type == D3DRTYPE_VOLUMETEXTURE)
        return;
    Storage* st = s->storage.get();
    UINT w = s->Width(), h = s->Height();
    DXGI_FORMAT f = st->fi.resource;
    char name[160];
    snprintf(name, sizeof(name), "%03u_%s_%ux%u_%08X.bmp", captureIndex++, what, w, h, (UINT)st->format);
    if (st->samples > 1 || TexelSize(f) == 0)
    {
        Log("  (not saved: %s is multisampled)", name);
        return;
    }
    BYTE probe[4];
    BYTE dummy[16] = {};
    if (!Texel(f, dummy, probe))
    {
        Log("  (not saved: %s, format %d not supported)", name, (int)f);
        return;
    }

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = f;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(dev->CreateTexture2D(&desc, nullptr, staging.GetAddressOf())))
        return;
    D3D11_BOX box{ 0, 0, 0, w, h, 1 };
    ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, st->resource.Get(), s->sub, &box);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
        return;
    std::vector<BYTE> pixels((size_t)w * h * 4);
    UINT ts = TexelSize(f);
    for (UINT y = 0; y < h; y++)
        for (UINT x = 0; x < w; x++)
            Texel(f, (const BYTE*)m.pData + (size_t)y * m.RowPitch + (size_t)x * ts, &pixels[((size_t)y * w + x) * 4]);
    ctx->Unmap(staging.Get(), 0);

    std::wstring path = captureDir + L"\\";
    for (const char* c = name; *c; c++)
        path += (wchar_t)*c;
    FILE* file = _wfopen(path.c_str(), L"wb");
    if (!file)
        return;
    BITMAPFILEHEADER fh{};
    BITMAPINFOHEADER ih{};
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(fh) + sizeof(ih);
    fh.bfSize = fh.bfOffBits + (DWORD)pixels.size();
    ih.biSize = sizeof(ih);
    ih.biWidth = (LONG)w;
    ih.biHeight = -(LONG)h;
    ih.biPlanes = 1;
    ih.biBitCount = 32;
    ih.biCompression = BI_RGB;
    fwrite(&fh, sizeof(fh), 1, file);
    fwrite(&ih, sizeof(ih), 1, file);
    fwrite(pixels.data(), 1, pixels.size(), file);
    fclose(file);
    Log("  saved %s", name);
}

static const char* FormatName(D3DFORMAT f)
{
    static char buf[16];
    if ((DWORD)f > 0xFF)
    {
        snprintf(buf, sizeof(buf), "%c%c%c%c", (char)(f & 0xFF), (char)((f >> 8) & 0xFF), (char)((f >> 16) & 0xFF), (char)((f >> 24) & 0xFF));
        return buf;
    }
    snprintf(buf, sizeof(buf), "%u", (UINT)f);
    return buf;
}

void Device::CaptureBegin()
{
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t name[64];
    swprintf(name, 64, L"\\Capture_%02d%02d%02d_%03d", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    captureDir = g_modDirectory + name;
    CreateDirectoryW(captureDir.c_str(), nullptr);
    capturing = true;
    capturedShaders.clear();
    captureIndex = 0;
    captureDraws = 0;
    captureSkipped = 0;
    Log("==== frame capture (F10) -> %ls", captureDir.c_str());
    if (rt[0])
        Log("RT0 %ux%u fmt %s", rt[0]->Width(), rt[0]->Height(), FormatName(rt[0]->storage->format));
}

void Device::CaptureEnd()
{
    CaptureSurface(backBuffer.Get(), "final");
    Log("==== end of capture: %u draws, %u skipped", captureDraws, captureSkipped);
    capturing = false;
}

void Device::CaptureTarget(DWORD i, Surface* next)
{
    if (i == 0 && rt[0] && rt[0].Get() != next)
        CaptureSurface(rt[0].Get(), "rt");
    if (next)
        Log("SetRenderTarget(%u) %ux%u fmt %s level %u", i, next->Width(), next->Height(), FormatName(next->storage->format), next->level);
    else
        Log("SetRenderTarget(%u) null", i);
}

void Device::CaptureDraw(const char* kind, UINT type, UINT count, bool drawn)
{
    captureDraws++;
    if (!drawn)
        captureSkipped++;
    std::string tex;
    for (UINT i = 0; i < MAX_SAMPLERS; i++)
        if (state.tex[i])
        {
            auto s = StorageOf(state.tex[i].Get());
            char b[64];
            snprintf(b, sizeof(b), " t%u=%ux%u/%s%s", i, s ? s->width : 0, s ? s->height : 0, s ? FormatName(s->format) : "?",
                (bound.srv[i] == nullptr) ? "(unbound)" : "");
            tex += b;
        }
    const DWORD* rs = state.rs;
    Log("%s type %u count %u vs %p ps %p decl %p z %u/%u func %u bias %08X | alphatest %u func %u ref %u | blend %u %u/%u op %u | write %X | "
        "stencil %u func %u ref %u mask %X/%X ops %u/%u/%u | cull %u scissor %u vp %u,%u %ux%u z %.2f-%.2f%s%s%s",
        kind, type, count, state.vs ? (void*)state.vs->data.get() : nullptr, state.ps ? (void*)state.ps->data.get() : nullptr,
        (void*)state.decl.Get(), rs[D3DRS_ZENABLE], rs[D3DRS_ZWRITEENABLE], rs[D3DRS_ZFUNC], rs[D3DRS_DEPTHBIAS],
        rs[D3DRS_ALPHATESTENABLE], rs[D3DRS_ALPHAFUNC], rs[D3DRS_ALPHAREF], rs[D3DRS_ALPHABLENDENABLE], rs[D3DRS_SRCBLEND],
        rs[D3DRS_DESTBLEND], rs[D3DRS_BLENDOP], rs[D3DRS_COLORWRITEENABLE], rs[D3DRS_STENCILENABLE], rs[D3DRS_STENCILFUNC],
        rs[D3DRS_STENCILREF], rs[D3DRS_STENCILMASK], rs[D3DRS_STENCILWRITEMASK], rs[D3DRS_STENCILFAIL], rs[D3DRS_STENCILZFAIL],
        rs[D3DRS_STENCILPASS], rs[D3DRS_CULLMODE], rs[D3DRS_SCISSORTESTENABLE], state.viewport.X, state.viewport.Y,
        state.viewport.Width, state.viewport.Height, state.viewport.MinZ, state.viewport.MaxZ,
        tex.c_str(), drawn ? "" : " SKIPPED: ", drawn ? "" : skipReason);
    // each shader used, once per capture: disassembly and translation
    for (int k = 0; k < 2; k++)
    {
        ShaderData* d = k == 0 ? (state.vs ? state.vs->data.get() : nullptr) : (state.ps ? state.ps->data.get() : nullptr);
        if (!d || !capturedShaders.insert(d).second)
            continue;
        wchar_t name[64];
        swprintf(name, 64, L"\\shader_%p_%ls.txt", (void*)d, k == 0 ? L"vs" : L"ps");
        FILE* f = _wfopen((captureDir + name).c_str(), L"wb");
        if (f)
        {
            fprintf(f, "==== disassembly\n%s\n==== hlsl\n%s\n", d->translated.disassembly.c_str(), d->translated.hlsl.c_str());
            fclose(f);
        }
    }
}

// Copies part of a buffer back to the CPU (capture only, so a stall is fine).
static bool ReadBuffer(Device* d, ID3D11Buffer* b, UINT offset, UINT size, std::vector<BYTE>& out)
{
    D3D11_BUFFER_DESC bd;
    b->GetDesc(&bd);
    if (offset >= bd.ByteWidth)
        return false;
    size = std::min(size, bd.ByteWidth - offset);
    D3D11_BUFFER_DESC sd{};
    sd.ByteWidth = (size + 15) & ~15u;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Buffer> staging;
    if (FAILED(d->dev->CreateBuffer(&sd, nullptr, staging.GetAddressOf())))
        return false;
    D3D11_BOX box{ offset, 0, 0, offset + size, 1, 1 };
    d->ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, b, 0, &box);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(d->ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
        return false;
    out.assign((const BYTE*)m.pData, (const BYTE*)m.pData + size);
    d->ctx->Unmap(staging.Get(), 0);
    return true;
}

void Device::CaptureVertices(INT base, UINT minIndex, UINT numVertices, UINT start, UINT indexCount)
{
    IndexBuffer* ib = state.ib.Get();
    VertexDeclaration* decl = state.decl.Get();
    if (!ib || !decl || !ib->core.buffer)
        return;
    std::string line = "    decl:";
    for (auto& e : decl->elements)
    {
        char b[48];
        snprintf(b, sizeof(b), " [s%u +%u %s%u type %u]", e.Stream, e.Offset, DeclUsageName(e.Usage), e.UsageIndex, e.Type);
        line += b;
    }
    UINT isz = ib->format == D3DFMT_INDEX32 ? 4 : 2;
    std::vector<BYTE> idx;
    UINT n = std::min(indexCount, 24u);
    if (!ReadBuffer(this, ib->core.buffer.Get(), start * isz, n * isz, idx))
        return;
    char b[160];
    snprintf(b, sizeof(b), "  base %d minIndex %u numVertices %u start %u; stream0 offset %u stride %u", base, minIndex, numVertices, start,
        state.streams[0].offset, state.streams[0].stride);
    Log("%s%s", b, line.c_str());
    // positions of the vertices the first indices use
    const D3DVERTEXELEMENT9* pos = nullptr;
    for (auto& e : decl->elements)
        if (e.Usage == D3DDECLUSAGE_POSITION && e.UsageIndex == 0)
            pos = &e;
    if (!pos)
        return;
    auto& st = state.streams[pos->Stream];
    if (!st.vb || !st.vb->core.buffer || !st.stride)
        return;
    std::string out = "    indices/positions:";
    for (UINT k = 0; k < idx.size() / isz; k++)
    {
        UINT i = isz == 4 ? ((const UINT*)idx.data())[k] : ((const WORD*)idx.data())[k];
        UINT v = (UINT)((INT)i + base);
        std::vector<BYTE> vert;
        if (!ReadBuffer(this, st.vb->core.buffer.Get(), st.offset + v * st.stride + pos->Offset, 16, vert) || vert.size() < 8)
            continue;
        const float* f = (const float*)vert.data();
        if (pos->Type <= D3DDECLTYPE_FLOAT4)
            snprintf(b, sizeof(b), " %u:(%.2f %.2f %.2f)", i, f[0], f[1], pos->Type >= D3DDECLTYPE_FLOAT3 ? f[2] : 0.0f);
        else
            snprintf(b, sizeof(b), " %u:(raw %08X %08X)", i, ((const UINT*)vert.data())[0], ((const UINT*)vert.data())[1]);
        out += b;
    }
    Log("%s", out.c_str());
    // the transforms this game's UI shaders use (c128-130 world, c138-141 view-projection)
    std::string c = "    c128-130/c138-141:";
    for (int r : { 128, 129, 130, 138, 139, 140, 141 })
    {
        snprintf(b, sizeof(b), " [%.3f %.3f %.3f %.3f]", state.vsF[r][0], state.vsF[r][1], state.vsF[r][2], state.vsF[r][3]);
        c += b;
    }
    Log("%s", c.c_str());
}
