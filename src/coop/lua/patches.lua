-- patches.lua - engine crash/gameplay fixes via the mixin library
-- (wmtk core src/mixin.cpp, handlers in src/coop/cpp/patches_mixin.cpp -> mods/coop.dll). Tier 1 = boundary
-- hooks (head/return, typed args), tier 2 = statement sites with named
-- locals, tier 3 = semantic anchors (after_call), tier 4 = raw registers.
-- Addresses are preferred-image VAs (0x400000 base); mixin.* resolves
-- names via the registry in src/addr.h (data/name_map.*) and converts.

const M = {}

const warn = wmtk.log.warn
const dbg = wmtk.log.debug

const applied = {}

local function already(name)
	return applied[name]
end

local function mark(name)
	applied[name] = true
end

-- Permanent byte patch with expect-bytes guard (mixin.bytes)
local function byte_patch(name, sites)
	if already(name) then
		return true
	end
	for _, s in ipairs(sites) do
		if !mixin.bytes(s[1], s[2], s[3]) then
			warn("%sfix: bad site or write failed at 0x%X", name, s[1])
			return false
		end
		dbg("%sfix: patched site=0x%X", name, s[1])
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

-- --- shared panel state (p2panels; C++ block, offsets in mixin.h)
const panel_blk = wmtk.state_block("p2panel", 64)
const pget = |off| -> wmtk.mem.read_u8(panel_blk + off)
local function pset(off, v)
	wmtk.mem.write_u8(panel_blk + off, v)
end
const read_ptr = |a| -> wmtk.mem.read_ptr(a)
-- clamped player-claim value (cave emit_push_gwant semantics)
const clamp3 = |v| -> v <= 3 ? v : 0
const panel_want = || -> clamp3(pget(0))
const panel_saved = || -> clamp3(pget(1))
-- per-template panel attribution (concurrent minigames on different players)
-- entry stride 16: +0 template u32, +4 volume u32, +8 owner u8, +9 saved u8,
-- +10 active u8, +12 seq u32; header at +512: pending volume/owner/valid,
-- seq counter at +520
const own_blk = wmtk.state_block("p2owner", 1024)
const OWN_SLOTS = 32
const OWN_SZ = 16
const OWN_HDR = 512
const own_u32 = |a| -> wmtk.mem.read_u32(a)
const own_u8 = |a| -> wmtk.mem.read_u8(a)
local function own_write_u32(a, v)
	wmtk.mem.write_u32(a, v)
end
local function own_write_u8(a, v)
	wmtk.mem.write_u8(a, v)
end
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
	local s = own_u32(own_blk + OWN_HDR + 8) + 1
	own_write_u32(own_blk + OWN_HDR + 8, s)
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
local function own_claim_volume(vol, idx)
	local b = own_find_by_vol(vol)
	const tpl = b != nil ? own_u32(b) : 0
	if b == nil then
		b = own_alloc()
	end
	own_store(b, tpl, vol, idx, idx, true)
	own_write_u32(own_blk + OWN_HDR, vol)
	own_write_u8(own_blk + OWN_HDR + 4, idx)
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
	local o = own_owner_entry(tpl, nil)
	if o == nil && tpl != nil && tpl != 0 then
		o = own_owner_entry(nil, own_u32(tpl + 0x1c))
	end
	if o == nil then
		return 0
	end
	return clamp3(o)
end
local function owner_of_volume(vol)
	const o = own_owner_entry(nil, vol)
	if o == nil then
		return 0
	end
	return clamp3(o)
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

const panel_active = || -> pget(2) != 0
M.gwant_addr = panel_blk -- compat for probes
M.owner_addr = own_blk -- compat for probes

-- frame counter for the RTC latch poller (declared before rtctransition
-- so the interp callback captures these upvalues)
local frame_no = 0
local last_interp_frame = -9999

-- Resolve a handle-storage pointer to its object (GetPtr, this=gData)
const resolve_handle = |handle_ptr| -> wmtk.call(wmtk.fns.HandleManager_Z.GetPtr, handle_ptr)

-- Entering-pawn index from &handle storage, nil when not a player pawn
-- (pawn+0x5c&8 gate + idx<=3, same guards as the old slot42 store cave)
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

-- Player dialog2 via GMP -> mid+0xf8 igp handle -> [[igp+0x9c]+8]
local function dialog2(i)
	const mid = wmtk.call(wmtk.fns.ScriptManager_G.GetMainPlayer, i)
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

-- Live camera-user vtable (frida-verified SP slot0): slot34 on a
-- destructing/base subobject is _purecall - never call it then
const CAM_USER_VT = wmtk.exe_base() + 0x3b3874
const CAM_SLOT34 = wmtk.exe_base() + 0x1210 -- lea eax,[ecx+0x60]; ret 4

-- Camera user object for player idx (basev31fix chain):
-- GMP -> agent (+0x70) -> pawn (+0x4a4) -> entity (+0x58) ->
-- cameras[idx] via shared entity+0x118 cell -> slot34 camobj
local function camobj_of(idx)
	const mid = wmtk.call("ScriptManager_G::GetMainPlayer", idx)
	if mid == 0 then
		return 0
	end
	const agent = resolve_handle(mid + 0x70)
	if agent == 0 then
		return 0
	end
	const pawn = read_ptr(agent + 0x4a4)
	if pawn == 0 then
		return 0
	end
	const entity = resolve_handle(pawn + 0x58)
	if entity == 0 then
		return 0
	end
	const cell = read_ptr(entity + 0x118)
	if cell == 0 then
		return 0
	end
	const user = resolve_handle(cell + idx * 4)
	if user == 0 then
		return 0
	end
	const vt = read_ptr(user)
	if vt != CAM_USER_VT then
		return 0
	end
	const fn = read_ptr(vt + 0x88)
	if fn != CAM_SLOT34 then
		return 0
	end
	const field = wmtk.call(fn, { conv = "thiscall", this = user }, -1)
	if field == 0 then
		return 0
	end
	return resolve_handle(field)
end

local function clear_camobj(cam)
	wmtk.mem.write_u32(cam + 0xd4, 0xd)
	wmtk.mem.write_u32(cam + 0xd8, 0)
	wmtk.mem.write_u8(cam + 0xdc, 0)
	wmtk.mem.write_u32(cam + 0x4e0, 0)
	wmtk.mem.write_u32(cam + 0x4e4, 0)
	wmtk.mem.write_u32(cam + 0x4ec, 0)
end

-- Shared cameras[] cell choice (camfix/camrestore/drv9680/camcell):
-- holder eax -> cell=[eax+4] (&cameras[0]); slot cell when want>0 and
-- its handle is live, else the original cell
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

-- ---------------------------------------------------------------------------
-- sound: SoundManager_Z::vfunc_6 (0x4798b0) resolves voice handles through
-- the level handle table and dereferences the result unconditionally
--   0x4799e5  mov ecx,[esp+0xC]     ; 4 bytes
--   0x4799e9  mov edx,[esi+0x130]   ; 6 bytes  <- faults when ESI==0
-- On world/split switches stale voice handles make the lookup fail (ESI=0)
-- Fix: ESI==0 jumps to the engine's own "not found" path at 0x479a03
-- ---------------------------------------------------------------------------

function M.sound()
	return ok(
		"sound",
		mixin.inject(0x4798b0, {
			at = "site",
			off = 0x135,
			len = 10,
			expect = "\x8B\x4C\x24\x0C\x8B\x96\x30\x01\x00\x00",
			exit = 0x479a03,
			locals = {
				esi = { reg = "esi", type = "ptr" },
				ecx = { reg = "ecx", type = "ptr" },
				edx = { reg = "edx", type = "ptr" },
				tmp = { stack = "esp+0xC", type = "ptr" },
			},
		}, function(ctx)
			if ctx.esi == 0 then
				ctx:exit()
				return
			end
			ctx.ecx = ctx.tmp
			ctx.edx = read_ptr(ctx.esi + 0x130)
		end)
	)
end

-- ---------------------------------------------------------------------------
-- camera: CameraStream_Z::vfunc_13 (0x4f6b90) resolves the camera
-- follow-target handle and dereferences it unconditionally
--   0x4f6c81  mov eax,[eax+0x78]    <- faults when EAX==0 (handle lookup
--   0x4f6c84  mov ecx,[eax+0x30]       miss at 0x4f6c7f sets EAX=0)
--   0x4f6c87  mov edx,[eax+0x34]
--   0x4f6c8a  mov eax,[eax+0x38]
-- Seen when unpausing after SetSPLIT (player-2 camera target missing)
-- Fix: EAX==0 jumps to the function's own early return at 0x4f6cbc
-- ---------------------------------------------------------------------------

function M.camera()
	return ok(
		"camera",
		mixin.inject(0x4f6b90, {
			at = "site",
			off = 0x0f1,
			len = 12,
			expect = "\x8B\x40\x78\x8B\x48\x30\x8B\x50\x34\x8B\x40\x38",
			exit = 0x4f6cbc,
			locals = {
				eax = { reg = "eax", type = "ptr" },
				ecx = { reg = "ecx", type = "ptr" },
				edx = { reg = "edx", type = "ptr" },
			},
		}, function(ctx)
			local a = ctx.eax
			if a == 0 then
				ctx:exit()
				return
			end
			a = read_ptr(a + 0x78)
			ctx.eax = a
			ctx.ecx = read_ptr(a + 0x30)
			ctx.edx = read_ptr(a + 0x34)
			ctx.eax = read_ptr(a + 0x38)
		end)
	)
end

-- ---------------------------------------------------------------------------
-- dummygen: DummyGenerator_G::vfunc_13 (0x749e70) builds enemy-generator
-- visibility data from cameraAgentHandles[0] only (0x749f24). Tornadoes
-- and other GEN_NMY enemies spawn only when visible and despawn after ~4s
-- invisible, so a P2-only view never spawns/keeps them in co-op. Site hook
-- at loop head 0x749ff6 (mov edx,[edi+0x30]; mov esi,[edx+ebp*4]); C
-- handler replicates those movs and, when camera 0 misses, tries cameras
-- 1..playerCount-1, writing the chosen camera data to vfunc_13 frame
-- locals esp+0x28..0x34 for the original sub_74a470 call
-- ---------------------------------------------------------------------------

function M.dummygen()
	return ok(
		"dummygen",
		mixin.inject_c(0x749e70, {
			at = "site",
			off = 0x186,
			len = 6,
			expect = "\x8B\x57\x30\x8B\x34\xAA",
		}, "dummygen_vis")
	)
end

-- ---------------------------------------------------------------------------
-- gameclip: sub_4f32b0 (called from ObjectsGameClip_Z::vfunc_13) iterates
-- camera users and resolves each one's +0x1c follow-target handle
--   0x4f332d  mov eax,[esi+0x130]    <- faults when ESI==0 (handle lookup
--                                      miss at 0x4f332b sets ESI=0)
-- Seen on unpause after SetSPLIT (player-2 camera has no target yet)
-- The consumer at 0x4f38d0 reads the record's pointer fields and FLDs
-- [ptr+0x20..0x34] - a NULL record crashes there (0x4f38d3). So the null
-- path writes a record whose two pointer fields point at a zeroed 64-byte
-- block: readable, semantically empty, no downstream AV
-- Loop advance mirrors the normal path (EBX++, EDX+=0xC) then resumes at
-- the loop condition 0x4f3388
-- ---------------------------------------------------------------------------

function M.gameclip()
	local zeros = mixin.alloc(64)
	return ok(
		"gameclip",
		mixin.inject(0x4f32b0, {
			at = "site",
			off = 0x7d,
			len = 6,
			expect = "\x8B\x86\x30\x01\x00\x00",
			exit = 0x4f3388,
			locals = {
				esi = { reg = "esi", type = "ptr" },
				eax = { reg = "eax", type = "ptr" },
				ebx = { reg = "ebx", type = "i32" },
				edx = { reg = "edx", type = "ptr" },
			},
		}, function(ctx)
			if ctx.esi != 0 then
				ctx.eax = read_ptr(ctx.esi + 0x130)
				return
			end
			wmtk.mem.write_ptr(ctx.edx - 4, zeros)
			wmtk.mem.write_ptr(ctx.edx, zeros)
			wmtk.mem.write_ptr(ctx.edx + 4, 0)
			ctx.ebx += 1
			ctx.edx += 0xc
			ctx:exit()
		end)
	)
end

-- ---------------------------------------------------------------------------
-- mission: Dialog_LaserGauge::SetValue (mission target tick) dereferences
-- its `this` without a null check, faults at [esi+0xAC] when ECX==0
-- (reached from Mission_MultiResistance::vfunc_32 while a level is being
-- torn down / reloaded). Fix: return immediately when this==NULL
-- ---------------------------------------------------------------------------

function M.mission()
	return ok(
		"mission",
		mixin.inject(wmtk.fns.Dialog_LaserGauge.SetValue, {
			at = "head",
			len = 9,
			expect = "\x56\x8B\xF1\x8B\x8E\xAC\x00\x00\x00",
			ret = "void",
			stack_bytes = 8,
			args = { a = { t = "f32", idx = 0 }, b = { t = "f32", idx = 1 } },
		}, function(ctx)
			if ctx.this == 0 then
				ctx:exit()
			end
		end)
	)
end

-- ---------------------------------------------------------------------------
-- copyblock: sub_704e30 is a shared "copy 10 dwords from this+4 to dst"
-- helper used by ~20 GUI/mission widget functions. During level teardown
-- a stale widget calls it with this==NULL (handle lookup miss), so the
-- SOURCE becomes 4 and movsd faults reading it. Fix: skip the copy (ret 4)
-- when this(ECX) or dst < 0x10000 (no real pointer is ever that low)
-- ---------------------------------------------------------------------------

function M.copyblock()
	return ok(
		"copyblock",
		mixin.inject(0x704e30, {
			at = "head",
			len = 9,
			expect = "\x8B\x44\x24\x04\x56\x57\x8D\x71\x04",
			ret = "void",
			conv = "thiscall",
			stack_bytes = 4,
			args = { dst = { t = "ptr", idx = 0 } },
		}, function(ctx)
			if ctx.this < 0x10000 || ctx.dst < 0x10000 then
				ctx:exit()
			end
		end)
	)
end

-- ---------------------------------------------------------------------------
-- handle130: sub_6cbed0 resolves a handle stored at this+0x54 through the
-- level handle table, then dereferences the result unconditionally
--   0x6cbeda  call 0x586a70           ; resolve_handle -> EAX (0 on miss)
--   0x6cbedf  mov eax,[eax+0x130]     <- faults when EAX==0
--   0x6cbeef  jz  0x6cbf02            ; "not found" -> *out=0, ret 4
-- Seen when reloading an already-loaded level (stale handle in the object
-- being torn down). Fix: EAX==0 jumps to the function's own not-found
-- path at 0x6cbf02
-- ---------------------------------------------------------------------------

function M.handle130()
	return ok(
		"handle130",
		mixin.inject(0x6cbed0, {
			at = "site",
			off = 0xf,
			len = 6,
			expect = "\x8B\x80\x30\x01\x00\x00",
			exit = 0x6cbf02,
			locals = { eax = { reg = "eax", type = "ptr" } },
		}, function(ctx)
			if ctx.eax == 0 then
				ctx:exit()
				return
			end
			ctx.eax = read_ptr(ctx.eax + 0x130)
		end)
	)
end

-- ---------------------------------------------------------------------------
-- fpv: CS_Class_DYNRUN::Update (0x5fe010) and CS_Class_DYNWAIT::Update
-- (0x6085f0) enter dyn state 0xc (CS_Class_DYN1STVIEW, the binoculars/FPV
-- state bound to V / FIRST_VIEW) only when ScriptManager_G::GetNbPlayer
-- (0x6b2240) returns 1, so FPV never opens in multiplayer. The exit path
-- in DYN1STVIEW::Update has no such gate. Fix: NOP the two jne
-- instructions after the cmp eax,1 following each GetNbPlayer call
-- ---------------------------------------------------------------------------

function M.fpv()
	return byte_patch("fpv", {
		{ 0x5fe6a1, "\x75\x2C", "\x90\x90" },
		{ 0x608820, "\x75\x2B", "\x90\x90" },
	})
end

-- ---------------------------------------------------------------------------
-- missiontemplates: MissionManager_G::sub_6d3ea0 (tail of the regbatch
-- register-volume pass, sub_6c8660) loop1 resets every non-global mission
-- template to state 0 when GetNbPlayer>=2 and template slot88 (+0x1c0,
-- bare RET stub, AL=0) returns 0; its final loop then deletes all state-0
-- templates from the manager array (panel minigames never trigger in MP).
-- Fix: make the AL=0 branch unconditional-skip (JLE -> JMP, same target)
-- ---------------------------------------------------------------------------

function M.missiontemplates()
	return byte_patch("missiontemplates", {
		{ 0x6d3eeb, "\x7E\x0D", "\xEB\x0D" },
	})
end

-- ---------------------------------------------------------------------------
-- health: dyn-state damage entry sub_60d2a0 only calls
-- ScriptManager_G::DecreaseHealth (0x6b9740) when GetNbPlayer()==1 or its
-- char arg a1 is nonzero (0x60d2ee, every gameplay caller passes a1=0)
-- and DYNIMPACT FirstFrameInState (0x604028) skips ApplyDamage entirely in
-- multiplayer unless the impact record carries flag 0x2000000 (ordinary
-- melee/attack records do not). Fix both: NOP the a1==0 skip and make MP
-- fall through the record-flag gate like single player
-- ---------------------------------------------------------------------------

function M.health()
	return byte_patch("health", {
		{ 0x60d2ee, "\x74\x1A", "\x90\x90" },
		{ 0x604028, "\x74\x10", "\x90\x90" },
	})
end

-- ---------------------------------------------------------------------------
-- nrjshared: NRJ (energy) inventory is per-player in MP: the wrappers
-- IncreaseNRJCharge (0x6b9470), GetNRJChargeCount (0x6b9640) and
-- DecreaseNRJChargeCount (0x6b9670) index the save struct at
-- gd+0x4fc+idx*0x1c+0x10 (SP: gd+0x4e0+0x10, idx ignored). Fix: zero the
-- idx in the MP branch of all three wrappers (shared slot-0 pool)
-- ---------------------------------------------------------------------------

function M.nrjshared()
	return byte_patch("nrjshared", {
		{ 0x6b949c, "\x8B\x44\x24\x0C", "\x31\xC0\x90\x90" },
		{ 0x6b9657, "\x8B\x44\x24\x08", "\x31\xC0\x90\x90" },
		{ 0x6b968b, "\x8B\x44\x24\x08", "\x31\xC0\x90\x90" },
	})
end

-- ---------------------------------------------------------------------------
-- nrjhud: the NRJ counter HUD is dialog index 2 on each player's igp.
-- With the nrjshared pool the value is shared, but only the acting
-- player's dialog2 gets the SetValCollected call, so the partner HUD
-- stays stale. Fix: head hook on SetValCollected; when `this` is some
-- player's dialog2, also call it on every other player's dialog2 with
-- the shared count (GetNRJChargeCount(0)) and the caller's a2/a3.
-- Identity gate keeps mission-counter callers on the original path;
-- busy flag guards the broadcast reentry
-- ---------------------------------------------------------------------------

function M.nrjhud()
	local busy = false
	return ok(
		"nrjhud",
		mixin.inject(wmtk.fns.Dialog_Collect.SetValCollected, {
			at = "head",
			ret = "void",
			args = {
				count = { t = "i32", idx = 0 },
				a2 = { t = "i32", idx = 1 },
				a3 = { t = "u32", idx = 2 },
			},
		}, function(ctx)
			if busy then
				return
			end
			const nb = math.min(4, wmtk.call(wmtk.fns.ScriptManager_G.GetNbPlayer))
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
			const shared = wmtk.call(wmtk.fns.ScriptManager_G.GetNRJChargeCount, 0)
			busy = true
			for i = 0, nb - 1 do
				const d = dialogs[i]
				if d != 0 && d != ctx.this then
					wmtk.call("Dialog_Collect::SetValCollected", d, shared, ctx.a2, ctx.a3)
				end
			end
			busy = false
		end)
	)
end

-- ---------------------------------------------------------------------------
-- allbreak: Mission_AllBreak::vfunc_84 (0x702160) is a 5-byte stub
-- `call 0x701f10; ret 4`; 0x701f10 un-breaks every recorded broken crate.
-- SP design (checkpoint reload), but in coop any player's death resurrects
-- crates in the shared world. Fix: head hook skips the body (ret 4) when
-- GetNbPlayer>=2; SP path untouched
-- ---------------------------------------------------------------------------

function M.allbreak()
	return ok(
		"allbreak",
		mixin.inject(0x702160, {
			at = "site",
			len = 5,
			expect = "\xE8\xAB\xFD\xFF\xFF",
			exit = 0x702165,
		}, function(ctx)
			if wmtk.call("ScriptManager_G::GetNbPlayer") >= 2 then
				ctx:exit() -- ret 4 at stub tail
				return
			end
			wmtk.call(0x701f10, { conv = "thiscall", this = ctx.this })
		end)
	)
end

-- ---------------------------------------------------------------------------
-- p2panels: panel minigame activation is already per-player (volume flag
-- slot41 uses pawn+0x128; action-key check reads input record
-- [(mid+0xf4)][gd+0x120] and +0xf4 equals the player index), and slot42
-- passes the activating pawn handle. But mission START/PLAY binds
-- player 0 everywhere (GetMainPlayer(0) fetches), so a P2 trigger
-- places/plays P1.
-- Fix: (a) head hook at slot42 (MissionVolumeAgent_G::RestartMission)
-- stores the activator index per template/volume in the p2owner block
-- (plus legacy panel want/saved/active for unowned fallback); (b) one
-- inject_c head hook on GetMainPlayer rewrites the slot arg by caller
-- return address and template owner (C++ gmp_bind,
-- src/coop/cpp/patches_mixin.cpp) - the old per-site bind caves; (c)
-- entry inactive cleared on MissionTemplate_G::UnSetUpMission head and
-- legacy global refreshed at MiniGame UnSetUpMission epilogue, NOT at
-- ChangeState; (d) Simon/exit input index sites read the owning
-- template's player; (e) camera cell sites index the owning template's
-- cameras[owner] via the shared entity cell; (f) exitfix/basev31 head
-- hooks clear stuck fixed-camera state on exit
-- ---------------------------------------------------------------------------

function M.p2panels()
	if already("p2panels") then
		return true
	end

	-- (a) slot42 store: stack arg0 = &entering handle (guarded in pawn_idx)
	mixin.inject("MissionVolumeAgent_G::RestartMission", {
		at = "head",
		len = 6,
		expect = "\x56\x57\x8B\x7C\x24\x0C",
		ret = "void",
		args = { handle_ptr = { t = "ptr", idx = 0 } },
	}, function(ctx)
		const idx = pawn_idx(ctx.handle_ptr)
		if idx == nil then
			return
		end
		pset(0, idx) -- want (legacy fallback)
		pset(1, idx) -- saved (survives want clear for UnSetUpHUD binds)
		pset(2, 1) -- slot42-fired flag (panel active)
		own_claim_volume(ctx.this, idx)
	end)

	-- (a2) bind triggering template to its volume's owner before any of
	-- its setup code fetches GetMainPlayer
	mixin.inject("Mission_MiniGame::SetUpMission", {
		at = "head",
		len = 9,
		expect = "\x56\x8B\xF1\x8B\x0D\x4C\xE7\x92\x00",
		ret = "void",
	}, function(ctx)
		own_claim_template(ctx.this)
	end)

	-- (b) GetMainPlayer binds via return-address whitelist (C++ handler)
	mixin.inject_c("ScriptManager_G::GetMainPlayer", {
		at = "head",
		len = 7,
		expect = "\x83\x3D\x64\xE7\x92\x00\x00",
		args = { slot = { t = "i32", idx = 0 } },
	}, "gmp_bind")

	-- capture current mission template for whitelisted GetMainPlayer call
	-- sites where the caller no longer holds this in a recoverable slot
	mixin.inject_c(0x6e3610, {
		at = "head",
		len = 5,
		expect = "\x8B\x44\x24\x04\x56",
		ret = "void",
	}, "p2_tpl_capture")
	mixin.inject_c("Mission_MiniGame::UnSetUpHUD", {
		at = "head",
		len = 5,
		expect = "\x8B\x44\x24\x04\x50",
		ret = "void",
	}, "p2_tpl_capture")
	mixin.inject_c(0x6f1a60, {
		at = "head",
		len = 8,
		expect = "\x8B\x01\x8B\x90\x24\x02\x00\x00",
		ret = "void",
	}, "p2_tpl_capture")

	-- (d) Simon/exit input index: mov reg,[pawn+0xf4] -> owning template
	-- player (fallback to legacy global want when no owner entry)
	for _, s in ipairs({
		{
			fn = 0x6ed050,
			off = 0x51,
			out = "eax",
			tpl = "esp+0xC",
			isstack = true,
			expect = "\x8B\x80\xF4\x00\x00\x00",
		},
		{
			fn = 0x6ed050,
			off = 0x8a,
			out = "ecx",
			tpl = "esp+0xC",
			isstack = true,
			expect = "\x8B\x8E\xF4\x00\x00\x00",
		},
		{
			fn = 0x6ed100,
			off = 0x51,
			out = "eax",
			tpl = "esp+0xC",
			isstack = true,
			expect = "\x8B\x80\xF4\x00\x00\x00",
		},
		{
			fn = 0x6ed100,
			off = 0x8b,
			out = "ecx",
			tpl = "esp+0xC",
			isstack = true,
			expect = "\x8B\x8E\xF4\x00\x00\x00",
		},
		{ fn = 0x6ed1b0, off = 0x64, out = "ecx", tpl = "esi", expect = "\x8B\x8F\xF4\x00\x00\x00" },
		{ fn = 0x6e3bc0, off = 0x6b, out = "eax", tpl = "edi", expect = "\x8B\x86\xF4\x00\x00\x00" },
	}) do
		const cell = s.isstack ? { stack = s.tpl, type = "ptr" } : { reg = s.tpl, type = "ptr" }
		mixin.inject(s.fn, {
			at = "stmt",
			off = s.off,
			len = 6,
			expect = s.expect,
			locals = {
				idx = { reg = s.out, type = "i32" },
				tpl = cell,
			},
		}, function(ctx)
			ctx.idx = owner_of_template(ctx.tpl)
		end)
	end

	-- (e) camfix: SetFixCamera camera resolve (site includes the GetPtr
	-- call, callback performs it). eax=&entity+0x114 bogus guard exists
	-- because startup/registration calls reach here with garbage
	mixin.inject("MissionTemplate_G::SetFixCamera", {
		at = "site",
		off = 0x225,
		len = 9,
		expect = "\x8B\x40\x04\x50\xE8\xC2\xCF\xEA\xFF",
		exit = 0x6d9b5c,
		locals = {
			eax = { reg = "eax", type = "ptr" },
			esi = { reg = "esi", type = "ptr" },
		},
	}, function(ctx)
		if ctx.eax < 0x10000 then
			ctx:exit()
			return
		end
		const want = owner_of_template(ctx.esi)
		ctx.eax = resolve_handle(cam_cell(ctx.eax, want))
	end)

	-- (e) camrestore x4: sub_6d9760 camera cell resolves (call consumed)
  const exp = "\x8B\x40\x04\x50\xE8\xCD\xD2\xEA\xFF"
	for _, s in ipairs({
		{ off = 0x3a, expect = exp },
		{ off = 0x68, expect = exp },
		{ off = 0xa6, expect = exp },
		{ off = 0xdd, expect = exp },
	}) do
		mixin.inject(0x6d9760, {
			at = "site",
			off = s.off,
			len = 9,
			expect = s.expect,
			locals = {
				eax = { reg = "eax", type = "ptr" },
				esi = { reg = "esi", type = "ptr" },
			},
		}, function(ctx)
			const want = owner_of_template(ctx.esi)
			const cell = cam_cell(ctx.eax, want)
			ctx.eax = cell != nil ? (resolve_handle(cell) ?? 0) : 0
		end)
	end

	-- (e) drv9680: FUN_6d9680 driver camera-cell resolve only
	-- (transition target = activator camera; no direct camobj state writes)
	mixin.inject(0x6d9680, {
		at = "site",
		off = 0x22,
		len = 9,
		expect = "\x8B\x40\x04\x50\xE8\xC5\xD3\xEA\xFF",
		locals = {
			eax = { reg = "eax", type = "ptr" },
			esi = { reg = "esi", type = "ptr" },
		},
	}, function(ctx)
		const want = owner_of_template(ctx.esi)
		const cell = cam_cell(ctx.eax, want)
		ctx.eax = cell != nil ? (resolve_handle(cell) ?? 0) : 0
	end)

	-- (f) exitfix: FUN_5e0e20 entry (ecx=camobj). MP exit-restore failure:
	-- SetCameraTransition snap never happens (target handle 0), frac stuck
	-- at 1.0. MP: restore saved follow offset, clear mode/transition, skip
	-- body. SP: original body untouched
	mixin.inject(0x5e0e20, {
		at = "head",
		len = 6,
		expect = "\x8B\x44\x24\x04\xD9\xE8",
		ret = "void",
		conv = "thiscall",
		stack_bytes = 4,
		args = { saved = { t = "ptr", idx = 0 } },
	}, function(ctx)
		if wmtk.call("ScriptManager_G::GetNbPlayer") < 2 then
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

	-- (f) basev31fix: MissionTemplate_G::UnSetUpMission entry. Dialog/
	-- generic template end with no camera restore leaves fixed struct
	-- stuck. C handler (fires per-template during unload; Lua latency
	-- there races teardown order into a null-this ChangeState abort)
	mixin.inject_c("MissionTemplate_G::UnSetUpMission", {
		at = "head",
		len = 6,
		expect = "\x83\xEC\x08\x53\x33\xDB",
		ret = "void",
		args = { param = { t = "u8", idx = 0 } },
	}, "cam_clear_unsetup")

	-- (c) pushwant: sub_6e3a50 exit cleanup calls sub_6d9090(0) with
	-- literal slot 0; sub_6d9090's internal GetMainPlayer return
	-- (0x6d90a0) is not in the gmp_bind whitelist, so it clears P1's
	-- input-block flags instead of the panel activator's. Replicate the
	-- site's push/call with the clamped activator slot
	mixin.inject(0x6e3a50, {
		at = "site",
		off = 0x54,
		len = 9,
		expect = "\x6A\x00\x8B\xCB\xE8\xE3\x55\xFF\xFF",
		locals = { ebx = { reg = "ebx", type = "ptr" } },
	}, function(ctx)
		wmtk.call(0x6d9090, { conv = "stdcall" }, owner_of_template(ctx.ebx))
	end)

	-- (c) clearend: MiniGame UnSetUpMission epilogue refreshes legacy
	-- global want/active from remaining per-template active entries
	mixin.inject("Mission_MiniGame::UnSetUpMission", {
		at = "return",
		off = 0x2c,
		len = 5,
		expect = "\x5E\x5B\xC2\x08\x00",
	}, function(_)
		owner_refresh_global()
	end)

	mark("p2panels")
	dbg("p2panelsfix: mixins applied")
	return true
end

-- ---------------------------------------------------------------------------
-- leveltransition: ChangeLevelVolumeAgent_G::Entering (0x6c5100) WITHMENU
-- branch fetches GetMainPlayer(0) and calls Player_G::CallMenuPause on
-- player 0's mid, so a P2-entering transition runs the pause/change-level
-- sequence on P1. Covered by the C++ gmp_bind whitelist (return addr
-- 0x6c51c1 resolves the entering pawn from edi at GetMainPlayer head);
-- requires p2panels' inject_c hook, applied earlier in on_init order
-- ---------------------------------------------------------------------------

function M.leveltransition()
	if already("leveltransition") then
		return true
	end
	mark("leveltransition")
	dbg("leveltransitionfix: covered by gmp_bind whitelist (p2panels)")
	return true
end

-- ---------------------------------------------------------------------------
-- rtctransition: VolumeRTC_G volumes preload an RTC on player enter
-- (slot36) and start a 1s move timer on player exit (slot38). The RTC then
-- binds the protagonist hard to player 0 (GetFirstCreature, PauseProtagonist
-- slotArr[0], RtcScripted Update, ... all fetch GetMainPlayer(0)), so a P2
-- trigger plays the whole transition on P1.
-- Fix: capture caves at slot36/slot38/ev6380/slot37-entry store the
-- triggering pawn index (actidx/actvalid/armed, Lua state block);
-- RtcScriptAgent::Start latches attribution (locked, armed consumed);
-- EndRTC entry sets ending (captures blocked, valid kept through body),
-- EndRTC epilogue clears. GetMainPlayer binds go through the C++ gmp_bind
-- whitelist (rtc return-address set); tail-call sites jump to GMP with
-- the rewritten slot; interp/rewriteupd rewrite stored creature handles;
-- camera cell sites index cameras[actidx] while valid. Diagnostic
-- counters mirror the old cave bytes into the state block for zzrtcprobe
-- ---------------------------------------------------------------------------

function M.rtctransition()
	if already("rtctransition") then
		return true
	end

	const blk = wmtk.state_block("rtc", 256)
	const probe2 = mixin.alloc(1024)
	const rget = |off| -> wmtk.mem.read_u8(blk + off)
	local function rset(off, v)
		wmtk.mem.write_u8(blk + off, v)
	end
	-- offsets: idx0 valid1 ctr2 locked3 armed4 site5 dump6 rewritten7
	-- ending76 recdone75 handler counters 80..128 (zzrtcprobe reads raw)
	-- 204..207: RtcScripted_G ptr stored by C Start latch (on_frame rewrites
	-- its +0x20 viewport index to actidx while locked)
	const ctrs = {}
	M.rtc_counters = ctrs
	local function bump(off)
		if off == nil then
			return
		end
		rset(off, rget(off) + 1)
	end
	local function bump_named(name, off)
		ctrs[name] = (ctrs[name] ?? 0) + 1
		bump(off)
	end
	local function actidx()
		const v = rget(0)
		return v <= 3 ? v : 0
	end
	local function act_valid()
		return rget(1) != 0 && rget(0) <= 3
	end

	const vp = { t = "ptr", idx = 0 }
	-- capture entries: C handlers (fire on the volume thread; Lua bridge
	-- is main-thread-only, so capture logic lives in src/coop/cpp/patches_mixin.cpp)
	mixin.inject_c(0x6cb2a0, {
		at = "head",
		ret = "void",
		len = 20,
		expect = "\x81\xEC\x84\x00\x00\x00\xA1\x40\x6D\x8C\x00\x33\xC4\x89\x84\x24\x80\x00\x00\x00",
		args = { handle_ptr = vp },
	}, "rtc_cap36")
	mixin.inject_c(0x6cb3a0, {
		at = "head",
		ret = "void",
		len = 9,
		expect = "\x56\x8B\xF1\x8B\x0D\x40\xE7\x92\x00",
		args = { handle_ptr = vp },
	}, "rtc_cap38")
	mixin.inject_c(
		0x6c6380,
		{ at = "head", ret = "void", len = 6, expect = "\x56\x57\x8B\x7C\x24\x0C", args = { handle_ptr = vp } },
		"rtc_cap6380"
	)
	mixin.inject_c("EvenementVolAgent_G::Inside", {
		at = "head",
		ret = "void",
		len = 20,
		expect = "\x81\xEC\x20\x01\x00\x00\xA1\x40\x6D\x8C\x00\x33\xC4\x89\x84\x24\x1C\x01\x00\x00",
		args = { handle_ptr = vp },
	}, "rtc_capinside")

	-- Start latch (RtcScriptAgent_G::Start entry) - C handler: Start can
	-- be reached from Lua exec inside a coroutine (KillRTC/PLAYRTC),
	-- where entering the main Lua stack corrupts the coroutine
	mixin.inject_c("RtcScriptAgent_G::Start", {
		at = "head",
		len = 10,
		expect = "\x8B\x44\x24\x04\x85\xC0\x56\x57\x8B\xF1",
		ret = "void",
		args = { rtc = { t = "ptr", idx = 0 } },
	}, "rtc_start_latch")

	-- No EndRTC entry hook: the old cave set ending=1 here to block
	-- captures during the body. The epilogue hook below clears
	-- valid/armed anyway, so a mid-body capture is wiped either way;
	-- the entry hook's cave replay at unload/KillRTC correlated with
	-- a purecall abort in MenuManager during PlayLevelMulti load.

	-- No EndRTC epilogue hook either: either EndRTC cave (head or
	-- return) correlates with a purecall abort in MenuManager during
	-- PlayLevelMulti unload. Stale valid/armed self-clear at next Start
	-- latch (armed=0 -> valid=0), so dropping both is safe.
	-- classicclear bind (EndRTC body): replicated GMP call, then clear
	mixin.inject("RtcScriptAgent_G::EndRTC", {
		at = "site",
		off = 0x708,
		len = 13,
		expect = "\x8B\x0D\x4C\xE7\x92\x00\x6A\x00\xE8\xBB\x9E\x01\x00",
		locals = { eax = { reg = "eax", type = "ptr" } },
	}, function(ctx)
		ctx.eax = wmtk.call("ScriptManager_G::GetMainPlayer", act_valid() ? actidx() : 0)
		bump_named("endrtc", 33)
		rset(1, 0)
	end)

	-- tail-call binds (GetFirstCreature P0/P1/def): rewrite the stack
	-- arg slot, then jump straight to GetMainPlayer (tail semantics kept)
	for _, s in ipairs({
		{
			off = 0x40,
			def = 0,
			expect = "\xC7\x44\x24\x04\x00\x00\x00\x00\x8B\x0D\x4C\xE7\x92\x00\xE9\x4D\xCC\x01\x00",
		},
		{
			off = 0x6a,
			def = 1,
			expect = "\xC7\x44\x24\x04\x01\x00\x00\x00\x8B\x0D\x4C\xE7\x92\x00\xE9\x23\xCC\x01\x00",
		},
		{
			off = 0x481,
			def = 0,
			expect = "\xC7\x44\x24\x04\x00\x00\x00\x00\x8B\x0D\x4C\xE7\x92\x00\xE9\x0C\xC8\x01\x00",
		},
	}) do
		mixin.inject("RtcScriptAgent_G::GetFirstCreature", {
			at = "site",
			off = s.off,
			len = 19,
			expect = s.expect,
			locals = { arg0 = { stack = "esp+4", type = "i32" } },
		}, function(ctx)
			ctx.arg0 = act_valid() ? actidx() : s.def
			ctx.ecx = wmtk.ptr("g_scriptManager")
			ctx:jump("ScriptManager_G::GetMainPlayer")
		end)
	end

	-- PauseProtagonist slotArr index (site in PauseProtagonist body)
	mixin.inject("RtcScriptAgent_G::PauseProtagonist", {
		at = "site",
		off = 0xea,
		len = 6,
		expect = "\x8B\x80\x28\x01\x00\x00",
		locals = {
			eax = { reg = "eax", type = "ptr" },
			ecx = { reg = "ecx", type = "i32" },
		},
	}, function(ctx)
		local slotarr = read_ptr(ctx.eax + 0x128)
		if act_valid() && slotarr != 0 then
			slotarr += actidx() * 4
		end
		ctx.eax = slotarr
	end)

	-- camera cell sites: chosen cameras[slot] resolve (call consumed)
	local function camcell_cb(ctx)
		const cell = read_ptr(ctx.eax + 0x118)
		const slot = act_valid() ? actidx() : 0
		const arg = cell == 0 ? 0 : cell + slot * 4
		ctx.eax = arg != 0 ? (resolve_handle(arg) ?? 0) : 0
	end
	for _, s in ipairs({
		{ fn = 0x696730, off = 0x1a, expect = "\x05\x14\x01\x00\x00\x8B\x40\x04\x50\xE8\x18\x03\xEF\xFF", len = 14 },
		{
			fn = "RtcScriptAgent_G::Start",
			off = 0xcf,
			expect = "\x8B\x80\x18\x01\x00\x00\x8B\x0D\x40\xE7\x92\x00\x50\xE8\xDF\xD9\xEE\xFF",
			len = 18,
		},
		{
			fn = "RtcScriptAgent_G::EndRTC",
			off = 0x271,
			expect = "\x05\x14\x01\x00\x00\x8B\x40\x04\x50\xE8\x81\xD6\xEE\xFF",
			len = 14,
		},
		{
			fn = "RtcScriptAgent_G::EndRTC",
			off = 0x4e3,
			expect = "\x05\x14\x01\x00\x00\x8B\x40\x04\x50\xE8\x0F\xD4\xEE\xFF",
			len = 14,
		},
		-- GlobalTrackMessage camera cases 0x7b/0x7c/0x7d/0x7e/0x7f
		{ fn = 0x6998d0, off = 0x6db, expect = "\x05\x14\x01\x00\x00\x8B\x40\x04\x50\xE8\xB7\xCA\xEE\xFF", len = 14 },
		{ fn = 0x6998d0, off = 0x72d, expect = "\x05\x14\x01\x00\x00\x8B\x40\x04\x50\xE8\x65\xCA\xEE\xFF", len = 14 },
		{ fn = 0x6998d0, off = 0x7ce, expect = "\x05\x14\x01\x00\x00\x8B\x40\x04\x50\xE8\xC4\xC9\xEE\xFF", len = 14 },
		{ fn = 0x6998d0, off = 0x840, expect = "\x05\x14\x01\x00\x00\x8B\x40\x04\x50\xE8\x52\xC9\xEE\xFF", len = 14 },
		{ fn = 0x6998d0, off = 0x8e8, expect = "\x05\x14\x01\x00\x00\x8B\x40\x04\x50\xE8\xAA\xC8\xEE\xFF", len = 14 },
	}) do
		mixin.inject(s.fn, {
			at = "site",
			off = s.off,
			len = s.len,
			expect = s.expect,
			locals = { eax = { reg = "eax", type = "ptr" } },
		}, camcell_cb)
	end

	-- camera cell base reads outside the above pattern (world+0x118 /
	-- add eax,0x114; mov eax,[eax+4]): leave handle storage pointer in eax
	-- so the following GetPtr/read picks cameras[slot]
	local function camcell_slot_cb(ctx)
		const cell = read_ptr(ctx.eax + 0x118)
		const slot = act_valid() ? actidx() : 0
		ctx.eax = cell == 0 ? 0 : cell + slot * 4
	end
	for _, a in ipairs({
		0x697f9a,
		0x697fbe,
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
		const is_add = a == 0x697f9a || a == 0x697fbe
		mixin.inject(a, {
			at = "site",
			off = 0,
			len = is_add ? 8 : 6,
			expect = is_add ? "\x05\x14\x01\x00\x00\x8B\x40\x04" : "\x8B\x80\x18\x01\x00\x00",
			locals = { eax = { reg = "eax", type = "ptr" } },
		}, camcell_slot_cb)
	end

	-- GTM camera restore calls RestoreVpCamera(world, 0) hardcoded viewport 0
	mixin.inject("Game_Z::RestoreVpCamera", {
		at = "head",
		len = 6,
		expect = "\xA1\x40\xE7\x92\x00\x53",
		ret = "void",
		args = { vp = { t = "i32", idx = 0 } },
	}, function(ctx)
		if act_valid() then
			ctx.vp = actidx()
		end
	end)

	-- GTM 0x2e camera bind calls SuspendVpCamera(world, scripted viewport
	-- 0) to suspend the normal viewport camera; target the activator
	mixin.inject(0x439af0, {
		at = "head",
		len = 6,
		expect = "\xA1\x40\xE7\x92\x00\x53",
		ret = "void",
		conv = "thiscall",
		stack_bytes = 4,
		args = { vp = { t = "i32", idx = 0 } },
	}, function(ctx)
		if act_valid() then
			ctx.vp = actidx()
		end
	end)

	-- track mover: substitute activator mid for player tracks (call consumed)
	for _, s in ipairs({
		{ off = 0x371, expect = "\x8B\x0D\x40\xE7\x92\x00\x57\xE8\xF3\xAB\xEE\xFF" },
		{ off = 0x397, expect = "\x8B\x0D\x40\xE7\x92\x00\x57\xE8\xCD\xAB\xEE\xFF" },
	}) do
		mixin.inject(0x69bb00, {
			at = "site",
			off = s.off,
			len = 12,
			expect = s.expect,
			locals = {
				edi = { reg = "edi", type = "ptr" },
				eax = { reg = "eax", type = "ptr" },
			},
		}, function(ctx)
			const creature = resolve_handle(ctx.edi)
			ctx.eax = creature
			if creature == 0 then
				return
			end
			if (wmtk.mem.read_u32(creature + 0x5c) & 8) == 0 then
				return
			end
			if !act_valid() || rget(3) == 0 then
				return
			end
			if wmtk.mem.read_u32(creature + 0x128) == actidx() then
				return
			end
			const mid = wmtk.call("ScriptManager_G::GetMainPlayer", actidx())
			if mid != 0 then
				ctx.eax = mid
			end
		end)
	end

	local function rewrite_record(record)
		if rget(1) == 0 || rget(3) == 0 then
			return false
		end
		const creature = resolve_handle(record + 4)
		if creature == 0 then
			return false
		end
		if (wmtk.mem.read_u32(creature + 0x5c) & 8) == 0 then
			return false
		end
		const idx = rget(0)
		if idx > 3 || wmtk.mem.read_u32(creature + 0x128) == idx then
			return false
		end
		const mid = wmtk.call("ScriptManager_G::GetMainPlayer", idx)
		if mid == 0 then
			return false
		end
		const h = wmtk.call("BaseObject_Z::GetHandle", { conv = "thiscall", this = mid })
		if h == 0 then
			return false
		end
		wmtk.mem.write_ptr(record + 4, read_ptr(h))
		return true
	end

	-- GOTO handler (0x69e1b0): rewrite record+4 before handler resolves it
	mixin.inject(0x69e1b0, {
		at = "head",
		len = 8,
		expect = "\x80\x7C\x24\x04\x00\x56\x8B\xF2",
		ret = "void",
		args = { skip = { t = "u8", idx = 0 } },
		locals = { agent = { reg = "edx", type = "ptr" } },
	}, function(ctx)
		bump_named("gotohandler", 80)
		if ctx.skip != 0 then
			return
		end
		if rewrite_record(ctx.this) then
			bump_named("gotorw", 81)
		end
	end)

	-- opcode 0xf handler (0x69dd60): same rewrite
	mixin.inject(0x69dd60, {
		at = "head",
		len = 10,
		expect = "\x55\x57\x8B\xF9\x8B\x0D\x40\xE7\x92\x00",
		ret = "void",
		locals = { agent = { reg = "edx", type = "ptr" } },
	}, function(ctx)
		bump_named("handler0f", 113)
		if rewrite_record(ctx.this) then
			bump_named("handler0frw", 114)
		end
	end)

	-- CheckEndOfGoto compare site: dump operands, jump on mismatch
	mixin.inject("RtcScriptAgent_G::CheckEndOfGoto", {
		at = "site",
		off = 0x24b,
		len = 8,
		expect = "\x8B\x55\x04\x3B\x50\x54\x75\x50",
		locals = {
			eax = { reg = "eax", type = "ptr" },
			ebp = { reg = "ebp", type = "ptr" },
			edx = { reg = "edx", type = "ptr" },
		},
	}, function(ctx)
		const want = read_ptr(ctx.ebp + 4)
		const got = read_ptr(ctx.eax + 0x54)
		wmtk.mem.write_ptr(blk + 88, want)
		wmtk.mem.write_ptr(blk + 92, got)
		ctx.edx = want
		-- overwritten cmp+jne: replicate BOTH outcomes explicitly (the
		-- cont jne would consume restored entry flags, not this cmp)
		if want == got then
			bump_named("gtpass", 96)
			ctx:jump(0x695823) -- jne fallthrough (mov ecx,[gData] here)
		else
			bump_named("gtfail", 97)
			ctx:jump(0x695873)
		end
	end)

	-- InterpNextCommand entry: dump probe block + rewrite record handles
	mixin.inject("RtcScriptAgent_G::InterpNextCommand", {
		at = "head",
		len = 6,
		expect = "\x53\x56\x8B\xF1\x32\xDB",
		ret = "void",
		args = { a = { t = "ptr", idx = 0 } },
	}, function(ctx)
		last_interp_frame = frame_no
		bump_named("interp", 115)
		if rget(1) == 0 || rget(3) == 0 then
			return
		end
		bump_named("interpdump", 128)
		const agent = ctx.this
		wmtk.mem.write_ptr(probe2, agent)
		const count = wmtk.mem.read_u32(agent + 0x80) >> 14
		wmtk.mem.write_ptr(probe2 + 4, count)
		const recs = read_ptr(agent + 0x84)
		const n = math.min(count, 240)
		if recs != 0 then
			for i = 0, n - 1 do
				wmtk.mem.write_ptr(probe2 + 8 + i * 4, read_ptr(recs + i * 0x1c))
			end
		end
		const scripted = resolve_handle(agent + 0x68)
		if scripted != 0 then
			for j = 0, 15 do
				const b = scripted + 0x118 + j * 0x3c
				wmtk.mem.write_ptr(probe2 + 256 + j * 16, read_ptr(b + 0x30))
				wmtk.mem.write_ptr(probe2 + 260 + j * 16, read_ptr(b + 0x2c))
				wmtk.mem.write_ptr(probe2 + 264 + j * 16, read_ptr(b + 0x34))
				wmtk.mem.write_u32(probe2 + 268 + j * 16, wmtk.mem.read_u8(b + 0x38))
			end
		end
		if rget(75) != 0 || recs == 0 then
			return
		end
		const idx = actidx()
		const mid = wmtk.call("ScriptManager_G::GetMainPlayer", idx)
		local h_mid = 0
		if mid != 0 then
			const h = wmtk.call("BaseObject_Z::GetHandle", { conv = "thiscall", this = mid })
			if h != 0 then
				h_mid = read_ptr(h)
			end
		end
		for i = 0, count - 1 do
			const rec = recs + i * 0x1c
			if read_ptr(rec + 4) == 0 then
				continue
			end
			const creature = resolve_handle(rec + 4)
			if creature == 0 then
				continue
			end
			if rget(74) == 0 then
				wmtk.mem.write_ptr(blk + 68, creature)
				rset(72, wmtk.mem.read_u8(creature + 0x5c))
				rset(73, wmtk.mem.read_u8(creature + 0x128))
				rset(74, 1)
			end
			if
				(wmtk.mem.read_u32(creature + 0x5c) & 8) != 0
				&& wmtk.mem.read_u32(creature + 0x128) != idx
			then
				wmtk.mem.write_ptr(rec + 4, h_mid)
				rset(75, 1)
				bump_named("recrw", 58)
			end
		end
	end)

	-- RtcScripted_G::StartTrack (0x69c810) head: redirect the node handle
	-- before RtcTrackEntry setup. Setup calls the target pawn vtable+0xd0
	-- (StopDyn/ResetDynamicState) and sets agent+0x8f0=1 on the resolved
	-- creature; finish restores vtable+0xd4 (StartDyn) and clears +0x8f0
	-- on whatever track+0x30 holds later. Rewriting only in Update leaves
	-- P1 stopped and flagged after the track retargets to P2.
	mixin.inject(0x69c810, {
		at = "head",
		len = 9,
		expect = "\x53\x56\x57\x8D\x44\x24\x10\x8B\xD9",
		ret = "void",
		args = { node = { t = "u32", idx = 0 } },
	}, function(ctx)
		if rget(1) == 0 || rget(3) == 0 then
			return
		end
		const idx = actidx()
		const h = ctx.node
		if h == 0 then
			return
		end
		wmtk.mem.write_u32(blk + 244, h)
		const obj = resolve_handle(blk + 244)
		if obj == 0 then
			return
		end
		local match_slot, match_kind = nil, nil
		const d_by_slot = {}
		for s = 0, 3 do
			const okp, d = pcall(wmtk.debug_player, s)
			if !okp || !d || !d.ok then
				continue
			end
			d_by_slot[s] = d
			if obj == d.p4a8 then
				match_slot, match_kind = s, "p4a8"
				break
			end
			if obj == d.auth_node then
				match_slot, match_kind = s, "node"
				break
			end
		end
		if match_slot == nil || match_slot == idx then
			return
		end
		local d = d_by_slot[idx]
		if d == nil then
			const okp, dn = pcall(wmtk.debug_player, idx)
			if !okp || !dn || !dn.ok then
				return
			end
			d = dn
		end
		const handle_of = |o| -> do
			if o == 0 || o == nil then
				return 0
			end
			const hp = wmtk.call("BaseObject_Z::GetHandle", { conv = "thiscall", this = o })
			return hp != 0 ? (read_ptr(hp) ?? 0) : 0
		end
		local h_new = 0
		if match_kind == "p4a8" then
			h_new = handle_of(d.p4a8)
		else
			h_new = handle_of(d.auth_node)
		end
		if h_new == 0 then
			h_new = handle_of(d.p4a8)
		end
		if h_new == 0 then
			h_new = handle_of(d.auth_node)
		end
		if h_new != 0 then
			ctx.node = h_new
			bump_named("trackstart", 208)
		end
	end)

	-- RtcScripted_G::Update entry: rewrite stored track handles whenever
	-- they hold another player; track entries fill/activate across the whole
	-- RTC (one leg per track), so keep scanning every frame instead of a
	-- one-shot latch (later legs used to fall back to player 0). Node-mode
	-- tracks store a player node handle at +0x2c as well; redirect that to
	-- the activator's node so the track starts from the activator's position.
	mixin.inject("RtcScripted_G::Update", {
		at = "head",
		len = 15,
		expect = "\xD9\x44\x24\x04\x83\xEC\x08\x55\x56\x51\xD9\x1C\x24\x8B\xF1",
		ret = "void",
		args = { a = { t = "f32", idx = 0 } },
	}, function(ctx)
		if rget(1) == 0 || rget(3) == 0 then
			return
		end
		const idx = actidx()
		const handle_value = |obj| -> do
			if obj == 0 then
				return 0
			end
			const h = wmtk.call("BaseObject_Z::GetHandle", { conv = "thiscall", this = obj })
			return h != 0 ? (read_ptr(h) ?? 0) : 0
		end
		const pawn_of = |mid| -> do
			if mid == 0 then
				return 0
			end
			const agent = read_ptr(mid + 0x84)
			return agent != 0 ? (read_ptr(agent + 0x4a4) ?? 0) : 0
		end
		const mid = wmtk.call("ScriptManager_G::GetMainPlayer", idx)
		const h_mid = handle_value(mid)
		local h_node_act = nil
		const player_nodes = {}
		for s = 0, 3 do
			const okp, d = pcall(wmtk.debug_player, s)
			if !okp || !d || !d.ok then
				continue
			end
			player_nodes[s] = { p4a8 = d.p4a8, node = d.auth_node }
		end
		for i = 0, 15 do
			const slot = ctx.this + 0x118 + i * 0x3c
			const h2c = read_ptr(slot + 0x2c)
			if h2c != 0 then
				const node_obj = resolve_handle(slot + 0x2c)
				if node_obj != 0 then
					local is_other_node = false
					for s, nd in pairs(player_nodes) do
						if node_obj == nd.p4a8 || node_obj == nd.node then
							is_other_node = s != idx
							break
						end
					end
					if is_other_node then
						if h_node_act == nil then
							h_node_act = 0
							if mid != 0 then
								const agent = read_ptr(mid + 0x84)
								const wrapper = agent != 0 ? (read_ptr(agent + 0x4a8) ?? 0) : 0
								if wrapper != 0 then
									const h =
										wmtk.call("BaseObject_Z::GetHandle", { conv = "thiscall", this = wrapper })
									h_node_act = h != 0 ? (read_ptr(h) ?? 0) : 0
								end
							end
						end
						if h_node_act != 0 then
							wmtk.mem.write_ptr(slot + 0x2c, h_node_act)
							bump_named("trackrw", 59)
						end
					end
				end
			end
			if read_ptr(slot + 0x30) != 0 then
				const creature = resolve_handle(slot + 0x30)
				if creature != 0 then
					if rget(6) == 0 then
						wmtk.mem.write_ptr(blk + 8, creature)
						rset(12, wmtk.mem.read_u8(creature + 0x5c))
						rset(13, wmtk.mem.read_u8(creature + 0x128))
						if creature == (wmtk.call("ScriptManager_G::GetMainPlayer", 0)) then
							rset(14, 1)
						end
						if creature == pawn_of(wmtk.call("ScriptManager_G::GetMainPlayer", 0)) then
							rset(15, 1)
						end
						rset(6, 1)
					end
					if
						(wmtk.mem.read_u32(creature + 0x5c) & 8) != 0
						&& wmtk.mem.read_u32(creature + 0x128) != idx
						&& h_mid != 0
					then
						wmtk.mem.write_ptr(slot + 0x30, h_mid)
						bump_named("trackrw", 59)
					end
				end
			end
		end
	end)

	-- diagnostic counters (zzrtcprobe; harmless when probe absent)
	mixin.inject("RtcScriptAgent_G::GetFirstCreature", {
		at = "head",
		ret = "void",
		len = 10,
		expect = "\x83\xEC\x18\x53\x55\x56\x8B\x74\x24\x28",
		args = { a = { t = "ptr", idx = 0 } },
	}, function(ctx)
		bump_named("gfc", 60)
	end)
	mixin.inject("Creatures_G::DoTeleportTo", {
		at = "head",
		ret = "void",
		len = 10,
		expect = "\x51\x53\x8B\xD9\x8B\x0D\x40\xE7\x92\x00",
		args = { pos = { t = "ptr", idx = 0 }, quat = { t = "ptr", idx = 1 } },
	}, function(ctx)
		wmtk.mem.write_ptr(blk + 8, ctx.this)
		bump_named("tele", 12)
	end)
	mixin.inject(
		0x69bb00,
		{ at = "head", ret = "void", len = 9, expect = "\x81\xEC\xB8\x00\x00\x00\x56\x8B\xF1" },
		function(ctx)
			bump_named("bbentry", 61)
		end
	)
	mixin.inject(
		0x69b880,
		{ at = "head", ret = "void", len = 9, expect = "\x81\xEC\x94\x00\x00\x00\x56\x8B\xF1" },
		function(ctx)
			bump_named("b880", 62)
		end
	)
	mixin.inject(0x69bb00, {
		at = "site",
		off = 0x366,
		len = 7,
		expect = "\x8B\xCE\xE8\xB3\xF9\xFF\xFF",
		locals = { esi = { reg = "esi", type = "ptr" }, ecx = { reg = "ecx", type = "ptr" } },
	}, function(ctx)
		bump_named("br30", 63)
		ctx.ecx = ctx.esi
		ctx.eax = wmtk.call(0x69b820, { conv = "thiscall", this = ctx.esi })
	end)
	mixin.inject(0x69bb00, {
		at = "site",
		off = 0x331,
		len = 10,
		expect = "\x8B\x0D\x40\xE7\x92\x00\x8D\x44\x24\x34",
		locals = {
			eax = { reg = "eax", type = "ptr" },
			ecx = { reg = "ecx", type = "ptr" },
			sp34 = { stack = "esp+0x34", type = "ptr" },
		},
	}, function(ctx)
		bump_named("br2c", 64)
		ctx.ecx = wmtk.ptr("gData")
		ctx.eax = ctx.sp34
	end)
	-- call-only site (+3): original push esi/mov esi,ecx already executed,
	-- so cont's pop esi stays balanced; callback replicates the call
	mixin.inject("RtcScriptAgent_G::EndSetup", {
		at = "site",
		off = 0x653,
		len = 5,
		expect = "\xE8\x88\xFD\xFF\xFF",
		locals = { esi = { reg = "esi", type = "ptr" }, ecx = { reg = "ecx", type = "ptr" } },
	}, function(ctx)
		bump_named("baf0", 65)
		wmtk.call(0x69b880, { conv = "thiscall", this = ctx.ecx })
	end)
	mixin.inject("RtcScriptAgent_G::PauseProtagonist", {
		at = "head",
		ret = "void",
		len = 10,
		expect = "\x83\xEC\x08\x55\x56\x57\x89\x4C\x24\x10",
		args = { pause = { t = "u8", idx = 0 } },
	}, function(ctx)
		wmtk.mem.write_ptr(blk + 100, ctx.this)
		rset(98, ctx.pause)
		bump_named("ppentry", 99)
	end)
	mixin.inject("RtcScripted_G::Update", {
		at = "site",
		off = 0xb4,
		len = 6,
		expect = "\x83\x3C\x11\x03\x75\x1E",
		locals = {
			ecx = { reg = "ecx", type = "ptr" },
			edx = { reg = "edx", type = "i32" },
		},
	}, function(ctx)
		bump_named("send77", 66)
		if wmtk.mem.read_u32(ctx.ecx + ctx.edx) != 3 then
			ctx:jump(0x69d538)
		end
	end)
	mixin.inject("RtcScriptAgent_G::CheckEndOfGoto", {
		at = "site",
		off = 0x1d2,
		len = 9,
		expect = "\x6A\x77\x8B\xCE\xE8\xE5\x38\xD9\xFF",
		locals = {
			esi = { reg = "esi", type = "ptr" },
			eax = { reg = "eax", type = "ptr" },
			ecx = { reg = "ecx", type = "ptr" },
			edx = { reg = "edx", type = "ptr" },
		},
	}, function(ctx)
		wmtk.mem.write_ptr(blk + 84, ctx.esi)
		bump_named("case15", 82)
		wmtk.call("ABC_Agent::FlushMessage", { conv = "thiscall", this = ctx.esi }, 0x77)
		const idx = read_ptr(ctx.esi + 0x118)
		ctx.ecx = idx * 7
		ctx.edx = read_ptr(ctx.esi + 0x84)
		ctx.eax = read_ptr(ctx.edx + ctx.ecx * 4)
		wmtk.mem.write_ptr(blk + 124, ctx.eax)
	end)

	mixin.inject(0x5edd20, {
		at = "head",
		ret = "void",
		len = 10,
		expect = "\x83\xEC\x10\x8B\x44\x24\x18\x56\x8B\xF1",
		args = { a1 = { t = "ptr", idx = 0 }, a2 = { t = "ptr", idx = 1 } },
	}, function(ctx)
		wmtk.mem.write_ptr(blk + 52, ctx.this)
		bump_named("smpr", 67)
	end)
	mixin.inject(0x5ede80, {
		at = "site",
		off = 8,
		len = 5,
		expect = "\x80\x7C\x24\x08\x00",
		locals = {
			esi = { reg = "esi", type = "ptr" },
			b2 = { stack = "esp+8", type = "u8" },
			a1 = { stack = "esp+4", type = "ptr" },
			a3 = { stack = "esp+0xC", type = "ptr" },
			a4 = { stack = "esp+0x10", type = "ptr" },
		},
	}, function(ctx)
		wmtk.mem.write_ptr(blk + 104, ctx.esi)
		rset(108, ctx.a1)
		rset(109, ctx.b2)
		rset(110, ctx.a3)
		rset(111, ctx.a4)
		bump_named("noninter", 112)
		-- overwritten cmp byte [esp+8],0 + jz at cont: replicate outcome
		-- (snapshot flags are entry flags; the cmp result would be lost)
		if ctx.b2 == 0 then
			ctx:jump(0x5edea0)
		else
			ctx:jump(0x5ede8f) -- jz fallthrough (cont jz would use entry flags)
		end
	end)
	mixin.inject(0x5ef020, {
		at = "site",
		off = 8,
		len = 7,
		expect = "\x80\xBE\x58\x08\x00\x00\x00",
		locals = {
			esi = { reg = "esi", type = "ptr" },
			a = { stack = "esp+4", type = "ptr" },
		},
	}, function(ctx)
		wmtk.mem.write_ptr(blk + 116, ctx.esi)
		rset(120, ctx.a)
		bump_named("inter", 121)
		-- overwritten cmp byte [esi+0x858],0: flags consumed by resume jnz
		-- at cont; flag state is not part of the snapshot, so re-derive:
		-- (cont jnz reads flags set by... snapshot flags are restored by
		-- popfd in the cave, which restores entry flags, not the cmp
		-- result. The cmp result flags are lost; jnz at cont will use
		-- restored entry flags - WRONG if they differ. Avoid by checking
		-- the byte here and jumping ourselves.)
		if wmtk.mem.read_u8(ctx.esi + 0x858) != 0 then
			ctx:jump(0x5ef038) -- jnz taken
		else
			ctx:jump(0x5ef031) -- jnz fallthrough
		end
	end)

	M.rtc_state = blk
	M.rtc_probe2 = probe2
	mark("rtctransition")
	dbg("rtctransitionfix: mixins applied")
	return true
end

-- RTC latch maintenance: EndRTC hooks were removed (their caves
-- correlated with load aborts), so release the latch once the engine no
-- longer reports a playing RTC. RTC scripts run on timed messages, so
-- InterpNextCommand can be quiet for seconds while an RTC is still
-- running; use the engine's active-RTC flag instead of an idle heuristic.
function M.on_frame(dt)
	frame_no += 1
	const st = M.rtc_state
	if st == nil then
		return
	end
	-- RtcScripted_G viewport index: Start body resets +0x20 to 0, so keep it
	-- on the triggering player's viewport while the RTC is locked
	if wmtk.mem.read_u8(st + 1) != 0 && wmtk.mem.read_u8(st + 3) != 0 then
		const sc = wmtk.mem.read_u32(st + 204)
		const idx = wmtk.mem.read_u8(st + 0)
		if sc != 0 && idx <= 3 then
			wmtk.mem.write_u32(sc + 0x20, idx)
		end
	end
	if wmtk.mem.read_u8(st + 3) == 0 && wmtk.mem.read_u8(st + 76) == 0 then
		return
	end
	if wmtk.call("RtcScriptAgent_G::IsPlayingRtc") == 0 then
		wmtk.mem.write_u8(st + 1, 0)
		wmtk.mem.write_u8(st + 3, 0)
		wmtk.mem.write_u8(st + 4, 0)
		wmtk.mem.write_u8(st + 76, 0)
		wmtk.mem.write_u8(st + 7, 0)
		wmtk.mem.write_u8(st + 75, 0)
	end
end

function M.on_init()
	for _, name in ipairs({
		"sound",
		"camera",
		"dummygen",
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
		"leveltransition",
		"rtctransition",
	}) do
		const fn = M[name]
		if type(fn) == "function" then
			const ok, res = pcall(fn)
			if ok && res then
				dbg("%s fix applied", name)
			else
				warn("%sfix failed: %s", name, tostring(res))
			end
		end
	end
end

return M
