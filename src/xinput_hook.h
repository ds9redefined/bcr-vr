#pragma once
#include <windows.h>
#include <xinput.h>

// Redirects bcr.exe's XINPUT1_3 imports (XInputGetState / XInputSetState) so
// the VR controllers appear as an Xbox pad. Safe to call more than once.
// log=false for use from DllMain (no file I/O under the loader lock).
void InstallXInputHook(bool log);

// Called by the OpenXR thread with the current controller state.
// active=false means "no VR input right now" (session not focused).
void VrPad_Set(const XINPUT_GAMEPAD& pad, bool active);

// Rumble the game last asked for on the virtual pad (0..65535 each).
void VrPad_GetRumble(WORD* left, WORD* right);
