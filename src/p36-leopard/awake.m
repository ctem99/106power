// What a QEMU with a window needs of macOS. run.sh builds it and loads it into QEMU with DYLD_INSERT_LIBRARIES.
//  - macOS slows a program down whose window is covered (App Nap): the guest's clock would run on and its programs time out.
//  - with zoom-to-fit QEMU's window keeps the size it is made with, 320 x 240 points on a Retina screen, whatever the guest
//    shows, and it opens behind the others: here it gets 1024 x 768, the middle of the screen, and the place above
//    the others. The keyboard stays with the program in use until the window is clicked: macOS gives it to no program that asks.
#import <AppKit/AppKit.h>

static void show(int tries)
{
    for (NSWindow *window in NSApp.windows) {
        if (!window.visible || !(window.styleMask & NSWindowStyleMaskTitled))
            continue;
        [window setContentSize:NSMakeSize(1024, 768)];
        [window center];
        [window orderFrontRegardless];
        return;
    }
    if (tries)
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 5), dispatch_get_main_queue(), ^{ show(tries - 1); });
}

__attribute__((constructor)) static void awake(void)
{
    static id activity;

    @autoreleasepool {
        [NSUserDefaults.standardUserDefaults registerDefaults:@{ @"NSAppSleepDisabled" : @YES }];
        activity = [NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiated | NSActivityLatencyCritical
                                                                reason:@"a guest runs"];
        [NSNotificationCenter.defaultCenter addObserverForName:NSApplicationDidFinishLaunchingNotification object:nil
            queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *note) { show(50); }];
    }
}
