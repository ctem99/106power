/* The part Cluster of System Profiler for Mac OS X 10.5.8, below Hardware: the machines joined to this one, a node each. Without an entry in the
 * report's list System Profiler shows the sentence no_info_found of the bundle, as it does for SAS or Serial-ATA on a machine without them. No service
 * that joins machines is there yet, so the list is empty. src/p36-leopard/levels.sh makes the bundle. */
#import <Foundation/Foundation.h>

@interface SPReporter : NSObject        /* SPSupport.framework's */
{
    NSBundle *_bundle;
}
- (id)updateDictionary:(NSDictionary *)request;
@end

@interface SPClusterReporter : SPReporter
@end

@implementation SPClusterReporter

- (id)updateDictionary:(NSDictionary *)request
{
    NSMutableDictionary *report = [super updateDictionary:request];

    [[report objectForKey:@"_items"] removeAllObjects];
    return report;
}

@end
