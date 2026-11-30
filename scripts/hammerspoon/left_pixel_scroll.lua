-- SPDX-License-Identifier: GPL-2.0-or-later
-- Right ball and Vial use their normal HID interfaces. Only the left ball uses CDC.
local M = {}
local port, pollTimer, reconnectTimer
local buffer, remainderX, remainderY, sent = "", 0, 0, nil
local request = "LSP1\n" .. string.rep("\0", 11)
local unitsPerPixel = 64 -- firmware units are 1/256 wheel count: 4 px per wheel count
local sign = 1

-- All speeds below are in the existing direct-scroll pixel scale.
local flickSpeed, minimumFastTime, releaseDelay = 500, 0.024, 0.012
-- Fitted to the normalized momentum distance of the reference trackpad.
local earlyDecay, lateDecay, transitionTime = 0.34, 0.20, 0.20
local coastAge, maxCarrySpeed = 0, 5500
local carryX, carryY, carryStart = 0, 0, nil
local repeatDistance, bridgeSpeed, inheritedFraction = 0, 0, 1
local reverseDistance, sidewaysDistance = 0, 0
local carryProbe, retouchStart
local handoff
local quietFrames = 0
local recent = {}
local strokeGap, frameTimeout = 0.032, 0.050
local previousFrame, lastMotion, fastSince
local velocityX, velocityY, launchX, launchY = 0, 0, 0, 0
local coasting, coastX, coastY = false, 0, 0

local function resetMotion()
    repeatDistance, bridgeSpeed, inheritedFraction = 0, 0, 1
    reverseDistance, sidewaysDistance = 0, 0
    carryProbe, retouchStart, handoff = nil, nil, nil
    quietFrames = 0
    recent = {}
    carryX, carryY, carryStart = 0, 0, nil
    previousFrame, lastMotion, fastSince = nil, nil, nil
    velocityX, velocityY, launchX, launchY = 0, 0, 0, 0
    coasting, coastX, coastY, coastAge = false, 0, 0, 0
end

local decayWindow, historyTime = 0.032, 0.200
local function meanVelocity(startTime, endTime)
    local x, y = 0, 0
    for _, sample in ipairs(recent) do
        local overlap = math.min(endTime, sample.finish) - math.max(startTime, sample.start)
        if overlap > 0 then
            local share = overlap / (sample.finish - sample.start)
            x, y = x + sample.x * share, y + sample.y * share
        end
    end
    return x / (endTime - startTime), y / (endTime - startTime)
end

local function releaseBoost(now, dt)
    local speed = math.sqrt(launchX * launchX + launchY * launchY)
    if speed == 0 then return 1 end
    local function along(index)
        local finish = lastMotion - index * decayWindow
        local x, y = meanVelocity(finish - decayWindow, finish)
        local projection = (x * launchX + y * launchY) / speed
        if projection < 0.85 * math.sqrt(x * x + y * y) then return 0 end
        return projection
    end
    local fast, middle, tail = along(2), along(1), along(0)
    if fast < 4000 or middle <= 0 or middle >= fast * 0.8 or
       tail <= 0 or tail >= middle * 0.7 or tail >= fast * 0.25 then
        return 1
    end
    -- Trace the sustained drop backwards. Stop at the first plateau or reversal.
    local onset = fast
    for index = 2.25, historyTime / decayWindow - 1, 0.25 do
        local earlier = along(index)
        if earlier <= onset then break end
        onset = earlier
    end
    -- Limit the boost to the distance actually delivered in the preceding 48 ms.
    local window = 0.048
    local dx, dy = 0, 0
    for _, sample in ipairs(recent) do
        if sample.finish > lastMotion - window then
            dx, dy = dx + sample.x, dy + sample.y
        end
    end
    local available = window - (now - lastMotion) + dt
    if available <= 0 then return 1 end
    local distancePerSpeed = earlyDecay * (1 - math.exp(-available / earlyDecay))
    local target = (dx * launchX + dy * launchY) / speed / distancePerSpeed
    local bonus = math.min((onset - speed) * 0.15, speed, 1600, math.max(0, target - speed))
    return 1 + math.max(0, bonus) / speed
end

-- Look for two same-direction 20 ms windows on the descending side of a fast flick.
local function beginHandoff(now, dx, dy, dt)
    local window = 0.020
    local ax, ay = meanVelocity(now - 2 * window, now - window)
    local peak = math.sqrt(ax * ax + ay * ay)
    -- A confirmed repeat flick can enter the same deceleration curve at a lower peak.
    local alignedRepeat = carryStart and not carryProbe and
        ax * carryX + ay * carryY >= 0.8 * peak * math.sqrt(carryX * carryX + carryY * carryY)
    if peak < (alignedRepeat and 4500 or 8000) then return end
    local ux, uy = ax / peak, ay / peak
    local bx, by = meanVelocity(now - window, now)
    local measured = bx * ux + by * uy
    if measured < 0.9 * math.sqrt(bx * bx + by * by) or measured > peak * 0.8 then return end
    local previous = recent[#recent - 1]
    if not previous or previous.finish < now - dt - 0.001 then return end
    local prior = (previous.x * ux + previous.y * uy) / (previous.finish - previous.start)
    local current = (dx * ux + dy * uy) / dt
    if current <= 0 or current > peak * 0.85 then return end
    local start = math.min(measured, prior)
    if start < 2000 then return end
    return {ux = ux, uy = uy, speed = start, reference = math.min(peak, 18500), floor = measured,
            start = now, lastInput = now}
end

local function momentum(now, dx, dy, dt)
    if dt <= 0 or dt > frameTimeout then
        resetMotion()
        previousFrame = now
        return 0, 0
    end
    previousFrame = now
    local moving = dx ~= 0 or dy ~= 0
    if handoff and moving then
        local along = (dx * handoff.ux + dy * handoff.uy) / dt
        local rawSpeed = math.sqrt(dx * dx + dy * dy) / dt
        local gap = now - handoff.lastInput
        -- After the crossfade, tolerate one tiny backstep in the physical tail.
        local elapsed = now - handoff.start
        local smallBackstep = along < 0 and elapsed >= 0.040 and
                              dx * dx + dy * dy <= 4 and not handoff.usedBackstep
        if gap >= 0.024 or elapsed >= 0.160 or (along < 0 and not smallBackstep) or
           (rawSpeed > 800 and
            (along < 0.7 * rawSpeed or
             along > handoff.floor * 1.8 + 1200)) then
            handoff = nil
        else
            handoff.lastInput = now
            if smallBackstep then
                handoff.usedBackstep = true
            else
                handoff.floor = math.min(handoff.floor, along)
            end
        end
    end
    if moving and not handoff and (coasting or (lastMotion and now - lastMotion >= strokeGap)) then
        local oldX, oldY = launchX, launchY * inheritedFraction
        local carryDecay = coastAge < transitionTime and earlyDecay or lateDecay
        local inherit = coasting
        resetMotion()
        previousFrame = now
        if inherit then
            local fraction = math.exp(-dt / carryDecay)
            carryX, carryY, carryStart = oldX * fraction, oldY * fraction, now
            retouchStart = now - dt
            carryProbe = {x = 0, y = 0, start = now - dt}
        end
    end

    -- Decide from the first few reports together; a new flick can start sideways.
    if carryProbe then
        carryProbe.x, carryProbe.y = carryProbe.x + dx, carryProbe.y + dy
        local elapsed = now - carryProbe.start
        if elapsed >= 0.024 then
            local x, y = carryProbe.x, carryProbe.y
            local distance = math.sqrt(x * x + y * y)
            local residual = math.sqrt(carryX * carryX + carryY * carryY)
            if distance >= flickSpeed * elapsed then
                if x * carryX + y * carryY < 0.5 * distance * residual then carryStart = nil end
                carryProbe = nil
            elseif elapsed >= 0.048 then
                carryStart, carryProbe = nil, nil
            end
        end
    elseif carryStart and dx * dx + dy * dy > 4 and dx * carryX + dy * carryY <= 0 then
        carryStart = nil
    end
    if moving and dx * velocityX + dy * velocityY < 0 then
        recent = {}
        velocityX, velocityY, fastSince = 0, 0, nil
        launchX, launchY = 0, 0
    end
    local weight = 1 - math.exp(-dt / 0.026)
    velocityX = velocityX + weight * (dx / dt - velocityX)
    velocityY = velocityY + weight * (dy / dt - velocityY)
    if moving and not handoff then
        quietFrames = 0
        lastMotion = now
        -- Estimate release speed from the distance actually sent in the last 48 ms.
        local cutoff = now - 0.048
        while recent[1] and recent[1].finish <= now - historyTime do table.remove(recent, 1) end
        recent[#recent + 1] = {start = now - dt, finish = now, x = dx, y = dy}
        local speed = math.sqrt(velocityX * velocityX + velocityY * velocityY)
        if speed >= flickSpeed then
            fastSince = fastSince or now
            if now - fastSince >= minimumFastTime then
                local vx, vy = meanVelocity(cutoff, now)
                local releaseSpeed = math.sqrt(vx * vx + vy * vy)
                if releaseSpeed == 0 then launchX, launchY = 0, 0; return 0, 0 end
                local bonus = 0
                if carryStart and not carryProbe then
                    -- Project the residual onto the new stroke; keep diagonals straight.
                    local along = (carryX * vx + carryY * vy) / releaseSpeed
                    if along >= 0.8 * math.sqrt(carryX * carryX + carryY * carryY) then
                        bonus = along * math.exp(-(now - carryStart) / earlyDecay)
                    end
                end
                -- A fast direct stroke must not drop to the carry limit on release.
                -- Only add inherited speed while there is headroom under that limit.
                local added = math.min(bonus, math.max(0, maxCarrySpeed - releaseSpeed))
                local scale = 1 + added / releaseSpeed
                launchX, launchY = vx * scale, vy * scale
            end
        else
            if carryStart and not carryProbe and (fastSince or now - carryStart > 0.05) then carryStart = nil end
            fastSince, launchX, launchY = nil, 0, 0
        end
        if fastSince and now - fastSince >= minimumFastTime then
            handoff = beginHandoff(now, dx, dy, dt)
        end
        if not handoff then return 0, 0 end
        coasting = true
    end
    if handoff then
        -- Crossfade the measured component into a decaying virtual velocity.
        -- Allow a bounded recovery in the 40 ms crossfade when a low sample clips the fade.
        local elapsed = now - handoff.start
        local weight = math.min(1, elapsed / 0.040)
        local virtual = handoff.reference * math.exp(-elapsed / earlyDecay)
        local measured = math.max(0, (dx * handoff.ux + dy * handoff.uy) / dt)
        local mixed = measured + weight * (virtual - measured)
        local limit = handoff.speed
        if elapsed > 0 and elapsed <= 0.040 then
            limit = limit + handoff.reference * dt / 0.040
        end
        handoff.speed = math.min(limit, virtual, mixed)
        launchX, launchY = handoff.speed * handoff.ux, handoff.speed * handoff.uy
    elseif not coasting then
        if not lastMotion then return 0, 0 end
        quietFrames = math.min(2, quietFrames + 1)
        if quietFrames < 2 or now - lastMotion < releaseDelay then return 0, 0 end
        local boost = releaseBoost(now, dt)
        launchX, launchY = launchX * boost, launchY * boost
        -- Continue the speed actually shown during a confirmed downward retouch.
        -- Exclude synthetic gain from what the next stroke can inherit again.
        if retouchStart and repeatDistance >= 8 and bridgeSpeed > math.abs(launchY)
           and sign * launchY >= 0 then
            inheritedFraction = math.min(1, math.max(math.abs(carryY), math.abs(launchY)) / bridgeSpeed)
            launchY = sign * bridgeSpeed
        end
        if launchX == 0 and launchY == 0 then return 0, 0 end
        coasting = true
    end
    local earlyDt = math.min(dt, math.max(0, transitionTime - coastAge))
    local earlyFactor = math.exp(-earlyDt / earlyDecay)
    local lateFactor = math.exp(-(dt - earlyDt) / lateDecay)
    local distanceFactor = earlyDecay * (1 - earlyFactor) + earlyFactor * lateDecay * (1 - lateFactor)
    local decay = earlyFactor * lateFactor
    coastX = coastX + launchX * distanceFactor
    coastY = coastY + launchY * distanceFactor
    coastAge = coastAge + dt
    launchX, launchY = launchX * decay, launchY * decay
    local replacesDirect = handoff ~= nil
    if handoff then
        handoff.speed = handoff.speed * decay
        if not moving and now - handoff.lastInput >= 0.024 then handoff = nil end
    end
    local px, py = math.modf(coastX), math.modf(coastY)
    coastX, coastY = coastX - px, coastY - py
    if math.max(math.abs(launchX), math.abs(launchY)) < 8 then resetMotion() end
    return px, py, replacesDirect
end

-- Fill the brief dip when a new direct stroke interrupts momentum.
-- The sensor estimate stays independent of the temporary vertical speed floor.
local function retouchDelta(now, dt, dx, dy)
    if not retouchStart then return 0, 0 end
    local elapsed = now - retouchStart
    local speed = math.sqrt(carryX * carryX + carryY * carryY)
    -- Downward repeat strokes often start with a sideways tick and a few empty reports.
    -- Bridge only the vertical component, including those gaps, until direct input catches up.
    local downSpeed = sign * carryY
    if downSpeed >= 100 and (downSpeed >= flickSpeed or elapsed <= 0.024)
       and not coasting and elapsed < 0.096 then
        local forward = sign * dy
        repeatDistance = repeatDistance + forward
        local verticalOpening = elapsed <= 0.024 and math.abs(dx) <= 12 and forward >= -2
        if math.abs(dx) > 4 * math.abs(dy) then
            if dx * sidewaysDistance < 0 then sidewaysDistance = 0 end
            sidewaysDistance = sidewaysDistance + dx
        elseif dy ~= 0 then
            sidewaysDistance = 0
        end
        -- One small backstep is common when flicking. Several small opposite reports
        -- are a real reversal even when no individual report exceeds two pixels.
        reverseDistance = math.max(0, reverseDistance - forward)
        if reverseDistance > 2 or math.abs(sidewaysDistance) > 12 then
            retouchStart = nil
            return 0, 0
        end
        local fade = math.min(1, (0.096 - elapsed) / 0.048)
        local floor = math.min(1.60 * math.abs(carryY), 10000) * dt * fade
        local extra = math.floor(math.max(0, floor - forward) + 0.5)
        bridgeSpeed = extra > 0 and (forward + extra) / dt or 0
        -- Keep a small sideways opening from locking the receiving app to horizontal.
        return 0, sign * extra, verticalOpening and floor >= 1
    end
    if not carryStart or coasting or elapsed >= 0.064 or speed < flickSpeed then
        retouchStart = nil
        return 0, 0
    end
    local ux, uy = carryX / speed, carryY / speed
    local along = dx * ux + dy * uy
    if dx * dx + dy * dy > 4 and along < 0.4 * math.sqrt(dx * dx + dy * dy) then
        retouchStart = nil
        return 0, 0
    end
    if dx == 0 and dy == 0 then return 0, 0 end
    local fade = math.min(1, (0.064 - elapsed) / 0.040)
    local missing = math.max(0, math.min(speed, 6000) * dt * fade - along)
    return math.modf(ux * missing), math.modf(uy * missing), false
end

-- Quartz uses 1/2/4 for direct begin/change/end and 1/2/3 for momentum.
local gesture, horizontalStart
local function postScroll(dx, dy, phase, momentumPhase)
    local event = hs.eventtap.event.newScrollEvent({dx, dy}, hs.eventtap.checkKeyboardModifiers(), "pixel")
    local fields = hs.eventtap.event.properties
    event:setProperty(fields.scrollWheelEventScrollPhase, phase)
    event:setProperty(fields.scrollWheelEventMomentumPhase, momentumPhase)
    event:post()
end

local function finishGesture()
    if gesture == "direct" then postScroll(0, 0, 4, 0) end
    if gesture == "momentum" then postScroll(0, 0, 0, 3) end
    gesture, horizontalStart = nil, nil
end

-- A horizontal opening can lock the receiver to that axis. Reopen direct
-- scrolling once if subsequent movement consistently favors vertical travel.
local function turnsVertical(dx, dy)
    local now = hs.timer.absoluteTime() / 1e9
    while horizontalStart[1] and horizontalStart[1].time < now - 0.032 do
        table.remove(horizontalStart, 1)
    end
    horizontalStart[#horizontalStart + 1] = {time = now, x = dx, y = dy}
    if now - horizontalStart[1].time < 0.018 or math.abs(dy) <= math.abs(dx) then return false end
    local x, y = 0, 0
    for _, sample in ipairs(horizontalStart) do
        x, y = x + sample.x, y + sample.y
    end
    return math.abs(y) >= math.max(4, 1.6 * math.abs(x))
end

local function sendScroll(dx, dy, inertial)
    local mode = inertial and "momentum" or "direct"
    local starting = mode ~= gesture
    if starting then
        finishGesture()
        if not inertial and math.abs(dx) > math.abs(dy) then horizontalStart = {} end
    end
    if horizontalStart and turnsVertical(dx, dy) then
        finishGesture()
        starting = true
    end
    gesture = mode
    if inertial then
        postScroll(dx, dy, 0, starting and 1 or 2)
    else
        postScroll(dx, dy, starting and 1 or 2, 0)
    end
end

local function close()
    finishGesture()
    resetMotion()
    if pollTimer then pollTimer:stop(); pollTimer = nil end
    if port then
        local old = port
        port = nil
        old:callback(nil)
        old:close()
    end
    buffer, remainderX, remainderY, sent = "", 0, 0, nil
end

local function keyboardPort()
    local xml, ok = hs.execute("/usr/sbin/ioreg -a -r -n split_ortho4x6 -l -w0")
    if not ok then return end
    local matches = {}
    local function walk(node, target)
        if node.IOObjectClass == "IOUSBHostDevice" then
            target = node.idVendor == 0xFEED and node.idProduct == 0
        end
        if target and node.IOCalloutDevice then
            matches[#matches + 1] = node.IOCalloutDevice
        end
        for _, child in ipairs(node.IORegistryEntryChildren or {}) do walk(child, target) end
    end
    for _, tree in ipairs(hs.plist.readString(xml) or {}) do walk(tree, false) end
    if #matches == 1 then return matches[1] end
end

local function consume(line)
    local x, y = line:match("^LSP1 (%-?%d+) (%-?%d+)$")
    if not x or not sent then return end
    local age = (hs.timer.absoluteTime() - sent) / 1e6
    sent = nil
    if age > 100 then finishGesture(); remainderX, remainderY = 0, 0; resetMotion(); return end
    x, y = tonumber(x), tonumber(y)
    remainderX = remainderX - sign * x
    remainderY = remainderY + sign * y
    local px = math.modf(remainderX / unitsPerPixel)
    local py = math.modf(remainderY / unitsPerPixel)
    remainderX = remainderX - px * unitsPerPixel
    remainderY = remainderY - py * unitsPerPixel
    local now = hs.timer.absoluteTime() / 1e9
    local dx, dy = -sign * x / unitsPerPixel, sign * y / unitsPerPixel
    local dt = previousFrame and now - previousFrame or 0
    -- If polling was delayed, no idle report may have arrived to close the old phase.
    local resumedDirect = gesture == "direct" and (dx ~= 0 or dy ~= 0) and
                          now - (lastMotion or previousFrame or now) >= strokeGap
    if dt > frameTimeout or resumedDirect then finishGesture() end
    local mx, my, replacesDirect = momentum(now, dx, dy, dt)
    local extraX, extraY, verticalOpening = retouchDelta(now, dt, dx, dy)
    if verticalOpening then px = 0 end
    if replacesDirect then
        px, py = mx, my
    else
        px, py = px + mx + extraX, py + my + extraY
    end
    if px ~= 0 or py ~= 0 then
        sendScroll(px, py, replacesDirect or coasting or mx ~= 0 or my ~= 0)
    elseif gesture and not coasting and (not lastMotion or now - lastMotion >= strokeGap) then
        finishGesture()
    end
end

local function receive(device, kind, data)
    if device ~= port then return end
    if kind == "removed" or kind == "error" or kind == "closed" then close(); return end
    if kind ~= "received" then return end
    buffer = buffer .. data
    while true do
        local pos = buffer:find("\n", 1, true)
        if not pos then break end
        consume(buffer:sub(1, pos - 1))
        buffer = buffer:sub(pos + 1)
    end
    if #buffer > 64 then close() end
end

local function connect()
    if port then return end
    local path = keyboardPort()
    if not path then return end
    port = hs.serial.newFromPath(path)
    if not port then return end
    port:baudRate(115200):shouldEchoReceivedData(false):callback(receive)
    if not port:open() then close(); return end
    pollTimer = hs.timer.doEvery(0.008, function()
        if sent then
            if hs.timer.absoluteTime() - sent > 200000000 then close() end
            return
        end
        sent = hs.timer.absoluteTime()
        port:sendData(request)
    end)
end

function M.start()
    M.stop()
    local natural = hs.execute("/usr/bin/defaults read -g com.apple.swipescrolldirection")
    sign = natural:match("^0") and 1 or -1
    reconnectTimer = hs.timer.doEvery(2, connect)
    connect()
end

function M.stop()
    if reconnectTimer then reconnectTimer:stop(); reconnectTimer = nil end
    close()
end

return M
