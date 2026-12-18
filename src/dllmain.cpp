// d3d9.dll proxy entry points. Everything except Direct3DCreate9 is forwarded
// to the real System32 d3d9.dll (d3dx9_38.dll imports the D3DPERF_* functions).
#include <windows.h>
#include <d3d9.h>

#include "config.h"
#include "d3d9_hooks.h"
#include "log.h"
#include "lua_bridge.h"
#include "xinput_hook.h"

static INIT_ONCE g_realOnce = INIT_ONCE_STATIC_INIT;
static HMODULE g_real = nullptr;

static BOOL CALLBACK LoadReal(PINIT_ONCE, PVOID, PVOID*)
{
    wchar_t path[MAX_PATH];
    GetSystemDirectoryW(path, MAX_PATH); // SysWOW64 for this 32-bit process
    wcscat_s(path, L"\\d3d9.dll");
    g_real = LoadLibraryW(path);
    if (!g_real) Log("FATAL: could not load real d3d9.dll (error %lu)", GetLastError());
    return TRUE;
}

FARPROC RealD3D9(const char* name)
{
    InitOnceExecuteOnce(&g_realOnce, LoadReal, nullptr, nullptr);
    return g_real ? GetProcAddress(g_real, name) : nullptr;
}

template <class Fn>
static Fn Real(const char* name)
{
    return reinterpret_cast<Fn>(RealD3D9(name));
}

IDirect3D9* WINAPI Direct3DCreate9(UINT SDKVersion)
{
    EnsureConfigLoaded();
    if (!g_config.enabled) {
        auto fn = Real<decltype(&Direct3DCreate9)>("Direct3DCreate9");
        return fn ? fn(SDKVersion) : nullptr;
    }
    InstallXInputHook(true); // re-check: in case the IAT was rewritten after DllMain
    InstallLuaBridge();
    return CreateHookedD3D9(SDKVersion);
}

HRESULT WINAPI Direct3DCreate9Ex(UINT SDKVersion, IDirect3D9Ex** out)
{
    auto fn = Real<decltype(&Direct3DCreate9Ex)>("Direct3DCreate9Ex");
    return fn ? fn(SDKVersion, out) : E_FAIL;
}

int WINAPI D3DPERF_BeginEvent(D3DCOLOR col, LPCWSTR name)
{
    auto fn = Real<decltype(&D3DPERF_BeginEvent)>("D3DPERF_BeginEvent");
    return fn ? fn(col, name) : 0;
}

int WINAPI D3DPERF_EndEvent()
{
    auto fn = Real<decltype(&D3DPERF_EndEvent)>("D3DPERF_EndEvent");
    return fn ? fn() : 0;
}

DWORD WINAPI D3DPERF_GetStatus()
{
    auto fn = Real<decltype(&D3DPERF_GetStatus)>("D3DPERF_GetStatus");
    return fn ? fn() : 0;
}

BOOL WINAPI D3DPERF_QueryRepeatFrame()
{
    auto fn = Real<decltype(&D3DPERF_QueryRepeatFrame)>("D3DPERF_QueryRepeatFrame");
    return fn ? fn() : FALSE;
}

void WINAPI D3DPERF_SetMarker(D3DCOLOR col, LPCWSTR name)
{
    if (auto fn = Real<decltype(&D3DPERF_SetMarker)>("D3DPERF_SetMarker")) fn(col, name);
}

void WINAPI D3DPERF_SetOptions(DWORD options)
{
    if (auto fn = Real<decltype(&D3DPERF_SetOptions)>("D3DPERF_SetOptions")) fn(options);
}

void WINAPI D3DPERF_SetRegion(D3DCOLOR col, LPCWSTR name)
{
    if (auto fn = Real<decltype(&D3DPERF_SetRegion)>("D3DPERF_SetRegion")) fn(col, name);
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        // Hook XInput before the game's own init runs, so the virtual pad is
        // already "connected" when the engine enumerates controllers.
        InstallXInputHook(false);
    }
    return TRUE;
}
