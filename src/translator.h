#pragma once
#ifdef TRANSLATOR_TEST
#include "../tests/shim.h"
#else
#include "pch.h"
#endif

// Direct3D 9 shader bytecode -> HLSL (Shader Model 5), via D3DDisassemble.
// A C++ port of the ShaderTranslator in GenerationsD3D11, extended for vs/ps 1.x-3.0 forms.
//
// Register mapping in the generated HLSL:
//   cbuffer b0  float4 c[256]                      (Set*ShaderConstantF)
//   cbuffer b1  shared: booleans, ints, alpha test, depth-texture mask, half-pixel offset
//   t#/s#       the shader's samplers
// Vertex shaders leave "%PARAMS%" and "%INITS%" in the HLSL: a variant is made for each vertex
// declaration, with each input typed to match it (float4/uint4/int4) or defaulted when missing.

struct TranslatedShader
{
    bool ok = false;
    bool isPixel = false;
    std::string hlsl;              // vertex shaders: with "%PARAMS%" / "%INITS%" placeholders
    std::string error;
    std::string disassembly;
    struct Input { std::string semantic; UINT index; std::string name; };
    std::vector<Input> inputs;     // vertex shader inputs, in declaration order
    std::vector<std::string> outputParams;
    UINT samplerMask = 0;          // samplers used
    UINT constCount = 0;           // float constants read (c0 .. c[constCount - 1])
    UINT samplerCube = 0, samplerVolume = 0;
};

bool TranslatorInit();             // loads d3dcompiler_47.dll
TranslatedShader TranslateShader(const DWORD* function, size_t size);
TranslatedShader TranslateDisassembly(const std::string& disassembly);
std::string MakeVertexVariant(const TranslatedShader& vs, const std::vector<char>& inputTypes);   // 'f' 'u' 'i' or 0 (missing)
bool CompileHlsl(const std::string& hlsl, bool pixel, std::vector<BYTE>& out, std::string& error);
