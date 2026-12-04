local right = require("right_drag_scrolling")
local left = require("left_pixel_scroll")

local previousShutdown = hs.shutdownCallback
hs.shutdownCallback = function()
    right.stop()
    left.stop()
    if previousShutdown then previousShutdown() end
end

local excludedApps = {
    "Plasticity",
    "Bambu Studio",
    "Fusion",
    "SolidCraft",
}
right.start(excludedApps)
left.start()
