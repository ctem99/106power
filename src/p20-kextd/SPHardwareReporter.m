/* The Hardware list of System Profiler for Mac OS X 10.5.8 on the 64-bit kernel and a POWER8. Mac OS X's own reporter stays where it
 * is and is asked first: it finds the machine, its memory and its speeds. It takes a processor for a core with one thread, though,
 * and has one line for their number. Here CPUs, chips, cores and threads have a line each, as the kernel counts them, the caches are
 * said to be a core's, and the processor goes by its name alone. An IBM machine has its own model, name and serial number, which the firmware
 * layer hands over from OPAL's device tree, and no bus speed. src/p36-leopard/levels.sh makes the bundle. */
#import <Foundation/Foundation.h>
#include <IOKit/IOKitLib.h>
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

/* A text the firmware layer has put into the root of the device tree; nil on a machine without it. */
static NSString *firmware(NSString *name)
{
    io_registry_entry_t root = IORegistryEntryFromPath(kIOMasterPortDefault, "IODeviceTree:/");
    NSString *text = nil;
    id value;

    if (!root) return nil;
    value = (id)IORegistryEntryCreateCFProperty(root, (CFStringRef)name, NULL, 0);
    IOObjectRelease(root);
    if ([value isKindOfClass:[NSData class]] && memchr([value bytes], 0, [value length]))
        text = [[NSString stringWithUTF8String:[value bytes]] stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
    [value release];
    return [text length] ? text : nil;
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

static void describeIBM(NSMutableDictionary *item, NSString *model)
{
    NSString *name = firmware(@"powernv,model-name"), *serial = firmware(@"powernv,system-id"), *clock = speed();

    if (!name || [name hasPrefix:@"ibm,"]) name = nameOfIBM(model);         /* "ibm,witherspoon" is a board */
    [item setObject:model forKey:@"machine_model"];
    [item setObject:name ? name : model forKey:@"machine_name"];
    if (serial && ![serial isEqualToString:@"Unknown"]) [item setObject:serial forKey:@"serial_number"];
    if (clock) [item setObject:clock forKey:@"current_processor_speed"];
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
    move(item, @"l2_cache_size", @"l2_cache_core");
    move(item, @"l3_cache_size", @"l3_cache_core");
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
    SPReporter *asked = [[[[apple principalClass] alloc] init] autorelease];
    NSMutableArray *items = [report objectForKey:@"_items"];
    NSEnumerator *all = [[NSArray arrayWithArray:[[asked updateDictionary:request] objectForKey:@"_items"]] objectEnumerator];
    NSDictionary *found;

    [items removeAllObjects];           /* the list is the request's own: the entry found is in it already */
    while ((found = [all nextObject])) [items addObject:describe(found, apple)];
    return report;
}

@end
