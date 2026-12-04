#include <ApplicationServices/ApplicationServices.h>
#include <fcntl.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <time.h>
#include <stdbool.h>
#include <stdint.h>

// Hammerspoon exports Lua's C API through LuaSkin. Only the small subset used
// here is declared, so no private Hammerspoon headers are needed.
typedef struct lua_State lua_State;
typedef int (*lua_CFunction)(lua_State *L);

extern void lua_createtable(lua_State *L, int narr, int nrec);
extern void lua_pushboolean(lua_State *L, int value);
extern void lua_pushcclosure(lua_State *L, lua_CFunction fn, int n);
extern void lua_setfield(lua_State *L, int index, const char *key);
extern int lua_toboolean(lua_State *L, int index);

static CFMachPortRef eventTap = NULL;
static CFRunLoopSourceRef runLoopSource = NULL;
static CFMachPortRef motionEventTap = NULL;
static CFRunLoopSourceRef motionRunLoopSource = NULL;
extern int lua_gettop(lua_State *L);
extern const char *luaL_checklstring(lua_State *L, int index, size_t *length);
extern CFStringRef copyRightDragTargetName(CGEventRef event);

static CFMutableSetRef excludedApps;
static bool enabled = true; // Frontmost policy for wheels and unidentified windows.

static bool canStartDrag(CGEventRef event) {
    if (!excludedApps || !CFSetGetCount(excludedApps)) return true;
    CFStringRef name = copyRightDragTargetName(event);
    if (!name) return enabled;
    bool allowed = !CFSetContainsValue(excludedApps, name);
    CFRelease(name);
    return allowed;
}
static bool gestureActive = false;
static bool gestureDragged = false;
static bool gestureOwnsButtonDown = false;
// While capture is inactive, remember who received the down until its matching up.
static enum { RIGHT_IDLE, RIGHT_PASSTHROUGH, RIGHT_DISCARD_UP } pendingRight = RIGHT_IDLE;
static CGPoint gestureAnchor;
static CGEventFlags gestureFlags;
static int64_t gestureClickState = 1;
static int64_t gestureEventNumber = 0;

static const int64_t scrollTag = 1380205394;
static const int64_t scrollMultiplier = 2;

// Opt in by creating a private trace file before starting a right drag.
static FILE *dragTrace;
static uint64_t traceGesture;

static void closeDragTrace(void) {
    if (dragTrace) fclose(dragTrace);
    dragTrace = NULL;
}

static void openDragTrace(void) {
    closeDragTrace();
    const char *home = getenv("HOME");
    if (!home) return;
    char path[4096];
    int length = snprintf(path, sizeof(path), "%s/.hammerspoon/right_drag_scroll.trace.csv", home);
    if (length < 0 || (size_t)length >= sizeof(path)) return;
    int fd = open(path, O_WRONLY | O_APPEND | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return;
    dragTrace = fdopen(fd, "a");
    if (!dragTrace) close(fd);
    traceGesture++;
}

// Estimate release velocity from the most recent 48 ms of delivered drag pixels.
typedef struct {
    double time, dx, dy;
} DragSample;
static DragSample samples[128];
static unsigned sampleHead, sampleCount;
static double dragStart, reverseDistance;
static CFRunLoopTimerRef coastTimer, quietTimer;
static double lastMotionTime;
static double coastVX, coastVY, coastStart, coastLast, remainderX, remainderY;
static bool coastPosted;
static CGPoint coastAnchor;
static CGEventFlags coastFlags;

static double nowSeconds(void) {
    return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) * 1e-9;
}

static void postMomentum(int32_t dx, int32_t dy, int phase) {
    CGEventRef event = CGEventCreateScrollWheelEvent(NULL, kCGScrollEventUnitPixel, 2, dy, dx);
    if (!event) return;
    CGEventSetLocation(event, coastAnchor);
    CGEventSetFlags(event, coastFlags);
    CGEventSetIntegerValueField(event, kCGEventSourceUserData, scrollTag);
    CGEventSetIntegerValueField(event, kCGScrollWheelEventIsContinuous, 1);
    CGEventSetIntegerValueField(event, kCGScrollWheelEventMomentumPhase, phase);
    CGEventPost(kCGSessionEventTap, event);
    CFRelease(event);
}

static void stopMomentum(void) {
    if (!coastTimer) return;
    CFRunLoopTimerInvalidate(coastTimer);
    CFRelease(coastTimer);
    coastTimer = NULL;
    if (coastPosted) postMomentum(0, 0, 3);
    coastPosted = false;
}

static void coastTick(CFRunLoopTimerRef timer, void *context) {
    (void)timer;
    (void)context;
    double now = nowSeconds(), dt = now - coastLast;
    if (dt > 0.050) { stopMomentum(); return; }
    double early = fmin(dt, fmax(0, 0.20 - (coastLast - coastStart)));
    double a = exp(-early / 0.34), b = exp(-(dt - early) / 0.20);
    double distance = 0.34 * (1 - a) + a * 0.20 * (1 - b);
    coastLast = now;
    remainderX += coastVX * distance;
    remainderY += coastVY * distance;
    int32_t dx = (int32_t)remainderX, dy = (int32_t)remainderY;
    remainderX -= dx;
    remainderY -= dy;
    coastVX *= a * b;
    coastVY *= a * b;
    if (dx || dy) {
        postMomentum(dx, dy, coastPosted ? 2 : 1);
        coastPosted = true;
    }
    if (fmax(fabs(coastVX), fabs(coastVY)) < 8) stopMomentum();
}

static bool followingRoll;
static CGPoint tailDeviation;

static CGPoint averageVelocity(double end, double window) {
    CGPoint sum = CGPointZero;
    const unsigned capacity = sizeof(samples) / sizeof(samples[0]);
    for (unsigned n = 0; n < sampleCount; n++) {
        DragSample v = samples[(sampleHead + capacity - 1 - n) % capacity];
        if (v.time <= end - window) break;
        if (v.time <= end) {
            sum.x += v.dx;
            sum.y += v.dy;
        }
    }
    return CGPointMake(sum.x / window, sum.y / window);
}

static void startMomentum(CGPoint velocity) {
    tailDeviation = CGPointZero;
    coastVX = velocity.x;
    coastVY = velocity.y;
    coastStart = coastLast = nowSeconds();
    coastAnchor = gestureAnchor;
    coastFlags = gestureFlags;
    remainderX = remainderY = 0;
    coastTimer = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent() + 0.008,
                                      0.008, 0, 0, coastTick, NULL);
    if (coastTimer) CFRunLoopAddTimer(CFRunLoopGetMain(), coastTimer, kCFRunLoopCommonModes);
}

static void cancelQuietTimer(void) {
    if (!quietTimer) return;
    CFRunLoopTimerInvalidate(quietTimer);
    CFRelease(quietTimer);
    quietTimer = NULL;
}

static void quietTick(CFRunLoopTimerRef timer, void *context) {
    (void)timer;
    (void)context;
    cancelQuietTimer();
    if (gestureActive && nowSeconds() - lastMotionTime < 0.060 &&
        lastMotionTime - dragStart >= 0.024) {
        CGPoint v = averageVelocity(lastMotionTime, 0.048);
        if (hypot(v.x, v.y) >= 1600) startMomentum(v);
    }
    followingRoll = false;
    sampleCount = 0;
}

static bool followPhysicalRoll(int32_t dx, int32_t dy) {
    double now = nowSeconds();
    double gap = now - lastMotionTime;
    if (!sampleCount || gap > 0.048) {
        sampleCount = 0;
        reverseDistance = 0;
        dragStart = now;
    }
    if (!coastTimer && sampleCount) {
        CGPoint direction = averageVelocity(now, 0.048);
        double speed = hypot(direction.x, direction.y);
        if (speed > 0) {
            double along = (dx * direction.x + dy * direction.y) / speed;
            reverseDistance = fmax(0, reverseDistance - along);
        }
        // A tiny backstep can be noise. A sustained reversal starts a fresh stroke
        // so the previous direction cannot be launched by the quiet timer.
        if (reverseDistance > 2) {
            sampleCount = 0;
            reverseDistance = 0;
            dragStart = now;
        }
    }
    lastMotionTime = now;
    const unsigned capacity = sizeof(samples) / sizeof(samples[0]);
    samples[sampleHead] = (DragSample){now, dx, dy};
    sampleHead = (sampleHead + 1) % capacity;
    if (sampleCount < capacity) sampleCount++;

    // Two 32 ms windows distinguish sustained spin-down from sparse slow input.
    CGPoint v = averageVelocity(now, 0.032);
    double speed = hypot(v.x, v.y);
    if (coastTimer) {
        double coastSpeed = hypot(coastVX, coastVY);
        double along = (dx * coastVX + dy * coastVY) / fmax(coastSpeed, 1);
        if (along >= 0.4 * hypot(dx, dy)) {
            tailDeviation = CGPointZero;
        } else {
            if (tailDeviation.x * dx + tailDeviation.y * dy < 0) tailDeviation = CGPointZero;
            tailDeviation.x += dx;
            tailDeviation.y += dy;
        }
        if (followingRoll && gap < 0.040 && along >= -2 &&
            hypot(tailDeviation.x, tailDeviation.y) <= 2 &&
            speed <= 1.6 * coastSpeed + 500) return true;
        stopMomentum();
        followingRoll = false;
        sampleCount = 1;
        reverseDistance = 0;
        dragStart = now;
    } else if (now - dragStart >= 0.064) {
        CGPoint prior = averageVelocity(now - 0.032, 0.032);
        double priorSpeed = hypot(prior.x, prior.y);
        if (priorSpeed >= 3200 && speed >= 700 && speed <= 3000 &&
            speed <= 0.72 * priorSpeed &&
            v.x * prior.x + v.y * prior.y >= 0.90 * speed * priorSpeed) {
            cancelQuietTimer();
            startMomentum(v);
            followingRoll = coastTimer != NULL;
            // Deliver the current report; the timer starts integrating from now.
            return false;
        }
    }
    CFAbsoluteTime due = CFAbsoluteTimeGetCurrent() + 0.016;
    if (quietTimer) {
        CFRunLoopTimerSetNextFireDate(quietTimer, due);
    } else {
        quietTimer = CFRunLoopTimerCreate(NULL, due, 0, 0, 0, quietTick, NULL);
        if (quietTimer) CFRunLoopAddTimer(CFRunLoopGetMain(), quietTimer, kCFRunLoopCommonModes);
    }
    return false;
}

static void restoreCursor(void) {
    if (gestureActive) CGWarpMouseCursorPosition(gestureAnchor);
}

static void endGesture(void) {
    cancelQuietTimer();
    stopMomentum();
    closeDragTrace();
    gestureActive = false;
    gestureDragged = false;
    gestureOwnsButtonDown = false;

    if (motionEventTap) CGEventTapEnable(motionEventTap, false);
}

static void beginGesture(CGEventRef event, bool ownsButtonDown) {
    cancelQuietTimer();
    stopMomentum();
    sampleHead = sampleCount = 0;
    openDragTrace();
    gestureActive = true;
    gestureDragged = false;
    gestureOwnsButtonDown = ownsButtonDown;
    gestureAnchor = CGEventGetLocation(event);
    gestureFlags = CGEventGetFlags(event);
    gestureClickState = CGEventGetIntegerValueField(
        event, kCGMouseEventClickState
    );
    if (gestureClickState < 1) gestureClickState = 1;
    gestureEventNumber = CGEventGetIntegerValueField(
        event, kCGMouseEventNumber
    );
    if (motionEventTap) CGEventTapEnable(motionEventTap, true);
}

static bool isRightButtonPressed(void) {
    return CGEventSourceButtonState(
               kCGEventSourceStateHIDSystemState, kCGMouseButtonRight
           ) ||
           CGEventSourceButtonState(
               kCGEventSourceStateCombinedSessionState, kCGMouseButtonRight
           );
}

static void postRightClick(CGEventTapProxy proxy) {
    CGEventRef down = CGEventCreateMouseEvent(
        NULL, kCGEventRightMouseDown, gestureAnchor, kCGMouseButtonRight
    );
    CGEventRef up = CGEventCreateMouseEvent(
        NULL, kCGEventRightMouseUp, gestureAnchor, kCGMouseButtonRight
    );

    if (down && up) {
        CGEventSetFlags(down, gestureFlags);
        CGEventSetFlags(up, gestureFlags);
        CGEventSetIntegerValueField(
            down, kCGMouseEventClickState, gestureClickState
        );
        CGEventSetIntegerValueField(
            up, kCGMouseEventClickState, gestureClickState
        );
        CGEventSetIntegerValueField(
            down, kCGMouseEventNumber, gestureEventNumber
        );
        CGEventSetIntegerValueField(
            up, kCGMouseEventNumber, gestureEventNumber
        );
        CGEventTapPostEvent(proxy, down);
        CGEventTapPostEvent(proxy, up);
    }

    if (down) CFRelease(down);
    if (up) CFRelease(up);
}

static bool postScrollEvent(
    CGEventTapProxy proxy,
    CGEventFlags flags,
    CGPoint location,
    int64_t dx,
    int64_t dy
) {
    CGEventRef scroll = CGEventCreateScrollWheelEvent(
        NULL,
        kCGScrollEventUnitPixel,
        2,
        (int32_t)dy,
        (int32_t)dx
    );
    if (!scroll) return false;

    CGEventSetFlags(scroll, flags);
    CGEventSetLocation(scroll, location);
    CGEventSetIntegerValueField(scroll, kCGEventSourceUserData, scrollTag);
    CGEventSetIntegerValueField(scroll, kCGScrollWheelEventIsContinuous, 1);
    // 各イベントを独立したピクセルスクロールとして扱わせる。
    // フェーズを付けると、受信側が最初の軸へ固定し、斜め移動や
    // 途中の方向変更を無視する場合がある。
    CGEventSetIntegerValueField(
        scroll, kCGScrollWheelEventScrollPhase, 0
    );
    CGEventTapPostEvent(proxy, scroll);
    CFRelease(scroll);
    return true;
}

static bool postDragScroll(
    CGEventTapProxy proxy,
    CGEventRef sourceEvent
) {
    uint64_t callbackTime = dragTrace ? clock_gettime_nsec_np(CLOCK_UPTIME_RAW) : 0;
    int64_t normalX = CGEventGetIntegerValueField(sourceEvent, kCGMouseEventDeltaX);
    int64_t normalY = CGEventGetIntegerValueField(sourceEvent, kCGMouseEventDeltaY);
    int64_t dx = normalX, dy = normalY;
    int64_t rawX = 0, rawY = 0, offsetX = 0, offsetY = 0;
    const char *source = "normal";
    if (dragTrace || (dx == 0 && dy == 0)) {
        rawX = CGEventGetIntegerValueField(sourceEvent, kCGEventUnacceleratedPointerMovementX);
        rawY = CGEventGetIntegerValueField(sourceEvent, kCGEventUnacceleratedPointerMovementY);
    }
    if (dx == 0 && dy == 0) {
        dx = rawX;
        dy = rawY;
        source = "unaccelerated";
    }
    // Record the anchor offset for diagnosis only; it isn't a movement delta.
    if (dragTrace) {
        CGPoint location = CGEventGetLocation(sourceEvent);
        offsetX = (int64_t)llround(location.x - gestureAnchor.x);
        offsetY = (int64_t)llround(location.y - gestureAnchor.y);
    }

    int32_t scrollX = (int32_t)(dx * scrollMultiplier);
    int32_t scrollY = (int32_t)(dy * scrollMultiplier);
    bool posted = false;
    if (dx || dy) {
        gestureFlags = CGEventGetFlags(sourceEvent);
        if (!followPhysicalRoll(scrollX, scrollY))
            posted = postScrollEvent(proxy, gestureFlags, gestureAnchor, scrollX, scrollY);
    }
    if (dragTrace) {
        fprintf(dragTrace, "%" PRIu64 ",%" PRIu64 ",%s,%" PRId64 ",%" PRId64
                ",%" PRId64 ",%" PRId64 ",%" PRId64 ",%" PRId64 ",%" PRId32 ",%" PRId32 ",%d,%" PRIu64 ",%u\n",
                traceGesture, (uint64_t)CGEventGetTimestamp(sourceEvent),
                dx || dy ? source : "none", normalX, normalY, rawX, rawY, offsetX, offsetY,
                posted ? scrollX : 0, posted ? scrollY : 0, posted, callbackTime, (unsigned)CGEventGetType(sourceEvent));
    }
    return dx || dy;
}

static CGEventRef eventCallback(
    CGEventTapProxy proxy,
    CGEventType type,
    CGEventRef event,
    void *userInfo
) {
    (void)userInfo;

    if (type == kCGEventTapDisabledByTimeout ||
        type == kCGEventTapDisabledByUserInput) {
        if (eventTap) CGEventTapEnable(eventTap, true);
        if (gestureActive && motionEventTap) {
            CGEventTapEnable(motionEventTap, true);
        }
        return event;
    }

    if (type == kCGEventScrollWheel) {
        // Only normalize discrete wheel input. Trackpad and left-ball events
        // already carry pixel deltas and the phases used to route momentum.
        if (!enabled || CGEventGetIntegerValueField(event, kCGScrollWheelEventIsContinuous) ||
            CGEventGetIntegerValueField(event, kCGScrollWheelEventScrollPhase) ||
            CGEventGetIntegerValueField(event, kCGScrollWheelEventMomentumPhase)) return event;

        int64_t pointX = CGEventGetIntegerValueField(
            event, kCGScrollWheelEventPointDeltaAxis2
        );
        int64_t pointY = CGEventGetIntegerValueField(
            event, kCGScrollWheelEventPointDeltaAxis1
        );
        if (pointX != 0 || pointY != 0) {
            return postScrollEvent(
                proxy,
                CGEventGetFlags(event),
                CGEventGetLocation(event),
                pointX,
                pointY
            ) ? NULL : event;
        }

        int64_t lineX = CGEventGetIntegerValueField(
            event, kCGScrollWheelEventDeltaAxis2
        );
        int64_t lineY = CGEventGetIntegerValueField(
            event, kCGScrollWheelEventDeltaAxis1
        );
        if (lineX == 0 && lineY == 0) return event;

        return postScrollEvent(
            proxy,
            CGEventGetFlags(event),
            CGEventGetLocation(event),
            lineX * 2,
            lineY * 2
        ) ? NULL : event;
    }

    if (type == kCGEventRightMouseDown) {
        if (gestureActive) endGesture();
        bool capture = canStartDrag(event);
        pendingRight = capture ? RIGHT_IDLE : RIGHT_PASSTHROUGH;
        if (!capture) return event;
        beginGesture(event, true);
        return NULL;
    }

    bool isPointerMovement =
        type == kCGEventMouseMoved ||
        type == kCGEventLeftMouseDragged ||
        type == kCGEventRightMouseDragged ||
        type == kCGEventOtherMouseDragged;
    if (isPointerMovement) {
        // A right-drag event carries its own button state. The global query can
        // lag or be clear when this tap has swallowed the original button-down.
        bool activeRightDrag = gestureActive && type == kCGEventRightMouseDragged;
        if (!activeRightDrag && !isRightButtonPressed()) {
            if (gestureActive) {
                pendingRight = gestureOwnsButtonDown ? RIGHT_DISCARD_UP : RIGHT_IDLE;
                endGesture();
            }
            return event;
        }
        if (!gestureActive) {
            if (pendingRight != RIGHT_IDLE) return event;
            if (!canStartDrag(event)) {
                pendingRight = RIGHT_PASSTHROUGH;
                return event;
            }
            beginGesture(event, false);
        }
        if (postDragScroll(proxy, event)) gestureDragged = true;
        // スクロールを先に下流へ送り、その後で表示座標を補正する。
        CGWarpMouseCursorPosition(gestureAnchor);
        return NULL;
    }

    if (type == kCGEventRightMouseUp && pendingRight != RIGHT_IDLE) {
        bool discard = pendingRight == RIGHT_DISCARD_UP;
        pendingRight = RIGHT_IDLE;
        return discard ? NULL : event;
    }
    if (type == kCGEventRightMouseUp && gestureActive) {
        bool swallowMouseUp = gestureOwnsButtonDown;
        if (!gestureDragged) {
            if (gestureOwnsButtonDown) postRightClick(proxy);
        }
        restoreCursor();
        endGesture();
        return swallowMouseUp ? NULL : event;
    }

    return event;
}

static void stopTap(void) {
    if (excludedApps) CFRelease(excludedApps);
    excludedApps = NULL;
    pendingRight = RIGHT_IDLE;
    restoreCursor();
    endGesture();

    if (runLoopSource) {
        CFRunLoopRemoveSource(
            CFRunLoopGetMain(), runLoopSource, kCFRunLoopCommonModes
        );
        CFRelease(runLoopSource);
        runLoopSource = NULL;
    }

    if (eventTap) {
        CGEventTapEnable(eventTap, false);
        CFMachPortInvalidate(eventTap);
        CFRelease(eventTap);
        eventTap = NULL;
    }

    if (motionRunLoopSource) {
        CFRunLoopRemoveSource(
            CFRunLoopGetMain(), motionRunLoopSource, kCFRunLoopCommonModes
        );
        CFRelease(motionRunLoopSource);
        motionRunLoopSource = NULL;
    }

    if (motionEventTap) {
        CFMachPortInvalidate(motionEventTap);
        CFRelease(motionEventTap);
        motionEventTap = NULL;
    }
}

static int startTapLua(lua_State *L) {
    if (eventTap && CGEventTapIsEnabled(eventTap)) {
        lua_pushboolean(L, true);
        return 1;
    }

    stopTap();
    excludedApps = CFSetCreateMutable(NULL, 0, &kCFTypeSetCallBacks);
    for (int i = 1; i <= lua_gettop(L); i++) {
        size_t length;
        const char *bytes = luaL_checklstring(L, i, &length);
        CFStringRef name = CFStringCreateWithBytes(NULL, (const UInt8 *)bytes, length,
                                                   kCFStringEncodingUTF8, false);
        if (name) {
            CFSetAddValue(excludedApps, name);
            CFRelease(name);
        }
    }
    // 前回の異常終了が右ドラッグ中でも、起動時に通常状態へ復旧する。
    CGAssociateMouseAndMouseCursorPosition(true);
    CGEventMask mask =
        CGEventMaskBit(kCGEventRightMouseDown) |
        CGEventMaskBit(kCGEventRightMouseDragged) |
        CGEventMaskBit(kCGEventRightMouseUp) |
        CGEventMaskBit(kCGEventScrollWheel);

    CGEventMask motionMask =
        CGEventMaskBit(kCGEventMouseMoved) |
        CGEventMaskBit(kCGEventLeftMouseDragged) |
        CGEventMaskBit(kCGEventOtherMouseDragged);

    eventTap = CGEventTapCreate(
        kCGHIDEventTap,
        kCGHeadInsertEventTap,
        kCGEventTapOptionDefault,
        mask,
        eventCallback,
        NULL
    );
    motionEventTap = CGEventTapCreate(
        kCGHIDEventTap,
        kCGHeadInsertEventTap,
        kCGEventTapOptionDefault,
        motionMask,
        eventCallback,
        NULL
    );

    if (eventTap && motionEventTap) {
        runLoopSource = CFMachPortCreateRunLoopSource(NULL, eventTap, 0);
        motionRunLoopSource = CFMachPortCreateRunLoopSource(
            NULL, motionEventTap, 0
        );
        if (runLoopSource && motionRunLoopSource) {
            CFRunLoopAddSource(
                CFRunLoopGetMain(), runLoopSource, kCFRunLoopCommonModes
            );
            CFRunLoopAddSource(
                CFRunLoopGetMain(), motionRunLoopSource, kCFRunLoopCommonModes
            );
            CGEventTapEnable(eventTap, true);
            // 通常のカーソル移動を同期コールバックへ入れない。
            // beginGesture()から右ボタン操作中だけ有効化する。
            CGEventTapEnable(motionEventTap, false);
        } else {
            stopTap();
        }
    } else {
        stopTap();
    }

    lua_pushboolean(L, eventTap != NULL);
    return 1;
}

static int stopTapLua(lua_State *L) {
    stopTap();
    lua_pushboolean(L, true);
    return 1;
}

static void setEnabled(bool value) {
    enabled = value;
}

static int setEnabledLua(lua_State *L) {
    setEnabled(lua_toboolean(L, 1) != 0);
    lua_pushboolean(L, enabled);
    return 1;
}

int luaopen_right_drag_scroll(lua_State *L) {
    lua_createtable(L, 0, 3);

    lua_pushcclosure(L, startTapLua, 0);
    lua_setfield(L, -2, "start");

    lua_pushcclosure(L, stopTapLua, 0);
    lua_setfield(L, -2, "stop");

    lua_pushcclosure(L, setEnabledLua, 0);
    lua_setfield(L, -2, "setEnabled");

    return 1;
}
