// Mod entry point: replaces the game's Direct3DCreate9 import.
#include "device.h"
#include <cstdarg>

std::wstring g_modDirectory;
static std::mutex s_logMutex;
static FILE* s_log;

void Log(const char* fmt, ...)
{
    std::lock_guard<std::mutex> lock(s_logMutex);
    char buf[2048];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    OutputDebugStringA("[SASRT D3D11] ");
    OutputDebugStringA(buf);
    OutputDebugStringA("\n");
    if (!s_log && !g_modDirectory.empty())
        s_log = _wfopen((g_modDirectory + L"\\D3D11.log").c_str(), L"w");
    if (s_log)
    {
        SYSTEMTIME t;
        GetLocalTime(&t);
        fprintf(s_log, "[%02d:%02d:%02d.%03d] %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, buf);
        fflush(s_log);
    }
}

// Passed in by Sumo Engine Mod Loader to Init.
struct SumoModInfo
{
    int Size;
    int Version;
    const wchar_t* ModDirectory;
    const wchar_t* GameDirectory;
    const wchar_t* ModsDbPath;
};

typedef IDirect3D9* (WINAPI* Direct3DCreate9_t)(UINT);
static Direct3DCreate9_t s_realCreate;

static IDirect3D9* WINAPI HookDirect3DCreate9(UINT sdk)
{
    IDirect3D9* real = s_realCreate(sdk);
    if (!real)
        return nullptr;
    Log("Direct3DCreate9(%u)", sdk);
    return new Direct3D9(real);
}

// Import address table slot of Direct3DCreate9 in the Steam executable.
static void** const IAT_DIRECT3DCREATE9 = (void**)0x009BB3F8;
// The game's device pointer.
static IDirect3DDevice9** const GAME_DEVICE = (IDirect3DDevice9**)0x00E99054;

static bool InModule(void* p)
{
    HMODULE mod = nullptr;
    return p && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)p, &mod);
}

// The import slot holds the real Direct3DCreate9, or Sumo Engine Mod Loader's hook (1.2.0+),
// which loads mod DLLs before the game's first call; either way our hook chains to it.
static bool PatchImport()
{
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery(IAT_DIRECT3DCREATE9, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT)
        return false;
    void* current = *IAT_DIRECT3DCREATE9;
    if (current == (void*)HookDirect3DCreate9)
        return true;
    if (!InModule(current))
    {
        Log("The Direct3DCreate9 import isn't where it was expected (found %p); is this the Steam version of the game?", current);
        return false;
    }
    s_realCreate = (Direct3DCreate9_t)current;
    DWORD old;
    VirtualProtect(IAT_DIRECT3DCREATE9, sizeof(void*), PAGE_READWRITE, &old);
    *IAT_DIRECT3DCREATE9 = (void*)HookDirect3DCreate9;
    VirtualProtect(IAT_DIRECT3DCREATE9, sizeof(void*), old, &old);
    return true;
}

extern "C" __declspec(dllexport) void Init(SumoModInfo* info)
{
    if (info && info->ModDirectory)
        g_modDirectory = info->ModDirectory;
    Log("SASRT Direct3D 11 - based on Skyth's Direct3D 11 mod for Sonic Generations");
    if (*GAME_DEVICE)
    {
        Log("The game's Direct3D 9 device already exists; the mod was loaded too late");
        return;
    }
    if (PatchImport())
        Log("Direct3DCreate9 hooked");
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(instance);
        wchar_t path[MAX_PATH];
        if (GetModuleFileNameW(instance, path, MAX_PATH))
        {
            std::wstring p = path;
            size_t slash = p.find_last_of(L"\\/");
            if (slash != std::wstring::npos)
                g_modDirectory = p.substr(0, slash);
        }
    }
    return TRUE;
}
