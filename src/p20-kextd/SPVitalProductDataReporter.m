/* The part Vital Product Data of System Profiler for Mac OS X 10.5.8 on an IBM machine: the parts it is made of, each inside the one it sits
 * in, as the service processor lists them and OPAL's device tree has them in the node vpd (skiboot doc/device-tree/vpd.rst, hdata/vpd.c).
 * A part is called by its node, whose name skiboot has from IBM's list of kinds: power-supply is Power Supply. Its lines are the part's
 * description, its place, which is the end of the location code, the whole of that code, which has the enclosure's serial number in it, CCIN,
 * the numbers of the field replaceable unit and of the part, and the serial number; and, where the place has service indicators, whether
 * Identify and Fault are lit, asked of OPAL through PowerNVSensors when the page is made. A CDIMM has the L4 cache of its memory buffer, 16 MB
 * (IBM REDP-5097, 2.1.6).
 * src/p36-leopard/levels.sh makes the bundle. */
#import "opaltree.h"

@interface SPVitalProductDataReporter : SPReporter
@end

/* "usb-connector" as USB Connector: the words with a capital, the short forms in capitals, and a few written out */
static NSString *kindOf(NSString *name)
{
    static NSString *const whole[][2] = { { @"io", @"I/O" }, { @"ms", @"Memory" }, { @"op", @"Operator" } };
    static NSString *const capitals[] = { @"cuod", @"dasd", @"dimm", @"fru", @"hmc", @"ide", @"ioc", @"led", @"numa", @"nvram", @"pci", @"phb", @"psc", @"rio",
        @"sas", @"scsi", @"smp", @"sp", @"spcn", @"usb", @"vpd", @"vrm" };
    NSMutableArray *words = [NSMutableArray array];
    NSEnumerator *all = [[name componentsSeparatedByString:@"-"] objectEnumerator];
    NSString *word;
    unsigned i;

    while ((word = [all nextObject])) {
        for (i = 0; i < sizeof capitals / sizeof *capitals && ![word isEqualToString:capitals[i]]; i++) ;
        word = i < sizeof capitals / sizeof *capitals ? [word uppercaseString] : [word capitalizedString];
        for (i = 0; i < sizeof whole / sizeof *whole; i++)
            if ([[word lowercaseString] isEqualToString:whole[i][0]]) word = whole[i][1];
        [words addObject:word];
    }
    return [words componentsJoinedByString:@" "];
}

static NSMutableDictionary *part(NSDictionary *node, BOOL *wait)
{
    static NSString *const lines[][2] = {
        { @"description", @"vpd_description" }, { @"ibm,loc-code", @"vpd_location" }, { @"ccin", @"vpd_ccin" }, { @"fru-number", @"vpd_fru" },
        { @"part-number", @"vpd_part" }, { @"serial-number", @"vpd_serial" },
    };
    static NSString *const lights[][2] = { { @"Identify", @"vpd_identify" }, { @"Fault", @"vpd_fault" }, { @"Attention", @"vpd_attention" } };
    NSMutableDictionary *item = [NSMutableDictionary dictionaryWithObject:kindOf([node objectForKey:@"name"]) forKey:@"_name"];
    NSString *location = textOf(node, @"ibm,loc-code"), *text;
    NSMutableArray *inside = [NSMutableArray array];
    NSEnumerator *all;
    NSDictionary *child, *lit;
    unsigned i;

    for (i = 0; i < sizeof lines / sizeof *lines; i++)
        if ((text = textOf(node, lines[i][0]))) [item setObject:text forKey:lines[i][1]];
    if (location && ![placeOf(location) isEqualToString:location]) [item setObject:placeOf(location) forKey:@"vpd_place"];
    if (hasBuffer(node)) [item setObject:@"16 MB" forKey:@"vpd_l4_cache"];
    lit = location ? asked(@"Indicator", location, @"Indicators", location, wait) : nil;
    for (i = 0; i < sizeof lights / sizeof *lights; i++)
        if ([lit objectForKey:lights[i][0]]) [item setObject:[[lit objectForKey:lights[i][0]] boolValue] ? @"on" : @"off" forKey:lights[i][1]];
    all = [[node objectForKey:@"children"] objectEnumerator];
    while ((child = [all nextObject])) [inside addObject:part(child, wait)];
    if ([inside count]) [item setObject:inside forKey:@"_items"];
    return item;
}

@implementation SPVitalProductDataReporter

- (id)updateDictionary:(NSDictionary *)request
{
    NSMutableDictionary *report = [super updateDictionary:request];
    NSMutableArray *items = [report objectForKey:@"_items"];
    NSArray *found = opalNodes(@"vpd");
    BOOL wait = NO;            /* OPAL holds the indicators */
    unsigned i;

    [items removeAllObjects];
    found = [found count] ? [[found objectAtIndex:0] objectForKey:@"children"] : nil;
    for (i = 0; i < [found count]; i++) [items addObject:part([found objectAtIndex:i], &wait)];
    return report;
}

@end
