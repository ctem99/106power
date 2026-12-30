/* The class that SystemUIServer of 10.5.8 asks of SystemUIPlugin and 10.6 no longer has (build.sh): the base of the small tiles
   ("docklings") of 10.0. No tile is made from it. */
#import <Foundation/Foundation.h>

@interface NSDockExtra : NSObject
- (id)initWithBundle:(NSBundle *)bundle;
- (id)initWithBundle:(NSBundle *)bundle data:(NSData *)data;
@end

@implementation NSDockExtra
- (id)initWithBundle:(NSBundle *)bundle { return [self initWithBundle:bundle data:nil]; }
- (id)initWithBundle:(NSBundle *)bundle data:(NSData *)data {
  [self release];
  return nil;
}
@end
