/* QuickLookUI at the place where the Finder of 10.5.8 looks for it (build.sh). In 10.6 it is a part of Quartz, which the Finder loads too:
   the older library beside it would give the process each class twice. Everything comes from the one in Quartz. That one still answers the
   messages of 10.5 when a class with the name QuickLookUIMarker is there; without it setURLs: and its kin raise an exception. One message
   it no longer has. */
#import <Foundation/Foundation.h>

@interface QuickLookUIMarker : NSObject
@end

@implementation QuickLookUIMarker
@end

@interface QLPreviewPanel : NSObject
@end

@implementation QLPreviewPanel (Finder10_5)
- (void)setEnableDragNDrop:(BOOL)enable {}
@end
