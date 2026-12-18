#pragma once
#include <windows.h>
#include <d3d9.h>

// Address of an export in the real System32 d3d9.dll (loaded on first use).
FARPROC RealD3D9(const char* name);

// Called by our Direct3DCreate9 export: creates a D3D9Ex object and hooks it
// so the game's device is created as D3D9Ex (needed for sharing frames with D3D11).
IDirect3D9* CreateHookedD3D9(UINT sdkVersion);
