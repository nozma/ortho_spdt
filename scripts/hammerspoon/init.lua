local right = require("right_drag_scrolling")
local left = require("left_pixel_scroll")

local previousShutdown = hs.shutdownCallback
hs.shutdownCallback = function()
    right.stop()
    left.stop()
    if previousShutdown then previousShutdown() end
end

right.start()
left.start()
