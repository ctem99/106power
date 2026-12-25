/* The Hardware list of System Profiler for Mac OS X 10.5.8 on the 64-bit kernel and a POWER8. Mac OS X's own reporter stays where it
 * is and is asked first: it finds the machine, its memory and its speeds. It takes a processor for a core with one thread, though,
 * and has one line for their number. Here CPUs, chips, cores and threads have a line each, as the kernel counts them, the caches are
 * said to be a core's, and the processor goes by its name alone. src/p36-leopard/levels.sh makes the bundle. */
#import <Foundation/Foundation.h>
#include <sys/types.h>
#include <sys/sysctl.h>

@interface SPReporter : NSObject        /* SPSupport.framework's */
{
    NSBundle *_bundle;
}
- (id)updateDictionary:(NSDictionary *)request;
@end

@interface SPHardwareReporter : SPReporter
@end

static NSString *count(const char *name)        /* nil when the kernel does not count them */
{
    int number = 0;
    size_t size = sizeof number;

    if (sysctlbyname(name, &number, &size, NULL, 0) || size != sizeof number || number < 1) return nil;
    return [NSString stringWithFormat:@"%d", number];
}

static void move(NSMutableDictionary *item, NSString *from, NSString *to)
{
    id value = [[[item objectForKey:from] retain] autorelease];

    if (!value) return;
    [item removeObjectForKey:from];
    [item setObject:value forKey:to];
}

/* What Mac OS X's reporter calls this model. It asks for "<model>,Quad" itself when there are four cores, which only one model has. */
static NSString *nameOfModel(NSBundle *apple)
{
    char model[64] = "";
    size_t size = sizeof model - 1;
    NSString *types = [apple pathForResource:@"SPMachineTypes" ofType:@"plist"];

    if (!types || sysctlbyname("hw.model", model, &size, NULL, 0)) return nil;
    return [[NSDictionary dictionaryWithContentsOfFile:types] objectForKey:[NSString stringWithUTF8String:model]];
}

static NSDictionary *describe(NSDictionary *found, NSBundle *apple)
{
    NSString *cpus = count("hw.packages"), *chips = count("hw.chips"), *cores = count("hw.physicalcpu_max"), *threads = count("hw.logicalcpu_max");
    NSMutableDictionary *item = [NSMutableDictionary dictionaryWithDictionary:found];
    NSString *type = [item objectForKey:@"cpu_type"], *model = nameOfModel(apple);

    if (!cpus || !chips || !cores || !threads) return found;
    [item removeObjectForKey:@"number_processors"];
    [item setObject:cpus forKey:@"number_cpus"];
    [item setObject:chips forKey:@"number_chips"];
    [item setObject:cores forKey:@"number_cores"];
    [item setObject:threads forKey:@"number_threads"];
    move(item, @"l2_cache_size", @"l2_cache_core");
    move(item, @"l3_cache_size", @"l3_cache_core");
    if ([type hasPrefix:@"PowerPC "]) [item setObject:[type substringFromIndex:8] forKey:@"cpu_type"];
    if (model) [item setObject:model forKey:@"machine_name"];
    return item;
}

@implementation SPHardwareReporter

- (id)updateDictionary:(NSDictionary *)request
{
    NSMutableDictionary *report = [super updateDictionary:request];
    NSBundle *apple = [NSBundle bundleWithPath:@"/System/Library/SystemProfiler/SPPlatformReporter.spreporter"];
    SPReporter *asked = [[[[apple principalClass] alloc] init] autorelease];
    NSMutableArray *items = [report objectForKey:@"_items"];
    NSEnumerator *all = [[NSArray arrayWithArray:[[asked updateDictionary:request] objectForKey:@"_items"]] objectEnumerator];
    NSDictionary *found;

    [items removeAllObjects];           /* the list is the request's own: the entry found is in it already */
    while ((found = [all nextObject])) [items addObject:describe(found, apple)];
    return report;
}

@end
