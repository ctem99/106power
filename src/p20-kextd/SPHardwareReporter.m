/* The Hardware list of System Profiler for Mac OS X 10.5.8 on the 64-bit kernel and a POWER8. Mac OS X's own reporter stays where it
 * is and is asked first: it finds the machine, its memory and its speeds. It takes a processor for a core with one thread, though,
 * and has one line for their number. Here CPUs, chips, cores and threads have a line each, as the kernel counts them, the caches are
 * said to be a core's, or a CPU's or the machine's, and the processor goes by its name alone. An IBM machine has its own model, name and serial number, which the firmware
 * layer hands over from OPAL's device tree, and no bus speed. src/p36-leopard/levels.sh makes the bundle. */
#import "opaltree.h"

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

/* IBM's POWER8 machines, for a firmware that gives the model alone or a name that is not the product's. From the titles and first pages of IBM's
 * technical overviews: REDP-5097, 5098, 5102, 5137, 5139, 5222, 5283, 5284, 5405, 5406, 5407, 5412, 5413. */
static NSString *nameOfIBM(NSString *model)
{
    static const struct { const char *model, *name; } machines[] = {
        { "8001-12C", "S821LC" }, { "8001-22C", "S822LC for Big Data" }, { "8247-21L", "S812L" }, { "8247-22L", "S822L" }, { "8247-42L", "S824L" },
        { "8284-22A", "S822" }, { "8286-41A", "S814" }, { "8286-42A", "S824" }, { "8335-GCA", "S822LC" }, { "8335-GTA", "S822LC" },
        { "8335-GTB", "S822LC for High Performance Computing" }, { "8348-21C", "S812LC" }, { "8408-44E", "E850C" }, { "8408-E8E", "E850" },
        { "9080-MHE", "E880C" }, { "9080-MME", "E870C" }, { "9119-MHE", "E880" }, { "9119-MME", "E870" },
    };
    unsigned i;

    for (i = 0; i < sizeof machines / sizeof *machines; i++)
        if ([model isEqualToString:[NSString stringWithUTF8String:machines[i].model]])
            return [NSString stringWithFormat:@"IBM Power System %s", machines[i].name];
    return nil;
}

/* The speed as IBM writes it: cut after two decimals, not rounded. */
static NSString *speed(void)
{
    uint64_t hertz = 0;
    size_t size = sizeof hertz;
    unsigned hundredths;

    if (sysctlbyname("hw.cpufrequency_max", &hertz, &size, NULL, 0) || size != sizeof hertz || hertz < 1000000000) return nil;
    hundredths = hertz / 10000000;
    if (hundredths % 100 == 0) return [NSString stringWithFormat:@"%u GHz", hundredths / 100];
    if (hundredths % 10 == 0) return [NSString stringWithFormat:@"%u.%u GHz", hundredths / 100, hundredths / 10 % 10];
    return [NSString stringWithFormat:@"%u.%02u GHz", hundredths / 100, hundredths % 100];
}

/* The size of a cache as Mac OS X writes it, for number of them; nil when the kernel does not know it */
static NSString *cache(const char *name, unsigned number)
{
    int64_t bytes = 0;
    int32_t shorter = 0;
    size_t size = sizeof bytes;

    if (sysctlbyname(name, &bytes, &size, NULL, 0)) return nil;
    if (size == sizeof shorter) {
        memcpy(&shorter, &bytes, sizeof shorter);
        bytes = shorter;
    }
    bytes *= number;
    if (bytes < 1024) return nil;
    return bytes % 1048576 ? [NSString stringWithFormat:@"%lld KB", bytes / 1024] : [NSString stringWithFormat:@"%lld MB", bytes / 1048576];
}

/* The memory buffers below a node of OPAL's tree: those it has nodes for (ibm,centaur), and one in each CDIMM */
static unsigned buffers(NSDictionary *node, BOOL modules)
{
    NSData *compatible = [[node objectForKey:@"properties"] objectForKey:@"compatible"];
    NSArray *children = [node objectForKey:@"children"];
    unsigned i, found = 0;

    if (modules) found = hasBuffer(node);
    else if ([compatible isKindOfClass:[NSData class]] && [compatible length] >= sizeof "ibm,centaur" && !memcmp([compatible bytes], "ibm,centaur", sizeof "ibm,centaur"))
        found = 1;
    for (i = 0; i < [children count]; i++) found += buffers([children objectAtIndex:i], modules);
    return found;
}

/* The L4 cache, 16 MB in each memory buffer (IBM REDP-5097, 2.1.6); nil on a machine that names none, as QEMU's */
static NSString *l4(void)
{
    NSArray *nodes = opalNodes(nil);
    unsigned i, chips = 0, modules = 0;

    for (i = 0; i < [nodes count]; i++) {
        chips += buffers([nodes objectAtIndex:i], NO);
        modules += buffers([nodes objectAtIndex:i], YES);
    }
    if (!chips) chips = modules;
    return chips ? [NSString stringWithFormat:@"%u MB", chips * 16] : nil;
}

static void describeIBM(NSMutableDictionary *item, NSString *model)
{
    NSString *name = firmware(@"powernv,model-name"), *serial = firmware(@"powernv,system-id"), *clock = speed();

    if (!name || [name hasPrefix:@"ibm,"]) name = nameOfIBM(model);         /* "ibm,witherspoon" is a board */
    [item setObject:model forKey:@"machine_model"];
    [item setObject:name ? name : model forKey:@"machine_name"];
    [item removeObjectForKey:@"serial_number"];
    if (serial && ![serial isEqualToString:@"Unknown"] && ![serial isEqualToString:@"unavailable"]) [item setObject:serial forKey:@"serial_number"];
    if (clock) [item setObject:clock forKey:@"current_processor_speed"];
    if (l4()) [item setObject:l4() forKey:@"cache_l4"];
    [item removeObjectForKey:@"bus_speed"];             /* half the processor's, made up by the layer: POWER8 has no such bus */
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
    [item setObject:[NSString stringWithFormat:@"%d", [threads intValue] / [cores intValue]] forKey:@"threads_core"];
    move(item, @"l2_cache_size", @"cache_l2");
    move(item, @"l3_cache_size", @"cache_l3");
    if (cache("hw.l1icachesize", 1)) [item setObject:cache("hw.l1icachesize", 1) forKey:@"cache_l1i"];
    if (cache("hw.l1dcachesize", 1)) [item setObject:cache("hw.l1dcachesize", 1) forKey:@"cache_l1d"];
    if (cache("hw.l3cachesize", 1)) [item setObject:cache("hw.l3cachesize", [cores intValue] / [cpus intValue]) forKey:@"cache_l3_cpu"];
    if ([type hasPrefix:@"PowerPC "]) [item setObject:[type substringFromIndex:8] forKey:@"cpu_type"];
    if (model) [item setObject:model forKey:@"machine_name"];
    if ((model = firmware(@"powernv,model"))) describeIBM(item, model);
    return item;
}

@implementation SPHardwareReporter

- (id)updateDictionary:(NSDictionary *)request
{
    NSMutableDictionary *report = [super updateDictionary:request];
    NSBundle *apple = [NSBundle bundleWithPath:@"/System/Library/SystemProfiler/SPPlatformReporter.spreporter"];
    NSEnumerator *all = [entriesOfApple(apple, request, report) objectEnumerator];
    NSDictionary *found;

    while ((found = [all nextObject])) [[report objectForKey:@"_items"] addObject:describe(found, apple)];
    return report;
}

@end
