-- zzrtcprobe.lua TEMP diagnostic (delete after PLAN_T1R diagnosis)
-- state v9: +0 idx +1 valid +2 caps +3 lock +4 armed +5 siteid +76 ending
-- +80 gotohit +81 gotorew +82 case15blk +84 case15agent +88 rechandle +92 cmp54
-- +96 gopass +97 gofail +98 pplast +99 ppcnt +100 ppagent +104 nonagent
-- +108..111 nonargs +112 noncnt +116 interactagent +120 interarg +121 intercnt +124 rectype
local last = nil
local frame = 0
local lastpos = nil
local lastposframe = -999

local function pos(slot)
	const ok, x, y, z = pcall(wmtk.get_position, slot)
	if !ok || x == nil then
		return nil
	end
	return x, y, z
end

local function posstr(slot)
	const x, y, z = pos(slot)
	if x == nil then
		return "?"
	end
	return string.format("%.0f,%.0f,%.0f", x, y, z)
end

const u32 = |a| -> do
	const ok, v = pcall(wmtk.mem.read_u32, a)
	return ok ? v : nil
end

local function ubyte(a)
	const ok, v = pcall(wmtk.mem.read_bytes, a, 1)
	if ok && v then
		return v:byte(1)
	end
	return nil
end

local function agentidx(agent)
	if !agent || agent <= 0x10000 then
		return "?"
	end
	const pawn = u32(agent + 0x4a4)
	if !pawn || pawn <= 0x10000 then
		return "?"
	end
	const v = u32(pawn + 0x128)
	if v then
		return tostring(v)
	end
	return "?"
end

local function classify(h)
	if !h || h <= 0x10000 then
		return "-"
	end
	const ok, o = pcall(wmtk.resolve_handle, h)
	if !ok || !o || o <= 0x10000 then
		return string.format("h%.0f?", h)
	end
	for slot = 0, 1 do
		const okd, d = pcall(wmtk.debug_player, slot)
		if !okd || !(d?.ok) then
			continue
		end
		if o == d.mid then
			return "mid" .. slot
		end
		if o == d.pawn then
			return "pawn" .. slot
		end
		if o == d.agent then
			return "agent" .. slot
		end
	end
	return string.format("o%.0f(f5c=%s,idx=%s)", o, tostring(u32(o + 0x5C)), tostring(u32(o + 0x128)))
end

const f32 = |a| -> do
	const ok, v = pcall(wmtk.mem.read_f32, a)
	return ok ? v : nil
end

local function slotcam(slot)
	const ok, d = pcall(wmtk.debug_player, slot)
	if !ok || !(d?.ok) || !(d?.world) || d.world <= 0x10000 then
		return "?"
	end
	const cell = u32(d.world + 0x118)
	if !cell || cell <= 0x10000 then
		return "?"
	end
	const h = u32(cell + slot * 4)
	if !h then
		return "?"
	end
	const ok2, user = pcall(wmtk.resolve_handle, h)
	if !ok2 || !user || user <= 0x10000 then
		return "?"
	end
	const h2 = u32(user + 0x60)
	if !h2 then
		return "?"
	end
	const ok3, cam = pcall(wmtk.resolve_handle, h2)
	if !ok3 || !cam || cam <= 0x10000 then
		return "?"
	end
	const mode = u32(cam + 0xD4)
	const pend = u32(cam + 0xD8)
	const dc = ubyte(cam + 0xDC)
	const frac = f32(cam + 0x4E0)
	const cx, cy, cz = f32(cam + 0x554), f32(cam + 0x558), f32(cam + 0x55C)
	if mode == nil then
		return "?"
	end
	return string.format(
		"mode=%s pend=%s dc=%s frac=%.2f pos=%.0f,%.0f,%.0f",
		tostring(mode),
		tostring(pend),
		tostring(dc),
		frac ?? -1,
		cx ?? 0,
		cy ?? 0,
		cz ?? 0
	)
end

local lastdump = nil
local function dumplogs()
	const st2 = wmtk.patches.rtc_probe2
	if !st2 then
		return
	end
	const agent = u32(st2)
	const count = u32(st2 + 4)
	if !agent || agent == 0 || !count then
		return
	end
	const key = string.format("%.0f/%d", agent, count)
	if key == lastdump then
		return
	end
	lastdump = key
	const nread = math.min(count, 240)
	const ok, ops = pcall(wmtk.mem.read_bytes, st2 + 8, nread)
	local hex = ""
	if ok && ops then
		for i = 1, #ops do
			hex ..= string.format("%02x", ops:byte(i))
		end
	end
	const ok2, subs = pcall(wmtk.mem.read_bytes, st2 + 256, 256)
	local subinfo = ""
	if ok2 && subs then
		for i = 0, 15 do
			const b = i * 16
			const h30 = subs:byte(b + 1)
				+ subs:byte(b + 2) * 256
				+ subs:byte(b + 3) * 65_536
				+ subs:byte(b + 4) * 16_777_216
			const h2c = subs:byte(b + 5)
				+ subs:byte(b + 6) * 256
				+ subs:byte(b + 7) * 65_536
				+ subs:byte(b + 8) * 16_777_216
			const h34 = subs:byte(b + 9)
				+ subs:byte(b + 10) * 256
				+ subs:byte(b + 11) * 65_536
				+ subs:byte(b + 12) * 16_777_216
			const b38 = subs:byte(b + 13)
			if h30 > 0x10000 || h2c > 0x10000 || h34 > 0x10000 then
				subinfo ..= string.format(
					" [%d]30=%s 2c=%s 34=%s 38=%d",
					i,
					classify(h30),
					classify(h2c),
					classify(h34),
					b38
				)
			end
		end
	end
	wmtk.log.info("[zzrtc-dump] agent=%.0f count=%d ops=%s subs:%s", agent, count, hex, subinfo)
end

local function slotinfo(slot)
	const ok, d = pcall(wmtk.debug_player, slot)
	if !ok || !(d?.ok) || !(d?.agent) || d.agent <= 0x10000 then
		return "?"
	end
	const a = d.agent
	return string.format(
		"954=%s/870=%s/858=%s/859=%s",
		tostring(u32(a + 0x954)),
		tostring(ubyte(a + 0x870)),
		tostring(ubyte(a + 0x858)),
		tostring(ubyte(a + 0x859))
	)
end

function wmtk.hooks.on_frame()
	frame += 1
	dumplogs()
	const st = wmtk.patches.rtc_state
	if !st then
		return
	end
	const s = wmtk.mem.read_bytes(st, 256)
	if !s then
		return
	end
	const idx, valid, caps, locked, armed, siteid = s:byte(1), s:byte(2), s:byte(3), s:byte(4), s:byte(5), s:byte(6)
	const ending = s:byte(77)
	const gotohit, gotorew, blk15 = s:byte(81), s:byte(82), s:byte(83)
	const gopass, gofail = s:byte(97), s:byte(98)
	const pplast, ppcnt = s:byte(99), s:byte(100)
	const noncnt, intercnt = s:byte(113), s:byte(122)
	const interarg = s:byte(121)
	const rwrec, rwtrk = s:byte(59), s:byte(60)
	const caseagent = string.format("%.0f", u32(st + 84) ?? -1)
	const ppagent = string.format("%.0f", u32(st + 100) ?? -1)
	const nonagent = agentidx(u32(st + 104))
	const interactagent = agentidx(u32(st + 116))
	const camdrv, startcam, endcam1, endcam2, slotpath = s:byte(123), s:byte(124), s:byte(78), s:byte(79), s:byte(80)
	const h0f, h0frew, interpcnt = s:byte(114), s:byte(115), s:byte(116)
	const dumpcnt = s:byte(129)
	const rectype = u32(st + 124)
	const recinfo = string.format(
		"rec=%.0f cmp54=%.0f nonargs=%d%d%d%d",
		u32(st + 88) ?? -1,
		u32(st + 92) ?? -1,
		s:byte(109),
		s:byte(110),
		s:byte(111),
		s:byte(112)
	)
	const x0, y0, z0 = pos(0)
	const x1, y1, z1 = pos(1)
	local moved = false
	if x0 != nil && lastpos != nil && frame - lastposframe >= 30 then
		const d0 = math.abs(x0 - lastpos[1]) + math.abs(z0 - lastpos[3])
		local d1 = 9999
		if x1 != nil && lastpos?.[4] != nil then
			d1 = math.abs(x1 - lastpos[4]) + math.abs(z1 - lastpos[6])
		end
		moved = d0 > 5 || d1 > 5
	end
	const si0, si1 = slotinfo(0), slotinfo(1)
	const sc0, sc1 = slotcam(0), slotcam(1)
	local key = idx
	key ..= "/"
	key ..= valid
	key ..= "/"
	key ..= caps
	key ..= "/"
	key ..= locked
	key ..= "/"
	key ..= armed
	key ..= "/"
	key ..= ending
	key ..= "/"
	key ..= gotohit
	key ..= "/"
	key ..= gotorew
	key ..= "/"
	key ..= blk15
	key ..= "/"
	key ..= gopass
	key ..= "/"
	key ..= gofail
	key ..= "/"
	key ..= ppcnt
	key ..= "/"
	key ..= noncnt
	key ..= "/"
	key ..= intercnt
	key ..= "/"
	key ..= caseagent
	key ..= "/"
	key ..= ppagent
	key ..= "/"
	key ..= nonagent
	key ..= "/"
	key ..= interactagent
	key ..= "/"
	key ..= si0
	key ..= "/"
	key ..= si1
	key ..= "/"
	key ..= camdrv
	key ..= "/"
	key ..= slotpath
	key ..= "/"
	key ..= h0f
	key ..= "/"
	key ..= h0frew
	key ..= "/"
	key ..= interpcnt
	key ..= "/"
	key ..= dumpcnt
	key ..= "/"
	key ..= sc0
	key ..= "/"
	key ..= sc1
	if key != last || moved || frame % 1800 == 0 then
		wmtk.log.info(
			"f=%d idx=%d valid=%d caps=%d lock=%d armed=%d end=%d site=%d goto=%d/%d blk15=%d caseagent=%s gopass=%d gofail=%d pp=%s(last=%d,cnt=%d) non=%s(cnt=%d) inter=%s(arg=%d,cnt=%d) rectype=%s rec=%s rwrec=%d rwtrk=%d cam=%d/%d/%d/%d slot=%d h0f=%d/%d interp=%d dump=%d cam0[%s] cam1[%s] s0[%s] s1[%s] p0=%s p1=%s",
			frame,
			idx,
			valid,
			caps,
			locked,
			armed,
			ending,
			siteid,
			gotohit,
			gotorew,
			blk15,
			caseagent,
			gopass,
			gofail,
			ppagent,
			pplast,
			ppcnt,
			nonagent,
			noncnt,
			interactagent,
			interarg,
			intercnt,
			tostring(rectype),
			recinfo,
			rwrec,
			rwtrk,
			camdrv,
			startcam,
			endcam1,
			endcam2,
			slotpath,
			h0f,
			h0frew,
			interpcnt,
			dumpcnt,
			sc0,
			sc1,
			si0,
			si1,
			posstr(0),
			posstr(1)
		)
		if moved then
			lastpos = { x0, y0, z0, x1, y1, z1 }
			lastposframe = frame
		end
		last = key
	end
end
