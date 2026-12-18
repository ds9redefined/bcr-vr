#pragma once
#include <string>

// Directory containing bcr.exe (with trailing backslash).
const std::wstring& GameDir();

// Thread-safe printf-style logging to <game>\bcrvr.log.
void Log(const char* fmt, ...);
