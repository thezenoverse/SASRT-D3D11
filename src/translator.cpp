// Direct3D 9 shader bytecode -> HLSL. Ported from ShaderTranslator (GenerationsD3D11, by Skyth,
// GPL-3.0): the disassembly is parsed line by line and each instruction written as HLSL.
#include "translator.h"
#include <map>
#include <set>
#include <sstream>
#include <functional>

#ifndef TRANSLATOR_TEST
typedef HRESULT (WINAPI* Disassemble_t)(const void*, SIZE_T, UINT, const char*, ID3DBlob**);
typedef HRESULT (WINAPI* Compile_t)(const void*, SIZE_T, const char*, const D3D_SHADER_MACRO*, ID3DInclude*,
    const char*, const char*, UINT, UINT, ID3DBlob**, ID3DBlob**);
static Disassemble_t s_disassemble;
static Compile_t s_compile;

bool TranslatorInit()
{
    if (s_compile)
        return true;
    HMODULE m = LoadLibraryW(L"d3dcompiler_47.dll");
    if (!m)
        return false;
    s_disassemble = (Disassemble_t)(void*)GetProcAddress(m, "D3DDisassemble");
    s_compile = (Compile_t)(void*)GetProcAddress(m, "D3DCompile");
    return s_disassemble && s_compile;
}
#endif

// ---- swizzles ----

struct Swizzle
{
    char c[4] = { 0, 0, 0, 0 };   // 'x' 'y' 'z' 'w' or 0

    static Swizzle XYZW() { Swizzle s; s.c[0] = 'x'; s.c[1] = 'y'; s.c[2] = 'z'; s.c[3] = 'w'; return s; }
    int Count() const { int n = 0; for (char v : c) n += v != 0; return n; }

    void Expand(int count)
    {
        int n = Count();
        if (n >= count)
            return;
        if (n == 0)
            *this = XYZW();
        else
            for (int i = n; i < count; i++)
                c[i] = c[i - 1];
    }
    void Shrink(int count) { for (int i = count; i < 4; i++) c[i] = 0; }
    void Resize(int count)
    {
        if (Count() == 0)
            *this = XYZW();
        int n = Count();
        if (n > count) Shrink(count);
        else if (n < count) Expand(count);
    }

    // The source components a destination write mask selects.
    void Convert(Swizzle dst)
    {
        Expand(4);
        if (dst.Count() == 0)
            dst = XYZW();
        Swizzle out;
        for (int i = 0; i < 4 && dst.c[i]; i++)
        {
            int k = dst.c[i] == 'x' ? 0 : dst.c[i] == 'y' ? 1 : dst.c[i] == 'z' ? 2 : 3;
            out.c[i] = c[k];
        }
        *this = out;
    }

    std::string Str() const
    {
        std::string s;
        for (char v : c)
            if (v) s += v;
        return s.empty() ? s : "." + s;
    }
};

static std::string Trim(const std::string& s)
{
    size_t a = s.find_first_not_of(" \t\r");
    size_t b = s.find_last_not_of(" \t\r");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

static bool StartsWith(const std::string& s, const char* p) { return s.compare(0, strlen(p), p) == 0; }

static std::vector<std::string> Split(const std::string& s, char sep)
{
    std::vector<std::string> out;
    std::string cur;
    int depth = 0;
    for (char ch : s)
    {
        if (ch == '[') depth++;
        if (ch == ']') depth--;
        if (ch == sep && depth == 0) { out.push_back(cur); cur.clear(); }
        else cur += ch;
    }
    out.push_back(cur);
    return out;
}

// ---- arguments ----

struct Argument
{
    bool notOp = false, neg = false, abs = false;
    std::string token;
    Swizzle swizzle;
    std::shared_ptr<Argument> index;

    std::string Str() const
    {
        std::string s;
        if (notOp) s += "!";
        if (neg) s += "-";
        if (abs) s += "abs(";
        s += token;
        if (index) s += "[" + index->Str() + "]";
        s += swizzle.Str();
        if (abs) s += ")";
        return s;
    }

    explicit Argument(std::string a)
    {
        a = Trim(a);
        if (!a.empty() && a[0] == '!') { a = a.substr(1); notOp = true; }
        if (!a.empty() && a[0] == '-') { a = a.substr(1); neg = true; }
        size_t absPos = a.rfind("_abs");
        size_t dot = a.rfind('.');
        size_t idxEnd = a.find(']');
        long ie = idxEnd == std::string::npos ? -1 : (long)idxEnd;
        token = a;
        if (absPos != std::string::npos && (long)absPos > ie)
        {
            abs = true;
            token = a.substr(0, absPos);
        }
        if (dot != std::string::npos && (long)dot > ie)
        {
            std::string sw = a.substr(dot + 1);
            if (abs && absPos > dot)
                sw = a.substr(dot + 1, absPos - dot - 1);
            for (size_t i = 0; i < sw.size() && i < 4; i++)
                swizzle.c[i] = sw[i];
            if (!abs || absPos > dot)
                token = a.substr(0, dot);
        }
        size_t open = token.find('[');
        if (open != std::string::npos)
        {
            size_t close = token.find(']');
            index = std::make_shared<Argument>(token.substr(open + 1, close - open - 1));
            token = token.substr(0, open);
        }
    }
};

enum Cmp { CMP_NONE, CMP_GT, CMP_LT, CMP_GE, CMP_LE, CMP_EQ, CMP_NE };

struct Instruction
{
    std::string op;
    std::vector<Argument> args;
    bool sat = false;
    Cmp cmp = CMP_NONE;
    std::string pred;            // "(p0.x) instr" / "(!p0) instr": the predicate

    explicit Instruction(std::string line)
    {
        line = Trim(line);
        if (!line.empty() && line[0] == '(')
        {
            size_t e = line.find(')');
            pred = Trim(line.substr(1, e - 1));
            line = Trim(line.substr(e + 1));
        }
        size_t sp = line.find(' ');
        std::string opPart = sp == std::string::npos ? line : line.substr(0, sp);
        std::vector<std::string> parts = Split(opPart, '_');
        op = parts[0];
        for (auto& t : parts)
        {
            if (t == "sat") sat = true;
            else if (t == "gt") cmp = CMP_GT;
            else if (t == "lt") cmp = CMP_LT;
            else if (t == "ge") cmp = CMP_GE;
            else if (t == "le") cmp = CMP_LE;
            else if (t == "eq") cmp = CMP_EQ;
            else if (t == "ne") cmp = CMP_NE;
        }
        if (sp != std::string::npos)
            for (auto& a : Split(line.substr(sp + 1), ','))
                args.emplace_back(a);
    }
};

// ---- translation ----

struct Context
{
    bool isPixel = false;
    int major = 3;
    std::map<std::string, std::string> constantMap;   // register -> HLSL expression
    std::set<int> localDefs;                          // def c# (literal constants)
    std::string stageInts;                            // g_IntVS / g_IntPS
    int boolBase = 0;
    UINT depthBase = 0;                               // bit of sampler 0 in g_DepthMask
    std::map<int, char> samplerDims;                  // s# -> '2' 'c' '3'
};

static std::string MapToken(const Context& ctx, const std::string& t)
{
    auto it = ctx.constantMap.find(t);
    if (it != ctx.constantMap.end())
        return it->second;
    if (t.size() > 1 && t[0] == 'c' && isdigit((unsigned char)t[1]))
    {
        int n = atoi(t.c_str() + 1);
        return ctx.localDefs.count(n) ? "C[" + std::to_string(n) + "]" : "g_C[" + std::to_string(n) + "]";
    }
    if (t.size() > 1 && t[0] == 'i' && isdigit((unsigned char)t[1]))
        return ctx.stageInts + "[" + t.substr(1) + "]";
    if (t.size() > 1 && t[0] == 'b' && isdigit((unsigned char)t[1]))
        return "((g_Booleans & (1u << " + std::to_string(ctx.boolBase + atoi(t.c_str() + 1)) + ")) != 0)";
    if (t.size() > 1 && t[0] == 's' && isdigit((unsigned char)t[1]))
        return "tex" + t.substr(1);
    if (t == "vPos")
        return "(svPos - float4(0.5, 0.5, 0.0, 0.0))";
    return t;
}

static void MapArg(const Context& ctx, Argument& a)
{
    a.token = MapToken(ctx, a.token);
    if (a.index)
        MapArg(ctx, *a.index);
}

static std::string CondStr(Cmp cmp, const std::vector<Argument>& a)
{
    const char* ops[] = { "", ">", "<", ">=", "<=", "==", "!=" };
    if (cmp == CMP_NONE || a.size() < 2)
        return a.empty() ? "true" : a[0].Str();
    return a[0].Str() + " " + ops[cmp] + " " + a[1].Str();
}

static int SamplerIndex(const std::string& tok)
{
    return (tok.size() > 3 && tok.compare(0, 3, "tex") == 0) ? atoi(tok.c_str() + 3) : -1;
}

// Texture sample, with the depth-texture fix: D3D9 returns a depth texture's value in all four
// channels (INTZ), Direct3D 11 only in .x.
static std::string Sample(const Context& ctx, const Argument& sampler, const std::string& call, const std::string& shadowCoord = "")
{
    int s = SamplerIndex(sampler.token);
    std::string t = sampler.token;
    std::string v = t + "." + call;
    if (s < 0)
        return v;
    std::string fixed = "DepthFix(" + std::to_string(ctx.depthBase + (UINT)s) + "u, " + v + ")";
    auto it = ctx.samplerDims.find(s);
    bool is2D = it == ctx.samplerDims.end() || it->second == '2';
    if (!ctx.isPixel || !is2D || shadowCoord.empty())
        return fixed;
    // D3D9 drivers compare against D24/D16 depth textures when sampled (hardware shadow maps)
    return "SHADOWED(" + std::to_string(s) + ", " + t + ", (" + shadowCoord + "), " + fixed + ")";
}

static std::string Coord(const Context& ctx, const Argument& sampler, const std::string& coord)
{
    int s = SamplerIndex(sampler.token);
    char dim = '2';
    auto it = ctx.samplerDims.find(s);
    if (it != ctx.samplerDims.end())
        dim = it->second;
    return "(" + coord + ")" + (dim == '2' ? ".xy" : ".xyz");
}

static std::string Emit(const Context& ctx, Instruction& in, std::string& error)
{
    auto& A = in.args;
    std::ostringstream o;
    auto need = [&](size_t n) { if (A.size() < n) { error = "too few arguments for " + in.op; return false; } return true; };
    auto conv = [&](size_t from) { for (size_t i = from; i < A.size(); i++) A[i].swizzle.Convert(A[0].swizzle); };

    const std::string& op = in.op;
    if (op == "nop")
        return "";
    if (op == "abs") { if (!need(2)) return ""; conv(1); o << A[0].Str() << " = abs(" << A[1].Str() << ");"; }
    else if (op == "add") { if (!need(3)) return ""; conv(1); o << A[0].Str() << " = " << A[1].Str() << " + " << A[2].Str() << ";"; }
    else if (op == "sub") { if (!need(3)) return ""; conv(1); o << A[0].Str() << " = " << A[1].Str() << " - " << A[2].Str() << ";"; }
    else if (op == "mul") { if (!need(3)) return ""; conv(1); o << A[0].Str() << " = " << A[1].Str() << " * " << A[2].Str() << ";"; }
    else if (op == "mad") { if (!need(4)) return ""; conv(1); o << A[0].Str() << " = " << A[1].Str() << " * " << A[2].Str() << " + " << A[3].Str() << ";"; }
    else if (op == "max") { if (!need(3)) return ""; conv(1); o << A[0].Str() << " = max(" << A[1].Str() << ", " << A[2].Str() << ");"; }
    else if (op == "min") { if (!need(3)) return ""; conv(1); o << A[0].Str() << " = min(" << A[1].Str() << ", " << A[2].Str() << ");"; }
    else if (op == "mov") { if (!need(2)) return ""; conv(1); o << A[0].Str() << " = " << A[1].Str() << ";"; }
    else if (op == "mova") { if (!need(2)) return ""; conv(1); o << A[0].Str() << " = (int4)round(" << A[1].Str() << ");"; }
    else if (op == "cmp") { if (!need(4)) return ""; conv(1); o << A[0].Str() << " = " << A[1].Str() << " >= 0 ? " << A[2].Str() << " : " << A[3].Str() << ";"; }
    else if (op == "cnd") { if (!need(4)) return ""; conv(1); o << A[0].Str() << " = " << A[1].Str() << " > 0.5 ? " << A[2].Str() << " : " << A[3].Str() << ";"; }
    else if (op == "lrp") { if (!need(4)) return ""; conv(1); o << A[0].Str() << " = lerp(" << A[3].Str() << ", " << A[2].Str() << ", " << A[1].Str() << ");"; }
    else if (op == "sge") { if (!need(3)) return ""; conv(1); o << A[0].Str() << " = " << A[1].Str() << " >= " << A[2].Str() << ";"; }
    else if (op == "slt") { if (!need(3)) return ""; conv(1); o << A[0].Str() << " = " << A[1].Str() << " < " << A[2].Str() << ";"; }
    else if (op == "sgn") { if (!need(2)) return ""; conv(1); o << A[0].Str() << " = sign(" << A[1].Str() << ");"; }
    else if (op == "frc") { if (!need(2)) return ""; conv(1); o << A[0].Str() << " = frac(" << A[1].Str() << ");"; }
    else if (op == "dsx") { if (!need(2)) return ""; conv(1); o << A[0].Str() << " = ddx(" << A[1].Str() << ");"; }
    else if (op == "dsy") { if (!need(2)) return ""; conv(1); o << A[0].Str() << " = ddy(" << A[1].Str() << ");"; }
    else if (op == "dp2add") { if (!need(4)) return ""; A[1].swizzle.Resize(2); A[2].swizzle.Resize(2); A[3].swizzle.Resize(1); o << A[0].Str() << " = dot(" << A[1].Str() << ", " << A[2].Str() << ") + " << A[3].Str() << ";"; }
    else if (op == "dp3") { if (!need(3)) return ""; A[1].swizzle.Resize(3); A[2].swizzle.Resize(3); o << A[0].Str() << " = dot(" << A[1].Str() << ", " << A[2].Str() << ");"; }
    else if (op == "dp4") { if (!need(3)) return ""; A[1].swizzle.Resize(4); A[2].swizzle.Resize(4); o << A[0].Str() << " = dot(" << A[1].Str() << ", " << A[2].Str() << ");"; }
    else if (op == "crs") { if (!need(3)) return ""; A[1].swizzle.Resize(3); A[2].swizzle.Resize(3); o << A[0].Str() << " = cross(" << A[1].Str() << ", " << A[2].Str() << ");"; }
    else if (op == "exp" || op == "expp") { if (!need(2)) return ""; A[1].swizzle.Resize(1); o << A[0].Str() << " = exp2(" << A[1].Str() << ");"; }
    else if (op == "log" || op == "logp") { if (!need(2)) return ""; A[1].swizzle.Resize(1); o << A[0].Str() << " = max(log2(abs(" << A[1].Str() << ")), -FLT_MAX);"; }
    else if (op == "pow") { if (!need(3)) return ""; A[1].swizzle.Resize(1); A[2].swizzle.Resize(1); o << A[0].Str() << " = exp2(max(log2(abs(" << A[1].Str() << ")), -FLT_MAX) * " << A[2].Str() << ");"; }
    else if (op == "rcp") { if (!need(2)) return ""; A[1].swizzle.Resize(1); o << A[0].Str() << " = min(1.0 / " << A[1].Str() << ", FLT_MAX);"; }
    else if (op == "rsq") { if (!need(2)) return ""; A[1].swizzle.Resize(1); o << A[0].Str() << " = min(1.0 / sqrt(abs(" << A[1].Str() << ")), FLT_MAX);"; }
    else if (op == "nrm") { if (!need(2)) return ""; conv(1); o << A[0].Str() << " = " << A[1].Str() << " * min(1.0 / sqrt(dot((" << A[1].Str() << ").xyz, (" << A[1].Str() << ").xyz)), FLT_MAX);"; }
    else if (op == "sincos") { if (!need(2)) return ""; A[1].swizzle.Resize(1); o << A[0].Str() << " = float4(cos(" << A[1].Str() << "), sin(" << A[1].Str() << "), 0, 0)" << (A[0].swizzle.Count() ? A[0].swizzle.Str() : ".xyzw") << ";"; }
    else if (op == "dst") { if (!need(3)) return ""; o << A[0].Str() << " = float4(1, (" << A[1].Str() << ").y * (" << A[2].Str() << ").y, (" << A[1].Str() << ").z, (" << A[2].Str() << ").w);"; }
    else if (op == "lit")
    {
        if (!need(2)) return "";
        std::string s = "(" + A[1].Str() + ")";
        o << A[0].Str() << " = float4(1, max(" << s << ".x, 0), " << s << ".x > 0 ? exp2(" << s << ".w * log2(max(" << s << ".y, 0))) : 0, 1);";
    }
    else if (op == "m4x4" || op == "m4x3" || op == "m3x4" || op == "m3x3" || op == "m3x2")
    {
        if (!need(3)) return "";
        int width = op[1] - '0', rows = op[3] - '0';
        A[1].swizzle.Resize(width);
        std::string base = A[2].token;   // still the raw register (c#), see below
        int reg = atoi(base.c_str() + 1);
        std::string dst = A[0].token;
        const char comp[] = "xyzw";
        for (int r = 0; r < rows; r++)
        {
            Argument m = A[2];
            m.token = MapToken(ctx, base.substr(0, 1) + std::to_string(reg + r));
            m.swizzle = Swizzle();
            m.swizzle.Resize(width);
            o << dst << "." << comp[r] << " = dot(" << A[1].Str() << ", " << m.Str() << "); ";
        }
    }
    else if (op == "texld")
    {
        if (!need(3)) return "";
        Argument full = A[1];
        full.swizzle.Resize(4);
        o << A[0].Str() << " = " << Sample(ctx, A[2], "Sample(" + A[2].token + "_s, " + Coord(ctx, A[2], full.Str()) + ")", full.Str()) << ";";
    }
    else if (op == "texldp")
    {
        if (!need(3)) return "";
        A[1].swizzle.Resize(4);
        std::string c = "(" + A[1].Str() + ")";
        o << A[0].Str() << " = " << Sample(ctx, A[2], "Sample(" + A[2].token + "_s, " + Coord(ctx, A[2], c + " / " + c + ".w") + ")", c + " / " + c + ".w") << ";";
    }
    else if (op == "texldb")
    {
        if (!need(3)) return "";
        A[1].swizzle.Resize(4);
        o << A[0].Str() << " = " << Sample(ctx, A[2], "SampleBias(" + A[2].token + "_s, " + Coord(ctx, A[2], A[1].Str()) + ", (" + A[1].Str() + ").w)") << ";";
    }
    else if (op == "texldl")
    {
        if (!need(3)) return "";
        A[1].swizzle.Resize(4);
        o << A[0].Str() << " = " << Sample(ctx, A[2], "SampleLevel(" + A[2].token + "_s, " + Coord(ctx, A[2], A[1].Str()) + ", (" + A[1].Str() + ").w)", A[1].Str()) << ";";
    }
    else if (op == "texldd")
    {
        if (!need(5)) return "";
        A[1].swizzle.Resize(4);
        A[3].swizzle.Resize(4);
        A[4].swizzle.Resize(4);
        o << A[0].Str() << " = " << Sample(ctx, A[2], "SampleGrad(" + A[2].token + "_s, " + Coord(ctx, A[2], A[1].Str()) + ", " +
            Coord(ctx, A[2], A[3].Str()) + ", " + Coord(ctx, A[2], A[4].Str()) + ")") << ";";
    }
    else if (op == "texkill") { if (!need(1)) return ""; A[0].swizzle.Resize(3); o << "clip(" << A[0].Str() << ");"; }   // tests xyz only
    else if (op == "if") o << "if (" << CondStr(in.cmp, A) << ") {";
    else if (op == "else") o << "} else {";
    else if (op == "endif" || op == "endrep") o << "}";
    else if (op == "rep") { if (!need(1)) return ""; A[0].swizzle.Resize(1); o << "rep(" << A[0].Str() << ") {"; }
    else if (op == "loop")
    {
        if (!need(2)) return "";
        std::string i = A[1].Str();
        o << "{ int aL = (" << i << ").y; for (int iL = 0; iL < (" << i << ").x; ++iL, aL += (" << i << ").z) {";
    }
    else if (op == "endloop") o << "} }";
    else if (op == "break") { if (!A.empty()) o << "if (" << CondStr(in.cmp, A) << ") "; o << "break;"; }
    else if (op == "breakc") o << "if (" << CondStr(in.cmp, A) << ") break;";
    else if (op == "breakp") { if (!need(1)) return ""; A[0].swizzle.Resize(1); o << "if (" << A[0].Str() << ") break;"; }
    else if (op == "setp")
    {
        if (!need(3)) return "";
        const char* ops[] = { "", ">", "<", ">=", "<=", "==", "!=" };
        conv(1);
        o << A[0].Str() << " = " << A[1].Str() << " " << ops[in.cmp] << " " << A[2].Str() << ";";
    }
    else if (op == "ret") o << "";
    else
    {
        error = "unimplemented instruction " + op;
        o << "// unimplemented: " << op;
        return o.str();
    }

    if (in.sat && !A.empty())
        o << " " << A[0].Str() << " = saturate(" << A[0].Str() << ");";
    return o.str();
}

static std::string Header()
{
    return
        "#define _rep(x, y) for (int i##y = 0; i##y < (x); ++i##y)\n"
        "#define rep(x) _rep(x, __LINE__)\n"
        "#define FLT_MAX asfloat(0x7f7fffff)\n"
        "cbuffer cbConstants : register(b0) { float4 g_C[256]; }\n"
        "cbuffer cbShared : register(b1) {\n"
        "\tuint g_Booleans; uint g_AlphaFunc; float g_AlphaRef; uint g_DepthMask;\n"
        "\tfloat4 g_HalfPixel;\n"
        "\tuint g_ShadowMask; uint3 g_Pad;\n"
        "\tint4 g_IntVS[16];\n"
        "\tint4 g_IntPS[16];\n"
        "}\n"
        "#ifdef SHADOW\n"
        "SamplerComparisonState g_ShadowSampler : register(s15);\n"
        "#define SHADOWED(bit, t, c, v) (((g_ShadowMask >> bit) & 1) ? t.SampleCmpLevelZero(g_ShadowSampler, (c).xy, (c).z).xxxx : (v))\n"
        "#else\n"
        "#define SHADOWED(bit, t, c, v) (v)\n"
        "#endif\n"
        "float4 DepthFix(uint bit, float4 v) { return ((g_DepthMask >> bit) & 1) ? v.xxxx : v; }\n\n";
}

// A semantic carried in (part of) a register. SM3 can pack two semantics into one register,
// e.g. "dcl_texcoord o1.xy" + "dcl_texcoord1 o1.zw". Components keep their positions: what a
// vertex shader writes to o1.zw arrives in the pixel shader's TEXCOORD1 .zw, and "dcl_texcoord
// v0.z" reads TEXCOORD0's z.
struct Link { std::string key, reg, mask; };

static const char* const DEFAULT_KEYS[] = { "SV_Position", "TEXCOORD", "TEXCOORD1", "TEXCOORD2", "TEXCOORD3", "TEXCOORD4",
    "TEXCOORD5", "TEXCOORD6", "TEXCOORD7", "TEXCOORD8", "TEXCOORD9", "TEXCOORD10", "TEXCOORD11", "TEXCOORD12", "TEXCOORD13",
    "TEXCOORD14", "TEXCOORD15", "COLOR", "COLOR1" };

static std::string NameFor(const std::string& key)
{
    if (key == "SV_Position") return "svPos";
    if (key == "TEXCOORD") return "texCoord0";
    if (StartsWith(key, "TEXCOORD")) return "texCoord" + key.substr(8);
    if (key == "COLOR") return "color0";
    if (key == "COLOR1") return "color1";
    std::string n = "sem_" + key;
    std::transform(n.begin(), n.end(), n.begin(), ::tolower);
    return n;
}

// The fixed linkage list (same order on both stages), plus any other semantics used.
static std::vector<std::string> LinkageKeys(const std::vector<Link>& links)
{
    std::vector<std::string> keys(std::begin(DEFAULT_KEYS), std::end(DEFAULT_KEYS));
    for (auto& l : links)
        if (std::find(keys.begin(), keys.end(), l.key) == keys.end())
            keys.push_back(l.key);
    return keys;
}


static std::string SemanticKey(std::string usage, int index)
{
    std::transform(usage.begin(), usage.end(), usage.begin(), ::toupper);
    return index ? usage + std::to_string(index) : usage;
}

#ifndef TRANSLATOR_TEST
TranslatedShader TranslateShader(const DWORD* function, size_t size)
{
    if (!TranslatorInit())
    {
        TranslatedShader result;
        result.error = "d3dcompiler_47.dll not available";
        return result;
    }
    ComPtr<ID3DBlob> blob;
    if (FAILED(s_disassemble(function, size, 0x50, nullptr, blob.GetAddressOf())) || !blob)
    {
        TranslatedShader result;
        result.error = "D3DDisassemble failed";
        return result;
    }
    return TranslateDisassembly(std::string((const char*)blob->GetBufferPointer(), blob->GetBufferSize()));
}
#endif

TranslatedShader TranslateDisassembly(const std::string& dis)
{
    TranslatedShader result;
    result.disassembly = dis;

    std::vector<std::string> lines;
    {
        std::istringstream ss(dis);
        std::string l;
        while (std::getline(ss, l))
        {
            l = Trim(l);
            if (!l.empty() && !StartsWith(l, "//") && l[0] != '\0')
                lines.push_back(l);
        }
    }

    Context ctx;
    std::vector<Link> links;     // pixel inputs or vertex outputs
    std::map<int, std::string> defs, defis, defbs;
    std::vector<std::pair<std::string, std::string>> vsInputs;   // semantic key, token
    bool hasVFace = false;

    size_t i = 0;
    for (; i < lines.size(); i++)
    {
        const std::string& line = lines[i];
        if (StartsWith(line, "vs_"))
        {
            ctx.major = line[3] - '0';
        }
        else if (StartsWith(line, "ps_"))
        {
            ctx.isPixel = true;
            ctx.major = line[3] - '0';
        }
        else if (StartsWith(line, "defi"))
        {
            size_t comma = line.find(',');
            defis[atoi(line.c_str() + 6)] = Trim(line.substr(comma + 1));
        }
        else if (StartsWith(line, "defb"))
        {
            size_t comma = line.find(',');
            defbs[atoi(line.c_str() + 6)] = Trim(line.substr(comma + 1));
        }
        else if (StartsWith(line, "def"))
        {
            size_t comma = line.find(',');
            defs[atoi(line.c_str() + 5)] = Trim(line.substr(comma + 1));
        }
        else if (StartsWith(line, "dcl"))
        {
            size_t sp = line.find(' ');
            std::string quals = line.substr(3, sp - 3);
            std::string tok = Trim(line.substr(sp + 1));
            size_t dot = tok.find('.');
            std::string name = dot == std::string::npos ? tok : tok.substr(0, dot);
            std::string mask = dot == std::string::npos ? "" : tok.substr(dot + 1);
            if (mask == "xyzw")
                mask.clear();
            std::string usage;
            for (auto& q : Split(quals, '_'))
                if (!q.empty() && q != "pp" && q != "centroid" && q != "sat")
                    usage = q;

            if (name[0] == 's')
            {
                int s = atoi(name.c_str() + 1);
                ctx.samplerDims[s] = usage == "cube" ? 'c' : usage == "volume" ? '3' : '2';
                result.samplerMask |= 1u << s;
                if (usage == "cube") result.samplerCube |= 1u << s;
                if (usage == "volume") result.samplerVolume |= 1u << s;
                continue;
            }
            if (name == "vPos") continue;
            if (name == "vFace") { hasVFace = true; continue; }

            std::string key;
            if (!usage.empty())
            {
                size_t d = usage.find_first_of("0123456789");
                std::string u = d == std::string::npos ? usage : usage.substr(0, d);
                int idx = d == std::string::npos ? 0 : atoi(usage.c_str() + d);
                key = SemanticKey(u, idx);
            }
            else if (name[0] == 't')
                key = SemanticKey("TEXCOORD", atoi(name.c_str() + 1));
            else if (name[0] == 'v' && ctx.isPixel)
                key = SemanticKey("COLOR", atoi(name.c_str() + 1));
            else
                key = "UNKNOWN";

            if (name[0] == 'o')
            {
                if (key == "POSITION")
                    key = "SV_Position";
                links.push_back({ key, name, mask });
            }
            else if (ctx.isPixel)
                links.push_back({ key, name, mask });
            else
                vsInputs.push_back({ key, name });
        }
        else
            break;
    }

    if (!ctx.isPixel && ctx.major < 3)
    {
        // vs_1_x / vs_2_x write fixed output registers.
        links.push_back({ "SV_Position", "oPos", "" });
        for (int k = 0; k < 8; k++)
            links.push_back({ SemanticKey("TEXCOORD", k), "oT" + std::to_string(k), "" });
        links.push_back({ "COLOR", "oD0", "" });
        links.push_back({ "COLOR1", "oD1", "" });
    }

    std::vector<Instruction> instrs;
    for (; i < lines.size(); i++)
        instrs.emplace_back(lines[i]);


    ctx.stageInts = ctx.isPixel ? "g_IntPS" : "g_IntVS";
    ctx.boolBase = ctx.isPixel ? 16 : 0;
    ctx.depthBase = ctx.isPixel ? 0 : 16;
    for (auto& d : defs)
        ctx.localDefs.insert(d.first);
    for (auto& d : defis)
        ctx.constantMap["i" + std::to_string(d.first)] = "i" + std::to_string(d.first);
    for (auto& d : defbs)
        ctx.constantMap["b" + std::to_string(d.first)] = d.second;

    std::ostringstream o;
    o << Header();

    for (auto& s : ctx.samplerDims)
    {
        const char* type = s.second == 'c' ? "TextureCube" : s.second == '3' ? "Texture3D" : "Texture2D";
        o << type << "<float4> tex" << s.first << " : register(t" << s.first << ");\n";
        o << "SamplerState tex" << s.first << "_s : register(s" << s.first << ");\n";
    }
    o << "\nvoid main(\n";

    std::vector<std::string> params;
    if (ctx.isPixel)
    {
        for (auto& k : LinkageKeys(links))
            params.push_back("\tin float4 " + NameFor(k) + " : " + k);
        if (hasVFace)
            params.push_back("\tin bool isFrontFace : SV_IsFrontFace");
        bool any = false;
        for (int k = 0; k < 4; k++)
            if (dis.find("oC" + std::to_string(k)) != std::string::npos)
            {
                params.push_back("\tout float4 oC" + std::to_string(k) + " : SV_Target" + std::to_string(k));
                any = true;
            }
        if (!any && ctx.major < 2)
            params.push_back("\tout float4 oC0 : SV_Target0");
        if (dis.find("oDepth") != std::string::npos)
            params.push_back("\tout float oDepth : SV_Depth");
    }
    else
    {
        int k = 0;
        for (auto& e : vsInputs)
        {
            TranslatedShader::Input in;
            size_t d = e.first.find_first_of("0123456789");
            in.semantic = d == std::string::npos ? e.first : e.first.substr(0, d);
            in.index = d == std::string::npos ? 0 : (UINT)atoi(e.first.c_str() + d);
            in.name = e.second;
            result.inputs.push_back(in);
            k++;
        }
        for (auto& k : LinkageKeys(links))
            result.outputParams.push_back("\tout float4 " + NameFor(k) + " : " + k);
    }
    if (ctx.isPixel)
    {
        for (size_t k = 0; k < params.size(); k++)
            o << params[k] << (k + 1 < params.size() ? ",\n" : "\n");
        o << ")\n{\n";
    }
    else
        o << "%PARAMS%)\n{\n%INITS%";

    // the registers the semantics live in
    std::set<std::string> regs;
    for (auto& l : links)
        regs.insert(l.reg);
    if (!ctx.isPixel && ctx.major < 3)
    {
        regs.insert("oFog");
        regs.insert("oPts");
    }
    for (auto& r : regs)
        o << "\tfloat4 " << r << " = 0;\n";
    if (ctx.isPixel)
    {
        for (auto& l : links)
            o << "\t" << l.reg << (l.mask.empty() ? "" : "." + l.mask) << " = " << NameFor(l.key) << (l.mask.empty() ? "" : "." + l.mask) << ";\n";
        if (hasVFace)
            o << "\tfloat4 vFace = isFrontFace ? 1.0 : -1.0;\n";
        for (int k = 0; k < 4; k++)
            if (dis.find("oC" + std::to_string(k)) != std::string::npos || (k == 0 && ctx.major < 2))
                o << "\toC" << k << " = 0;\n";
        if (dis.find("oDepth") != std::string::npos)
            o << "\toDepth = 0;\n";
    }
    if (!defs.empty())
    {
        o << "\tfloat4 C[" << (defs.rbegin()->first + 1) << "];\n";
        for (auto& d : defs)
            o << "\tC[" << d.first << "] = float4(" << d.second << ");\n";
    }
    for (auto& d : defis)
        o << "\tint4 i" << d.first << " = int4(" << d.second << ");\n";
    for (int r = 0; r < 32; r++)
        o << "\tfloat4 r" << r << " = 0;\n";
    if (!ctx.isPixel)
        o << "\tint4 a0 = 0;\n";
    o << "\tbool4 p0 = false;\n\n";

    // Subroutines ("label lN" ... "ret") follow the main code; calls to them are inlined.
    size_t mainEnd = instrs.size();
    std::map<std::string, std::pair<size_t, size_t>> labels;
    for (size_t k = 0; k < instrs.size(); k++)
        if (instrs[k].op == "label" && !instrs[k].args.empty())
        {
            if (mainEnd == instrs.size())
                mainEnd = k;
            size_t e = k + 1;
            while (e < instrs.size() && instrs[e].op != "ret" && instrs[e].op != "label")
                e++;
            labels[Trim(instrs[k].args[0].token)] = { k + 1, e };
            k = e;
        }

    std::string firstError;
    int indent = 1;
    auto line = [&](const std::string& text) {
        bool closes = !text.empty() && text[0] == '}';
        if (closes)
            indent--;
        for (int k = 0; k < std::max(indent, 0); k++)
            o << "\t";
        o << text << "\n";
        indent += (int)std::count(text.begin(), text.end(), '{') - (int)std::count(text.begin(), text.end(), '}') + (closes ? 1 : 0);
    };

    std::function<void(size_t, size_t, int)> emitRange = [&](size_t begin, size_t end, int depth) {
        for (size_t k = begin; k < end; k++)
        {
            Instruction in = instrs[k];
            if (in.op == "call" || in.op == "callnz")
            {
                auto it = in.args.empty() ? labels.end() : labels.find(Trim(in.args[0].token));
                if (it == labels.end() || depth > 8)
                {
                    if (firstError.empty())
                        firstError = "missing subroutine";
                    continue;
                }
                if (in.op == "callnz" && in.args.size() > 1)
                {
                    Argument c = in.args[1];
                    MapArg(ctx, c);
                    c.swizzle.Resize(c.token[0] == 'p' ? 1 : 0);
                    line("if (" + c.Str() + ") {");
                }
                else
                    line("{");
                emitRange(it->second.first, it->second.second, depth + 1);
                line("}");
                continue;
            }
            if (in.op == "ret" || in.op == "label")
                continue;

            // matrix ops keep their raw constant register (they need the following ones too)
            bool matrix = in.op.size() == 4 && in.op[0] == 'm' && in.op[2] == 'x';
            for (size_t a = 0; a < in.args.size(); a++)
                if (!(matrix && a == 2))
                    MapArg(ctx, in.args[a]);

            std::string err, text;
            if (!in.pred.empty() && !in.args.empty())
            {
                // run the instruction into a copy, then keep the components the predicate allows
                Argument dst = in.args[0];
                Swizzle mask = dst.swizzle.Count() ? dst.swizzle : Swizzle::XYZW();
                Argument pred(in.pred);
                pred.swizzle.Convert(mask);
                std::string reg = dst.index ? dst.token + "[" + dst.index->Str() + "]" : dst.token;
                in.args[0].token = "predTmp";
                in.args[0].index.reset();
                std::string m = mask.Str();
                text = "{ float4 predTmp = " + reg + "; " + Emit(ctx, in, err) + " " + reg + m + " = (" + pred.Str() + ") ? predTmp" + m + " : " + reg + m + "; }";
            }
            else
                text = Emit(ctx, in, err);
            if (!err.empty() && firstError.empty())
                firstError = err;
            // c5[a0.x] -> g_C[5][a0.x] -> g_C[5 + a0.x]
            size_t pos;
            while ((pos = text.find("][")) != std::string::npos)
                text.replace(pos, 2, " + ");
            if (!text.empty())
                line(text);
        }
    };
    emitRange(0, mainEnd, 0);

    if (ctx.isPixel)
    {
        if (ctx.major < 2 && dis.find("oC0") == std::string::npos)
            o << "\toC0 = r0;\n";
        if (dis.find("oC0") != std::string::npos || ctx.major < 2)
        {
            o << "\tif (g_AlphaFunc != 0) {\n"
                 "\t\tfloat a = oC0.w; bool alphaPass = true;\n"
                 "\t\tswitch (g_AlphaFunc) {\n"
                 "\t\tcase 1: alphaPass = false; break;\n"
                 "\t\tcase 2: alphaPass = a < g_AlphaRef; break;\n"
                 "\t\tcase 3: alphaPass = abs(a - g_AlphaRef) < 0.5 / 255.0; break;\n"
                 "\t\tcase 4: alphaPass = a <= g_AlphaRef + 0.5 / 255.0; break;\n"
                 "\t\tcase 5: alphaPass = a > g_AlphaRef; break;\n"
                 "\t\tcase 6: alphaPass = abs(a - g_AlphaRef) >= 0.5 / 255.0; break;\n"
                 "\t\tcase 7: alphaPass = a >= g_AlphaRef - 0.5 / 255.0; break;\n"
                 "\t\t}\n"
                 "\t\tif (!alphaPass) discard;\n"
                 "\t}\n";
        }
    }
    else
    {
        for (auto& k : LinkageKeys(links))
            o << "\t" << NameFor(k) << " = 0;\n";
        for (auto& l : links)
            o << "\t" << NameFor(l.key) << (l.mask.empty() ? "" : "." + l.mask) << " = " << l.reg << (l.mask.empty() ? "" : "." + l.mask) << ";\n";
        o << "\tsvPos.xy += g_HalfPixel.xy * svPos.w;\n";
    }
    o << "}\n";

    result.isPixel = ctx.isPixel;
    // how many float constants the shader reads (relative addressing can reach any of them)
    {
        std::string body = o.str();
        size_t pos = 0;
        while ((pos = body.find("g_C[", pos)) != std::string::npos)
        {
            pos += 4;
            if (!isdigit((unsigned char)body[pos]))
                continue;
            UINT n = (UINT)atoi(body.c_str() + pos);
            while (isdigit((unsigned char)body[pos]))
                pos++;
            result.constCount = body[pos] == ']' ? std::max(result.constCount, std::min(n + 1, 256u)) : 256u;
        }
    }
    result.hlsl = o.str();
    result.error = firstError;
    result.ok = firstError.empty();
    return result;
}

#ifndef TRANSLATOR_TEST
bool CompileHlsl(const std::string& hlsl, bool pixel, std::vector<BYTE>& out, std::string& error)
{
    if (!TranslatorInit())
    {
        error = "d3dcompiler_47.dll not available";
        return false;
    }
    ComPtr<ID3DBlob> code, errors;
    HRESULT hr = s_compile(hlsl.data(), hlsl.size(), "translated", nullptr, nullptr, "main",
        pixel ? "ps_5_0" : "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.GetAddressOf(), errors.GetAddressOf());
    if (FAILED(hr) || !code)
    {
        error = errors ? std::string((const char*)errors->GetBufferPointer(), errors->GetBufferSize()) : "D3DCompile failed";
        return false;
    }
    out.assign((const BYTE*)code->GetBufferPointer(), (const BYTE*)code->GetBufferPointer() + code->GetBufferSize());
    return true;
}
#endif

std::string MakeVertexVariant(const TranslatedShader& vs, const std::vector<char>& inputTypes)
{
    std::string params, inits;
    std::vector<std::string> list;
    for (size_t k = 0; k < vs.inputs.size(); k++)
    {
        const auto& in = vs.inputs[k];
        char t = k < inputTypes.size() ? inputTypes[k] : 0;
        std::string sem = in.index ? in.semantic + std::to_string(in.index) : in.semantic;
        if (t == 0)
        {
            // D3D9 reads a missing element as (0, 0, 0, 1)
            inits += "\tfloat4 " + in.name + " = float4(0, 0, 0, 1);\n";
            continue;
        }
        const char* type = t == 'u' ? "uint4" : t == 'i' ? "int4" : "float4";
        list.push_back(std::string("\tin ") + type + " " + in.name + "_raw : " + sem);
        inits += "\tfloat4 " + in.name + " = float4(" + in.name + "_raw);\n";
    }
    for (auto& o : vs.outputParams)
        list.push_back(o);
    for (size_t k = 0; k < list.size(); k++)
        params += list[k] + (k + 1 < list.size() ? ",\n" : "\n");
    std::string h = vs.hlsl;
    size_t p = h.find("%PARAMS%");
    if (p != std::string::npos) h.replace(p, 8, params);
    p = h.find("%INITS%");
    if (p != std::string::npos) h.replace(p, 7, inits);
    return h;
}
