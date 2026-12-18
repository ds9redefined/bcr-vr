#pragma once
#include <windows.h>

// Replaces one slot of a COM object's (process-wide) vtable; *original gets the
// previous entry. Does nothing if the slot already points at hook.
template <class T>
void PatchSlot(void* object, int slot, T hook, T* original)
{
    void** vtable = *reinterpret_cast<void***>(object);
    if (vtable[slot] == reinterpret_cast<void*>(hook)) return; // already patched
    DWORD old;
    VirtualProtect(&vtable[slot], sizeof(void*), PAGE_EXECUTE_READWRITE, &old);
    *original = reinterpret_cast<T>(vtable[slot]);
    vtable[slot] = reinterpret_cast<void*>(hook);
    VirtualProtect(&vtable[slot], sizeof(void*), old, &old);
}
