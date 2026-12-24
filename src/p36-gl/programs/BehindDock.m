/*
 * P36: a window as wide as the screen is shown behind the Dock and taken away again, so that the window server draws all of the Dock
 * anew, in one go. Runs in the guest: BehindDock [times], once without a number. It says "NUMBER of TIMES" after each, when the Dock
 * has had three seconds to be whole again, and leaves it so for five more. Always exits 0: tests/p36/opengl.sh, which starts it, looks at the Dock.
 */
#import <Cocoa/Cocoa.h>
#include <stdio.h>
#include <stdlib.h>

static void turn(double seconds)
{
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]];
}

int main(int argc, char **argv)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    int k, times = argc > 1 ? atoi(argv[1]) : 1;
    NSRect r;
    NSWindow *window;

    [NSApplication sharedApplication];
    r = [[NSScreen mainScreen] frame];
    r.size.height = 200;
    window = [[NSWindow alloc] initWithContentRect:r styleMask:NSBorderlessWindowMask backing:NSBackingStoreBuffered defer:NO];
    [window setBackgroundColor:[NSColor whiteColor]];
    for (k = 1; k <= times; k++) {
        [window orderFrontRegardless];
        [window display];
        turn(2);
        [window orderOut:nil];
        turn(3);
        printf("%d of %d\n", k, times);
        fflush(stdout);
        turn(k < times ? 5 : 0);
    }
    [pool release];
    return 0;
}
