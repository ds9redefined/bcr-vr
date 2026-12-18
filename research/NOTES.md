# BCR VR mod — research notes (2026-12-14)

## Game binary
- `bcr.exe` 32-bit x86, build 1.1.0.12714, **no ASLR** (image base fixed → static addresses usable).
- Has a SteamStub `.bind` section, but `.text` entropy is ~6.1, so code is not encrypted and can be analysed statically.
- Renderer: Direct3D 9 ("DX9 threaded"), imports only `Direct3DCreate9` → `d3d9.dll` proxy in game dir works.
- Input: `XINPUT1_3.dll` ordinals 2/3 (XInputGetState/SetState) + DirectInput8 → `xinput1_3.dll` proxy can feed VR controllers as a virtual pad.
- Engine: GRIN Diesel, Lua **5.1.1** statically linked.

## OpenXR on this PC
- Active runtime: SteamVR, 64-bit and **32-bit** (`steamxr_win32.json`) registered → in-process OpenXR from the 32-bit game is possible.
- OpenXR has no D3D9 binding: upgrade to D3D9Ex, render to shared surfaces, open them in a D3D11 device, copy to OpenXR swapchains.

## bundles/quick.bundle
- Header `BNDL` v2, uncompressed. Folder entry: `01 01 name 00`. File entry: `02 <u32 offset> <u32 0> <u32 size> 01 name 00`.
- 1539 files: 1143 xml, 395 luac (standard Lua 5.1 bytecode `\x1bLuaQ`, 4-byte int/size_t/instr, debug info kept).
- Extractor output: `research/bundle/` (`index.txt` = name/offset/size). (`research/extracted/` is a bad first attempt, delete it.)

## Camera / HUD (from luac string tables)
- `data/lib/managers/CameraManager.lua`: per-frame `update` → `update_cam_pos` → `cam:set_position/set_rotation` (slerp to `_target_rot`), `set_fov`, `set_near_range/far_range`, `create_world_viewport`, `managers.viewport:add_active_vp`. Has **split screen** (2 world viewports per frame) and a freeflight cheat (F10/F11).
- HUD (`Hud.lua`) draws through `Overlay:newgui():create_scaled_screen_workspace`, a separate overlay GUI pass after the world viewports.

## Plan
1. Native DLL (d3d9 proxy): D3D9Ex + D3D11 interop + OpenXR session, mirror game frame to headset.
2. Find lua_State + Lua C API in exe; register `vr.*` functions (head pose, eye offsets, controller state); load our own Lua after CameraManager.
3. Stereo: reuse split-screen path, two world viewports (L/R) with camera = game camera ∘ head pose ∘ eye offset.
4. HUD: route Overlay GUI pass to separate RT → OpenXR quad layer (world/body-locked, not head-locked).
5. Controllers: OpenXR actions → virtual XInput pad (+ optional aim from controller pose for the bionic arm).

## Milestone 1 status (2026-12-14)
- Built: `build/Release/d3d9.dll` (CMake, VS2022 Win32, static OpenXR loader release-1.1.65). Installed with `cmake --build build --config Release --target install_game`.
- Building needs `GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=safe.directory GIT_CONFIG_VALUE_0=*` in the environment for the first configure (git "dubious ownership" on G:).
- D3D9 device upgraded to D3D9Ex (MANAGED pool → DEFAULT, +DYNAMIC on textures), backbuffer copied to 3 shared RTs each Present, OpenXR thread shows them on a world-locked quad. F9 recentres.
- Launching bcr.exe directly shows "Steam Error": the game must be started through Steam.
- **Verified in headset 2026-12-15**: game shows on the floating screen, colours and textures correct, HUD fine. Log goes to `<game>\bcrvr.log`.
- Steam's Desktop Theatre must be off (SteamVR Settings > Dashboard > advanced), or it covers our session.
- Game asks for PresentationInterval IMMEDIATE (uncapped). GPU is actually an RTX 5080 (renderer_settings.xml is stale).

## Controllers (2026-12-15, verified in game: menus, gameplay, rumble all working)
- Game reads the pad via engine Xbox 360 wrapper (`ControllerWrapper360.lua`); game actions: rope, fire, throw, switch_fwd/bwd, menu_use/back.
- `xinput_hook.cpp`: patches bcr.exe IAT for XINPUT1_3 ordinals 2/3 (in DllMain and again at Direct3DCreate9). Virtual pad on `pad_index` is always reported connected; a real pad on that slot is merged in.
- `vr_input.cpp`: OpenXR action set, Touch profile bindings only (`/interaction_profiles/oculus/touch_controller`). Mapping in `bcrvr.ini` comments. Rumble → xrApplyHapticFeedback per hand.

## Lua engine internals (static analysis, 2026-12-15)
- Lua 5.1.1, lua_Number = **float**, standard lua_State layout (top +8, base +0xC, ci +0x14, stack_last +0x1C, stack +0x20), 8-byte TValue, TString chars at +16. luaO_nilobject = 0x1867c78.
- GRIN added 2 opcodes: 38 = generic-for jump back, 39 = generic-for iterator call (5.2-style TFORCALL/TFORLOOP). `tools/luadis.py` handles them. The source parser is present (loadstring works).
- Exe is incrementally linked: calls go through `jmp rel32` thunks (ILT). Hook = repoint a thunk.
- Thunk → function: lua_load 0x9e8f65→0x139f7d0 (engine calls it at 0x133c949, 0x134b775 with std::string chunk names), lua_pcall 0x9b0f11→0x138ce00, luaL_loadbuffer 0x9ad442→0x139faa0, lua_getfield 0x9e08f1→0x1388570, lua_setfield 0x9c207c→0x13885f0, lua_pushcclosure 0x9c2879→0x13982c0, luaL_findtable 0xa0751e, luaL_error 0x9fb331, luaD_pcall 0x9be65c (f_call 0x13874d0), luaD_protectedparser 0x9f7637, index2adr 0x137c500 (fastcall ecx=idx, edx=L).
- Base lib luaL_Reg table at 0x1867818. Engine classes are not registered through luaL_Reg tables.
- Tools: `tools/pe_util.py`, `tools/disfn.py <hexaddr>`; disassembled scripts in `research/dis/`.

## Camera (from disassembly)
- `CameraManager:create_camera(num)`: `_cameras[num] = {cam = World:create_camera(), vp = Application:create_world_viewport(x,y,w,h), pos = Vector3(0,-1000,200), rot = Rotation(Vector3(0,0,1), Vector3(0,-1,0)), fov, aspect, dimensions}`. World is Z-up.
- `CameraManager:update_cam_pos(cam, time, rel_time)` ends with `cam:set_rotation(c.rot)` + `cam:set_position(c.pos + c.shake_offset)` (topdown mode uses a fixed tilted rotation); returns need_split.
- Bridge: lua_load hook wraps the CameraManager chunk with `<game>\bcrvr.lua` (source: `lua/bcrvr.lua`), which wraps update_cam_pos. Globals: `vr_log(...)`, `vr_head()` → yaw, pitch, roll (deg), x, y, z (m), valid.
- **Strict mode**: reading an undeclared global is a fatal script error ("cannot use undeclared global"), and the production build removes `pcall`/`xpcall` from _G. A script error inside a game chunk crashes the game (written to `<game>\crash.txt`). bcrvr.lua gets globals via `rawget(_G, ...)` and uses `vr_pcall` = luaB_pcall (0x138eb20) registered by the bridge. Assigning new globals from C (lua_setfield on globals) is allowed.

## Engine math conventions (measured in-game 2026-12-15)
- Camera local axes: x = right, y = up, z = backwards (looks along -z), same as OpenXR head space.
- `Rotation(a, b, c)`: a about X (pitch, + = up), b about Y (yaw, + = left), c about Z (roll, + = tilt left).
- `Rotation(y_axis, z_axis)` builds from axes; `rot:x()/y()/z()` return the axes (columns). `A * B` = matrix product (B applied first, in A's frame).
- Vector3 supports `+`, `* number`; Rotation methods include inverse, slerp, look_at, yaw/pitch/roll, x/y/z.
- Camera object: set_position/set_rotation/set_fov/set_aspect_ratio/set_near_range/set_far_range/set_width_multiplier/set_projection_type/world_to_screen...; `cam:position()` returns 0 inside update_cam_pos, so use `c.pos`.
- **Head tracking verified in headset**: rotation (yaw/pitch/roll) and position all match. Top-down sections: rotation only.
- `bcrvr.lua` is re-read from disk on every CameraManager reload (each level load).

## Stereo (milestone 4) — level stereo verified ("looks pretty good")
- Lua math is DEGREES at runtime (the game replaces math.*; the exe's luaopen_math table is radian, but log shows cos(90)=1.2e-8). cam:set_fov = horizontal degrees (game sets 51.77 = 40 deg at 4:3 widened to 16:9). set_aspect_ratio = tanH/tanV. Verified: asked tan 1.280 x 1.327, engine renders 1.280 x 1.327.
- world_to_screen reflects set_fov one frame late.
- cam:world_to_screen(pos) returns -1..1 screen coordinates (CameraManager:get_screen_position does (p+1)/2 * real_dimensions).
- ViewportManager (managers.viewport): set_active_vp / add_active_vp(vp, bg) / clear_active_vp; render() draws every vp in _vp_active with Application:render('World', vp, nil, bg, vp), then the HUD overlay (_vp_hud).
- CameraManager.update_pos: returns early until every camera target has updated (or update() forces it), then update_cam_pos(1), optional split_screen, update_cam_pos(2) only when camera 2 is active. With _split_screen_border == 1 it clears camera 2's vp every frame.
- Viewport dimensions are normalized (x, y, w, h): create_world_viewport(0, (1-letterbox)/2, 1, letterbox).
- Topdown camera: rot = Rotation(Vector3(0,0,1), Vector3(0,-1,0)) * Rotation(45,0,0); pos = c.pos + Vector3(0, 500, -1600 - (offset_box_max.y - c.pos.y)*0.87) + shake.
- Design:
  - Camera 1 is the left eye and camera 2 the right eye, on the two halves of the backbuffer, with a symmetric frustum covering both eyes.
  - vr_eyes() returns one consistent sample (head + eye offsets + tangents).
  - managers.viewport.render calls vr_frame(stereo, tanH, tanV), which queues the poses; Present takes them in order and passes them with the frame to the VR thread.
  - The VR thread submits a projection layer with those poses and the measured frustum, and falls back to the quad when the frame isn't stereo.
- bcrvr.ini [general] stereo=0 turns stereo off (flat screen + head tracking).

## Menus, map, comm room, render settings (research 2026-12-15)
- Script load order: the game requires every lib script first and then creates the managers (Setup.load_managers: viewport, localizer, controller, game, camera{update,paused}, ..., menu{update,paused}, map). So when CameraManager.lua runs, managers.viewport doesn't exist yet. bcrvr.lua installs the render hook, logging and render settings from the first CameraManager.update.
- Setup.render() = managers.viewport:render() once per frame. Managers:paused_update calls paused_update, or update, for managers registered with 'paused' (camera, menu, challange).
- MenuManager: _menues {main, loading, die, controller_unplugged, deathmatch, deathmatch_start, challange_time, com, boss, inventory (character screen, Back button), area_finished, load_mwe, leaderboard, notice, bc_password, logoscreen, intro, credits, cm, eula, message, psn_store}; current_menu_name().
- MainMenu: its own World:create_camera + Application:create_world_viewport, text in world workspaces (create_world_workspace), so it's a real 3D scene.
- MapManager: setup_camera() makes its own viewport and camera (fov 75, far 20000), placed from a unit's 'a_camera' object; setup_comm_camera() for comm rooms on the map.
- CommunicationMenu.open: Application:set_pause(true), environment 'for_real_com_room', GUI = com_unit:get_object('screen'):create_object_workspace(1280,720,...), i.e. in-world. Level: managers.camera:set_target_position(com_unit pos + (342,-560,350), Rotation(111.86,0,0), 'horizontal'); map: managers.map._camera. update_zoom_in waits until cameras[1].pos stops changing. Select screen: 'navigate_menu' (= move stick) LEFT = Contact HQ ('comm'), RIGHT = hacking ('hack'), 'menu_use_pressed' confirms, 'menu_back_pressed' with the stick centred closes. The hacking minigame renders into Application:create_texture('render_target', ...).
- Render settings: data/settings/renderer_settings.xml (<d3d_device adapter resolution="W H" refresh_rate windowed>), written by GameManager/Utils. RenderSettings.{resolution, fullscreen, modes, anti_aliasing, max_anisotropy, ...} plus Application:apply_render_settings(). RenderSettings.modes comes from the D3D adapter mode list, so the proxy adds 3200x1800 up to 5120x2880 (forced windowed). The render pipeline xml marks albedo/normal/depth targets msaa="true".
- Camera userdata methods live in getmetatable(cam).__index (a plain table). (An earlier version wrapped them; removed: scene stereo reads cam:position()/rotation() instead.)

## Scene stereo, second design (2026-12-15)
- First design (move the scene's own camera to the left eye, add a right-eye camera) failed for the main menu: the left eye showed the game's pose with no head tracking. Camera changes made from the render hook are overridden by the game's next update before they are used; level stereo works because it sets the cameras during the update.
- The hacking minigame (MiniGameCube, menues/MiniGameCube*.luac) has its own World camera + world viewport (fov 75, aspect 1.778, near 7.5, far 60000). Its pose is driven by the engine through the viewport's director (`director:make_camera(cam, 'mini_game_camera')`, `set_camera`, `position_as`, `set_both(game_center)`), not by Lua set_position. It is shown with `managers.viewport:set_active_vp(self._vp)` (set_minigame_camera_active) while managers.camera is set_inactive. The cube sits at about Vector3(0,-30000,20000); `managers.menu:current_menu()._hacking_game._game_center` is its centre.
- Current design: the game's scene camera is never written. Each frame (CameraManager.update, which runs also while paused) its pose is read back and put, with the head pose, on a single reused pair of our own eye cameras/viewports. During ViewportManager.render `_vp_active`/`_bg_active` are swapped to the eye pair (same background) and restored afterwards.
- When managers.camera goes inactive (menus, minigame) update_pos stops running, so level stereo's "on" flag isn't cleared; scene stereo now checks whether the level views are actually on screen instead.
- The game never destroys world viewports either (each MainMenu/MiniGameCube creates new ones).

## Hacking minigame, HUD, notices, 4K (2026-12-16)
- Scene stereo now uses one eye pair per scene viewport: each viewport keeps its own HDR eye adaptation (post_processor luminance adaption), so a shared pair started the minigame with the previous scene's exposure (bright light) and doesn't adapt while paused.
- The minigame's director is only updated for viewports the engine renders, so bcrvr.lua calls `scene.vp:update()` each frame while its viewport is swapped out.
- Yes/no notices (NoticeMenu, `managers.menu:open_notice`) and the boss dialogue are drawn flat over the screen: NoticeMenu.open/close are tracked and force the virtual screen.
- **Empty cube at 3840x2160 / 4096x2160.** MiniGameCube.start_game spawns the pieces ('cube_game_*') at the right place and links them to the grid's 'g_frame_1'. `second_init` then sets the grid to `camera pos - dot_dir * 49000` (dot_dir from the red dot on the hack screen: CommunicationMenu.red_dot_pos, workspace:local_to_world, resolution dependent), and `intro2` lerps it back to `_game_center`. At 4K the linked pieces stay out there (500-570 m away) while the grid comes back; the path rings (debug draw) still show in place. Not frame time (intro frames are ~1 ms at every resolution). Fix: wrap second_init and put the grid back at `_game_center` in the same frame (VR.hack_keep_cube); pieces then stay 1-4 m from the centre. Note: unit:position() is stale until the engine's next transform update, so a check right after set_position doesn't see the move.
- **HUD in stereo:** the game draws it (visible, workspace 1280x720 over the whole backbuffer), but in stereo the backbuffer holds the two eye views side by side, so its left half lands at the outer left edge of the left eye and its right half at the outer right edge of the right eye (seen once: a boss HUD element in the bottom-left corner, head-locked). Fix = milestone 5 (separate HUD layer). The game hides the HUD itself via Player.disconnect -> show_hud(false) for menus, doors, comm rooms and dialogues; that is normal.
- Memory: 32-bit, not LARGE_ADDRESS_AWARE. Address space used ~1.2-1.4 GB at 3840x2160 with AA high; no resource creation failures logged. The proxy logs failed CreateTexture/VB/IB and address space once a minute.
- Display modes: the monitor offers 3840x2160 only at 23/24/30/59 Hz and the game picked a low rate (30 fps cap). The proxy reports real modes under 60 Hz as 60 Hz.
- The proxy keeps the two previous logs (bcrvr.prev.log, bcrvr.prev2.log); each log starts with the local date/time.

## HUD panel, fades, NPC bubbles, minigame rings (milestone 5, 2026-12-17)
- **HUD panel** (user: "HUD looks good"): in a stereo frame, the first full-viewport BeginScene on the backbuffer after the half-width eye scenes is the HUD. render_hooks.cpp sends it to an A8R8G8B8 target (premultiplied alpha blend states forced), d3d9_hooks copies it to shared HUD textures, and the VR thread shows it as a quad layer (config [hud]: distance 1.5 m, width 1.6 m, height -0.1), placed with the anchor yaw so it does not follow the head.
- **Fades** (TransitionGuiFade `_fade_panel`, a black rect at layer 1000, animated via fade_objects): in stereo the rect's alpha is set to 0 and the game's alpha goes to vr_frame's 4th argument; the VR blit shaders multiply everything by (1 - fade). Verified.
- **NPC speech bubbles** (NPCDialog, an Overlay gui placed via managers.camera:get_screen_position). A world gui (World:newgui():create_world_workspace) at the NPC's depth was readable in shape but washed out by the deferred fog/glow (the gui has no depth of its own, so sky/far background behind it brightened it). Current design: the bubble stays on the overlay at the head->NPC ray's crossing with the HUD panel; Lua sends each bubble's rect (from its leaf objects; ignore leaves larger than 1280x720), depth (3 m in front of the NPC, at least 0.5 m) and a shift (when clamped inside the image) with vr_bubbles; the DLL cuts the rects out of the HUD panel and shows each from a second swapchain as its own quad, scaled about the anchor by depth/hudDistance. Up to 8, nearest first. Verified ("they look great").
- **Minigame rings** ('hack_circle' effect around the ball, spawned once by MiniGameCube.update_highlighting): its effect file has spawn_cull_policy="kill", cull_policy="freeze". The one spawned in the first stereo frame (when our eye viewports are created) dies at once; one spawned later lives. effect_manager:alive(id) is false in the frame of the spawn even for a ring that lives; has_effect(id) is always false (not a liveness check). Fix: a ring still dead a frame later is spawned again (at most 5 per game).
- effect_manager methods: alive extension fade_kill get_timer has_effect key kill load load_node move move_rotate rotate set_all_frozen set_all_hidden set_frozen set_hidden set_remaining_lifetime set_rendering_enabled set_timer set_update_enabled spawn (+ simulator var getters/setters).
- F11 saves the eye image and the HUD image as BMPs in the game folder (bcrvr_shotN_*.bmp, ~33 MB each at 4K).
