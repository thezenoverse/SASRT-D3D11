// D3D9 -> DXGI formats (after TypeConverter in GenerationsD3D11).
#include "format.h"

static FormatInfo Make(DXGI_FORMAT res, DXGI_FORMAT srv, DXGI_FORMAT srgb, DXGI_FORMAT rtv, DXGI_FORMAT rtvSrgb,
    UINT bytes, bool depth = false, bool compressed = false)
{
    FormatInfo f;
    f.resource = res;
    f.srv = srv;
    f.srvSrgb = srgb;
    f.rtv = rtv;
    f.rtvSrgb = rtvSrgb;
    f.depth = depth;
    f.compressed = compressed;
    f.bytes = bytes;
    f.gpuBytes = bytes;
    f.conv = CONV_NONE;
    return f;
}

static FormatInfo Plain(DXGI_FORMAT f, UINT bytes)
{
    return Make(f, f, f, f, f, bytes);
}

bool GetFormatInfo(D3DFORMAT format, FormatInfo* info)
{
    switch ((DWORD)format)
    {
    case D3DFMT_A8R8G8B8:
        *info = Make(DXGI_FORMAT_B8G8R8A8_TYPELESS, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
            DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, 4);
        return true;
    case D3DFMT_X8R8G8B8:
        *info = Make(DXGI_FORMAT_B8G8R8X8_TYPELESS, DXGI_FORMAT_B8G8R8X8_UNORM, DXGI_FORMAT_B8G8R8X8_UNORM_SRGB,
            DXGI_FORMAT_B8G8R8X8_UNORM, DXGI_FORMAT_B8G8R8X8_UNORM_SRGB, 4);
        return true;
    case D3DFMT_R8G8B8:
        *info = Make(DXGI_FORMAT_B8G8R8X8_TYPELESS, DXGI_FORMAT_B8G8R8X8_UNORM, DXGI_FORMAT_B8G8R8X8_UNORM_SRGB,
            DXGI_FORMAT_B8G8R8X8_UNORM, DXGI_FORMAT_B8G8R8X8_UNORM_SRGB, 4);
        info->bytes = 3;
        info->conv = CONV_RGB24;
        return true;
    case D3DFMT_A8B8G8R8:
    case D3DFMT_X8B8G8R8:
        *info = Make(DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
            DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 4);
        return true;
    case D3DFMT_A2B10G10R10: *info = Plain(DXGI_FORMAT_R10G10B10A2_UNORM, 4); return true;
    case D3DFMT_A16B16G16R16: *info = Plain(DXGI_FORMAT_R16G16B16A16_UNORM, 8); return true;
    case D3DFMT_A16B16G16R16F: *info = Plain(DXGI_FORMAT_R16G16B16A16_FLOAT, 8); return true;
    case D3DFMT_A32B32G32R32F: *info = Plain(DXGI_FORMAT_R32G32B32A32_FLOAT, 16); return true;
    case D3DFMT_G16R16: *info = Plain(DXGI_FORMAT_R16G16_UNORM, 4); return true;
    case D3DFMT_G16R16F: *info = Plain(DXGI_FORMAT_R16G16_FLOAT, 4); return true;
    case D3DFMT_G32R32F: *info = Plain(DXGI_FORMAT_R32G32_FLOAT, 8); return true;
    case D3DFMT_R16F: *info = Plain(DXGI_FORMAT_R16_FLOAT, 2); return true;
    case D3DFMT_R32F: *info = Plain(DXGI_FORMAT_R32_FLOAT, 4); return true;
    case D3DFMT_A1R5G5B5: *info = Plain(DXGI_FORMAT_B5G5R5A1_UNORM, 2); return true;
    case D3DFMT_X1R5G5B5: *info = Plain(DXGI_FORMAT_B5G5R5A1_UNORM, 2); info->conv = CONV_X1RGB5; return true;
    case D3DFMT_R5G6B5: *info = Plain(DXGI_FORMAT_B5G6R5_UNORM, 2); return true;
    case D3DFMT_A4R4G4B4: *info = Plain(DXGI_FORMAT_B4G4R4A4_UNORM, 2); return true;
    case D3DFMT_X4R4G4B4: *info = Plain(DXGI_FORMAT_B4G4R4A4_UNORM, 2); info->conv = CONV_X4RGB4; return true;
    case D3DFMT_A8: *info = Plain(DXGI_FORMAT_A8_UNORM, 1); return true;
    // D3D11 has no luminance formats: L is copied into r, g and b on upload
    case D3DFMT_L8: *info = Plain(DXGI_FORMAT_R8G8B8A8_UNORM, 4); info->bytes = 1; info->conv = CONV_L8; return true;
    case D3DFMT_A8L8: *info = Plain(DXGI_FORMAT_R8G8B8A8_UNORM, 4); info->bytes = 2; info->conv = CONV_A8L8; return true;
    case D3DFMT_L16: *info = Plain(DXGI_FORMAT_R16G16B16A16_UNORM, 8); info->bytes = 2; info->conv = CONV_L16; return true;
    case D3DFMT_V8U8: *info = Plain(DXGI_FORMAT_R8G8_SNORM, 2); return true;
    case D3DFMT_Q8W8V8U8: *info = Plain(DXGI_FORMAT_R8G8B8A8_SNORM, 4); return true;
    case D3DFMT_V16U16: *info = Plain(DXGI_FORMAT_R16G16_SNORM, 4); return true;
    case D3DFMT_Q16W16V16U16: *info = Plain(DXGI_FORMAT_R16G16B16A16_SNORM, 8); return true;
    case D3DFMT_DXT1:
        *info = Make(DXGI_FORMAT_BC1_TYPELESS, DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_BC1_UNORM_SRGB,
            DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN, 8, false, true);
        return true;
    case D3DFMT_DXT2:
    case D3DFMT_DXT3:
        *info = Make(DXGI_FORMAT_BC2_TYPELESS, DXGI_FORMAT_BC2_UNORM, DXGI_FORMAT_BC2_UNORM_SRGB,
            DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN, 16, false, true);
        return true;
    case D3DFMT_DXT4:
    case D3DFMT_DXT5:
        *info = Make(DXGI_FORMAT_BC3_TYPELESS, DXGI_FORMAT_BC3_UNORM, DXGI_FORMAT_BC3_UNORM_SRGB,
            DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN, 16, false, true);
        return true;
    default:
        break;
    }

    if (format == D3DFMT_ATI1_)
    {
        *info = Make(DXGI_FORMAT_BC4_UNORM, DXGI_FORMAT_BC4_UNORM, DXGI_FORMAT_BC4_UNORM, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN, 8, false, true);
        return true;
    }
    if (format == D3DFMT_ATI2_)
    {
        *info = Make(DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN, 16, false, true);
        return true;
    }

    // Depth formats: typeless so they can also be read in shaders (INTZ, RAWZ, DF16/24).
    if (format == D3DFMT_D24S8 || format == D3DFMT_D24X8 || format == D3DFMT_D24FS8 || format == D3DFMT_D24X4S4 ||
        format == D3DFMT_D15S1 || format == D3DFMT_INTZ_ || format == D3DFMT_RAWZ_ || format == D3DFMT_DF24_)
    {
        *info = Make(DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_R24_UNORM_X8_TYPELESS, DXGI_FORMAT_R24_UNORM_X8_TYPELESS,
            DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_D24_UNORM_S8_UINT, 4, true);
        return true;
    }
    if (format == D3DFMT_D16 || format == D3DFMT_D16_LOCKABLE || format == D3DFMT_DF16_)
    {
        *info = Make(DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_UNORM,
            DXGI_FORMAT_D16_UNORM, DXGI_FORMAT_D16_UNORM, 2, true);
        return true;
    }
    if (format == D3DFMT_D32 || format == D3DFMT_D32F_LOCKABLE || format == D3DFMT_D32_LOCKABLE)
    {
        *info = Make(DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_FLOAT,
            DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_D32_FLOAT, 4, true);
        return true;
    }
    return false;
}

DXGI_FORMAT DeclTypeFormat(D3DDECLTYPE type)
{
    switch (type)
    {
    case D3DDECLTYPE_FLOAT1: return DXGI_FORMAT_R32_FLOAT;
    case D3DDECLTYPE_FLOAT2: return DXGI_FORMAT_R32G32_FLOAT;
    case D3DDECLTYPE_FLOAT3: return DXGI_FORMAT_R32G32B32_FLOAT;
    case D3DDECLTYPE_FLOAT4: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case D3DDECLTYPE_D3DCOLOR: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case D3DDECLTYPE_UBYTE4: return DXGI_FORMAT_R8G8B8A8_UINT;
    case D3DDECLTYPE_SHORT2: return DXGI_FORMAT_R16G16_SINT;
    case D3DDECLTYPE_SHORT4: return DXGI_FORMAT_R16G16B16A16_SINT;
    case D3DDECLTYPE_UBYTE4N: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case D3DDECLTYPE_SHORT2N: return DXGI_FORMAT_R16G16_SNORM;
    case D3DDECLTYPE_SHORT4N: return DXGI_FORMAT_R16G16B16A16_SNORM;
    case D3DDECLTYPE_USHORT2N: return DXGI_FORMAT_R16G16_UNORM;
    case D3DDECLTYPE_USHORT4N: return DXGI_FORMAT_R16G16B16A16_UNORM;
    case D3DDECLTYPE_UDEC3: return DXGI_FORMAT_R10G10B10A2_UINT;
    case D3DDECLTYPE_DEC3N: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case D3DDECLTYPE_FLOAT16_2: return DXGI_FORMAT_R16G16_FLOAT;
    case D3DDECLTYPE_FLOAT16_4: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

const char* DeclUsageName(BYTE usage)
{
    switch (usage)
    {
    case D3DDECLUSAGE_POSITION: return "POSITION";
    case D3DDECLUSAGE_BLENDWEIGHT: return "BLENDWEIGHT";
    case D3DDECLUSAGE_BLENDINDICES: return "BLENDINDICES";
    case D3DDECLUSAGE_NORMAL: return "NORMAL";
    case D3DDECLUSAGE_PSIZE: return "PSIZE";
    case D3DDECLUSAGE_TEXCOORD: return "TEXCOORD";
    case D3DDECLUSAGE_TANGENT: return "TANGENT";
    case D3DDECLUSAGE_BINORMAL: return "BINORMAL";
    case D3DDECLUSAGE_TESSFACTOR: return "TESSFACTOR";
    case D3DDECLUSAGE_POSITIONT: return "POSITIONT";
    case D3DDECLUSAGE_COLOR: return "COLOR";
    case D3DDECLUSAGE_FOG: return "FOG";
    case D3DDECLUSAGE_DEPTH: return "DEPTH";
    case D3DDECLUSAGE_SAMPLE: return "SAMPLE";
    default: return "UNKNOWN";
    }
}

UINT RowPitch(const FormatInfo& f, UINT width)
{
    if (f.compressed)
        return std::max(1u, (width + 3) / 4) * f.bytes;
    return width * f.bytes;
}

void ConvertRow(int conv, const BYTE* src, BYTE* dst, UINT pixels)
{
    switch (conv)
    {
    case CONV_RGB24:
        for (UINT i = 0; i < pixels; i++) { dst[i * 4] = src[i * 3]; dst[i * 4 + 1] = src[i * 3 + 1]; dst[i * 4 + 2] = src[i * 3 + 2]; dst[i * 4 + 3] = 255; }
        break;
    case CONV_L8:
        for (UINT i = 0; i < pixels; i++) { dst[i * 4] = dst[i * 4 + 1] = dst[i * 4 + 2] = src[i]; dst[i * 4 + 3] = 255; }
        break;
    case CONV_A8L8:
        for (UINT i = 0; i < pixels; i++) { dst[i * 4] = dst[i * 4 + 1] = dst[i * 4 + 2] = src[i * 2]; dst[i * 4 + 3] = src[i * 2 + 1]; }
        break;
    case CONV_X1RGB5:
        for (UINT i = 0; i < pixels; i++) ((WORD*)dst)[i] = ((const WORD*)src)[i] | 0x8000;
        break;
    case CONV_X4RGB4:
        for (UINT i = 0; i < pixels; i++) ((WORD*)dst)[i] = ((const WORD*)src)[i] | 0xF000;
        break;
    case CONV_L16:
        for (UINT i = 0; i < pixels; i++) { WORD l = ((const WORD*)src)[i]; WORD* d = (WORD*)dst + i * 4; d[0] = d[1] = d[2] = l; d[3] = 0xFFFF; }
        break;
    default:
        break;
    }
}

UINT RowCount(const FormatInfo& f, UINT height)
{
    return f.compressed ? std::max(1u, (height + 3) / 4) : height;
}
