// Bridge into the game's statically linked Lua 5.1.1 (lua_Number = float).
//
// Found by static analysis (see research/NOTES.md). The exe is incrementally
// linked, so Lua functions are reached through 5-byte "jmp rel32" thunks; the
// engine's lua_load thunk is repointed at our hook.
#include "lua_bridge.h"

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "config.h"
#include "frame_share.h"
#include "head_pose.h"
#include "log.h"

namespace {

// ---- Lua 5.1 internals (only what we touch) -------------------------------

struct TValue {
    union {
        void* gc;
        float n;
        int b;
    } value;
    int tt;
};
static_assert(sizeof(TValue) == 8, "TValue layout");

struct LuaState {
    void* next;
    uint8_t tt, marked, status, pad;
    TValue* top;        // +0x08
    TValue* base;       // +0x0C
    void* l_G;          // +0x10
    void* ci;           // +0x14
    const void* savedpc;
    TValue* stack_last; // +0x1C
    TValue* stack;      // +0x20
};
using lua_State = LuaState;
using lua_CFunction = int(__cdecl*)(lua_State*);
using lua_Reader = const char*(__cdecl*)(lua_State*, void*, size_t*);

constexpr int LUA_TNIL = 0, LUA_TBOOLEAN = 1, LUA_TNUMBER = 3, LUA_TSTRING = 4, LUA_TFUNCTION = 6;
constexpr int LUA_GLOBALSINDEX = -10002;

// ---- engine functions ---------------------------------------------------------

struct Thunk {
    const char* name;
    uintptr_t thunk;  // address of the jmp thunk
    uintptr_t target; // where it must jump (verified at runtime)
};

const Thunk kLuaLoad = {"lua_load", 0x9e8f65, 0x139f7d0};
const Thunk kLuaPcall = {"lua_pcall", 0x9b0f11, 0x138ce00};
const Thunk kLoadBuffer = {"luaL_loadbuffer", 0x9ad442, 0x139faa0};
const Thunk kSetField = {"lua_setfield", 0x9c207c, 0x13885f0};
const Thunk kPushCClosure = {"lua_pushcclosure", 0x9c2879, 0x13982c0};

using lua_load_t = int(__cdecl*)(lua_State*, lua_Reader, void*, const char*);
using lua_pcall_t = int(__cdecl*)(lua_State*, int, int, int);
using luaL_loadbuffer_t = int(__cdecl*)(lua_State*, const char*, size_t, const char*);
using lua_setfield_t = void(__cdecl*)(lua_State*, int, const char*);
using lua_pushcclosure_t = void(__cdecl*)(lua_State*, lua_CFunction, int);

lua_load_t real_lua_load = reinterpret_cast<lua_load_t>(kLuaLoad.target);
lua_pcall_t lua_pcall = reinterpret_cast<lua_pcall_t>(kLuaPcall.target);
luaL_loadbuffer_t luaL_loadbuffer = reinterpret_cast<luaL_loadbuffer_t>(kLoadBuffer.target);
lua_setfield_t lua_setfield = reinterpret_cast<lua_setfield_t>(kSetField.target);
lua_pushcclosure_t lua_pushcclosure = reinterpret_cast<lua_pushcclosure_t>(kPushCClosure.target);

// The game's production build removes pcall from _G, but the base library's
// implementation is still in the exe; we hand it to bcrvr.lua as vr_pcall.
const uintptr_t kLuaB_pcall = 0x138eb20;
const uint8_t kLuaB_pcallPrologue[] = {0x83, 0xEC, 0x08, 0x56, 0x8B, 0x74, 0x24, 0x10};

uintptr_t ThunkTarget(uintptr_t thunk)
{
    const auto* p = reinterpret_cast<const uint8_t*>(thunk);
    if (p[0] != 0xE9) return 0;
    int32_t rel;
    memcpy(&rel, p + 1, 4);
    return thunk + 5 + rel;
}

bool Verify(const Thunk& t)
{
    uintptr_t actual = ThunkTarget(t.thunk);
    if (actual != t.target) {
        Log("lua: %s thunk at %08X points to %08X, expected %08X - unknown game build, bridge disabled", t.name,
            static_cast<unsigned>(t.thunk), static_cast<unsigned>(actual), static_cast<unsigned>(t.target));
        return false;
    }
    return true;
}

// ---- tiny stack helpers (no API calls needed for these) -----------------------

const char* ToString(const TValue* v)
{
    // TString header is 16 bytes, characters follow.
    return v->tt == LUA_TSTRING ? static_cast<const char*>(v->value.gc) + 16 : nullptr;
}

void PushNumber(lua_State* L, float n)
{
    L->top->value.n = n;
    L->top->tt = LUA_TNUMBER;
    ++L->top;
}

void PushBool(lua_State* L, bool b)
{
    L->top->value.b = b ? 1 : 0;
    L->top->tt = LUA_TBOOLEAN;
    ++L->top;
}

// Argument i (1-based); missing arguments read as nil.
const TValue* Arg(lua_State* L, int i)
{
    static const TValue nil = {{nullptr}, LUA_TNIL};
    const TValue* v = L->base + (i - 1);
    return v < L->top ? v : &nil;
}

float ToNumber(lua_State* L, int i)
{
    const TValue* v = Arg(L, i);
    return v->tt == LUA_TNUMBER ? v->value.n : 0.0f;
}

bool ToBool(lua_State* L, int i)
{
    const TValue* v = Arg(L, i);
    return !(v->tt == LUA_TNIL || (v->tt == LUA_TBOOLEAN && v->value.b == 0));
}

bool HasStack(lua_State* L, int slots)
{
    return L->top + slots < L->stack_last;
}

// ---- functions exposed to Lua -------------------------------------------------

// vr_log(...) - writes its string/number arguments to bcrvr.log
int __cdecl Lua_vr_log(lua_State* L)
{
    std::string line;
    for (TValue* v = L->base; v < L->top; ++v) {
        if (v != L->base) line += ' ';
        if (const char* s = ToString(v)) {
            line += s;
        } else if (v->tt == LUA_TNUMBER) {
            char buf[32];
            snprintf(buf, sizeof(buf), "%g", v->value.n);
            line += buf;
        } else if (v->tt == LUA_TBOOLEAN) {
            line += v->value.b ? "true" : "false";
        } else if (v->tt == LUA_TNIL) {
            line += "nil";
        } else {
            line += "<type " + std::to_string(v->tt) + ">";
        }
    }
    Log("lua: %s", line.c_str());
    return 0;
}

// yaw, pitch, roll, x, y, z, valid = vr_head()
int __cdecl Lua_vr_head(lua_State* L)
{
    HeadPose p = HeadPose_Get();
    PushNumber(L, p.yaw);
    PushNumber(L, p.pitch);
    PushNumber(L, p.roll);
    PushNumber(L, p.x);
    PushNumber(L, p.y);
    PushNumber(L, p.z);
    PushBool(L, p.valid);
    return 7;
}

// yaw, pitch, roll, hx, hy, hz, lx, ly, lz, rx, ry, rz, tan_h, tan_v, valid = vr_eyes()
// One consistent sample: head pose relative to the anchor (as vr_head), eye
// offsets in head space (metres, x right / y up / z back) and the half-angle
// tangents of a symmetric frustum covering both eyes. Records the sample as the
// one the eye cameras are being set from (see vr_frame).
int __cdecl Lua_vr_eyes(lua_State* L)
{
    EyeSample s = EyeSample_Get();
    RenderPose_SetCurrent(s);
    PushNumber(L, s.head.yaw);
    PushNumber(L, s.head.pitch);
    PushNumber(L, s.head.roll);
    PushNumber(L, s.head.x);
    PushNumber(L, s.head.y);
    PushNumber(L, s.head.z);
    for (int e = 0; e < 2; ++e)
        for (int i = 0; i < 3; ++i) PushNumber(L, s.offset[e][i]);
    PushNumber(L, s.tanHalfH);
    PushNumber(L, s.tanHalfV);
    PushBool(L, s.valid);
    return 15;
}

// vr_frame(stereo, tan_h, tan_v, fade): called once per rendered game frame. Queues
// the poses of the last vr_eyes sample (stereo=true, with the frustum the engine
// really used) or a flat frame (stereo=false) for the matching Present. fade
// (0..1, optional) darkens the whole view: the game's fade to black, in stereo.
int __cdecl Lua_vr_frame(lua_State* L)
{
    float fade = ToNumber(L, 4); // 0 when missing
    RenderPose_Latch(ToBool(L, 1), ToNumber(L, 2), ToNumber(L, 3), fade);
    return 0;
}

// vr_bubbles(x0, y0, x1, y1, depth, shift_x, shift_y, ...): NPC speech bubbles of
// the frame about to be rendered (see RenderPose_SetBubbles), seven numbers each.
int __cdecl Lua_vr_bubbles(lua_State* L)
{
    Bubble b[kMaxBubbles];
    const int k = 7;
    int n = static_cast<int>(L->top - L->base) / k;
    if (n > kMaxBubbles) n = kMaxBubbles;
    for (int i = 0; i < n; ++i) {
        b[i].x0 = ToNumber(L, i * k + 1);
        b[i].y0 = ToNumber(L, i * k + 2);
        b[i].x1 = ToNumber(L, i * k + 3);
        b[i].y1 = ToNumber(L, i * k + 4);
        b[i].depth = ToNumber(L, i * k + 5);
        b[i].shiftX = ToNumber(L, i * k + 6);
        b[i].shiftY = ToNumber(L, i * k + 7);
    }
    RenderPose_SetBubbles(b, n);
    return 0;
}

// enabled, distance, width, height, aspect = vr_hud(): the HUD panel (metres;
// aspect = image height / width). Overlay elements placed over things in the
// world (speech bubbles) are projected onto it.
int __cdecl Lua_vr_hud(lua_State* L)
{
    float aspect = 9.0f / 16.0f;
    {
        std::lock_guard<std::mutex> lock(g_frames.mtx);
        if (g_frames.width && g_frames.height) aspect = static_cast<float>(g_frames.height) / g_frames.width;
    }
    PushBool(L, g_config.hudPanel && g_config.stereo);
    PushNumber(L, g_config.hudDistance);
    PushNumber(L, g_config.hudWidth);
    PushNumber(L, g_config.hudHeight);
    PushNumber(L, aspect);
    return 5;
}

void RegisterGlobals(lua_State* L)
{
    lua_pushcclosure(L, Lua_vr_log, 0);
    lua_setfield(L, LUA_GLOBALSINDEX, "vr_log");
    lua_pushcclosure(L, Lua_vr_head, 0);
    lua_setfield(L, LUA_GLOBALSINDEX, "vr_head");
    lua_pushcclosure(L, Lua_vr_eyes, 0);
    lua_setfield(L, LUA_GLOBALSINDEX, "vr_eyes");
    lua_pushcclosure(L, Lua_vr_frame, 0);
    lua_setfield(L, LUA_GLOBALSINDEX, "vr_frame");
    lua_pushcclosure(L, Lua_vr_bubbles, 0);
    lua_setfield(L, LUA_GLOBALSINDEX, "vr_bubbles");
    lua_pushcclosure(L, Lua_vr_hud, 0);
    lua_setfield(L, LUA_GLOBALSINDEX, "vr_hud");
    lua_pushcclosure(L, reinterpret_cast<lua_CFunction>(kLuaB_pcall), 0);
    lua_setfield(L, LUA_GLOBALSINDEX, "vr_pcall");
}

// ---- wrapping CameraManager ---------------------------------------------------

std::vector<char> ReadScript()
{
    std::vector<char> data;
    FILE* f = nullptr;
    if (_wfopen_s(&f, (GameDir() + L"bcrvr.lua").c_str(), L"rb") != 0 || !f) return data;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size > 0) {
        data.resize(size);
        data.resize(fread(data.data(), 1, size, f));
    }
    fclose(f);
    return data;
}

// Stack on entry: [..., chunk]. Replaces chunk with bcrvr.lua's return value
// (a wrapper function) on success; leaves the original chunk on any failure.
void WrapChunk(lua_State* L, const char* chunkName)
{
    if (L->top[-1].tt != LUA_TFUNCTION || !HasStack(L, 4)) {
        Log("lua: cannot wrap %s (no function on stack / no stack space)", chunkName);
        return;
    }
    std::vector<char> script = ReadScript();
    if (script.empty()) {
        Log("lua: bcrvr.lua not found next to bcr.exe - head tracking disabled");
        return;
    }

    RegisterGlobals(L);

    if (luaL_loadbuffer(L, script.data(), script.size(), "@bcrvr.lua") != 0) { // [chunk, err]
        const char* err = ToString(L->top - 1);
        Log("lua: bcrvr.lua failed to compile: %s", err ? err : "?");
        --L->top;
        return;
    }
    *L->top = L->top[-2]; // [chunk, script, chunk]
    ++L->top;
    if (lua_pcall(L, 1, 1, 0) != 0) { // [chunk, err]
        const char* err = ToString(L->top - 1);
        Log("lua: bcrvr.lua failed: %s", err ? err : "?");
        --L->top;
        return;
    }
    if (L->top[-1].tt != LUA_TFUNCTION) { // [chunk, result]
        Log("lua: bcrvr.lua did not return a function - ignoring it");
        --L->top;
        return;
    }
    L->top[-2] = L->top[-1]; // [wrapper]
    --L->top;
    Log("lua: wrapped %s with bcrvr.lua", chunkName);
}

int g_chunksLoaded = 0;

int __cdecl Hook_lua_load(lua_State* L, lua_Reader reader, void* data, const char* chunkName)
{
    int status = real_lua_load(L, reader, data, chunkName);
    ++g_chunksLoaded;
    if (g_chunksLoaded == 1) Log("lua: first chunk loaded: '%s'", chunkName ? chunkName : "(null)");
    if (status == 0 && chunkName && strstr(chunkName, "CameraManager") && !strstr(chunkName, "Core")) {
        Log("lua: '%s' loaded (chunk #%d)", chunkName, g_chunksLoaded);
        WrapChunk(L, chunkName);
    }
    return status;
}

} // namespace

void InstallLuaBridge()
{
    static bool installed = false;
    if (installed) return;
    installed = true;

    const Thunk* all[] = {&kLuaLoad, &kLuaPcall, &kLoadBuffer, &kSetField, &kPushCClosure};
    for (const Thunk* t : all) {
        if (!Verify(*t)) return;
    }
    if (memcmp(reinterpret_cast<const void*>(kLuaB_pcall), kLuaB_pcallPrologue, sizeof(kLuaB_pcallPrologue)) != 0) {
        Log("lua: luaB_pcall not found at expected address - bridge disabled");
        return;
    }

    auto* jmp = reinterpret_cast<uint8_t*>(kLuaLoad.thunk);
    int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&Hook_lua_load) - (kLuaLoad.thunk + 5));
    DWORD old;
    VirtualProtect(jmp, 5, PAGE_EXECUTE_READWRITE, &old);
    memcpy(jmp + 1, &rel, 4);
    VirtualProtect(jmp, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), jmp, 5);
    Log("lua: bridge installed (lua_load hooked)");
}
