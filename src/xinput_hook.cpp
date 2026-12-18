#include "xinput_hook.h"

#include <algorithm>
#include <cstdlib>
#include <mutex>

#include "config.h"
#include "log.h"

namespace {

using GetState_t = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
using SetState_t = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);

GetState_t o_GetState = nullptr;
SetState_t o_SetState = nullptr;

std::mutex g_mtx;
XINPUT_GAMEPAD g_vrPad = {};
bool g_vrActive = false;
WORD g_rumbleLeft = 0, g_rumbleRight = 0;
DWORD g_packet = 0;
XINPUT_GAMEPAD g_lastMerged = {};

SHORT MergeAxis(SHORT a, SHORT b)
{
    return std::abs(static_cast<int>(a)) >= std::abs(static_cast<int>(b)) ? a : b;
}

DWORD WINAPI Hook_XInputGetState(DWORD index, XINPUT_STATE* state)
{
    EnsureConfigLoaded();
    if (!g_config.controllersEnabled || index != static_cast<DWORD>(g_config.padIndex) || !state)
        return o_GetState ? o_GetState(index, state) : ERROR_DEVICE_NOT_CONNECTED;
    XINPUT_STATE real = {};
    DWORD realResult = o_GetState ? o_GetState(index, &real) : ERROR_DEVICE_NOT_CONNECTED;

    // The virtual pad is always "connected" so the game picks it up at start-up,
    // even before the headset session is running. A real pad on the same slot
    // is merged in, so it keeps working.
    XINPUT_GAMEPAD pad = {};
    {
        std::lock_guard<std::mutex> lock(g_mtx);
        if (g_vrActive) pad = g_vrPad;
        if (realResult == ERROR_SUCCESS) {
            const XINPUT_GAMEPAD& r = real.Gamepad;
            pad.wButtons |= r.wButtons;
            pad.bLeftTrigger = std::max(pad.bLeftTrigger, r.bLeftTrigger);
            pad.bRightTrigger = std::max(pad.bRightTrigger, r.bRightTrigger);
            pad.sThumbLX = MergeAxis(pad.sThumbLX, r.sThumbLX);
            pad.sThumbLY = MergeAxis(pad.sThumbLY, r.sThumbLY);
            pad.sThumbRX = MergeAxis(pad.sThumbRX, r.sThumbRX);
            pad.sThumbRY = MergeAxis(pad.sThumbRY, r.sThumbRY);
        }
        if (memcmp(&pad, &g_lastMerged, sizeof(pad)) != 0) {
            g_lastMerged = pad;
            ++g_packet;
        }
        state->dwPacketNumber = g_packet;
    }
    state->Gamepad = pad;
    return ERROR_SUCCESS;
}

DWORD WINAPI Hook_XInputSetState(DWORD index, XINPUT_VIBRATION* vib)
{
    EnsureConfigLoaded();
    if (g_config.controllersEnabled && index == static_cast<DWORD>(g_config.padIndex) && vib) {
        std::lock_guard<std::mutex> lock(g_mtx);
        g_rumbleLeft = vib->wLeftMotorSpeed;
        g_rumbleRight = vib->wRightMotorSpeed;
    }
    DWORD r = o_SetState ? o_SetState(index, vib) : ERROR_DEVICE_NOT_CONNECTED;
    if (g_config.controllersEnabled && index == static_cast<DWORD>(g_config.padIndex)) return ERROR_SUCCESS;
    return r;
}

void PatchIatEntry(PIMAGE_THUNK_DATA32 entry, void* hook)
{
    if (entry->u1.Function == reinterpret_cast<DWORD>(hook)) return;
    DWORD old;
    VirtualProtect(&entry->u1.Function, sizeof(DWORD), PAGE_READWRITE, &old);
    entry->u1.Function = reinterpret_cast<DWORD>(hook);
    VirtualProtect(&entry->u1.Function, sizeof(DWORD), old, &old);
}

} // namespace

void InstallXInputHook(bool log)
{
    auto* base = reinterpret_cast<BYTE*>(GetModuleHandleW(nullptr));
    auto* dos = reinterpret_cast<PIMAGE_DOS_HEADER>(base);
    auto* nt = reinterpret_cast<PIMAGE_NT_HEADERS32>(base + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return;

    HMODULE xinput = GetModuleHandleW(L"xinput1_3.dll");
    FARPROC realGet = xinput ? GetProcAddress(xinput, MAKEINTRESOURCEA(2)) : nullptr;
    FARPROC realSet = xinput ? GetProcAddress(xinput, MAKEINTRESOURCEA(3)) : nullptr;

    int patched = 0;
    for (auto* desc = reinterpret_cast<PIMAGE_IMPORT_DESCRIPTOR>(base + dir.VirtualAddress); desc->Name; ++desc) {
        if (_stricmp(reinterpret_cast<const char*>(base + desc->Name), "xinput1_3.dll") != 0) continue;
        auto* iat = reinterpret_cast<PIMAGE_THUNK_DATA32>(base + desc->FirstThunk);
        auto* names = desc->OriginalFirstThunk ? reinterpret_cast<PIMAGE_THUNK_DATA32>(base + desc->OriginalFirstThunk)
                                               : nullptr;
        for (int i = 0; iat[i].u1.Function; ++i) {
            DWORD ordinal = 0;
            if (names && IMAGE_SNAP_BY_ORDINAL32(names[i].u1.Ordinal)) ordinal = IMAGE_ORDINAL32(names[i].u1.Ordinal);
            void* current = reinterpret_cast<void*>(iat[i].u1.Function);

            if (ordinal == 2 || (realGet && current == realGet) || current == Hook_XInputGetState) {
                if (current != Hook_XInputGetState) o_GetState = reinterpret_cast<GetState_t>(current);
                PatchIatEntry(&iat[i], reinterpret_cast<void*>(&Hook_XInputGetState));
                ++patched;
            } else if (ordinal == 3 || (realSet && current == realSet) || current == Hook_XInputSetState) {
                if (current != Hook_XInputSetState) o_SetState = reinterpret_cast<SetState_t>(current);
                PatchIatEntry(&iat[i], reinterpret_cast<void*>(&Hook_XInputSetState));
                ++patched;
            }
        }
    }
    if (log) Log("xinput: %d import(s) hooked (GetState %p, SetState %p)", patched, o_GetState, o_SetState);
}

void VrPad_Set(const XINPUT_GAMEPAD& pad, bool active)
{
    std::lock_guard<std::mutex> lock(g_mtx);
    g_vrPad = pad;
    g_vrActive = active;
}

void VrPad_GetRumble(WORD* left, WORD* right)
{
    std::lock_guard<std::mutex> lock(g_mtx);
    *left = g_rumbleLeft;
    *right = g_rumbleRight;
}
