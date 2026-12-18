#pragma once
#include <windows.h>

// Starts the OpenXR thread (once). gameAdapterLuid is the adapter the game's
// D3D9 device runs on; frames can only be shared if OpenXR picks the same GPU.
void StartVr(LUID gameAdapterLuid);
