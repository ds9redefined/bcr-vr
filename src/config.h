#pragma once

struct Config {
    bool enabled = true;
    bool forceWindowed = true;
    bool stereo = true; // false = flat virtual screen only
    bool extraModes = true; // list resolutions above the monitor's (needs forceWindowed)
    bool fxaa = true;       // edge anti-aliasing when copying frames to the headset

    float screenDistance = 2.5f;
    float screenWidth = 3.2f;
    float screenHeight = 0.0f;
    int recenterKey = 0x78; // VK_F9

    // HUD panel (stereo): the game's HUD on a fixed panel in front of you
    bool hudPanel = true;
    float hudDistance = 1.5f;
    float hudWidth = 1.6f;
    float hudHeight = -0.1f;

    bool controllersEnabled = true;
    int padIndex = 0;            // XInput slot the VR controllers appear on
    float rumbleStrength = 1.0f; // 0 disables haptics
};

extern Config g_config;

// Reads <game>\bcrvr.ini; missing keys keep their defaults.
void LoadConfig();

// Loads the config once (thread-safe); call before reading g_config at runtime.
void EnsureConfigLoaded();
