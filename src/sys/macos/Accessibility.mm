#include "include/sys/macos/MacOS.h"

#import <AppKit/AppKit.h>

bool Mac_ReduceMotion() {
    return [[NSWorkspace sharedWorkspace] accessibilityDisplayShouldReduceMotion];
}
