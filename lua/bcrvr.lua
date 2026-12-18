-- Bionic Commando Rearmed VR - camera script.
-- Loaded by d3d9.dll whenever the game loads data/lib/managers/CameraManager.lua
-- (game start and every level load). It receives the original chunk and returns
-- a wrapper that runs it, then patches the game:
--   CameraManager.update_cam_pos  records the camera the game wanted this frame
--   CameraManager.update_pos      level stereo: camera 1 becomes the left eye and
--                                 camera 2 the right eye, head pose on top of the
--                                 game camera, each on its half of the screen,
--                                 with the headset's field of view
--   managers.viewport.render      stereo for other 3D scenes (menus, area map,
--                                 hacking minigame): the scene's viewport is
--                                 swapped for a left/right pair of our own while
--                                 it renders; the game's camera is only read;
--                                 also tells the mod which poses each frame used
-- 2D menus (character screen etc.) are shown on the flat virtual screen.
-- Edit freely: changes apply on the next level load, no rebuild needed.

local original_chunk = ...

-- The game runs Lua in strict mode (reading an undeclared global is a fatal
-- error) and its production build removes pcall. So every global is fetched
-- with rawget, and pcall comes from the mod (vr_pcall).
local function G(name) return rawget(_G, name) end
local pcall = G("vr_pcall")
local vr_log = G("vr_log") or function() end
local vr_head, vr_eyes, vr_frame = G("vr_head"), G("vr_eyes"), G("vr_frame")
local setmetatable, getmetatable, tostring, type, unpack, ipairs, pairs =
	G("setmetatable"), G("getmetatable"), G("tostring"), G("type"), G("unpack"), G("ipairs"), G("pairs")
local string, math, table = G("string"), G("math"), G("table")

-- Engine conventions (measured in-game, see research/NOTES.md):
--   camera local axes: x = right, y = up, z = backwards (looks along -z), the
--   same as OpenXR's head space; Rotation(y_axis, z_axis) builds a rotation from
--   its axes, rot:x()/y()/z() return them; cam:set_fov() takes the horizontal
--   FOV in degrees, set_aspect_ratio() is tan(h/2) / tan(v/2);
--   cam:world_to_screen() returns -1..1 screen coordinates.
--   The game replaces Lua's math functions with degree versions; the trig
--   helpers below work in degrees whichever version is installed.
local VR = {
	stereo = true,
	-- Stereo for 3D scenes outside levels (main/pause menu, area map, hacking)
	stereo_menus = true,
	-- Scale of those scenes: 1 = real scale; larger makes them look bigger.
	scene_scale = 1.0,
	-- Moves the view of a scene this many metres toward it (negative = back),
	-- by scene name (main = main/pause menu, world = area map, hacking).
	-- F7 / F8 change it in-game while the scene is shown (logged).
	scene_closer = { main = -1.0 },
	-- The hacking minigame's cube is shown at this distance (metres).
	minigame_distance = 2.5,
	-- Keep the minigame's cube in place during its intro instead of flying it
	-- in (at 3840x2160 the fly-in leaves the pieces behind: an empty cube).
	hack_keep_cube = true,
	-- NPC speech bubbles are shown at the NPC's distance (stereo, on a layer of
	-- their own over the view) instead of on the HUD panel...
	npc_bubbles_3d = true,
	-- ...this many metres in front of the NPC (0 = at the NPC)
	npc_bubble_forward = 3.0,
	-- Multiplies head movement and eye separation. 1 = real scale; larger values
	-- make the world look smaller (a diorama), smaller values make it bigger.
	world_scale = 1.0,
	units_per_metre = 100, -- Diesel uses centimetres
	-- Moves the level view this many metres toward the scene (0 = the game's
	-- camera). F7 / F8 change it in-game in steps of 0.5 m; the value is kept
	-- until the game exits. Put the value you like here to make it the default.
	-- Scripted close-ups (e.g. comm room terminals) use the game's framing.
	move_closer = 6.0,
	closer_step = 0.5,
	-- Head tracking on the flat screen when stereo is off or unavailable
	mono_head_tracking = true,
	-- Menus that keep stereo (they are 3D). Every other menu, and yes/no
	-- notices, are drawn flat over the screen and shown on the virtual screen.
	stereo_menus_allowed = { com = true, main = true },
	-- Engine render settings applied once at startup (nil = leave as is).
	max_anisotropy = 16,
	anti_aliasing = "auto", -- "auto" = "high"; or "disabled", "low", "medium", "high"; nil = leave as is
}

local PI = 3.14159265358979
local math_degrees = math.abs(math.cos(90)) < 0.001 -- cos(90 rad) = -0.45
local function dcos(a) if math_degrees then return math.cos(a) end return math.cos(a * PI / 180) end
local function dsin(a) if math_degrees then return math.sin(a) end return math.sin(a * PI / 180) end
local function datan(t) if math_degrees then return math.atan(t) end return math.atan(t) * 180 / PI end

-- State that must survive this script being reloaded on every level load.
local S = rawget(_G, "__bcrvr_state")
if not S then
	S = {
		closer = VR.move_closer,                        -- F7/F8 adjustment (levels)
		scene_closer = {},                              -- F7/F8 adjustment per scene
		hack_flat = false,                              -- F6: hacking minigame on the flat screen
		eyes_for = setmetatable({}, { __mode = "k" }),   -- scene viewport -> our eye cameras
		eye_vps = setmetatable({}, { __mode = "k" }),    -- our eye viewports
		notices = setmetatable({}, { __mode = "k" }),    -- open yes/no notices
		wrappers = setmetatable({}, { __mode = "k" }),   -- functions installed by us
	}
	rawset(_G, "__bcrvr_state", S)
end
S.npc_dialogs = S.npc_dialogs or setmetatable({}, { __mode = "k" }) -- NPC dialog -> {point, shift, ext}

local logged = {}
local base = {}            -- per camera index: { rot, pos } the game set this frame
local fresh = false        -- update_pos ran a full update this call
local stereo_active = false
local render_hooked = false
local stereo_frames = 0
local tan_h, tan_v = 1, 1  -- frustum the eyes are rendered with
local scene = nil          -- 3D scene (menu, map, minigame) being shown in stereo

local function log_once(key, ...)
	if not logged[key] then
		logged[key] = true
		vr_log(...)
	end
end

-- Columns of R = Ry(yaw) * Rx(pitch) * Rz(roll): the head's axes in the
-- camera's own frame (same Y-X-Z order the mod uses to produce the angles).
local function head_axes(yaw, pitch, roll)
	local ca, sa = dcos(yaw), dsin(yaw)
	local cb, sb = dcos(pitch), dsin(pitch)
	local cc, sc = dcos(roll), dsin(roll)
	local right = { ca * cc + sa * sb * sc, cb * sc, -sa * cc + ca * sb * sc }
	local up = { -ca * sc + sa * sb * cc, cb * cc, sa * sc + ca * sb * cc }
	local back = { sa * cb, -sb, ca * cb }
	return right, up, back
end

-- Head pose (orientation and position) on top of a camera pose {rot, pos}.
-- Returns the head rotation, its axes in world space and the head position.
local function head_on_camera(b, yaw, pitch, roll, hx, hy, hz, upm)
	local bx, by, bz = b.rot:x(), b.rot:y(), b.rot:z()
	local r, u, k = head_axes(yaw, pitch, roll)
	local ax = bx * r[1] + by * r[2] + bz * r[3]
	local ay = bx * u[1] + by * u[2] + bz * u[3]
	local az = bx * k[1] + by * k[2] + bz * k[3]
	local s = upm or VR.units_per_metre * VR.world_scale
	return G("Rotation")(ay, az), ax, ay, az, b.pos + bx * (hx * s) + by * (hy * s) + bz * (hz * s)
end

-- Both eye poses for a camera pose, from one vr_eyes() sample.
-- upm = game units per metre (default: level scale).
-- Returns rot, left_pos, right_pos, fov, aspect, ipd (or nil if no tracking).
local function eye_poses(b, upm)
	local yaw, pitch, roll, hx, hy, hz, lx, ly, lz, rx, ry, rz, want_h, want_v, ok = vr_eyes()
	if not ok then return nil end
	local s = upm or VR.units_per_metre * VR.world_scale
	local rot, ax, ay, az, head_pos = head_on_camera(b, yaw, pitch, roll, hx, hy, hz, s)
	local left = head_pos + ax * (lx * s) + ay * (ly * s) + az * (lz * s)
	local right = head_pos + ax * (rx * s) + ay * (ry * s) + az * (rz * s)
	tan_h, tan_v = want_h, want_v
	return rot, left, right, 2 * datan(want_h), want_h / want_v, (rx - lx) * s
end

-- Half-angle tangents of the frustum a camera renders with, read back from
-- the engine (screen coordinates of points at a known angle).
local function measure(cam, rot, pos)
	local x, y, z = rot:x(), rot:y(), rot:z()
	local ahead = pos - z * 1000
	local px = cam:world_to_screen(ahead + x * 200)
	local py = cam:world_to_screen(ahead + y * 200)
	if not (px and py) then return nil end
	local sx, sy = math.abs(px.x), math.abs(py.y)
	if sx < 1e-5 or sy < 1e-5 then return nil end
	return 0.2 / sx, 0.2 / sy
end

-- Our own camera moves (kept as a function in case they need special handling).
local function raw_set(cam, name, v)
	return cam[name](cam, v)
end

-- ---- menus -------------------------------------------------------------------

local function current_menu()
	local m = G("managers")
	local mm = m and m.menu
	if not mm then return nil end
	local ok, name = pcall(mm.current_menu_name, mm)
	if ok and name then return name end
	if mm._current_menu then return "?" end
	return nil
end

-- A menu drawn flat over the whole screen is open: show the game on the
-- virtual screen instead of in stereo.
local function flat_menu_open()
	if G("next")(S.notices) ~= nil then return true end
	local name = current_menu()
	return name ~= nil and not VR.stereo_menus_allowed[name]
end

-- ---- level stereo (CameraManager) --------------------------------------------

-- Where the game put camera c this frame (the same expressions as
-- CameraManager:update_cam_pos; cam:position() can't be read back there).
local function game_camera_pose(self, c)
	local shake = c.shake_offset or G("Vector3")(0, 0, 0)
	-- scripted close-ups (a target position) keep the game's framing
	local closer = self._target_pos and 0 or S.closer
	local m = G("managers")
	if m and m.game and m.game._mode == "topdown" then
		local box_y = self._offset_box_max and self._offset_box_max.y or c.pos.y
		local rot = c.cam:rotation()
		return rot, c.pos + G("Vector3")(0, 500, -1600 - (box_y - c.pos.y) * 0.87) + shake
			- rot:z() * (closer * VR.units_per_metre)
	end
	return c.rot, c.pos + shake - c.rot:z() * (closer * VR.units_per_metre)
end

-- The hacking minigame, if it is running.
local function hacking_game()
	local m = G("managers")
	local mm = m and m.menu
	if not mm then return nil end
	local ok, menu = pcall(mm.current_menu, mm)
	return ok and type(menu) == "table" and menu._hacking_game or nil
end

-- F7 = further, F8 = closer (levels and other 3D scenes, each remembered).
local function check_keys()
	local kb = G("Input"):keyboard()
	if kb:pressed("f6") then
		S.hack_flat = not S.hack_flat
		vr_log("hacking minigame: " .. (S.hack_flat and "flat screen" or "stereo"))
	end
	local step = 0
	if kb:pressed("f7") then step = -1 end
	if kb:pressed("f8") then step = 1 end
	if step == 0 then return end
	if scene then
		local v = (S.scene_closer[scene.name] or VR.scene_closer[scene.name] or 0) + step * VR.closer_step
		S.scene_closer[scene.name] = v
		vr_log(string.format("scene closer (%s): %.1f m", scene.name, v))
	else
		S.closer = math.max(0, S.closer + step * VR.closer_step)
		vr_log(string.format("move closer: %.1f m", S.closer))
	end
end

local function stop_stereo(self)
	if not stereo_active then return end
	stereo_active = false
	local cams = self and self._cameras
	if cams and cams[1] and cams[2] then
		local c1 = cams[1]
		local d = c1.dimensions
		if d then c1.vp:set_dimensions(d[1], d[2], d[3], d[4]) end
		if not self._split then G("managers").viewport:clear_active_vp(cams[2].vp) end
		-- put back the game's camera in case it doesn't update this frame (paused)
		if c1.fov then raw_set(c1.cam, "set_fov", c1.fov) end
		if c1.aspect then raw_set(c1.cam, "set_aspect_ratio", c1.aspect) end
		if base[1] then
			raw_set(c1.cam, "set_rotation", base[1].rot)
			raw_set(c1.cam, "set_position", base[1].pos)
		end
	end
	vr_log("stereo off")
end

-- After the game's update_pos: place both eye cameras.
local function apply_stereo(self)
	local cams = self._cameras
	local c1, c2, b = cams and cams[1], cams and cams[2], base[1]
	local vpm = G("managers").viewport
	if not (VR.stereo and c1 and c2 and b and self._active and vpm) or self._split or flat_menu_open()
		or not (vpm._vp_active and vpm._vp_active[c1.vp]) then -- level not on screen
		stop_stereo(self)
		return
	end

	local rot, left, right, fov, aspect, ipd = eye_poses(b)
	if not rot then
		stop_stereo(self)
		return
	end
	for _, eye in ipairs({ { c1.cam, left }, { c2.cam, right } }) do
		raw_set(eye[1], "set_rotation", rot)
		raw_set(eye[1], "set_position", eye[2])
		raw_set(eye[1], "set_fov", fov)
		raw_set(eye[1], "set_aspect_ratio", aspect)
	end
	-- for overlay elements placed over the world (see hud_screen_position)
	S.view = { b = b, rot = rot, head = left + (right - left) * 0.5, cam = c1.cam }
	c1.vp:set_dimensions(0, 0, 0.5, 1)
	c2.vp:set_dimensions(0.5, 0, 0.5, 1)
	vpm:add_active_vp(c2.vp, "Background2")
	c2.vp:set_listener_active(false) -- sound stays on the left-eye camera

	-- Check once that the engine renders what was asked (projection changes show
	-- up in world_to_screen a frame late, so measure on a later frame).
	stereo_frames = stereo_frames + 1
	if stereo_frames == 10 then
		local th, tv = measure(c2.cam, rot, right)
		vr_log(string.format("stereo check: asked tan %.3f x %.3f, engine renders %.3f x %.3f",
			tan_h, tan_v, th or -1, tv or -1))
	end
	if not stereo_active then
		stereo_active = true
		vr_log(string.format("stereo on: tan %.3f x %.3f, set_fov(%.2f), aspect %.3f, ipd %.1f units, closer %.1f m",
			tan_h, tan_v, fov, aspect, ipd, S.closer))
	end
	if not render_hooked then vr_frame(true, tan_h, tan_v) end
end

local function level_stereo_on_screen(vpm)
	if not stereo_active then return false end
	local cm = G("managers").camera
	local cams = cm and cm._cameras
	local active = vpm._vp_active
	return cams and active and cams[1] and cams[2] and active[cams[1].vp] and active[cams[2].vp] and true or false
end

-- ---- overlay elements over the world (HUD panel) ----------------------------
-- In stereo the overlay is shown on the fixed HUD panel. Elements the game puts
-- over things in the world (NPC speech bubbles, markers) are placed where the
-- line from the head to that thing crosses the panel, so they stay over it.

local function dot(a, b)
	return a.x * b.x + a.y * b.y + a.z * b.z
end

-- Overlay position (as CameraManager:get_screen_position returns it) of a
-- world position, or nil to use the game's own.
local function hud_screen_position(self, pos)
	local v, hud = S.view, rawget(_G, "vr_hud")
	if not (v and hud) then return nil end
	local on, dist, width, height, aspect = hud()
	if not on or width <= 0 then return nil end
	local s = VR.units_per_metre * VR.world_scale
	local b = v.b
	local bx, by, bz = b.rot:x(), b.rot:y(), b.rot:z()
	local ray = pos - v.head
	local along = dot(ray, bz)
	if along > -1 then return nil end -- behind the head
	local t = (-dist * s - dot(v.head - b.pos, bz)) / along
	if t <= 0 then return nil end
	local q = v.head + ray * t - b.pos
	local sx = dot(q, bx) / s / (width * 0.5)
	local sy = dot(q, by) / s - height
	sy = sy / (width * aspect * 0.5)
	-- which way "up" goes in screen coordinates (asked from the engine once)
	if not S.screen_up then
		local probe = v.cam:world_to_screen(v.head - v.rot:z() * 1000 + v.rot:y() * 200)
		if not probe then return nil end
		S.screen_up = probe.y < 0 and -1 or 1
		vr_log("overlay: world positions go on the HUD panel (screen up " .. S.screen_up .. ")")
	end
	local c = self._cameras and self._cameras[1]
	local dim = c and c.real_dimensions
	local res = G("Application"):gui_resolution()
	if not (dim and res) then return nil end
	local x = dim[1] + (sx + 1) * 0.5 * dim[3]
	local y = dim[2] + (S.screen_up * sy + 1) * 0.5 * dim[4]
	return G("Vector3")(x * res.x, y * res.y, 0)
end

-- ---- NPC speech bubbles at the NPC's depth ------------------------------------
-- The game draws a bubble on the overlay at the screen position of a point
-- above the NPC. In stereo that position is taken from a view from the anchor
-- (the recentred head) onto the HUD panel. The mod cuts the bubble's rectangle
-- out of the HUD image and shows it on a quad of its own, scaled about the
-- anchor out to the NPC's depth, so it sits over the NPC at the NPC's distance.
-- (Drawn in the 3D world instead, the game's fog and glow wash it out.)

-- Anchor-frame position of a world position, in metres (x right, y up, z ahead).
local function anchor_metres(pos)
	local b = S.view and S.view.b
	if not b then return nil end
	local s = VR.units_per_metre * VR.world_scale
	local d = pos - b.pos
	return dot(d, b.rot:x()) / s, dot(d, b.rot:y()) / s, -dot(d, b.rot:z()) / s
end

-- Screen position for NPCDialog: where the line from the anchor to pos crosses
-- the HUD panel, kept far enough inside the HUD image for the whole bubble to
-- fit (its last size). The bubble's layer is moved back by the same amount.
local function npc_screen_position(dialog, pos)
	local hud = rawget(_G, "vr_hud")
	if not hud then return nil end
	local on, dist, width, height, aspect = hud()
	local x, y, z = anchor_metres(pos)
	if not (on and x) or z < 0.1 then return nil end
	local fx = 0.5 + x * dist / z / width
	local fy = 0.5 - (y * dist / z - height) / (width * aspect)
	local d = S.npc_dialogs[dialog]
	local cx, cy = fx, fy
	local e = d.ext
	if e then
		local m = 0.01
		cx = math.max(e[1] + m, math.min(1 - e[3] - m, fx))
		cy = math.max(e[2] + m, math.min(1 - e[4] - m, fy))
	end
	d.point = { cx, cy }
	d.shift = { fx - cx, fy - cy }
	local res = G("Application"):gui_resolution()
	return G("Vector3")(cx * res.x, cy * res.y, 0)
end

-- Bounds (workspace units) of the visible objects in a gui panel.
local function panel_bounds(o, box)
	local ok, visible = pcall(function() return o:visible() end)
	if ok and visible == false then return box end
	local cok, children = pcall(function() return o.children and o:children() end)
	if cok and children then -- a panel (an empty one adds nothing)
		for _, c in ipairs(children) do panel_bounds(c, box) end
	else
		local x, y, w, h = o:world_x(), o:world_y(), o:w(), o:h()
		if not S.logged_leaves then vr_log(string.format("npc bubble part: %s %.0f,%.0f %.0fx%.0f", tostring(o), x, y, w, h)) end
		-- (the dialog has objects larger than the screen that draw nothing)
		if w > 0 and h > 0 and w <= 1280 and h <= 720 then
			box[1] = math.min(box[1] or x, x)
			box[2] = math.min(box[2] or y, y)
			box[3] = math.max(box[3] or x + w, x + w)
			box[4] = math.max(box[4] or y + h, y + h)
		end
	end
	return box
end

-- Tells the mod where this frame's bubbles are (stereo frames), nearest first.
local function send_bubbles()
	local vr_bubbles = rawget(_G, "vr_bubbles")
	if not vr_bubbles then return end
	local list = {}
	if stereo_active then
		local alive = G("alive")
		for dialog, d in pairs(S.npc_dialogs) do
			local panel, p = dialog._panel, dialog._left_corner
			if panel and p and d.point and alive(panel) and dialog._workspace and alive(dialog._workspace) then
				local box = panel_bounds(panel, {})
				S.logged_leaves = true
				local _, _, z = anchor_metres(p)
				if box[1] and z and z > 0.1 then
					local x0, y0, x1, y1 = box[1] / 1280, box[2] / 720, box[3] / 1280, box[4] / 720
					d.ext = { d.point[1] - x0, d.point[2] - y0, x1 - d.point[1], y1 - d.point[2] }
					list[#list + 1] = { x0, y0, x1, y1, math.max(z - VR.npc_bubble_forward, z * 0.3, 0.5),
						d.shift[1], d.shift[2] }
				end
			end
		end
	end
	table.sort(list, function(a, b) return a[5] < b[5] end)
	local args = {}
	for i = 1, math.min(#list, 8) do
		for _, v in ipairs(list[i]) do args[#args + 1] = v end
		if not S.logged_bubble then
			S.logged_bubble = true
			vr_log(string.format("npc bubble: %.3f,%.3f - %.3f,%.3f at %.1f m (shift %.3f,%.3f)", unpack(list[i])))
		end
	end
	vr_bubbles(unpack(args))
end

-- ---- the game's fade to black -------------------------------------------------
-- The fade is a black rectangle on the overlay; on the HUD panel it would be a
-- floating black panel. In stereo it is hidden and the VR view is darkened
-- instead (vr_frame's fade). Returns the fade (0..1) for this frame.
local function apply_fade(stereo)
	local f = S.fade
	if not (f and G("alive")(f.panel)) then return 0 end
	local want = stereo and 0 or f.alpha
	if f.shown ~= want then
		f.shown = want
		pcall(f.set, f.gui, f.panel, want)
	end
	return f.alpha
end

-- ---- stereo for other 3D scenes (menus, area map, minigame) -----------------
-- The game's camera for the scene is never changed (some are moved by the
-- engine itself, e.g. the minigame's). Its pose is read every frame and put on
-- our own left/right eye cameras, whose viewports replace the scene's viewport
-- while the viewport manager renders.

local function is_level_vp(vp)
	local cm = G("managers").camera
	local cams = cm and cm._cameras
	if not cams then return false end
	for _, c in pairs(cams) do
		if type(c) == "table" and c.vp == vp then return true end
	end
	return false
end

-- One pair per scene viewport: a viewport keeps its HDR eye adaptation, so a
-- pair reused for another scene starts with that scene's exposure (and adapts
-- not at all while the game is paused, e.g. the hacking minigame).
local function eye_pair(scene_vp)
	local pair = S.eyes_for[scene_vp]
	if pair then return pair end
	local function make(x)
		local cam = G("World"):create_camera()
		local vp = G("Application"):create_world_viewport(x, 0, 0.5, 1)
		vp:set_camera(cam)
		pcall(vp.set_listener_active, vp, false) -- sound stays with the game's camera
		S.eye_vps[vp] = true
		return { vp = vp, cam = cam }
	end
	pair = { l = make(0), r = make(0.5) }
	S.eyes_for[scene_vp] = pair
	vr_log("scene stereo: eye cameras created")
	return pair
end

local function is_eye_vp(vp)
	return S.eye_vps[vp] or false
end


-- Stereo starts once the cube is playable (its intro is shown flat).
local function hacking_ready(h)
	for _, list in ipairs({ h._updator or {}, h._add or {} }) do
		for k, v in pairs(list) do
			local name = type(k) == "number" and v or k
			if name == "update_controller" then return true end
		end
	end
	return false
end

local function end_scene(reason)
	if not scene then return end
	scene = nil
	vr_log("scene stereo off (" .. reason .. ")")
end

-- Game units per metre for the scene being shown.
local function scene_units_per_metre(sc, pos)
	local upm = VR.units_per_metre
	if sc.hack then
		-- the cube is big and far away: scale it to minigame_distance. The
		-- director keeps the camera radius * size * 0.65 from the centre.
		local h = sc.hack
		local ok, d, d0 = pcall(function()
			local c = h._game_center
			local dx, dy, dz = c.x - pos.x, c.y - pos.y, c.z - pos.z
			return math.sqrt(dx * dx + dy * dy + dz * dz), h._game_radius * h._size * 0.65
		end)
		if ok and d0 and d0 > 1 and not (d and d < 3 * d0) then d = d0 end -- camera not in place yet
		if ok and d and d > 1 then upm = d / VR.minigame_distance end
		sc.frames = (sc.frames or 0) + 1
		if sc.frames == 1 or sc.frames == 30 or sc.frames == 300 then
			vr_log(string.format("hacking: camera %s, distance to cube %s (expected %s), %.0f units/m",
				tostring(pos), tostring(d), tostring(d0), upm))
		end
	end
	return upm / VR.scene_scale
end

-- Put the head pose on top of the game camera's current pose, on both eyes.
local function scene_apply()
	local sc = scene
	if not sc then return false end
	local ok, rot, pos = pcall(function() return sc.cam:rotation(), sc.cam:position() end)
	if not (ok and rot and pos) then return false end
	if pos.x == 0 and pos.y == 0 and pos.z == 0 then return false end -- not placed yet
	local upm = scene_units_per_metre(sc, pos)
	local closer = S.scene_closer[sc.name] or VR.scene_closer[sc.name] or 0
	if closer ~= 0 then pos = pos - rot:z() * (closer * upm) end
	local erot, left, right, fov, aspect = eye_poses({ rot = rot, pos = pos }, upm)
	if not erot then return false end
	for _, e in ipairs({ { sc.eyes.l.cam, left }, { sc.eyes.r.cam, right } }) do
		raw_set(e[1], "set_rotation", erot)
		raw_set(e[1], "set_position", e[2])
		raw_set(e[1], "set_fov", fov)
		raw_set(e[1], "set_aspect_ratio", aspect)
	end
	-- Our viewports' directors have no camera of their own; the engine may use
	-- the director's position (e.g. for detail levels), so keep it at the eye.
	for _, e in ipairs({ sc.eyes.l, sc.eyes.r }) do
		local dok, derr = pcall(function() e.vp:director():position_as(e.cam) end)
		if not dok then log_once("director", "eye director position_as error:", tostring(derr)) end
	end
	sc.applied = true
	return true
end

-- Before the game renders: decide whether this frame shows a 3D scene in
-- stereo. Returns the function that undoes the viewport swap, or nil.
local function scene_stereo(vpm, level_on)
	if not (VR.stereo and VR.stereo_menus) or level_on or flat_menu_open() then
		end_scene(level_on and "level" or "not wanted")
		return nil
	end
	-- exactly one world viewport must be on screen
	local found, count = nil, 0
	for vp in pairs(vpm._vp_active or {}) do
		if not is_eye_vp(vp) then
			count = count + 1
			found = vp
		end
	end
	if count ~= 1 or is_level_vp(found) then
		end_scene(count == 0 and "no scene" or "level or several scenes")
		return nil
	end
	local cam = found:camera()
	if not cam then
		end_scene("viewport without camera")
		return nil
	end
	local _, _, _, _, _, _, _, _, _, _, _, _, _, _, tracking = vr_eyes()
	if not tracking then
		end_scene("no tracking")
		return nil
	end
	local kok, cam_id = pcall(cam.key, cam)
	if not kok or cam_id == nil then cam_id = cam end
	if scene and (scene.vp ~= found or scene.cam_id ~= cam_id) then end_scene("scene changed") end
	if scene and scene.hack and S.hack_flat then end_scene("F6") end
	if not scene then
		-- The level cameras are off screen but still the left/right eyes, and
		-- game code reads them: give them back the game's pose.
		if stereo_active then pcall(stop_stereo, G("managers").camera) end
		local hack = hacking_game()
		if hack and S.hack_flat then
			log_once("hack_flat_" .. tostring(found), "scene stereo: hacking shown flat (F6)")
			return nil
		end
		if hack and not hacking_ready(hack) then
			log_once("hack_wait_" .. tostring(found), "scene stereo: hacking intro shown flat")
			return nil
		end
		local name = hack and "hacking" or current_menu() or "world"
		scene = { vp = found, cam = cam, cam_id = cam_id, name = name, hack = hack, eyes = eye_pair(found) }
		vr_log("scene stereo on (" .. name .. ")")
		pcall(found.update, found)
	end
	local sc = scene
	-- copy the game camera's clip ranges (cheap; the game may change them)
	local rok, near, far = pcall(function() return cam:near_range(), cam:far_range() end)
	local range_note = rok and "yes" or "no: " .. tostring(near)
	if not rok or type(near) ~= "number" or type(far) ~= "number" then near, far = nil, nil end
	if sc.hack then -- the minigame sets these when it creates its camera
		near = near or sc.hack._init_near_range
		far = math.max(far or 0, sc.hack._init_far_range or 0)
	end
	if not sc.ranges_logged then
		sc.ranges_logged = true
		vr_log(string.format("scene %s: clip range %s - %s (read back: %s)", sc.name, tostring(near), tostring(far),
			range_note))
	end
	if near and far and far > 0 then
		for _, e in ipairs({ sc.eyes.l.cam, sc.eyes.r.cam }) do
			e:set_near_range(near)
			e:set_far_range(far)
		end
	end
	if not sc.applied then scene_apply() end -- normally done during the update
	sc.applied = false

	-- render our two viewports instead of the scene's
	local active, bg = vpm._vp_active, vpm._bg_active
	local new_active, new_bg = {}, {}
	for k, v in pairs(bg or {}) do new_bg[k] = v end
	new_active[sc.eyes.l.vp] = sc.eyes.l.vp
	new_active[sc.eyes.r.vp] = sc.eyes.r.vp
	local scene_bg = bg and bg[found]
	new_bg[sc.eyes.l.vp] = scene_bg
	new_bg[sc.eyes.r.vp] = scene_bg
	vpm._vp_active, vpm._bg_active = new_active, new_bg
	return function()
		vpm._vp_active, vpm._bg_active = active, bg
	end
end

-- ---- patching ---------------------------------------------------------------

local function patch(owner, name, label, make_wrapper)
	local original = owner[name]
	if type(original) ~= "function" then
		vr_log(label .. " not found - not patched")
		return false
	end
	if S.wrappers[original] then return true end
	local wrapper = make_wrapper(original)
	S.wrappers[wrapper] = true
	owner[name] = wrapper
	vr_log(label .. " patched")
	return true
end

-- Log menu and comm room steps (to see what happens where in VR).
local function patch_logging()
	local MenuManager = G("MenuManager")
	if MenuManager then
		patch(MenuManager, "open", "MenuManager.open", function(original)
			return function(self, name, ...)
				vr_log("menu open: " .. tostring(name))
				return original(self, name, ...)
			end
		end)
		patch(MenuManager, "close", "MenuManager.close", function(original)
			return function(self, ...)
				vr_log("menu close")
				return original(self, ...)
			end
		end)
	end
	local NoticeMenu = G("NoticeMenu")
	if NoticeMenu then
		patch(NoticeMenu, "open", "NoticeMenu.open", function(original)
			return function(self, ...)
				S.notices[self] = true
				vr_log("notice open")
				return original(self, ...)
			end
		end)
		patch(NoticeMenu, "close", "NoticeMenu.close", function(original)
			return function(self, ...)
				S.notices[self] = nil
				vr_log("notice close")
				return original(self, ...)
			end
		end)
	end
	local TransitionGuiFade = G("TransitionGuiFade")
	if TransitionGuiFade then
		-- remember the fade's level (see apply_fade)
		patch(TransitionGuiFade, "fade_objects", "TransitionGuiFade.fade_objects", function(original)
			return function(self, o, alpha, ...)
				if o ~= nil and o == self._fade_panel and type(alpha) == "number" then
					S.fade = { gui = self, panel = o, alpha = alpha, shown = alpha, set = original }
				end
				return original(self, o, alpha, ...)
			end
		end)
	end
	local NPCDialog = G("NPCDialog")
	if NPCDialog and VR.npc_bubbles_3d and VR.stereo then
		patch(NPCDialog, "update", "NPCDialog.update", function(original)
			return function(self, ...)
				S.npc_dialogs[self] = S.npc_dialogs[self] or {}
				S.npc_projecting = self
				local results = { pcall(original, self, ...) }
				S.npc_projecting = nil
				if not results[1] then G("error")(results[2], 0) end
				return unpack(results, 2)
			end
		end)
	end
	local MiniGameCube = G("MiniGameCube")
	-- Hacking minigame: its intro sends the cube ~500 m away (toward the red
	-- dot on the hack screen) and pulls it back. At 3840x2160 the pieces
	-- linked to it stay out there (an empty cube), so the cube stays put.
	if MiniGameCube and VR.hack_keep_cube then
		patch(MiniGameCube, "second_init", "MiniGameCube.second_init", function(original)
			return function(self, ...)
				local before = self._intro_timer
				local results = { original(self, ...) }
				if self._intro_timer ~= before and self._grid and self._game_center then
					local ok, err = pcall(function() self._grid:set_position(self._game_center) end)
					vr_log("hacking: cube kept in place" .. (ok and "" or (" - error " .. tostring(err))))
				end
				return unpack(results)
			end
		end)
	end
	-- Hacking minigame: the ring effect around the ball ('hack_circle', shows
	-- where it will go) is spawned once, by update_highlighting, in the frame
	-- stereo starts. Its effect file kills it if the engine thinks it is out of
	-- view when spawned (spawn_cull_policy="kill"), and that first one dies;
	-- one spawned a frame later lives. So a dead ring is spawned again.
	if MiniGameCube then
		local rings = setmetatable({}, { __mode = "k" }) -- game -> { id, frames, respawns }
		patch(MiniGameCube, "update_highlighting", "MiniGameCube.update_highlighting", function(original)
			return function(self, ...)
				local r = rings[self]
				if not r then
					r = { respawns = 0 }
					rings[self] = r
				end
				local id = self._arrow
				if id and id == r.id then
					r.frames = r.frames + 1
					-- alive() is false in the frame of the spawn even for a ring that lives
					if r.frames >= 2 and r.respawns < 5 then
						local em = G("World"):effect_manager()
						local ok, alive = pcall(em.alive, em, id)
						if ok and alive == false then
							r.respawns = r.respawns + 1
							self._arrow = nil -- update_highlighting spawns a new one
							vr_log(string.format("hacking: ring effect died at spawn, spawned again (%d, stereo %s)",
								r.respawns, tostring(scene ~= nil)))
						end
					end
				end
				local results = { original(self, ...) }
				if self._arrow and self._arrow ~= r.id then
					r.id, r.frames = self._arrow, 0
				end
				return unpack(results)
			end
		end)
	end
	local CommunicationMenu = G("CommunicationMenu")
	if CommunicationMenu then
		for _, name in ipairs({ "setup_select_screen", "setup_normal_comm_screen", "setup_comm_screen",
			"setup_hack_screen", "setup_hacking_game_screen", "successfull_hack", "failed_hack",
			"return_to_map", "close" }) do
			patch(CommunicationMenu, name, "CommunicationMenu." .. name, function(original)
				return function(self, ...)
					vr_log("comm: " .. name .. " (in_map " .. tostring(self._in_map) .. ")")
					return original(self, ...)
				end
			end)
		end
	end
end

-- Engine render settings; checked on every level load, applied only if they differ.
local function apply_render_settings()
	local rs = G("RenderSettings")
	if not rs then
		vr_log("render: RenderSettings missing")
		return
	end
	local function get(k)
		local ok, v = pcall(function() return rs[k] end)
		if ok then return v end
		return nil
	end
	local res = get("resolution")
	vr_log(string.format("render: resolution %s, fullscreen %s, anti_aliasing %s (%s), max_anisotropy %s",
		tostring(res), tostring(get("fullscreen")), tostring(get("anti_aliasing")), type(get("anti_aliasing")),
		tostring(get("max_anisotropy"))))
	local changed = false
	if VR.max_anisotropy and type(get("max_anisotropy")) == "number" and get("max_anisotropy") < VR.max_anisotropy then
		local ok, err = pcall(function() rs.max_anisotropy = VR.max_anisotropy end)
		if ok then changed = true else vr_log("render: max_anisotropy not set: " .. tostring(err)) end
	end
	local aa = get("anti_aliasing")
	if VR.anti_aliasing ~= nil then
		local want = VR.anti_aliasing
		if want == "auto" then
			if type(aa) == "boolean" then want = true
			elseif type(aa) == "number" then want = math.max(aa, 4)
			elseif type(aa) == "string" then want = "high" -- disabled / low / medium / high
			else want = nil end
		end
		if want ~= nil and want ~= aa then
			local ok, err = pcall(function() rs.anti_aliasing = want end)
			if ok then changed = true else vr_log("render: anti_aliasing not set: " .. tostring(err)) end
		end
	end
	if changed then
		local ok, err = pcall(function() G("Application"):apply_render_settings() end)
		vr_log(string.format("render: applied (anti_aliasing %s, max_anisotropy %s) %s", tostring(get("anti_aliasing")),
			tostring(get("max_anisotropy")), ok and "ok" or tostring(err)))
	end
end

local function patch_game()
	local CameraManager = G("CameraManager")
	if not CameraManager then return end
	stereo_active = false
	base = {}
	log_once("math", string.format("math: pi=%s cos(90)=%s -> %s", tostring(math.pi), tostring(math.cos(90)),
		math_degrees and "degrees" or "radians"))

	-- The game re-runs CameraManager.lua on level loads, which restores the
	-- original methods; patch() wraps whatever is there unless it is ours.
	patch(CameraManager, "update_cam_pos", "CameraManager.update_cam_pos", function(original)
		return function(self, cam, time, rel_time)
			local need_split = original(self, cam, time, rel_time)
			local ok, err = pcall(function()
				local c = self._cameras[cam]
				local rot, pos = game_camera_pose(self, c)
				base[cam] = { rot = rot, pos = pos }
				if cam == 1 then fresh = true end
				if VR.mono_head_tracking and not stereo_active and not flat_menu_open() then
					local yaw, pitch, roll, hx, hy, hz, valid = vr_head()
					if valid then
						local r, _, _, _, p = head_on_camera(base[cam], yaw, pitch, roll, hx, hy, hz)
						raw_set(c.cam, "set_rotation", r)
						raw_set(c.cam, "set_position", p)
					end
				end
			end)
			if not ok then log_once("cam", "update_cam_pos error:", tostring(err)) end
			return need_split
		end
	end)

	patch(CameraManager, "update_pos", "CameraManager.update_pos", function(original)
		return function(self, ...)
			local results = { original(self, ...) }
			if fresh then -- update_pos returns early until all camera targets have updated
				fresh = false
				local ok, err = pcall(apply_stereo, self)
				if not ok then
					log_once("stereo", "stereo error:", tostring(err))
					pcall(stop_stereo, self)
				end
			end
			return unpack(results)
		end
	end)

	patch(CameraManager, "get_screen_position", "CameraManager.get_screen_position", function(original)
		return function(self, pos, player, ...)
			if S.npc_projecting and stereo_active and pos and not self._split then
				local ok, res = pcall(npc_screen_position, S.npc_projecting, pos)
				if ok and res then return res end
				if not ok then log_once("npcpos", "npc bubble position error:", tostring(res)) end
			elseif stereo_active and pos and not self._split then
				local ok, res = pcall(hud_screen_position, self, pos)
				if ok and res then return res end
				if not ok then log_once("hudpos", "overlay position error:", tostring(res)) end
			end
			return original(self, pos, player, ...)
		end
	end)

	patch(CameraManager, "destroy", "CameraManager.destroy", function(original)
		return function(self, ...)
			pcall(stop_stereo, self)
			stereo_active = false
			return original(self, ...)
		end
	end)

	-- managers.viewport outlives level loads (this script does not), so its
	-- wrapper calls whatever the latest load of this script put in this global.
	-- Returns a function to call after the game has rendered (or nil).
	rawset(_G, "__bcrvr_on_render", function(vpm)
		local ok, level_on = pcall(level_stereo_on_screen, vpm)
		level_on = ok and level_on or false
		local sok, undo = pcall(scene_stereo, vpm, level_on)
		if not sok then
			log_once("scene", "scene stereo error:", tostring(undo))
			pcall(end_scene, "error")
			undo = nil
		end
		local stereo = level_on or undo ~= nil
		local fok, fade = pcall(apply_fade, stereo)
		if not fok then
			log_once("fade", "fade error:", tostring(fade))
			fade = 0
		end
		local bok, berr = pcall(send_bubbles)
		if not bok then log_once("bubbles", "npc bubble error:", tostring(berr)) end
		vr_frame(stereo, tan_h, tan_v, fade)
		return undo
	end)

	-- The game loads every script before it creates the managers, so the rest
	-- is hooked from CameraManager.update (every frame, also while paused).
	render_hooked = false
	local late_done = false
	local function late_hooks()
		if late_done then return end
		local m = G("managers")
		local vpm = m and m.viewport
		if not vpm then return end
		late_done = true
		render_hooked = patch(vpm, "render", "managers.viewport.render", function(original)
			return function(self, ...)
				local on_render = rawget(_G, "__bcrvr_on_render")
				local after = on_render and on_render(self)
				local results = { original(self, ...) }
				if after then after() end
				return unpack(results)
			end
		end)
		local lok, lerr = pcall(patch_logging)
		if not lok then vr_log("logging patch error:", tostring(lerr)) end
		local rok, rerr = pcall(apply_render_settings)
		if not rok then vr_log("render settings error:", tostring(rerr)) end
	end
	patch(CameraManager, "update", "CameraManager.update", function(original)
		return function(self, ...)
			if not late_done then
				local ok, err = pcall(late_hooks)
				if not ok then
					late_done = true
					vr_log("late hook error:", tostring(err))
				end
			end
			local results = { original(self, ...) }
			local kok, kerr = pcall(check_keys)
			if not kok then log_once("keys", "key check error:", tostring(kerr)) end
			if scene then
				-- the engine only updates the directors of viewports it renders,
				-- and the scene's viewport is swapped out for our eye viewports
				local uok, uerr = pcall(scene.vp.update, scene.vp)
				if not uok then log_once("vp_update", "scene viewport update error:", tostring(uerr)) end
			end
			if scene then
				local ok, err = pcall(scene_apply)
				if not ok then log_once("scene_apply", "scene apply error:", tostring(err)) end
			end
			return unpack(results)
		end
	end)
end

return function(...)
	local results = { original_chunk(...) }
	if not (pcall and vr_head and vr_eyes and vr_frame) then
		vr_log("vr_pcall/vr_head/vr_eyes/vr_frame missing - camera not patched")
		return unpack(results)
	end
	local ok, err = pcall(patch_game)
	if not ok then vr_log("patch error:", tostring(err)) end
	return unpack(results)
end
