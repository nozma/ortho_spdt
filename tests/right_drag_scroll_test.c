// macOS: simulate input without posting events or moving the system cursor.
#include <ApplicationServices/ApplicationServices.h>
#include <assert.h>
#include <stdlib.h>
#include <time.h>

static int warps;
static int scrollY, clickDown, clickUp;
static bool pressed;
static uint64_t nowNs;
static int momentumPhases[4];
static int momentumY;

static void captureMomentum(CGEventTapLocation tap, CGEventRef event) {
    (void)tap;
    int phase = (int)CGEventGetIntegerValueField(event, kCGScrollWheelEventMomentumPhase);
    assert(phase >= 1 && phase <= 3);
    momentumPhases[phase]++;
    momentumY += CGEventGetIntegerValueField(event, kCGScrollWheelEventPointDeltaAxis1);
}

static CGError countWarp(CGPoint point) {
    (void)point;
    warps++;
    return kCGErrorSuccess;
}

static void capture(CGEventTapProxy proxy, CGEventRef event) {
    (void)proxy;
    if (CGEventGetType(event) == kCGEventRightMouseDown) clickDown++;
    if (CGEventGetType(event) == kCGEventRightMouseUp) clickUp++;
    scrollY += CGEventGetIntegerValueField(event, kCGScrollWheelEventPointDeltaAxis1);
}

#define CGWarpMouseCursorPosition countWarp
#define CGEventSourceButtonState(source, button) pressed
#define CGEventTapPostEvent capture
#define CGEventPost captureMomentum
#define clock_gettime_nsec_np(clock) nowNs
#include "../scripts/hammerspoon/right_drag_scroll.c"

static CFStringRef targetName;
CFStringRef copyRightDragTargetName(CGEventRef event) {
    (void)event;
    return targetName ? CFRetain(targetName) : NULL;
}

int main(void) {
    unsetenv("HOME"); // Disable the optional per-user trace in this process.
    CGPoint anchor = CGPointMake(320, 240);
    CGEventRef down = CGEventCreateMouseEvent(NULL, kCGEventRightMouseDown, anchor, kCGMouseButtonRight);
    CGEventRef drag = CGEventCreateMouseEvent(NULL, kCGEventRightMouseDragged, anchor, kCGMouseButtonRight);
    CGEventRef move = CGEventCreateMouseEvent(NULL, kCGEventMouseMoved, anchor, kCGMouseButtonLeft);
    CGEventRef up = CGEventCreateMouseEvent(NULL, kCGEventRightMouseUp, anchor, kCGMouseButtonRight);
    assert(down && drag && move && up);
    CGEventSetIntegerValueField(drag, kCGMouseEventDeltaY, 7);
    assert(eventCallback(NULL, kCGEventRightMouseDown, down, NULL) == NULL);
    pressed = true;
    assert(eventCallback(NULL, kCGEventMouseMoved, move, NULL) == NULL);

    // Quartz can deliver a right drag even though the global query is clear.
    pressed = false;
    assert(eventCallback(NULL, kCGEventRightMouseDragged, drag, NULL) == NULL);
    assert(scrollY == 14 && gestureActive && warps == 2);

    // Drop the button-up event and let the first ordinary movement recover.
    eventCallback(NULL, kCGEventTapDisabledByTimeout, NULL, NULL);
    for (int i = 0; i < 10; i++) {
        assert(eventCallback(NULL, kCGEventMouseMoved, move, NULL) == move);
    }
    assert(!gestureActive && !quietTimer && !coastTimer && warps == 2);
    // A late up from the previously swallowed down must not reach another app.
    assert(eventCallback(NULL, kCGEventRightMouseUp, up, NULL) == NULL);
    // Other devices own their continuous deltas, modifier flags and phases.
    CGEventRef wheel = CGEventCreateScrollWheelEvent(NULL, kCGScrollEventUnitPixel, 1, 9);
    assert(wheel);
    CGEventSetIntegerValueField(wheel, kCGScrollWheelEventScrollPhase, 2);
    assert(eventCallback(NULL, kCGEventScrollWheel, wheel, NULL) == wheel);

    // A click with no movement must still deliver one down/up pair.
    assert(eventCallback(NULL, kCGEventRightMouseDown, down, NULL) == NULL);
    assert(eventCallback(NULL, kCGEventRightMouseUp, up, NULL) == NULL);
    assert(clickDown == 1 && clickUp == 1);
    // The window under the press owns the drag, including after a focus change.
    excludedApps = CFSetCreateMutable(NULL, 0, &kCFTypeSetCallBacks);
    CFStringRef excludedNames[] = {CFSTR("SolidCraft"), CFSTR("Fusion")};
    for (size_t i = 0; i < sizeof(excludedNames) / sizeof(excludedNames[0]); i++) {
        CFSetAddValue(excludedApps, excludedNames[i]);
        targetName = excludedNames[i];
        setEnabled(true);
        assert(eventCallback(NULL, kCGEventRightMouseDown, down, NULL) == down);
        pressed = true;
        targetName = CFSTR("Safari");
        assert(eventCallback(NULL, kCGEventRightMouseDragged, drag, NULL) == drag);
        assert(eventCallback(NULL, kCGEventRightMouseUp, up, NULL) == up);
    }

    setEnabled(false);
    assert(eventCallback(NULL, kCGEventRightMouseDown, down, NULL) == NULL);
    targetName = CFSTR("SolidCraft");
    setEnabled(true);
    setEnabled(false);
    assert(gestureActive);
    assert(eventCallback(NULL, kCGEventRightMouseDragged, drag, NULL) == NULL);
    assert(eventCallback(NULL, kCGEventRightMouseUp, up, NULL) == NULL);
    targetName = NULL;
    assert(eventCallback(NULL, kCGEventRightMouseDown, down, NULL) == down);
    assert(eventCallback(NULL, kCGEventRightMouseUp, up, NULL) == up);
    CFRelease(excludedApps);
    excludedApps = NULL;
    // Replay a brisk then slowing roll with the button held. Once coasting,
    // the physical tail must not be posted again as direct movement.
    setEnabled(true);
    assert(eventCallback(NULL, kCGEventRightMouseDown, down, NULL) == NULL);
    for (int i = 0; i < 13; i++) {
        nowNs += 8000000;
        CGEventSetIntegerValueField(drag, kCGMouseEventDeltaY, i < 8 ? 24 : 6);
        eventCallback(NULL, kCGEventRightMouseDragged, drag, NULL);
    }
    assert(coastTimer && !quietTimer);
    int directY = scrollY;
    nowNs += 8000000;
    coastTick(coastTimer, NULL);
    eventCallback(NULL, kCGEventRightMouseDragged, drag, NULL);
    nowNs += 8000000;
    coastTick(coastTimer, NULL);
    assert(momentumPhases[1] == 1 && momentumPhases[2] == 1 && momentumY > 0);
    assert(scrollY == directY);
    assert(eventCallback(NULL, kCGEventRightMouseUp, up, NULL) == NULL);
    assert(!coastTimer && !quietTimer && momentumPhases[3] == 1);
    // A deliberate reversal just before stopping must not launch the original direction.
    assert(eventCallback(NULL, kCGEventRightMouseDown, down, NULL) == NULL);
    for (int i = 0; i < 7; i++) {
        nowNs += 8000000;
        CGEventSetIntegerValueField(drag, kCGMouseEventDeltaY, i < 6 ? 28 : -12);
        eventCallback(NULL, kCGEventRightMouseDragged, drag, NULL);
    }
    nowNs += 16000000;
    assert(quietTimer);
    quietTick(quietTimer, NULL);
    assert(!coastTimer);
    eventCallback(NULL, kCGEventRightMouseUp, up, NULL);
    // A single two-pixel backstep is tolerated during a physical roll. A second
    // one is intentional, and a sustained reverse stroke may start its own coast.
    assert(eventCallback(NULL, kCGEventRightMouseDown, down, NULL) == NULL);
    for (int i = 0; i < 13; i++) {
        nowNs += 8000000;
        CGEventSetIntegerValueField(drag, kCGMouseEventDeltaY, i < 8 ? 24 : 6);
        eventCallback(NULL, kCGEventRightMouseDragged, drag, NULL);
    }
    assert(coastTimer);
    directY = scrollY;
    CGEventSetIntegerValueField(drag, kCGMouseEventDeltaY, -1);
    nowNs += 8000000;
    eventCallback(NULL, kCGEventRightMouseDragged, drag, NULL);
    assert(coastTimer && scrollY == directY);
    nowNs += 8000000;
    eventCallback(NULL, kCGEventRightMouseDragged, drag, NULL);
    assert(!coastTimer && scrollY == directY - 2);
    CGEventSetIntegerValueField(drag, kCGMouseEventDeltaY, -16);
    for (int i = 0; i < 8; i++) {
        nowNs += 8000000;
        eventCallback(NULL, kCGEventRightMouseDragged, drag, NULL);
    }
    nowNs += 16000000;
    quietTick(quietTimer, NULL);
    assert(coastTimer && coastVY < 0);
    eventCallback(NULL, kCGEventRightMouseUp, up, NULL);
    assert(!quietTimer && !coastTimer);
    // During a reverse coast, two small sideways reports are a new horizontal drag.
    // Replay the same transition directly to also exercise the horizontal axis.
    eventCallback(NULL, kCGEventRightMouseDown, down, NULL);
    for (int i = 0; i < 13; i++) {
        nowNs += 8000000;
        CGEventSetIntegerValueField(drag, kCGMouseEventDeltaY, i < 8 ? -24 : -6);
        eventCallback(NULL, kCGEventRightMouseDragged, drag, NULL);
    }
    assert(coastTimer);
    CGEventSetIntegerValueField(drag, kCGMouseEventDeltaY, 0);
    CGEventSetIntegerValueField(drag, kCGMouseEventDeltaX, 1);
    nowNs += 8000000;
    eventCallback(NULL, kCGEventRightMouseDragged, drag, NULL);
    assert(coastTimer);
    nowNs += 8000000;
    eventCallback(NULL, kCGEventRightMouseDragged, drag, NULL);
    assert(!coastTimer && quietTimer);
    eventCallback(NULL, kCGEventRightMouseUp, up, NULL);
    CFRelease(up);
    CFRelease(wheel);
    CFRelease(move);
    CFRelease(drag);
    CFRelease(down);
    return 0;
}
