#import <AppKit/AppKit.h>

CFStringRef copyRightDragTargetName(CGEventRef event) {
    @autoreleasepool {
        CGPoint point = CGEventGetUnflippedLocation(event);
        NSInteger number = [NSWindow windowNumberAtPoint:point belowWindowWithWindowNumber:0];
        if (number <= 0) return NULL;
        NSArray *windows = CFBridgingRelease(CGWindowListCopyWindowInfo(
            kCGWindowListOptionIncludingWindow, (CGWindowID)number));
        NSNumber *pid = [windows.firstObject objectForKey:(__bridge NSString *)kCGWindowOwnerPID];
        if (!pid) return NULL;
        NSString *name = [NSRunningApplication runningApplicationWithProcessIdentifier:pid.intValue].localizedName;
        return CFBridgingRetain(name);
    }
}
