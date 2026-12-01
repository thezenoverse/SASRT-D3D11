// Textures, surfaces, buffers, declarations, shaders and queries.
#include "device.h"
#define XXH_INLINE_ALL
#include "../deps/xxhash.h"

UINT64 NextObjectId()
{
    static std::atomic<UINT64> next{ 1 };
    return next++;
}

// ---------------------------------------------------------------- private data

HRESULT PrivateData::Set(REFGUID guid, const void* data, DWORD size, DWORD flags)
{
    if (flags & D3DSPD_IUNKNOWN)
        return D3DERR_INVALIDCALL;   // not needed by the game
    Free(guid);
    entries.push_back({ guid, std::vector<BYTE>((const BYTE*)data, (const BYTE*)data + size) });
    return D3D_OK;
}

HRESULT PrivateData::Get(REFGUID guid, void* data, DWORD* size)
{
    for (auto& e : entries)
        if (e.first == guid)
        {
            if (!data || *size < e.second.size())
            {
                *size = (DWORD)e.second.size();
                return data ? D3DERR_MOREDATA : D3D_OK;
            }
            memcpy(data, e.second.data(), e.second.size());
            *size = (DWORD)e.second.size();
            return D3D_OK;
        }
    return D3DERR_NOTFOUND;
}

HRESULT PrivateData::Free(REFGUID guid)
{
    for (auto it = entries.begin(); it != entries.end(); ++it)
        if (it->first == guid)
        {
            entries.erase(it);
            return D3D_OK;
        }
    return D3DERR_NOTFOUND;
}

// ---------------------------------------------------------------- storage

static UINT FullMipCount(UINT w, UINT h, UINT d)
{
    UINT m = std::max(w, std::max(h, d)), n = 1;
    while (m > 1) { m >>= 1; n++; }
    return n;
}

static UINT Align4(UINT v) { return (v + 3) & ~3u; }

Storage::~Storage() = default;

HRESULT Storage::Create(Device* d, D3DRESOURCETYPE t, UINT w, UINT h, UINT dp, UINT lv, DWORD u,
    D3DFORMAT f, D3DPOOL p, D3DMULTISAMPLE_TYPE ms, DWORD q)
{
    device = d;
    type = t;
    width = std::max(1u, w);
    height = std::max(1u, h);
    depth = std::max(1u, dp);
    usage = u;
    format = f;
    pool = p;
    layers = t == D3DRTYPE_CUBETEXTURE ? 6 : 1;
    samples = ms == D3DMULTISAMPLE_NONMASKABLE ? 4 : std::max(1u, (UINT)ms);
    quality = 0;
    autoGen = (u & D3DUSAGE_AUTOGENMIPMAP) && t != D3DRTYPE_SURFACE && t != D3DRTYPE_VOLUMETEXTURE;
    UINT full = FullMipCount(width, height, t == D3DRTYPE_VOLUMETEXTURE ? depth : 1);
    levels = (lv == 0 || autoGen) ? full : std::min(lv, full);
    if (t == D3DRTYPE_SURFACE)
        levels = 1;

    if (f == D3DFMT_NULL_)
    {
        nullFormat = true;
        memset(&fi, 0, sizeof(fi));
        locks.resize(1);
        return D3D_OK;
    }
    if (!GetFormatInfo(f, &fi))
    {
        Log("Unsupported format %08X (type %d, usage %08X)", (UINT)f, (int)t, (UINT)u);
        return D3DERR_NOTAVAILABLE;
    }
    UINT subs = levels * layers;
    locks.resize(subs);

    if (p == D3DPOOL_SYSTEMMEM || p == D3DPOOL_SCRATCH)
    {
        cpuOnly = true;
        cpu.resize(subs);
        for (UINT l = 0; l < layers; l++)
            for (UINT m = 0; m < levels; m++)
                cpu[Sub(m, l)].resize((size_t)RowPitch(fi, LevelWidth(m)) * RowCount(fi, LevelHeight(m)) * LevelDepth(m));
        return D3D_OK;
    }

    UINT bind = 0;
    bool isDepth = fi.depth;
    if (isDepth)
        bind |= D3D11_BIND_DEPTH_STENCIL;
    else if ((u & D3DUSAGE_RENDERTARGET) || autoGen)
        bind |= D3D11_BIND_RENDER_TARGET;
    if (samples == 1)
        bind |= D3D11_BIND_SHADER_RESOURCE;
    if (fi.compressed)
        bind &= ~D3D11_BIND_RENDER_TARGET;

    // multisampling: use the best quality available for the count
    if (samples > 1)
    {
        UINT levelsQ = 0;
        DXGI_FORMAT check = isDepth ? fi.rtv : fi.rtv;
        while (samples > 1 && (FAILED(device->dev->CheckMultisampleQualityLevels(check, samples, &levelsQ)) || levelsQ == 0))
            samples /= 2;
        quality = 0;
        (void)q;
    }

    HRESULT hr;
    if (t == D3DRTYPE_VOLUMETEXTURE)
    {
        D3D11_TEXTURE3D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.Depth = depth;
        desc.MipLevels = levels;
        desc.Format = fi.resource;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture3D> tex;
        hr = device->dev->CreateTexture3D(&desc, nullptr, tex.GetAddressOf());
        resource = tex;
    }
    else
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = fi.compressed ? Align4(width) : width;
        desc.Height = fi.compressed ? Align4(height) : height;
        desc.MipLevels = levels;
        desc.ArraySize = layers;
        desc.Format = fi.resource;
        desc.SampleDesc.Count = samples;
        desc.SampleDesc.Quality = quality;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = bind;
        if (layers == 6)
            desc.MiscFlags |= D3D11_RESOURCE_MISC_TEXTURECUBE;
        if (autoGen && (bind & D3D11_BIND_RENDER_TARGET))
            desc.MiscFlags |= D3D11_RESOURCE_MISC_GENERATE_MIPS;
        ComPtr<ID3D11Texture2D> tex;
        hr = device->dev->CreateTexture2D(&desc, nullptr, tex.GetAddressOf());
        resource = tex;
    }
    if (FAILED(hr))
    {
        Log("CreateTexture failed %08X: %ux%ux%u levels %u format %08X usage %08X", (UINT)hr, width, height, depth, levels, (UINT)f, (UINT)u);
        return D3DERR_OUTOFVIDEOMEMORY;
    }
    if (autoGen && !(bind & D3D11_BIND_RENDER_TARGET))
        autoGen = false;
    rtv.resize(subs);
    rtvSrgb.resize(subs);
    for (auto& v : dsv)
        v.resize(subs);
    return D3D_OK;
}

void Storage::Wrap(Device* d, ID3D11Texture2D* tex, D3DFORMAT f, DWORD u)
{
    device = d;
    D3D11_TEXTURE2D_DESC desc;
    tex->GetDesc(&desc);
    type = D3DRTYPE_SURFACE;
    width = desc.Width;
    height = desc.Height;
    depth = 1;
    levels = 1;
    layers = 1;
    samples = desc.SampleDesc.Count;
    quality = desc.SampleDesc.Quality;
    usage = u;
    format = f;
    pool = D3DPOOL_DEFAULT;
    GetFormatInfo(D3DFMT_A8R8G8B8, &fi);
    resource = tex;
    rtv.resize(1);
    rtvSrgb.resize(1);
    for (auto& v : dsv)
        v.resize(1);
    locks.resize(1);
}

ID3D11RenderTargetView* Storage::GetRTV(UINT sub, bool srgb)
{
    if (nullFormat || cpuOnly || !resource || fi.depth || sub >= rtv.size())
        return nullptr;
    auto& slot = srgb ? rtvSrgb[sub] : rtv[sub];
    if (!slot)
    {
        D3D11_RENDER_TARGET_VIEW_DESC desc{};
        desc.Format = srgb ? fi.rtvSrgb : fi.rtv;
        if (desc.Format == DXGI_FORMAT_UNKNOWN)
            return nullptr;
        UINT level = sub % levels, layer = sub / levels;
        if (samples > 1)
            desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMS;
        else if (layers > 1)
        {
            desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
            desc.Texture2DArray.MipSlice = level;
            desc.Texture2DArray.FirstArraySlice = layer;
            desc.Texture2DArray.ArraySize = 1;
        }
        else
        {
            desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            desc.Texture2D.MipSlice = level;
        }
        if (FAILED(device->dev->CreateRenderTargetView(resource.Get(), &desc, slot.GetAddressOf())))
            return nullptr;
    }
    return slot.Get();
}

ID3D11DepthStencilView* Storage::GetDSV(UINT sub, UINT readOnly)
{
    if (cpuOnly || !resource || !fi.depth || sub >= dsv[0].size())
        return nullptr;
    bool hasStencil = fi.rtv == DXGI_FORMAT_D24_UNORM_S8_UINT;
    if (!hasStencil)
        readOnly &= 1;
    auto& slot = dsv[readOnly][sub];
    if (!slot)
    {
        D3D11_DEPTH_STENCIL_VIEW_DESC desc{};
        desc.Format = fi.rtv;
        if (readOnly & 1) desc.Flags |= D3D11_DSV_READ_ONLY_DEPTH;
        if (readOnly & 2) desc.Flags |= D3D11_DSV_READ_ONLY_STENCIL;
        UINT level = sub % levels, layer = sub / levels;
        if (samples > 1)
            desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS;
        else if (layers > 1)
        {
            desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
            desc.Texture2DArray.MipSlice = level;
            desc.Texture2DArray.FirstArraySlice = layer;
            desc.Texture2DArray.ArraySize = 1;
        }
        else
        {
            desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
            desc.Texture2D.MipSlice = level;
        }
        if (FAILED(device->dev->CreateDepthStencilView(resource.Get(), &desc, slot.GetAddressOf())))
            return nullptr;
    }
    return slot.Get();
}

ID3D11ShaderResourceView* Storage::GetSRV(bool srgb)
{
    if (cpuOnly || !resource || samples > 1)
        return nullptr;
    auto& slot = (srgb && fi.srvSrgb != fi.srv) ? srvSrgb : srv;
    if (!slot)
    {
        D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
        desc.Format = (srgb && fi.srvSrgb != fi.srv) ? fi.srvSrgb : fi.srv;
        if (type == D3DRTYPE_VOLUMETEXTURE)
        {
            desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
            desc.Texture3D.MipLevels = levels;
        }
        else if (layers == 6)
        {
            desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
            desc.TextureCube.MipLevels = levels;
        }
        else
        {
            desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            desc.Texture2D.MipLevels = levels;
        }
        if (FAILED(device->dev->CreateShaderResourceView(resource.Get(), &desc, slot.GetAddressOf())))
            return nullptr;
    }
    return slot.Get();
}

void Storage::GenerateMipsIfNeeded()
{
    if (autoGen && mipsDirty && resource)
    {
        if (auto* v = GetSRV(false))
            device->ctx->GenerateMips(v);
        mipsDirty = false;
    }
}

static D3DBOX FullBox(const Storage& s, UINT level)
{
    D3DBOX b;
    b.Left = 0;
    b.Top = 0;
    b.Front = 0;
    b.Right = s.LevelWidth(level);
    b.Bottom = s.LevelHeight(level);
    b.Back = s.LevelDepth(level);
    return b;
}

HRESULT Storage::LockSub(UINT sub, const D3DBOX* box, DWORD flags, void** ptr, UINT* pitch, UINT* slice)
{
    ScopedTimer timer(g_frame.lock);
    g_frame.locks++;
    if (sub >= locks.size() || nullFormat)
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(device);
    Lock& lk = locks[sub];
    if (lk.locked)
        return D3DERR_INVALIDCALL;
    UINT level = sub % levels;
    D3DBOX b = box ? *box : FullBox(*this, level);
    if (fi.compressed)
    {
        b.Left &= ~3u;
        b.Top &= ~3u;
    }
    UINT rowPitch = RowPitch(fi, LevelWidth(level));
    UINT rows = RowCount(fi, LevelHeight(level));

    if (cpuOnly)
    {
        UINT blockX = fi.compressed ? b.Left / 4 : b.Left;
        UINT blockY = fi.compressed ? b.Top / 4 : b.Top;
        *ptr = cpu[sub].data() + (size_t)b.Front * rowPitch * rows + (size_t)blockY * rowPitch + (size_t)blockX * fi.bytes;
        *pitch = rowPitch;
        *slice = rowPitch * rows;
    }
    else
    {
        UINT w = b.Right - b.Left, h = b.Bottom - b.Top, d = std::max(1u, b.Back - b.Front);
        lk.pitch = RowPitch(fi, w);
        lk.slice = lk.pitch * RowCount(fi, h);
        lk.data.assign((size_t)lk.slice * d, 0);
        // render targets keep what was drawn outside the written area
        if ((flags & D3DLOCK_READONLY) || ((usage & D3DUSAGE_RENDERTARGET) && !(flags & D3DLOCK_DISCARD)))
            Readback(sub, b, lk.data.data(), lk.pitch, lk.slice);
        *ptr = lk.data.data();
        *pitch = lk.pitch;
        *slice = lk.slice;
    }
    lk.locked = true;
    lk.box = b;
    lk.flags = flags;
    return D3D_OK;
}

HRESULT Storage::UnlockSub(UINT sub)
{
    ScopedTimer timer(g_frame.lock);
    if (sub >= locks.size())
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(device);
    Lock& lk = locks[sub];
    if (!lk.locked)
        return D3DERR_INVALIDCALL;
    lk.locked = false;
    if (!cpuOnly && !(lk.flags & D3DLOCK_READONLY))
        Upload(sub, lk.box, lk.data.data(), lk.pitch, lk.slice);
    std::vector<BYTE>().swap(lk.data);
    if (sub % levels == 0)
    {
        mipsDirty = true;
        device->dirty |= DIRTY_TEXTURES;
    }
    return D3D_OK;
}

void Storage::Upload(UINT sub, const D3DBOX& b, const BYTE* data, UINT pitch, UINT slice)
{
    if (!resource)
        return;
    LOCK_DEVICE(device);
    UINT level = sub % levels;
    D3D11_BOX box;
    box.left = b.Left;
    box.top = b.Top;
    box.front = b.Front;
    box.right = b.Right;
    box.bottom = b.Bottom;
    box.back = std::max(b.Back, b.Front + 1);
    if (fi.compressed)
    {
        // the D3D11 texture is padded to whole blocks
        box.right = std::min(Align4(box.right), Align4(std::max(1u, Align4(width) >> level)));
        box.bottom = std::min(Align4(box.bottom), Align4(std::max(1u, Align4(height) >> level)));
    }
    UINT w = b.Right - b.Left, h = b.Bottom - b.Top, d = box.back - box.front;
    g_frame.uploadKB += (UINT)(((size_t)slice * d) >> 10);
    if (fi.conv != CONV_NONE)
    {
        UINT gpuPitch = w * fi.gpuBytes;
        UINT gpuSlice = gpuPitch * h;
        std::vector<BYTE> tmp((size_t)gpuSlice * d);
        for (UINT z = 0; z < d; z++)
            for (UINT y = 0; y < h; y++)
                ConvertRow(fi.conv, data + (size_t)z * slice + (size_t)y * pitch, tmp.data() + (size_t)z * gpuSlice + (size_t)y * gpuPitch, w);
        device->ctx->UpdateSubresource(resource.Get(), sub, &box, tmp.data(), gpuPitch, gpuSlice);
    }
    else
        device->ctx->UpdateSubresource(resource.Get(), sub, &box, data, pitch, slice);
}

void Storage::Readback(UINT sub, const D3DBOX& b, BYTE* data, UINT pitch, UINT slice)
{
    if (!resource || type == D3DRTYPE_VOLUMETEXTURE)
        return;
    LOCK_DEVICE(device);
    g_frame.readbacks++;
    UINT w = b.Right - b.Left, h = b.Bottom - b.Top;
    ComPtr<ID3D11Resource> src = resource;
    UINT srcSub = sub;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = fi.compressed ? Align4(w) : w;
    desc.Height = fi.compressed ? Align4(h) : h;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = fi.resource;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (samples > 1)
    {
        // resolve first
        D3D11_TEXTURE2D_DESC rd{};
        ((ID3D11Texture2D*)resource.Get())->GetDesc(&rd);
        rd.SampleDesc.Count = 1;
        rd.SampleDesc.Quality = 0;
        rd.BindFlags = 0;
        rd.MiscFlags = 0;
        ComPtr<ID3D11Texture2D> resolved;
        if (FAILED(device->dev->CreateTexture2D(&rd, nullptr, resolved.GetAddressOf())))
            return;
        device->ctx->ResolveSubresource(resolved.Get(), 0, resource.Get(), sub, fi.rtv);
        src = resolved;
        srcSub = 0;
    }
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device->dev->CreateTexture2D(&desc, nullptr, staging.GetAddressOf())))
        return;
    D3D11_BOX box{ b.Left, b.Top, 0, b.Left + desc.Width, b.Top + desc.Height, 1 };
    device->ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, src.Get(), srcSub, &box);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(device->ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
        return;
    UINT rows = RowCount(fi, h);
    UINT copy = std::min(pitch, RowPitch(fi, w));
    if (fi.conv == CONV_NONE)
        for (UINT y = 0; y < rows; y++)
            memcpy(data + (size_t)y * pitch, (const BYTE*)m.pData + (size_t)y * m.RowPitch, copy);
    device->ctx->Unmap(staging.Get(), 0);
    (void)slice;
}

// ---------------------------------------------------------------- surfaces

Surface::Surface(Device* d, std::shared_ptr<Storage> s, UINT lv, UINT ly, IUnknown* c)
    : container(c), device(d), storage(std::move(s)), level(lv), layer(ly)
{
    sub = storage->Sub(level, layer);
}

HRESULT STDMETHODCALLTYPE Surface::QueryInterface(REFIID riid, void** ppv)
{
    if (!ppv)
        return E_POINTER;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DResource9) || riid == __uuidof(IDirect3DSurface9))
    {
        *ppv = static_cast<IDirect3DSurface9*>(this);
        AddRef();
        return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE Surface::AddRef()
{
    if (container)
        return container->AddRef();
    return ++refCount;
}

ULONG STDMETHODCALLTYPE Surface::Release()
{
    if (container)
        return container->Release();
    ULONG r = --refCount;
    if (r == 0)
    {
        if (device == g_liveDevice)
            device->RetireTexture(storage);
        delete this;
    }
    return r;
}

HRESULT STDMETHODCALLTYPE Surface::GetDevice(IDirect3DDevice9** out)
{
    if (!out)
        return D3DERR_INVALIDCALL;
    *out = device;
    device->AddRef();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Surface::GetContainer(REFIID riid, void** out)
{
    if (!out)
        return D3DERR_INVALIDCALL;
    if (container)
        return container->QueryInterface(riid, out);
    return device->QueryInterface(riid, out);
}

HRESULT STDMETHODCALLTYPE Surface::GetDesc(D3DSURFACE_DESC* desc)
{
    if (!desc)
        return D3DERR_INVALIDCALL;
    desc->Format = storage->format;
    desc->Type = D3DRTYPE_SURFACE;
    desc->Usage = storage->usage;
    desc->Pool = storage->pool;
    desc->MultiSampleType = storage->samples > 1 ? (D3DMULTISAMPLE_TYPE)storage->samples : D3DMULTISAMPLE_NONE;
    desc->MultiSampleQuality = 0;
    desc->Width = Width();
    desc->Height = Height();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Surface::LockRect(D3DLOCKED_RECT* lr, const RECT* rect, DWORD flags)
{
    if (!lr)
        return D3DERR_INVALIDCALL;
    D3DBOX box, *pb = nullptr;
    if (rect)
    {
        box = { (UINT)rect->left, (UINT)rect->top, (UINT)rect->right, (UINT)rect->bottom, 0, 1 };
        pb = &box;
    }
    UINT slice;
    UINT pitch;
    HRESULT hr = storage->LockSub(sub, pb, flags, &lr->pBits, &pitch, &slice);
    lr->Pitch = (INT)pitch;
    return hr;
}

HRESULT STDMETHODCALLTYPE Surface::UnlockRect() { return storage->UnlockSub(sub); }
HRESULT STDMETHODCALLTYPE Surface::GetDC(HDC*) { return D3DERR_INVALIDCALL; }
HRESULT STDMETHODCALLTYPE Surface::ReleaseDC(HDC) { return D3DERR_INVALIDCALL; }

// ---------------------------------------------------------------- volumes

HRESULT STDMETHODCALLTYPE Volume::QueryInterface(REFIID riid, void** ppv)
{
    if (!ppv)
        return E_POINTER;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DVolume9))
    {
        *ppv = static_cast<IDirect3DVolume9*>(this);
        AddRef();
        return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
}

HRESULT STDMETHODCALLTYPE Volume::GetDevice(IDirect3DDevice9** out)
{
    if (!out)
        return D3DERR_INVALIDCALL;
    *out = device;
    device->AddRef();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Volume::GetDesc(D3DVOLUME_DESC* desc)
{
    if (!desc)
        return D3DERR_INVALIDCALL;
    desc->Format = storage->format;
    desc->Type = D3DRTYPE_VOLUME;
    desc->Usage = storage->usage;
    desc->Pool = storage->pool;
    desc->Width = storage->LevelWidth(level);
    desc->Height = storage->LevelHeight(level);
    desc->Depth = storage->LevelDepth(level);
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Volume::LockBox(D3DLOCKED_BOX* lb, const D3DBOX* box, DWORD flags)
{
    if (!lb)
        return D3DERR_INVALIDCALL;
    UINT pitch, slice;
    HRESULT hr = storage->LockSub(level, box, flags, &lb->pBits, &pitch, &slice);
    lb->RowPitch = (INT)pitch;
    lb->SlicePitch = (INT)slice;
    return hr;
}

HRESULT STDMETHODCALLTYPE Volume::UnlockBox() { return storage->UnlockSub(level); }

// ---------------------------------------------------------------- textures

Texture::~Texture()
{
    if (device == g_liveDevice)
        device->RetireTexture(storage);
}

void Texture::Init()
{
    for (UINT i = 0; i < storage->D3D9Levels(); i++)
        surfaces.emplace_back(new Surface(device, storage, i, 0, this));
}

HRESULT STDMETHODCALLTYPE Texture::GetLevelDesc(UINT level, D3DSURFACE_DESC* desc)
{
    if (level >= surfaces.size())
        return D3DERR_INVALIDCALL;
    return surfaces[level]->GetDesc(desc);
}

HRESULT STDMETHODCALLTYPE Texture::GetSurfaceLevel(UINT level, IDirect3DSurface9** out)
{
    if (!out || level >= surfaces.size())
        return D3DERR_INVALIDCALL;
    *out = surfaces[level].get();
    (*out)->AddRef();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Texture::LockRect(UINT level, D3DLOCKED_RECT* lr, const RECT* rect, DWORD flags)
{
    if (level >= surfaces.size())
        return D3DERR_INVALIDCALL;
    return surfaces[level]->LockRect(lr, rect, flags);
}

HRESULT STDMETHODCALLTYPE Texture::UnlockRect(UINT level)
{
    if (level >= surfaces.size())
        return D3DERR_INVALIDCALL;
    return surfaces[level]->UnlockRect();
}

void CubeTexture::Init()
{
    UINT n = storage->D3D9Levels();
    for (UINT f = 0; f < 6; f++)
        for (UINT i = 0; i < n; i++)
            surfaces.emplace_back(new Surface(device, storage, i, f, this));
}

HRESULT STDMETHODCALLTYPE CubeTexture::GetLevelDesc(UINT level, D3DSURFACE_DESC* desc)
{
    if (level >= storage->D3D9Levels())
        return D3DERR_INVALIDCALL;
    return surfaces[level]->GetDesc(desc);
}

HRESULT STDMETHODCALLTYPE CubeTexture::GetCubeMapSurface(D3DCUBEMAP_FACES face, UINT level, IDirect3DSurface9** out)
{
    UINT n = storage->D3D9Levels();
    if (!out || level >= n || (UINT)face >= 6)
        return D3DERR_INVALIDCALL;
    *out = surfaces[face * n + level].get();
    (*out)->AddRef();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE CubeTexture::LockRect(D3DCUBEMAP_FACES face, UINT level, D3DLOCKED_RECT* lr, const RECT* rect, DWORD flags)
{
    UINT n = storage->D3D9Levels();
    if (level >= n || (UINT)face >= 6)
        return D3DERR_INVALIDCALL;
    return surfaces[face * n + level]->LockRect(lr, rect, flags);
}

HRESULT STDMETHODCALLTYPE CubeTexture::UnlockRect(D3DCUBEMAP_FACES face, UINT level)
{
    UINT n = storage->D3D9Levels();
    if (level >= n || (UINT)face >= 6)
        return D3DERR_INVALIDCALL;
    return surfaces[face * n + level]->UnlockRect();
}

void VolumeTexture::Init()
{
    for (UINT i = 0; i < storage->D3D9Levels(); i++)
        volumes.emplace_back(new Volume(device, storage, i, this));
}

HRESULT STDMETHODCALLTYPE VolumeTexture::GetLevelDesc(UINT level, D3DVOLUME_DESC* desc)
{
    if (level >= volumes.size())
        return D3DERR_INVALIDCALL;
    return volumes[level]->GetDesc(desc);
}

HRESULT STDMETHODCALLTYPE VolumeTexture::GetVolumeLevel(UINT level, IDirect3DVolume9** out)
{
    if (!out || level >= volumes.size())
        return D3DERR_INVALIDCALL;
    *out = volumes[level].get();
    (*out)->AddRef();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE VolumeTexture::LockBox(UINT level, D3DLOCKED_BOX* lb, const D3DBOX* box, DWORD flags)
{
    if (level >= volumes.size())
        return D3DERR_INVALIDCALL;
    return volumes[level]->LockBox(lb, box, flags);
}

HRESULT STDMETHODCALLTYPE VolumeTexture::UnlockBox(UINT level)
{
    if (level >= volumes.size())
        return D3DERR_INVALIDCALL;
    return volumes[level]->UnlockBox();
}

Storage* StoragePtr(IDirect3DBaseTexture9* t)
{
    if (!t)
        return nullptr;
    switch (t->GetType())
    {
    case D3DRTYPE_TEXTURE: return static_cast<Texture*>(t)->storage.get();
    case D3DRTYPE_CUBETEXTURE: return static_cast<CubeTexture*>(t)->storage.get();
    case D3DRTYPE_VOLUMETEXTURE: return static_cast<VolumeTexture*>(t)->storage.get();
    default: return nullptr;
    }
}

std::shared_ptr<Storage> StorageOf(IDirect3DBaseTexture9* t)
{
    if (!t)
        return nullptr;
    switch (t->GetType())
    {
    case D3DRTYPE_TEXTURE: return static_cast<Texture*>(t)->storage;
    case D3DRTYPE_CUBETEXTURE: return static_cast<CubeTexture*>(t)->storage;
    case D3DRTYPE_VOLUMETEXTURE: return static_cast<VolumeTexture*>(t)->storage;
    default: return nullptr;
    }
}

// ---------------------------------------------------------------- buffers

HRESULT BufferCore::Create(Device* d, UINT s, DWORD u, D3DPOOL p, UINT bind)
{
    device = d;
    size = s;
    usage = u;
    pool = p;
    if (p == D3DPOOL_SYSTEMMEM || p == D3DPOOL_SCRATCH)
    {
        cpu.resize(s);
        return D3D_OK;
    }
    dynamic = (u & D3DUSAGE_DYNAMIC) != 0;
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = std::max(16u, (s + 15) & ~15u);
    desc.Usage = dynamic ? D3D11_USAGE_DYNAMIC : D3D11_USAGE_DEFAULT;
    desc.CPUAccessFlags = dynamic ? D3D11_CPU_ACCESS_WRITE : 0;
    desc.BindFlags = bind;
    HRESULT hr = d->dev->CreateBuffer(&desc, nullptr, buffer.GetAddressOf());
    if (FAILED(hr))
    {
        Log("CreateBuffer failed %08X (%u bytes)", (UINT)hr, s);
        return D3DERR_OUTOFVIDEOMEMORY;
    }
    return D3D_OK;
}

HRESULT BufferCore::Lock(UINT offset, UINT len, void** data, DWORD flags)
{
    ScopedTimer timer(g_frame.lock);
    g_frame.locks++;
    if (!data)
        return D3DERR_INVALIDCALL;
    if (offset > size)
        offset = size;
    if (len == 0 || offset + len > size)
        len = size - offset;
    if (!buffer)
    {
        *data = cpu.data() + offset;
        return D3D_OK;
    }
    LOCK_DEVICE(device);
    if (dynamic)
    {
        if (!mapped)
        {
            D3D11_MAPPED_SUBRESOURCE m;
            D3D11_MAP type = (flags & D3DLOCK_DISCARD) ? D3D11_MAP_WRITE_DISCARD : D3D11_MAP_WRITE_NO_OVERWRITE;
            HRESULT hr = device->ctx->Map(buffer.Get(), 0, type, 0, &m);
            if (FAILED(hr))
                return D3DERR_INVALIDCALL;
            cpu.clear();
            mappedPtr = (BYTE*)m.pData;
            mapped = true;
        }
        lockCount++;
        *data = mappedPtr + offset;
        return D3D_OK;
    }
    if (lockCount > 0)
    {
        // a second lock: extend the open range to cover both
        UINT start = std::min(lockOffset, offset), end = std::max(lockOffset + lockSize, offset + len);
        std::vector<BYTE> grown(end - start, 0);
        memcpy(grown.data() + (lockOffset - start), cpu.data(), lockSize);
        cpu.swap(grown);
        lockOffset = start;
        lockSize = end - start;
        lockFlags &= flags;
        lockCount++;
        *data = cpu.data() + (offset - lockOffset);
        return D3D_OK;
    }
    lockOffset = offset;
    lockSize = len;
    lockFlags = flags;
    cpu.assign(len, 0);
    lockCount = 1;
    *data = cpu.data();
    return D3D_OK;
}

HRESULT BufferCore::Unlock()
{
    ScopedTimer timer(g_frame.lock);
    if (!buffer)
        return D3D_OK;
    LOCK_DEVICE(device);
    if (lockCount <= 0)
        return D3D_OK;
    if (--lockCount > 0)
        return D3D_OK;
    if (dynamic)
    {
        device->ctx->Unmap(buffer.Get(), 0);
        mapped = false;
        return D3D_OK;
    }
    if (!(lockFlags & D3DLOCK_READONLY) && lockSize > 0)
    {
        D3D11_BOX box{ lockOffset, 0, 0, lockOffset + lockSize, 1, 1 };
        device->ctx->UpdateSubresource(buffer.Get(), 0, &box, cpu.data(), 0, 0);
    }
    std::vector<BYTE>().swap(cpu);
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE VertexBuffer::GetDesc(D3DVERTEXBUFFER_DESC* desc)
{
    if (!desc)
        return D3DERR_INVALIDCALL;
    desc->Format = D3DFMT_VERTEXDATA;
    desc->Type = D3DRTYPE_VERTEXBUFFER;
    desc->Usage = core.usage;
    desc->Pool = core.pool;
    desc->Size = core.size;
    desc->FVF = fvf;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE IndexBuffer::GetDesc(D3DINDEXBUFFER_DESC* desc)
{
    if (!desc)
        return D3DERR_INVALIDCALL;
    desc->Format = format;
    desc->Type = D3DRTYPE_INDEXBUFFER;
    desc->Usage = core.usage;
    desc->Pool = core.pool;
    desc->Size = core.size;
    return D3D_OK;
}

// ---------------------------------------------------------------- declarations

VertexDeclaration::VertexDeclaration(Device* d, const D3DVERTEXELEMENT9* e) : device(d), id(NextObjectId())
{
    for (; e && e->Stream != 0xFF; e++)
    {
        elements.push_back(*e);
        if (e->Usage == D3DDECLUSAGE_POSITIONT) hasPositionT = true;
        if (e->Usage == D3DDECLUSAGE_COLOR && e->UsageIndex == 0) hasColor0 = true;
        if (e->Usage == D3DDECLUSAGE_TEXCOORD && e->UsageIndex == 0) hasTexCoord0 = true;
    }
}

HRESULT STDMETHODCALLTYPE VertexDeclaration::GetDevice(IDirect3DDevice9** out)
{
    if (!out)
        return D3DERR_INVALIDCALL;
    *out = device;
    device->AddRef();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE VertexDeclaration::GetDeclaration(D3DVERTEXELEMENT9* out, UINT* count)
{
    if (!count)
        return D3DERR_INVALIDCALL;
    UINT n = (UINT)elements.size() + 1;
    if (out)
    {
        memcpy(out, elements.data(), elements.size() * sizeof(D3DVERTEXELEMENT9));
        D3DVERTEXELEMENT9 end = D3DDECL_END();
        out[elements.size()] = end;
    }
    *count = n;
    return D3D_OK;
}

// ---------------------------------------------------------------- shaders

static size_t ShaderSize(const DWORD* f)
{
    const DWORD* p = f + 1;
    while (*p != 0x0000FFFF)   // D3DSIO_END
    {
        if ((*p & 0xFFFF) == 0xFFFE)
            p += (*p >> 16) + 1;   // comment
        else
            p++;
    }
    return (size_t)(p + 1 - f) * 4;
}

static const char* const TRANSLATOR_VERSION = "sasrt-d3d11-1";

bool CompileCached(const std::string& hlsl, bool pixel, std::vector<BYTE>& code)
{
    XXH64_hash_t hash = XXH64(hlsl.data(), hlsl.size(), XXH64(TRANSLATOR_VERSION, strlen(TRANSLATOR_VERSION), 0));
    wchar_t name[64];
    swprintf(name, 64, L"%016llX.%s", (unsigned long long)hash, pixel ? L"ps" : L"vs");
    std::wstring dir = g_modDirectory + L"\\ShaderCache";
    std::wstring path = dir + L"\\" + name;

    FILE* f = _wfopen(path.c_str(), L"rb");
    if (f)
    {
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        code.resize(n > 0 ? n : 0);
        bool ok = n > 0 && fread(code.data(), 1, n, f) == (size_t)n;
        fclose(f);
        if (ok)
            return true;
    }

    ScopedTimer timer(g_frame.compile);
    g_frame.compiles++;
    std::string error;
    if (!CompileHlsl(hlsl, pixel, code, error))
    {
        Log("HLSL compile failed: %s", error.c_str());
        return false;
    }
    CreateDirectoryW(dir.c_str(), nullptr);
    f = _wfopen(path.c_str(), L"wb");
    if (f)
    {
        fwrite(code.data(), 1, code.size(), f);
        fclose(f);
    }
    return true;
}

void DumpShaderError(const char* kind, const TranslatedShader& t, const std::string& hlsl, const std::string& error)
{
    XXH64_hash_t hash = XXH64(t.disassembly.data(), t.disassembly.size(), 0);
    std::wstring dir = g_modDirectory + L"\\ShaderErrors";
    CreateDirectoryW(dir.c_str(), nullptr);
    wchar_t name[64];
    swprintf(name, 64, L"\\%016llX.txt", (unsigned long long)hash);
    FILE* f = _wfopen((dir + name).c_str(), L"wb");
    if (!f)
        return;
    fprintf(f, "%s shader\n\n==== error\n%s\n\n==== disassembly\n%s\n\n==== hlsl\n%s\n", kind, error.c_str(), t.disassembly.c_str(), hlsl.c_str());
    fclose(f);
    Log("%s shader failed (%s), written to ShaderErrors\\%016llX.txt", kind, error.c_str(), (unsigned long long)hash);
}

static std::shared_ptr<ShaderData> FindShader(Device* d, const DWORD* f, size_t size, const char* kind)
{
    UINT64 hash = XXH64(f, size, 0);
    auto& slot = d->shaderCache[hash];
    if (!slot)
    {
        slot = std::make_shared<ShaderData>();
        slot->translated = TranslateShader(f, size);
        if (!slot->translated.ok)
            DumpShaderError(kind, slot->translated, slot->translated.hlsl, slot->translated.error);
        d->stats.shadersTranslated++;
    }
    return slot;
}

VertexShader::VertexShader(Device* d, const DWORD* f, size_t size) : device(d)
{
    function.assign(f, f + size / 4);
    data = FindShader(d, f, size, "vertex");
}

HRESULT STDMETHODCALLTYPE VertexShader::GetDevice(IDirect3DDevice9** out)
{
    if (!out)
        return D3DERR_INVALIDCALL;
    *out = device;
    device->AddRef();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE VertexShader::GetFunction(void* data, UINT* size)
{
    if (!size)
        return D3DERR_INVALIDCALL;
    UINT n = (UINT)(function.size() * 4);
    if (data)
    {
        if (*size < n)
            return D3DERR_INVALIDCALL;
        memcpy(data, function.data(), n);
    }
    *size = n;
    return D3D_OK;
}

static char InputType(DXGI_FORMAT f)
{
    switch (f)
    {
    case DXGI_FORMAT_R8G8B8A8_UINT:
    case DXGI_FORMAT_R10G10B10A2_UINT:
        return 'u';
    case DXGI_FORMAT_R16G16_SINT:
    case DXGI_FORMAT_R16G16B16A16_SINT:
        return 'i';
    default:
        return 'f';
    }
}

ShaderVariant* VertexShader::GetVariant(VertexDeclaration* decl)
{
    if (data->translated.hlsl.empty())
        return nullptr;
    if (decl)
    {
        auto it = data->byDecl.find(decl->id);
        if (it != data->byDecl.end())
            return it->second;
        ShaderVariant* v = GetVariantSlow(decl);
        data->byDecl[decl->id] = v;
        return v;
    }
    return GetVariantSlow(decl);
}

ShaderVariant* VertexShader::GetVariantSlow(VertexDeclaration* decl)
{
    std::vector<char> types;
    std::string key;
    for (auto& in : data->translated.inputs)
    {
        char t = 0;
        if (decl)
            for (auto& e : decl->elements)
                if (in.semantic == DeclUsageName(e.Usage) && in.index == e.UsageIndex)
                {
                    t = InputType(DeclTypeFormat((D3DDECLTYPE)e.Type));
                    break;
                }
        types.push_back(t);
        key += t ? t : '-';
    }
    auto& slot = data->variants[key];
    if (slot)
        return slot->failed ? nullptr : slot.get();
    slot.reset(new ShaderVariant());
    slot->id = NextObjectId();
    device->stats.shadersCompiled++;
    std::string hlsl = MakeVertexVariant(data->translated, types);
    if (!CompileCached(hlsl, false, slot->code) ||
        FAILED(device->dev->CreateVertexShader(slot->code.data(), slot->code.size(), nullptr, slot->vs.GetAddressOf())))
    {
        slot->failed = true;
        std::string error;
        std::vector<BYTE> dummy;
        CompileHlsl(hlsl, false, dummy, error);
        DumpShaderError("vertex", data->translated, hlsl, error);
        return nullptr;
    }
    return slot.get();
}

PixelShader::PixelShader(Device* d, const DWORD* f, size_t size) : device(d)
{
    function.assign(f, f + size / 4);
    data = FindShader(d, f, size, "pixel");
}

HRESULT STDMETHODCALLTYPE PixelShader::GetDevice(IDirect3DDevice9** out)
{
    if (!out)
        return D3DERR_INVALIDCALL;
    *out = device;
    device->AddRef();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE PixelShader::GetFunction(void* data, UINT* size)
{
    if (!size)
        return D3DERR_INVALIDCALL;
    UINT n = (UINT)(function.size() * 4);
    if (data)
    {
        if (*size < n)
            return D3DERR_INVALIDCALL;
        memcpy(data, function.data(), n);
    }
    *size = n;
    return D3D_OK;
}

ShaderVariant* PixelShader::Get(bool shadow)
{
    // the shadow-compare variant is only made for shaders that sample a 2D texture
    if (!data->translated.samplerMask || (data->translated.samplerMask & ~(data->translated.samplerCube | data->translated.samplerVolume)) == 0)
        shadow = false;
    ShaderVariant& v = data->variant[shadow];
    if (!data->compiled[shadow])
    {
        data->compiled[shadow] = true;
        v.id = NextObjectId();
        device->stats.shadersCompiled++;
        std::string hlsl = shadow ? "#define SHADOW 1\n" + data->translated.hlsl : data->translated.hlsl;
        if (data->translated.hlsl.empty() || !CompileCached(hlsl, true, v.code) ||
            FAILED(device->dev->CreatePixelShader(v.code.data(), v.code.size(), nullptr, v.ps.GetAddressOf())))
        {
            v.failed = true;
            std::string error;
            std::vector<BYTE> dummy;
            CompileHlsl(hlsl, true, dummy, error);
            DumpShaderError("pixel", data->translated, hlsl, error);
        }
    }
    return v.failed ? nullptr : &v;
}

size_t D3D9ShaderSize(const DWORD* f) { return ShaderSize(f); }

// ---------------------------------------------------------------- queries

HRESULT STDMETHODCALLTYPE Query::GetDevice(IDirect3DDevice9** out)
{
    if (!out)
        return D3DERR_INVALIDCALL;
    *out = device;
    device->AddRef();
    return D3D_OK;
}

DWORD STDMETHODCALLTYPE Query::GetDataSize()
{
    return type == D3DQUERYTYPE_OCCLUSION ? sizeof(DWORD) : sizeof(BOOL);
}

HRESULT STDMETHODCALLTYPE Query::Issue(DWORD flags)
{
    LOCK_DEVICE(device);
    if (!query)
        return D3D_OK;
    if (flags & D3DISSUE_BEGIN)
    {
        if (type == D3DQUERYTYPE_OCCLUSION)
            device->ctx->Begin(query.Get());
    }
    if (flags & D3DISSUE_END)
    {
        device->ctx->End(query.Get());
        issued = true;
    }
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Query::GetData(void* data, DWORD size, DWORD flags)
{
    LOCK_DEVICE(device);
    if (!query || !issued)
    {
        if (data && size >= sizeof(DWORD))
            *(DWORD*)data = type == D3DQUERYTYPE_OCCLUSION ? 0 : TRUE;
        return S_OK;
    }
    UINT getFlags = (flags & D3DGETDATA_FLUSH) ? 0 : D3D11_ASYNC_GETDATA_DONOTFLUSH;
    if (type == D3DQUERYTYPE_OCCLUSION)
    {
        UINT64 samples = 0;
        HRESULT hr = device->ctx->GetData(query.Get(), &samples, sizeof(samples), getFlags);
        if (hr != S_OK)
            return S_FALSE;
        if (data && size >= sizeof(DWORD))
            *(DWORD*)data = (DWORD)samples;
        return S_OK;
    }
    BOOL done = FALSE;
    HRESULT hr = device->ctx->GetData(query.Get(), &done, sizeof(done), getFlags);
    if (hr != S_OK)
        return S_FALSE;
    if (data && size >= sizeof(BOOL))
        *(BOOL*)data = TRUE;
    return S_OK;
}
