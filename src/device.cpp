// IDirect3DDevice9 on Direct3D 11: creation, swap chain, resources and state.
#include "device.h"

FrameTimes g_frame;
Device* g_liveDevice;

static DWORD F2DW(float f) { DWORD d; memcpy(&d, &f, 4); return d; }

// ---------------------------------------------------------------- creation

// Windows paints the window's background (often white) when it is resized or restyled, which
// shows as a flash before the next frame. Direct3D draws the whole window, so skip that.
static WNDPROC s_prevWndProc;
static HWND s_subclassed;

static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_ERASEBKGND)
        return 1;
    return IsWindowUnicode(hwnd) ? CallWindowProcW(s_prevWndProc, hwnd, msg, wp, lp) : CallWindowProcA(s_prevWndProc, hwnd, msg, wp, lp);
}

static void SubclassWindow(HWND hwnd)
{
    if (!hwnd || s_subclassed)
        return;
    s_prevWndProc = (WNDPROC)(IsWindowUnicode(hwnd) ? SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)WindowProc)
                                                    : SetWindowLongPtrA(hwnd, GWLP_WNDPROC, (LONG_PTR)WindowProc));
    if (s_prevWndProc)
        s_subclassed = hwnd;
}

Device::Device(Direct3D9* d) : d3d(d)
{
    d3d->AddRef();
    for (UINT i = 0; i < 256; i++)
    {
        gammaRamp.red[i] = gammaRamp.green[i] = gammaRamp.blue[i] = (WORD)(i * 257);
    }
}

Device::~Device()
{
    if (g_liveDevice == this)
        g_liveDevice = nullptr;
    retired.clear();
    if (ctx)
    {
        ctx->ClearState();
        ctx->Flush();
    }
    if (swapChain && windowStyled)
    {
        SetWindowLongW(window, GWL_STYLE, savedStyle);
        SetWindowLongW(window, GWL_EXSTYLE, savedExStyle);
    }
    d3d->Release();
}

HRESULT Device::Init(UINT adapter, D3DDEVTYPE type, HWND focus, DWORD flags, D3DPRESENT_PARAMETERS* params)
{
    creation.AdapterOrdinal = adapter;
    creation.DeviceType = type;
    creation.hFocusWindow = focus;
    creation.BehaviorFlags = flags;
    pp = *params;
    window = pp.hDeviceWindow ? pp.hDeviceWindow : focus;

    static const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    UINT createFlags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, createFlags, levels, 2,
        D3D11_SDK_VERSION, dev.GetAddressOf(), nullptr, ctx.GetAddressOf());
    if (FAILED(hr))
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, createFlags, levels + 1, 1,
            D3D11_SDK_VERSION, dev.GetAddressOf(), nullptr, ctx.GetAddressOf());
    if (FAILED(hr))
    {
        Log("D3D11CreateDevice failed: %08X", (UINT)hr);
        return D3DERR_NOTAVAILABLE;
    }
    ctx.As(&ctx1);

    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> dxgiAdapter;
    dev.As(&dxgiDevice);
    dxgiDevice->GetAdapter(dxgiAdapter.GetAddressOf());
    dxgiAdapter->GetParent(IID_PPV_ARGS(factory.GetAddressOf()));
    if (!factory)
        return D3DERR_NOTAVAILABLE;
    DXGI_ADAPTER_DESC ad;
    if (SUCCEEDED(dxgiAdapter->GetDesc(&ad)))
        Log("Adapter: %ls (%u MB)", ad.Description, (UINT)(ad.DedicatedVideoMemory >> 20));

    ComPtr<IDXGIFactory4> f4;
    flipModel = SUCCEEDED(factory.As(&f4));
    ComPtr<IDXGIFactory5> f5;
    if (SUCCEEDED(factory.As(&f5)))
    {
        BOOL allow = FALSE;
        if (SUCCEEDED(f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof(allow))))
            tearing = allow != FALSE;
    }
    Log("Flip model: %d, tearing: %d", flipModel, tearing);

    // constant buffers and the ring buffers for DrawPrimitiveUP
    auto makeCB = [&](UINT size, ComPtr<ID3D11Buffer>& out) {
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = (size + 15) & ~15u;
        d.Usage = D3D11_USAGE_DYNAMIC;
        d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        return dev->CreateBuffer(&d, nullptr, out.GetAddressOf());
    };
    makeCB(256 * 16, cbVS);
    makeCB(256 * 16, cbPS);
    makeCB(sizeof(SharedConstants), cbShared);
    makeCB(sizeof(FFConstants), cbFF);
    makeCB(64, cbBlit);
    D3D11_BUFFER_DESC rb{};
    rb.Usage = D3D11_USAGE_DYNAMIC;
    rb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    rb.ByteWidth = UP_VB_SIZE;
    rb.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    dev->CreateBuffer(&rb, nullptr, upVB.GetAddressOf());
    rb.ByteWidth = UP_IB_SIZE;
    rb.BindFlags = D3D11_BIND_INDEX_BUFFER;
    dev->CreateBuffer(&rb, nullptr, upIB.GetAddressOf());
    upVBPos = UP_VB_SIZE;
    upIBPos = UP_IB_SIZE;

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    dev->CreateSamplerState(&sd, shadowSampler.GetAddressOf());
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    dev->CreateSamplerState(&sd, pointSampler.GetAddressOf());
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    dev->CreateSamplerState(&sd, linearSampler.GetAddressOf());

    if (!TranslatorInit())
    {
        Log("d3dcompiler_47.dll could not be loaded");
        return D3DERR_NOTAVAILABLE;
    }
    if (!InitInternalShaders())
        return D3DERR_NOTAVAILABLE;

    implicitSwapChain.Attach(new SwapChain9(this));
    SubclassWindow(window);
    ApplyWindowMode();
    hr = CreateSwapChainAndBuffers();
    if (FAILED(hr))
        return hr;
    ResetState();
    *params = pp;
    g_liveDevice = this;
    return D3D_OK;
}

void Device::ApplyWindowMode()
{
    if (!window)
        return;
    if (!pp.Windowed)
    {
        // "Fullscreen" is a borderless window over the monitor; DXGI scales the back buffer to it.
        if (!windowStyled)
        {
            savedStyle = GetWindowLongW(window, GWL_STYLE);
            savedExStyle = GetWindowLongW(window, GWL_EXSTYLE);
            windowStyled = true;
        }
        HMONITOR mon = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{ sizeof(mi) };
        GetMonitorInfoW(mon, &mi);
        RECT wr{};
        GetWindowRect(window, &wr);
        if ((GetWindowLongW(window, GWL_STYLE) & WS_POPUP) && EqualRect(&wr, &mi.rcMonitor))
            return;   // already there; restyling again would repaint the window
        SetWindowLongW(window, GWL_STYLE, (savedStyle & ~(WS_OVERLAPPEDWINDOW)) | WS_POPUP | WS_VISIBLE);
        SetWindowLongW(window, GWL_EXSTYLE, savedExStyle & ~(WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE));
        SetWindowPos(window, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
            mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    }
    else if (windowStyled)
    {
        SetWindowLongW(window, GWL_STYLE, savedStyle);
        SetWindowLongW(window, GWL_EXSTYLE, savedExStyle);
        SetWindowPos(window, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
        windowStyled = false;
    }
}

HRESULT Device::CreateSwapChainAndBuffers()
{
    if (pp.BackBufferWidth == 0 || pp.BackBufferHeight == 0)
    {
        RECT rc{};
        GetClientRect(window, &rc);
        if (pp.BackBufferWidth == 0) pp.BackBufferWidth = std::max(1L, rc.right - rc.left);
        if (pp.BackBufferHeight == 0) pp.BackBufferHeight = std::max(1L, rc.bottom - rc.top);
    }
    if (pp.BackBufferFormat == D3DFMT_UNKNOWN)
        pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    if (pp.BackBufferCount == 0)
        pp.BackBufferCount = 1;

    // drop everything referencing the old buffers
    FlushProxies();
    proxyPool.clear();
    for (auto& r : rt) r.Reset();
    ds.Reset();
    backBuffer.Reset();
    autoDepth.Reset();
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    InvalidateBound();

    UINT flags = (flipModel && tearing) ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    HRESULT hr;
    if (swapChain)
    {
        ctx->ClearState();
        ctx->Flush();
        hr = swapChain->ResizeBuffers(0, pp.BackBufferWidth, pp.BackBufferHeight, DXGI_FORMAT_UNKNOWN, flags);
        if (FAILED(hr))
        {
            Log("ResizeBuffers failed: %08X", (UINT)hr);
            swapChain.Reset();
        }
    }
    if (!swapChain)
    {
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = pp.BackBufferWidth;
        desc.Height = pp.BackBufferHeight;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = flipModel ? 2 : 1;
        desc.Scaling = DXGI_SCALING_STRETCH;
        desc.SwapEffect = flipModel ? DXGI_SWAP_EFFECT_FLIP_DISCARD : DXGI_SWAP_EFFECT_DISCARD;
        desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        desc.Flags = flags;
        hr = factory->CreateSwapChainForHwnd(dev.Get(), window, &desc, nullptr, nullptr, swapChain.GetAddressOf());
        if (FAILED(hr))
        {
            Log("CreateSwapChainForHwnd failed: %08X", (UINT)hr);
            return D3DERR_NOTAVAILABLE;
        }
        factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
    }

    // The game draws into our own back buffer, which is copied to the swap chain at Present.
    auto storage = std::make_shared<Storage>();
    hr = storage->Create(this, D3DRTYPE_SURFACE, pp.BackBufferWidth, pp.BackBufferHeight, 1, 1, D3DUSAGE_RENDERTARGET,
        D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, pp.MultiSampleType, pp.MultiSampleQuality);
    if (FAILED(hr))
        return hr;
    storage->format = pp.BackBufferFormat;
    backBuffer.Attach(new Surface(this, storage, 0, 0, nullptr));

    if (pp.EnableAutoDepthStencil)
    {
        auto ds9 = std::make_shared<Storage>();
        hr = ds9->Create(this, D3DRTYPE_SURFACE, pp.BackBufferWidth, pp.BackBufferHeight, 1, 1, D3DUSAGE_DEPTHSTENCIL,
            pp.AutoDepthStencilFormat, D3DPOOL_DEFAULT, pp.MultiSampleType, pp.MultiSampleQuality);
        if (FAILED(hr))
            return hr;
        autoDepth.Attach(new Surface(this, ds9, 0, 0, nullptr));
    }
    rt[0] = backBuffer;
    ds = autoDepth;
    Log("Back buffer %ux%u format %08X ms %u, windowed %d, interval %08X", pp.BackBufferWidth, pp.BackBufferHeight,
        (UINT)pp.BackBufferFormat, (UINT)pp.MultiSampleType, pp.Windowed, (UINT)pp.PresentationInterval);
    return D3D_OK;
}

void StateMask::All()
{
    rs.set();
    samp.set();
    tss.set();
    tex.set();
    vs = ps = decl = ib = viewport = scissor = material = true;
    vsF.set();
    psF.set();
    vsI.set();
    psI.set();
    vsB.set();
    psB.set();
    stream.set();
    freq.set();
    transforms.set();
    clip.set();
}

void Device::ResetState()
{
    State& s = state;
    memset(s.rs, 0, sizeof(s.rs));
    s.rs[D3DRS_ZENABLE] = pp.EnableAutoDepthStencil ? D3DZB_TRUE : D3DZB_FALSE;
    s.rs[D3DRS_FILLMODE] = D3DFILL_SOLID;
    s.rs[D3DRS_SHADEMODE] = D3DSHADE_GOURAUD;
    s.rs[D3DRS_ZWRITEENABLE] = TRUE;
    s.rs[D3DRS_LASTPIXEL] = TRUE;
    s.rs[D3DRS_SRCBLEND] = D3DBLEND_ONE;
    s.rs[D3DRS_DESTBLEND] = D3DBLEND_ZERO;
    s.rs[D3DRS_CULLMODE] = D3DCULL_CCW;
    s.rs[D3DRS_ZFUNC] = D3DCMP_LESSEQUAL;
    s.rs[D3DRS_ALPHAFUNC] = D3DCMP_ALWAYS;
    s.rs[D3DRS_FOGEND] = F2DW(1.0f);
    s.rs[D3DRS_FOGDENSITY] = F2DW(1.0f);
    s.rs[D3DRS_STENCILFAIL] = s.rs[D3DRS_STENCILZFAIL] = s.rs[D3DRS_STENCILPASS] = D3DSTENCILOP_KEEP;
    s.rs[D3DRS_STENCILFUNC] = D3DCMP_ALWAYS;
    s.rs[D3DRS_STENCILMASK] = s.rs[D3DRS_STENCILWRITEMASK] = 0xFFFFFFFF;
    s.rs[D3DRS_TEXTUREFACTOR] = 0xFFFFFFFF;
    s.rs[D3DRS_CLIPPING] = TRUE;
    s.rs[D3DRS_LIGHTING] = TRUE;
    s.rs[D3DRS_COLORVERTEX] = TRUE;
    s.rs[D3DRS_LOCALVIEWER] = TRUE;
    s.rs[D3DRS_DIFFUSEMATERIALSOURCE] = D3DMCS_COLOR1;
    s.rs[D3DRS_SPECULARMATERIALSOURCE] = D3DMCS_COLOR2;
    s.rs[D3DRS_POINTSIZE] = F2DW(1.0f);
    s.rs[D3DRS_POINTSIZE_MIN] = F2DW(1.0f);
    s.rs[D3DRS_POINTSCALE_A] = F2DW(1.0f);
    s.rs[D3DRS_MULTISAMPLEANTIALIAS] = TRUE;
    s.rs[D3DRS_MULTISAMPLEMASK] = 0xFFFFFFFF;
    s.rs[D3DRS_DEBUGMONITORTOKEN] = 0xBAADCAFE;
    s.rs[D3DRS_POINTSIZE_MAX] = F2DW(64.0f);
    s.rs[D3DRS_COLORWRITEENABLE] = s.rs[D3DRS_COLORWRITEENABLE1] = s.rs[D3DRS_COLORWRITEENABLE2] = s.rs[D3DRS_COLORWRITEENABLE3] = 0xF;
    s.rs[D3DRS_BLENDOP] = s.rs[D3DRS_BLENDOPALPHA] = D3DBLENDOP_ADD;
    s.rs[D3DRS_POSITIONDEGREE] = D3DDEGREE_CUBIC;
    s.rs[D3DRS_NORMALDEGREE] = D3DDEGREE_LINEAR;
    s.rs[D3DRS_MINTESSELLATIONLEVEL] = s.rs[D3DRS_MAXTESSELLATIONLEVEL] = F2DW(1.0f);
    s.rs[D3DRS_ADAPTIVETESS_Z] = F2DW(1.0f);
    s.rs[D3DRS_CCW_STENCILFAIL] = s.rs[D3DRS_CCW_STENCILZFAIL] = s.rs[D3DRS_CCW_STENCILPASS] = D3DSTENCILOP_KEEP;
    s.rs[D3DRS_CCW_STENCILFUNC] = D3DCMP_ALWAYS;
    s.rs[D3DRS_BLENDFACTOR] = 0xFFFFFFFF;
    s.rs[D3DRS_SRCBLENDALPHA] = D3DBLEND_ONE;
    s.rs[D3DRS_DESTBLENDALPHA] = D3DBLEND_ZERO;

    for (UINT i = 0; i < MAX_SAMPLERS; i++)
    {
        DWORD* t = s.samp[i];
        memset(t, 0, sizeof(s.samp[i]));
        t[D3DSAMP_ADDRESSU] = t[D3DSAMP_ADDRESSV] = t[D3DSAMP_ADDRESSW] = D3DTADDRESS_WRAP;
        t[D3DSAMP_MAGFILTER] = t[D3DSAMP_MINFILTER] = D3DTEXF_POINT;
        t[D3DSAMP_MIPFILTER] = D3DTEXF_NONE;
        t[D3DSAMP_MAXANISOTROPY] = 1;
        s.tex[i].Reset();
    }
    for (UINT i = 0; i < 8; i++)
    {
        DWORD* t = s.tss[i];
        memset(t, 0, sizeof(s.tss[i]));
        t[D3DTSS_COLOROP] = i == 0 ? D3DTOP_MODULATE : D3DTOP_DISABLE;
        t[D3DTSS_COLORARG1] = D3DTA_TEXTURE;
        t[D3DTSS_COLORARG2] = D3DTA_CURRENT;
        t[D3DTSS_ALPHAOP] = i == 0 ? D3DTOP_SELECTARG1 : D3DTOP_DISABLE;
        t[D3DTSS_ALPHAARG1] = D3DTA_TEXTURE;
        t[D3DTSS_ALPHAARG2] = D3DTA_CURRENT;
        t[D3DTSS_TEXCOORDINDEX] = i;
        t[D3DTSS_COLORARG0] = t[D3DTSS_ALPHAARG0] = t[D3DTSS_RESULTARG] = D3DTA_CURRENT;
    }
    s.vs.Reset();
    s.ps.Reset();
    s.decl.Reset();
    s.fvf = 0;
    memset(s.vsF, 0, sizeof(s.vsF));
    memset(s.psF, 0, sizeof(s.psF));
    memset(s.vsI, 0, sizeof(s.vsI));
    memset(s.psI, 0, sizeof(s.psI));
    memset(s.vsB, 0, sizeof(s.vsB));
    memset(s.psB, 0, sizeof(s.psB));
    for (auto& st : s.streams)
    {
        st.vb.Reset();
        st.offset = st.stride = 0;
        st.freq = 1;
    }
    s.ib.Reset();
    for (auto& m : s.transforms)
    {
        memset(&m, 0, sizeof(m));
        m._11 = m._22 = m._33 = m._44 = 1.0f;
    }
    memset(&s.material, 0, sizeof(s.material));
    memset(s.clipPlanes, 0, sizeof(s.clipPlanes));
    SetViewportToTarget();
    upd = &state;
    recording = nullptr;
    dirty = DIRTY_ALL;
    samplerDirty = 0xFFFFF;
}

void Device::SetViewportToTarget()
{
    Surface* t = rt[0] ? rt[0].Get() : ds.Get();
    UINT w = t ? t->Width() : pp.BackBufferWidth, h = t ? t->Height() : pp.BackBufferHeight;
    state.viewport = { 0, 0, (DWORD)w, (DWORD)h, 0.0f, 1.0f };
    state.scissor = { 0, 0, (LONG)w, (LONG)h };
    dirty |= DIRTY_VIEWPORT | DIRTY_SCISSOR | DIRTY_SHARED | DIRTY_FF;
}

void Device::InvalidateBound()
{
    bound = Bound();
    // something no real pointer equals, so everything is bound again
    ID3D11DeviceChild* invalid = (ID3D11DeviceChild*)(intptr_t)1;
    for (auto& v : bound.rtv) v = (ID3D11RenderTargetView*)invalid;
    bound.dsv = (ID3D11DepthStencilView*)invalid;
    for (auto& v : bound.srv) v = (ID3D11ShaderResourceView*)invalid;
    for (auto& v : bound.samp) v = (ID3D11SamplerState*)invalid;
    bound.blend = (ID3D11BlendState*)invalid;
    bound.depth = (ID3D11DepthStencilState*)invalid;
    bound.raster = (ID3D11RasterizerState*)invalid;
    bound.vs = (ID3D11VertexShader*)invalid;
    bound.ps = (ID3D11PixelShader*)invalid;
    bound.layout = (ID3D11InputLayout*)invalid;
    for (auto& v : bound.vb) v = (ID3D11Buffer*)invalid;
    bound.ib = (ID3D11Buffer*)invalid;
    bound.viewport.Width = -1;
    bound.scissor.left = -1;
    bound.blendFactor[0] = -1;
    if (ctx)
    {
        ID3D11Buffer* vsCB[3] = { cbVS.Get(), cbShared.Get(), cbFF.Get() };
        ID3D11Buffer* psCB[3] = { cbPS.Get(), cbShared.Get(), cbFF.Get() };
        ctx->VSSetConstantBuffers(0, 3, vsCB);
        ctx->PSSetConstantBuffers(0, 3, psCB);
    }
    dirty = DIRTY_ALL;
    samplerDirty = 0xFFFFF;
    lastVSCount = lastPSCount = 0;
    sharedValid = false;
}

// ---------------------------------------------------------------- IUnknown / misc

HRESULT STDMETHODCALLTYPE Device::QueryInterface(REFIID riid, void** ppv)
{
    if (!ppv)
        return E_POINTER;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DDevice9))
    {
        *ppv = static_cast<IDirect3DDevice9*>(this);
        AddRef();
        return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
}

HRESULT STDMETHODCALLTYPE Device::TestCooperativeLevel() { return D3D_OK; }

UINT STDMETHODCALLTYPE Device::GetAvailableTextureMem()
{
    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc{};
    if (SUCCEEDED(dev.As(&dxgiDevice)) && SUCCEEDED(dxgiDevice->GetAdapter(adapter.GetAddressOf())) && SUCCEEDED(adapter->GetDesc(&desc)))
        return (UINT)std::min<SIZE_T>(desc.DedicatedVideoMemory, 0x7FF00000);
    return 0x7FF00000;
}

HRESULT STDMETHODCALLTYPE Device::EvictManagedResources() { return D3D_OK; }

HRESULT STDMETHODCALLTYPE Device::GetDirect3D(IDirect3D9** out)
{
    if (!out)
        return D3DERR_INVALIDCALL;
    *out = d3d;
    d3d->AddRef();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetDeviceCaps(D3DCAPS9* caps)
{
    if (!caps)
        return D3DERR_INVALIDCALL;
    return d3d->GetDeviceCaps(creation.AdapterOrdinal, creation.DeviceType, caps);
}

HRESULT STDMETHODCALLTYPE Device::GetDisplayMode(UINT, D3DDISPLAYMODE* mode)
{
    if (!mode)
        return D3DERR_INVALIDCALL;
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    HMONITOR mon = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    MONITORINFOEXW mi;
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);
    EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm);
    mode->Width = dm.dmPelsWidth;
    mode->Height = dm.dmPelsHeight;
    mode->RefreshRate = dm.dmDisplayFrequency;
    mode->Format = D3DFMT_X8R8G8B8;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetCreationParameters(D3DDEVICE_CREATION_PARAMETERS* p)
{
    if (!p)
        return D3DERR_INVALIDCALL;
    *p = creation;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetCursorProperties(UINT, UINT, IDirect3DSurface9*) { return D3D_OK; }
void STDMETHODCALLTYPE Device::SetCursorPosition(int, int, DWORD) {}
WINBOOL STDMETHODCALLTYPE Device::ShowCursor(WINBOOL) { return FALSE; }
HRESULT STDMETHODCALLTYPE Device::CreateAdditionalSwapChain(D3DPRESENT_PARAMETERS*, IDirect3DSwapChain9**) { return D3DERR_NOTAVAILABLE; }

HRESULT STDMETHODCALLTYPE Device::GetSwapChain(UINT i, IDirect3DSwapChain9** out)
{
    if (!out || i != 0)
        return D3DERR_INVALIDCALL;
    *out = implicitSwapChain.Get();
    (*out)->AddRef();
    return D3D_OK;
}

UINT STDMETHODCALLTYPE Device::GetNumberOfSwapChains() { return 1; }

static double MsSince(const LARGE_INTEGER& t)
{
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    return (now.QuadPart - t.QuadPart) * 1000.0 / freq.QuadPart;
}

HRESULT STDMETHODCALLTYPE Device::Reset(D3DPRESENT_PARAMETERS* params)
{
    if (!params)
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(this);
    Log("Reset: %.1f ms since the last frame", lastPresent.QuadPart ? MsSince(lastPresent) : 0.0);
    LARGE_INTEGER start;
    QueryPerformanceCounter(&start);

    FlushProxies();
    proxyPool.clear();
    D3DPRESENT_PARAMETERS old = pp;
    pp = *params;
    if (pp.hDeviceWindow)
        window = pp.hDeviceWindow;
    if (pp.BackBufferWidth == 0) pp.BackBufferWidth = old.BackBufferWidth;
    if (pp.BackBufferHeight == 0) pp.BackBufferHeight = old.BackBufferHeight;
    if (pp.BackBufferFormat == D3DFMT_UNKNOWN) pp.BackBufferFormat = old.BackBufferFormat;

    if (pp.Windowed != old.Windowed || !pp.Windowed)
        ApplyWindowMode();

    // The swap chain and back buffers only need rebuilding when something about them changed.
    bool same = backBuffer && pp.BackBufferWidth == old.BackBufferWidth && pp.BackBufferHeight == old.BackBufferHeight &&
        pp.MultiSampleType == old.MultiSampleType && pp.EnableAutoDepthStencil == old.EnableAutoDepthStencil &&
        (!pp.EnableAutoDepthStencil || pp.AutoDepthStencilFormat == old.AutoDepthStencilFormat);
    if (same)
    {
        backBuffer->storage->format = pp.BackBufferFormat;
        rt[0] = backBuffer;
        for (int i = 1; i < 4; i++)
            rt[i].Reset();
        ds = autoDepth;
    }
    else
    {
        HRESULT hr = CreateSwapChainAndBuffers();
        if (FAILED(hr))
            return D3DERR_DEVICELOST;
    }
    ResetState();
    InvalidateBound();
    *params = pp;

    Log("Reset done in %.1f ms (%s)", MsSince(start), same ? "kept the swap chain" : "new back buffers");
    stats = Stats{};
    carryFrames = 3;
    holdFrames = 8;
    backBufferDraws = 0;   // the game drew a whole frame (with its UI) before resetting instead of presenting
    {
        std::string before;
        for (UINT k = 0; k < 16; k++)
        {
            UINT v = frameHistory[(historyPos + k) % 16];
            before += " " + std::to_string(v & 0x7FFFFFFF) + ((v & 0x80000000u) ? "(held)" : "");
        }
        Log("Back buffer draws in the 16 frames before the reset:%s", before.c_str());
        logAfterReset = 16;
        afterReset.clear();
    }
    resetTime = start;
    timingReset = true;
    if (captureAfterReset)
    {
        captureAfterReset = false;
        captureFramesLeft = 6;
        CaptureBegin();
    }
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::Present(const RECT*, const RECT*, HWND, const RGNDATA*)
{
    LOCK_DEVICE(this);
    FlushProxies();
    if (capturing)
    {
        CaptureEnd();
        if (captureFramesLeft > 0 && --captureFramesLeft > 0)
            captureNext = true;
    }
    ScopedTimer presentTimer(g_frame.present);

    // For a few frames after a reset the game draws only the scene on the back buffer, without its
    // UI. Those frames aren't shown (the previous one stays on screen), so the UI doesn't flicker.
    bool hold = false;
    if (holdFrames > 0)
    {
        // the UI-less frame can come after a normal one, so every frame in the window is checked
        holdFrames--;
        hold = backBufferDraws <= 2;
    }
    // history for the log (frames around a reset)
    frameHistory[historyPos++ % 16] = backBufferDraws | (hold ? 0x80000000u : 0);
    if (logAfterReset > 0)
    {
        logAfterReset--;
        afterReset += " " + std::to_string(backBufferDraws) + (hold ? "(held)" : "");
        if (logAfterReset == 0)
        {
            Log("Back buffer draws in the 16 frames after the reset:%s", afterReset.c_str());
            afterReset.clear();
        }
    }
    backBufferDraws = 0;

    if (!hold)
    {
        ComPtr<ID3D11Texture2D> buffer;
        if (FAILED(swapChain->GetBuffer(0, IID_PPV_ARGS(buffer.GetAddressOf()))))
            return D3DERR_DEVICELOST;
        Storage* bb = backBuffer->storage.get();
        if (bb->samples > 1)
            ctx->ResolveSubresource(buffer.Get(), 0, bb->resource.Get(), 0, DXGI_FORMAT_B8G8R8A8_UNORM);
        else
            ctx->CopyResource(buffer.Get(), bb->resource.Get());
        buffer.Reset();
    }

    UINT interval = 1, flags = 0;
    switch (pp.PresentationInterval)
    {
    case D3DPRESENT_INTERVAL_IMMEDIATE: interval = 0; break;
    case D3DPRESENT_INTERVAL_TWO: interval = 2; break;
    case D3DPRESENT_INTERVAL_THREE: interval = 3; break;
    case D3DPRESENT_INTERVAL_FOUR: interval = 4; break;
    default: interval = 1; break;
    }
    if (interval == 0 && tearing && flipModel)
        flags |= DXGI_PRESENT_ALLOW_TEARING;
    HRESULT hr = hold ? S_OK : swapChain->Present(interval, flags);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET)
    {
        Log("Device removed: %08X", (UINT)dev->GetDeviceRemovedReason());
        return D3DERR_DEVICELOST;
    }
    // flip model unbinds the back buffer
    InvalidateBound();
    if (timingReset)
    {
        Log("First frame after Reset: %.1f ms; created %u textures/surfaces, %u buffers, translated %u shaders, compiled %u",
            MsSince(resetTime), stats.textures, stats.buffers, stats.shadersTranslated, stats.shadersCompiled);
        timingReset = false;
    }
    if (lastPresent.QuadPart)
    {
        double frame = MsSince(lastPresent);
        static UINT s_slowLogged;
        if (frame > 40.0 && s_slowLogged < 300)
        {
            s_slowLogged++;
            const FrameTimes& f = g_frame;
            double ours = f.lock + f.create + f.compile + f.draw;
            Log("Slow frame %.1f ms: locks %.1f (%u, %u readbacks, %u KB uploaded), creation %.1f (%u), shader compiles %.1f (%u), "
                "draws %.1f (%u), previous Present %.1f; rest (game) %.1f",
                frame, f.lock, f.locks, f.readbacks, f.uploadKB, f.create, f.creates, f.compile, f.compiles, f.draw, f.draws,
                lastPresentMs, frame - ours - lastPresentMs);
        }
    }
    lastPresentMs = g_frame.present;
    g_frame = FrameTimes{};
    // render targets released outside a reset aren't needed
    if (carryFrames == 0 || --carryFrames == 0)
        retired.clear();
    QueryPerformanceCounter(&lastPresent);
    bool focused = GetForegroundWindow() == window;
    if (((GetAsyncKeyState(VK_F10) & 1) && focused) || captureNext)
    {
        captureNext = false;
        CaptureBegin();
    }
    if ((GetAsyncKeyState(VK_F11) & 1) && focused)
    {
        captureAfterReset = true;
        Log("F11: the frames after the next device reset will be captured");
    }
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetBackBuffer(UINT sc, UINT i, D3DBACKBUFFER_TYPE, IDirect3DSurface9** out)
{
    if (!out || sc != 0 || i != 0)
        return D3DERR_INVALIDCALL;
    *out = backBuffer.Get();
    (*out)->AddRef();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetRasterStatus(UINT, D3DRASTER_STATUS* s)
{
    if (!s)
        return D3DERR_INVALIDCALL;
    s->InVBlank = FALSE;
    s->ScanLine = 0;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetDialogBoxMode(WINBOOL) { return D3D_OK; }
void STDMETHODCALLTYPE Device::SetGammaRamp(UINT, DWORD, const D3DGAMMARAMP* ramp) { if (ramp) gammaRamp = *ramp; }
void STDMETHODCALLTYPE Device::GetGammaRamp(UINT, D3DGAMMARAMP* ramp) { if (ramp) *ramp = gammaRamp; }

// ---------------------------------------------------------------- resource creation

template<class T, class I>
static HRESULT FinishTexture(T* tex, I** out)
{
    tex->Init();
    *out = tex;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::CreateTexture(UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool, IDirect3DTexture9** out, HANDLE*)
{
    if (!out || w == 0 || h == 0)
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(this);
    ScopedTimer createTimer(g_frame.create);
    g_frame.creates++;
    stats.textures++;
    auto s = std::make_shared<Storage>();
    HRESULT hr = s->Create(this, D3DRTYPE_TEXTURE, w, h, 1, levels, usage, fmt, pool);
    if (FAILED(hr))
        return hr;
    if (carryFrames && (usage & D3DUSAGE_RENDERTARGET))
        CarryOver(s.get());
    if ((timingReset || capturing) && (usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)))
        Log("  CreateTexture %ux%u format %08X levels %u usage %08X", w, h, (UINT)fmt, levels, (UINT)usage);
    Texture* t = new Texture(this);
    t->storage = s;
    return FinishTexture(t, out);
}

// Small render targets released before a reset: the game's auto-exposure keeps the scene's
// brightness in them. Recreated empty, the exposure starts from "completely dark" and the picture
// flashes bright, so a recreated target of the same kind gets the old contents.
static bool Carryable(const Storage& s)
{
    return s.resource && (s.usage & D3DUSAGE_RENDERTARGET) && !s.fi.depth && s.samples == 1 &&
        (s.type == D3DRTYPE_TEXTURE || s.type == D3DRTYPE_SURFACE);
}

void Device::RetireTexture(const std::shared_ptr<Storage>& s)
{
    if (!s || !Carryable(*s))
        return;
    LOCK_DEVICE(this);
    retired.push_back(s);
    if (retired.size() > 256)
        retired.erase(retired.begin());
}

void Device::CarryOver(Storage* s)
{
    if (!Carryable(*s))
        return;
    for (auto it = retired.begin(); it != retired.end(); ++it)
    {
        Storage* old = it->get();
        if (old->type == s->type && old->width == s->width && old->height == s->height && old->format == s->format && old->levels == s->levels)
        {
            ctx->CopyResource(s->resource.Get(), old->resource.Get());
            retired.erase(it);
            return;
        }
    }
}

HRESULT STDMETHODCALLTYPE Device::CreateVolumeTexture(UINT w, UINT h, UINT d, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool, IDirect3DVolumeTexture9** out, HANDLE*)
{
    if (!out || w == 0 || h == 0 || d == 0)
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(this);
    ScopedTimer createTimer(g_frame.create);
    g_frame.creates++;
    stats.textures++;
    auto s = std::make_shared<Storage>();
    HRESULT hr = s->Create(this, D3DRTYPE_VOLUMETEXTURE, w, h, d, levels, usage, fmt, pool);
    if (FAILED(hr))
        return hr;
    VolumeTexture* t = new VolumeTexture(this);
    t->storage = s;
    return FinishTexture(t, out);
}

HRESULT STDMETHODCALLTYPE Device::CreateCubeTexture(UINT edge, UINT levels, DWORD usage, D3DFORMAT fmt, D3DPOOL pool, IDirect3DCubeTexture9** out, HANDLE*)
{
    if (!out || edge == 0)
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(this);
    ScopedTimer createTimer(g_frame.create);
    g_frame.creates++;
    stats.textures++;
    auto s = std::make_shared<Storage>();
    HRESULT hr = s->Create(this, D3DRTYPE_CUBETEXTURE, edge, edge, 1, levels, usage, fmt, pool);
    if (FAILED(hr))
        return hr;
    CubeTexture* t = new CubeTexture(this);
    t->storage = s;
    return FinishTexture(t, out);
}

HRESULT STDMETHODCALLTYPE Device::CreateVertexBuffer(UINT len, DWORD usage, DWORD fvf, D3DPOOL pool, IDirect3DVertexBuffer9** out, HANDLE*)
{
    if (!out || len == 0)
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(this);
    ScopedTimer createTimer(g_frame.create);
    g_frame.creates++;
    stats.buffers++;
    VertexBuffer* vb = new VertexBuffer(this);
    vb->fvf = fvf;
    HRESULT hr = vb->core.Create(this, len, usage, pool, D3D11_BIND_VERTEX_BUFFER);
    if (FAILED(hr))
    {
        vb->Release();
        return hr;
    }
    *out = vb;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::CreateIndexBuffer(UINT len, DWORD usage, D3DFORMAT fmt, D3DPOOL pool, IDirect3DIndexBuffer9** out, HANDLE*)
{
    if (!out || len == 0)
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(this);
    ScopedTimer createTimer(g_frame.create);
    g_frame.creates++;
    stats.buffers++;
    IndexBuffer* ib = new IndexBuffer(this);
    ib->format = fmt;
    HRESULT hr = ib->core.Create(this, len, usage, pool, D3D11_BIND_INDEX_BUFFER);
    if (FAILED(hr))
    {
        ib->Release();
        return hr;
    }
    *out = ib;
    return D3D_OK;
}

static HRESULT MakeSurface(Device* d, UINT w, UINT h, DWORD usage, D3DFORMAT fmt, D3DPOOL pool, D3DMULTISAMPLE_TYPE ms, DWORD q, IDirect3DSurface9** out)
{
    if (!out || w == 0 || h == 0)
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(d);
    ScopedTimer createTimer(g_frame.create);
    g_frame.creates++;
    d->stats.textures++;
    auto s = std::make_shared<Storage>();
    HRESULT hr = s->Create(d, D3DRTYPE_SURFACE, w, h, 1, 1, usage, fmt, pool, ms, q);
    if (FAILED(hr))
        return hr;
    if (d->carryFrames && (usage & D3DUSAGE_RENDERTARGET))
        d->CarryOver(s.get());
    if ((d->timingReset || d->capturing) && (usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)))
        Log("  Create%s %ux%u format %08X ms %u", (usage & D3DUSAGE_DEPTHSTENCIL) ? "DepthStencilSurface" : "RenderTarget", w, h, (UINT)fmt, (UINT)ms);
    *out = new Surface(d, s, 0, 0, nullptr);
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::CreateRenderTarget(UINT w, UINT h, D3DFORMAT fmt, D3DMULTISAMPLE_TYPE ms, DWORD q, WINBOOL, IDirect3DSurface9** out, HANDLE*)
{
    return MakeSurface(this, w, h, D3DUSAGE_RENDERTARGET, fmt, D3DPOOL_DEFAULT, ms, q, out);
}

HRESULT STDMETHODCALLTYPE Device::CreateDepthStencilSurface(UINT w, UINT h, D3DFORMAT fmt, D3DMULTISAMPLE_TYPE ms, DWORD q, WINBOOL, IDirect3DSurface9** out, HANDLE*)
{
    return MakeSurface(this, w, h, D3DUSAGE_DEPTHSTENCIL, fmt, D3DPOOL_DEFAULT, ms, q, out);
}

HRESULT STDMETHODCALLTYPE Device::CreateOffscreenPlainSurface(UINT w, UINT h, D3DFORMAT fmt, D3DPOOL pool, IDirect3DSurface9** out, HANDLE*)
{
    return MakeSurface(this, w, h, 0, fmt, pool, D3DMULTISAMPLE_NONE, 0, out);
}

static RECT SurfaceRect(Surface* s) { return { 0, 0, (LONG)s->Width(), (LONG)s->Height() }; }

HRESULT STDMETHODCALLTYPE Device::UpdateSurface(IDirect3DSurface9* src9, const RECT* srcRect, IDirect3DSurface9* dst9, const POINT* dstPoint)
{
    if (!src9 || !dst9)
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(this);
    Surface* src = static_cast<Surface*>(src9);
    Surface* dst = static_cast<Surface*>(dst9);
    RECT r = srcRect ? *srcRect : SurfaceRect(src);
    POINT p = dstPoint ? *dstPoint : POINT{ 0, 0 };
    Storage* ss = src->storage.get();
    Storage* ds9 = dst->storage.get();
    D3DBOX box = { (UINT)p.x, (UINT)p.y, (UINT)(p.x + r.right - r.left), (UINT)(p.y + r.bottom - r.top), 0, 1 };
    if (ss->cpuOnly && !ds9->cpuOnly)
    {
        UINT pitch = RowPitch(ss->fi, src->Width());
        UINT bx = ss->fi.compressed ? r.left / 4 : r.left, by = ss->fi.compressed ? r.top / 4 : r.top;
        const BYTE* data = ss->cpu[src->sub].data() + (size_t)by * pitch + (size_t)bx * ss->fi.bytes;
        ds9->Upload(dst->sub, box, data, pitch, pitch * RowCount(ss->fi, src->Height()));
    }
    else if (!ss->cpuOnly && !ds9->cpuOnly)
    {
        D3D11_BOX sb{ (UINT)r.left, (UINT)r.top, 0, (UINT)r.right, (UINT)r.bottom, 1 };
        ctx->CopySubresourceRegion(ds9->resource.Get(), dst->sub, p.x, p.y, 0, ss->resource.Get(), src->sub, &sb);
    }
    if (dst->level == 0)
        ds9->mipsDirty = true;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::UpdateTexture(IDirect3DBaseTexture9* src9, IDirect3DBaseTexture9* dst9)
{
    if (!src9 || !dst9)
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(this);
    auto src = StorageOf(src9), dst = StorageOf(dst9);
    if (!src || !dst || src->type != dst->type)
        return D3DERR_INVALIDCALL;
    // the source level matching the destination's top level
    UINT first = 0;
    while (first < src->levels && src->LevelWidth(first) > dst->width)
        first++;
    UINT count = dst->autoGen ? 1 : std::min(dst->levels, src->D3D9Levels() - first);
    for (UINT layer = 0; layer < dst->layers; layer++)
        for (UINT l = 0; l < count; l++)
        {
            UINT sl = first + l;
            UINT ssub = src->Sub(sl, layer), dsub = dst->Sub(l, layer);
            D3DBOX box{ 0, 0, dst->LevelWidth(l), dst->LevelHeight(l), 0, dst->LevelDepth(l) };
            if (src->cpuOnly && !dst->cpuOnly)
            {
                UINT pitch = RowPitch(src->fi, src->LevelWidth(sl));
                dst->Upload(dsub, box, src->cpu[ssub].data(), pitch, pitch * RowCount(src->fi, src->LevelHeight(sl)));
            }
            else if (!src->cpuOnly && !dst->cpuOnly)
                ctx->CopySubresourceRegion(dst->resource.Get(), dsub, 0, 0, 0, src->resource.Get(), ssub, nullptr);
        }
    dst->mipsDirty = true;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetRenderTargetData(IDirect3DSurface9* rt9, IDirect3DSurface9* dst9)
{
    if (!rt9 || !dst9)
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(this);
    FlushProxies();
    Surface* src = static_cast<Surface*>(rt9);
    Surface* dst = static_cast<Surface*>(dst9);
    if (!dst->storage->cpuOnly || src->Width() != dst->Width() || src->Height() != dst->Height())
        return D3DERR_INVALIDCALL;
    UINT pitch = RowPitch(dst->storage->fi, dst->Width());
    D3DBOX box{ 0, 0, src->Width(), src->Height(), 0, 1 };
    src->storage->Readback(src->sub, box, dst->storage->cpu[dst->sub].data(), pitch, pitch * dst->Height());
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetFrontBufferData(UINT, IDirect3DSurface9* dst)
{
    return GetRenderTargetData(backBuffer.Get(), dst);
}

HRESULT STDMETHODCALLTYPE Device::StretchRect(IDirect3DSurface9* src9, const RECT* srcRect, IDirect3DSurface9* dst9, const RECT* dstRect, D3DTEXTUREFILTERTYPE filter)
{
    if (!src9 || !dst9)
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(this);
    Surface* src = static_cast<Surface*>(src9);
    Surface* dst = static_cast<Surface*>(dst9);
    Storage* ss = src->storage.get();
    Storage* dd = dst->storage.get();
    if (capturing)
        Log("StretchRect %ux%u -> %ux%u", src->Width(), src->Height(), dst->Width(), dst->Height());
    FlushProxies();
    if (ss->nullFormat || dd->nullFormat || ss->cpuOnly || dd->cpuOnly || !ss->resource || !dd->resource)
        return D3D_OK;
    RECT sr = srcRect ? *srcRect : SurfaceRect(src);
    RECT dr = dstRect ? *dstRect : SurfaceRect(dst);
    bool sameSize = (sr.right - sr.left) == (dr.right - dr.left) && (sr.bottom - sr.top) == (dr.bottom - dr.top);
    bool sameFormat = ss->fi.resource == dd->fi.resource;
    bool srcFull = sr.left == 0 && sr.top == 0 && (UINT)sr.right == src->Width() && (UINT)sr.bottom == src->Height();
    bool dstFull = dr.left == 0 && dr.top == 0 && (UINT)dr.right == dst->Width() && (UINT)dr.bottom == dst->Height();

    if (ss->samples > 1 && dd->samples == 1)
    {
        if (ss->fi.depth)
            return D3D_OK;   // Direct3D 11 can't resolve depth
        if (sameFormat && sameSize && srcFull && dstFull)
        {
            ctx->ResolveSubresource(dd->resource.Get(), dst->sub, ss->resource.Get(), src->sub, ss->fi.rtv);
            if (dst->level == 0) dd->mipsDirty = true;
            return D3D_OK;
        }
        // resolve into a temporary, then scale
        auto tmp = std::make_shared<Storage>();
        if (FAILED(tmp->Create(this, D3DRTYPE_SURFACE, src->Width(), src->Height(), 1, 1, D3DUSAGE_RENDERTARGET, ss->format, D3DPOOL_DEFAULT)))
            return D3D_OK;
        ctx->ResolveSubresource(tmp->resource.Get(), 0, ss->resource.Get(), src->sub, ss->fi.rtv);
        ComPtr<Surface> ts;
        ts.Attach(new Surface(this, tmp, 0, 0, nullptr));
        Blit(ts.Get(), sr, dst, dr, filter != D3DTEXF_POINT);
        return D3D_OK;
    }
    if (sameFormat && sameSize && ss->samples == dd->samples)
    {
        if (ss->samples > 1 || ss->fi.depth)
        {
            // multisampled and depth resources can only be copied whole
            if (srcFull && dstFull)
                ctx->CopySubresourceRegion(dd->resource.Get(), dst->sub, 0, 0, 0, ss->resource.Get(), src->sub, nullptr);
        }
        else
        {
            D3D11_BOX box{ (UINT)sr.left, (UINT)sr.top, 0, (UINT)sr.right, (UINT)sr.bottom, 1 };
            ctx->CopySubresourceRegion(dd->resource.Get(), dst->sub, dr.left, dr.top, 0, ss->resource.Get(), src->sub, &box);
        }
        if (dst->level == 0) dd->mipsDirty = true;
        return D3D_OK;
    }
    if (ss->fi.depth || dd->fi.depth)
        return D3D_OK;
    Blit(src, sr, dst, dr, filter != D3DTEXF_POINT && filter != D3DTEXF_NONE);
    return D3D_OK;
}

static void ColorToFloat(D3DCOLOR c, float* f)
{
    f[0] = ((c >> 16) & 0xFF) / 255.0f;
    f[1] = ((c >> 8) & 0xFF) / 255.0f;
    f[2] = (c & 0xFF) / 255.0f;
    f[3] = ((c >> 24) & 0xFF) / 255.0f;
}

HRESULT STDMETHODCALLTYPE Device::ColorFill(IDirect3DSurface9* surface9, const RECT* rect, D3DCOLOR color)
{
    if (!surface9)
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(this);
    FlushProxies();
    Surface* s = static_cast<Surface*>(surface9);
    float c[4];
    ColorToFloat(color, c);
    if (auto* v = s->RTV(false))
    {
        if (!rect)
            ctx->ClearRenderTargetView(v, c);
        else if (ctx1)
        {
            D3D11_RECT r{ rect->left, rect->top, rect->right, rect->bottom };
            ctx1->ClearView(v, c, &r, 1);
        }
        return D3D_OK;
    }
    Storage* st = s->storage.get();
    if (st->fi.bytes == 4 && !st->fi.compressed)
    {
        RECT r = rect ? *rect : SurfaceRect(s);
        UINT w = r.right - r.left, h = r.bottom - r.top;
        if (st->cpuOnly)
        {
            UINT pitch = RowPitch(st->fi, s->Width());
            for (UINT y = 0; y < h; y++)
                for (UINT x = 0; x < w; x++)
                    ((DWORD*)(st->cpu[s->sub].data() + (size_t)(r.top + y) * pitch))[r.left + x] = color;
        }
        else
        {
            std::vector<DWORD> fill((size_t)w * h, color);
            D3DBOX box{ (UINT)r.left, (UINT)r.top, (UINT)r.right, (UINT)r.bottom, 0, 1 };
            st->Upload(s->sub, box, (const BYTE*)fill.data(), w * 4, w * h * 4);
        }
    }
    return D3D_OK;
}

// ---------------------------------------------------------------- targets

HRESULT STDMETHODCALLTYPE Device::SetRenderTarget(DWORD i, IDirect3DSurface9* surface)
{
    if (i >= 4 || (i == 0 && !surface))
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(this);
    if (capturing)
        CaptureTarget(i, static_cast<Surface*>(surface));
    rt[i] = static_cast<Surface*>(surface);
    if (i == 0)
        SetViewportToTarget();
    dirty |= DIRTY_TARGETS | DIRTY_TEXTURES;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetRenderTarget(DWORD i, IDirect3DSurface9** out)
{
    if (!out || i >= 4)
        return D3DERR_INVALIDCALL;
    *out = rt[i].Get();
    if (!*out)
        return D3DERR_NOTFOUND;
    (*out)->AddRef();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetDepthStencilSurface(IDirect3DSurface9* surface)
{
    LOCK_DEVICE(this);
    if (capturing)
        Log("SetDepthStencilSurface %ux%u", surface ? static_cast<Surface*>(surface)->Width() : 0, surface ? static_cast<Surface*>(surface)->Height() : 0);
    ds = static_cast<Surface*>(surface);
    dirty |= DIRTY_TARGETS | DIRTY_DEPTH | DIRTY_TEXTURES | DIRTY_RASTER;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetDepthStencilSurface(IDirect3DSurface9** out)
{
    if (!out)
        return D3DERR_INVALIDCALL;
    *out = ds.Get();
    if (!*out)
        return D3DERR_NOTFOUND;
    (*out)->AddRef();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::BeginScene() { return D3D_OK; }
HRESULT STDMETHODCALLTYPE Device::EndScene() { return D3D_OK; }

HRESULT STDMETHODCALLTYPE Device::Clear(DWORD count, const D3DRECT* rects, DWORD flags, D3DCOLOR color, float z, DWORD stencil)
{
    LOCK_DEVICE(this);
    if (capturing)
        Log("Clear flags %u color %08X z %.3f stencil %u rects %u", (UINT)flags, (UINT)color, z, (UINT)stencil, (UINT)count);
    FlushProxies();
    if (!ds)
        flags &= ~(D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL);
    if (!flags)
        return D3D_OK;
    Surface* target = rt[0] ? rt[0].Get() : ds.Get();
    if (!target)
        return D3D_OK;
    LONG tw = (LONG)target->Width(), th = (LONG)target->Height();

    // D3D9 clears the viewport, inside the scissor rect when that is on
    const D3DVIEWPORT9& vp = state.viewport;
    D3D11_RECT area{ (LONG)vp.X, (LONG)vp.Y, (LONG)(vp.X + vp.Width), (LONG)(vp.Y + vp.Height) };
    if (state.rs[D3DRS_SCISSORTESTENABLE])
    {
        area.left = std::max(area.left, state.scissor.left);
        area.top = std::max(area.top, state.scissor.top);
        area.right = std::min(area.right, state.scissor.right);
        area.bottom = std::min(area.bottom, state.scissor.bottom);
    }
    area.right = std::min(area.right, tw);
    area.bottom = std::min(area.bottom, th);
    if (area.right <= area.left || area.bottom <= area.top)
        return D3D_OK;

    bool full = count == 0 && area.left == 0 && area.top == 0 && area.right == tw && area.bottom == th;
    bool dsMatches = ds && (LONG)ds->Width() == tw && (LONG)ds->Height() == th;
    if (full && (!(flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL)) || dsMatches))
    {
        if (flags & D3DCLEAR_TARGET)
        {
            float c[4];
            ColorToFloat(color, c);
            for (auto& r : rt)
                if (r)
                    if (auto* v = r->RTV(false))
                        ctx->ClearRenderTargetView(v, c);
        }
        if (flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL))
            if (auto* v = ds->DSV(0))
            {
                UINT f = ((flags & D3DCLEAR_ZBUFFER) ? D3D11_CLEAR_DEPTH : 0) | ((flags & D3DCLEAR_STENCIL) ? D3D11_CLEAR_STENCIL : 0);
                ctx->ClearDepthStencilView(v, f, z, (UINT8)stencil);
            }
        return D3D_OK;
    }

    if (count == 0 || !rects)
        ClearRect(area, flags, color, z, stencil);
    else
        for (DWORD i = 0; i < count; i++)
        {
            D3D11_RECT r{ std::max((LONG)rects[i].x1, area.left), std::max((LONG)rects[i].y1, area.top),
                std::min((LONG)rects[i].x2, area.right), std::min((LONG)rects[i].y2, area.bottom) };
            if (r.right > r.left && r.bottom > r.top)
                ClearRect(r, flags, color, z, stencil);
        }
    return D3D_OK;
}

// ---------------------------------------------------------------- fixed-function state

#define RECORD(field) do { if (recording) recording->mask.field = true; } while (0)
#define RECORD_BIT(field, i) do { if (recording) recording->mask.field.set(i); } while (0)

static void MatMul(const D3DMATRIX& a, const D3DMATRIX& b, D3DMATRIX& out)
{
    D3DMATRIX r;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j] + a.m[i][3] * b.m[3][j];
    out = r;
}

HRESULT STDMETHODCALLTYPE Device::SetTransform(D3DTRANSFORMSTATETYPE t, const D3DMATRIX* m)
{
    int slot = TransformSlot(t);
    if (!m)
        return D3DERR_INVALIDCALL;
    if (slot < 0)
        return D3D_OK;
    LOCK_DEVICE(this);
    upd->transforms[slot] = *m;
    RECORD_BIT(transforms, slot);
    dirty |= DIRTY_FF;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetTransform(D3DTRANSFORMSTATETYPE t, D3DMATRIX* m)
{
    int slot = TransformSlot(t);
    if (!m)
        return D3DERR_INVALIDCALL;
    if (slot < 0)
    {
        memset(m, 0, sizeof(*m));
        m->_11 = m->_22 = m->_33 = m->_44 = 1.0f;
        return D3D_OK;
    }
    *m = state.transforms[slot];
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::MultiplyTransform(D3DTRANSFORMSTATETYPE t, const D3DMATRIX* m)
{
    int slot = TransformSlot(t);
    if (!m)
        return D3DERR_INVALIDCALL;
    if (slot < 0)
        return D3D_OK;
    D3DMATRIX r;
    MatMul(*m, upd->transforms[slot], r);
    return SetTransform(t, &r);
}

HRESULT STDMETHODCALLTYPE Device::SetViewport(const D3DVIEWPORT9* vp)
{
    if (!vp)
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(this);
    upd->viewport = *vp;
    RECORD(viewport);
    dirty |= DIRTY_VIEWPORT | DIRTY_SHARED | DIRTY_FF;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetViewport(D3DVIEWPORT9* vp)
{
    if (!vp)
        return D3DERR_INVALIDCALL;
    *vp = state.viewport;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetMaterial(const D3DMATERIAL9* m)
{
    if (!m)
        return D3DERR_INVALIDCALL;
    upd->material = *m;
    RECORD(material);
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetMaterial(D3DMATERIAL9* m)
{
    if (!m)
        return D3DERR_INVALIDCALL;
    *m = state.material;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetLight(DWORD, const D3DLIGHT9*) { return D3D_OK; }
HRESULT STDMETHODCALLTYPE Device::GetLight(DWORD, D3DLIGHT9* l) { if (l) memset(l, 0, sizeof(*l)); return D3D_OK; }
HRESULT STDMETHODCALLTYPE Device::LightEnable(DWORD, WINBOOL) { return D3D_OK; }
HRESULT STDMETHODCALLTYPE Device::GetLightEnable(DWORD, WINBOOL* e) { if (e) *e = FALSE; return D3D_OK; }

HRESULT STDMETHODCALLTYPE Device::SetClipPlane(DWORD i, const float* p)
{
    if (i >= 6 || !p)
        return D3DERR_INVALIDCALL;
    memcpy(upd->clipPlanes[i], p, 16);
    RECORD_BIT(clip, i);
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetClipPlane(DWORD i, float* p)
{
    if (i >= 6 || !p)
        return D3DERR_INVALIDCALL;
    memcpy(p, state.clipPlanes[i], 16);
    return D3D_OK;
}

// What each render state affects, so a change only rebuilds that.
static const UINT* RenderStateDirty()
{
    static UINT table[256];
    static bool made = false;
    if (made)
        return table;
    for (auto s : { D3DRS_ALPHABLENDENABLE, D3DRS_SRCBLEND, D3DRS_DESTBLEND, D3DRS_BLENDOP, D3DRS_SEPARATEALPHABLENDENABLE,
             D3DRS_SRCBLENDALPHA, D3DRS_DESTBLENDALPHA, D3DRS_BLENDOPALPHA, D3DRS_COLORWRITEENABLE, D3DRS_COLORWRITEENABLE1,
             D3DRS_COLORWRITEENABLE2, D3DRS_COLORWRITEENABLE3, D3DRS_BLENDFACTOR, D3DRS_MULTISAMPLEMASK })
        table[s] |= DIRTY_BLEND;
    for (auto s : { D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_ZFUNC, D3DRS_STENCILENABLE, D3DRS_STENCILFAIL, D3DRS_STENCILZFAIL,
             D3DRS_STENCILPASS, D3DRS_STENCILFUNC, D3DRS_STENCILREF, D3DRS_STENCILMASK, D3DRS_STENCILWRITEMASK,
             D3DRS_TWOSIDEDSTENCILMODE, D3DRS_CCW_STENCILFAIL, D3DRS_CCW_STENCILZFAIL, D3DRS_CCW_STENCILPASS, D3DRS_CCW_STENCILFUNC })
        table[s] |= DIRTY_DEPTH;
    for (auto s : { D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_STENCILENABLE, D3DRS_STENCILWRITEMASK, D3DRS_SRGBWRITEENABLE })
        table[s] |= DIRTY_TEXTURES;   // decide read-only depth views and sRGB targets
    for (auto s : { D3DRS_FILLMODE, D3DRS_CULLMODE, D3DRS_DEPTHBIAS, D3DRS_SLOPESCALEDEPTHBIAS, D3DRS_SCISSORTESTENABLE,
             D3DRS_MULTISAMPLEANTIALIAS, D3DRS_ANTIALIASEDLINEENABLE })
        table[s] |= DIRTY_RASTER;
    for (auto s : { D3DRS_ALPHATESTENABLE, D3DRS_ALPHAREF, D3DRS_ALPHAFUNC })
        table[s] |= DIRTY_SHARED;
    for (auto s : { D3DRS_TEXTUREFACTOR, D3DRS_SPECULARENABLE })
        table[s] |= DIRTY_FF;
    made = true;
    return table;
}

HRESULT STDMETHODCALLTYPE Device::SetRenderState(D3DRENDERSTATETYPE s, DWORD v)
{
    if ((UINT)s >= 256)
        return D3D_OK;
    LOCK_DEVICE(this);
    if (!recording && upd->rs[s] == v)
        return D3D_OK;
    upd->rs[s] = v;
    RECORD_BIT(rs, s);
    dirty |= RenderStateDirty()[s];
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetRenderState(D3DRENDERSTATETYPE s, DWORD* v)
{
    if (!v || (UINT)s >= 256)
        return D3DERR_INVALIDCALL;
    *v = state.rs[s];
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::CreateStateBlock(D3DSTATEBLOCKTYPE t, IDirect3DStateBlock9** out)
{
    if (!out)
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(this);
    StateBlock* sb = new StateBlock(this);
    StateMask& m = sb->mask;
    if (t == D3DSBT_ALL)
        m.All();
    else if (t == D3DSBT_PIXELSTATE)
    {
        m.rs.set();
        m.samp.set();
        m.tss.set();
        m.ps = true;
        m.psF.set();
        m.psI.set();
        m.psB.set();
    }
    else
    {
        m.rs.set();
        m.vs = true;
        m.vsF.set();
        m.vsI.set();
        m.vsB.set();
        m.decl = true;
        m.freq.set();
    }
    sb->Capture();
    *out = sb;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::BeginStateBlock()
{
    LOCK_DEVICE(this);
    if (recording)
        return D3DERR_INVALIDCALL;
    recording = new StateBlock(this);
    recording->state = state;
    upd = &recording->state;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::EndStateBlock(IDirect3DStateBlock9** out)
{
    LOCK_DEVICE(this);
    if (!recording || !out)
        return D3DERR_INVALIDCALL;
    *out = recording;
    recording = nullptr;
    upd = &state;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetClipStatus(const D3DCLIPSTATUS9*) { return D3D_OK; }
HRESULT STDMETHODCALLTYPE Device::GetClipStatus(D3DCLIPSTATUS9* s) { if (s) memset(s, 0, sizeof(*s)); return D3D_OK; }

HRESULT STDMETHODCALLTYPE Device::GetTexture(DWORD stage, IDirect3DBaseTexture9** out)
{
    UINT slot = SamplerSlot(stage);
    if (!out || slot >= MAX_SAMPLERS)
        return D3DERR_INVALIDCALL;
    *out = state.tex[slot].Get();
    if (*out)
        (*out)->AddRef();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetTexture(DWORD stage, IDirect3DBaseTexture9* t)
{
    UINT slot = SamplerSlot(stage);
    if (slot >= MAX_SAMPLERS)
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(this);
    if (!recording && upd->tex[slot].Get() == t)
        return D3D_OK;
    upd->tex[slot] = t;
    RECORD_BIT(tex, slot);
    dirty |= DIRTY_TEXTURES | (slot < 4 ? (UINT)DIRTY_FF : 0u);
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE t, DWORD* v)
{
    if (!v || stage >= 8 || (UINT)t >= 33)
        return D3DERR_INVALIDCALL;
    *v = state.tss[stage][t];
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE t, DWORD v)
{
    if (stage >= 8 || (UINT)t >= 33)
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(this);
    if (!recording && upd->tss[stage][t] == v)
        return D3D_OK;
    upd->tss[stage][t] = v;
    RECORD_BIT(tss, stage * 33 + t);
    dirty |= DIRTY_FF;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetSamplerState(DWORD s, D3DSAMPLERSTATETYPE t, DWORD* v)
{
    UINT slot = SamplerSlot(s);
    if (!v || slot >= MAX_SAMPLERS || (UINT)t >= 14)
        return D3DERR_INVALIDCALL;
    *v = state.samp[slot][t];
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetSamplerState(DWORD s, D3DSAMPLERSTATETYPE t, DWORD v)
{
    UINT slot = SamplerSlot(s);
    if (slot >= MAX_SAMPLERS || (UINT)t >= 14)
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(this);
    if (!recording && upd->samp[slot][t] == v)
        return D3D_OK;
    upd->samp[slot][t] = v;
    RECORD_BIT(samp, slot * 14 + t);
    samplerDirty |= 1u << slot;
    if (t == D3DSAMP_SRGBTEXTURE)
        dirty |= DIRTY_TEXTURES;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::ValidateDevice(DWORD* passes) { if (passes) *passes = 1; return D3D_OK; }
HRESULT STDMETHODCALLTYPE Device::SetPaletteEntries(UINT, const PALETTEENTRY*) { return D3D_OK; }
HRESULT STDMETHODCALLTYPE Device::GetPaletteEntries(UINT, PALETTEENTRY*) { return D3DERR_INVALIDCALL; }
HRESULT STDMETHODCALLTYPE Device::SetCurrentTexturePalette(UINT) { return D3D_OK; }
HRESULT STDMETHODCALLTYPE Device::GetCurrentTexturePalette(UINT* p) { if (p) *p = 0; return D3D_OK; }

HRESULT STDMETHODCALLTYPE Device::SetScissorRect(const RECT* r)
{
    if (!r)
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(this);
    upd->scissor = *r;
    RECORD(scissor);
    dirty |= DIRTY_SCISSOR;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetScissorRect(RECT* r)
{
    if (!r)
        return D3DERR_INVALIDCALL;
    *r = state.scissor;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetSoftwareVertexProcessing(WINBOOL s) { softwareVP = s; return D3D_OK; }
WINBOOL STDMETHODCALLTYPE Device::GetSoftwareVertexProcessing() { return softwareVP; }
HRESULT STDMETHODCALLTYPE Device::SetNPatchMode(float) { return D3D_OK; }
float STDMETHODCALLTYPE Device::GetNPatchMode() { return 0.0f; }
HRESULT STDMETHODCALLTYPE Device::ProcessVertices(UINT, UINT, UINT, IDirect3DVertexBuffer9*, IDirect3DVertexDeclaration9*, DWORD) { return D3DERR_INVALIDCALL; }

// ---------------------------------------------------------------- vertex input

HRESULT STDMETHODCALLTYPE Device::CreateVertexDeclaration(const D3DVERTEXELEMENT9* e, IDirect3DVertexDeclaration9** out)
{
    if (!e || !out)
        return D3DERR_INVALIDCALL;
    *out = new VertexDeclaration(this, e);
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetVertexDeclaration(IDirect3DVertexDeclaration9* d)
{
    LOCK_DEVICE(this);
    VertexDeclaration* decl = static_cast<VertexDeclaration*>(d);
    if (!recording && upd->decl.Get() == decl)
        return D3D_OK;
    upd->decl = decl;
    upd->fvf = decl ? decl->fvf : 0;
    RECORD(decl);
    dirty |= DIRTY_SHADERS | DIRTY_FF;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetVertexDeclaration(IDirect3DVertexDeclaration9** out)
{
    if (!out)
        return D3DERR_INVALIDCALL;
    *out = state.decl.Get();
    if (*out)
        (*out)->AddRef();
    return D3D_OK;
}

VertexDeclaration* Device::DeclForFVF(DWORD fvf)
{
    auto& slot = fvfDecls[fvf];
    if (slot)
        return slot.Get();
    std::vector<D3DVERTEXELEMENT9> e;
    WORD offset = 0;
    auto add = [&](BYTE type, BYTE usage, BYTE index, WORD size) {
        e.push_back({ 0, offset, type, D3DDECLMETHOD_DEFAULT, usage, index });
        offset += size;
    };
    DWORD pos = fvf & D3DFVF_POSITION_MASK;
    if (pos == D3DFVF_XYZRHW)
        add(D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_POSITIONT, 0, 16);
    else if (pos == D3DFVF_XYZW)
        add(D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_POSITION, 0, 16);
    else if (pos)
    {
        add(D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_POSITION, 0, 12);
        int weights = pos == D3DFVF_XYZ ? 0 : (int)((pos - D3DFVF_XYZB1) / 2) + 1;
        bool lastIsIndex = (fvf & D3DFVF_LASTBETA_UBYTE4) || (fvf & D3DFVF_LASTBETA_D3DCOLOR);
        int floats = lastIsIndex ? weights - 1 : weights;
        if (floats > 0)
            add((BYTE)(D3DDECLTYPE_FLOAT1 + floats - 1), D3DDECLUSAGE_BLENDWEIGHT, 0, (WORD)(floats * 4));
        if (lastIsIndex && weights > 0)
            add((fvf & D3DFVF_LASTBETA_UBYTE4) ? D3DDECLTYPE_UBYTE4 : D3DDECLTYPE_D3DCOLOR, D3DDECLUSAGE_BLENDINDICES, 0, 4);
    }
    if (fvf & D3DFVF_NORMAL) add(D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_NORMAL, 0, 12);
    if (fvf & D3DFVF_PSIZE) add(D3DDECLTYPE_FLOAT1, D3DDECLUSAGE_PSIZE, 0, 4);
    if (fvf & D3DFVF_DIFFUSE) add(D3DDECLTYPE_D3DCOLOR, D3DDECLUSAGE_COLOR, 0, 4);
    if (fvf & D3DFVF_SPECULAR) add(D3DDECLTYPE_D3DCOLOR, D3DDECLUSAGE_COLOR, 1, 4);
    UINT texCount = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
    for (UINT i = 0; i < texCount && i < 8; i++)
    {
        UINT fmt = (fvf >> (16 + i * 2)) & 3;   // 0: 2 floats, 1: 3, 2: 4, 3: 1
        UINT n = fmt == 0 ? 2 : fmt == 1 ? 3 : fmt == 2 ? 4 : 1;
        add((BYTE)(D3DDECLTYPE_FLOAT1 + n - 1), D3DDECLUSAGE_TEXCOORD, (BYTE)i, (WORD)(n * 4));
    }
    e.push_back(D3DDECL_END());
    slot.Attach(new VertexDeclaration(this, e.data()));
    slot->fvf = fvf;
    return slot.Get();
}

HRESULT STDMETHODCALLTYPE Device::SetFVF(DWORD fvf)
{
    LOCK_DEVICE(this);
    if (fvf == 0)
        return D3D_OK;
    VertexDeclaration* decl = DeclForFVF(fvf);
    if (!recording && upd->decl.Get() == decl)
        return D3D_OK;
    upd->decl = decl;
    upd->fvf = fvf;
    RECORD(decl);
    dirty |= DIRTY_SHADERS | DIRTY_FF;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetFVF(DWORD* fvf)
{
    if (!fvf)
        return D3DERR_INVALIDCALL;
    *fvf = state.fvf;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetStreamSource(UINT i, IDirect3DVertexBuffer9* vb, UINT offset, UINT stride)
{
    if (i >= MAX_STREAMS)
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(this);
    auto& s = upd->streams[i];
    s.vb = static_cast<VertexBuffer*>(vb);
    s.offset = offset;
    s.stride = stride;
    RECORD_BIT(stream, i);
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetStreamSource(UINT i, IDirect3DVertexBuffer9** vb, UINT* offset, UINT* stride)
{
    if (i >= MAX_STREAMS || !vb || !offset || !stride)
        return D3DERR_INVALIDCALL;
    auto& s = state.streams[i];
    *vb = s.vb.Get();
    if (*vb)
        (*vb)->AddRef();
    *offset = s.offset;
    *stride = s.stride;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetStreamSourceFreq(UINT i, UINT div)
{
    if (i >= MAX_STREAMS)
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(this);
    if (!recording && upd->streams[i].freq == div)
        return D3D_OK;
    upd->streams[i].freq = div;
    RECORD_BIT(freq, i);
    dirty |= DIRTY_SHADERS;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetStreamSourceFreq(UINT i, UINT* div)
{
    if (i >= MAX_STREAMS || !div)
        return D3DERR_INVALIDCALL;
    *div = state.streams[i].freq;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetIndices(IDirect3DIndexBuffer9* ib)
{
    LOCK_DEVICE(this);
    upd->ib = static_cast<IndexBuffer*>(ib);
    RECORD(ib);
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetIndices(IDirect3DIndexBuffer9** out)
{
    if (!out)
        return D3DERR_INVALIDCALL;
    *out = state.ib.Get();
    if (*out)
        (*out)->AddRef();
    return D3D_OK;
}

// ---------------------------------------------------------------- shaders

HRESULT STDMETHODCALLTYPE Device::CreateVertexShader(const DWORD* f, IDirect3DVertexShader9** out)
{
    if (!f || !out)
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(this);
    ScopedTimer createTimer(g_frame.create);
    g_frame.creates++;
    *out = new VertexShader(this, f, D3D9ShaderSize(f));
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetVertexShader(IDirect3DVertexShader9* s)
{
    LOCK_DEVICE(this);
    if (!recording && upd->vs.Get() == static_cast<VertexShader*>(s))
        return D3D_OK;
    upd->vs = static_cast<VertexShader*>(s);
    RECORD(vs);
    dirty |= DIRTY_SHADERS | DIRTY_FF;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetVertexShader(IDirect3DVertexShader9** out)
{
    if (!out)
        return D3DERR_INVALIDCALL;
    *out = state.vs.Get();
    if (*out)
        (*out)->AddRef();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::CreatePixelShader(const DWORD* f, IDirect3DPixelShader9** out)
{
    if (!f || !out)
        return D3DERR_INVALIDCALL;
    LOCK_DEVICE(this);
    ScopedTimer createTimer(g_frame.create);
    g_frame.creates++;
    *out = new PixelShader(this, f, D3D9ShaderSize(f));
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetPixelShader(IDirect3DPixelShader9* s)
{
    LOCK_DEVICE(this);
    if (!recording && upd->ps.Get() == static_cast<PixelShader*>(s))
        return D3D_OK;
    upd->ps = static_cast<PixelShader*>(s);
    RECORD(ps);
    dirty |= DIRTY_SHADERS | DIRTY_FF;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetPixelShader(IDirect3DPixelShader9** out)
{
    if (!out)
        return D3DERR_INVALIDCALL;
    *out = state.ps.Get();
    if (*out)
        (*out)->AddRef();
    return D3D_OK;
}

#define CONST_SETTER(Name, field, maskField, limit, type, width, flag)                        \
    HRESULT STDMETHODCALLTYPE Device::Set##Name(UINT r, const type* d, UINT n)                  \
    {                                                                                           \
        if (!d || r + n > limit)                                                                \
            return D3DERR_INVALIDCALL;                                                          \
        LOCK_DEVICE(this);                                                                      \
        memcpy(&upd->field[r], d, n * width * sizeof(type));                                    \
        if (recording)                                                                          \
            for (UINT i = 0; i < n; i++) recording->mask.maskField.set(r + i);                  \
        dirty |= flag;                                                                          \
        return D3D_OK;                                                                          \
    }                                                                                           \
    HRESULT STDMETHODCALLTYPE Device::Get##Name(UINT r, type* d, UINT n)                        \
    {                                                                                           \
        if (!d || r + n > limit)                                                                \
            return D3DERR_INVALIDCALL;                                                          \
        memcpy(d, &state.field[r], n * width * sizeof(type));                                   \
        return D3D_OK;                                                                          \
    }

CONST_SETTER(VertexShaderConstantF, vsF, vsF, 256, float, 4, DIRTY_VSCONST)
CONST_SETTER(PixelShaderConstantF, psF, psF, 256, float, 4, DIRTY_PSCONST)
CONST_SETTER(VertexShaderConstantI, vsI, vsI, 16, int, 4, DIRTY_SHARED)
CONST_SETTER(PixelShaderConstantI, psI, psI, 16, int, 4, DIRTY_SHARED)
CONST_SETTER(VertexShaderConstantB, vsB, vsB, 16, WINBOOL, 1, DIRTY_SHARED)
CONST_SETTER(PixelShaderConstantB, psB, psB, 16, WINBOOL, 1, DIRTY_SHARED)

HRESULT STDMETHODCALLTYPE Device::DrawRectPatch(UINT, const float*, const D3DRECTPATCH_INFO*) { return D3DERR_INVALIDCALL; }
HRESULT STDMETHODCALLTYPE Device::DrawTriPatch(UINT, const float*, const D3DTRIPATCH_INFO*) { return D3DERR_INVALIDCALL; }
HRESULT STDMETHODCALLTYPE Device::DeletePatch(UINT) { return D3DERR_INVALIDCALL; }

HRESULT STDMETHODCALLTYPE Device::CreateQuery(D3DQUERYTYPE t, IDirect3DQuery9** out)
{
    if (t != D3DQUERYTYPE_EVENT && t != D3DQUERYTYPE_OCCLUSION)
        return D3DERR_NOTAVAILABLE;
    if (!out)
        return D3D_OK;   // support check
    LOCK_DEVICE(this);
    Query* q = new Query(this, t);
    D3D11_QUERY_DESC desc{ t == D3DQUERYTYPE_EVENT ? D3D11_QUERY_EVENT : D3D11_QUERY_OCCLUSION, 0 };
    dev->CreateQuery(&desc, q->query.GetAddressOf());
    *out = q;
    return D3D_OK;
}

// ---------------------------------------------------------------- state blocks

HRESULT STDMETHODCALLTYPE StateBlock::GetDevice(IDirect3DDevice9** out)
{
    if (!out)
        return D3DERR_INVALIDCALL;
    *out = device;
    device->AddRef();
    return D3D_OK;
}

// Copies the masked parts of one state to another.
static void CopyState(State& dst, const State& src, const StateMask& m)
{
    for (UINT i = 0; i < 256; i++)
        if (m.rs[i]) dst.rs[i] = src.rs[i];
    for (UINT i = 0; i < MAX_SAMPLERS * 14; i++)
        if (m.samp[i]) dst.samp[i / 14][i % 14] = src.samp[i / 14][i % 14];
    for (UINT i = 0; i < 8 * 33; i++)
        if (m.tss[i]) dst.tss[i / 33][i % 33] = src.tss[i / 33][i % 33];
    for (UINT i = 0; i < MAX_SAMPLERS; i++)
        if (m.tex[i]) dst.tex[i] = src.tex[i];
    if (m.vs) dst.vs = src.vs;
    if (m.ps) dst.ps = src.ps;
    if (m.decl) { dst.decl = src.decl; dst.fvf = src.fvf; }
    for (UINT i = 0; i < 256; i++)
    {
        if (m.vsF[i]) memcpy(dst.vsF[i], src.vsF[i], 16);
        if (m.psF[i]) memcpy(dst.psF[i], src.psF[i], 16);
    }
    for (UINT i = 0; i < 16; i++)
    {
        if (m.vsI[i]) memcpy(dst.vsI[i], src.vsI[i], 16);
        if (m.psI[i]) memcpy(dst.psI[i], src.psI[i], 16);
        if (m.vsB[i]) dst.vsB[i] = src.vsB[i];
        if (m.psB[i]) dst.psB[i] = src.psB[i];
    }
    for (UINT i = 0; i < MAX_STREAMS; i++)
    {
        if (m.stream[i])
        {
            dst.streams[i].vb = src.streams[i].vb;
            dst.streams[i].offset = src.streams[i].offset;
            dst.streams[i].stride = src.streams[i].stride;
        }
        if (m.freq[i]) dst.streams[i].freq = src.streams[i].freq;
    }
    if (m.ib) dst.ib = src.ib;
    if (m.viewport) dst.viewport = src.viewport;
    if (m.scissor) dst.scissor = src.scissor;
    for (UINT i = 0; i < MAX_TRANSFORMS; i++)
        if (m.transforms[i]) dst.transforms[i] = src.transforms[i];
    if (m.material) dst.material = src.material;
    for (UINT i = 0; i < 6; i++)
        if (m.clip[i]) memcpy(dst.clipPlanes[i], src.clipPlanes[i], 16);
}

HRESULT STDMETHODCALLTYPE StateBlock::Capture()
{
    LOCK_DEVICE(device);
    CopyState(state, device->state, mask);
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE StateBlock::Apply()
{
    LOCK_DEVICE(device);
    CopyState(*device->upd, state, mask);
    device->dirty = DIRTY_ALL;
    device->samplerDirty = 0xFFFFF;
    return D3D_OK;
}

// ---------------------------------------------------------------- implicit swap chain

HRESULT STDMETHODCALLTYPE SwapChain9::Present(const RECT* s, const RECT* d, HWND w, const RGNDATA* r, DWORD)
{
    return device->Present(s, d, w, r);
}

HRESULT STDMETHODCALLTYPE SwapChain9::GetFrontBufferData(IDirect3DSurface9* dst) { return device->GetFrontBufferData(0, dst); }
HRESULT STDMETHODCALLTYPE SwapChain9::GetBackBuffer(UINT i, D3DBACKBUFFER_TYPE t, IDirect3DSurface9** out) { return device->GetBackBuffer(0, i, t, out); }
HRESULT STDMETHODCALLTYPE SwapChain9::GetRasterStatus(D3DRASTER_STATUS* s) { return device->GetRasterStatus(0, s); }
HRESULT STDMETHODCALLTYPE SwapChain9::GetDisplayMode(D3DDISPLAYMODE* m) { return device->GetDisplayMode(0, m); }

HRESULT STDMETHODCALLTYPE SwapChain9::GetDevice(IDirect3DDevice9** out)
{
    if (!out)
        return D3DERR_INVALIDCALL;
    *out = device;
    device->AddRef();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE SwapChain9::GetPresentParameters(D3DPRESENT_PARAMETERS* p)
{
    if (!p)
        return D3DERR_INVALIDCALL;
    *p = device->pp;
    return D3D_OK;
}
