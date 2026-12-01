// IDirect3D9: adapter queries go to the system's Direct3D 9; CreateDevice makes our device.
#include "device.h"

static bool IsVendorHack(D3DFORMAT f)
{
    return f == (D3DFORMAT)FOURCC('R', 'E', 'S', 'Z') || f == (D3DFORMAT)FOURCC('A', 'T', 'O', 'C') ||
        f == (D3DFORMAT)FOURCC('S', 'S', 'A', 'A') || f == (D3DFORMAT)FOURCC('N', 'V', 'D', 'B') ||
        f == (D3DFORMAT)FOURCC('A', '2', 'M', '0') || f == (D3DFORMAT)FOURCC('A', '2', 'M', '1') ||
        f == (D3DFORMAT)FOURCC('G', 'E', 'T', '4') || f == (D3DFORMAT)FOURCC('G', 'E', 'T', '1') ||
        f == (D3DFORMAT)FOURCC('N', 'V', 'C', 'S');
}

HRESULT STDMETHODCALLTYPE Direct3D9::RegisterSoftwareDevice(void* init) { return real->RegisterSoftwareDevice(init); }
UINT STDMETHODCALLTYPE Direct3D9::GetAdapterCount() { return real->GetAdapterCount(); }
HRESULT STDMETHODCALLTYPE Direct3D9::GetAdapterIdentifier(UINT a, DWORD f, D3DADAPTER_IDENTIFIER9* id) { return real->GetAdapterIdentifier(a, f, id); }
UINT STDMETHODCALLTYPE Direct3D9::GetAdapterModeCount(UINT a, D3DFORMAT f) { return real->GetAdapterModeCount(a, f); }
HRESULT STDMETHODCALLTYPE Direct3D9::EnumAdapterModes(UINT a, D3DFORMAT f, UINT m, D3DDISPLAYMODE* mode) { return real->EnumAdapterModes(a, f, m, mode); }
HRESULT STDMETHODCALLTYPE Direct3D9::GetAdapterDisplayMode(UINT a, D3DDISPLAYMODE* mode) { return real->GetAdapterDisplayMode(a, mode); }
HRESULT STDMETHODCALLTYPE Direct3D9::CheckDeviceType(UINT a, D3DDEVTYPE t, D3DFORMAT df, D3DFORMAT bf, WINBOOL w) { return real->CheckDeviceType(a, t, df, bf, w); }

HRESULT STDMETHODCALLTYPE Direct3D9::CheckDeviceFormat(UINT, D3DDEVTYPE, D3DFORMAT, DWORD usage, D3DRESOURCETYPE rtype, D3DFORMAT f)
{
    if (IsVendorHack(f))
        return D3DERR_NOTAVAILABLE;
    if (f == D3DFMT_NULL_)
        return (usage & D3DUSAGE_RENDERTARGET) && rtype == D3DRTYPE_SURFACE ? D3D_OK : D3DERR_NOTAVAILABLE;
    FormatInfo fi;
    if (!GetFormatInfo(f, &fi))
        return D3DERR_NOTAVAILABLE;
    if ((usage & D3DUSAGE_DEPTHSTENCIL) && !fi.depth)
        return D3DERR_NOTAVAILABLE;
    if ((usage & D3DUSAGE_RENDERTARGET) && (fi.depth || fi.compressed || fi.conv != CONV_NONE))
        return D3DERR_NOTAVAILABLE;
    if (rtype == D3DRTYPE_VOLUMETEXTURE && (fi.depth || (usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL))))
        return D3DERR_NOTAVAILABLE;
    if ((usage & D3DUSAGE_AUTOGENMIPMAP) && (fi.compressed || fi.depth || fi.conv != CONV_NONE))
        return D3DOK_NOAUTOGEN;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Direct3D9::CheckDeviceMultiSampleType(UINT a, D3DDEVTYPE t, D3DFORMAT f, WINBOOL w, D3DMULTISAMPLE_TYPE ms, DWORD* q)
{
    if (ms == D3DMULTISAMPLE_NONE)
    {
        if (q) *q = 1;
        return D3D_OK;
    }
    if (ms != D3DMULTISAMPLE_2_SAMPLES && ms != D3DMULTISAMPLE_4_SAMPLES && ms != D3DMULTISAMPLE_8_SAMPLES)
        return D3DERR_NOTAVAILABLE;
    HRESULT hr = real->CheckDeviceMultiSampleType(a, t, f == D3DFMT_INTZ_ ? D3DFMT_D24S8 : f, w, ms, q);
    if (SUCCEEDED(hr) && q)
        *q = 1;   // we always use the standard pattern
    return hr;
}

HRESULT STDMETHODCALLTYPE Direct3D9::CheckDepthStencilMatch(UINT, D3DDEVTYPE, D3DFORMAT, D3DFORMAT, D3DFORMAT df)
{
    FormatInfo fi;
    return (GetFormatInfo(df, &fi) && fi.depth) ? D3D_OK : D3DERR_NOTAVAILABLE;
}

HRESULT STDMETHODCALLTYPE Direct3D9::CheckDeviceFormatConversion(UINT a, D3DDEVTYPE t, D3DFORMAT s, D3DFORMAT d) { return real->CheckDeviceFormatConversion(a, t, s, d); }

void FillCaps(D3DCAPS9* c)
{
    c->DeviceType = D3DDEVTYPE_HAL;
    c->Caps2 |= D3DCAPS2_DYNAMICTEXTURES | D3DCAPS2_CANAUTOGENMIPMAP | D3DCAPS2_FULLSCREENGAMMA;
    c->DevCaps |= D3DDEVCAPS_HWTRANSFORMANDLIGHT | D3DDEVCAPS_PUREDEVICE | D3DDEVCAPS_HWRASTERIZATION;
    c->VertexShaderVersion = D3DVS_VERSION(3, 0);
    c->PixelShaderVersion = D3DPS_VERSION(3, 0);
    c->MaxVertexShaderConst = 256;
    c->PixelShader1xMaxValue = 65504.0f;
    c->NumSimultaneousRTs = 4;
    c->MaxStreams = 16;
    c->MaxStreamStride = 255;
    c->MaxTextureWidth = c->MaxTextureHeight = 16384;
    c->MaxVolumeExtent = 2048;
    c->MaxTextureAspectRatio = 16384;
    c->MaxAnisotropy = 16;
    c->MaxSimultaneousTextures = 8;
    c->MaxTextureBlendStages = 8;
    c->MaxPrimitiveCount = 0xFFFFFF;
    c->MaxVertexIndex = 0xFFFFFF;
    c->MaxPointSize = 256.0f;
    c->MaxVShaderInstructionsExecuted = 0xFFFF;
    c->MaxPShaderInstructionsExecuted = 0xFFFF;
    c->MaxVertexShader30InstructionSlots = 32768;
    c->MaxPixelShader30InstructionSlots = 32768;
    c->VS20Caps.Caps = D3DVS20CAPS_PREDICATION;
    c->VS20Caps.DynamicFlowControlDepth = 24;
    c->VS20Caps.NumTemps = 32;
    c->VS20Caps.StaticFlowControlDepth = 4;
    c->PS20Caps.Caps = D3DPS20CAPS_ARBITRARYSWIZZLE | D3DPS20CAPS_GRADIENTINSTRUCTIONS | D3DPS20CAPS_PREDICATION |
        D3DPS20CAPS_NODEPENDENTREADLIMIT | D3DPS20CAPS_NOTEXINSTRUCTIONLIMIT;
    c->PS20Caps.DynamicFlowControlDepth = 24;
    c->PS20Caps.NumTemps = 32;
    c->PS20Caps.StaticFlowControlDepth = 4;
    c->PS20Caps.NumInstructionSlots = 512;
    c->DeclTypes = 0x3FF;
    c->NumSimultaneousRTs = 4;
    c->StretchRectFilterCaps = D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MINFLINEAR | D3DPTFILTERCAPS_MAGFPOINT | D3DPTFILTERCAPS_MAGFLINEAR;
}

HRESULT STDMETHODCALLTYPE Direct3D9::GetDeviceCaps(UINT a, D3DDEVTYPE t, D3DCAPS9* caps)
{
    if (!caps)
        return D3DERR_INVALIDCALL;
    if (FAILED(real->GetDeviceCaps(a, t, caps)))
        memset(caps, 0, sizeof(*caps));
    FillCaps(caps);
    caps->AdapterOrdinal = a;
    return D3D_OK;
}

HMONITOR STDMETHODCALLTYPE Direct3D9::GetAdapterMonitor(UINT a) { return real->GetAdapterMonitor(a); }

HRESULT STDMETHODCALLTYPE Direct3D9::CreateDevice(UINT a, D3DDEVTYPE t, HWND w, DWORD f, D3DPRESENT_PARAMETERS* pp, IDirect3DDevice9** out)
{
    if (!pp || !out)
        return D3DERR_INVALIDCALL;
    Log("CreateDevice: adapter %u, flags %08X", a, (UINT)f);
    Device* d = new Device(this);
    HRESULT hr = d->Init(a, t, w, f, pp);
    if (SUCCEEDED(hr))
    {
        *out = d;
        Log("Direct3D 11 device created");
        return D3D_OK;
    }
    d->Release();
    Log("Direct3D 11 device creation failed (%08X); using Direct3D 9", (UINT)hr);
    return real->CreateDevice(a, t, w, f, pp, out);
}
