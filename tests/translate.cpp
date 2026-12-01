// Prints the HLSL for a D3D9 disassembly file: tests/translate <file.asm>
#include "../src/translator.h"
#include <fstream>
#include <iostream>
#include <sstream>
int main(int argc, char** argv)
{
    for (int i = 1; i < argc; i++)
    {
        std::ifstream f(argv[i]);
        std::stringstream ss;
        ss << f.rdbuf();
        TranslatedShader t = TranslateDisassembly(ss.str());
        std::string h = t.hlsl;
        if (!t.isPixel)
            h = MakeVertexVariant(t, std::vector<char>(t.inputs.size(), 'f'));
        std::cout << "==== " << argv[i] << (t.ok ? " ok" : " FAILED: " + t.error) << "\n" << h << "\n";
    }
}
