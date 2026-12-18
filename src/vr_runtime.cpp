// OpenXR thread. Milestone 1: shows the flat game image on a world-locked
// quad ("virtual screen") in front of the player. It runs at the headset's
// rate, independent of the game, re-showing the newest game frame each time.
#include "vr_runtime.h"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>

#define XR_USE_GRAPHICS_API_D3D11
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "config.h"
#include "frame_share.h"
#include "head_pose.h"
#include "log.h"
#include "vr_input.h"

namespace {

template <class T>
void SafeRelease(T*& p)
{
    if (p) p->Release();
    p = nullptr;
}

const char* kBlitShader = R"(
Texture2D src : register(t0);
SamplerState samp : register(s0);
cbuffer Params : register(b0) {
    float toLinear; float fxaa; float2 rcpSize;
    float fade; float cutCount; float2 pad;
    float4 cut[8]; // HUD: rectangles left out (uv; NPC bubbles shown on layers of their own)
};
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V vs(uint id : SV_VertexID) {
    V o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float3 S(float2 uv) { return src.SampleLevel(samp, uv, 0).rgb; }
float Luma(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }
// Edge-directed anti-aliasing (FXAA-style): finds the local edge direction from
// four diagonal taps and blurs along it, only where contrast is high.
float3 Fxaa(float2 uv) {
    float3 m = S(uv);
    float lNW = Luma(S(uv + float2(-0.5, -0.5) * rcpSize));
    float lNE = Luma(S(uv + float2( 0.5, -0.5) * rcpSize));
    float lSW = Luma(S(uv + float2(-0.5,  0.5) * rcpSize));
    float lSE = Luma(S(uv + float2( 0.5,  0.5) * rcpSize));
    float lM = Luma(m);
    float lMin = min(lM, min(min(lNW, lNE), min(lSW, lSE)));
    float lMax = max(lM, max(max(lNW, lNE), max(lSW, lSE)));
    if (lMax - lMin < max(0.0312, lMax * 0.125)) return m;
    float2 dir = float2(-((lNW + lNE) - (lSW + lSE)), (lNW + lSW) - (lNE + lSE));
    float reduce = max((lNW + lNE + lSW + lSE) * (0.25 / 8.0), 1.0 / 128.0);
    float rcpMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + reduce);
    dir = clamp(dir * rcpMin, -8.0, 8.0) * rcpSize;
    float3 a = 0.5 * (S(uv + dir * (1.0 / 3.0 - 0.5)) + S(uv + dir * (2.0 / 3.0 - 0.5)));
    float3 b = a * 0.5 + 0.25 * (S(uv - dir * 0.5) + S(uv + dir * 0.5));
    float lB = Luma(b);
    return (lB < lMin || lB > lMax) ? a : b;
}
float4 ps(V i) : SV_Target {
    float3 c = fxaa > 0.5 ? Fxaa(i.uv) : S(i.uv);
    if (toLinear > 0.5) {
        float3 lo = c / 12.92;
        float3 hi = pow((c + 0.055) / 1.055, 2.4);
        c = (c <= 0.04045) ? lo : hi;
    }
    return float4(c * (1.0 - fade), 1);
}
// HUD: premultiplied alpha, kept transparent
float4 psHud(V i) : SV_Target {
    for (int k = 0; k < 8; ++k) {
        if (k < cutCount && all(i.uv >= cut[k].xy) && all(i.uv <= cut[k].zw)) return 0;
    }
    float4 c = src.SampleLevel(samp, i.uv, 0);
    if (toLinear > 0.5 && c.a > 0.0) {
        float3 u = saturate(c.rgb / c.a);
        float3 lo = u / 12.92;
        float3 hi = pow((u + 0.055) / 1.055, 2.4);
        c.rgb = ((u <= 0.04045) ? lo : hi) * c.a;
    }
    return c * (1.0 - fade);
}
)";

class VrRuntime {
public:
    explicit VrRuntime(LUID gameLuid) : m_gameLuid(gameLuid) {}
    void Run();

private:
    bool CreateInstance();
    bool CreateDevice();
    bool CreateSession();
    bool CreateBlitResources();
    void SessionLoop();
    bool Frame();
    bool UpdateScreenTexture();
    bool EnsureSwapchain(UINT width, UINT height);
    bool EnsureHudSwapchain(UINT width, UINT height);
    bool EnsureBubbleSwapchain(UINT width, UINT height);
    bool CreateSwapchain(UINT width, UINT height, XrSwapchain* sc, std::vector<ID3D11RenderTargetView*>* rtvs,
                         std::vector<XrSwapchainImageD3D11KHR>* images, bool* srgb);
    void DestroySwapchain(XrSwapchain* sc, std::vector<ID3D11RenderTargetView*>* rtvs,
                          std::vector<XrSwapchainImageD3D11KHR>* images);
    bool BlitToSwapchain(XrSwapchain sc, const std::vector<ID3D11RenderTargetView*>& rtvs, UINT w, UINT h,
                         ID3D11ShaderResourceView* srv, ID3D11PixelShader* ps);
    bool EnsureSharedTextures(const FrameSnapshot& snap);
    void Recenter(XrTime time);
    void PublishHeadPose(XrTime time);
    void DestroySession();
    void DestroyAll();
    const char* Str(XrResult r);

    LUID m_gameLuid;
    VrInput m_input;

    XrInstance m_instance = XR_NULL_HANDLE;
    XrSystemId m_system = XR_NULL_SYSTEM_ID;
    XrSession m_session = XR_NULL_HANDLE;
    XrSpace m_local = XR_NULL_HANDLE;
    XrSpace m_view = XR_NULL_HANDLE;
    XrSessionState m_state = XR_SESSION_STATE_UNKNOWN;
    bool m_running = false;
    bool m_exitLoop = false;
    bool m_instanceLost = false;

    ID3D11Device* m_dev = nullptr;
    ID3D11DeviceContext* m_ctx = nullptr;
    ID3D11VertexShader* m_vs = nullptr;
    ID3D11PixelShader* m_ps = nullptr;
    ID3D11PixelShader* m_psHud = nullptr;
    ID3D11SamplerState* m_sampler = nullptr;
    ID3D11Buffer* m_params = nullptr;
    ID3D11Query* m_query = nullptr;

    XrSwapchain m_swapchain = XR_NULL_HANDLE;
    std::vector<ID3D11RenderTargetView*> m_rtvs;
    std::vector<XrSwapchainImageD3D11KHR> m_images;
    UINT m_scWidth = 0, m_scHeight = 0;
    bool m_scSrgb = false;
    bool m_scHasImage = false;

    uint32_t m_sharedGen = ~0u;
    ID3D11Texture2D* m_shared[FrameShare::kCount] = {};
    ID3D11ShaderResourceView* m_srv[FrameShare::kCount] = {};
    uint64_t m_lastFrameId = 0;

    // HUD panel
    XrSwapchain m_hudSwapchain = XR_NULL_HANDLE;
    std::vector<ID3D11RenderTargetView*> m_hudRtvs;
    std::vector<XrSwapchainImageD3D11KHR> m_hudImages;
    UINT m_hudWidth = 0, m_hudHeight = 0;
    ID3D11Texture2D* m_hudShared[FrameShare::kCount] = {};
    ID3D11ShaderResourceView* m_hudSrv[FrameShare::kCount] = {};
    bool m_hudShown = false; // the HUD swapchain holds the HUD of the frame shown
    // NPC speech bubbles: the whole HUD image, of which each bubble's layer shows its part
    XrSwapchain m_bubbleSwapchain = XR_NULL_HANDLE;
    std::vector<ID3D11RenderTargetView*> m_bubbleRtvs;
    std::vector<XrSwapchainImageD3D11KHR> m_bubbleImages;
    UINT m_bubbleWidth = 0, m_bubbleHeight = 0;
    bool m_bubblesShown = false;
    bool m_loggedBubbles = false;
    bool m_loggedHud = false;

    XrPosef m_anchor = {{0, 0, 0, 1}, {0, 0, 0}};
    bool m_recenterPending = true;
    bool m_recenterKeyDown = false;
    RenderPose m_shownPose; // poses of the frame currently in the swapchain
    bool m_loggedStereo = false;
    int m_layerMode = -1;      // 0 = screen, 1 = stereo (for logging switches)
    int m_modeSwitchLogs = 0;
};

std::atomic<bool> g_started{false};

const char* VrRuntime::Str(XrResult r)
{
    thread_local char buf[XR_MAX_RESULT_STRING_SIZE];
    if (m_instance && XR_SUCCEEDED(xrResultToString(m_instance, r, buf))) return buf;
    snprintf(buf, sizeof(buf), "XrResult(%d)", r);
    return buf;
}

#define XR_TRY(call)                                                   \
    do {                                                               \
        XrResult r_ = (call);                                          \
        if (XR_FAILED(r_)) {                                           \
            Log("vr: %s failed: %s", #call, Str(r_));                  \
            return false;                                              \
        }                                                              \
    } while (0)

bool VrRuntime::CreateInstance()
{
    const char* extensions[] = {XR_KHR_D3D11_ENABLE_EXTENSION_NAME};
    XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
    strcpy_s(ci.applicationInfo.applicationName, "Bionic Commando Rearmed VR");
    strcpy_s(ci.applicationInfo.engineName, "bcrvr");
    ci.applicationInfo.applicationVersion = 1;
    ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
    ci.enabledExtensionCount = 1;
    ci.enabledExtensionNames = extensions;
    XR_TRY(xrCreateInstance(&ci, &m_instance));

    XrInstanceProperties props{XR_TYPE_INSTANCE_PROPERTIES};
    xrGetInstanceProperties(m_instance, &props);
    Log("vr: runtime %s %u.%u.%u", props.runtimeName, XR_VERSION_MAJOR(props.runtimeVersion),
        XR_VERSION_MINOR(props.runtimeVersion), XR_VERSION_PATCH(props.runtimeVersion));
    m_input.Init(m_instance); // controller failure is logged but not fatal for the screen
    return true;
}

bool VrRuntime::CreateDevice()
{
    PFN_xrGetD3D11GraphicsRequirementsKHR getReqs = nullptr;
    XR_TRY(xrGetInstanceProcAddr(m_instance, "xrGetD3D11GraphicsRequirementsKHR",
                                 reinterpret_cast<PFN_xrVoidFunction*>(&getReqs)));
    XrGraphicsRequirementsD3D11KHR reqs{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR};
    XR_TRY(getReqs(m_instance, m_system, &reqs));

    if (memcmp(&reqs.adapterLuid, &m_gameLuid, sizeof(LUID)) != 0) {
        Log("vr: WARNING headset GPU LUID %08lX:%08lX differs from game GPU %08lX:%08lX - frames cannot be shared",
            reqs.adapterLuid.HighPart, reqs.adapterLuid.LowPart, m_gameLuid.HighPart, m_gameLuid.LowPart);
    }

    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) return false;
    IDXGIAdapter1* adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) == S_OK; ++i) {
        DXGI_ADAPTER_DESC1 desc;
        adapter->GetDesc1(&desc);
        if (memcmp(&desc.AdapterLuid, &reqs.adapterLuid, sizeof(LUID)) == 0) {
            Log("vr: using GPU %ls", desc.Description);
            break;
        }
        SafeRelease(adapter);
    }
    SafeRelease(factory);
    if (!adapter) {
        Log("vr: headset GPU not found");
        return false;
    }

    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                   levels, 2, D3D11_SDK_VERSION, &m_dev, nullptr, &m_ctx);
    SafeRelease(adapter);
    if (FAILED(hr)) {
        Log("vr: D3D11CreateDevice failed hr=0x%08lX", hr);
        return false;
    }
    return CreateBlitResources();
}

bool VrRuntime::CreateBlitResources()
{
    HMODULE compiler = LoadLibraryW(L"d3dcompiler_47.dll");
    auto compile = compiler ? reinterpret_cast<pD3DCompile>(GetProcAddress(compiler, "D3DCompile")) : nullptr;
    if (!compile) {
        Log("vr: d3dcompiler_47.dll not available");
        return false;
    }

    ID3DBlob *vsBlob = nullptr, *psBlob = nullptr, *hudBlob = nullptr, *errors = nullptr;
    size_t len = strlen(kBlitShader);
    if (FAILED(compile(kBlitShader, len, "blit", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vsBlob, &errors)) ||
        FAILED(compile(kBlitShader, len, "blit", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &psBlob, &errors)) ||
        FAILED(compile(kBlitShader, len, "blit", nullptr, nullptr, "psHud", "ps_5_0", 0, 0, &hudBlob, &errors))) {
        Log("vr: shader compile failed: %s", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
        SafeRelease(errors);
        SafeRelease(vsBlob);
        SafeRelease(psBlob);
        return false;
    }
    m_dev->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_vs);
    m_dev->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &m_ps);
    m_dev->CreatePixelShader(hudBlob->GetBufferPointer(), hudBlob->GetBufferSize(), nullptr, &m_psHud);
    SafeRelease(vsBlob);
    SafeRelease(psBlob);
    SafeRelease(hudBlob);

    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    m_dev->CreateSamplerState(&sd, &m_sampler);

    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = 160;
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    m_dev->CreateBuffer(&bd, nullptr, &m_params);

    D3D11_QUERY_DESC qd = {D3D11_QUERY_EVENT, 0};
    m_dev->CreateQuery(&qd, &m_query);
    return m_vs && m_ps && m_psHud && m_sampler && m_params && m_query;
}

bool VrRuntime::CreateSession()
{
    XrGraphicsBindingD3D11KHR binding{XR_TYPE_GRAPHICS_BINDING_D3D11_KHR};
    binding.device = m_dev;
    XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};
    sci.next = &binding;
    sci.systemId = m_system;
    XR_TRY(xrCreateSession(m_instance, &sci, &m_session));

    XrReferenceSpaceCreateInfo rs{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    rs.poseInReferenceSpace = {{0, 0, 0, 1}, {0, 0, 0}};
    rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    XR_TRY(xrCreateReferenceSpace(m_session, &rs, &m_local));
    rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    XR_TRY(xrCreateReferenceSpace(m_session, &rs, &m_view));
    m_input.Attach(m_session);
    Log("vr: session created");
    return true;
}

void VrRuntime::DestroySwapchain(XrSwapchain* sc, std::vector<ID3D11RenderTargetView*>* rtvs,
                                 std::vector<XrSwapchainImageD3D11KHR>* images)
{
    for (auto* rtv : *rtvs) rtv->Release();
    rtvs->clear();
    images->clear();
    if (*sc) xrDestroySwapchain(*sc);
    *sc = XR_NULL_HANDLE;
}

bool VrRuntime::CreateSwapchain(UINT width, UINT height, XrSwapchain* sc, std::vector<ID3D11RenderTargetView*>* rtvs,
                                std::vector<XrSwapchainImageD3D11KHR>* images, bool* srgb)
{
    DestroySwapchain(sc, rtvs, images);

    uint32_t count = 0;
    XR_TRY(xrEnumerateSwapchainFormats(m_session, 0, &count, nullptr));
    std::vector<int64_t> formats(count);
    XR_TRY(xrEnumerateSwapchainFormats(m_session, count, &count, formats.data()));

    const int64_t preferred[] = {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
                                 DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM};
    int64_t format = 0;
    for (int64_t p : preferred) {
        for (int64_t f : formats) {
            if (f == p) {
                format = f;
                break;
            }
        }
        if (format) break;
    }
    if (!format) {
        Log("vr: no supported swapchain format");
        return false;
    }
    *srgb = format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;

    XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
    ci.format = format;
    ci.sampleCount = 1;
    ci.width = width;
    ci.height = height;
    ci.faceCount = 1;
    ci.arraySize = 1;
    ci.mipCount = 1;
    XR_TRY(xrCreateSwapchain(m_session, &ci, sc));

    XR_TRY(xrEnumerateSwapchainImages(*sc, 0, &count, nullptr));
    images->assign(count, {XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});
    XR_TRY(xrEnumerateSwapchainImages(*sc, count, &count,
                                      reinterpret_cast<XrSwapchainImageBaseHeader*>(images->data())));

    D3D11_RENDER_TARGET_VIEW_DESC rd = {};
    rd.Format = static_cast<DXGI_FORMAT>(format);
    rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    for (auto& img : *images) {
        ID3D11RenderTargetView* rtv = nullptr;
        if (FAILED(m_dev->CreateRenderTargetView(img.texture, &rd, &rtv))) {
            Log("vr: CreateRenderTargetView failed");
            return false;
        }
        rtvs->push_back(rtv);
    }
    Log("vr: swapchain %ux%u format %lld (%u images, srgb %d)", width, height, format, count, *srgb);
    return true;
}

bool VrRuntime::EnsureSwapchain(UINT width, UINT height)
{
    if (m_swapchain && width == m_scWidth && height == m_scHeight) return true;
    m_scHasImage = false;
    m_scWidth = m_scHeight = 0;
    if (!CreateSwapchain(width, height, &m_swapchain, &m_rtvs, &m_images, &m_scSrgb)) return false;

    m_scWidth = width;
    m_scHeight = height;
    return true;
}

bool VrRuntime::EnsureHudSwapchain(UINT width, UINT height)
{
    if (m_hudSwapchain && width == m_hudWidth && height == m_hudHeight) return true;
    m_hudShown = false;
    m_hudWidth = m_hudHeight = 0;
    bool srgb = false;
    if (!CreateSwapchain(width, height, &m_hudSwapchain, &m_hudRtvs, &m_hudImages, &srgb)) return false;
    m_hudWidth = width;
    m_hudHeight = height;
    return true;
}

bool VrRuntime::EnsureBubbleSwapchain(UINT width, UINT height)
{
    if (m_bubbleSwapchain && width == m_bubbleWidth && height == m_bubbleHeight) return true;
    m_bubblesShown = false;
    m_bubbleWidth = m_bubbleHeight = 0;
    bool srgb = false;
    if (!CreateSwapchain(width, height, &m_bubbleSwapchain, &m_bubbleRtvs, &m_bubbleImages, &srgb)) return false;
    m_bubbleWidth = width;
    m_bubbleHeight = height;
    return true;
}

// A bubble's rectangle in pixels, with a small margin, clamped to the image.
static XrRect2Di BubbleRect(const Bubble& b, UINT w, UINT h)
{
    auto px = [](float f, UINT size) {
        int v = static_cast<int>(f * size);
        return v < 0 ? 0 : v > static_cast<int>(size) ? static_cast<int>(size) : v;
    };
    const float m = 0.004f;
    int x0 = px(b.x0 - m, w), y0 = px(b.y0 - m, h), x1 = px(b.x1 + m, w), y1 = px(b.y1 + m, h);
    return {{x0, y0}, {x1 > x0 ? x1 - x0 : 1, y1 > y0 ? y1 - y0 : 1}};
}

bool VrRuntime::EnsureSharedTextures(const FrameSnapshot& snap)
{
    if (snap.generation != m_sharedGen) {
        for (int i = 0; i < FrameShare::kCount; ++i) {
            SafeRelease(m_srv[i]);
            SafeRelease(m_shared[i]);
            SafeRelease(m_hudSrv[i]);
            SafeRelease(m_hudShared[i]);
        }
        m_sharedGen = snap.generation;
    }
    auto open = [&](HANDLE h, ID3D11Texture2D** tex, ID3D11ShaderResourceView** srv) {
        if (*srv) return true;
        HRESULT hr = m_dev->OpenSharedResource(h, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(tex));
        if (FAILED(hr)) {
            Log("vr: OpenSharedResource failed hr=0x%08lX", hr);
            return false;
        }
        return SUCCEEDED(m_dev->CreateShaderResourceView(*tex, nullptr, srv));
    };
    if (!open(snap.handle, &m_shared[snap.index], &m_srv[snap.index])) return false;
    if (snap.hud && snap.hudHandle) open(snap.hudHandle, &m_hudShared[snap.index], &m_hudSrv[snap.index]);
    return true;
}

// Copies the newest game frame (if any) into the screen swapchain.
// Returns true if the swapchain holds an image that can be shown.
bool VrRuntime::UpdateScreenTexture()
{
    FrameSnapshot snap;
    if (!FrameShare_BeginRead(m_lastFrameId, &snap)) return m_scHasImage;

    bool ok = EnsureSwapchain(snap.width, snap.height) && EnsureSharedTextures(snap);
    // the game's fade to black (stereo) darkens the eye views and the HUD
    float params[40] = {m_scSrgb ? 1.0f : 0.0f, g_config.fxaa ? 1.0f : 0.0f, 1.0f / snap.width, 1.0f / snap.height,
                        snap.pose.valid ? snap.pose.fade : 0.0f};
    if (ok) m_ctx->UpdateSubresource(m_params, 0, nullptr, params, 0, 0);
    if (ok) ok = BlitToSwapchain(m_swapchain, m_rtvs, m_scWidth, m_scHeight, m_srv[snap.index], m_ps);
    if (ok) {
        m_scHasImage = true;
        m_lastFrameId = snap.frameId;
        m_shownPose = snap.pose;
        // the HUD panel: only for frames whose HUD was drawn on its own
        m_hudShown = snap.hud && m_hudSrv[snap.index] && EnsureHudSwapchain(snap.width, snap.height);
        int bubbles = m_hudShown && snap.pose.valid ? snap.pose.bubbleCount : 0;
        m_bubblesShown = bubbles > 0 && EnsureBubbleSwapchain(snap.width, snap.height) &&
                         BlitToSwapchain(m_bubbleSwapchain, m_bubbleRtvs, m_bubbleWidth, m_bubbleHeight,
                                         m_hudSrv[snap.index], m_psHud);
        if (m_bubblesShown) { // leave the bubbles out of the HUD panel
            params[5] = static_cast<float>(bubbles);
            for (int i = 0; i < bubbles; ++i) {
                XrRect2Di r = BubbleRect(snap.pose.bubbles[i], snap.width, snap.height);
                params[8 + i * 4] = r.offset.x / static_cast<float>(snap.width);
                params[9 + i * 4] = r.offset.y / static_cast<float>(snap.height);
                params[10 + i * 4] = (r.offset.x + r.extent.width) / static_cast<float>(snap.width);
                params[11 + i * 4] = (r.offset.y + r.extent.height) / static_cast<float>(snap.height);
            }
            m_ctx->UpdateSubresource(m_params, 0, nullptr, params, 0, 0);
            if (!m_loggedBubbles) {
                m_loggedBubbles = true;
                Log("vr: showing NPC bubbles on layers of their own");
            }
        }
        if (m_hudShown)
            m_hudShown = BlitToSwapchain(m_hudSwapchain, m_hudRtvs, m_hudWidth, m_hudHeight, m_hudSrv[snap.index],
                                         m_psHud);
        if (m_hudShown && !m_loggedHud) {
            m_loggedHud = true;
            Log("vr: showing the HUD panel");
        }
    }
    FrameShare_EndRead();
    return m_scHasImage;
}

// Draws a shared game image into the next image of a swapchain and waits until
// the GPU has read it (the game may reuse the shared buffer afterwards).
bool VrRuntime::BlitToSwapchain(XrSwapchain sc, const std::vector<ID3D11RenderTargetView*>& rtvs, UINT w, UINT h,
                                ID3D11ShaderResourceView* srv, ID3D11PixelShader* ps)
{
    uint32_t index = 0;
    XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wi.timeout = XR_INFINITE_DURATION;
    if (XR_FAILED(xrAcquireSwapchainImage(sc, &ai, &index))) return false;
    if (XR_FAILED(xrWaitSwapchainImage(sc, &wi))) {
        XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        xrReleaseSwapchainImage(sc, &ri);
        return false;
    }
    D3D11_VIEWPORT vp = {0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
    m_ctx->RSSetViewports(1, &vp);
    m_ctx->OMSetRenderTargets(1, &rtvs[index], nullptr);
    m_ctx->IASetInputLayout(nullptr);
    m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_ctx->VSSetShader(m_vs, nullptr, 0);
    m_ctx->PSSetShader(ps, nullptr, 0);
    m_ctx->PSSetShaderResources(0, 1, &srv);
    m_ctx->PSSetSamplers(0, 1, &m_sampler);
    m_ctx->PSSetConstantBuffers(0, 1, &m_params);
    m_ctx->Draw(3, 0);

    ID3D11ShaderResourceView* nullSrv = nullptr;
    m_ctx->PSSetShaderResources(0, 1, &nullSrv);
    m_ctx->OMSetRenderTargets(0, nullptr, nullptr);

    // Don't hand the shared buffer back to the game until the GPU read it.
    m_ctx->End(m_query);
    m_ctx->Flush();
    while (m_ctx->GetData(m_query, nullptr, 0, 0) == S_FALSE) SwitchToThread();

    XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    xrReleaseSwapchainImage(sc, &ri);
    return true;
}

// Places the screen in front of where the head is looking (yaw only).
void VrRuntime::Recenter(XrTime time)
{
    XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
    if (XR_FAILED(xrLocateSpace(m_view, m_local, time, &loc))) return;
    const XrSpaceLocationFlags need = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
    if ((loc.locationFlags & need) != need) return;

    const XrQuaternionf& q = loc.pose.orientation;
    // forward = q * (0,0,-1)
    float fx = -2.0f * (q.x * q.z + q.w * q.y);
    float fz = -(1.0f - 2.0f * (q.x * q.x + q.y * q.y));
    float yaw = std::atan2(-fx, -fz);
    m_anchor.orientation = {0.0f, std::sin(yaw * 0.5f), 0.0f, std::cos(yaw * 0.5f)};
    m_anchor.position = loc.pose.position;
    m_recenterPending = false;
    Log("vr: recentered (yaw %.1f deg)", yaw * 57.2958f);
}

// Head pose relative to the recentred anchor, as yaw/pitch/roll (Y-X-Z order) + offset.
void VrRuntime::PublishHeadPose(XrTime time)
{
    HeadPose out;
    XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
    const XrSpaceLocationFlags need = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
    if (m_state == XR_SESSION_STATE_FOCUSED && XR_SUCCEEDED(xrLocateSpace(m_view, m_local, time, &loc)) &&
        (loc.locationFlags & need) == need) {
        // anchor is yaw-only: q_rel = conj(anchor) * q, p_rel = rotY(-yaw) * (p - anchor)
        const XrQuaternionf& a = m_anchor.orientation; // (0, sy, 0, cy)
        const XrQuaternionf& q = loc.pose.orientation;
        float x = a.w * q.x - a.y * q.z;
        float y = a.w * q.y - a.y * q.w;
        float z = a.w * q.z + a.y * q.x;
        float w = a.w * q.w + a.y * q.y;

        float r02 = 2 * (x * z + y * w), r22 = 1 - 2 * (x * x + y * y);
        float r12 = 2 * (y * z - x * w);
        float r10 = 2 * (x * y + z * w), r11 = 1 - 2 * (x * x + z * z);
        const float toDeg = 57.29578f;
        out.yaw = std::atan2(r02, r22) * toDeg;
        out.pitch = std::asin(std::fmax(-1.0f, std::fmin(1.0f, -r12))) * toDeg;
        out.roll = std::atan2(r10, r11) * toDeg;

        float yawA = 2.0f * std::atan2(a.y, a.w);
        float dx = loc.pose.position.x - m_anchor.position.x;
        float dz = loc.pose.position.z - m_anchor.position.z;
        float c = std::cos(yawA), s = std::sin(yawA);
        out.x = c * dx - s * dz;
        out.z = s * dx + c * dz;
        out.y = loc.pose.position.y - m_anchor.position.y;
        out.valid = true;
    }
    HeadPose_Publish(out);

    EyeSample eyes;
    if (out.valid && g_config.stereo) {
        XrViewLocateInfo li{XR_TYPE_VIEW_LOCATE_INFO};
        li.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        li.displayTime = time;
        XrViewState vsHead{XR_TYPE_VIEW_STATE}, vsLocal{XR_TYPE_VIEW_STATE};
        XrView head[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
        XrView local[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
        uint32_t n1 = 0, n2 = 0;
        li.space = m_view;
        bool ok = XR_SUCCEEDED(xrLocateViews(m_session, &li, &vsHead, 2, &n1, head)) && n1 == 2;
        li.space = m_local;
        ok = ok && XR_SUCCEEDED(xrLocateViews(m_session, &li, &vsLocal, 2, &n2, local)) && n2 == 2 &&
             (vsLocal.viewStateFlags & need) == need;
        if (ok) {
            eyes.head = out;
            const XrPosef& hp = loc.pose;
            eyes.headLocal = {hp.orientation.x, hp.orientation.y, hp.orientation.z, hp.orientation.w,
                              hp.position.x,    hp.position.y,    hp.position.z};
            float th = 0, tv = 0;
            for (int e = 0; e < 2; ++e) {
                eyes.offset[e][0] = head[e].pose.position.x;
                eyes.offset[e][1] = head[e].pose.position.y;
                eyes.offset[e][2] = head[e].pose.position.z;
                const XrFovf& f = local[e].fov;
                th = std::fmax(th, std::fmax(std::tan(-f.angleLeft), std::tan(f.angleRight)));
                tv = std::fmax(tv, std::fmax(std::tan(f.angleUp), std::tan(-f.angleDown)));
            }
            eyes.tanHalfH = th;
            eyes.tanHalfV = tv;
            eyes.valid = true;
            if (!m_loggedStereo) {
                m_loggedStereo = true;
                Log("vr: eyes: offsets L(%.4f %.4f %.4f) R(%.4f %.4f %.4f), symmetric fov %.1f x %.1f deg",
                    eyes.offset[0][0], eyes.offset[0][1], eyes.offset[0][2], eyes.offset[1][0], eyes.offset[1][1],
                    eyes.offset[1][2], 2 * std::atan(th) * 57.2958f, 2 * std::atan(tv) * 57.2958f);
            }
        }
    }
    EyeSample_Publish(eyes);
}

bool VrRuntime::Frame()
{
    XrFrameWaitInfo wi{XR_TYPE_FRAME_WAIT_INFO};
    XrFrameState fs{XR_TYPE_FRAME_STATE};
    XR_TRY(xrWaitFrame(m_session, &wi, &fs));
    m_input.Update(m_session, m_state == XR_SESSION_STATE_FOCUSED);
    XrFrameBeginInfo bi{XR_TYPE_FRAME_BEGIN_INFO};
    XR_TRY(xrBeginFrame(m_session, &bi));

    bool keyDown = g_config.recenterKey && (GetAsyncKeyState(g_config.recenterKey) & 0x8000) != 0;
    if (keyDown && !m_recenterKeyDown) m_recenterPending = true;
    m_recenterKeyDown = keyDown;
    if (m_recenterPending) Recenter(fs.predictedDisplayTime);
    PublishHeadPose(fs.predictedDisplayTime);

    XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
    XrCompositionLayerQuad hudQuad{XR_TYPE_COMPOSITION_LAYER_QUAD};
    XrCompositionLayerQuad bubbleQuads[kMaxBubbles];
    XrCompositionLayerProjection proj{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    XrCompositionLayerProjectionView views[2] = {{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                                 {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
    const XrCompositionLayerBaseHeader* layers[2 + kMaxBubbles];
    uint32_t layerCount = 0;

    bool haveImage = fs.shouldRender && UpdateScreenTexture();
    if (haveImage && g_config.stereo && m_shownPose.valid) {
        // Stereo frame: left half of the game image is the left eye, right half the right eye,
        // each shown with the pose and symmetric frustum it was rendered with.
        int32_t half = static_cast<int32_t>(m_scWidth / 2);
        float ah = std::atan(m_shownPose.tanHalfH), av = std::atan(m_shownPose.tanHalfV);
        for (int e = 0; e < 2; ++e) {
            const Pose& p = m_shownPose.eyeLocal[e];
            views[e].pose = {{p.qx, p.qy, p.qz, p.qw}, {p.px, p.py, p.pz}};
            views[e].fov = {-ah, ah, av, -av};
            views[e].subImage.swapchain = m_swapchain;
            views[e].subImage.imageRect = {{e * half, 0}, {half, static_cast<int32_t>(m_scHeight)}};
        }
        proj.space = m_local;
        proj.viewCount = 2;
        proj.views = views;
        layers[layerCount++] = reinterpret_cast<XrCompositionLayerBaseHeader*>(&proj);
    } else if (haveImage) {
        float yaw = 2.0f * std::atan2(m_anchor.orientation.y, m_anchor.orientation.w);
        float d = g_config.screenDistance;
        quad.space = m_local;
        quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        quad.subImage.swapchain = m_swapchain;
        quad.subImage.imageRect = {{0, 0}, {static_cast<int32_t>(m_scWidth), static_cast<int32_t>(m_scHeight)}};
        quad.pose.orientation = m_anchor.orientation;
        quad.pose.position = {m_anchor.position.x - std::sin(yaw) * d, m_anchor.position.y + g_config.screenHeight,
                              m_anchor.position.z - std::cos(yaw) * d};
        quad.size = {g_config.screenWidth, g_config.screenWidth * m_scHeight / static_cast<float>(m_scWidth)};
        layers[layerCount++] = reinterpret_cast<XrCompositionLayerBaseHeader*>(&quad);
    }

    if (haveImage && m_hudShown && layerCount) {
        // HUD panel: fixed in front of the recentred anchor (doesn't follow the head)
        float yaw = 2.0f * std::atan2(m_anchor.orientation.y, m_anchor.orientation.w);
        float d = g_config.hudDistance;
        hudQuad.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT; // premultiplied
        hudQuad.space = m_local;
        hudQuad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        hudQuad.subImage.swapchain = m_hudSwapchain;
        hudQuad.subImage.imageRect = {{0, 0}, {static_cast<int32_t>(m_hudWidth), static_cast<int32_t>(m_hudHeight)}};
        hudQuad.pose.orientation = m_anchor.orientation;
        hudQuad.pose.position = {m_anchor.position.x - std::sin(yaw) * d, m_anchor.position.y + g_config.hudHeight,
                                 m_anchor.position.z - std::cos(yaw) * d};
        hudQuad.size = {g_config.hudWidth, g_config.hudWidth * m_hudHeight / static_cast<float>(m_hudWidth)};
        layers[layerCount++] = reinterpret_cast<XrCompositionLayerBaseHeader*>(&hudQuad);

        // NPC bubbles: their part of the HUD image, scaled about the anchor out to
        // their distance (same direction and apparent size as on the HUD panel)
        for (int i = 0; m_bubblesShown && i < m_shownPose.bubbleCount; ++i) {
            const Bubble& b = m_shownPose.bubbles[i];
            XrRect2Di r = BubbleRect(b, m_bubbleWidth, m_bubbleHeight);
            float w = g_config.hudWidth, h = w * m_hudHeight / static_cast<float>(m_hudWidth);
            float k = b.depth / g_config.hudDistance;
            float u = (r.offset.x + r.extent.width * 0.5f) / m_bubbleWidth + b.shiftX;
            float v = (r.offset.y + r.extent.height * 0.5f) / m_bubbleHeight + b.shiftY;
            float cx = (u - 0.5f) * w * k, cy = (g_config.hudHeight + (0.5f - v) * h) * k, cz = -b.depth;
            XrCompositionLayerQuad& q = bubbleQuads[i];
            q = {XR_TYPE_COMPOSITION_LAYER_QUAD};
            q.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            q.space = m_local;
            q.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            q.subImage.swapchain = m_bubbleSwapchain;
            q.subImage.imageRect = r;
            q.pose.orientation = m_anchor.orientation;
            q.pose.position = {m_anchor.position.x + std::cos(yaw) * cx + std::sin(yaw) * cz,
                               m_anchor.position.y + cy,
                               m_anchor.position.z - std::sin(yaw) * cx + std::cos(yaw) * cz};
            q.size = {r.extent.width / static_cast<float>(m_bubbleWidth) * w * k,
                      r.extent.height / static_cast<float>(m_bubbleHeight) * h * k};
            layers[layerCount++] = reinterpret_cast<XrCompositionLayerBaseHeader*>(&q);
        }
    }

    if (layerCount) {
        int mode = layers[0] == reinterpret_cast<XrCompositionLayerBaseHeader*>(&proj) ? 1 : 0;
        if (mode != m_layerMode && m_modeSwitchLogs < 40) {
            ++m_modeSwitchLogs;
            if (mode)
                Log("vr: showing stereo (tan %.3f x %.3f)", m_shownPose.tanHalfH, m_shownPose.tanHalfV);
            else
                Log("vr: showing screen");
        }
        m_layerMode = mode;
    }

    XrFrameEndInfo ei{XR_TYPE_FRAME_END_INFO};
    ei.displayTime = fs.predictedDisplayTime;
    ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    ei.layerCount = layerCount;
    ei.layers = layers;
    XR_TRY(xrEndFrame(m_session, &ei));
    return true;
}

void VrRuntime::SessionLoop()
{
    m_exitLoop = false;
    while (!m_exitLoop) {
        XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
        while (xrPollEvent(m_instance, &ev) == XR_SUCCESS) {
            switch (ev.type) {
            case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED: {
                auto* e = reinterpret_cast<XrEventDataSessionStateChanged*>(&ev);
                m_state = e->state;
                Log("vr: session state %d", m_state);
                if (m_state == XR_SESSION_STATE_READY) {
                    XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO};
                    bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                    XrResult r = xrBeginSession(m_session, &bi);
                    m_running = XR_SUCCEEDED(r);
                    if (!m_running) Log("vr: xrBeginSession failed: %s", Str(r));
                } else if (m_state == XR_SESSION_STATE_STOPPING) {
                    xrEndSession(m_session);
                    m_running = false;
                } else if (m_state == XR_SESSION_STATE_EXITING || m_state == XR_SESSION_STATE_LOSS_PENDING) {
                    m_exitLoop = true;
                }
                break;
            }
            case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING:
                m_instanceLost = true;
                m_exitLoop = true;
                break;
            case XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING:
                m_recenterPending = true; // user reset the view in the runtime
                break;
            default:
                break;
            }
            ev = {XR_TYPE_EVENT_DATA_BUFFER};
        }
        if (m_exitLoop) break;
        if (!m_running) {
            m_input.Clear();
            Sleep(20);
            continue;
        }
        if (!Frame()) Sleep(5);
    }
}

void VrRuntime::DestroySession()
{
    HeadPose_Publish(HeadPose{});
    m_input.Clear();
    for (int i = 0; i < FrameShare::kCount; ++i) {
        SafeRelease(m_srv[i]);
        SafeRelease(m_shared[i]);
        SafeRelease(m_hudSrv[i]);
        SafeRelease(m_hudShared[i]);
    }
    m_sharedGen = ~0u;
    DestroySwapchain(&m_swapchain, &m_rtvs, &m_images);
    DestroySwapchain(&m_hudSwapchain, &m_hudRtvs, &m_hudImages);
    DestroySwapchain(&m_bubbleSwapchain, &m_bubbleRtvs, &m_bubbleImages);
    m_bubbleWidth = m_bubbleHeight = 0;
    m_bubblesShown = false;
    m_hudWidth = m_hudHeight = 0;
    m_hudShown = false;
    if (m_view) xrDestroySpace(m_view);
    if (m_local) xrDestroySpace(m_local);
    if (m_session) xrDestroySession(m_session);
    m_swapchain = XR_NULL_HANDLE;
    m_view = m_local = XR_NULL_HANDLE;
    m_session = XR_NULL_HANDLE;
    m_scWidth = m_scHeight = 0;
    m_scHasImage = false;
    m_running = false;
    m_recenterPending = true;
}

void VrRuntime::DestroyAll()
{
    DestroySession();
    SafeRelease(m_query);
    SafeRelease(m_params);
    SafeRelease(m_sampler);
    SafeRelease(m_ps);
    SafeRelease(m_psHud);
    SafeRelease(m_vs);
    SafeRelease(m_ctx);
    SafeRelease(m_dev);
    m_input.Destroy();
    if (m_instance) xrDestroyInstance(m_instance);
    m_instance = XR_NULL_HANDLE;
    m_system = XR_NULL_SYSTEM_ID;
    m_instanceLost = false;
}

void VrRuntime::Run()
{
    bool loggedNoHmd = false;
    for (;;) {
        if (!m_instance && !CreateInstance()) {
            Sleep(5000);
            continue;
        }
        if (m_system == XR_NULL_SYSTEM_ID) {
            XrSystemGetInfo gi{XR_TYPE_SYSTEM_GET_INFO};
            gi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
            XrResult r = xrGetSystem(m_instance, &gi, &m_system);
            if (XR_FAILED(r)) {
                if (!loggedNoHmd) Log("vr: no headset yet (%s), retrying", Str(r));
                loggedNoHmd = true;
                m_system = XR_NULL_SYSTEM_ID;
                Sleep(2000);
                continue;
            }
            Log("vr: headset found");
        }
        if ((!m_dev && !CreateDevice()) || !CreateSession()) {
            DestroyAll();
            Sleep(5000);
            continue;
        }
        SessionLoop();
        if (m_instanceLost) {
            DestroyAll();
        } else {
            DestroySession();
        }
        Log("vr: session ended, restarting in 3s");
        Sleep(3000);
    }
}

DWORD WINAPI VrThread(LPVOID param)
{
    auto* vr = static_cast<VrRuntime*>(param);
    vr->Run();
    return 0;
}

} // namespace

void StartVr(LUID gameAdapterLuid)
{
    if (g_started.exchange(true)) return;
    HANDLE thread = CreateThread(nullptr, 0, VrThread, new VrRuntime(gameAdapterLuid), 0, nullptr);
    if (thread) CloseHandle(thread);
    Log("vr: thread started");
}
