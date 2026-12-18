# Bionic Commando Rearmed VR

An unofficial VR mod for **Bionic Commando Rearmed** (PC, Steam). Levels are rendered in
stereo 3D with head tracking on top of the game's own camera, and the VR controllers work
as an Xbox 360 pad. The HUD and 2D menus stay in place in front of you instead of moving
with your head.

## Features

- **Stereo 3D with head tracking** in levels, menus, the area map and the hacking minigame.
  Your head movement is added to the game's camera; the game plays as usual.
- **HUD panel**: health, weapon and boss bars are drawn on their own panel that stays in front of you.
- **NPC speech bubbles** appear at the NPC's distance.
- **Fades** darken the whole view.
- **VR controllers as a gamepad** (Oculus/Meta Touch layout), with rumble. A real pad still works.
- **2D menus** (character screen, yes/no prompts and others) are shown on a flat virtual screen.
- **Higher resolutions** than your monitor offers (up to 5120x2880) appear in the game's Video
  options. Each eye gets half the width, so higher is sharper.

## Requirements

- Windows, Bionic Commando Rearmed from Steam (version 1.1.0.12714).
- A PC VR headset with an **OpenXR runtime that supports 32-bit apps**. The game is 32-bit.
  The mod was developed and tested with **SteamVR** and a Meta Quest (Link/Air Link through SteamVR).
- Controller support uses the Touch controller layout (`/interaction_profiles/oculus/touch_controller`).
  With other controllers, use a gamepad.

## Install

1. Download the latest zip from [Releases](../../releases) and extract it anywhere.
2. Double-click **`install.bat`**. It finds the game in your Steam libraries (any drive),
   copies the mod files next to `bcr.exe`, and registers the game with SteamVR, so SteamVR
   shows its name and poster art. The art comes from Steam's servers; it isn't included in the mod.
   If the game isn't found, the installer asks for its folder.
   Reinstalling keeps your `bcrvr.ini`, and the new default is saved as `bcrvr.ini.new`.
3. Start SteamVR. In SteamVR **Settings > Dashboard**, turn **Desktop Theatre** off.
   If it's on, it covers the game.
4. Start the game **from Steam**, or from the SteamVR library. Starting `bcr.exe` directly shows a Steam error.
5. In the game's Video options, pick a high resolution. **3840x2160** looks good and runs at 60 fps on an RTX 5080.

To uninstall, close SteamVR and double-click **`uninstall.bat`**.

Manual install: copy the four files in `files\` into the game folder
(in Steam: right-click the game, **Manage > Browse local files**).

## Controls

| VR controller        | Pad button  |
|----------------------|-------------|
| Left stick           | Left stick  |
| Right stick          | Right stick |
| A / B / X / Y        | A / B / X / Y |
| Triggers             | LT / RT     |
| Grips                | LB / RB     |
| Right stick click    | Start       |
| Left stick click     | Back        |

The left menu button opens the SteamVR dashboard.

| Key  | Action |
|------|--------|
| F9   | Re-centre the view and the HUD in front of you (key is set in `bcrvr.ini`) |
| F7 / F8 | Move the view further from / closer to the scene, in steps of 0.5 m (remembered until the game exits) |
| F6   | Show the hacking minigame flat instead of in 3D |
| F11  | Debug: saves the eye image and the HUD image as BMP files in the game folder (about 33 MB each at 4K) |
| F10  | Debug: writes a render trace to the log |

## Settings

- **`bcrvr.ini`**: mod on/off, stereo on/off, virtual screen and HUD panel placement,
  extra resolutions, FXAA, controller slot and rumble strength. Every option is explained in the file.
- **`bcrvr.lua`**: the `VR` table at the top holds the finer settings, such as world scale,
  how far the level view is moved toward the scene, minigame distance and speech bubble placement.
  Changes take effect on the next level load, no rebuild needed.

The mod writes a log to `bcrvr.log` in the game folder and keeps the previous two logs.

## How it works

- `d3d9.dll` is a proxy for Direct3D 9. It upgrades the game's device to D3D9Ex and copies each
  frame to shared textures. An OpenXR session with a D3D11 device shows them in the headset:
  a projection layer for stereo, a quad for the flat screen, and quad layers for the HUD
  and speech bubbles.
- The DLL finds the game's Lua 5.1 interpreter and registers a few functions (`vr_head`, `vr_eyes`,
  `vr_frame`, `vr_hud`, `vr_bubbles`, ...). It loads `bcrvr.lua` whenever the game loads its camera manager.
- `bcrvr.lua` patches the game's camera and viewport code. Levels use the game's two split-screen
  cameras as the left and right eye. Menus, the area map and the minigame get eye cameras of their own.
  The game's camera is only read, never changed.
- The HUD is drawn into a separate render target and shown on its own panel.
- XInput calls are hooked so the VR controllers appear as an Xbox 360 pad.

`research/NOTES.md` has the reverse-engineering notes. `tools/` has the small analysis scripts
(Lua 5.1 bytecode disassembler, x86 helpers, a Lua checker). No game files are included in this repository.

## Building

Needs Visual Studio 2022 (Desktop development with C++), CMake 3.20 or later, and Git.
The OpenXR loader is downloaded and linked statically.

```powershell
cmake -S . -B build -A Win32
cmake --build build --config Release
```

The DLL is `build/Release/d3d9.dll`. To copy the DLL, ini and Lua script into the game folder:

```powershell
cmake -S . -B build -A Win32 -DBCR_GAME_DIR="D:/SteamLibrary/steamapps/common/Bionic Commando Rearmed"
cmake --build build --config Release --target install_game
```

If the first configure fails with a Git "dubious ownership" error (common on non-system drives),
mark the folder as safe with `git config --global --add safe.directory '*'`, or set it for one shell only.

## License

MIT, see [LICENSE](LICENSE). The OpenXR loader is © The Khronos Group, Apache License 2.0
(see `THIRD_PARTY_NOTICES.md`).

Bionic Commando Rearmed is © Capcom. This is a fan project, not affiliated with or endorsed by Capcom or GRIN.
