-- init.lua - single co-op mod entry (folder mod "coop")
-- Loads local modules, wires returned functions into _wmtk.hooks, and
-- exposes the mod API on wmtk.mods.coop for console use.

require("asm")
const patches = require("patches")
const dbg = require("dbg")
const coop = require("coop")

return {
	_wmtk = {
		hooks = {
			on_init = || -> do
				patches.on_init()
				coop.on_init()
			end,
			on_frame = |dt| -> do
				patches.on_frame(dt)
			end,
			on_imgui = || -> do
				coop.on_imgui()
			end,
		},
	},
	coop = coop,
	patches = patches,
	dbg = dbg,
}
