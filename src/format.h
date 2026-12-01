#pragma once
#include "pch.h"

// How a D3D9 format is stored in Direct3D 11.
struct FormatInfo
{
    DXGI_FORMAT resource;    // texture format (typeless where views of two kinds are needed)
    DXGI_FORMAT srv;         // shader resource view (linear)
    DXGI_FORMAT srvSrgb;     // shader resource view with sRGB decoding (or same as srv)
    DXGI_FORMAT rtv;         // render target / depth stencil view
    DXGI_FORMAT rtvSrgb;
    bool depth;              // a depth / stencil format
    bool compressed;         // 4x4 blocks
    UINT bytes;              // D3D9 bytes per pixel, or per 4x4 block when compressed
    UINT gpuBytes;           // bytes per pixel in the D3D11 resource
    int conv;                // CONV_*: D3D9 data must be converted on upload
};

enum { CONV_NONE, CONV_RGB24, CONV_L8, CONV_A8L8, CONV_X1RGB5, CONV_X4RGB4, CONV_L16 };
void ConvertRow(int conv, const BYTE* src, BYTE* dst, UINT pixels);

bool GetFormatInfo(D3DFORMAT format, FormatInfo* info);
DXGI_FORMAT DeclTypeFormat(D3DDECLTYPE type);
const char* DeclUsageName(BYTE usage);
UINT RowPitch(const FormatInfo& f, UINT width);
UINT RowCount(const FormatInfo& f, UINT height);
