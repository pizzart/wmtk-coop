-- coop.lua - WALL-E local split-screen co-op
-- Exposes the coop module: start/stop/status/teleport and ImGui panel.
-- Engine crash patches live in patches.lua; debug helpers in dbg.lua.

const log = wmtk.log.info
const warn = wmtk.log.warn
const ui = wmtk.ui

const coop = {}

const S = {
	char_ids = { 1, 2 },
	player_count_setup = 2,
}

const PERSONAS = {
	"P_WALLE",
	"P_WCLEAN",
	"P_W_BUTT",
	"P_EVE",
	"P_EVEW",
	"P_WOFI",
	"P_WA_EXT",
	"P_WLIGHT",
	"P_W_BLUE",
}

const current_world = wmtk.world.get_current
const exec = wmtk.exec
const is_rtc_playing = || -> wmtk.call(wmtk.fns.RtcScriptAgent_G.IsPlayingRtc) != 0

-- PlayLevelMulti needs menu dialogs closed to load
local function prepare_level_load()
	for _ = 1, 40 do
		if wmtk.menu_dialog_count() == 0 then
			break
		end
		wmtk.close_menu_dialogs()
		wmtk.thread.wait(0.05)
	end
	wmtk.thread.wait(0.1)
end

-- Level load hangs if an RTC is still active
local function wait_rtc_finished()
	for _ = 1, 1200 do
		if !is_rtc_playing() then
			return true
		end
		wmtk.thread.wait(0.05)
	end
	warn("wmtk: coop: RTC still active after wait")
	return false
end

-- Wait for level load, intro RTC and post-load dialog before continuing
local function wait_mp_loaded(want_players)
	wmtk.thread.wait(0.5)
	local loaded = false
	for _ = 1, 1200 do
		if wmtk.menu_dialog_count() > 0 then
			wmtk.close_menu_dialogs()
		end
		const x = wmtk.get_position(0)
		if x != nil && wmtk.player_count() >= want_players then
			loaded = true
			break
		end
		wmtk.thread.wait(0.05)
	end
	if !loaded then
		warn("wmtk: coop: level load wait timed out")
		return false
	end
	if is_rtc_playing() then
		wait_rtc_finished()
	end
	local quiet = 0
	for _ = 1, 400 do
		if is_rtc_playing() then
			wait_rtc_finished()
			quiet = 0
    else
    quiet += 1
    if quiet >= 20 then
      return true
    end
		end

		-- if wmtk.menu_dialog_count() > 0 then
		-- 	wmtk.close_menu_dialogs()
		-- 	quiet = 0
		-- else
		-- end
		wmtk.thread.wait(0.05)
	end
	warn("wmtk: coop: post-load wait timed out")
	return false
end

function coop.start()
	const world = current_world()
	const characters = {}
	for i, idx in ipairs(S.char_ids) do
		characters[i] = PERSONAS[idx]
	end

	const parts = { "PlayLevelMulti", world }
	for _, character in ipairs(characters) do
		parts[#parts + 1] = character
	end
	const cmd = table.concat(parts, " ")

	wmtk.thread.defer(function()
		wait_rtc_finished()
		prepare_level_load()
		wait_rtc_finished()
		-- load chapter instead of bare level
		const auto_chapter = wmtk.addr(wmtk.vars.g.g_autoChapterMode)
		wmtk.mem.write_u8(auto_chapter, 1)

		exec(cmd)
		wait_mp_loaded(S.player_count_setup)
		exec("SetSPLIT")
		exec("SetSplitType "..tostring(S.player_count_setup))
		const x, y, z = wmtk.get_position(0)
		if x != nil then
		for i = 0, S.player_count_setup - 1 do
				coop.teleport(x + 1, y, z, i, true)
			end
		end
		const gd = wmtk.g.game_data()
		const sp = wmtk.mem.read_bytes(gd + 0x4e0, 0x1c)
		for slot = 0, S.player_count_setup - 1 do
			wmtk.mem.write_bytes(gd + 0x4fc + slot * 0x1c, sp)
		end
	end)
end

function coop.stop()
	const world = current_world()
	if world then
		wmtk.thread.defer(function()
			prepare_level_load()
			wait_rtc_finished()
			wmtk.exec_console(string.format("SwitchGameToMono %s", world))
			log("wmtk: co-op disabled")
		end)
	end
end

-- Teleport through the game's own teleport request (no rubber-band).
-- Saves/restores spawn unless set_spawn; returns queued count (-1 on fail).
function coop.teleport(x, y, z, slot, set_spawn)
	const s = slot ? tonumber(slot) : nil
	return wmtk.teleport(tonumber(x), tonumber(y), tonumber(z), s, set_spawn ? true : false)
end

-- Teleport another player slot to p_to_get's position
function coop.teleport_from_to(p_to_tp, p_to_get)
	const x, y, z = wmtk.get_position(p_to_get)
	if x == nil || y == nil || z == nil then
		return
	end
	return wmtk.teleport(x, y, z, p_to_tp, false)
end

function coop.status()
	const world = current_world() ?? "?"
	return string.format("wmtk: players=%d world=%s", S.player_count_setup, world)
end

function coop.on_imgui()
	if !wmtk.overlay_open() then
		return
	end

	ui.begin("multiplayer mod")
	const changed, players = ui.slider_int("Players", S.player_count_setup, 2, 4, nil, ui.slider_flags.always_clamp)
	if changed then
		S.player_count_setup = players
		for i = #S.char_ids, 1, -1 do
			if i > S.player_count_setup then
				S.char_ids[i] = nil
			end
		end
	end
	if wmtk.player_count() == 1 then
		if ui.button("Enable") then
			coop.start()
		end
	else
		if ui.button("Disable") then
			coop.stop()
		end
	end

	local x_avail, _ = ui.get_content_region_avail()
	for i = 1, S.player_count_setup do
		local _, s = ui.calc_text_size(tostring(i))
		ui.set_next_item_width(x_avail / S.player_count_setup - s * 2)
		S.char_ids[i] = ui.combo(string.format("%d", i), S.char_ids[i] ?? 1, PERSONAS)
		ui.same_line()
	end
	ui.new_line()

	ui.text(coop.status())
	ui.text(
		string.format(
			"engine_ready=%d tsc=0x%08X level=0x%08X",
			wmtk.engine_ready() ? 1 : 0,
			math.floor(wmtk.g.tsc_state() ?? 0),
			math.floor(wmtk.g.level() ?? 0)
		)
	)
	ui.end_()
end

function coop.on_init()
	log("coop: loaded - use the mod panel")
end

return coop
