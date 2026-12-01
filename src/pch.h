// SASRT Direct3D 11 - Direct3D 9 implemented on Direct3D 11 for Sonic & All-Stars Racing Transformed.
// Based on Skyth's Direct3D 11 mod for Sonic Generations (GenerationsD3D11, GPL-3.0).
#pragma once

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <d3d11_1.h>
#include <dxgi1_5.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

using Microsoft::WRL::ComPtr;

// ---- logging (main.cpp) ----
void Log(const char* fmt, ...);
extern std::wstring g_modDirectory;

// ---- a COM object implementing interface I ----
// The interface's own vtable comes first, so the game sees exactly the IDirect3D*9 layout; the
// virtual destructor is appended after it.
template<class I>
class ComObject : public I
{
    std::atomic<ULONG> refCount{ 1 };

public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(I))
        {
            *ppv = static_cast<I*>(this);
            this->AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refCount; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        ULONG r = --refCount;
        if (r == 0)
            delete this;
        return r;
    }
    virtual ~ComObject() = default;
};

// D3D9 formats that aren't in d3d9types.h
#define FOURCC(a, b, c, d) ((DWORD)(BYTE)(a) | ((DWORD)(BYTE)(b) << 8) | ((DWORD)(BYTE)(c) << 16) | ((DWORD)(BYTE)(d) << 24))
#define D3DFMT_INTZ_ ((D3DFORMAT)FOURCC('I', 'N', 'T', 'Z'))
#define D3DFMT_RAWZ_ ((D3DFORMAT)FOURCC('R', 'A', 'W', 'Z'))
#define D3DFMT_DF16_ ((D3DFORMAT)FOURCC('D', 'F', '1', '6'))
#define D3DFMT_DF24_ ((D3DFORMAT)FOURCC('D', 'F', '2', '4'))
#define D3DFMT_NULL_ ((D3DFORMAT)FOURCC('N', 'U', 'L', 'L'))
#define D3DFMT_ATI1_ ((D3DFORMAT)FOURCC('A', 'T', 'I', '1'))
#define D3DFMT_ATI2_ ((D3DFORMAT)FOURCC('A', 'T', 'I', '2'))

// ---- per-frame timing, for the slow-frame log (device.cpp) ----
struct FrameTimes
{
    double lock, create, compile, draw, present;
    UINT locks, readbacks, uploadKB, creates, compiles, draws;
};
extern FrameTimes g_frame;

struct ScopedTimer
{
    double& total;
    LARGE_INTEGER start;
    explicit ScopedTimer(double& t) : total(t) { QueryPerformanceCounter(&start); }
    ~ScopedTimer()
    {
        static LARGE_INTEGER freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        total += (now.QuadPart - start.QuadPart) * 1000.0 / freq.QuadPart;
    }
};
