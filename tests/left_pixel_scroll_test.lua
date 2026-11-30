-- Run from the repository root with lua or texlua.
local clock, poll, receive, outputY = 0, nil, nil, 0
local natural = "1"
local function noop() end
local function chain(self) return self end
local port = {baudRate = chain, shouldEchoReceivedData = chain, open = chain,
              close = noop, sendData = noop}
function port:callback(fn)
    receive = fn
    return self
end

hs = {
    execute = function() return natural, true end,
    plist = {readString = function()
        return {{IOObjectClass = "IOUSBHostDevice", idVendor = 0xFEED, idProduct = 0,
                 IORegistryEntryChildren = {{IOCalloutDevice = "test"}}}}
    end},
    serial = {newFromPath = function() return port end},
    timer = {
        absoluteTime = function() return clock end,
        doEvery = function(interval, fn)
            if interval == 0.008 then poll = fn end
            return {stop = noop}
        end,
    },
    eventtap = {
        checkKeyboardModifiers = function() return {} end,
        event = {
            properties = {scrollWheelEventScrollPhase = 1, scrollWheelEventMomentumPhase = 2},
            newScrollEvent = function(delta)
                return {setProperty = noop, post = function() outputY = outputY + delta[2] end}
            end,
        },
    },
}

local scroll = dofile("scripts/hammerspoon/left_pixel_scroll.lua")
local function frame(pixels, horizontal)
    clock = clock + 8000000
    outputY = 0
    poll()
    receive(port, "received", ("LSP1 %d %d\n"):format((horizontal or 0) * 64, pixels * 64))
    return outputY
end

for _, setting in ipairs({"0", "1"}) do
    natural = setting
    local down = setting == "0" and 1 or -1
    scroll.start()
    frame(0)
    for _ = 1, 12 do frame(20) end
    for _ = 1, 7 do frame(0) end
    assert(outputY * down > 0, "expected downward coast")
    assert(frame(-1) * down > 0, "one small backstep should keep the bridge")
    frame(-1)
    for _ = 1, 10 do
        assert(frame(-1) == -down, "sustained slow reversal should follow the ball")
    end
    scroll.stop()

    scroll.start()
    frame(0)
    for _ = 1, 10 do frame(16) end
    assert(frame(-40) == -40 * down)
    for _ = 1, 7 do
        assert(frame(0) == 0, "a brief reversal must cancel the previous launch direction")
    end
    for _ = 1, 10 do frame(-16) end
    for _ = 1, 3 do frame(0) end
    assert(outputY * down < 0, "a sustained reverse stroke can launch its own momentum")
    scroll.stop()

    scroll.start()
    frame(0)
    for _ = 1, 12 do frame(20) end
    for _ = 1, 7 do frame(0) end
    assert(frame(0, 5) * down > 0, "tolerate a sideways opening")
    frame(0, 5)
    for _ = 1, 4 do
        assert(frame(0, 5) == 0, "a sustained horizontal turn must cancel the vertical bridge")
    end
    scroll.stop()
end
