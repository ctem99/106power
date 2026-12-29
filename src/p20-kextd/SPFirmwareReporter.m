/* The part Firmware of System Profiler for Mac OS X 10.5.8 on an IBM machine: the firmware the machine started with, a component each, from
 * OPAL's device tree.
 *   Platform Firmware  ml-version and mi-version of the node firmware, on a machine with a service processor: "ML <T side> <P side> <the side
 *                      it started from>" (skiboot doc/device-tree/ibm,opal/firmware.rst). The names of the sides are those of IBM's lsmcode
 *   OPAL               version of the same node
 *   the others         the properties of ibm,firmware-versions (doc/device-tree/ibm,firmware-versions.rst), on an OpenPOWER machine. Their
 *                      names are the projects' own; one that is not listed here is shown as the property is called
 * src/p36-leopard/levels.sh makes the bundle. */
#import "opaltree.h"

@interface SPFirmwareReporter : SPReporter
@end

static void add(NSMutableArray *items, NSString *name, NSString *version)
{
    if (version) [items addObject:[NSMutableDictionary dictionaryWithObjectsAndKeys:name, @"_name", version, @"firmware_version", nil]];
}

/* Side 0, T, 1, P, or 2, the one the machine started from, as "FW860.30 (SV860_103)" */
static NSString *side(NSString *levels, NSString *images, unsigned n)
{
    NSArray *level = [levels componentsSeparatedByString:@" "], *image = [images componentsSeparatedByString:@" "];

    if ([level count] != 4 || ![[level objectAtIndex:0] isEqualToString:@"ML"]) return nil;
    if ([image count] != 4 || ![[image objectAtIndex:0] isEqualToString:@"MI"]) return [level objectAtIndex:n + 1];
    return [NSString stringWithFormat:@"%@ (%@)", [level objectAtIndex:n + 1], [image objectAtIndex:n + 1]];
}

@implementation SPFirmwareReporter

- (id)updateDictionary:(NSDictionary *)request
{
    static NSString *const names[][2] = {
        { @"version", @"Firmware Image" }, { @"open-power", @"OpenPOWER" }, { @"hostboot", @"Hostboot" }, { @"hostboot-binaries", @"Hostboot Binaries" },
        { @"skiboot", @"Skiboot" }, { @"occ", @"OCC" }, { @"capp-ucode", @"CAPP Microcode" }, { @"sbe", @"SBE" }, { @"petitboot", @"Petitboot" },
        { @"linux", @"Linux" }, { @"buildroot", @"Buildroot" }, { @"bmc-firmware-version", @"BMC" },
    };
    NSMutableDictionary *report = [super updateDictionary:request];
    NSMutableArray *items = [report objectForKey:@"_items"];
    NSDictionary *node;
    NSString *levels, *images, *name;
    NSEnumerator *all;
    unsigned i;

    [items removeAllObjects];
    if ([opalNodes(@"firmware") count]) {
        node = [opalNodes(@"firmware") objectAtIndex:0];
        levels = textOf(node, @"ml-version");
        images = textOf(node, @"mi-version");
        add(items, @"Platform Firmware", side(levels, images, 2));
        if ([items count]) {
            [[items lastObject] setObject:side(levels, images, 0) forKey:@"firmware_temporary"];
            [[items lastObject] setObject:side(levels, images, 1) forKey:@"firmware_permanent"];
        }
        add(items, @"OPAL", textOf(node, @"version"));
    }
    if ([opalNodes(@"ibm,firmware-versions") count]) {
        node = [opalNodes(@"ibm,firmware-versions") objectAtIndex:0];
        for (i = 0; i < sizeof names / sizeof *names; i++) add(items, names[i][1], textOf(node, names[i][0]));
        all = [[[[node objectForKey:@"properties"] allKeys] sortedArrayUsingSelector:@selector(compare:)] objectEnumerator];
        while ((name = [all nextObject])) {
            for (i = 0; i < sizeof names / sizeof *names && ![name isEqualToString:names[i][0]]; i++) ;
            if (i == sizeof names / sizeof *names && ![name isEqualToString:@"name"] && ![name hasPrefix:@"AAPL,"]) add(items, name, textOf(node, name));
        }
    }
    return report;
}

@end
