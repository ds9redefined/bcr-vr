#pragma once

// Hooks the engine's lua_load so that, when CameraManager.lua is loaded, the
// chunk is wrapped by <game>\bcrvr.lua, and registers vr_* C functions as Lua
// globals. Addresses are for bcr.exe 1.1.0.12714 and are verified before use.
void InstallLuaBridge();
