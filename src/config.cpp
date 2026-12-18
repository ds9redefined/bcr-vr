#include "config.h"
#include "log.h"

#include <windows.h>
#include <cstdlib>
#include <mutex>
#include <string>

Config g_config;

static std::wstring ReadString(const std::wstring& file, const wchar_t* section, const wchar_t* key)
{
    wchar_t buf[256] = {};
    GetPrivateProfileStringW(section, key, L"", buf, 256, file.c_str());
    return buf;
}

static float ReadFloat(const std::wstring& file, const wchar_t* section, const wchar_t* key, float def)
{
    std::wstring s = ReadString(file, section, key);
    return s.empty() ? def : static_cast<float>(_wtof(s.c_str()));
}

static int ReadInt(const std::wstring& file, const wchar_t* section, const wchar_t* key, int def)
{
    std::wstring s = ReadString(file, section, key);
    return s.empty() ? def : static_cast<int>(wcstol(s.c_str(), nullptr, 0)); // accepts 0x.. too
}

void LoadConfig()
{
    std::wstring file = GameDir() + L"bcrvr.ini";
    Config& c = g_config;
    c.enabled = ReadInt(file, L"general", L"enabled", c.enabled) != 0;
    c.forceWindowed = ReadInt(file, L"general", L"force_windowed", c.forceWindowed) != 0;
    c.stereo = ReadInt(file, L"general", L"stereo", c.stereo) != 0;
    c.extraModes = ReadInt(file, L"general", L"extra_resolutions", c.extraModes) != 0;
    c.fxaa = ReadInt(file, L"general", L"fxaa", c.fxaa) != 0;
    c.screenDistance = ReadFloat(file, L"screen", L"distance", c.screenDistance);
    c.screenWidth = ReadFloat(file, L"screen", L"width", c.screenWidth);
    c.screenHeight = ReadFloat(file, L"screen", L"height", c.screenHeight);
    c.recenterKey = ReadInt(file, L"screen", L"recenter_key", c.recenterKey);
    c.hudPanel = ReadInt(file, L"hud", L"enabled", c.hudPanel) != 0;
    c.hudDistance = ReadFloat(file, L"hud", L"distance", c.hudDistance);
    c.hudWidth = ReadFloat(file, L"hud", L"width", c.hudWidth);
    c.hudHeight = ReadFloat(file, L"hud", L"height", c.hudHeight);
    c.controllersEnabled = ReadInt(file, L"controllers", L"enabled", c.controllersEnabled) != 0;
    c.padIndex = ReadInt(file, L"controllers", L"pad_index", c.padIndex);
    c.rumbleStrength = ReadFloat(file, L"controllers", L"rumble", c.rumbleStrength);

    Log("config: enabled=%d force_windowed=%d screen=%.2fm @ %.2fm (h %+.2f) recenter_key=0x%02X",
        c.enabled, c.forceWindowed, c.screenWidth, c.screenDistance, c.screenHeight, c.recenterKey);
    Log("config: stereo=%d extra_resolutions=%d fxaa=%d", c.stereo, c.extraModes, c.fxaa);
    Log("config: hud panel=%d %.2fm @ %.2fm (h %+.2f)", c.hudPanel, c.hudWidth, c.hudDistance, c.hudHeight);
    Log("config: controllers=%d pad_index=%d rumble=%.2f", c.controllersEnabled, c.padIndex, c.rumbleStrength);
}

void EnsureConfigLoaded()
{
    static std::once_flag once;
    std::call_once(once, [] {
        Log("bcrvr d3d9 proxy loaded (build " __DATE__ " " __TIME__ ")");
        LoadConfig();
        if (!g_config.enabled) g_config.controllersEnabled = false;
    });
}
