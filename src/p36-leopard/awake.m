// Keeps macOS from slowing a QEMU with a window down when the window is covered (App Nap): the guest's clock would run on and its
// programs time out. run.sh builds it and loads it into QEMU with DYLD_INSERT_LIBRARIES.
#import <Foundation/Foundation.h>

__attribute__((constructor)) static void awake(void)
{
    static id activity;

    @autoreleasepool {
        [NSUserDefaults.standardUserDefaults registerDefaults:@{ @"NSAppSleepDisabled" : @YES }];
        activity = [NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiated | NSActivityLatencyCritical
                                                                reason:@"a guest runs"];
    }
}
