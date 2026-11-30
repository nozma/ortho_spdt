// macOS: simulate input without posting events or moving the system cursor.
#include <ApplicationServices/ApplicationServices.h>
#include <assert.h>
#include <stdlib.h>

static int warps;
static int scrollY;
static bool pressed;

static CGError countWarp(CGPoint point) {
    (void)point;
    warps++;
    return kCGErrorSuccess;
}

static void capture(CGEventTapProxy proxy, CGEventRef event) {
    (void)proxy;
    scrollY += CGEventGetIntegerValueField(event, kCGScrollWheelEventPointDeltaAxis1);
}

#define CGWarpMouseCursorPosition countWarp
#define CGEventSourceButtonState(source, button) pressed
#define CGEventTapPostEvent capture
#include "../scripts/hammerspoon/right_drag_scroll.c"

int main(void) {
    unsetenv("HOME"); // Disable the optional per-user trace in this process.
    CGPoint anchor = CGPointMake(320, 240);
    CGEventRef down = CGEventCreateMouseEvent(NULL, kCGEventRightMouseDown, anchor, kCGMouseButtonRight);
    CGEventRef drag = CGEventCreateMouseEvent(NULL, kCGEventRightMouseDragged, anchor, kCGMouseButtonRight);
    CGEventRef move = CGEventCreateMouseEvent(NULL, kCGEventMouseMoved, anchor, kCGMouseButtonLeft);
    assert(down && drag && move);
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
    CFRelease(move);
    CFRelease(drag);
    CFRelease(down);
    return 0;
}
