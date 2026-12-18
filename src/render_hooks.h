#pragma once
#include <d3d9.h>

// Hooks on the game's draw calls (render thread).
//
// HUD capture: in a stereo frame the two eyes are drawn as half-width viewports
// on the backbuffer, then the HUD (Overlay pass) as one full-size scene. That
// scene is redirected into a transparent render target of its own, so it isn't
// split across the eyes; the VR thread shows it on a fixed panel.
//
// Frame trace: one frame's render targets, viewports, clears, copies and draw
// runs, written to bcrvr.log (once after 600 stereo frames and on F10, 6 at most).

void RenderHooks_Install(IDirect3DDevice9Ex* dev);

// Present hook, in this order:
void RenderHooks_EndFrame();                                  // before our own capture work
IDirect3DSurface9* RenderHooks_HudSurface();                  // HUD of this frame, or null
void RenderHooks_NextFrame(IDirect3DDevice9Ex* dev, bool stereo); // after the capture
