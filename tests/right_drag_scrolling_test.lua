-- Run from the repository root with lua or texlua.
package.path = "scripts/hammerspoon/?.lua;" .. package.path
local front, active, enabled, alerts, leftStarts = "Fusion", nil, nil, 0, 0
local activated = 1
local names
local native = {
    start = function(...) names = {...}; return true end,
    stop = function() end,
    setEnabled = function(value) enabled = value end,
}
hs = {
    alert = {show = function() alerts = alerts + 1 end},
    application = {
        frontmostApplication = function() return {name = function() return front end} end,
        watcher = {
            activated = activated,
            new = function(fn)
                return {
                    start = function() assert(not active); active = fn end,
                    stop = function() active = nil end,
                }
            end,
        },
    },
}
package.preload.left_pixel_scroll = function()
    return {start = function() leftStarts = leftStarts + 1 end, stop = function() end}
end
package.preload.right_drag_scroll = function() error("unavailable native module") end
dofile("scripts/hammerspoon/init.lua")
assert(leftStarts == 1 and alerts == 1 and not active)
hs.shutdownCallback()

package.preload.right_drag_scroll = function() return native end
dofile("scripts/hammerspoon/init.lua")
assert(leftStarts == 2 and not enabled and active)
-- Before frontmostApplication reflects the switch, the notification names the activated app.
active("Safari", activated)
assert(enabled)
local right = require("right_drag_scrolling")
right.start({"Safari"})
assert(#names == 1 and names[1] == "Safari")
assert(enabled and active)
active("Safari", activated)
assert(not enabled)
right.start()
active("Fusion", activated)
assert(enabled)
right.stop()
assert(not active)
