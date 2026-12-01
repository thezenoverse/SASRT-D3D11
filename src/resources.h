#pragma once
#include "pch.h"
#include "format.h"
#include "translator.h"

class Device;

// ---- shared bits of every IDirect3DResource9 ----
struct PrivateData
{
    std::vector<std::pair<GUID, std::vector<BYTE>>> entries;
    HRESULT Set(REFGUID guid, const void* data, DWORD size, DWORD flags);
    HRESULT Get(REFGUID guid, void* data, DWORD* size);
    HRESULT Free(REFGUID guid);
};

template<class I>
class Resource9 : public ComObject<I>
{
protected:
    Device* device;
    PrivateData privateData;
    DWORD priority = 0;

public:
    explicit Resource9(Device* d) : device(d) {}
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** out) override;
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID g, const void* d, DWORD s, DWORD f) override { return privateData.Set(g, d, s, f); }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID g, void* d, DWORD* s) override { return privateData.Get(g, d, s); }
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID g) override { return privateData.Free(g); }
    DWORD STDMETHODCALLTYPE SetPriority(DWORD p) override { DWORD o = priority; priority = p; return o; }
    DWORD STDMETHODCALLTYPE GetPriority() override { return priority; }
    void STDMETHODCALLTYPE PreLoad() override {}
};

// ---- texture storage, shared by textures and their surfaces / volumes ----
class Storage
{
public:
    Device* device;
    D3DFORMAT format;
    FormatInfo fi;
    D3DPOOL pool;
    DWORD usage;
    D3DRESOURCETYPE type;          // TEXTURE, CUBETEXTURE, VOLUMETEXTURE or SURFACE (standalone)
    UINT width, height, depth;
    UINT levels;                   // D3D11 mip count
    UINT layers;                   // 6 for cube maps
    UINT samples, quality;
    bool cpuOnly = false;          // SYSTEMMEM / SCRATCH: lives in memory only
    bool nullFormat = false;       // D3DFMT_NULL render target (no color writes)
    bool autoGen = false;
    bool mipsDirty = false;

    ComPtr<ID3D11Resource> resource;
    ComPtr<ID3D11ShaderResourceView> srv, srvSrgb;
    std::vector<std::vector<BYTE>> cpu;                   // per subresource, cpuOnly
    std::vector<ComPtr<ID3D11RenderTargetView>> rtv, rtvSrgb;
    std::vector<ComPtr<ID3D11DepthStencilView>> dsv[4];  // flags: 0, read-only depth, read-only stencil, both

    struct Lock { bool locked = false; D3DBOX box{}; DWORD flags = 0; std::vector<BYTE> data; UINT pitch = 0, slice = 0; };
    std::vector<Lock> locks;

    ~Storage();
    HRESULT Create(Device* device, D3DRESOURCETYPE type, UINT w, UINT h, UINT d, UINT levels, DWORD usage,
        D3DFORMAT format, D3DPOOL pool, D3DMULTISAMPLE_TYPE ms = D3DMULTISAMPLE_NONE, DWORD quality = 0);
    void Wrap(Device* device, ID3D11Texture2D* tex, D3DFORMAT format, DWORD usage);   // the back buffer

    UINT Sub(UINT level, UINT layer) const { return level + layer * levels; }
    UINT LevelWidth(UINT level) const { return std::max(1u, width >> level); }
    UINT LevelHeight(UINT level) const { return std::max(1u, height >> level); }
    UINT LevelDepth(UINT level) const { return std::max(1u, depth >> level); }
    UINT D3D9Levels() const { return autoGen ? 1 : levels; }
    bool IsDepth() const { return fi.depth; }

    ID3D11RenderTargetView* GetRTV(UINT sub, bool srgb);
    ID3D11DepthStencilView* GetDSV(UINT sub, UINT readOnly);
    ID3D11ShaderResourceView* GetSRV(bool srgb);

    HRESULT LockSub(UINT sub, const D3DBOX* box, DWORD flags, void** ptr, UINT* pitch, UINT* slice);
    HRESULT UnlockSub(UINT sub);
    void Upload(UINT sub, const D3DBOX& box, const BYTE* data, UINT pitch, UINT slice);   // D3D9-layout data
    void Readback(UINT sub, const D3DBOX& box, BYTE* data, UINT pitch, UINT slice);       // into D3D9 layout
    void GenerateMipsIfNeeded();
};

class Surface : public IDirect3DSurface9
{
    std::atomic<ULONG> refCount{ 1 };
    IUnknown* container;            // texture / swap chain, or null when standalone
    PrivateData privateData;
    DWORD priority = 0;

public:
    Device* device;
    std::shared_ptr<Storage> storage;
    UINT level, layer, sub;

    Surface(Device* device, std::shared_ptr<Storage> storage, UINT level, UINT layer, IUnknown* container);
    virtual ~Surface() = default;

    UINT Width() const { return storage->LevelWidth(level); }
    UINT Height() const { return storage->LevelHeight(level); }
    ID3D11RenderTargetView* RTV(bool srgb) { return storage->GetRTV(sub, srgb); }
    ID3D11DepthStencilView* DSV(UINT ro) { return storage->GetDSV(sub, ro); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** out) override;
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID g, const void* d, DWORD s, DWORD f) override { return privateData.Set(g, d, s, f); }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID g, void* d, DWORD* s) override { return privateData.Get(g, d, s); }
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID g) override { return privateData.Free(g); }
    DWORD STDMETHODCALLTYPE SetPriority(DWORD p) override { DWORD o = priority; priority = p; return o; }
    DWORD STDMETHODCALLTYPE GetPriority() override { return priority; }
    void STDMETHODCALLTYPE PreLoad() override {}
    D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override { return D3DRTYPE_SURFACE; }
    HRESULT STDMETHODCALLTYPE GetContainer(REFIID riid, void** out) override;
    HRESULT STDMETHODCALLTYPE GetDesc(D3DSURFACE_DESC* desc) override;
    HRESULT STDMETHODCALLTYPE LockRect(D3DLOCKED_RECT* lr, const RECT* rect, DWORD flags) override;
    HRESULT STDMETHODCALLTYPE UnlockRect() override;
    HRESULT STDMETHODCALLTYPE GetDC(HDC* dc) override;
    HRESULT STDMETHODCALLTYPE ReleaseDC(HDC dc) override;
};

class Volume : public IDirect3DVolume9
{
    IUnknown* container;
    PrivateData privateData;

public:
    Device* device;
    std::shared_ptr<Storage> storage;
    UINT level;

    Volume(Device* d, std::shared_ptr<Storage> s, UINT l, IUnknown* c) : container(c), device(d), storage(std::move(s)), level(l) {}
    virtual ~Volume() = default;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override;
    ULONG STDMETHODCALLTYPE AddRef() override { return container->AddRef(); }
    ULONG STDMETHODCALLTYPE Release() override { return container->Release(); }
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** out) override;
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID g, const void* d, DWORD s, DWORD f) override { return privateData.Set(g, d, s, f); }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID g, void* d, DWORD* s) override { return privateData.Get(g, d, s); }
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID g) override { return privateData.Free(g); }
    HRESULT STDMETHODCALLTYPE GetContainer(REFIID riid, void** out) override { return container->QueryInterface(riid, out); }
    HRESULT STDMETHODCALLTYPE GetDesc(D3DVOLUME_DESC* desc) override;
    HRESULT STDMETHODCALLTYPE LockBox(D3DLOCKED_BOX* lb, const D3DBOX* box, DWORD flags) override;
    HRESULT STDMETHODCALLTYPE UnlockBox() override;
};

// Common texture behaviour (IDirect3DBaseTexture9 part).
template<class I>
class TextureBase : public Resource9<I>
{
public:
    std::shared_ptr<Storage> storage;
    DWORD lod = 0;
    D3DTEXTUREFILTERTYPE autoGenFilter = D3DTEXF_LINEAR;

    explicit TextureBase(Device* d) : Resource9<I>(d) {}
    DWORD STDMETHODCALLTYPE SetLOD(DWORD l) override { DWORD o = lod; lod = l; return o; }
    DWORD STDMETHODCALLTYPE GetLOD() override { return lod; }
    DWORD STDMETHODCALLTYPE GetLevelCount() override { return storage->D3D9Levels(); }
    HRESULT STDMETHODCALLTYPE SetAutoGenFilterType(D3DTEXTUREFILTERTYPE f) override { autoGenFilter = f; return D3D_OK; }
    D3DTEXTUREFILTERTYPE STDMETHODCALLTYPE GetAutoGenFilterType() override { return autoGenFilter; }
    void STDMETHODCALLTYPE GenerateMipSubLevels() override { storage->mipsDirty = true; storage->GenerateMipsIfNeeded(); }
};

class Texture : public TextureBase<IDirect3DTexture9>
{
public:
    std::vector<std::unique_ptr<Surface>> surfaces;
    explicit Texture(Device* d) : TextureBase(d) {}
    ~Texture() override;
    void Init();
    D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override { return D3DRTYPE_TEXTURE; }
    HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT level, D3DSURFACE_DESC* desc) override;
    HRESULT STDMETHODCALLTYPE GetSurfaceLevel(UINT level, IDirect3DSurface9** out) override;
    HRESULT STDMETHODCALLTYPE LockRect(UINT level, D3DLOCKED_RECT* lr, const RECT* rect, DWORD flags) override;
    HRESULT STDMETHODCALLTYPE UnlockRect(UINT level) override;
    HRESULT STDMETHODCALLTYPE AddDirtyRect(const RECT*) override { return D3D_OK; }
};

class CubeTexture : public TextureBase<IDirect3DCubeTexture9>
{
public:
    std::vector<std::unique_ptr<Surface>> surfaces;   // face * levels + level
    explicit CubeTexture(Device* d) : TextureBase(d) {}
    void Init();
    D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override { return D3DRTYPE_CUBETEXTURE; }
    HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT level, D3DSURFACE_DESC* desc) override;
    HRESULT STDMETHODCALLTYPE GetCubeMapSurface(D3DCUBEMAP_FACES face, UINT level, IDirect3DSurface9** out) override;
    HRESULT STDMETHODCALLTYPE LockRect(D3DCUBEMAP_FACES face, UINT level, D3DLOCKED_RECT* lr, const RECT* rect, DWORD flags) override;
    HRESULT STDMETHODCALLTYPE UnlockRect(D3DCUBEMAP_FACES face, UINT level) override;
    HRESULT STDMETHODCALLTYPE AddDirtyRect(D3DCUBEMAP_FACES, const RECT*) override { return D3D_OK; }
};

class VolumeTexture : public TextureBase<IDirect3DVolumeTexture9>
{
public:
    std::vector<std::unique_ptr<Volume>> volumes;
    explicit VolumeTexture(Device* d) : TextureBase(d) {}
    void Init();
    D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override { return D3DRTYPE_VOLUMETEXTURE; }
    HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT level, D3DVOLUME_DESC* desc) override;
    HRESULT STDMETHODCALLTYPE GetVolumeLevel(UINT level, IDirect3DVolume9** out) override;
    HRESULT STDMETHODCALLTYPE LockBox(UINT level, D3DLOCKED_BOX* lb, const D3DBOX* box, DWORD flags) override;
    HRESULT STDMETHODCALLTYPE UnlockBox(UINT level) override;
    HRESULT STDMETHODCALLTYPE AddDirtyBox(const D3DBOX*) override { return D3D_OK; }
};

// Storage behind any IDirect3DBaseTexture9 we created.
std::shared_ptr<Storage> StorageOf(IDirect3DBaseTexture9* t);
Storage* StoragePtr(IDirect3DBaseTexture9* t);   // without the reference count traffic

// ---- buffers ----
class BufferCore
{
public:
    Device* device = nullptr;
    ComPtr<ID3D11Buffer> buffer;
    UINT size = 0;
    DWORD usage = 0;
    D3DPOOL pool = D3DPOOL_DEFAULT;
    bool dynamic = false;
    std::vector<BYTE> cpu;          // SYSTEMMEM buffers, and the data of an open static lock
    UINT lockOffset = 0, lockSize = 0;
    DWORD lockFlags = 0;
    bool mapped = false;
    BYTE* mappedPtr = nullptr;
    int lockCount = 0;

    HRESULT Create(Device* d, UINT size, DWORD usage, D3DPOOL pool, UINT bind);
    HRESULT Lock(UINT offset, UINT size, void** data, DWORD flags);
    HRESULT Unlock();
};

class VertexBuffer : public Resource9<IDirect3DVertexBuffer9>
{
public:
    BufferCore core;
    DWORD fvf = 0;
    explicit VertexBuffer(Device* d) : Resource9(d) {}
    D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override { return D3DRTYPE_VERTEXBUFFER; }
    HRESULT STDMETHODCALLTYPE Lock(UINT o, UINT s, void** p, DWORD f) override { return core.Lock(o, s, p, f); }
    HRESULT STDMETHODCALLTYPE Unlock() override { return core.Unlock(); }
    HRESULT STDMETHODCALLTYPE GetDesc(D3DVERTEXBUFFER_DESC* desc) override;
};

class IndexBuffer : public Resource9<IDirect3DIndexBuffer9>
{
public:
    BufferCore core;
    D3DFORMAT format = D3DFMT_INDEX16;
    explicit IndexBuffer(Device* d) : Resource9(d) {}
    D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override { return D3DRTYPE_INDEXBUFFER; }
    HRESULT STDMETHODCALLTYPE Lock(UINT o, UINT s, void** p, DWORD f) override { return core.Lock(o, s, p, f); }
    HRESULT STDMETHODCALLTYPE Unlock() override { return core.Unlock(); }
    HRESULT STDMETHODCALLTYPE GetDesc(D3DINDEXBUFFER_DESC* desc) override;
};

// ---- vertex declarations and shaders ----
class VertexDeclaration : public ComObject<IDirect3DVertexDeclaration9>
{
public:
    Device* device;
    std::vector<D3DVERTEXELEMENT9> elements;   // without the D3DDECL_END
    DWORD fvf = 0;
    bool hasPositionT = false;
    bool hasColor0 = false, hasTexCoord0 = false;
    UINT64 id;
    // input layouts, keyed by vertex shader variant id and instancing setup
    std::unordered_map<UINT64, ComPtr<ID3D11InputLayout>> layouts;

    VertexDeclaration(Device* d, const D3DVERTEXELEMENT9* e);
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** out) override;
    HRESULT STDMETHODCALLTYPE GetDeclaration(D3DVERTEXELEMENT9* out, UINT* count) override;
};

struct ShaderVariant
{
    UINT64 id = 0;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    std::vector<BYTE> code;
    bool failed = false;
};

// Translation and compiled variants of one piece of D3D9 bytecode. The game recreates its shaders
// when the device is reset; this lets that reuse the work instead of translating again.
struct ShaderData
{
    TranslatedShader translated;
    std::unordered_map<std::string, std::unique_ptr<ShaderVariant>> variants;   // vertex: by input types
    std::unordered_map<UINT64, ShaderVariant*> byDecl;                          // vertex: by declaration id
    ShaderVariant variant[2];      // pixel: [1] with shadow-map comparisons
    bool compiled[2] = {};
};

class VertexShader : public ComObject<IDirect3DVertexShader9>
{
public:
    Device* device;
    std::vector<DWORD> function;
    std::shared_ptr<ShaderData> data;   // shared by every shader with the same bytecode

    VertexShader(Device* d, const DWORD* f, size_t size);
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** out) override;
    HRESULT STDMETHODCALLTYPE GetFunction(void* data, UINT* size) override;
    ShaderVariant* GetVariant(VertexDeclaration* decl);
    ShaderVariant* GetVariantSlow(VertexDeclaration* decl);
};

class PixelShader : public ComObject<IDirect3DPixelShader9>
{
public:
    Device* device;
    std::vector<DWORD> function;
    std::shared_ptr<ShaderData> data;

    PixelShader(Device* d, const DWORD* f, size_t size);
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** out) override;
    HRESULT STDMETHODCALLTYPE GetFunction(void* data, UINT* size) override;
    ShaderVariant* Get(bool shadow);
};

class Query : public ComObject<IDirect3DQuery9>
{
public:
    Device* device;
    D3DQUERYTYPE type;
    ComPtr<ID3D11Query> query;
    bool issued = false;

    Query(Device* d, D3DQUERYTYPE t) : device(d), type(t) {}
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** out) override;
    D3DQUERYTYPE STDMETHODCALLTYPE GetType() override { return type; }
    DWORD STDMETHODCALLTYPE GetDataSize() override;
    HRESULT STDMETHODCALLTYPE Issue(DWORD flags) override;
    HRESULT STDMETHODCALLTYPE GetData(void* data, DWORD size, DWORD flags) override;
};

// Compile with the on-disk cache (mod folder\ShaderCache).
bool CompileCached(const std::string& hlsl, bool pixel, std::vector<BYTE>& code);
void DumpShaderError(const char* kind, const TranslatedShader& t, const std::string& hlsl, const std::string& error);
UINT64 NextObjectId();
size_t D3D9ShaderSize(const DWORD* function);
