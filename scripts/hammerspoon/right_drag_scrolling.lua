local native = require("right_drag_scroll")
local M = {}
local watcher
local excluded = {Plasticity = true, ["Bambu Studio"] = true, Fusion = true}

local function update()
    local app = hs.application.frontmostApplication()
    native.setEnabled(not (app and excluded[app:name()]))
end

function M.stop()
    if watcher then watcher:stop(); watcher = nil end
    native.stop()
end

function M.start()
    M.stop()
    update()
    if not native.start() then
        hs.alert.show("右ドラッグスクロールのHIDイベントタップを開始できません")
        return false
    end
    watcher = hs.application.watcher.new(function(_, event)
        if event == hs.application.watcher.activated then update() end
    end)
    watcher:start()
    return true
end

return M
