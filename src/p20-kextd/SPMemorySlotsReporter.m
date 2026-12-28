/* The part Memory of System Profiler for Mac OS X 10.5.8 on an IBM machine. Mac OS X's own reporter stays where it is and is asked first: it
 * has the slots, their size, type, part and serial number from the node /memory, as the firmware layer makes it of OPAL's device tree. It says
 * Unknown where a list is missing; those lines go. From the module's node in OPAL's tree, ms-dimm, found by the label of its slot, come the
 * speed and the manufacturer, where they are there, and the L4 cache: 16 MB in the memory buffer each CDIMM has (IBM REDP-5097, 2.1.6).
 * On another machine the page is Mac OS X's. src/p36-leopard/levels.sh makes the bundle, with the identifier of Mac OS X's. */
#import "opaltree.h"

@interface SPMemorySlotsReporter : SPReporter
@end

static void addModules(NSDictionary *node, NSMutableDictionary *modules)
{
    NSEnumerator *all = [[node objectForKey:@"children"] objectEnumerator];
    NSString *location = textOf(node, @"ibm,loc-code");

    if (location && [[node objectForKey:@"name"] isEqualToString:@"ms-dimm"]) [modules setObject:node forKey:placeOf(location)];
    while ((node = [all nextObject])) addModules(node, modules);
}

static NSDictionary *describe(NSDictionary *found, NSDictionary *modules)
{
    NSMutableDictionary *item = [NSMutableDictionary dictionaryWithDictionary:found];
    NSDictionary *module = [modules objectForKey:[found objectForKey:@"_name"]];
    NSArray *slots = [found objectForKey:@"_items"];
    NSEnumerator *all = [[found allKeys] objectEnumerator];
    NSMutableArray *described = [NSMutableArray array];
    NSString *key;
    uint64_t hertz;
    unsigned i;

    while ((key = [all nextObject]))
        if ([[found objectForKey:key] isEqual:@"unknown"]) [item removeObjectForKey:key];
    for (i = 0; i < [slots count]; i++) [described addObject:describe([slots objectAtIndex:i], modules)];
    if (slots) [item setObject:described forKey:@"_items"];
    if (!module) return item;
    if (numberOf(module, @"ibm,memory-bus-frequency", &hertz) && hertz)
        [item setObject:[NSString stringWithFormat:@"%llu MHz", hertz / 1000000] forKey:@"dimm_speed"];
    if (textOf(module, @"vendor")) [item setObject:textOf(module, @"vendor") forKey:@"dimm_manufacturer"];
    if (hasBuffer(module)) [item setObject:@"16 MB" forKey:@"dimm_l4_cache"];
    return item;
}

@implementation SPMemorySlotsReporter

- (id)updateDictionary:(NSDictionary *)request
{
    NSMutableDictionary *report = [super updateDictionary:request], *modules = [NSMutableDictionary dictionary];
    NSArray *found = entriesOfApple([NSBundle bundleWithPath:@"/System/Library/SystemProfiler/SPMemoryReporter.spreporter"], request, report);
    NSArray *vpd = opalNodes(@"vpd");
    BOOL ibm = firmware(@"powernv,model") != nil;
    unsigned i;

    if ([vpd count]) addModules([vpd objectAtIndex:0], modules);
    for (i = 0; i < [found count]; i++) [[report objectForKey:@"_items"] addObject:ibm ? describe([found objectAtIndex:i], modules) : [found objectAtIndex:i]];
    return report;
}

@end
