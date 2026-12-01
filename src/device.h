#pragma once
#include "pch.h"
#include "resources.h"
#include <bitset>
#include <set>

constexpr UINT MAX_SAMPLERS = 20;     // 16 pixel + 4 vertex (D3DVERTEXTEXTURESAMPLER0..3)
constexpr UINT MAX_STREAMS = 16;
constexpr UINT MAX_TRANSFORMS = 25;   // VIEW, PROJECTION, TEXTURE0..7 ... WORLD stored at 24

inline UINT SamplerSlot(DWORD sampler)
{
    return sampler >= D3DVERTEXTEXTURESAMPLER0 ? 16 + (sampler - D3DVERTEXTEXTURESAMPLER0) : sampler;
}
inline int TransformSlot(D3DTRANSFORMSTATETYPE t)
{
    if (t == D3DTS_WORLD) return 24;
    if ((UINT)t < 24) return (int)t;
    return -1;
}

// Everything a state block can capture.
struct State
{
    DWORD rs[256];
    DWORD samp[MAX_SAMPLERS][14];
    DWORD tss[8][33];
    ComPtr<IDirect3DBaseTexture9> tex[MAX_SAMPLERS];
    ComPtr<VertexShader> vs;
    ComPtr<PixelShader> ps;
    ComPtr<VertexDeclaration> decl;
    DWORD fvf = 0;
    float vsF[256][4];
    float psF[256][4];
    int vsI[16][4], psI[16][4];
    BOOL vsB[16], psB[16];
    struct Stream { ComPtr<VertexBuffer> vb; UINT offset = 0, stride = 0, freq = 1; } streams[MAX_STREAMS];
    ComPtr<IndexBuffer> ib;
    D3DVIEWPORT9 viewport{};
    RECT scissor{};
    D3DMATRIX transforms[MAX_TRANSFORMS];
    D3DMATERIAL9 material{};
    float clipPlanes[6][4];
};

struct StateMask
{
    std::bitset<256> rs;
    std::bitset<MAX_SAMPLERS * 14> samp;
    std::bitset<8 * 33> tss;
    std::bitset<MAX_SAMPLERS> tex;
    bool vs = false, ps = false, decl = false, ib = false, viewport = false, scissor = false, material = false;
    std::bitset<256> vsF, psF;
    std::bitset<16> vsI, psI, vsB, psB;
    std::bitset<MAX_STREAMS> stream, freq;
    std::bitset<MAX_TRANSFORMS> transforms;
    std::bitset<6> clip;
    void All();
};

class Device;

class StateBlock : public ComObject<IDirect3DStateBlock9>
{
public:
    Device* device;
    State state;
    StateMask mask;
    explicit StateBlock(Device* d) : device(d) {}
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** out) override;
    HRESULT STDMETHODCALLTYPE Capture() override;
    HRESULT STDMETHODCALLTYPE Apply() override;
};

class SwapChain9 : public ComObject<IDirect3DSwapChain9>
{
public:
    Device* device;
    explicit SwapChain9(Device* d) : device(d) {}
    HRESULT STDMETHODCALLTYPE Present(const RECT* s, const RECT* d, HWND w, const RGNDATA* r, DWORD flags) override;
    HRESULT STDMETHODCALLTYPE GetFrontBufferData(IDirect3DSurface9* dst) override;
    HRESULT STDMETHODCALLTYPE GetBackBuffer(UINT i, D3DBACKBUFFER_TYPE t, IDirect3DSurface9** out) override;
    HRESULT STDMETHODCALLTYPE GetRasterStatus(D3DRASTER_STATUS* s) override;
    HRESULT STDMETHODCALLTYPE GetDisplayMode(D3DDISPLAYMODE* m) override;
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** out) override;
    HRESULT STDMETHODCALLTYPE GetPresentParameters(D3DPRESENT_PARAMETERS* pp) override;
};

enum DirtyFlags : UINT
{
    DIRTY_TARGETS = 1 << 0,
    DIRTY_VIEWPORT = 1 << 1,
    DIRTY_SCISSOR = 1 << 2,
    DIRTY_BLEND = 1 << 3,
    DIRTY_DEPTH = 1 << 4,
    DIRTY_RASTER = 1 << 5,
    DIRTY_SAMPLERS = 1 << 6,
    DIRTY_VSCONST = 1 << 7,
    DIRTY_PSCONST = 1 << 8,
    DIRTY_SHARED = 1 << 9,
    DIRTY_FF = 1 << 10,
    DIRTY_TEXTURES = 1 << 11,     // textures, targets, or states that decide how they are bound
    DIRTY_SHADERS = 1 << 12,      // shaders, declaration, instancing
    DIRTY_ALL = 0xFFFFFFFF,
};

struct SharedConstants
{
    UINT booleans;
    UINT alphaFunc;
    float alphaRef;
    UINT depthMask;
    float halfPixel[4];
    UINT shadowMask;
    UINT pad[3];
    int intVS[16][4];
    int intPS[16][4];
};

struct FFConstants
{
    float wvp[16];
    float viewport[4];     // x, y, 1/w, 1/h
    float tfactor[4];
    UINT stage[4][4];      // colorop, colorarg1, colorarg2, alphaop
    UINT stage2[4][4];     // alphaarg1, alphaarg2, texcoord index, has texture
    UINT flags[4];         // has diffuse, has specular, specular enable
};

class Direct3D9;

class Device : public ComObject<IDirect3DDevice9>
{
public:
    std::recursive_mutex mutex;
    Direct3D9* d3d;
    D3DDEVICE_CREATION_PARAMETERS creation{};
    D3DPRESENT_PARAMETERS pp{};
    HWND window = nullptr;

    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11DeviceContext1> ctx1;
    ComPtr<IDXGIFactory2> factory;
    ComPtr<IDXGISwapChain1> swapChain;
    bool flipModel = false, tearing = false;
    ComPtr<Surface> backBuffer;
    ComPtr<Surface> autoDepth;
    ComPtr<SwapChain9> implicitSwapChain;
    LONG savedStyle = 0, savedExStyle = 0;
    bool windowStyled = false;

    // D3D9 state
    State state;
    State* upd = &state;                 // where Set* calls write (a state block while recording)
    StateBlock* recording = nullptr;
    ComPtr<Surface> rt[4];
    ComPtr<Surface> ds;
    BOOL softwareVP = FALSE;
    D3DGAMMARAMP gammaRamp{};
    UINT dirty = DIRTY_ALL;
    UINT samplerDirty = 0xFFFFF;

    // D3D11 objects and caches
    ComPtr<ID3D11Buffer> cbVS, cbPS, cbShared, cbFF, cbBlit;
    ComPtr<ID3D11Buffer> upVB, upIB;
    UINT upVBPos = 0, upIBPos = 0;
    static constexpr UINT UP_VB_SIZE = 8 * 1024 * 1024, UP_IB_SIZE = 2 * 1024 * 1024;
    std::unordered_map<UINT64, ComPtr<ID3D11BlendState>> blendStates;
    std::unordered_map<UINT64, ComPtr<ID3D11DepthStencilState>> depthStates;
    std::unordered_map<UINT64, ComPtr<ID3D11RasterizerState>> rasterStates;
    std::unordered_map<UINT64, ComPtr<ID3D11SamplerState>> samplerStates;
    std::unordered_map<DWORD, ComPtr<VertexDeclaration>> fvfDecls;
    ComPtr<ID3D11SamplerState> shadowSampler, pointSampler, linearSampler;
    std::unordered_map<UINT, ShaderVariant> ffVS;
    ShaderVariant ffPS, blitVS, blitPS, clearVS, clearPS;

    // what is bound on the D3D11 context
    struct Bound
    {
        ID3D11RenderTargetView* rtv[4] = {};
        ID3D11DepthStencilView* dsv = nullptr;
        ID3D11ShaderResourceView* srv[MAX_SAMPLERS] = {};
        ID3D11SamplerState* samp[MAX_SAMPLERS] = {};
        ID3D11BlendState* blend = nullptr;
        ID3D11DepthStencilState* depth = nullptr;
        UINT stencilRef = 0;
        ID3D11RasterizerState* raster = nullptr;
        ID3D11VertexShader* vs = nullptr;
        ID3D11PixelShader* ps = nullptr;
        ID3D11InputLayout* layout = nullptr;
        ID3D11Buffer* vb[MAX_STREAMS] = {};
        UINT vbOffset[MAX_STREAMS] = {}, vbStride[MAX_STREAMS] = {};
        ID3D11Buffer* ib = nullptr;
        DXGI_FORMAT ibFormat = DXGI_FORMAT_UNKNOWN;
        UINT ibOffset = 0;
        D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
        D3D11_VIEWPORT viewport{};
        D3D11_RECT scissor{};
        float blendFactor[4] = {};
    } bound;
    UINT shadowMask = 0, depthMask = 0;
    std::unordered_map<UINT64, std::shared_ptr<ShaderData>> shaderCache;   // by bytecode hash

    // for the log: what a device reset costs
    struct Stats { UINT textures, buffers, shadersTranslated, shadersCompiled; } stats{};
    LARGE_INTEGER resetTime{}, lastPresent{};
    double lastPresentMs = 0;
    std::vector<std::shared_ptr<Storage>> retired;   // see CarryOver
    UINT carryFrames = 0;
    UINT holdFrames = 0, backBufferDraws = 0;   // see Present
    UINT frameHistory[16] = {}, historyPos = 0, logAfterReset = 0;
    std::string afterReset;
    void RetireTexture(const std::shared_ptr<Storage>& s);
    void CarryOver(Storage* s);
    bool timingReset = false;

    Device(Direct3D9* d3d);
    ~Device();
    HRESULT Init(UINT adapter, D3DDEVTYPE type, HWND focus, DWORD flags, D3DPRESENT_PARAMETERS* pp);
    HRESULT CreateSwapChainAndBuffers();
    void ApplyWindowMode();
    void ResetState();
    void InvalidateBound();
    bool InitInternalShaders();

    // drawing (draw.cpp)
    bool PrepareDraw(const char* kind, UINT type, UINT count, UINT instanceCount = 1);
    bool FlushShadersNow();
    bool shadersOk = false;
    UINT vsConstNeeded = 0, psConstNeeded = 0;
    std::vector<float> lastVS, lastPS;
    UINT lastVSCount = 0, lastPSCount = 0;
    SharedConstants lastShared{};
    bool sharedValid = false;

    // render targets drawn through a depth-sized stand-in (see ProxyFor)
    struct Proxy { ComPtr<Surface> real; std::shared_ptr<Storage> storage; bool active = false; } proxies[4];
    std::vector<std::shared_ptr<Storage>> proxyPool;
    bool loggedProxy = false;
    ID3D11RenderTargetView* ProxyFor(int i, bool srgb);
    void WriteBackProxy(int i);
    void FlushProxies();
    const char* skipReason = "";

    // F10 frame capture (capture.cpp)
    bool capturing = false;
    bool captureAfterReset = false, captureNext = false;
    UINT captureFramesLeft = 0;
    std::set<ShaderData*> capturedShaders;
    std::wstring captureDir;
    UINT captureIndex = 0, captureDraws = 0, captureSkipped = 0;
    void CaptureBegin();
    void CaptureEnd();
    void CaptureTarget(DWORD i, Surface* next);
    void CaptureDraw(const char* kind, UINT type, UINT count, bool drawn);
    void CaptureSurface(Surface* s, const char* what);
    void CaptureVertices(INT base, UINT minIndex, UINT numVertices, UINT start, UINT indexCount);
    void FlushTargets();
    void FlushStates();
    void FlushTextures();
    bool FlushShaders();
    void FlushConstants();
    void FlushVertexBuffers();
    void SetTopology(D3DPRIMITIVETYPE type);
    UINT UploadUP(ComPtr<ID3D11Buffer>& buffer, UINT& pos, UINT capacity, const void* data, UINT size, UINT align);
    void ClearRect(const D3D11_RECT& r, DWORD flags, D3DCOLOR color, float z, DWORD stencil);
    void Blit(Surface* src, const RECT& srcRect, Surface* dst, const RECT& dstRect, bool linear);
    VertexDeclaration* DeclForFVF(DWORD fvf);
    ID3D11SamplerState* GetSampler(UINT slot);
    void SetViewportToTarget();

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override;

    // IDirect3DDevice9
    HRESULT STDMETHODCALLTYPE TestCooperativeLevel() override;
    UINT STDMETHODCALLTYPE GetAvailableTextureMem() override;
    HRESULT STDMETHODCALLTYPE EvictManagedResources() override;
    HRESULT STDMETHODCALLTYPE GetDirect3D(IDirect3D9** out) override;
    HRESULT STDMETHODCALLTYPE GetDeviceCaps(D3DCAPS9* caps) override;
    HRESULT STDMETHODCALLTYPE GetDisplayMode(UINT sc, D3DDISPLAYMODE* mode) override;
    HRESULT STDMETHODCALLTYPE GetCreationParameters(D3DDEVICE_CREATION_PARAMETERS* p) override;
    HRESULT STDMETHODCALLTYPE SetCursorProperties(UINT x, UINT y, IDirect3DSurface9* bmp) override;
    void STDMETHODCALLTYPE SetCursorPosition(int x, int y, DWORD flags) override;
    WINBOOL STDMETHODCALLTYPE ShowCursor(WINBOOL show) override;
    HRESULT STDMETHODCALLTYPE CreateAdditionalSwapChain(D3DPRESENT_PARAMETERS* pp, IDirect3DSwapChain9** out) override;
    HRESULT STDMETHODCALLTYPE GetSwapChain(UINT i, IDirect3DSwapChain9** out) override;
    UINT STDMETHODCALLTYPE GetNumberOfSwapChains() override;
    HRESULT STDMETHODCALLTYPE Reset(D3DPRESENT_PARAMETERS* pp) override;
    HRESULT STDMETHODCALLTYPE Present(const RECT* s, const RECT* d, HWND w, const RGNDATA* r) override;
    HRESULT STDMETHODCALLTYPE GetBackBuffer(UINT sc, UINT i, D3DBACKBUFFER_TYPE t, IDirect3DSurface9** out) override;
    HRESULT STDMETHODCALLTYPE GetRasterStatus(UINT sc, D3DRASTER_STATUS* s) override;
    HRESULT STDMETHODCALLTYPE SetDialogBoxMode(WINBOOL) override;
    void STDMETHODCALLTYPE SetGammaRamp(UINT sc, DWORD flags, const D3DGAMMARAMP* ramp) override;
    void STDMETHODCALLTYPE GetGammaRamp(UINT sc, D3DGAMMARAMP* ramp) override;
    HRESULT STDMETHODCALLTYPE CreateTexture(UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool, IDirect3DTexture9** out, HANDLE* shared) override;
    HRESULT STDMETHODCALLTYPE CreateVolumeTexture(UINT w, UINT h, UINT d, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool, IDirect3DVolumeTexture9** out, HANDLE* shared) override;
    HRESULT STDMETHODCALLTYPE CreateCubeTexture(UINT edge, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool, IDirect3DCubeTexture9** out, HANDLE* shared) override;
    HRESULT STDMETHODCALLTYPE CreateVertexBuffer(UINT len, DWORD usage, DWORD fvf, D3DPOOL pool, IDirect3DVertexBuffer9** out, HANDLE* shared) override;
    HRESULT STDMETHODCALLTYPE CreateIndexBuffer(UINT len, DWORD usage, D3DFORMAT fmt, D3DPOOL pool, IDirect3DIndexBuffer9** out, HANDLE* shared) override;
    HRESULT STDMETHODCALLTYPE CreateRenderTarget(UINT w, UINT h, D3DFORMAT fmt, D3DMULTISAMPLE_TYPE ms, DWORD q, WINBOOL lockable, IDirect3DSurface9** out, HANDLE* shared) override;
    HRESULT STDMETHODCALLTYPE CreateDepthStencilSurface(UINT w, UINT h, D3DFORMAT fmt, D3DMULTISAMPLE_TYPE ms, DWORD q, WINBOOL discard, IDirect3DSurface9** out, HANDLE* shared) override;
    HRESULT STDMETHODCALLTYPE UpdateSurface(IDirect3DSurface9* src, const RECT* srcRect, IDirect3DSurface9* dst, const POINT* dstPoint) override;
    HRESULT STDMETHODCALLTYPE UpdateTexture(IDirect3DBaseTexture9* src, IDirect3DBaseTexture9* dst) override;
    HRESULT STDMETHODCALLTYPE GetRenderTargetData(IDirect3DSurface9* rt, IDirect3DSurface9* dst) override;
    HRESULT STDMETHODCALLTYPE GetFrontBufferData(UINT sc, IDirect3DSurface9* dst) override;
    HRESULT STDMETHODCALLTYPE StretchRect(IDirect3DSurface9* src, const RECT* srcRect, IDirect3DSurface9* dst, const RECT* dstRect, D3DTEXTUREFILTERTYPE filter) override;
    HRESULT STDMETHODCALLTYPE ColorFill(IDirect3DSurface9* surface, const RECT* rect, D3DCOLOR color) override;
    HRESULT STDMETHODCALLTYPE CreateOffscreenPlainSurface(UINT w, UINT h, D3DFORMAT fmt, D3DPOOL pool, IDirect3DSurface9** out, HANDLE* shared) override;
    HRESULT STDMETHODCALLTYPE SetRenderTarget(DWORD i, IDirect3DSurface9* surface) override;
    HRESULT STDMETHODCALLTYPE GetRenderTarget(DWORD i, IDirect3DSurface9** out) override;
    HRESULT STDMETHODCALLTYPE SetDepthStencilSurface(IDirect3DSurface9* surface) override;
    HRESULT STDMETHODCALLTYPE GetDepthStencilSurface(IDirect3DSurface9** out) override;
    HRESULT STDMETHODCALLTYPE BeginScene() override;
    HRESULT STDMETHODCALLTYPE EndScene() override;
    HRESULT STDMETHODCALLTYPE Clear(DWORD count, const D3DRECT* rects, DWORD flags, D3DCOLOR color, float z, DWORD stencil) override;
    HRESULT STDMETHODCALLTYPE SetTransform(D3DTRANSFORMSTATETYPE t, const D3DMATRIX* m) override;
    HRESULT STDMETHODCALLTYPE GetTransform(D3DTRANSFORMSTATETYPE t, D3DMATRIX* m) override;
    HRESULT STDMETHODCALLTYPE MultiplyTransform(D3DTRANSFORMSTATETYPE t, const D3DMATRIX* m) override;
    HRESULT STDMETHODCALLTYPE SetViewport(const D3DVIEWPORT9* vp) override;
    HRESULT STDMETHODCALLTYPE GetViewport(D3DVIEWPORT9* vp) override;
    HRESULT STDMETHODCALLTYPE SetMaterial(const D3DMATERIAL9* m) override;
    HRESULT STDMETHODCALLTYPE GetMaterial(D3DMATERIAL9* m) override;
    HRESULT STDMETHODCALLTYPE SetLight(DWORD i, const D3DLIGHT9* l) override;
    HRESULT STDMETHODCALLTYPE GetLight(DWORD i, D3DLIGHT9* l) override;
    HRESULT STDMETHODCALLTYPE LightEnable(DWORD i, WINBOOL e) override;
    HRESULT STDMETHODCALLTYPE GetLightEnable(DWORD i, WINBOOL* e) override;
    HRESULT STDMETHODCALLTYPE SetClipPlane(DWORD i, const float* p) override;
    HRESULT STDMETHODCALLTYPE GetClipPlane(DWORD i, float* p) override;
    HRESULT STDMETHODCALLTYPE SetRenderState(D3DRENDERSTATETYPE s, DWORD v) override;
    HRESULT STDMETHODCALLTYPE GetRenderState(D3DRENDERSTATETYPE s, DWORD* v) override;
    HRESULT STDMETHODCALLTYPE CreateStateBlock(D3DSTATEBLOCKTYPE t, IDirect3DStateBlock9** out) override;
    HRESULT STDMETHODCALLTYPE BeginStateBlock() override;
    HRESULT STDMETHODCALLTYPE EndStateBlock(IDirect3DStateBlock9** out) override;
    HRESULT STDMETHODCALLTYPE SetClipStatus(const D3DCLIPSTATUS9* s) override;
    HRESULT STDMETHODCALLTYPE GetClipStatus(D3DCLIPSTATUS9* s) override;
    HRESULT STDMETHODCALLTYPE GetTexture(DWORD stage, IDirect3DBaseTexture9** out) override;
    HRESULT STDMETHODCALLTYPE SetTexture(DWORD stage, IDirect3DBaseTexture9* t) override;
    HRESULT STDMETHODCALLTYPE GetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE t, DWORD* v) override;
    HRESULT STDMETHODCALLTYPE SetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE t, DWORD v) override;
    HRESULT STDMETHODCALLTYPE GetSamplerState(DWORD s, D3DSAMPLERSTATETYPE t, DWORD* v) override;
    HRESULT STDMETHODCALLTYPE SetSamplerState(DWORD s, D3DSAMPLERSTATETYPE t, DWORD v) override;
    HRESULT STDMETHODCALLTYPE ValidateDevice(DWORD* passes) override;
    HRESULT STDMETHODCALLTYPE SetPaletteEntries(UINT, const PALETTEENTRY*) override;
    HRESULT STDMETHODCALLTYPE GetPaletteEntries(UINT, PALETTEENTRY*) override;
    HRESULT STDMETHODCALLTYPE SetCurrentTexturePalette(UINT) override;
    HRESULT STDMETHODCALLTYPE GetCurrentTexturePalette(UINT*) override;
    HRESULT STDMETHODCALLTYPE SetScissorRect(const RECT* r) override;
    HRESULT STDMETHODCALLTYPE GetScissorRect(RECT* r) override;
    HRESULT STDMETHODCALLTYPE SetSoftwareVertexProcessing(WINBOOL s) override;
    WINBOOL STDMETHODCALLTYPE GetSoftwareVertexProcessing() override;
    HRESULT STDMETHODCALLTYPE SetNPatchMode(float) override;
    float STDMETHODCALLTYPE GetNPatchMode() override;
    HRESULT STDMETHODCALLTYPE DrawPrimitive(D3DPRIMITIVETYPE type, UINT start, UINT count) override;
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitive(D3DPRIMITIVETYPE type, INT base, UINT minIndex, UINT numVertices, UINT start, UINT count) override;
    HRESULT STDMETHODCALLTYPE DrawPrimitiveUP(D3DPRIMITIVETYPE type, UINT count, const void* data, UINT stride) override;
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE type, UINT minIndex, UINT numVertices, UINT count, const void* indices, D3DFORMAT fmt, const void* data, UINT stride) override;
    HRESULT STDMETHODCALLTYPE ProcessVertices(UINT, UINT, UINT, IDirect3DVertexBuffer9*, IDirect3DVertexDeclaration9*, DWORD) override;
    HRESULT STDMETHODCALLTYPE CreateVertexDeclaration(const D3DVERTEXELEMENT9* e, IDirect3DVertexDeclaration9** out) override;
    HRESULT STDMETHODCALLTYPE SetVertexDeclaration(IDirect3DVertexDeclaration9* d) override;
    HRESULT STDMETHODCALLTYPE GetVertexDeclaration(IDirect3DVertexDeclaration9** out) override;
    HRESULT STDMETHODCALLTYPE SetFVF(DWORD fvf) override;
    HRESULT STDMETHODCALLTYPE GetFVF(DWORD* fvf) override;
    HRESULT STDMETHODCALLTYPE CreateVertexShader(const DWORD* f, IDirect3DVertexShader9** out) override;
    HRESULT STDMETHODCALLTYPE SetVertexShader(IDirect3DVertexShader9* s) override;
    HRESULT STDMETHODCALLTYPE GetVertexShader(IDirect3DVertexShader9** out) override;
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantF(UINT r, const float* d, UINT n) override;
    HRESULT STDMETHODCALLTYPE GetVertexShaderConstantF(UINT r, float* d, UINT n) override;
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantI(UINT r, const int* d, UINT n) override;
    HRESULT STDMETHODCALLTYPE GetVertexShaderConstantI(UINT r, int* d, UINT n) override;
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantB(UINT r, const WINBOOL* d, UINT n) override;
    HRESULT STDMETHODCALLTYPE GetVertexShaderConstantB(UINT r, WINBOOL* d, UINT n) override;
    HRESULT STDMETHODCALLTYPE SetStreamSource(UINT i, IDirect3DVertexBuffer9* vb, UINT offset, UINT stride) override;
    HRESULT STDMETHODCALLTYPE GetStreamSource(UINT i, IDirect3DVertexBuffer9** vb, UINT* offset, UINT* stride) override;
    HRESULT STDMETHODCALLTYPE SetStreamSourceFreq(UINT i, UINT div) override;
    HRESULT STDMETHODCALLTYPE GetStreamSourceFreq(UINT i, UINT* div) override;
    HRESULT STDMETHODCALLTYPE SetIndices(IDirect3DIndexBuffer9* ib) override;
    HRESULT STDMETHODCALLTYPE GetIndices(IDirect3DIndexBuffer9** out) override;
    HRESULT STDMETHODCALLTYPE CreatePixelShader(const DWORD* f, IDirect3DPixelShader9** out) override;
    HRESULT STDMETHODCALLTYPE SetPixelShader(IDirect3DPixelShader9* s) override;
    HRESULT STDMETHODCALLTYPE GetPixelShader(IDirect3DPixelShader9** out) override;
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantF(UINT r, const float* d, UINT n) override;
    HRESULT STDMETHODCALLTYPE GetPixelShaderConstantF(UINT r, float* d, UINT n) override;
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantI(UINT r, const int* d, UINT n) override;
    HRESULT STDMETHODCALLTYPE GetPixelShaderConstantI(UINT r, int* d, UINT n) override;
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantB(UINT r, const WINBOOL* d, UINT n) override;
    HRESULT STDMETHODCALLTYPE GetPixelShaderConstantB(UINT r, WINBOOL* d, UINT n) override;
    HRESULT STDMETHODCALLTYPE DrawRectPatch(UINT, const float*, const D3DRECTPATCH_INFO*) override;
    HRESULT STDMETHODCALLTYPE DrawTriPatch(UINT, const float*, const D3DTRIPATCH_INFO*) override;
    HRESULT STDMETHODCALLTYPE DeletePatch(UINT) override;
    HRESULT STDMETHODCALLTYPE CreateQuery(D3DQUERYTYPE t, IDirect3DQuery9** out) override;
};

class Direct3D9 : public ComObject<IDirect3D9>
{
public:
    ComPtr<IDirect3D9> real;    // the system's Direct3D 9, for adapter queries
    explicit Direct3D9(IDirect3D9* real) : real(real) {}

    HRESULT STDMETHODCALLTYPE RegisterSoftwareDevice(void* init) override;
    UINT STDMETHODCALLTYPE GetAdapterCount() override;
    HRESULT STDMETHODCALLTYPE GetAdapterIdentifier(UINT a, DWORD f, D3DADAPTER_IDENTIFIER9* id) override;
    UINT STDMETHODCALLTYPE GetAdapterModeCount(UINT a, D3DFORMAT f) override;
    HRESULT STDMETHODCALLTYPE EnumAdapterModes(UINT a, D3DFORMAT f, UINT m, D3DDISPLAYMODE* mode) override;
    HRESULT STDMETHODCALLTYPE GetAdapterDisplayMode(UINT a, D3DDISPLAYMODE* mode) override;
    HRESULT STDMETHODCALLTYPE CheckDeviceType(UINT a, D3DDEVTYPE t, D3DFORMAT df, D3DFORMAT bf, WINBOOL w) override;
    HRESULT STDMETHODCALLTYPE CheckDeviceFormat(UINT a, D3DDEVTYPE t, D3DFORMAT af, DWORD u, D3DRESOURCETYPE r, D3DFORMAT cf) override;
    HRESULT STDMETHODCALLTYPE CheckDeviceMultiSampleType(UINT a, D3DDEVTYPE t, D3DFORMAT f, WINBOOL w, D3DMULTISAMPLE_TYPE ms, DWORD* q) override;
    HRESULT STDMETHODCALLTYPE CheckDepthStencilMatch(UINT a, D3DDEVTYPE t, D3DFORMAT af, D3DFORMAT rf, D3DFORMAT df) override;
    HRESULT STDMETHODCALLTYPE CheckDeviceFormatConversion(UINT a, D3DDEVTYPE t, D3DFORMAT s, D3DFORMAT d) override;
    HRESULT STDMETHODCALLTYPE GetDeviceCaps(UINT a, D3DDEVTYPE t, D3DCAPS9* caps) override;
    HMONITOR STDMETHODCALLTYPE GetAdapterMonitor(UINT a) override;
    HRESULT STDMETHODCALLTYPE CreateDevice(UINT a, D3DDEVTYPE t, HWND w, DWORD f, D3DPRESENT_PARAMETERS* pp, IDirect3DDevice9** out) override;
};

void FillCaps(D3DCAPS9* caps);
extern Device* g_liveDevice;   // the device that exists now (resources can outlive it)

template<class I>
HRESULT STDMETHODCALLTYPE Resource9<I>::GetDevice(IDirect3DDevice9** out)
{
    if (!out)
        return D3DERR_INVALIDCALL;
    *out = device;
    device->AddRef();
    return D3D_OK;
}

#define LOCK_DEVICE(d) std::lock_guard<std::recursive_mutex> deviceLock((d)->mutex)
