-- patches.lua - engine crash/gameplay fixes via mixin
-- Addresses are preferred-image VAs (0x400000 base); mixin resolves
-- names and VAs.

const M = {}

const warn = wmtk.log.warn
const dbg = wmtk.log.debug
const NOP2 = "\x90\x90"

const applied = {}
local function already(name)
	return applied[name]
end
local function mark(name)
	applied[name] = true
end

-- Permanent byte patch with expect-bytes guard
local function byte_patch(name, sites)
	if already(name) then
		return true
	end
	for _, site in ipairs(sites) do
		const addr, expect, repl = site[1], site[2], site[3]
		if !mixin.bytes(addr, expect, repl) then
			warn("%sfix: bad site or write failed at 0x%X", name, addr)
			return false
		end
		dbg("%sfix: patched site=0x%X", name, addr)
	end
	mark(name)
	return true
end

local function ok(name, id)
	if id == nil || id < 0 then
		warn("%sfix: mixin install failed", name)
		return false
	end
	mark(name)
	dbg("%sfix: mixin id=%s applied", name, tostring(id))
	return true
end

-- Shared panel state (p2panel block; offsets local to coop)
const panel_blk = wmtk.state_block("p2panel", 64)
const pget = |off| -> wmtk.mem.read_u8(panel_blk + off)
local function pset(off, v)
	wmtk.mem.write_u8(panel_blk + off, v)
end
const read_ptr = |a| -> wmtk.mem.read_ptr(a)
const clamp3 = |v| -> v <= 3 ? v : 0

local function get_main_player(slot)
	return wmtk.call(wmtk.fns.ScriptManager_G.GetMainPlayer, slot)
end
local function get_nb_player()
	return wmtk.call(wmtk.fns.ScriptManager_G.GetNbPlayer)
end
-- Cached MP flag (refreshed in on_frame): coop callbacks gate on this
-- so single-player takes the native path with no per-call engine query
local IS_MP = false
local function get_handle_value(obj)
	if obj == 0 || obj == nil then
		return 0
	end
	const hp = wmtk.call_thiscall(wmtk.fns.BaseObject_Z.GetHandle, obj)
	return hp != 0 ? (read_ptr(hp) ?? 0) : 0
end

-- Per-template panel owner table: entry stride 16 (+0 template, +4 volume,
-- +8 owner, +9 saved, +10 active, +12 seq); header at +512 pending volume/
-- owner/valid, seq at +520
const own_blk = wmtk.state_block("p2owner", 1024)
const OWN_SLOTS = 32
const OWN_SZ = 16
const OWN_HDR = 512
const OWN_HDR_SEQ = OWN_HDR + 8
const own_u32 = |a| -> wmtk.mem.read_u32(a)
const own_u8 = |a| -> wmtk.mem.read_u8(a)
const own_write_u32 = |a, v| -> wmtk.mem.write_u32(a, v)
const own_write_u8 = |a, v| -> wmtk.mem.write_u8(a, v)
const own_base = |i| -> own_blk + i * OWN_SZ

local function own_find_by_tpl(tpl)
	if tpl == 0 then
		return nil
	end
	for i = 0, OWN_SLOTS - 1 do
		const b = own_base(i)
		if own_u32(b) == tpl then
			return b
		end
	end
	return nil
end

local function own_find_by_vol(vol)
	if vol == 0 then
		return nil
	end
	for i = 0, OWN_SLOTS - 1 do
		const b = own_base(i)
		if own_u32(b + 4) == vol then
			return b
		end
	end
	return nil
end

local function own_alloc()
	local inactive = nil
	for i = 0, OWN_SLOTS - 1 do
		const b = own_base(i)
		if own_u32(b) == 0 && own_u32(b + 4) == 0 then
			return b
		end
		if inactive == nil && own_u8(b + 10) == 0 then
			inactive = b
		end
	end
	return inactive ?? own_base(0)
end

local function own_next_seq()
	const s = own_u32(own_blk + OWN_HDR_SEQ) + 1
	own_write_u32(own_blk + OWN_HDR_SEQ, s)
	return s
end

local function own_store(b, tpl, vol, owner, saved, active)
	own_write_u32(b, tpl)
	own_write_u32(b + 4, vol)
	own_write_u8(b + 8, owner)
	own_write_u8(b + 9, saved)
	own_write_u8(b + 10, active ? 1 : 0)
	own_write_u32(b + 12, own_next_seq())
end

local function own_claim_volume(vol, owner)
	local b = own_find_by_vol(vol)
	const tpl = b != nil ? own_u32(b) : 0
	if b == nil then
		b = own_alloc()
	end
	own_store(b, tpl, vol, owner, owner, true)
	own_write_u32(own_blk + OWN_HDR, vol)
	own_write_u8(own_blk + OWN_HDR + 4, owner)
	own_write_u8(own_blk + OWN_HDR + 5, 1)
end

local function own_evict_dupes(tpl, vol, keep)
	for i = 0, OWN_SLOTS - 1 do
		const b = own_base(i)
		if b == keep then
			continue
		end
		const t = own_u32(b)
		const v = own_u32(b + 4)
		if (tpl != 0 && t == tpl) || (vol != 0 && v == vol) then
			own_store(b, 0, 0, 0, 0, false)
		end
	end
end

local function own_claim_template(tpl)
	const vol = own_u32(tpl + 0x1c)
	const pvalid = own_u8(own_blk + OWN_HDR + 5) != 0
	const pvol = own_u32(own_blk + OWN_HDR)
	const powner = own_u8(own_blk + OWN_HDR + 4)
	local b = nil
	if pvalid then
		b = own_find_by_vol(pvol)
	end
	if b == nil then
		b = own_find_by_vol(vol) ?? own_find_by_tpl(tpl)
	end
	if b != nil then
		own_evict_dupes(tpl, vol, b)
		own_write_u32(b, tpl)
		if vol != 0 then
			own_write_u32(b + 4, vol)
		end
		own_write_u8(b + 10, 1)
	elseif pvalid then
		b = own_alloc()
		own_evict_dupes(tpl, vol, b)
		own_store(b, tpl, vol, powner, powner, true)
	else
		return
	end
	if pvalid then
		own_write_u8(own_blk + OWN_HDR + 5, 0)
	end
end

local function own_owner_entry(tpl, vol)
	local b = nil
	if tpl != nil && tpl != 0 then
		b = own_find_by_tpl(tpl)
	end
	if b == nil && vol != nil && vol != 0 then
		b = own_find_by_vol(vol)
	end
	if b == nil then
		return nil
	end
	return own_u8(b + 8)
end

local function owner_of_template(tpl)
	local owner = own_owner_entry(tpl, nil)
	if owner == nil && tpl != nil && tpl != 0 then
		owner = own_owner_entry(nil, own_u32(tpl + 0x1c))
	end
	if owner == nil then
		return 0
	end
	return clamp3(owner)
end

local function owner_refresh_global()
	local best_seq = 0
	local best_owner = nil
	for i = 0, OWN_SLOTS - 1 do
		const b = own_base(i)
		if own_u8(b + 10) == 0 then
			continue
		end
		const s = own_u32(b + 12)
		if best_owner == nil || s > best_seq then
			best_seq = s
			best_owner = own_u8(b + 8)
		end
	end
	pset(0, best_owner != nil ? clamp3(best_owner) : 0)
	pset(2, best_owner != nil ? 1 : 0)
end

M.gwant_addr = panel_blk -- probe compat
M.owner_addr = own_blk -- probe compat

-- Resolve a handle-storage pointer to its object (GetPtr, this=gData)
const resolve_handle = |handle_ptr| -> wmtk.call(wmtk.fns.HandleManager_Z.GetPtr, handle_ptr)

-- Entering-pawn index from &handle storage (nil when not a player pawn)
local function pawn_idx(handle_ptr)
	const pawn = resolve_handle(handle_ptr)
	if pawn == 0 then
		return nil
	end
	if (wmtk.mem.read_u32(pawn + 0x5c) & 8) == 0 then
		return nil
	end
	const idx = wmtk.mem.read_u32(pawn + 0x128)
	if idx > 3 then
		return nil
	end
	return idx
end

-- Player dialog2: mid+0xf8 igp handle -> [[igp+0x9c]+8]
local function dialog2(i)
	const mid = get_main_player(i)
	if mid == 0 then
		return 0
	end
	const igp = resolve_handle(mid + 0xf8)
	if igp == 0 then
		return 0
	end
	const arr = read_ptr(igp + 0x9c)
	if arr == 0 then
		return 0
	end
	return read_ptr(arr + 8)
end

local function clear_camobj(cam)
	wmtk.mem.write_u32(cam + 0xd4, 0xd)
	wmtk.mem.write_u32(cam + 0xd8, 0)
	wmtk.mem.write_u8(cam + 0xdc, 0)
	wmtk.mem.write_u32(cam + 0x4e0, 0)
	wmtk.mem.write_u32(cam + 0x4e4, 0)
	wmtk.mem.write_u32(cam + 0x4ec, 0)
end

-- Pick cameras[] cell: holder eax -> cell=[eax+4] (&cameras[0]);
-- slot cell when want>0 and its handle is live, else original cell
local function cam_cell(holder, want)
	if holder < 0x10000 then
		return nil
	end
	const cell = read_ptr(holder + 4)
	if want == nil then
		want = pget(0)
	end
	want = clamp3(want)
	if want > 0 && cell != 0 && read_ptr(cell + want * 4) != 0 then
		return cell + want * 4
	end
	return cell
end

-- SoundManager_Z::vfunc_6: null voice object deref; jump to not-found path
function M.sound()
	local SOUND_NOT_FOUND = 0x479a03 -- vfunc_6 not-found branch
	const id = mixin.inject(wmtk.fns.SoundManager_Z.vfunc_6, {
		at = "addr", redirect = true,
		addr = 0x135,
		expect = "mov ecx, [esp + 0xc]; mov edx, [esi + 0x130]",
		locals = {
			sound_mgr = { reg = "esi", type = "ptr" },
			lookup_arg = { reg = "ecx", type = "ptr" },
			voices = { reg = "edx", type = "ptr" },
			voice = { stack = "esp+0xC", type = "ptr" },
		},
	}, function(ctx)
		ctx.lookup_arg = ctx.voice
		ctx.voices = read_ptr(ctx.sound_mgr + 0x130)
	end)
	if !ok("sound", id) then
		return false
	end
	return ok("sound-guard", mixin.guard(wmtk.fns.SoundManager_Z.vfunc_6, {
		at = "addr", redirect = true,
		addr = 0x135,
		expect = "mov ecx, [esp + 0xc]; mov edx, [esi + 0x130]",
		locals = { sound_mgr = { reg = "esi", type = "ptr" } },
	},
	{ sound_mgr = { cmp = mixin.cmp.gt, value = 0, addr = SOUND_NOT_FOUND } }))
end

-- CameraStream_Z::vfunc_13: null follow-target deref; early return
function M.camera()
	const CAMERA_EARLY_RETURN = 0x4f6cbc
	return ok(
		"camera",
		mixin.guard(wmtk.fns.CameraStream_Z.vfunc_13, {
			at = "inst",
			target = "mov eax, [eax + 0x78]",
			expect = "mov eax, [eax + 0x78]; mov ecx, [eax + 0x30]; mov edx, [eax + 0x34]; mov eax, [eax + 0x38]",
			locals = {
				target = { reg = "eax", type = "ptr" },
				_x = { reg = "ecx", type = "ptr" },
				_y = { reg = "edx", type = "ptr" },
			},
		},
		{ target = { cmp = mixin.cmp.gt, value = 0, addr = CAMERA_EARLY_RETURN } })
	)
end

-- DummyGenerator_G::vfunc_13: camera-0-only enemy generator visibility;
-- C handler checks remaining player cameras and writes chosen camera data
function M.dummygen()
	if already("dummygen") then
		return true
	end
	local id = mixin.inject_c(wmtk.fns.DummyGenerator_G.vfunc_13, {
		at = "addr", redirect = true,
		addr = 0x186,
		expect = "mov edx, [edi + 0x30]; mov esi, [edx + ebp*4]",
	}, "dummygen_vis")
	if id == nil || id < 0 then
		warn("dummygenfix: mixin install failed")
		return false
	end
	-- camera-0 node null guard before native [eax+0x130] deref
	const guard = mixin.inject_c(wmtk.fns.DummyGenerator_G.vfunc_13, {
		at = "addr", redirect = true,
		addr = 0x120,
		expect = "mov eax, [eax + 0x130]",
	}, "dummygen_cam0_node")
	if guard == nil || guard < 0 then
		warn("dummygenfix: camera node guard install failed")
		return false
	end
	mark("dummygen")
	dbg("dummygenfix: mixins applied")
	return true
end

-- Minimap/full-map per-player rendering: native active MapVolume and
-- stored markers are slot-0 only. C handlers set the wrapper owner slot
-- (volume lookup), mirror slot-0 stored markers onto other wrappers and
-- draw slots 1..nb-1 player markers; native slot-0 paths then PASS.
function M.minimap()
	if already("minimap") then
		return true
	end
	local OWN_MARKER_DRAW = 0x739740 -- minimap own-player marker draw
	local MARKER_LIST_DRAW = 0x739800 -- stored marker list draw
	local MARKER_DRAW = 0x739530 -- single marker draw
	local MAP_UPDATE = 0x739130 -- map background/volume update
	local ACTIVE_VOLUME = 0x6cbb30 -- active MapVolume for player slot in ecx
	const hooks = {
		{
			-- sub_630500 branch A: offset marker rect to owner viewport x
			-- (must install before MARKER_DRAW head hook patches entry)
			fn = MARKER_DRAW,
			spec = {
				at = "call",
				target = 0x630500,
				nth = 0,
			},
			handler = "minimap_branch_a_offset",
		},
		{
			fn = OWN_MARKER_DRAW,
			spec = {
				at = "head",
				expect = "sub esp, 0x58; push esi; push edi; mov edi, ecx",
				ret = "void",
				stack_bytes = 8,
			},
			handler = "minimap_other",
		},
		{
			fn = MARKER_LIST_DRAW,
			spec = {
				at = "head",
				expect = "push esi; mov esi, ecx; mov eax, [esi + 0x4]",
				ret = "void",
				stack_bytes = 8,
			},
			handler = "minimap_mirror",
		},
		{
			fn = MARKER_DRAW,
			spec = {
				at = "head",
				expect = "sub esp, 0x164; push esi; mov esi, ecx",
				ret = "void",
				stack_bytes = 12,
			},
			handler = "minimap_owner_set_arg",
		},
		{
			-- sub_630500 viewport transform: select owner viewport for markers
			fn = 0x630500,
			spec = {
				at = "addr",
				redirect = true,
				addr = 0x4e9,
				expect = "mov edi, [0x92e73c]",
			},
			handler = "minimap_vp_site1",
		},
		{
			fn = 0x630500,
			spec = {
				at = "addr",
				redirect = true,
				addr = 0x17f5,
				expect = "mov esi, [0x92e73c]",
			},
			handler = "minimap_vp_site2",
		},
		{
			fn = MAP_UPDATE,
			spec = {
				at = "head",
				expect = "mov eax, [ecx]; mov edx, [eax]; sub esp, 0x14",
				ret = "void",
			},
			handler = "minimap_owner_set_wrapper",
		},
		{
			fn = ACTIVE_VOLUME,
			spec = {
				at = "head",
				expect = "push esi; mov esi, [0x8d0d74]; shr esi, 0x0e",
				ret = "ptr",
			},
			handler = "minimap_active_volume",
		},
	}
	for _, hook in ipairs(hooks) do
		const id = mixin.inject_c(hook.fn, hook.spec, hook.handler)
		if id == nil || id < 0 then
			warn("minimapfix: mixin install failed (%s)", hook.handler)
			return false
		end
	end
	mark("minimap")
	dbg("minimapfix: mixins applied")
	return true
end

-- Gameclip camera-user iterator: null target entry gets a zeroed record
function M.gameclip()
	local GAMECLIP_ITER = 0x4f32b0 -- ObjectsGameClip camera-user iterator
	local GAMECLIP_LOOP = 0x4f3388 -- loop condition
	local zeros = mixin.alloc(64)
	-- Guard eq 0: callback (zero-record path) runs only on null user;
	-- valid path skips fn and cave replays stolen target read natively
	return ok(
		"gameclip",
		mixin.guard(GAMECLIP_ITER, {
			at = "addr",
			addr = 0x7d,
			expect = "mov eax, [esi + 0x130]",
			locals = {
				camera_user = { reg = "esi", type = "ptr" },
				index = { reg = "ebx", type = "i32" },
				record = { reg = "edx", type = "ptr" },
			},
		},
		{ camera_user = { cmp = mixin.cmp.eq, value = 0 } },
		function(ctx)
			const record = ctx.record
			wmtk.mem.write_ptr(record - 4, zeros)
			wmtk.mem.write_ptr(record, zeros)
			wmtk.mem.write_ptr(record + 4, 0)
			ctx.index += 1
			ctx.record += 0xc
			ctx:exit(GAMECLIP_LOOP)
		end)
	)
end

-- Dialog_LaserGauge::SetValue: null `this` deref; return immediately
function M.mission()
	return ok(
		"mission",
		mixin.guard(wmtk.fns.Dialog_LaserGauge.SetValue, {
			at = "head",
			expect = "push esi; mov esi, ecx; mov ecx, [esi + 0xac]",
			ret = "void",
			stack_bytes = 8,
		},
		{ this = { type = "ptr", cmp = mixin.cmp.gt, value = 0, exit = true } })
	)
end

-- Copy-10-dwords widget helper: skip on null source or low dst
function M.copyblock()
	local COPY_BLOCK_HELPER = 0x704e30 -- shared 10-dword widget copy
	return ok(
		"copyblock",
		mixin.guard(COPY_BLOCK_HELPER, {
			at = "head",
			expect = "mov eax, [esp + 4]; push esi; push edi; lea esi, [ecx + 4]",
			ret = "void",
			stack_bytes = 4,
		},
		{
			this = { type = "ptr", cmp = mixin.cmp.ge, value = 0x10000, exit = true },
			dst = { type = "ptr", idx = 0, cmp = mixin.cmp.ge, value = 0x10000, exit = true },
		})
	)
end

-- Handle+0x54 resolve: null handle-table result deref; jump to not-found path
function M.handle130()
	local HANDLE_LOOKUP_FN = 0x6cbed0 -- resolve this+0x54 handle, return field
	local HANDLE_NOT_FOUND = 0x6cbf02 -- not-found epilogue
	const id = mixin.inject(HANDLE_LOOKUP_FN, {
		at = "addr", redirect = true,
		addr = 0xf,
		expect = "mov eax, [eax + 0x130]",
		locals = { obj = { reg = "eax", type = "ptr" } },
	}, function(ctx)
		ctx.obj = read_ptr(ctx.obj + 0x130)
	end)
	if !ok("handle130", id) then
		return false
	end
	return ok("handle130-guard", mixin.guard(HANDLE_LOOKUP_FN, {
		at = "addr", redirect = true,
		addr = 0xf,
		expect = "mov eax, [eax + 0x130]",
		locals = { obj = { reg = "eax", type = "ptr" } },
	},
	{ obj = { cmp = mixin.cmp.gt, value = 0, addr = HANDLE_NOT_FOUND } }))
end

-- FPV entry gates: GetNbPlayer()==1 check before dyn state 0xc
function M.fpv()
	return byte_patch("fpv", {
		{ 0x5fe6a1, "jne 0x5fe6cf", NOP2 },
		{ 0x608820, "jne 0x60884d", NOP2 },
	})
end

-- Mission template prune: keep non-global templates in multiplayer
function M.missiontemplates()
	return byte_patch("missiontemplates", {
		{ 0x6d3eeb, "jle 0x6d3efa", "\xEB\x0D" },
	})
end

-- Damage gates: remove multiplayer single-player checks
function M.health()
	return byte_patch("health", {
		{ 0x60d2ee, "je 0x60d30a", NOP2 },
		{ 0x604028, "je 0x60403a", NOP2 },
	})
end

-- NRJ wrappers: share slot-0 pool in multiplayer
function M.nrjshared()
	const ZERO_EAX_NOP2 = "\x31\xC0\x90\x90"
	return byte_patch("nrjshared", {
		{ 0x6b949c, "mov eax, [esp + 0xc]", ZERO_EAX_NOP2 },
		{ 0x6b9657, "mov eax, [esp + 8]", ZERO_EAX_NOP2 },
		{ 0x6b968b, "mov eax, [esp + 8]", ZERO_EAX_NOP2 },
	})
end

-- NRJ HUD: broadcast shared count to every player's dialog2
function M.nrjhud()
	local busy = false
	return ok(
		"nrjhud",
		mixin.inject(wmtk.fns.Dialog_Collect.SetValCollected, {
			at = "head",
			ret = "void",
			args = {
				_ = { type = "i32", idx = 0 },
				step = { type = "i32", idx = 1 },
				total = { type = "u32", idx = 2 },
			},
		}, function(ctx)
			if !IS_MP || busy then
				return
			end
			const nb = math.min(4, get_nb_player())
			const dialogs = {}
			local mine = false
			for i = 0, nb - 1 do
				dialogs[i] = dialog2(i)
				if dialogs[i] == ctx.this then
					mine = true
				end
			end
			if !mine then
				return
			end
			const shared = wmtk.call(wmtk.fns.ScriptManager_G.GetNRJChargeCount, { conv = "thiscall" }, 0)
			busy = true
			for i = 0, nb - 1 do
				const d = dialogs[i]
				if d != 0 && d != ctx.this then
					wmtk.call(wmtk.fns.Dialog_Collect.SetValCollected, d, shared, ctx.step, ctx.total)
				end
			end
			busy = false
		end)
	)
end

-- AllBreak vfunc_84: keep broken crate state in multiplayer
function M.allbreak()
	local ALLBREAK_STUB_EXIT = 0x702165 -- ret 4 at stub tail
	return ok(
		"allbreak",
		mixin.inject(wmtk.fns.Mission_AllBreak.vfunc_84, {
			at = "addr", redirect = true,
			expect = "call 0x701f10",
		}, function(ctx)
			if IS_MP then
				ctx:exit(ALLBREAK_STUB_EXIT)
				return
			end
			wmtk.call_thiscall(wmtk.fns.Mission_AllBreak.ResetBrokenCrates, { this = ctx.this })
		end)
	)
end

-- P2 panels: per-template owner attribution + GetMainPlayer bind redirect,
-- input index, camera routing and exit cleanup fixes
function M.p2panels()
	if already("p2panels") then
		return true
	end

	local PAWN_INPUT_EAX = "mov eax, [eax + 0xf4]"
	local PAWN_INPUT_ECX = "mov ecx, [esi + 0xf4]"
	local CAM_LOAD_CELL_EXPECT = "mov eax, [eax + 0x118]"
	local WORLD_VP_HEAD = "mov eax, [0x92e740]; push ebx"
	local SET_FIX_CAMERA_EXIT = 0x6d9b5c -- SetFixCamera early exit
	local CAM_CELL_HOOKS = {
		holder = { reg = "eax", type = "ptr" },
		tmpl = { reg = "esi", type = "ptr" },
	}
	local P2_CLEAR_INPUTS = 0x6d9090 -- clear player input block for slot arg
	local P2_EXIT_CLEANUP = 0x6e3a50 -- minigame exit cleanup

	-- (a) slot42 store: stack arg0 = &entering handle
	mixin.inject(wmtk.fns.MissionVolumeAgent_G.RestartMission, {
		at = "head",
		expect = "push esi; push edi; mov edi, [esp + 0xc]",
		ret = "void",
		args = { handle_ptr = { type = "ptr", idx = 0 } },
	}, function(ctx)
		if !IS_MP then
			return
		end
		const idx = pawn_idx(ctx.handle_ptr)
		if idx == nil then
			return
		end
		pset(0, idx) -- want: legacy fallback
		pset(1, idx) -- saved: survives want clear for UnSetUpHUD binds
		pset(2, 1) -- slot42-fired flag
		own_claim_volume(ctx.this, idx)
	end)

	-- (a2) bind triggering template to volume owner before setup GMP calls
	mixin.inject(wmtk.fns.Mission_MiniGame.SetUpMission, {
		at = "head",
		expect = "push esi; mov esi, ecx; mov ecx, [0x92e74c]",
		ret = "void",
	}, function(ctx)
		if IS_MP then
			own_claim_template(ctx.this)
		end
	end)

	-- Keep owner-attributed minigame wins from returning after win animation
	local success_gate = mixin.inject_c(wmtk.fns.MissionTemplate_G.MissionSuccess, {
		at = "addr", redirect = true,
		addr = 0x250,
		expect = "cmp [esi + 0x40], 0x29; jnz 0x6d7824",
	}, "minigame_success_gate")
	if success_gate == nil || success_gate < 0 then
		warn("p2panels: minigame success gate install failed")
		return false
	end

	-- (b) GetMainPlayer binds redirected at call sites (C++ handler keys
	-- on cont = call+5). Entries are { host VA, nth GetMainPlayer direct
	-- call in host } per bind site (RA in comment); "anchored" rows use
	-- the call insn itself as host (nth=0) where the containing-function
	-- CFG scan cannot reach the site (kuna gap/switch path). Generated by
	-- .decomp/scripts/gen_gmp_bind_sites.py from the C++ RA lists
	local GMP_BIND_SITES = {
	-- want
	{ 0x6d6a70, 0 }, -- ra 0x6d6aa1 MissionTemplate_G::SetUpMission
	{ 0x6d9a11, 0 }, -- ra 0x6d9a16 anchored at site
	{ 0x6d9a86, 0 }, -- ra 0x6d9a8b anchored at site
	{ 0x6dd0c0, 0 }, -- ra 0x6dd0e3 Mission_Global::vfunc_2
	{ 0x6e3610, 0 }, -- ra 0x6e3628 Mission_Frog::vfunc_32
	{ 0x6e38cb, 0 }, -- ra 0x6e38d0 anchored at site
	{ 0x6e3a60, 0 }, -- ra 0x6e3a65 anchored at site
	{ 0x6e7dab, 0 }, -- ra 0x6e7db0 anchored at site
	{ 0x6eb470, 0 }, -- ra 0x6eb4e1 Mission_Machine_G::SetUpMission
	{ 0x6ebf5d, 0 }, -- ra 0x6ebf62 anchored at site
	{ 0x6ec01c, 0 }, -- ra 0x6ec021 anchored at site
	{ 0x6ec8a0, 0 }, -- ra 0x6ec8c1 Mission_Checkerboard::RoundLost
	{ 0x6ed330, 0 }, -- ra 0x6ed347 Mission_Example::GenerateRandomCode
	{ 0x6ed991, 0 }, -- ra 0x6ed996 anchored at site
	{ 0x6f08b0, 0 }, -- ra 0x6f08c7 Mission_Simon::AfterPreparing
	{ 0x6f19f0, 0 }, -- ra 0x6f1a07 Mission_SquareShooting::AfterPreparing
	{ 0x6f1a79, 0 }, -- ra 0x6f1a7e anchored at site
	{ 0x6fee00, 0 }, -- ra 0x6fee23 Mission_Switch::UpdateRunning
	{ 0x700350, 0 }, -- ra 0x7003a4 Mission_Buyable::EndGameActivation
	{ 0x700b40, 0 }, -- ra 0x700c07 Mission_Buyable::UpdateWaiting
	-- saved
	{ 0x6e3aea, 0 }, -- ra 0x6e3aef anchored at site
	{ 0x6e3b00, 0 }, -- ra 0x6e3b05 anchored at site
	{ 0x6e3b3a, 0 }, -- ra 0x6e3b3f anchored at site
	-- rtc
	{ 0x694c9d, 0 }, -- ra 0x694ca7 
	{ 0x695ad1, 0 }, -- ra 0x695ad6 anchored at site
	{ 0x696c85, 0 }, -- ra 0x696c8a anchored at site
	{ 0x696e8c, 0 }, -- ra 0x696e91 anchored at site
	{ 0x6999eb, 0 }, -- ra 0x6999f0 anchored at site
	{ 0x699a27, 0 }, -- ra 0x699a2c anchored at site
	{ 0x699b8c, 0 }, -- ra 0x699b91 anchored at site
	{ 0x69b5e2, 0 }, -- ra 0x69b5e7 anchored at site
	{ 0x69b644, 0 }, -- ra 0x69b649 anchored at site
	{ 0x69b6a2, 0 }, -- ra 0x69b6a7 anchored at site
	{ 0x69c97c, 0 }, -- ra 0x69c981 anchored at site
	{ 0x69c99f, 0 }, -- ra 0x69c9a4 anchored at site
	{ 0x69d460, 0 }, -- ra 0x69d4a2 RtcScripted_G::Update
	{ 0x69ec81, 0 }, -- ra 0x69ec86 anchored at site
	-- enemy
	{ 0x5f7708, 0 }, -- ra 0x5f770d anchored at site
	{ 0x5f83d2, 0 }, -- ra 0x5f83d7 anchored at site
	{ 0x5f8850, 0 }, -- ra 0x5f88ec COM_Class_SplineGoNear::Update
	{ 0x5f8a80, 0 }, -- ra 0x5f8b1c COM_Class_SplineGoFar::Update
	{ 0x5f9180, 0 }, -- ra 0x5f926a COM_Class_MaillageDummy::Update
	{ 0x5f9380, 0 }, -- ra 0x5f93c2 COM_Class_MovedByPlayer::Update
	{ 0x5f9530, 0 }, -- ra 0x5f955a COM_Class_FlyCharge::Update
	{ 0x616330, 0 }, -- ra 0x616341 Enemies_G::AttackForbidden
	{ 0x616526, 0 }, -- ra 0x61652b anchored at site
	{ 0x61655c, 0 }, -- ra 0x616561 anchored at site
	{ 0x616590, 0 }, -- ra 0x6165a2 Enemies_G::SetupAttackParams
	{ 0x616660, 0 }, -- ra 0x616670 Enemies_G::TargetsCubes
	{ 0x6166c2, 0 }, -- ra 0x6166c7 anchored at site
	{ 0x617627, 0 }, -- ra 0x61762c anchored at site
	{ 0x6180c7, 0 }, -- ra 0x6180cc anchored at site
	{ 0x61830a, 0 }, -- ra 0x61830f anchored at site
	{ 0x61900b, 0 }, -- ra 0x619010 anchored at site
	{ 0x6191a1, 0 }, -- ra 0x6191a6 anchored at site
	{ 0x619228, 0 }, -- ra 0x61922d anchored at site
	{ 0x619550, 0 }, -- ra 0x619597 EnemiesStates::UpdateWaitMove
	{ 0x619e80, 0 }, -- ra 0x61a079 EnemiesStates::FirstFrameInState
	{ 0x61a940, 0 }, -- ra 0x61a953 EnemiesStates::CanDetectPlayer
	{ 0x61aa90, 0 }, -- ra 0x61aaf0 EnemiesStates::SetPlayerDetected
	{ 0x61abef, 0 }, -- ra 0x61abf4 anchored at site
	{ 0x61addf, 0 }, -- ra 0x61ade4 anchored at site
	{ 0x61af07, 0 }, -- ra 0x61af0c anchored at site
	{ 0x61b5f5, 0 }, -- ra 0x61b5fa anchored at site
	{ 0x61bab0, 0 }, -- ra 0x61bab5 anchored at site
	{ 0x61bc7f, 0 }, -- ra 0x61bc84 anchored at site
	{ 0x61c260, 0 }, -- ra 0x61c27b COM_Class_Gopher::DetectionTimer
	{ 0x61c570, 0 }, -- ra 0x61c5c7 COM_Class_Gopher::Update
	{ 0x61cc30, 0 }, -- ra 0x61cc73 COM_Class_Mo::Update
	{ 0x61ce60, 0 }, -- ra 0x61ce7a COM_Class_MouseBot::DetectionTimer
	{ 0x61cef0, 0 }, -- ra 0x61d0eb COM_Class_MouseBot::Update
	{ 0x61d350, 0 }, -- ra 0x61d448 COM_Class_Satellite::Update
	{ 0x61deb3, 0 }, -- ra 0x61deb8 anchored at site
	{ 0x61e180, 0 }, -- ra 0x61e1bd COM_Class_Scope::Update
	{ 0x61f00f, 0 }, -- ra 0x61f014 anchored at site
	{ 0x61f820, 0 }, -- ra 0x61f863 COM_Class_Steward::Update
	{ 0x6202d0, 0 }, -- ra 0x6202f3 COM_Class_DefibBot::Update
	{ 0x620360, 0 }, -- ra 0x620390 COM_Class_LightBot::Update
	{ 0x6205b0, 0 }, -- ra 0x6205f8 COM_Class_MassageBot::Update
	{ 0x620a90, 0 }, -- ra 0x620a95 anchored at site
	{ 0x620b7d, 0 }, -- ra 0x620b82 anchored at site
	{ 0x620c30, 0 }, -- ra 0x620c35 anchored at site
	{ 0x6211c4, 0 }, -- ra 0x6211c9 anchored at site
	{ 0x621220, 0 }, -- ra 0x621269 COM_Class_UmbrellaBot::Update
	{ 0x6213c0, 0 }, -- ra 0x6213ea COM_Class_VacuumBot::Update
	{ 0x621c60, 0 }, -- ra 0x621d4c CS_Class_SPLINEAPPEAR::Update
	{ 0x622480, 0 }, -- ra 0x6224cb CS_Class_TAKECUBEANDTHROW::Update
	{ 0x622bf0, 0 }, -- ra 0x622c19 CS_Class_ELEC::Update
	{ 0x622d20, 0 }, -- ra 0x622d38 CS_Class_ELEC::MessageEvent
	{ 0x623c10, 0 }, -- ra 0x623c31 CS_Class_CREATECUBE::vfunc_11
	-- leveltrans
	{ 0x6c5100, 0 }, -- ra 0x6c51c1 ChangeLevelVolumeAgent_G::Entering
	}
	for _, s in ipairs(GMP_BIND_SITES) do
		const id = mixin.inject_c(s[1], {
			at = "call",
			target = wmtk.fns.ScriptManager_G.GetMainPlayer,
			nth = s[2],
		}, "gmp_bind")
		if id == nil || id < 0 then
			warn(string.format("p2panels: gmp_bind site install failed host=0x%x nth=%d", s[1], s[2]))
		end
	end

	-- Capture current mission template for whitelisted GetMainPlayer sites
	mixin.inject_c(wmtk.fns.Mission_MiniGame.vfunc_32, { -- SetUpHUD partner
		at = "head",
		expect = "mov eax, [esp + 4]; push esi",
		ret = "void",
	}, "p2_tpl_capture")
	mixin.inject_c(wmtk.fns.Mission_MiniGame.UnSetUpHUD, {
		at = "head",
		expect = "mov eax, [esp + 4]; push eax",
		ret = "void",
	}, "p2_tpl_capture")
	mixin.inject_c(0x6f1a60, { -- template/setup GMP capture site
		at = "head",
		expect = "mov eax, [ecx]; mov edx, [eax + 0x224]",
		ret = "void",
	}, "p2_tpl_capture")

	-- (d) Simon/exit input index: read owning template player
	for _, site in ipairs({
		{
			fn = wmtk.fns.Mission_Simon.vfunc_154,
			addr = 0x51,
			pawn_reg = "eax",
			output_reg = "eax",
			tpl_ref = "esp+0xC",
			tpl_is_stack = true,
			expect = PAWN_INPUT_EAX,
		},
		{
			fn = wmtk.fns.Mission_Simon.vfunc_154,
			addr = 0x8a,
			pawn_reg = "esi",
			output_reg = "ecx",
			tpl_ref = "esp+0xC",
			tpl_is_stack = true,
			expect = PAWN_INPUT_ECX,
		},
		{
			fn = wmtk.fns.Mission_Simon.vfunc_155,
			addr = 0x51,
			pawn_reg = "eax",
			output_reg = "eax",
			tpl_ref = "esp+0xC",
			tpl_is_stack = true,
			expect = PAWN_INPUT_EAX,
		},
		{
			fn = wmtk.fns.Mission_Simon.vfunc_155,
			addr = 0x8b,
			pawn_reg = "esi",
			output_reg = "ecx",
			tpl_ref = "esp+0xC",
			tpl_is_stack = true,
			expect = PAWN_INPUT_ECX,
		},
		{ fn = 0x6ed1b0, addr = 0x64, pawn_reg = "edi", output_reg = "ecx", tpl_ref = "esi", expect = "mov ecx, [edi + 0xf4]" },
		{ fn = 0x6e3bc0, addr = 0x6b, pawn_reg = "esi", output_reg = "eax", tpl_ref = "edi", expect = "mov eax, [esi + 0xf4]" },
	}) do
		const tpl_cell = site.tpl_is_stack ? { stack = site.tpl_ref, type = "ptr" } : { reg = site.tpl_ref, type = "ptr" }
		mixin.inject(site.fn, {
			at = "addr", redirect = true,
			addr = site.addr,
			expect = site.expect,
			locals = {
				pawn = { reg = site.pawn_reg, type = "ptr" },
				idx = { reg = site.output_reg, type = "i32" },
				tpl = tpl_cell,
			},
		}, function(ctx)
			if !IS_MP then
				ctx.idx = read_ptr(ctx.pawn + 0xf4) ?? 0
				return
			end
			ctx.idx = owner_of_template(ctx.tpl)
		end)
	end

	-- (e) camfix: SetFixCamera camera resolve (site consumes GetPtr call)
	mixin.inject(wmtk.fns.MissionTemplate_G.SetFixCamera, {
		at = "addr", redirect = true,
		addr = 0x225,
		expect = "mov eax, [eax + 4]; push eax; call 0x586a70",
		locals = CAM_CELL_HOOKS,
	}, function(ctx)
		const owner = IS_MP ? owner_of_template(ctx.tmpl) : 0
		ctx.holder = resolve_handle(cam_cell(ctx.holder, owner))
	end)
	mixin.guard(wmtk.fns.MissionTemplate_G.SetFixCamera, {
		at = "addr", redirect = true,
		addr = 0x225,
		expect = "mov eax, [eax + 4]; push eax; call 0x586a70",
		locals = CAM_CELL_HOOKS,
	},
	{ holder = { cmp = mixin.cmp.ge, value = 0x10000, addr = SET_FIX_CAMERA_EXIT } })

	-- (e) camera cell resolve helpers for restore/driver sites
	local function resolve_cam_cell(ctx)
		const owner = IS_MP ? owner_of_template(ctx.tmpl) : 0
		const cell = cam_cell(ctx.holder, owner)
		ctx.holder = cell != nil ? (resolve_handle(cell) ?? 0) : 0
	end

	local CAM_RESTORE_FN = 0x6d9760 -- camera restore function
	local CAM_RESTORE_HOOKS = {
		{ addr = 0x3a, expect = "mov eax, [eax + 4]; push eax; call 0x586a70" },
		{ addr = 0x68, expect = "mov eax, [eax + 4]; push eax; call 0x586a70" },
		{ addr = 0xa6, expect = "mov eax, [eax + 4]; push eax; call 0x586a70" },
		{ addr = 0xdd, expect = "mov eax, [eax + 4]; push eax; call 0x586a70" },
	}
	for _, hook in ipairs(CAM_RESTORE_HOOKS) do
		mixin.inject(CAM_RESTORE_FN, {
			at = "addr", redirect = true,
			addr = hook.addr,
			expect = hook.expect,
			locals = CAM_CELL_HOOKS,
		}, resolve_cam_cell)
	end

	local CAM_DRIVER_FN = 0x6d9680 -- camera transition driver
	mixin.inject(CAM_DRIVER_FN, {
		at = "addr", redirect = true,
		addr = 0x22,
		expect = "mov eax, [eax + 4]; push eax; call 0x586a70",
		locals = CAM_CELL_HOOKS,
	}, resolve_cam_cell)

	-- (f) exitfix: restore saved follow offset, clear fixed-camera state
	mixin.inject(wmtk.fns.CameraMove_G.SnapCameraToSource, {
		at = "head",
		expect = "mov eax, [esp + 4]; fld1",
		ret = "void",
		stack_bytes = 4,
		args = { _ = { type = "ptr", idx = 0 } },
	}, function(ctx)
		if !IS_MP then
			return
		end
		const cam = ctx.this
		if pget(3) != 0 then
			for i = 0, 2 do
				wmtk.mem.write_ptr(cam + 0x16c + i * 4, read_ptr(panel_blk + 4 + i * 4))
			end
			pset(3, 0)
		end
		clear_camobj(cam)
		ctx:exit()
	end)
	-- Null-camobj guard chained ahead of exitfix at same head site
	mixin.guard(wmtk.fns.CameraMove_G.SnapCameraToSource, {
		at = "head",
		expect = "mov eax, [esp + 4]; fld1",
		ret = "void",
		stack_bytes = 4,
	},
	{ this = { type = "ptr", cmp = mixin.cmp.gt, value = 0, exit = true } })

	-- (f) basev31fix: clear fixed-camera state on template end (C handler)
	mixin.inject_c(wmtk.fns.MissionTemplate_G.UnSetUpMission, {
		at = "head",
		expect = "sub esp, 8; push ebx; xor ebx, ebx",
		ret = "void",
		args = { _ = { type = "u8", idx = 0 } },
	}, "cam_clear_unsetup")

	-- (c) pushwant: pass owner slot to input cleanup on minigame exit
	mixin.inject(P2_EXIT_CLEANUP, {
		at = "addr", redirect = true,
		addr = 0x54,
		expect = "push 0; mov ecx, ebx; call 0x6d9090",
		locals = { tmpl = { reg = "ebx", type = "ptr" } },
	}, function(ctx)
		wmtk.call(P2_CLEAR_INPUTS, { conv = "stdcall" }, IS_MP ? owner_of_template(ctx.tmpl) : 0)
	end)

	-- (c) clearend: refresh legacy global want/active after template exit
	mixin.inject(wmtk.fns.Mission_MiniGame.UnSetUpMission, {
		at = "return",
		addr = 0x2c,
		expect = "pop esi; pop ebx; ret 8",
	}, function(_)
		if IS_MP then
			owner_refresh_global()
		end
	end)

	mark("p2panels")
	dbg("p2panelsfix: mixins applied")
	return true
end

-- Keep Checkerboard panel color-animation agents active in split-screen.
-- ObjectsGameClip LOD turns off CheckerLamp's PlayAnim when no viewport
-- shows it; its transition-end message is lost, leaving the busy byte set
-- and stalling the panel win timer.
function M.panelanim()
	const id = mixin.inject_c(wmtk.fns.IT_BNL_G.vfunc_14, {
		at = "head",
		expect = "test [ecx + 0x3c], 0x20000",
		ret = "void",
		conv = "thiscall",
	}, "panel_color_anim_keep")
	return ok("panelanim", id)
end

-- Charm/music action in multiplayer: allow both players, latest press
-- overrides HUD/owner without restarting music, keep music while any holds
function M.messageguard()
	local id = mixin.inject_c(0x4b3948, {
		at = "addr", redirect = true,
		addr = 0,
		expect = "mov eax, [ecx + 0x1404]",
		ret = "ptr",
	}, "script_message_queue_guard")
	return ok("messageguard", id)
end

function M.charm()
	if already("charm") then
		return true
	end
	if !mixin.bytes(0x6129c0, "jne 0x612d0d", "\x90\x90\x90\x90\x90\x90") then
		warn("charmfix: bad MP gate site 0x6129c0")
		return false
	end
	const hooks = {
		{
			addr = 0x5ee,
			expect = "call 0x60e020",
			redirect = true,
			handler = "charm_enter",
		},
		{
			addr = 0x754,
			expect = "mov ecx, [0x92e74c]",
			handler = "charm_exit",
		},
	}
	for _, hook in ipairs(hooks) do
		const id = mixin.inject_c(wmtk.fns.PlayerMove_G.Update, {
			at = "addr",
			addr = hook.addr,
			expect = hook.expect,
			redirect = hook.redirect,
		}, hook.handler)
		if id == nil || id < 0 then
			warn("charmfix: mixin install failed (%s)", hook.handler)
			return false
		end
	end
	mark("charm")
	dbg("charmfix: mixins applied")
	return true
end

-- Enemy AI target selection: GetMainPlayer binds use TLS enemy slot
function M.enemytarget()
	if already("enemytarget") then
		return true
	end
	const UPD_SM_HEAD = "fld [esp + 4]; sub esp, 8"
	const UPD_SM_RET = "pop edi; pop esi; add esp, 8; ret 8"
	const CMD_HEAD = "mov eax, [esp + 8]; fld [esp + 4]; push eax; push ecx"
	const CMD_RET = "ret 8; int3; int3"
	-- hardcoded slot-0 player agent resolution (world+0x120[0])
	const ENEMY_TARGET_AGENT = 0x626340
	const ENEMY_REACH_CHECK = 0x6263e0
	const WORLD_PLAYER_ARRAY = "add eax, 0x11c"
	const hooks = {
		{
			fn = ENEMY_TARGET_AGENT,
			spec = { at = "addr", redirect = true, addr = 0x2f, expect = WORLD_PLAYER_ARRAY },
			handler = "enemy_target_ptr_626340",
		},
		{
			fn = ENEMY_REACH_CHECK,
			spec = { at = "addr", redirect = true, addr = 0x91, expect = WORLD_PLAYER_ARRAY },
			handler = "enemy_target_ptr_6263e0",
		},
		{
			fn = wmtk.fns.CreaturesMove_G.vfunc_98,
			spec = { at = "head", expect = CMD_HEAD, ret = "void" },
			handler = "enemy_ctx_enter",
		},
		{
			fn = wmtk.fns.CreaturesMove_G.vfunc_98,
			spec = { at = "return", addr = 0x12, expect = CMD_RET, ret = "void" },
			handler = "enemy_ctx_leave",
		},
		{
			fn = wmtk.fns.CreaturesMove_G.UpdateStateMachine,
			spec = { at = "head", expect = UPD_SM_HEAD, ret = "void" },
			handler = "enemy_ctx_enter",
		},
		{
			fn = wmtk.fns.CreaturesMove_G.UpdateStateMachine,
			spec = { at = "return", addr = 0x89, expect = UPD_SM_RET, ret = "void" },
			handler = "enemy_ctx_leave",
		},
		-- CS_Class_ELEC::MessageEvent runs from Enemies_G message dispatch
		-- outside the update hooks; restore enemy TLS for its GetMainPlayer
		{
			fn = wmtk.fns.CS_Class_ELEC.MessageEvent,
			spec = { at = "head", expect = "sub esp, 0xd0", ret = "void" },
			handler = "enemy_state_ctx_enter",
		},
		{
			fn = wmtk.fns.CS_Class_ELEC.MessageEvent,
			spec = { at = "return", addr = 0x23a, expect = "ret; int3; int3; int3; int3", ret = "void" },
			handler = "enemy_ctx_leave",
		},
	}
	for _, hook in ipairs(hooks) do
		const id = mixin.inject_c(hook.fn, hook.spec, hook.handler)
		if id == nil || id < 0 then
			warn("enemytargetfix: mixin install failed (%s)", hook.handler)
			return false
		end
	end
	-- Enemy state node resolve helper (sub_619ac0): null-handle crash guard
	const id = mixin.inject_c(0x619ac0, {
		at = "head",
		expect = "mov ecx, [ecx + 0x10]; mov eax, [ecx]; mov edx, [eax + 0xa0]",
		ret = "ptr",
	}, "enemy_state_node")
	if id == nil || id < 0 then
		warn("enemytargetfix: mixin install failed (enemy_state_node)")
		return false
	end
	mark("enemytarget")
	dbg("enemytargetfix: mixins applied")
	return true
end

-- RTC state block offsets (shared with patches_mixin.cpp)
const RTC_IDX = 0
const RTC_VALID = 1
const RTC_LOCKED = 3
const RTC_RECDONE = 75
const RTC_SCRIPTED = 204

-- RTC transitions: attribute playing RTC to the triggering player and
-- redirect protagonist/track/camera accesses while an RTC is locked
function M.rtctransition()
	if already("rtctransition") then
		return true
	end

	const blk = wmtk.state_block("rtc", 256)
	const rget = |off| -> wmtk.mem.read_u8(blk + off)
	local function rset(off, v)
		wmtk.mem.write_u8(blk + off, v)
	end
	local function rtc_slot()
		const v = rget(RTC_IDX)
		return v <= 3 ? v : 0
	end
	local function rtc_valid()
		return rget(RTC_VALID) != 0 && rget(RTC_IDX) <= 3
	end
	local function rtc_locked()
		return rtc_valid() && rget(RTC_LOCKED) != 0
	end

	const handle_arg = { type = "ptr", idx = 0 }
	local EVENEMENT_FIRE_CHOKE = 0x6c6380 -- EvenementVolAgent fire choke stub
	local HANDLE_TMP = mixin.alloc(4) -- scratch handle storage for resolve_handle

	-- Capture entries: C handlers run on the volume thread
	mixin.inject_c(wmtk.fns.VolumeRTC_G.vfunc_36, {
		at = "head",
		ret = "void",
		expect = "sub esp, 0x84; mov eax, [0x8c6d40]; xor eax, esp; mov [esp + 0x80], eax",
		args = { handle_ptr = handle_arg },
	}, "rtc_cap36")
	mixin.inject_c(wmtk.fns.VolumeRTC_G.vfunc_38, {
		at = "head",
		ret = "void",
		expect = "push esi; mov esi, ecx; mov ecx, [0x92e740]",
		args = { handle_ptr = handle_arg },
	}, "rtc_cap38")
	mixin.inject_c(EVENEMENT_FIRE_CHOKE, {
		at = "head",
		ret = "void",
		expect = "push esi; push edi; mov edi, [esp + 0xc]",
		args = { handle_ptr = handle_arg },
	}, "rtc_cap6380")
	mixin.inject_c(wmtk.fns.EvenementVolAgent_G.Inside, {
		at = "head",
		ret = "void",
		expect = "sub esp, 0x120; mov eax, [0x8c6d40]; xor eax, esp; mov [esp + 0x11c], eax",
		args = { handle_ptr = handle_arg },
	}, "rtc_capinside")

	-- Start latch (C handler: Start may run inside a Lua coroutine)
	mixin.inject_c(wmtk.fns.RtcScriptAgent_G.Start, {
		at = "head",
		expect = "mov eax, [esp + 4]; test eax, eax; push esi; push edi; mov esi, ecx",
		ret = "void",
		args = { _ = { type = "ptr", idx = 0 } },
	}, "rtc_start_latch")

	-- EndRTC epilogue: clear activator fixed-camera latch after native
	-- restore sites run; no per-frame camera reset/poll
	mixin.inject_c(wmtk.fns.RtcScriptAgent_G.EndRTC, {
		at = "return", addr = 0x74c,
		expect = "pop edi; pop esi; pop ebp; pop ebx; add esp, 8; ret 8",
		ret = "void",
	}, "rtc_camera_end_clear")

	-- EndRTC body: replicate GMP call with active slot, clear valid
	mixin.inject(wmtk.fns.RtcScriptAgent_G.EndRTC, {
		at = "addr", redirect = true,
		addr = 0x708,
		expect = "mov ecx, [0x92e74c]; push 0; call 0x6b3740",
		locals = { player_mid = { reg = "eax", type = "ptr" } },
	}, function(ctx)
		ctx.player_mid = get_main_player(IS_MP && rtc_valid() ? rtc_slot() : 0)
		-- Do not clear RTC_VALID here: native EndRTC still runs camera/player
		-- restore sites after this call. Clearing here routed them to slot 0
		-- and left P2 fixed-camera state latched after RTC.
	end)

	-- GetFirstCreature tail-call binds: rewrite stack slot, jump to GMP
	for _, site in ipairs({
		{
			addr = 0x40,
			def = 0,
			expect = "mov [esp + 4], 0; mov ecx, [0x92e74c]; jmp 0x6b3740",
		},
		{
			addr = 0x6a,
			def = 1,
			expect = "mov [esp + 4], 1; mov ecx, [0x92e74c]; jmp 0x6b3740",
		},
		{
			addr = 0x481,
			def = 0,
			expect = "mov [esp + 4], 0; mov ecx, [0x92e74c]; jmp 0x6b3740",
		},
	}) do
		mixin.inject(wmtk.fns.RtcScriptAgent_G.GetFirstCreature, {
			at = "addr", redirect = true,
			addr = site.addr,
			expect = site.expect,
			locals = { slot = { stack = "esp+4", type = "i32" } },
		}, function(ctx)
			ctx.slot = rtc_valid() ? rtc_slot() : site.def
			ctx.ecx = wmtk.ptr(wmtk.vars.g.g_scriptManager)
			ctx:jump(wmtk.fns.ScriptManager_G.GetMainPlayer)
		end)
	end

	-- PauseProtagonist: index slotArr by activator slot (result in eax)
	mixin.inject(wmtk.fns.RtcScriptAgent_G.PauseProtagonist, {
		at = "addr", redirect = true,
		addr = 0xea,
		expect = "mov eax, [eax + 0x128]",
		locals = { world = { reg = "eax", type = "ptr" } },
	}, function(ctx)
		local slot_arr = read_ptr(ctx.world + 0x128)
		if rtc_valid() && slot_arr != 0 then
			slot_arr += rtc_slot() * 4
		end
		ctx.world = slot_arr
	end)

	-- Camera cell callbacks: resolve cameras[slot] via world+0x118
	local function camcell_cb(ctx)
		const cell = read_ptr(ctx.world + 0x118)
		const slot = rtc_valid() ? rtc_slot() : 0
		const arg = cell == 0 ? 0 : cell + slot * 4
		ctx.world = arg != 0 ? (resolve_handle(arg) ?? 0) : 0
	end
	local function camcell_slot_cb(ctx)
		const cell = read_ptr(ctx.world + 0x118)
		const slot = rtc_valid() ? rtc_slot() : 0
		ctx.world = cell == 0 ? 0 : cell + slot * 4
	end
	const CAM_CELL_LOCALS = { world = { reg = "eax", type = "ptr" } }
	const CAM_ADD_CELL_EXPECT = "add eax, 0x114; mov eax, [eax + 4]; push eax; call 0x586a70"

	for _, site in ipairs({
		{
			fn = wmtk.fns.RtcScriptAgent_G.UpdateCameraTransition,
			addr = 0x1a,
      expect = CAM_ADD_CELL_EXPECT,
		},
		{
			fn = wmtk.fns.RtcScriptAgent_G.Start,
			addr = 0xcf,
      expect = "mov eax, [eax + 0x118]; mov ecx, [0x92e740]; push eax; call 0x586a70",
		},
		{
			fn = wmtk.fns.RtcScriptAgent_G.EndRTC,
			addr = 0x271,
      expect = CAM_ADD_CELL_EXPECT,
		},
		{
			fn = wmtk.fns.RtcScriptAgent_G.EndRTC,
			addr = 0x4e3,
      expect = CAM_ADD_CELL_EXPECT,
		},
		-- GlobalTrackMessage camera cases 0x7b..0x7f
		{
			fn = wmtk.fns.RtcScriptAgent_G.GlobalTrackMessage,
			addr = 0x6db,
      expect = CAM_ADD_CELL_EXPECT,
		},
		{
			fn = wmtk.fns.RtcScriptAgent_G.GlobalTrackMessage,
			addr = 0x72d,
      expect = CAM_ADD_CELL_EXPECT,
		},
		{
			fn = wmtk.fns.RtcScriptAgent_G.GlobalTrackMessage,
			addr = 0x7ce,
      expect = CAM_ADD_CELL_EXPECT,
		},
		{
			fn = wmtk.fns.RtcScriptAgent_G.GlobalTrackMessage,
			addr = 0x840,
      expect = CAM_ADD_CELL_EXPECT,
		},
		{
			fn = wmtk.fns.RtcScriptAgent_G.GlobalTrackMessage,
			addr = 0x8e8,
      expect = CAM_ADD_CELL_EXPECT,
		},
	}) do
		mixin.inject(site.fn, {
			at = "addr", redirect = true,
			addr = site.addr,
			expect = site.expect,
			locals = CAM_CELL_LOCALS,
		}, camcell_cb)
	end

	-- Camera cell base reads leave handle storage pointer in eax
	local function install_camera_slot_site(target, expect)
		mixin.inject(target, {
			at = "addr", redirect = true,
			addr = 0,
			expect = expect,
			locals = CAM_CELL_LOCALS,
		}, camcell_slot_cb)
	end
	for _, target in ipairs({ 0x697f9a, 0x697fbe }) do
		install_camera_slot_site(target, "add eax, 0x114; mov eax, [eax + 4]")
	end
	for _, target in ipairs({
		0x69c9b3,
		0x69e33d,
		0x69e421,
		0x69e4c8,
		0x69e575,
		0x69e65d,
		0x69e75d,
		0x69e855,
		0x69e8b8,
		0x69e91f,
		0x69ec25,
	}) do
		install_camera_slot_site(target, "mov eax, [eax + 0x118]")
	end

	-- Camera viewport overrides for GlobalTrackMessage binds
	const WORLD_VP_HEAD = "mov eax, [0x92e740]; push ebx"
	mixin.inject(wmtk.fns.Game_Z.RestoreVpCamera, {
		at = "head",
		expect = WORLD_VP_HEAD,
		ret = "void",
		args = { viewport = { type = "i32", idx = 0 } },
	}, function(ctx)
		if rtc_valid() then
			ctx.viewport = rtc_slot()
		end
	end)
	mixin.inject(wmtk.fns.Game_Z.SuspendVpCamera, {
		at = "head",
		expect = WORLD_VP_HEAD,
		ret = "void",
		stack_bytes = 4,
		args = { viewport = { type = "i32", idx = 0 } },
	}, function(ctx)
		if rtc_valid() then
			ctx.viewport = rtc_slot()
		end
	end)

	local function is_player_object(obj)
		return (wmtk.mem.read_u32(obj + 0x5c) & 8) != 0
	end
	local function object_player_index(obj)
		return wmtk.mem.read_u32(obj + 0x128)
	end

	-- Track mover: substitute activator mid for player tracks
	for _, site in ipairs({
		{ addr = 0x371, expect = "mov ecx, [0x92e740]; push edi; call 0x586a70" },
		{ addr = 0x397, expect = "mov ecx, [0x92e740]; push edi; call 0x586a70" },
	}) do
		mixin.inject(wmtk.fns.RtcTrackEntry.Update, {
			at = "addr", redirect = true,
			addr = site.addr,
			expect = site.expect,
			locals = {
				handle = { reg = "edi", type = "ptr" },
				result = { reg = "eax", type = "ptr" },
			},
		}, function(ctx)
			const creature = resolve_handle(ctx.handle)
			ctx.result = creature
			if creature == 0 || !is_player_object(creature) || !rtc_locked() then
				return
			end
			if object_player_index(creature) == rtc_slot() then
				return
			end
			const mid = get_main_player(rtc_slot())
			if mid != 0 then
				ctx.result = mid
			end
		end)
	end

	local function rewrite_record(record)
		if !rtc_locked() then
			return false
		end
		const creature = resolve_handle(record + 4)
		if creature == 0 || !is_player_object(creature) then
			return false
		end
		const idx = rget(RTC_IDX)
		if idx > 3 || object_player_index(creature) == idx then
			return false
		end
		const mid = get_main_player(idx)
		if mid == 0 then
			return false
		end
		const handle = get_handle_value(mid)
		if handle == 0 then
			return false
		end
		wmtk.mem.write_ptr(record + 4, handle)
		return true
	end

	-- GOTO handler: rewrite record+4 before resolving creature
	mixin.guard(wmtk.fns.RtcScriptAgent_G.CmdGoto, {
		at = "head",
		expect = "cmp [esp + 4], 0; push esi; mov esi, edx",
		ret = "void",
		args = { skip = { type = "u8", idx = 0 } },
	},
	{ skip = { cmp = mixin.cmp.eq, value = 0 } },
	function(ctx)
		rewrite_record(ctx.this)
	end)

	local HANDLER_OPCODE_0F = 0x69dd60 -- RTC opcode 0xf handler
	mixin.guard(HANDLER_OPCODE_0F, {
		at = "head",
		expect = "push ebp; push edi; mov edi, ecx; mov ecx, [0x92e740]",
		ret = "void",
	},
	{ this = { type = "ptr", cmp = mixin.cmp.gt, value = 0 } },
	function(ctx)
		rewrite_record(ctx.this)
	end)

	-- InterpNextCommand: rewrite player records once before dispatch
	mixin.inject(wmtk.fns.RtcScriptAgent_G.InterpNextCommand, {
		at = "head",
		expect = "push ebx; push esi; mov esi, ecx; xor bl, bl",
		ret = "void",
	}, function(ctx)
		if !rtc_locked() || rget(RTC_RECDONE) != 0 then
			return
		end
		const agent = ctx.this
		const recs = read_ptr(agent + 0x84)
		if recs == 0 then
			return
		end
		const count = wmtk.mem.read_u32(agent + 0x80) >> 14
		const idx = rtc_slot()
		const handle = get_handle_value(get_main_player(idx))
		for i = 0, count - 1 do
			const rec = recs + i * 0x1c
			if read_ptr(rec + 4) == 0 then
				continue
			end
			const creature = resolve_handle(rec + 4)
			if creature == 0 then
				continue
			end
			if is_player_object(creature) && object_player_index(creature) != idx then
				wmtk.mem.write_ptr(rec + 4, handle)
				rset(RTC_RECDONE, 1)
			end
		end
	end)

	local function debug_player_slot(slot)
		const okp, d = pcall(wmtk.debug_player, slot)
		if !okp || !d || !d.ok then
			return nil
		end
		return d
	end

	-- StartTrack: redirect node handle before track setup
	local START_TRACK_FN = 0x69c810 -- RtcScripted_G::StartTrack
	mixin.guard(START_TRACK_FN, {
		at = "head",
		expect = "push ebx; push esi; push edi; lea eax, [esp + 0x10]; mov ebx, ecx",
		ret = "void",
		args = { node_handle = { type = "u32", idx = 0 } },
	},
	{ node_handle = { cmp = mixin.cmp.ne, value = 0 } },
	function(ctx)
		if !rtc_locked() then
			return
		end
		const idx = rtc_slot()
		const node_handle = ctx.node_handle
		wmtk.mem.write_u32(HANDLE_TMP, node_handle)
		const obj = resolve_handle(HANDLE_TMP)
		if obj == 0 then
			return
		end
		local match_slot, match_kind = nil, nil
		const d_by_slot = {}
		for slot = 0, 3 do
			const d = debug_player_slot(slot)
			if d == nil then
				continue
			end
			d_by_slot[slot] = d
			if obj == d.p4a8 then
				match_slot, match_kind = slot, "p4a8"
				break
			end
			if obj == d.auth_node then
				match_slot, match_kind = slot, "node"
				break
			end
		end
		if match_slot == nil || match_slot == idx then
			return
		end
		local d = d_by_slot[idx]
		if d == nil then
			d = debug_player_slot(idx)
			if d == nil then
				return
			end
		end
		local h_new = 0
		if match_kind == "p4a8" then
			h_new = get_handle_value(d.p4a8)
		else
			h_new = get_handle_value(d.auth_node)
		end
		if h_new == 0 then
			h_new = get_handle_value(d.p4a8)
		end
		if h_new == 0 then
			h_new = get_handle_value(d.auth_node)
		end
		if h_new != 0 then
			ctx.node_handle = h_new
		end
	end)

	-- RtcScripted_G::Update: rewrite stored track handles every frame
	mixin.inject(wmtk.fns.RtcScripted_G.Update, {
		at = "head",
		expect = "fld [esp + 4]; sub esp, 8; push ebp; push esi; push ecx; fstp [esp]; mov esi, ecx",
		ret = "void",
	}, function(ctx)
		if !rtc_locked() then
			return
		end
		const idx = rtc_slot()
		wmtk.mem.write_u32(ctx.this + 0x20, idx)
		const mid = get_main_player(idx)
		const mid_handle = get_handle_value(mid)
		local activator_node_handle = nil
		const player_nodes = {}
		for slot = 0, 3 do
			const d = debug_player_slot(slot)
			if d == nil then
				continue
			end
			player_nodes[slot] = { p4a8 = d.p4a8, node = d.auth_node }
		end
		for i = 0, 15 do
			const entry = ctx.this + 0x118 + i * 0x3c
			const node_handle = read_ptr(entry + 0x2c)
			if node_handle != 0 then
				const node_obj = resolve_handle(entry + 0x2c)
				if node_obj != 0 then
					local is_other_node = false
					for slot, nd in pairs(player_nodes) do
						if node_obj == nd.p4a8 || node_obj == nd.node then
							is_other_node = slot != idx
							break
						end
					end
					if is_other_node then
						if activator_node_handle == nil then
							activator_node_handle = 0
							if mid != 0 then
								const agent = read_ptr(mid + 0x84)
								const wrapper = agent != 0 ? (read_ptr(agent + 0x4a8) ?? 0) : 0
								if wrapper != 0 then
									activator_node_handle = get_handle_value(wrapper)
								end
							end
						end
						if activator_node_handle != 0 then
							wmtk.mem.write_ptr(entry + 0x2c, activator_node_handle)
						end
					end
				end
			end
			if read_ptr(entry + 0x30) != 0 then
				const creature = resolve_handle(entry + 0x30)
				if
					creature != 0
					&& is_player_object(creature)
					&& object_player_index(creature) != idx
					&& mid_handle != 0
				then
					wmtk.mem.write_ptr(entry + 0x30, mid_handle)
				end
			end
		end
	end)

	M.rtc_state = blk
	mark("rtctransition")
	dbg("rtctransitionfix: mixins applied")
	return true
end

-- Release RTC latch once engine reports no playing RTC; keep RTC viewport
-- index on activator while locked
local time = 0
function M.on_frame(dt)
  time += dt
  if time <= 0.2 then
    return
  end
  time = 0

	IS_MP = get_nb_player() >= 2
	const st = M.rtc_state
	if st == nil then
		return
	end
	const valid = wmtk.mem.read_u8(st + RTC_VALID)
	const locked = wmtk.mem.read_u8(st + RTC_LOCKED)
	if valid != 0 && locked != 0 then
		const scripted = wmtk.mem.read_u32(st + RTC_SCRIPTED)
		const idx = wmtk.mem.read_u8(st + RTC_IDX)
		if scripted != 0 && idx <= 3 then
			wmtk.mem.write_u32(scripted + 0x20, idx)
		end
	end
	if locked == 0 then
		return
	end
	if wmtk.call(wmtk.fns.RtcScriptAgent_G.IsPlayingRtc) == 0 then
		wmtk.mem.write_u8(st + RTC_VALID, 0)
		wmtk.mem.write_u8(st + RTC_LOCKED, 0)
		wmtk.mem.write_u8(st + RTC_RECDONE, 0)
	end
end

function M.on_init()
	for _, name in ipairs({
		"sound",
		"camera",
		"dummygen",
		"minimap",
		"gameclip",
		"mission",
		"copyblock",
		"handle130",
		"fpv",
		"missiontemplates",
		"health",
		"nrjshared",
		"nrjhud",
		"allbreak",
		"p2panels",
		"panelanim",
		"charm",
		"messageguard",
		"enemytarget",
		"rtctransition",
	}) do
		const fn = M[name]
		if type(fn) == "function" then
			const success, res = pcall(fn)
			if success && res then
				dbg("%s fix applied", name)
			else
				warn("%sfix failed: %s", name, tostring(res))
			end
		end
	end
end

return M
