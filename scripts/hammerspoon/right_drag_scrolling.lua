local native = require("right_drag_scroll")
local M = {}
local watcher

function M.stop()
    if watcher then watcher:stop(); watcher = nil end
    native.stop()
end

function M.start(excludedApps)
    M.stop()
    local excluded = {}
    for _, name in ipairs(excludedApps or {}) do
        excluded[name] = true
    end
    local function update()
        local app = hs.application.frontmostApplication()
        native.setEnabled(not (app and excluded[app:name()]))
    end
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
