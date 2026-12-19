-- dbg.lua - WALL-E debug / inspection helpers
--
-- Moved out of coop.lua. Everything here is read-mostly introspection for
-- console use (player chains, teleport state, memory scans, dumps); the
-- `poke_*` helpers write memory and are kept for experiments
--
-- Namespace: dbg.*   (e.g. dbg.tp_status(0), dbg.players())
-- Player slots are 0-based everywhere (slot 0 = first player)
-- wmtk.debug_player (C++) is the underlying primitive used throughout

const dbg = {}

-- Dump the state of the engine teleport path (for troubleshooting)
--   dat_8d07ac   ActiveTeleport gate (must be 1 while vfunc_13 runs)
--   agent+0xd70  pending flag on the move agent (1 = request not yet consumed)
--   agent+0xd74..0xd7c  requested x,y,z
--   agent+0xd74 mirror (dat_8f4968) = engine's "current position"
function dbg.tp_status(slot)
	const base = wmtk.exe_base()
	const d = wmtk.debug_player(tonumber(slot) ?? 0)
	if !d.ok then
		return "tp_status: chain resolution failed"
	end
	const agent = d.agent
	const active = wmtk.mem.read_u8(base + (0x8d07ac - 0x400000))
	const pending = wmtk.mem.read_u8(agent + 0xd70)
	const tx = wmtk.mem.read_f32(agent + 0xd74)
	const ty = wmtk.mem.read_f32(agent + 0xd78)
	const tz = wmtk.mem.read_f32(agent + 0xd7c)
	const m = d.mirror
	const sp = {}
	for i = 0, 2 do
		sp[i + 1] = wmtk.mem.read_f32((d.pawn ?? 0) + 0xfc + i * 4)
	end
	return string.format(
		"active=%d pending=%d req=%.2f %.2f %.2f\nmirror=%.2f %.2f %.2f\nnode=%.2f %.2f %.2f\nspawn=%.2f %.2f %.2f",
		active,
		pending,
		tx,
		ty,
		tz,
		m[1],
		m[2],
		m[3],
		d.auth?.[1] ?? 0,
		d.auth?.[2] ?? 0,
		d.auth?.[3] ?? 0,
		sp[1],
		sp[2],
		sp[3]
	)
end

-- List every player slot the engine reports, with the resolved agent and its
-- current world position. Handy to verify per-slot addressing in multiplayer
function dbg.players()
	const n = wmtk.player_count()
	const lines = { string.format("players=%d", n) }
	for i = 0, math.max(n, 1) - 1 do
		const d = wmtk.debug_player(i)
		if d.ok then
			lines[#lines + 1] = string.format(
				"[%d] world=%x mid=%x agent=%x node=%.2f %.2f %.2f",
				i,
				d.world ?? 0,
				d.mid ?? 0,
				d.agent ?? 0,
				d.auth?.[1] ?? 0,
				d.auth?.[2] ?? 0,
				d.auth?.[3] ?? 0
			)
		else
			lines[#lines + 1] = string.format("[%d] <no player>", i)
		end
	end
	return table.concat(lines, "\n")
end

-- Dump the player object chain + candidate position fields for a slot
-- (0-based, default slot 0). For finding the real transform offset
function dbg.debug_player(slot)
	const d = wmtk.debug_player(tonumber(slot) ?? 0)
	if !d.ok then
		return "debug_player: chain resolution failed"
	end
	const fmt = |p| -> p ? string.format("%.2f %.2f %.2f", p[1], p[2], p[3]) : "n/a"
	return string.format(
		"world=%.0f mid=%.0f agent=%.0f entity=%.0f pawn=%.0f p4a8=%.0f node=%.0f\nmirror: %s\nent_t:   %s\nent_dir: %s\nauth:    %s",
		d.world,
		d.mid,
		d.agent,
		d.entity,
		d.pawn ?? 0,
		d.p4a8 ?? 0,
		d.auth_node ?? 0,
		fmt(d.mirror),
		fmt(d.ent_t),
		fmt(d.ent_direct),
		fmt(d.auth)
	)
end

-- Scan memory regions for a run of three floats near (x, y, z)
--   dbg.scan_pos(x, y, z, {addr, ...}, size)
-- Returns a list of "addr+off: x y z" strings for manual inspection
function dbg.scan_pos(x, y, z, addrs, size)
	const tol = 4.0
	size = size ?? 0x8000
	const out = {}
	for _, base in ipairs(addrs) do
		const s = wmtk.mem.read_bytes(base, size)
		if !s then
			continue
		end
		const p = ffi.cast("const char*", s)
		for i = 1, #s - 11, 4 do
			const f = ffi.cast("const float*", p + i - 1)
			const a, b, c = f[0], f[1], f[2]
			if math.abs(a - x) < tol && math.abs(b - y) < tol && math.abs(c - z) < tol then
				out[#out + 1] = string.format("%.0f+0x%X: %.2f %.2f %.2f", base, i - 1, a, b, c)
			end
		end
	end
	return out
end

-- Pointer-chasing scan: BFS from each root object through plausible heap
-- pointers, scanning every visited region for a float3 near (x,y,z)
--   dbg.scan_tree(x, y, z, {addr,...}, depth, size)
-- Capped at ~400 visited nodes; read_bytes failures are skipped
function dbg.scan_tree(x, y, z, roots, depth, size)
	depth = depth ?? 2
	size = size ?? 0x4000
	const tol = 4.0
	const out, seen, queue = {}, {}, {}
	local budget = 400
	for _, r in ipairs(roots) do
		queue[#queue + 1] = { addr = r, d = 0 }
		seen[r] = true
	end
	local qi = 1
	while qi <= #queue && budget > 0 do
		const node = queue[qi]
		qi += 1
		budget -= 1
		const base, d = node.addr, node.d
		const s = wmtk.mem.read_bytes(base, size)
		if !s then
			continue
		end
		const p = ffi.cast("const char*", s)
		for i = 1, #s - 11, 4 do
			const f = ffi.cast("const float*", p + i - 1)
			const a, b, c = f[0], f[1], f[2]
			if math.abs(a - x) < tol && math.abs(b - y) < tol && math.abs(c - z) < tol then
				out[#out + 1] = string.format("%.0f+0x%X(d%d): %.2f %.2f %.2f", base, i - 1, d, a, b, c)
			end
		end
		if d < depth then
			const u = ffi.cast("const uint32_t*", p)
			const n = math.floor(math.min(#s, size) / 4)
			for j = 0, n - 1 do
				const v = u[j]
				if
					v >= 0x0100_0000
					&& v < 0x7FFF_0000
					&& (v & 3) == 0
					&& !seen[v]
					&& #queue < 4000
				then
					seen[v] = true
					queue[#queue + 1] = { addr = v, d = d + 1 }
				end
			end
		end
	end
	return out
end

-- Persistent scan storage in the Lua registry (survives console env quirks)
local function scan_slot(tag)
	const r = debug.getregistry()
	const k = "wmtk_scan_" .. tostring(tag)
	if r[k] == nil then
		r[k] = {}
	end
	return r[k]
end

-- Step 1: full-process scan at (x,y,z); stores result under `tag`
--   dbg.scan_save("a", 263, 155, 279)
function dbg.scan_save(tag, x, y, z, tol)
	const s = scan_slot(tag)
	s.f32 = wmtk.mem.scan_f32(x, y, z, tol)
	s.f64 = wmtk.mem.scan_f64(x, y, z, tol)
	return s.f32.count, s.f64.count
end

-- Step 2: after moving to (x,y,z), returns addresses from the saved scan
-- that now hold the new coords (f32 and f64 candidates)
--   dbg.scan_verify("a", newx, newy, newz)
function dbg.scan_verify(tag, x, y, z, tol)
	tol = tol ?? 1.0
	const s = scan_slot(tag)
	const close = |a, b| -> math.abs(a - b) < tol
	const verify = |addrs, is64| -> do
		const rd = is64 ? wmtk.mem.read_f64 : wmtk.mem.read_f32
		const st = is64 ? 8 : 4
		const out = {}
		for _, ad in ipairs(addrs ?? {}) do
			if close(rd(ad), x) && close(rd(ad + st), y) && close(rd(ad + 2 * st), z) then
				out[#out + 1] = ad
			end
		end
		return out
	end
	const r32 = verify(s.f32?.addrs, false)
	const r64 = verify(s.f64?.addrs, true)
	s.last32, s.last64 = r32, r64
	return r32, r64
end

-- One-shot verify + report: checks saved scan `tag` against (x,y,z), then
-- returns a string listing surviving addresses with offsets from each
-- player-chain object.   dbg.hunt("a", x, y, z[, tol])
function dbg.hunt(tag, x, y, z, tol)
	tol = tol ?? 1.0
	const a32, a64 = dbg.scan_verify(tag, x, y, z, tol)
	const d = wmtk.debug_player(0) ?? {}
	const lines = { string.format("f32 survivors: %d, f64: %d", #a32, #a64) }
	const report = |list, kind| -> do
		for _, ad in ipairs(list) do
			lines[#lines + 1] = string.format(
				"%s %d  ent%+d agent%+d player%+d mid%+d pawn%+d",
				kind,
				ad,
				ad - (d.entity ?? 0),
				ad - (d.agent ?? 0),
				ad - (d.world ?? 0),
				ad - (d.mid ?? 0),
				ad - (d.pawn ?? 0)
			)
		end
	end
	report(a32, "f32")
	report(a64, "f64")
	return table.concat(lines, "\n")
end

-- Write (x,y,z) as f32 into every address from a saved scan tag
-- Experiment: if the player stays put afterwards, the authoritative
-- transform was among the candidates
--   dbg.poke_all("b", x, y, z)
function dbg.poke_all(tag, x, y, z)
	const s = scan_slot(tag)
	local n = 0
	for _, ad in ipairs(s.last32 ?? s.f32?.addrs ?? {}) do
		if wmtk.mem.write_f32(ad, x) && wmtk.mem.write_f32(ad + 4, y) && wmtk.mem.write_f32(ad + 8, z) then
			n += 1
		end
	end
	return n
end

-- Write (x,y,z) f32 to every known live position field on agent/p4a8/node
-- If the player stays after this, bisect the field list to find the
-- authoritative one.   dbg.poke_fields(x, y, z)
function dbg.poke_fields(x, y, z)
	const d = wmtk.debug_player(0)
	if !d.ok then
		return "chain failed"
	end
	const fields = {
		{ d.agent, 0x920 },
		{ d.agent, 0x9e8 },
		{ d.agent, 0xa48 },
		{ d.agent, 0xe30 },
		{ d.agent, 0xe58 },
		{ d.p4a8, 0xcc },
		{ d.p4a8, 0x10c },
		{ d.p4a8, 0x22c },
		{ d.p4a8, 0x26c },
		{ d.p4a8, 0x64c },
		{ d.p4a8, 0x68c },
		{ d.p4a8, 0x7ac },
		{ d.p4a8, 0x7ec },
	}
	if d.auth_node then
		fields[#fields + 1] = { d.auth_node, 0x30 }
	end
	local n = 0
	for _, f in ipairs(fields) do
		if
			wmtk.mem.write_f32(f[1] + f[2], x)
			&& wmtk.mem.write_f32(f[1] + f[2] + 4, y)
			&& wmtk.mem.write_f32(f[1] + f[2] + 8, z)
		then
			n += 1
		end
	end
	return n
end

-- Write (x,y,z) f32 to every position record inside P_WALLE's resolved
-- components (InGamePlayer_G, IT_Dyn_WallE_G, IT_Dyn_Eve_G
-- IT_DynCube_WallE_G). Scans each component for triples near the CURRENT
-- pos first, then overwrites those offsets. If the player stays after
-- this, the authoritative transform lives in a component
--   dbg.poke_components(x, y, z)
function dbg.poke_components(x, y, z)
	const d = wmtk.debug_player(0)
	if !d.ok || !d.auth then
		return "chain failed"
	end
	const cx, cy, cz = d.auth[1], d.auth[2], d.auth[3]
	const f32 = |s, i| -> do
		const b1, b2, b3, b4 = s:byte(i, i + 3)
		const sign = (b4 & 128) != 0 ? -1 : 1
		const exp = ((b4 & 127) << 1) | (b3 >> 7)
		const man = ((b3 & 127) << 16) | (b2 << 8) | b1
		if exp == 255 then
			return 0 / 0
		end
		if exp == 0 then
			return sign * man * 2 ^ -149
		end
		return sign * (man + 8_388_608) * 2 ^ (exp - 150)
	end
	const out = {}
	for _, off in ipairs({ 0xf8, 0x144, 0x148, 0x14c }) do
		const h = wmtk.mem.read_u32(d.pawn + off)
		const obj = h != 0 ? (wmtk.resolve_handle(h) ?? 0) : 0
		if obj && obj != 0 then
			const s = wmtk.mem.read_bytes(obj, 0x8000)
			local n, first = 0, nil
			if s then
				for j = 1, #s - 11, 4 do
					const a, b, c = f32(s, j), f32(s, j + 4), f32(s, j + 8)
					if math.abs(a - cx) < 1.5 && math.abs(b - cy) < 1.5 && math.abs(c - cz) < 1.5 then
						if
							wmtk.mem.write_f32(obj + j - 1, x)
							&& wmtk.mem.write_f32(obj + j + 3, y)
							&& wmtk.mem.write_f32(obj + j + 7, z)
						then
							n += 1
							first = first ?? (j - 1)
						end
					end
				end
			end
			out[#out + 1] = string.format("+%X obj=%d wrote=%d first=+0x%X", off, obj, n, first ?? 0)
		else
			out[#out + 1] = string.format("+%X unresolved", off)
		end
	end
	return table.concat(out, "\n")
end

-- Dump floats across agent+0x140..0x1c0 and the position-cache triples
--   dbg.agent_dump()
function dbg.agent_dump()
	const d = wmtk.debug_player(0)
	if !d.ok then
		return "chain failed"
	end
	const out = {}
	for off = 0x140, 0x1bc, 4 do
		out[#out + 1] = string.format("+%X: %.3f", off, wmtk.mem.read_f32(d.agent + off))
	end
	const t3 = |base| -> string.format(
		"%.2f %.2f %.2f",
		wmtk.mem.read_f32(base),
		wmtk.mem.read_f32(base + 4),
		wmtk.mem.read_f32(base + 8)
	)
	out[#out + 1] = "a00: " .. t3(d.agent + 0xa00)
	out[#out + 1] = "a3c: " .. t3(d.agent + 0xa3c)
	out[#out + 1] = "a68: " .. t3(d.agent + 0xa68)
	out[#out + 1] = "9e8: " .. t3(d.agent + 0x9e8)
	return table.concat(out, "\n")
end

-- Dump floats across the pawn object's +0xf0..0x130 region - Player_G::SetLastCheckPointPosAndRot
-- stores a position vec4 at +0x108 and a vec3 at +0xfc
function dbg.pawn_dump()
	const d = wmtk.debug_player(0)
	if !d.ok then
		return "chain failed"
	end
	const out = {}
	for off = 0xf0, 0x12c, 4 do
		out[#out + 1] = string.format("+%X: %.3f", off, wmtk.mem.read_f32(d.pawn + off))
	end
	return table.concat(out, "\n")
end

-- Scan one object for float3s near the CURRENT auth position (exact coords
-- tight tol).   dbg.obj_find(size)  -> string of "obj+off: x y z" hits
function dbg.obj_find(size)
	size = size ?? 0x4000
	const d = wmtk.debug_player(0)
	if !d.ok || !d.auth then
		return "chain failed"
	end
	const x, y, z = d.auth[1], d.auth[2], d.auth[3]
	const f32 = |s, i| -> do
		const b1, b2, b3, b4 = s:byte(i, i + 3)
		const sign = (b4 & 128) != 0 ? -1 : 1
		const exp = ((b4 & 127) << 1) | (b3 >> 7)
		const man = ((b3 & 127) << 16) | (b2 << 8) | b1
		if exp == 255 then
			return 0 / 0
		end
		if exp == 0 then
			return sign * man * 2 ^ -149
		end
		return sign * (man + 8_388_608) * 2 ^ (exp - 150)
	end
	const f64 = |s, i| -> do
		const sign = (s:byte(i + 7) & 128) != 0 ? -1 : 1
		const exp = ((s:byte(i + 7) & 127) << 4) | (s:byte(i + 6) >> 4)
		if exp == 0 then
			return sign * 0
		end
		if exp == 2047 then
			return 0 / 0
		end
		local man = 0
		for k = 0, 5 do
			man = man * 256 + s:byte(i + k)
		end
		man += (s:byte(i + 6) & 15) * 2 ^ 48
		return sign * man * 2 ^ (exp - 1075)
	end
	const out = {}
	const roots = {
		player = d.world,
		mid = d.mid,
		agent = d.agent,
		entity = d.entity,
		pawn = d.pawn,
		p4a8 = d.p4a8,
		node = d.auth_node,
	}
	for name, base in pairs(roots) do
		if !base || base == 0 then
			continue
		end
		const s = wmtk.mem.read_bytes(base, size)
		if s && #s >= 24 then
			for i = 1, #s - 23, 4 do
				const a, b, c = f32(s, i), f32(s, i + 4), f32(s, i + 8)
				if math.abs(a - x) < 1.5 && math.abs(b - y) < 1.5 && math.abs(c - z) < 1.5 then
					out[#out + 1] = string.format("%s+0x%X: %.2f %.2f %.2f", name, i - 1, a, b, c)
				end
				const da, db, dc = f64(s, i), f64(s, i + 8), f64(s, i + 16)
				if math.abs(da - x) < 1.5 && math.abs(db - y) < 1.5 && math.abs(dc - z) < 1.5 then
					out[#out + 1] = string.format("%s+0x%X(d): %.2f %.2f %.2f", name, i - 1, da, db, dc)
				end
			end
		end
	end
	if #out == 0 then
		return "no hits"
	end
	return table.concat(out, "\n")
end

-- Deep scan: treat every plausible pointer in agent+0x400..0x800 as a
-- sub-object, scan 8KB of each for the current pos float3
--   dbg.deep_find()
function dbg.deep_find()
	const d = wmtk.debug_player(0)
	if !d.ok || !d.auth then
		return "chain failed"
	end
	const x, y, z = d.auth[1], d.auth[2], d.auth[3]
	const f32 = |s, i| -> do
		const b1, b2, b3, b4 = s:byte(i, i + 3)
		const sign = (b4 & 128) != 0 ? -1 : 1
		const exp = ((b4 & 127) << 1) | (b3 >> 7)
		const man = ((b3 & 127) << 16) | (b2 << 8) | b1
		if exp == 255 then
			return 0 / 0
		end
		if exp == 0 then
			return sign * man * 2 ^ -149
		end
		return sign * (man + 8_388_608) * 2 ^ (exp - 150)
	end
	const out, seen = {}, {}
	const hdr = wmtk.mem.read_bytes(d.agent + 0x400, 0x400)
	if !hdr then
		return "agent read failed"
	end
	for i = 1, #hdr - 3, 4 do
		const b1, b2, b3, b4 = hdr:byte(i, i + 3)
		const v = b1 + b2 * 256 + b3 * 65_536 + b4 * 16_777_216
		if v >= 0x0100_0000 && v < 0x7FFF_0000 && (v & 3) == 0 && !seen[v] then
			seen[v] = true
			const s = wmtk.mem.read_bytes(v, 0x2000)
			if s && #s >= 12 then
				for j = 1, #s - 11, 4 do
					const a, b, c = f32(s, j), f32(s, j + 4), f32(s, j + 8)
					if math.abs(a - x) < 1.0 && math.abs(b - y) < 1.0 && math.abs(c - z) < 1.0 then
						out[#out + 1] =
							string.format("agent+0x%X -> %d+0x%X: %.2f %.2f %.2f", 0x400 + i - 1, v, j - 1, a, b, c)
					end
				end
			end
		end
	end
	if #out == 0 then
		return "no hits"
	end
	return table.concat(out, "\n")
end

-- Generalized deep scan: chase every plausible pointer in
-- base+start..base+start+len as a sub-object, scan 8KB of each (and one
-- more level via ptrs in the first 0x400 of each hit object) for the
-- current pos float3
--   dbg.deep_find2(base, start, len)
function dbg.deep_find2(base, start, len)
	const d = wmtk.debug_player(0)
	if !d.ok || !d.auth then
		return "chain failed"
	end
	const x, y, z = d.auth[1], d.auth[2], d.auth[3]
	const f32 = |s, i| -> do
		const b1, b2, b3, b4 = s:byte(i, i + 3)
		const sign = (b4 & 128) != 0 ? -1 : 1
		const exp = ((b4 & 127) << 1) | (b3 >> 7)
		const man = ((b3 & 127) << 16) | (b2 << 8) | b1
		if exp == 255 then
			return 0 / 0
		end
		if exp == 0 then
			return sign * man * 2 ^ -149
		end
		return sign * (man + 8_388_608) * 2 ^ (exp - 150)
	end
	const out, seen = {}, {}
	local budget = 3000
	local function scan_obj(v, tag, depth)
		if seen[v] || depth > 2 || budget <= 0 then
			return
		end
		seen[v] = true
		budget -= 1
		const s = wmtk.mem.read_bytes(v, 0x2000)
		if !s || #s < 12 then
			return
		end
		for j = 1, #s - 11, 4 do
			const a, b, c = f32(s, j), f32(s, j + 4), f32(s, j + 8)
			if math.abs(a - x) < 1.0 && math.abs(b - y) < 1.0 && math.abs(c - z) < 1.0 then
				out[#out + 1] = string.format("%s+0x%X: %.2f %.2f %.2f", tag, j - 1, a, b, c)
			end
		end
		if depth < 2 then
			const hdr = wmtk.mem.read_bytes(v, 0x400)
			if hdr then
				for i = 1, #hdr - 3, 4 do
					const b1, b2, b3, b4 = hdr:byte(i, i + 3)
					const p = b1 + b2 * 256 + b3 * 65_536 + b4 * 16_777_216
					if p >= 0x0100_0000 && p < 0x7FFF_0000 && (p & 3) == 0 then
						scan_obj(p, tag .. "->" .. string.format("%X", p), depth + 1)
					end
				end
			end
		end
	end
	const hdr = wmtk.mem.read_bytes(base + start, len)
	if !hdr then
		return "read failed"
	end
	for i = 1, #hdr - 3, 4 do
		const b1, b2, b3, b4 = hdr:byte(i, i + 3)
		const p = b1 + b2 * 256 + b3 * 65_536 + b4 * 16_777_216
		if p >= 0x0100_0000 && p < 0x7FFF_0000 && (p & 3) == 0 then
			scan_obj(p, string.format("%X+0x%X", base, start + i - 1), 1)
		end
	end
	if #out == 0 then
		return "no hits"
	end
	return table.concat(out, "\n")
end

-- Resolve a P_WALLE component handle and deep-scan it (2 levels)
--   dbg.deep_find_comp(0x144)
function dbg.deep_find_comp(off)
	const d = wmtk.debug_player(0)
	if !d.ok then
		return "chain failed"
	end
	const h = wmtk.mem.read_u32(d.pawn + off)
	const obj = h != 0 ? (wmtk.resolve_handle(h) ?? 0) : 0
	if !obj || obj == 0 then
		return "unresolved"
	end
	return dbg.deep_find2(obj, 0, 0x1000)
end

-- Print vtable pointers (first dword) of interesting objects for class ID
function dbg.vtables()
	const d = wmtk.debug_player(0)
	if !d.ok then
		return "chain failed"
	end
	const trail = wmtk.mem.read_ptr(d.agent + 0x4b0)
	const out = {
		string.format("agent=%d vt=%X", d.agent, wmtk.mem.read_u32(d.agent)),
		string.format("pawn=%d vt=%X", d.pawn, wmtk.mem.read_u32(d.pawn)),
		string.format("p4a8=%d vt=%X", d.p4a8, wmtk.mem.read_u32(d.p4a8)),
		string.format("trail=%d vt=%X", trail, wmtk.mem.read_u32(trail)),
	}
	if d.auth_node then
		out[#out + 1] = string.format("node=%d vt=%X", d.auth_node, wmtk.mem.read_u32(d.auth_node))
	end
	return table.concat(out, "\n")
end

-- Resolve P_WALLE's component handles (+0xf8/+0x144/+0x148/+0x14c) and
-- scan each component for the current position; prints vtables too
function dbg.pwalle_components()
	const d = wmtk.debug_player(0)
	if !d.ok || !d.auth then
		return "chain failed"
	end
	const x, y, z = d.auth[1], d.auth[2], d.auth[3]
	const f32 = |s, i| -> do
		const b1, b2, b3, b4 = s:byte(i, i + 3)
		const sign = (b4 & 128) != 0 ? -1 : 1
		const exp = ((b4 & 127) << 1) | (b3 >> 7)
		const man = ((b3 & 127) << 16) | (b2 << 8) | b1
		if exp == 255 then
			return 0 / 0
		end
		if exp == 0 then
			return sign * man * 2 ^ -149
		end
		return sign * (man + 8_388_608) * 2 ^ (exp - 150)
	end
	const out = {}
	-- Only offsets verified as handle fields in P_WALLE::vfunc_9's decompile
	-- resolve_handle crashes on arbitrary dwords
	for _, off in ipairs({ 0xf8, 0x144, 0x148, 0x14c }) do
		const h = wmtk.mem.read_u32(d.pawn + off)
		if h != 0 then
			const obj = wmtk.resolve_handle(h)
			if obj && obj != 0 then
				local line = string.format("+%X h=%X obj=%d vt=%X", off, h, obj, wmtk.mem.read_u32(obj))
				const s = wmtk.mem.read_bytes(obj, 0x8000)
				if s then
					for j = 1, #s - 11, 4 do
						const a, b, c = f32(s, j), f32(s, j + 4), f32(s, j + 8)
						if math.abs(a - x) < 1.0 && math.abs(b - y) < 1.0 && math.abs(c - z) < 1.0 then
							line ..= string.format("  HIT+0x%X", j - 1)
						end
					end
				end
				out[#out + 1] = line
			end
		end
	end
	return table.concat(out, "\n")
end

-- Dump first n vtable entries (function VAs) of an object/address
--   dbg.vt_entries(addr_or_obj, n)
function dbg.vt_entries(obj, n)
	n = n ?? 12
	if type(obj) == "string" then
		const d = wmtk.debug_player(0)
		obj = ({ agent = d.agent, pawn = d.pawn, p4a8 = d.p4a8, player = d.world, mid = d.mid, entity = d.entity })[obj]
			?? 0
	end
	const vt = wmtk.mem.read_u32(obj)
	const out = { string.format("vt=0x%X", vt) }
	for i = 0, n - 1 do
		out[#out + 1] = string.format("+%X: 0x%X", i * 4, wmtk.mem.read_u32(vt + i * 4))
	end
	return table.concat(out, "\n")
end

-- Snapshot agent+p4a8 float fields into the registry; diff_agent reports
-- which offsets changed (physics state candidates: pos, vel, timers)
--   dbg.snap_agent("s")   -- while standing still
--   ... move
--   dbg.diff_agent("s")   -- returns changed offsets with old->new
function dbg.snap_agent(tag)
	const d = wmtk.debug_player(0)
	if !d.ok then
		return "chain failed"
	end
	const r = debug.getregistry()
	const k = "wmtk_snap_" .. tostring(tag)
	const snap = {}
	for _, base in ipairs({ d.agent, d.p4a8 }) do
		if base && base != 0 then
			const s = wmtk.mem.read_bytes(base, 0x2000)
			if s then
				snap[base] = s
			end
		end
	end
	r[k] = snap
	return "snapped"
end

function dbg.diff_agent(tag, tol)
	tol = tol ?? 0.001
	const d = wmtk.debug_player(0)
	if !d.ok then
		return "chain failed"
	end
	const r = debug.getregistry()
	const snap = r["wmtk_snap_" .. tostring(tag)]
	if !snap then
		return "no snapshot"
	end
	const f32 = |s, i| -> do
		const b1, b2, b3, b4 = s:byte(i, i + 3)
		const sign = (b4 & 128) != 0 ? -1 : 1
		const exp = ((b4 & 127) << 1) | (b3 >> 7)
		const man = ((b3 & 127) << 16) | (b2 << 8) | b1
		if exp == 255 then
			return 0 / 0
		end
		if exp == 0 then
			return sign * man * 2 ^ -149
		end
		return sign * (man + 8_388_608) * 2 ^ (exp - 150)
	end
	const out = {}
	for _, base in ipairs({ d.agent, d.p4a8 }) do
		const old = snap[base]
		const s = wmtk.mem.read_bytes(base, 0x2000)
		if old && s then
			const name = base == d.agent ? "agent" : "p4a8"
			for i = 1, math.min(#old, #s) - 3, 4 do
				const a, b = f32(old, i), f32(s, i)
				if a == a && b == b && math.abs(a - b) > tol && math.abs(a) < 1e6 && math.abs(b) < 1e6 then
					out[#out + 1] = string.format("%s+0x%X: %.3f -> %.3f", name, i - 1, a, b)
				end
			end
		end
	end
	if #out == 0 then
		return "no changes"
	end
	return table.concat(out, "\n")
end

-- Hexdump + float interpretation around an address
--   dbg.hexdump(addr[, n])  -> string
function dbg.hexdump(addr, n)
	n = n ?? 64
	const s = wmtk.mem.read_bytes(addr, n)
	if !s || #s == 0 then
		return "read failed"
	end
	const lines = {}
	for i = 1, #s, 16 do
		const hex, asc, fl = {}, {}, {}
		for j = i, math.min(i + 15, #s) do
			const b = string.byte(s, j)
			hex[#hex + 1] = string.format("%02X", b)
			asc[#asc + 1] = (b >= 32 && b < 127) ? string.char(b) : "."
		end
		-- floats at this row's start (if aligned enough)
		const f = {}
		for k = i, math.min(i + 11, #s - 3), 4 do
			const b1, b2, b3, b4 =
				string.byte(s, k), string.byte(s, k + 1), string.byte(s, k + 2), string.byte(s, k + 3)
			const sign = (b4 & 128) != 0 ? -1 : 1
			const exp = ((b4 & 127) << 1) | (b3 >> 7)
			const man = ((b3 & 127) << 16) | (b2 << 8) | b1
			if exp == 0 && man == 0 then
				f[#f + 1] = "0"
			elseif exp == 255 then
				f[#f + 1] = "nan"
			elseif exp == 0 then
				f[#f + 1] = string.format("%.2f", sign * man * 2 ^ -149)
			else
				f[#f + 1] = string.format("%.2f", sign * (man + 8_388_608) * 2 ^ (exp - 150))
			end
		end
		lines[#lines + 1] = string.format(
			"%d: %-48s %s | %s",
			addr + i - 1,
			table.concat(hex, " "),
			table.concat(asc),
			table.concat(f, " ")
		)
	end
	return table.concat(lines, "\n")
end

return dbg
