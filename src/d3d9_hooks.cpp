// Upgrades the game's D3D9 device to D3D9Ex and copies every finished frame
// into shared render targets that the OpenXR thread opens through D3D11.
//
// Interception is done by patching the (process-wide) vtables of the real
// IDirect3D9Ex / IDirect3DDevice9Ex objects instead of wrapping all 119 methods.
#include "d3d9_hooks.h"

#include "config.h"
#include "frame_share.h"
#include "render_hooks.h"
#include "vtable_patch.h"
#include "head_pose.h"
#include "log.h"
#include "vr_runtime.h"

#include <iterator>
#include <string>

extern "C" {
extern const int kSlot_D3D9_CreateDevice;
extern const int kSlot_D3D9_GetAdapterModeCount;
extern const int kSlot_D3D9_EnumAdapterModes;
extern const int kSlot_Dev_Reset;
extern const int kSlot_Dev_Present;
extern const int kSlot_Dev_CreateTexture;
extern const int kSlot_Dev_CreateVolumeTexture;
extern const int kSlot_Dev_CreateCubeTexture;
extern const int kSlot_Dev_CreateVertexBuffer;
extern const int kSlot_Dev_CreateIndexBuffer;
extern const int kSlot_Dev_PresentEx;
extern const int kSlot_Dev_ResetEx;
}

namespace {

// ---- originals ------------------------------------------------------------

using CreateDevice_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3D9Ex*, UINT, D3DDEVTYPE, HWND, DWORD,
                                                   D3DPRESENT_PARAMETERS*, IDirect3DDevice9**);
using Reset_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, D3DPRESENT_PARAMETERS*);
using Present_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, const RECT*, const RECT*, HWND, const RGNDATA*);
using PresentEx_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, const RECT*, const RECT*, HWND,
                                                const RGNDATA*, DWORD);
using ResetEx_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, D3DPRESENT_PARAMETERS*, D3DDISPLAYMODEEX*);
using CreateTexture_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, UINT, UINT, UINT, DWORD, D3DFORMAT,
                                                    D3DPOOL, IDirect3DTexture9**, HANDLE*);
using CreateVolumeTexture_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, UINT, UINT, UINT, UINT, DWORD,
                                                          D3DFORMAT, D3DPOOL, IDirect3DVolumeTexture9**, HANDLE*);
using CreateCubeTexture_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, UINT, UINT, DWORD, D3DFORMAT,
                                                        D3DPOOL, IDirect3DCubeTexture9**, HANDLE*);
using CreateVertexBuffer_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, UINT, DWORD, DWORD, D3DPOOL,
                                                         IDirect3DVertexBuffer9**, HANDLE*);
using CreateIndexBuffer_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, UINT, DWORD, D3DFORMAT, D3DPOOL,
                                                        IDirect3DIndexBuffer9**, HANDLE*);

using GetAdapterModeCount_t = UINT(STDMETHODCALLTYPE*)(IDirect3D9Ex*, UINT, D3DFORMAT);
using EnumAdapterModes_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3D9Ex*, UINT, D3DFORMAT, UINT, D3DDISPLAYMODE*);

CreateDevice_t o_CreateDevice;
GetAdapterModeCount_t o_GetAdapterModeCount;
EnumAdapterModes_t o_EnumAdapterModes;
Reset_t o_Reset;
Present_t o_Present;
PresentEx_t o_PresentEx;
ResetEx_t o_ResetEx;
CreateTexture_t o_CreateTexture;
CreateVolumeTexture_t o_CreateVolumeTexture;
CreateCubeTexture_t o_CreateCubeTexture;
CreateVertexBuffer_t o_CreateVertexBuffer;
CreateIndexBuffer_t o_CreateIndexBuffer;

// ---- frame capture ----------------------------------------------------------

struct Capture {
    IDirect3DDevice9Ex* device = nullptr; // the game's device (not AddRef'd)
    IDirect3DTexture9* tex[FrameShare::kCount] = {};
    IDirect3DSurface9* surf[FrameShare::kCount] = {};
    IDirect3DTexture9* hudTex[FrameShare::kCount] = {}; // the HUD of each frame (stereo only)
    IDirect3DSurface9* hudSurf[FrameShare::kCount] = {};
    IDirect3DQuery9* query = nullptr;
    bool f11Down = false;
    UINT width = 0, height = 0;
    bool failed = false;
    uint64_t frames = 0;
} g_cap;

void ReleaseCaptureTargets()
{
    for (int i = 0; i < FrameShare::kCount; ++i) {
        if (g_cap.surf[i]) g_cap.surf[i]->Release();
        if (g_cap.tex[i]) g_cap.tex[i]->Release();
        if (g_cap.hudSurf[i]) g_cap.hudSurf[i]->Release();
        if (g_cap.hudTex[i]) g_cap.hudTex[i]->Release();
        g_cap.surf[i] = nullptr;
        g_cap.tex[i] = nullptr;
        g_cap.hudSurf[i] = nullptr;
        g_cap.hudTex[i] = nullptr;
    }
    g_cap.width = g_cap.height = 0;
}

bool CreateCaptureTargets(UINT width, UINT height)
{
    ReleaseCaptureTargets();
    HANDLE handles[FrameShare::kCount] = {};
    HANDLE hudHandles[FrameShare::kCount] = {};
    for (int i = 0; i < FrameShare::kCount; ++i) {
        HRESULT hr = g_cap.device->CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8,
                                                 D3DPOOL_DEFAULT, &g_cap.tex[i], &handles[i]);
        if (FAILED(hr) || !handles[i]) {
            Log("capture: shared texture %d (%ux%u) failed hr=0x%08lX", i, width, height, hr);
            ReleaseCaptureTargets();
            return false;
        }
        g_cap.tex[i]->GetSurfaceLevel(0, &g_cap.surf[i]);
        if (g_config.hudPanel) {
            hr = g_cap.device->CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8,
                                             D3DPOOL_DEFAULT, &g_cap.hudTex[i], &hudHandles[i]);
            if (FAILED(hr) || !hudHandles[i]) {
                Log("capture: shared HUD texture %d failed hr=0x%08lX - no HUD panel", i, hr);
                for (int j = 0; j <= i; ++j) {
                    if (g_cap.hudSurf[j]) g_cap.hudSurf[j]->Release();
                    if (g_cap.hudTex[j]) g_cap.hudTex[j]->Release();
                    g_cap.hudSurf[j] = nullptr;
                    g_cap.hudTex[j] = nullptr;
                    hudHandles[j] = nullptr;
                }
                g_config.hudPanel = false;
            } else {
                g_cap.hudTex[i]->GetSurfaceLevel(0, &g_cap.hudSurf[i]);
            }
        }
    }
    if (!g_cap.query && FAILED(g_cap.device->CreateQuery(D3DQUERYTYPE_EVENT, &g_cap.query))) {
        Log("capture: event query unsupported");
        ReleaseCaptureTargets();
        return false;
    }
    g_cap.width = width;
    g_cap.height = height;
    {
        std::lock_guard<std::mutex> lock(g_frames.mtx);
        for (int i = 0; i < FrameShare::kCount; ++i) {
            g_frames.handles[i] = handles[i];
            g_frames.hudHandles[i] = hudHandles[i];
        }
        g_frames.width = width;
        g_frames.height = height;
        g_frames.latest = -1;
        ++g_frames.generation;
    }
    Log("capture: shared targets %ux%u created", width, height);
    return true;
}

unsigned UsedVirtualMB();

// Saves a render target (A8R8G8B8) as a 32-bit BMP next to the game (F11).
static void SaveSurface(IDirect3DDevice9Ex* dev, IDirect3DSurface9* src, const char* name)
{
    D3DSURFACE_DESC d;
    src->GetDesc(&d);
    IDirect3DSurface9* sys = nullptr;
    if (FAILED(dev->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &sys, nullptr))) {
        Log("screenshot: no system memory surface");
        return;
    }
    D3DLOCKED_RECT lr;
    if (SUCCEEDED(dev->GetRenderTargetData(src, sys)) && SUCCEEDED(sys->LockRect(&lr, nullptr, D3DLOCK_READONLY))) {
        if (FILE* f = fopen(name, "wb")) {
            const DWORD row = d.Width * 4, size = row * d.Height;
            BITMAPFILEHEADER fh = {};
            BITMAPINFOHEADER ih = {};
            fh.bfType = 0x4D42;
            fh.bfOffBits = sizeof(fh) + sizeof(ih);
            fh.bfSize = fh.bfOffBits + size;
            ih.biSize = sizeof(ih);
            ih.biWidth = static_cast<LONG>(d.Width);
            ih.biHeight = -static_cast<LONG>(d.Height); // top-down
            ih.biPlanes = 1;
            ih.biBitCount = 32;
            ih.biCompression = BI_RGB;
            fwrite(&fh, sizeof(fh), 1, f);
            fwrite(&ih, sizeof(ih), 1, f);
            for (UINT y = 0; y < d.Height; ++y) fwrite(static_cast<BYTE*>(lr.pBits) + y * lr.Pitch, row, 1, f);
            fclose(f);
            Log("screenshot: %s (%ux%u)", name, d.Width, d.Height);
        }
        sys->UnlockRect();
    } else {
        Log("screenshot: read back failed");
    }
    sys->Release();
}

// Returns whether the frame was rendered in stereo.
bool CaptureFrame(IDirect3DDevice9Ex* dev)
{
    if (dev != g_cap.device || g_cap.failed) return false;

    // address space use once a minute (2 GB limit, see UsedVirtualMB)
    static ULONGLONG nextMemLog = 0;
    ULONGLONG now = GetTickCount64();
    if (now >= nextMemLog) {
        nextMemLog = now + 60000;
        Log("address space used %u MB", UsedVirtualMB());
    }

    IDirect3DSurface9* backbuffer = nullptr;
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &backbuffer))) return false;

    D3DSURFACE_DESC desc;
    backbuffer->GetDesc(&desc);
    if (desc.Width != g_cap.width || desc.Height != g_cap.height) {
        if (!CreateCaptureTargets(desc.Width, desc.Height)) {
            g_cap.failed = true;
            backbuffer->Release();
            return false;
        }
    }

    int index = FrameShare_BeginWrite();
    HRESULT hr = dev->StretchRect(backbuffer, nullptr, g_cap.surf[index], nullptr, D3DTEXF_NONE);
    backbuffer->Release();
    if (FAILED(hr)) {
        Log("capture: StretchRect failed hr=0x%08lX (backbuffer fmt %d, ms %d) - capture disabled", hr,
            desc.Format, desc.MultiSampleType);
        g_cap.failed = true;
        return false;
    }
    // the HUD, when it was drawn into a target of its own this frame
    bool hud = false;
    IDirect3DSurface9* hudSrc = RenderHooks_HudSurface();
    if (hudSrc && g_cap.hudSurf[index]) {
        hud = SUCCEEDED(dev->StretchRect(hudSrc, nullptr, g_cap.hudSurf[index], nullptr, D3DTEXF_NONE));
    }

    static int shots = 0;
    if ((GetAsyncKeyState(VK_F11) & 0x8000) && !(g_cap.f11Down) && shots < 20) {
        char name[64];
        snprintf(name, sizeof(name), "bcrvr_shot%d_eyes.bmp", shots);
        SaveSurface(dev, g_cap.surf[index], name);
        if (hud) {
            snprintf(name, sizeof(name), "bcrvr_shot%d_hud.bmp", shots);
            SaveSurface(dev, g_cap.hudSurf[index], name);
        }
        ++shots;
    }
    g_cap.f11Down = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;

    // D3D9Ex has no cross-API sync primitive, so wait until the GPU finished
    // the copy before letting the D3D11 side read it.
    g_cap.query->Issue(D3DISSUE_END);
    while ((hr = g_cap.query->GetData(nullptr, 0, D3DGETDATA_FLUSH)) == S_FALSE) SwitchToThread();
    if (FAILED(hr)) return false;

    RenderPose pose = RenderPose_TakeForPresent();
    FrameShare_Publish(index, pose, hud);
    if (g_cap.frames++ == 0) Log("capture: first frame published (%ux%u, fmt %d)", desc.Width, desc.Height, desc.Format);
    return pose.valid;
}

// ---- present / reset ---------------------------------------------------------

void AdjustPresentParams(D3DPRESENT_PARAMETERS* pp)
{
    if (g_config.forceWindowed && pp && !pp->Windowed) {
        pp->Windowed = TRUE;
        pp->FullScreen_RefreshRateInHz = 0;
    }
}

HRESULT STDMETHODCALLTYPE Hook_Present(IDirect3DDevice9Ex* dev, const RECT* src, const RECT* dst, HWND wnd,
                                       const RGNDATA* dirty)
{
    RenderHooks_EndFrame();
    RenderHooks_NextFrame(dev, CaptureFrame(dev));
    return o_Present(dev, src, dst, wnd, dirty);
}

HRESULT STDMETHODCALLTYPE Hook_PresentEx(IDirect3DDevice9Ex* dev, const RECT* src, const RECT* dst, HWND wnd,
                                         const RGNDATA* dirty, DWORD flags)
{
    RenderHooks_EndFrame();
    RenderHooks_NextFrame(dev, CaptureFrame(dev));
    return o_PresentEx(dev, src, dst, wnd, dirty, flags);
}

HRESULT STDMETHODCALLTYPE Hook_Reset(IDirect3DDevice9Ex* dev, D3DPRESENT_PARAMETERS* pp)
{
    AdjustPresentParams(pp);
    HRESULT hr = o_Reset(dev, pp);
    Log("Reset(%ux%u windowed=%d) hr=0x%08lX, address space used %u MB", pp ? pp->BackBufferWidth : 0,
        pp ? pp->BackBufferHeight : 0, pp ? pp->Windowed : -1, hr, UsedVirtualMB());
    return hr; // capture targets are re-created lazily if the backbuffer size changed
}

HRESULT STDMETHODCALLTYPE Hook_ResetEx(IDirect3DDevice9Ex* dev, D3DPRESENT_PARAMETERS* pp, D3DDISPLAYMODEEX* mode)
{
    AdjustPresentParams(pp);
    if (pp && pp->Windowed) mode = nullptr;
    return o_ResetEx(dev, pp, mode);
}

// ---- D3DPOOL_MANAGED emulation -------------------------------------------------
// D3D9Ex rejects MANAGED resources. Ex devices never lose DEFAULT resources, so
// DEFAULT works; textures get DYNAMIC so the game can still Lock() them.

LONG g_poolFallbacks = 0;

// Address space in use (the game is 32-bit without large-address support: 2 GB).
unsigned UsedVirtualMB()
{
    MEMORYSTATUSEX ms = {sizeof(ms)};
    if (!GlobalMemoryStatusEx(&ms)) return 0;
    return static_cast<unsigned>((ms.ullTotalVirtual - ms.ullAvailVirtual) >> 20);
}

volatile LONG g_createFailures = 0;

// Log a failed resource creation (the game mostly ignores them: missing
// textures, HUD, effects).
void LogCreateFailure(const char* what, UINT w, UINT h, DWORD usage, int fmt, int pool, HRESULT hr)
{
    if (InterlockedIncrement(&g_createFailures) > 40) return;
    Log("%s %ux%u usage 0x%lX fmt %d pool %d FAILED hr=0x%08lX (address space used %u MB)", what, w, h, usage, fmt,
        pool, hr, UsedVirtualMB());
}

HRESULT STDMETHODCALLTYPE Hook_CreateTexture(IDirect3DDevice9Ex* dev, UINT w, UINT h, UINT levels, DWORD usage,
                                             D3DFORMAT fmt, D3DPOOL pool, IDirect3DTexture9** out, HANDLE* shared)
{
    if (pool != D3DPOOL_MANAGED) {
        HRESULT hr = o_CreateTexture(dev, w, h, levels, usage, fmt, pool, out, shared);
        if (FAILED(hr)) LogCreateFailure("texture", w, h, usage, fmt, pool, hr);
        return hr;
    }
    HRESULT hr = o_CreateTexture(dev, w, h, levels, usage | D3DUSAGE_DYNAMIC, fmt, D3DPOOL_DEFAULT, out, shared);
    if (FAILED(hr)) {
        hr = o_CreateTexture(dev, w, h, levels, usage, fmt, D3DPOOL_DEFAULT, out, shared);
        if (InterlockedIncrement(&g_poolFallbacks) <= 20)
            Log("managed texture %ux%u fmt %d usage 0x%lX: dynamic failed, plain DEFAULT hr=0x%08lX", w, h, fmt,
                usage, hr);
        if (FAILED(hr)) LogCreateFailure("managed texture", w, h, usage, fmt, pool, hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_CreateVolumeTexture(IDirect3DDevice9Ex* dev, UINT w, UINT h, UINT d, UINT levels,
                                                   DWORD usage, D3DFORMAT fmt, D3DPOOL pool,
                                                   IDirect3DVolumeTexture9** out, HANDLE* shared)
{
    if (pool != D3DPOOL_MANAGED) return o_CreateVolumeTexture(dev, w, h, d, levels, usage, fmt, pool, out, shared);
    HRESULT hr = o_CreateVolumeTexture(dev, w, h, d, levels, usage | D3DUSAGE_DYNAMIC, fmt, D3DPOOL_DEFAULT, out,
                                       shared);
    if (FAILED(hr)) {
        hr = o_CreateVolumeTexture(dev, w, h, d, levels, usage, fmt, D3DPOOL_DEFAULT, out, shared);
        Log("managed volume texture fmt %d: dynamic failed, plain DEFAULT hr=0x%08lX", fmt, hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_CreateCubeTexture(IDirect3DDevice9Ex* dev, UINT size, UINT levels, DWORD usage,
                                                 D3DFORMAT fmt, D3DPOOL pool, IDirect3DCubeTexture9** out,
                                                 HANDLE* shared)
{
    if (pool != D3DPOOL_MANAGED) return o_CreateCubeTexture(dev, size, levels, usage, fmt, pool, out, shared);
    HRESULT hr = o_CreateCubeTexture(dev, size, levels, usage | D3DUSAGE_DYNAMIC, fmt, D3DPOOL_DEFAULT, out, shared);
    if (FAILED(hr)) {
        hr = o_CreateCubeTexture(dev, size, levels, usage, fmt, D3DPOOL_DEFAULT, out, shared);
        Log("managed cube texture fmt %d: dynamic failed, plain DEFAULT hr=0x%08lX", fmt, hr);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_CreateVertexBuffer(IDirect3DDevice9Ex* dev, UINT len, DWORD usage, DWORD fvf,
                                                  D3DPOOL pool, IDirect3DVertexBuffer9** out, HANDLE* shared)
{
    if (pool == D3DPOOL_MANAGED) pool = D3DPOOL_DEFAULT;
    HRESULT hr = o_CreateVertexBuffer(dev, len, usage, fvf, pool, out, shared);
    if (FAILED(hr)) LogCreateFailure("vertex buffer", len, 1, usage, 0, pool, hr);
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_CreateIndexBuffer(IDirect3DDevice9Ex* dev, UINT len, DWORD usage, D3DFORMAT fmt,
                                                 D3DPOOL pool, IDirect3DIndexBuffer9** out, HANDLE* shared)
{
    if (pool == D3DPOOL_MANAGED) pool = D3DPOOL_DEFAULT;
    HRESULT hr = o_CreateIndexBuffer(dev, len, usage, fmt, pool, out, shared);
    if (FAILED(hr)) LogCreateFailure("index buffer", len, 1, usage, fmt, pool, hr);
    return hr;
}

// ---- extra display modes ---------------------------------------------------------
// The game renders at its display resolution, which leaves each eye only half the
// width. With the device forced windowed the backbuffer can be any size, so we
// list resolutions above the monitor's; the game's own Video options offer them.

const UINT kExtraModes[][2] = {{3200, 1800}, {3840, 2160}, {4480, 2520}, {5120, 2880}};

bool ExtraModesEnabled() { return g_config.forceWindowed && g_config.extraModes; }

// Extra modes larger than every real mode of this format (60 Hz).
UINT ExtraModes(IDirect3D9Ex* d3d, UINT adapter, D3DFORMAT fmt, D3DDISPLAYMODE* out, UINT max)
{
    UINT real = o_GetAdapterModeCount(d3d, adapter, fmt);
    UINT maxW = 0, maxH = 0;
    for (UINT i = 0; i < real; ++i) {
        D3DDISPLAYMODE m;
        if (SUCCEEDED(o_EnumAdapterModes(d3d, adapter, fmt, i, &m))) {
            if (m.Width > maxW) maxW = m.Width;
            if (m.Height > maxH) maxH = m.Height;
        }
    }
    if (real == 0) return 0;
    UINT n = 0;
    for (const auto& e : kExtraModes) {
        if (e[0] <= maxW && e[1] <= maxH) continue;
        if (out && n < max) out[n] = {e[0], e[1], 60, fmt};
        ++n;
    }
    return n;
}

// Log the monitor's own modes once (resolution@refresh, largest first).
void LogRealModes(IDirect3D9Ex* d3d, UINT adapter, D3DFORMAT fmt, UINT real)
{
    static bool logged = false;
    if (logged || real == 0) return;
    logged = true;
    std::string list;
    for (UINT i = real; i-- > 0;) {
        D3DDISPLAYMODE m;
        if (FAILED(o_EnumAdapterModes(d3d, adapter, fmt, i, &m)) || m.Width < 1280) continue;
        char buf[32];
        snprintf(buf, sizeof(buf), " %ux%u@%u", m.Width, m.Height, m.RefreshRate);
        list += buf;
        if (list.size() > 900) break;
    }
    Log("display modes (format %d, %u):%s", fmt, real, list.c_str());
}

UINT STDMETHODCALLTYPE Hook_GetAdapterModeCount(IDirect3D9Ex* d3d, UINT adapter, D3DFORMAT fmt)
{
    UINT real = o_GetAdapterModeCount(d3d, adapter, fmt);
    if (!ExtraModesEnabled()) return real;
    LogRealModes(d3d, adapter, fmt, real);
    return real + ExtraModes(d3d, adapter, fmt, nullptr, 0);
}

HRESULT STDMETHODCALLTYPE Hook_EnumAdapterModes(IDirect3D9Ex* d3d, UINT adapter, D3DFORMAT fmt, UINT index,
                                                D3DDISPLAYMODE* mode)
{
    UINT real = o_GetAdapterModeCount(d3d, adapter, fmt);
    if (!ExtraModesEnabled()) return o_EnumAdapterModes(d3d, adapter, fmt, index, mode);
    if (index < real) {
        // The device is windowed, so the monitor's refresh rate doesn't apply; the
        // game would limit itself to a low one (e.g. a 4K@30 mode -> 30 fps).
        HRESULT hr = o_EnumAdapterModes(d3d, adapter, fmt, index, mode);
        if (SUCCEEDED(hr) && mode && mode->RefreshRate < 60) mode->RefreshRate = 60;
        return hr;
    }
    D3DDISPLAYMODE extra[std::size(kExtraModes)];
    UINT n = ExtraModes(d3d, adapter, fmt, extra, static_cast<UINT>(std::size(extra)));
    if (index - real >= n || !mode) return D3DERR_INVALIDCALL;
    *mode = extra[index - real];
    static bool logged = false;
    if (!logged) {
        logged = true;
        Log("display modes: offering %u extra mode(s) above the monitor's, up to %ux%u", n, extra[n - 1].Width,
            extra[n - 1].Height);
    }
    return D3D_OK;
}

// ---- device creation ------------------------------------------------------------

void HookDevice(IDirect3DDevice9Ex* dev)
{
    PatchSlot(dev, kSlot_Dev_Present, &Hook_Present, &o_Present);
    PatchSlot(dev, kSlot_Dev_PresentEx, &Hook_PresentEx, &o_PresentEx);
    PatchSlot(dev, kSlot_Dev_Reset, &Hook_Reset, &o_Reset);
    PatchSlot(dev, kSlot_Dev_ResetEx, &Hook_ResetEx, &o_ResetEx);
    PatchSlot(dev, kSlot_Dev_CreateTexture, &Hook_CreateTexture, &o_CreateTexture);
    PatchSlot(dev, kSlot_Dev_CreateVolumeTexture, &Hook_CreateVolumeTexture, &o_CreateVolumeTexture);
    PatchSlot(dev, kSlot_Dev_CreateCubeTexture, &Hook_CreateCubeTexture, &o_CreateCubeTexture);
    PatchSlot(dev, kSlot_Dev_CreateVertexBuffer, &Hook_CreateVertexBuffer, &o_CreateVertexBuffer);
    PatchSlot(dev, kSlot_Dev_CreateIndexBuffer, &Hook_CreateIndexBuffer, &o_CreateIndexBuffer);
    RenderHooks_Install(dev);
}

HRESULT STDMETHODCALLTYPE Hook_CreateDevice(IDirect3D9Ex* d3d, UINT adapter, D3DDEVTYPE type, HWND focus,
                                            DWORD flags, D3DPRESENT_PARAMETERS* pp, IDirect3DDevice9** out)
{
    Log("CreateDevice: adapter %u, %ux%u fmt %d, windowed %d, interval 0x%X, ms %d, flags 0x%lX", adapter,
        pp->BackBufferWidth, pp->BackBufferHeight, pp->BackBufferFormat, pp->Windowed, pp->PresentationInterval,
        pp->MultiSampleType, flags);

    D3DPRESENT_PARAMETERS params = *pp;
    AdjustPresentParams(&params);

    D3DDISPLAYMODEEX mode = {sizeof(D3DDISPLAYMODEEX)};
    D3DDISPLAYMODEEX* modePtr = nullptr;
    if (!params.Windowed) {
        mode.Width = params.BackBufferWidth;
        mode.Height = params.BackBufferHeight;
        mode.RefreshRate = params.FullScreen_RefreshRateInHz;
        mode.Format = params.BackBufferFormat;
        mode.ScanLineOrdering = D3DSCANLINEORDERING_PROGRESSIVE;
        modePtr = &mode;
    }

    IDirect3DDevice9Ex* dev = nullptr;
    HRESULT hr = d3d->CreateDeviceEx(adapter, type, focus, flags, &params, modePtr, &dev);
    if (FAILED(hr)) {
        Log("CreateDeviceEx failed hr=0x%08lX - falling back to plain D3D9, VR disabled", hr);
        return o_CreateDevice(d3d, adapter, type, focus, flags, pp, out);
    }

    // Report back what the runtime filled in, as a normal CreateDevice would.
    pp->BackBufferWidth = params.BackBufferWidth;
    pp->BackBufferHeight = params.BackBufferHeight;
    pp->BackBufferFormat = params.BackBufferFormat;
    pp->BackBufferCount = params.BackBufferCount;

    HookDevice(dev);
    g_cap.device = dev;
    *out = dev;

    LUID luid = {};
    d3d->GetAdapterLUID(adapter, &luid);
    Log("CreateDeviceEx ok (windowed %d), adapter LUID %08lX:%08lX", params.Windowed, luid.HighPart, luid.LowPart);
    StartVr(luid);
    return hr;
}

} // namespace

IDirect3D9* CreateHookedD3D9(UINT sdkVersion)
{
    auto createEx = reinterpret_cast<decltype(&Direct3DCreate9Ex)>(RealD3D9("Direct3DCreate9Ex"));
    IDirect3D9Ex* d3d = nullptr;
    if (!createEx || FAILED(createEx(sdkVersion, &d3d)) || !d3d) {
        Log("Direct3DCreate9Ex unavailable - VR disabled");
        auto create = reinterpret_cast<decltype(&Direct3DCreate9)>(RealD3D9("Direct3DCreate9"));
        return create ? create(sdkVersion) : nullptr;
    }
    PatchSlot(d3d, kSlot_D3D9_CreateDevice, &Hook_CreateDevice, &o_CreateDevice);
    PatchSlot(d3d, kSlot_D3D9_GetAdapterModeCount, &Hook_GetAdapterModeCount, &o_GetAdapterModeCount);
    PatchSlot(d3d, kSlot_D3D9_EnumAdapterModes, &Hook_EnumAdapterModes, &o_EnumAdapterModes);
    Log("Direct3DCreate9(%u) -> D3D9Ex object hooked", sdkVersion);
    return d3d; // IDirect3D9Ex derives from IDirect3D9
}
