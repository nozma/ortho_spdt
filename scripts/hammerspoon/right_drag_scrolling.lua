local native
local M = {}
local watcher

function M.stop()
    if watcher then watcher:stop(); watcher = nil end
    if native then native.stop() end
end

function M.start(excludedApps)
    M.stop()
    local loaded, module = pcall(require, "right_drag_scroll")
    if not loaded then
        hs.alert.show("右ドラッグ用モジュールを読み込めません。詳細はコンソールを確認してください")
        print(module)
        return false
    end
    native = module
    local excluded = {}
    for _, name in ipairs(excludedApps or {}) do
        excluded[name] = true
    end
    if not native.start(table.unpack(excludedApps or {})) then
        hs.alert.show("右ドラッグスクロールのHIDイベントタップを開始できません")
        return false
    end
    watcher = hs.application.watcher.new(function(name, event)
        if event == hs.application.watcher.activated then native.setEnabled(not excluded[name]) end
    end)
    watcher:start()
    local app = hs.application.frontmostApplication()
    native.setEnabled(not (app and excluded[app:name()]))
    return true
end

return M
