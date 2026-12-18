/* Vtable slot numbers computed from the SDK's C interface definitions,
   so they can't drift from d3d9.h. */
#define CINTERFACE
#include <windows.h>
#include <d3d9.h>
#include <stddef.h>

#define SLOT(iface, method) ((int)(offsetof(iface##Vtbl, method) / sizeof(void*)))

const int kSlot_D3D9_CreateDevice = SLOT(IDirect3D9Ex, CreateDevice);
const int kSlot_D3D9_GetAdapterModeCount = SLOT(IDirect3D9Ex, GetAdapterModeCount);
const int kSlot_D3D9_EnumAdapterModes = SLOT(IDirect3D9Ex, EnumAdapterModes);

const int kSlot_Dev_Reset = SLOT(IDirect3DDevice9Ex, Reset);
const int kSlot_Dev_Present = SLOT(IDirect3DDevice9Ex, Present);
const int kSlot_Dev_CreateTexture = SLOT(IDirect3DDevice9Ex, CreateTexture);
const int kSlot_Dev_CreateVolumeTexture = SLOT(IDirect3DDevice9Ex, CreateVolumeTexture);
const int kSlot_Dev_CreateCubeTexture = SLOT(IDirect3DDevice9Ex, CreateCubeTexture);
const int kSlot_Dev_CreateVertexBuffer = SLOT(IDirect3DDevice9Ex, CreateVertexBuffer);
const int kSlot_Dev_CreateIndexBuffer = SLOT(IDirect3DDevice9Ex, CreateIndexBuffer);
const int kSlot_Dev_PresentEx = SLOT(IDirect3DDevice9Ex, PresentEx);
const int kSlot_Dev_ResetEx = SLOT(IDirect3DDevice9Ex, ResetEx);

/* frame trace / HUD capture */
const int kSlot_Dev_SetRenderTarget = SLOT(IDirect3DDevice9Ex, SetRenderTarget);
const int kSlot_Dev_SetDepthStencilSurface = SLOT(IDirect3DDevice9Ex, SetDepthStencilSurface);
const int kSlot_Dev_SetViewport = SLOT(IDirect3DDevice9Ex, SetViewport);
const int kSlot_Dev_Clear = SLOT(IDirect3DDevice9Ex, Clear);
const int kSlot_Dev_StretchRect = SLOT(IDirect3DDevice9Ex, StretchRect);
const int kSlot_Dev_DrawPrimitive = SLOT(IDirect3DDevice9Ex, DrawPrimitive);
const int kSlot_Dev_DrawIndexedPrimitive = SLOT(IDirect3DDevice9Ex, DrawIndexedPrimitive);
const int kSlot_Dev_DrawPrimitiveUP = SLOT(IDirect3DDevice9Ex, DrawPrimitiveUP);
const int kSlot_Dev_DrawIndexedPrimitiveUP = SLOT(IDirect3DDevice9Ex, DrawIndexedPrimitiveUP);
const int kSlot_Dev_SetVertexShader = SLOT(IDirect3DDevice9Ex, SetVertexShader);
const int kSlot_Dev_SetPixelShader = SLOT(IDirect3DDevice9Ex, SetPixelShader);
const int kSlot_Dev_SetRenderState = SLOT(IDirect3DDevice9Ex, SetRenderState);
const int kSlot_Dev_SetTexture = SLOT(IDirect3DDevice9Ex, SetTexture);
const int kSlot_Dev_BeginScene = SLOT(IDirect3DDevice9Ex, BeginScene);
const int kSlot_Dev_EndScene = SLOT(IDirect3DDevice9Ex, EndScene);
