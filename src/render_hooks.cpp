// Hooks on the game's draw calls: HUD capture and the one-frame trace (see
// render_hooks.h).
//
// Frame trace: only a few calls are hooked (render target, depth buffer,
// viewport, clear, StretchRect, draws); the state of each draw (shaders,
// texture 0, blending) is read back with Get* while a trace runs. Consecutive
// draws with the same state are written as one "draws" line.
#include "render_hooks.h"

#include "config.h"
#include "log.h"
#include "vtable_patch.h"

#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

extern "C" {
extern const int kSlot_Dev_SetRenderTarget;
extern const int kSlot_Dev_SetDepthStencilSurface;
extern const int kSlot_Dev_SetViewport;
extern const int kSlot_Dev_Clear;
extern const int kSlot_Dev_StretchRect;
extern const int kSlot_Dev_DrawPrimitive;
extern const int kSlot_Dev_DrawIndexedPrimitive;
extern const int kSlot_Dev_DrawPrimitiveUP;
extern const int kSlot_Dev_DrawIndexedPrimitiveUP;
extern const int kSlot_Dev_BeginScene;
extern const int kSlot_Dev_EndScene;
extern const int kSlot_Dev_SetRenderState;
}

namespace {

using SetRenderTarget_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, DWORD, IDirect3DSurface9*);
using SetDepthStencilSurface_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, IDirect3DSurface9*);
using SetViewport_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, const D3DVIEWPORT9*);
using Clear_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, DWORD, const D3DRECT*, DWORD, D3DCOLOR, float, DWORD);
using StretchRect_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, IDirect3DSurface9*, const RECT*,
                                                  IDirect3DSurface9*, const RECT*, D3DTEXTUREFILTERTYPE);
using DrawPrimitive_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, D3DPRIMITIVETYPE, UINT, UINT);
using DrawIndexedPrimitive_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, D3DPRIMITIVETYPE, INT, UINT, UINT,
                                                           UINT, UINT);
using DrawPrimitiveUP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, D3DPRIMITIVETYPE, UINT, const void*, UINT);
using DrawIndexedPrimitiveUP_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, D3DPRIMITIVETYPE, UINT, UINT, UINT,
                                                             const void*, D3DFORMAT, const void*, UINT);
using Scene_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*);
using SetRenderState_t = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9Ex*, D3DRENDERSTATETYPE, DWORD);

SetRenderTarget_t o_SetRenderTarget;
SetDepthStencilSurface_t o_SetDepthStencilSurface;
SetViewport_t o_SetViewport;
Clear_t o_Clear;
StretchRect_t o_StretchRect;
DrawPrimitive_t o_DrawPrimitive;
DrawIndexedPrimitive_t o_DrawIndexedPrimitive;
DrawPrimitiveUP_t o_DrawPrimitiveUP;
DrawIndexedPrimitiveUP_t o_DrawIndexedPrimitiveUP;
Scene_t o_BeginScene;
Scene_t o_EndScene;
SetRenderState_t o_SetRenderState;

// ---- HUD capture ---------------------------------------------------------------

// Blend states forced while the HUD is drawn into its own (transparent) target:
// alpha accumulates as ONE, INVSRCALPHA so the result is premultiplied alpha.
const D3DRENDERSTATETYPE kHudStates[3] = {D3DRS_SEPARATEALPHABLENDENABLE, D3DRS_SRCBLENDALPHA,
                                          D3DRS_DESTBLENDALPHA};
const DWORD kHudValues[3] = {TRUE, D3DBLEND_ONE, D3DBLEND_INVSRCALPHA};

struct Hud {
    IDirect3DTexture9* tex = nullptr;
    IDirect3DSurface9* surf = nullptr;
    UINT width = 0, height = 0;
    bool failed = false;
    // this frame
    bool sawEye = false; // a half-width scene on the backbuffer: a stereo frame
    bool active = false; // inside the HUD scene
    bool drawn = false;  // the HUD of this frame is in surf
    IDirect3DSurface9* backbuffer = nullptr; // not AddRef'd
    DWORD wanted[3] = {};                    // blend states the game set during the HUD scene
    uint64_t frames = 0;
} g_hud;

bool HudEnsureTarget(IDirect3DDevice9Ex* dev, UINT w, UINT h)
{
    if (g_hud.surf && g_hud.width == w && g_hud.height == h) return true;
    if (g_hud.failed) return false;
    if (g_hud.surf) g_hud.surf->Release();
    if (g_hud.tex) g_hud.tex->Release();
    g_hud.surf = nullptr;
    g_hud.tex = nullptr;
    HRESULT hr = dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &g_hud.tex,
                                    nullptr);
    if (FAILED(hr) || FAILED(g_hud.tex->GetSurfaceLevel(0, &g_hud.surf))) {
        Log("hud: render target %ux%u failed hr=0x%08lX - HUD stays in the eye views", w, h, hr);
        if (g_hud.tex) g_hud.tex->Release();
        g_hud.tex = nullptr;
        g_hud.failed = true;
        return false;
    }
    g_hud.width = w;
    g_hud.height = h;
    Log("hud: render target %ux%u created", w, h);
    return true;
}

// BeginScene: is this the HUD scene of a stereo frame? Then draw it into our target.
void HudOnBeginScene(IDirect3DDevice9Ex* dev)
{
    if (!g_config.hudPanel || g_hud.active || g_hud.drawn) return;
    IDirect3DSurface9* bb = nullptr;
    IDirect3DSurface9* rt = nullptr;
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) return;
    dev->GetRenderTarget(0, &rt);
    D3DSURFACE_DESC d;
    bb->GetDesc(&d);
    D3DVIEWPORT9 vp;
    dev->GetViewport(&vp);
    bool onBackbuffer = rt == bb;
    if (rt) rt->Release();
    bb->Release(); // the swap chain keeps it alive
    if (vp.Height != d.Height) return;
    if (vp.Width * 2 == d.Width || vp.Width * 2 + 1 == d.Width) {
        g_hud.sawEye = true; // an eye view (it is drawn into other targets, then onto the backbuffer)
        return;
    }
    if (!g_hud.sawEye || !onBackbuffer || vp.Width != d.Width || vp.X != 0 || vp.Y != 0) return;
    if (!HudEnsureTarget(dev, d.Width, d.Height)) return;

    g_hud.backbuffer = bb;
    o_SetRenderTarget(dev, 0, g_hud.surf);
    o_Clear(dev, 0, nullptr, D3DCLEAR_TARGET, 0x00000000, 1.0f, 0);
    for (int i = 0; i < 3; ++i) {
        dev->GetRenderState(kHudStates[i], &g_hud.wanted[i]);
        o_SetRenderState(dev, kHudStates[i], kHudValues[i]);
    }
    g_hud.active = true;
    g_hud.drawn = true;
    if (g_hud.frames++ == 0) Log("hud: first HUD scene redirected to its own target");
}

void HudOnEndScene(IDirect3DDevice9Ex* dev)
{
    if (!g_hud.active) return;
    g_hud.active = false;
    for (int i = 0; i < 3; ++i) o_SetRenderState(dev, kHudStates[i], g_hud.wanted[i]);
    IDirect3DSurface9* rt = nullptr;
    dev->GetRenderTarget(0, &rt);
    if (rt == g_hud.surf) {
        D3DVIEWPORT9 vp;
        dev->GetViewport(&vp);
        o_SetRenderTarget(dev, 0, g_hud.backbuffer); // what the game thinks is bound
        o_SetViewport(dev, &vp);
    }
    if (rt) rt->Release();
}

constexpr int kMaxLines = 900;
constexpr int kMaxTraces = 6;

struct Trace {
    bool active = false;
    bool armed = false;
    int traces = 0;
    int stereoFrames = 0;
    int autoTraces = 0;
    IDirect3DDevice9Ex* dev = nullptr;
    void* backbuffer = nullptr;
    std::vector<std::string> lines;
    std::vector<void*> ids; // object -> index + 1
    // current draw run
    std::string runKey;
    int runDraws = 0;
    unsigned runPrims = 0;
} g;

int Id(void* p)
{
    if (!p) return 0;
    for (size_t i = 0; i < g.ids.size(); ++i)
        if (g.ids[i] == p) return static_cast<int>(i + 1);
    g.ids.push_back(p);
    return static_cast<int>(g.ids.size());
}

void Line(const char* fmt, ...)
{
    if (static_cast<int>(g.lines.size()) >= kMaxLines) return;
    char buf[512];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    g.lines.emplace_back(buf);
}

// "bb" for the backbuffer, else "#id WxH fmt" (a surface of a texture gets the texture's id).
std::string SurfaceName(IDirect3DSurface9* s)
{
    if (!s) return "null";
    if (s == g.backbuffer) return "bb";
    void* key = s;
    IDirect3DTexture9* tex = nullptr;
    if (SUCCEEDED(s->GetContainer(__uuidof(IDirect3DTexture9), reinterpret_cast<void**>(&tex))) && tex) {
        key = tex;
        tex->Release();
    }
    D3DSURFACE_DESC d;
    s->GetDesc(&d);
    char buf[96];
    snprintf(buf, sizeof(buf), "#%d %ux%u f%d%s%s", Id(key), d.Width, d.Height, d.Format, tex ? "" : " surf",
             d.MultiSampleType ? " ms" : "");
    return buf;
}

std::string TextureName(IDirect3DBaseTexture9* t)
{
    if (!t) return "-";
    char buf[96];
    if (t->GetType() == D3DRTYPE_TEXTURE) {
        D3DSURFACE_DESC d;
        static_cast<IDirect3DTexture9*>(t)->GetLevelDesc(0, &d);
        snprintf(buf, sizeof(buf), "#%d %ux%u f%d%s", Id(t), d.Width, d.Height, d.Format,
                 (d.Usage & D3DUSAGE_RENDERTARGET) ? " rt" : "");
    } else {
        snprintf(buf, sizeof(buf), "#%d type%d", Id(t), t->GetType());
    }
    return buf;
}

void FlushRun()
{
    if (g.runDraws == 0) return;
    Line("  draws %d prims %u | %s", g.runDraws, g.runPrims, g.runKey.c_str());
    g.runDraws = 0;
    g.runPrims = 0;
    g.runKey.clear();
}

void OnDraw(IDirect3DDevice9Ex* dev, UINT prims, bool up)
{
    if (!g.active || dev != g.dev) return;
    IDirect3DVertexShader9* vs = nullptr;
    IDirect3DPixelShader9* ps = nullptr;
    IDirect3DBaseTexture9* tex = nullptr;
    dev->GetVertexShader(&vs);
    dev->GetPixelShader(&ps);
    dev->GetTexture(0, &tex);
    DWORD blend = 0, src = 0, dst = 0, z = 0, zw = 0, cw = 0, sep = 0, srcA = 0, dstA = 0;
    dev->GetRenderState(D3DRS_ALPHABLENDENABLE, &blend);
    dev->GetRenderState(D3DRS_SRCBLEND, &src);
    dev->GetRenderState(D3DRS_DESTBLEND, &dst);
    dev->GetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, &sep);
    dev->GetRenderState(D3DRS_SRCBLENDALPHA, &srcA);
    dev->GetRenderState(D3DRS_DESTBLENDALPHA, &dstA);
    dev->GetRenderState(D3DRS_ZENABLE, &z);
    dev->GetRenderState(D3DRS_ZWRITEENABLE, &zw);
    dev->GetRenderState(D3DRS_COLORWRITEENABLE, &cw);
    char buf[256];
    snprintf(buf, sizeof(buf), "vs %d ps %d tex0 %s blend %lu(%lu,%lu sep %lu:%lu,%lu) z %lu/%lu cw %lX%s", Id(vs),
             Id(ps), TextureName(tex).c_str(), blend, src, dst, sep, srcA, dstA, z, zw, cw, up ? " UP" : "");
    if (vs) vs->Release();
    if (ps) ps->Release();
    if (tex) tex->Release();
    if (g.runKey != buf) {
        FlushRun();
        g.runKey = buf;
    }
    ++g.runDraws;
    g.runPrims += prims;
}

HRESULT STDMETHODCALLTYPE Hook_SetRenderTarget(IDirect3DDevice9Ex* dev, DWORD index, IDirect3DSurface9* s)
{
    if (g.active && dev == g.dev) {
        FlushRun();
        Line("RT%lu = %s%s", index, SurfaceName(s).c_str(),
             g_hud.active && index == 0 && s == g_hud.backbuffer ? " (-> hud)" : "");
    }
    if (g_hud.active && index == 0 && s == g_hud.backbuffer) s = g_hud.surf;
    return o_SetRenderTarget(dev, index, s);
}

HRESULT STDMETHODCALLTYPE Hook_SetRenderState(IDirect3DDevice9Ex* dev, D3DRENDERSTATETYPE state, DWORD value)
{
    if (g_hud.active) {
        for (int i = 0; i < 3; ++i) {
            if (state == kHudStates[i]) {
                g_hud.wanted[i] = value; // applied when the HUD scene ends
                return D3D_OK;
            }
        }
    }
    return o_SetRenderState(dev, state, value);
}

HRESULT STDMETHODCALLTYPE Hook_SetDepthStencilSurface(IDirect3DDevice9Ex* dev, IDirect3DSurface9* s)
{
    if (g.active && dev == g.dev) {
        FlushRun();
        Line("DS = %s", SurfaceName(s).c_str());
    }
    return o_SetDepthStencilSurface(dev, s);
}

HRESULT STDMETHODCALLTYPE Hook_SetViewport(IDirect3DDevice9Ex* dev, const D3DVIEWPORT9* vp)
{
    if (g.active && dev == g.dev && vp) {
        FlushRun();
        Line("VP %lu,%lu %lux%lu z %.2f-%.2f", vp->X, vp->Y, vp->Width, vp->Height, vp->MinZ, vp->MaxZ);
    }
    return o_SetViewport(dev, vp);
}

HRESULT STDMETHODCALLTYPE Hook_Clear(IDirect3DDevice9Ex* dev, DWORD count, const D3DRECT* rects, DWORD flags,
                                     D3DCOLOR color, float z, DWORD stencil)
{
    if (g.active && dev == g.dev) {
        FlushRun();
        Line("CLEAR flags %lX color %08lX z %.2f rects %lu", flags, color, z, count);
    }
    return o_Clear(dev, count, rects, flags, color, z, stencil);
}

HRESULT STDMETHODCALLTYPE Hook_StretchRect(IDirect3DDevice9Ex* dev, IDirect3DSurface9* src, const RECT* sr,
                                           IDirect3DSurface9* dst, const RECT* dr, D3DTEXTUREFILTERTYPE filter)
{
    if (g.active && dev == g.dev) {
        FlushRun();
        char a[64] = "all", b[64] = "all";
        if (sr) snprintf(a, sizeof(a), "%ld,%ld-%ld,%ld", sr->left, sr->top, sr->right, sr->bottom);
        if (dr) snprintf(b, sizeof(b), "%ld,%ld-%ld,%ld", dr->left, dr->top, dr->right, dr->bottom);
        Line("COPY %s (%s) -> %s (%s)", SurfaceName(src).c_str(), a, SurfaceName(dst).c_str(), b);
    }
    return o_StretchRect(dev, src, sr, dst, dr, filter);
}

HRESULT STDMETHODCALLTYPE Hook_DrawPrimitive(IDirect3DDevice9Ex* dev, D3DPRIMITIVETYPE t, UINT start, UINT n)
{
    OnDraw(dev, n, false);
    return o_DrawPrimitive(dev, t, start, n);
}

HRESULT STDMETHODCALLTYPE Hook_DrawIndexedPrimitive(IDirect3DDevice9Ex* dev, D3DPRIMITIVETYPE t, INT base, UINT minIdx,
                                                    UINT numV, UINT startIdx, UINT n)
{
    OnDraw(dev, n, false);
    return o_DrawIndexedPrimitive(dev, t, base, minIdx, numV, startIdx, n);
}

HRESULT STDMETHODCALLTYPE Hook_DrawPrimitiveUP(IDirect3DDevice9Ex* dev, D3DPRIMITIVETYPE t, UINT n, const void* v,
                                               UINT stride)
{
    OnDraw(dev, n, true);
    return o_DrawPrimitiveUP(dev, t, n, v, stride);
}

HRESULT STDMETHODCALLTYPE Hook_DrawIndexedPrimitiveUP(IDirect3DDevice9Ex* dev, D3DPRIMITIVETYPE t, UINT minIdx,
                                                      UINT numV, UINT n, const void* idx, D3DFORMAT fmt,
                                                      const void* v, UINT stride)
{
    OnDraw(dev, n, true);
    return o_DrawIndexedPrimitiveUP(dev, t, minIdx, numV, n, idx, fmt, v, stride);
}

HRESULT STDMETHODCALLTYPE Hook_BeginScene(IDirect3DDevice9Ex* dev)
{
    HudOnBeginScene(dev);
    if (g.active && dev == g.dev) {
        FlushRun();
        Line(g_hud.active ? "BeginScene (HUD)" : "BeginScene");
    }
    return o_BeginScene(dev);
}

HRESULT STDMETHODCALLTYPE Hook_EndScene(IDirect3DDevice9Ex* dev)
{
    if (g.active && dev == g.dev) {
        FlushRun();
        Line("EndScene");
    }
    HRESULT hr = o_EndScene(dev);
    HudOnEndScene(dev);
    return hr;
}

} // namespace

void RenderHooks_Install(IDirect3DDevice9Ex* dev)
{
    PatchSlot(dev, kSlot_Dev_SetRenderTarget, &Hook_SetRenderTarget, &o_SetRenderTarget);
    PatchSlot(dev, kSlot_Dev_SetDepthStencilSurface, &Hook_SetDepthStencilSurface, &o_SetDepthStencilSurface);
    PatchSlot(dev, kSlot_Dev_SetViewport, &Hook_SetViewport, &o_SetViewport);
    PatchSlot(dev, kSlot_Dev_Clear, &Hook_Clear, &o_Clear);
    PatchSlot(dev, kSlot_Dev_StretchRect, &Hook_StretchRect, &o_StretchRect);
    PatchSlot(dev, kSlot_Dev_DrawPrimitive, &Hook_DrawPrimitive, &o_DrawPrimitive);
    PatchSlot(dev, kSlot_Dev_DrawIndexedPrimitive, &Hook_DrawIndexedPrimitive, &o_DrawIndexedPrimitive);
    PatchSlot(dev, kSlot_Dev_DrawPrimitiveUP, &Hook_DrawPrimitiveUP, &o_DrawPrimitiveUP);
    PatchSlot(dev, kSlot_Dev_DrawIndexedPrimitiveUP, &Hook_DrawIndexedPrimitiveUP, &o_DrawIndexedPrimitiveUP);
    PatchSlot(dev, kSlot_Dev_BeginScene, &Hook_BeginScene, &o_BeginScene);
    PatchSlot(dev, kSlot_Dev_EndScene, &Hook_EndScene, &o_EndScene);
    PatchSlot(dev, kSlot_Dev_SetRenderState, &Hook_SetRenderState, &o_SetRenderState);
}

void RenderHooks_EndFrame()
{
    if (!g.active) return;
    FlushRun();
    g.active = false;
    Log("trace %d: %zu lines%s", g.traces, g.lines.size(),
        static_cast<int>(g.lines.size()) >= kMaxLines ? " (truncated)" : "");
    for (const auto& l : g.lines) Log("  %s", l.c_str());
    Log("trace %d end", g.traces);
    g.lines.clear();
}

IDirect3DSurface9* RenderHooks_HudSurface()
{
    return g_hud.drawn && !g_hud.active ? g_hud.surf : nullptr;
}

void RenderHooks_NextFrame(IDirect3DDevice9Ex* dev, bool stereo)
{
    if (g_hud.active) { // a HUD scene without EndScene: put the backbuffer back
        HudOnEndScene(dev);
    }
    g_hud.sawEye = false;
    g_hud.drawn = false;

    g.stereoFrames = stereo ? g.stereoFrames + 1 : 0;
    bool f10 = (GetAsyncKeyState(VK_F10) & 1) != 0 || (GetAsyncKeyState(VK_F11) & 1) != 0; // F11: with a screenshot
    // automatically after 600 stereo frames in a row, up to 3 times (menus count too)
    bool want = f10 || (g.autoTraces < 3 && g.stereoFrames == 600);
    if (!want || g.traces >= kMaxTraces) return;
    if (!f10) ++g.autoTraces;

    IDirect3DSurface9* bb = nullptr;
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) return;
    g.backbuffer = bb;
    bb->Release(); // the swap chain keeps it alive; only the pointer is compared
    g.dev = dev;
    g.ids.clear();
    g.lines.clear();
    g.runDraws = 0;
    g.runKey.clear();
    ++g.traces;
    D3DSURFACE_DESC d;
    bb->GetDesc(&d);
    Log("trace %d: next frame (%s, %s), backbuffer %ux%u f%d", g.traces, stereo ? "stereo" : "flat",
        f10 ? "F10" : "auto", d.Width, d.Height, d.Format);
    g.active = true;
}
