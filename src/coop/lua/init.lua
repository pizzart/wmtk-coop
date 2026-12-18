-- init.lua - single co-op mod entry (folder mod "coop")
-- Loads local modules, wires returned functions into _wmtk.hooks, and
-- exposes the mod API on wmtk.mods.coop for console use.

require("asm")
local patches = require("patches")
local dbg = require("dbg")
local coop = require("coop")

return {
	_wmtk = {
		hooks = {
			on_init = function()
				patches.on_init()
				coop.on_init()
			end,
			on_frame = function(dt)
				patches.on_frame(dt)
			end,
			on_imgui = function()
				coop.on_imgui()
			end,
		},
	},
	coop = coop,
	patches = patches,
	dbg = dbg,
}
