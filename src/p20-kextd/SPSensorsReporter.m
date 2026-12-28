/* The part Sensors of System Profiler for Mac OS X 10.5.8 on an IBM machine: temperatures, fans and power supplies, read of OPAL through
 * PowerNVSensors when the page is made. Which there are is in the node sensors of OPAL's device tree, in one of two forms:
 *   on a machine with a service processor (skiboot hw/fsp/fsp-sensor.c) up to three nodes a sensor, amb-temp#1-data, -thrs and -faulted, each
 *   with a sensor-id. The value is in degrees Celsius, revolutions a minute or watts; thrs is the highest temperature or the lowest speed,
 *   and its node has the location code; faulted is not 0 when the part is
 *   else one node a sensor (doc/device-tree/ibm,opal/sensors.rst; hw/dts.c), core-temp@20, with sensor-type, sensor-data and sensor-status.
 *   A core is named by its number in this system, a memory buffer by its chip's
 * A sensor OPAL gives no value for has no line for it. When there are sensors and none can be read, the page says that there was an error.
 * src/p36-leopard/levels.sh makes the bundle. */
#import "opaltree.h"

@interface SPSensorsReporter : SPReporter
@end

enum { Temperature, Fan, Supply, Kinds };

static NSNumber *valueOf(NSDictionary *node, NSString *property, BOOL *silent)
{
    uint64_t handle;

    if (!numberOf(node, property, &handle)) return nil;
    return asked(@"Sensor", [NSNumber numberWithUnsignedInt:handle], @"Sensors", [NSString stringWithFormat:@"0x%08x", (unsigned)handle], silent);
}

static NSString *withUnit(NSNumber *value, int kind)
{
    static const char *const units[Kinds] = { "\xc2\xb0""C", "RPM", "W" };

    return [NSString stringWithFormat:@"%lld %@", [value longLongValue], [NSString stringWithUTF8String:units[kind]]];
}

static void set(NSMutableDictionary *item, NSString *line, NSNumber *value, int kind)
{
    if (value) [item setObject:withUnit(value, kind) forKey:line];
}

static NSMutableDictionary *itemNamed(NSMutableArray *items, NSString *name)
{
    NSMutableDictionary *item;
    unsigned i;

    for (i = 0; i < [items count]; i++)
        if ([[[items objectAtIndex:i] objectForKey:@"_name"] isEqualToString:name]) return [items objectAtIndex:i];
    item = [NSMutableDictionary dictionaryWithObject:name forKey:@"_name"];
    [items addObject:item];
    return item;
}

/* One node of a service processor's machine; NO when it is another's */
static BOOL fromServiceProcessor(NSDictionary *node, NSArray *kinds, BOOL *silent)
{
    static NSString *const classes[][2] = { { @"amb-temp", @"Ambient" }, { @"cooling-fan", @"Fan" }, { @"power", @"Power Supply" }, { @"power-supply", @"Power Supply" } };
    static const int kindOf[] = { Temperature, Fan, Supply, Supply };
    NSString *name = [node objectForKey:@"name"], *location = textOf(node, @"ibm,loc-code"), *what;
    NSRange mark = [name rangeOfString:@"#"], dash;
    NSMutableDictionary *item;
    NSNumber *value;
    unsigned i;

    if (mark.location == NSNotFound) return NO;
    for (i = 0; i < sizeof classes / sizeof *classes && ![[name substringToIndex:mark.location] isEqualToString:classes[i][0]]; i++) ;
    dash = [name rangeOfString:@"-" options:0 range:NSMakeRange(mark.location, [name length] - mark.location)];
    if (i == sizeof classes / sizeof *classes || dash.location == NSNotFound) return NO;
    what = [name substringFromIndex:dash.location + 1];
    /* a power supply's number has 0x1000 before it (normalize_power_rid) */
    item = itemNamed([kinds objectAtIndex:kindOf[i]], [NSString stringWithFormat:@"%@ %d", classes[i][1],
        [[name substringWithRange:NSMakeRange(mark.location + 1, dash.location - mark.location - 1)] intValue] & 0xfff]);
    if (location) [item setObject:location forKey:@"sensor_location"];
    if (!(value = valueOf(node, @"sensor-id", silent))) return YES;
    if ([what isEqualToString:@"data"]) set(item, @"sensor_value", value, kindOf[i]);
    if ([what isEqualToString:@"thrs"]) set(item, kindOf[i] == Fan ? @"sensor_minimum" : @"sensor_maximum", value, kindOf[i]);
    if ([what isEqualToString:@"faulted"]) [item setObject:[value longLongValue] ? @"fault" : @"ok" forKey:@"sensor_status"];
    return YES;
}

/* The number this system gives the core with that thread */
static NSString *coreWith(uint64_t pir)
{
    NSEnumerator *all = [childrenOf(@"/cpus", nil) objectEnumerator];
    NSDictionary *thread;
    uint64_t number;

    while ((thread = [all nextObject]))
        if (numberOf(thread, @"ibm,pir", &number) && number == pir && numberOf(thread, @"powernv,core", &number)) return [NSString stringWithFormat:@"Core %llu", number];
    return nil;
}

static void fromChips(NSDictionary *node, NSArray *kinds, BOOL *silent)
{
    static NSString *const types[Kinds] = { @"temp", @"fan", @"power" }, *const states[] = { @"ok", @"warning", @"critical", @"fatal" };
    NSString *type = textOf(node, @"sensor-type"), *name = nil;
    NSMutableDictionary *item;
    NSNumber *status;
    uint64_t number;
    int kind;

    for (kind = 0; kind < Kinds && ![type isEqualToString:types[kind]]; kind++) ;
    if (kind == Kinds) return;
    if (numberOf(node, @"ibm,pir", &number)) name = coreWith(number);
    else if (numberOf(node, @"ibm,chip-id", &number) && [[node objectForKey:@"name"] isEqualToString:@"mem-temp"])
        name = [NSString stringWithFormat:@"Memory Buffer %llu", number & 0xffff];
    if (!name) name = textOf(node, @"label");
    if (!name) name = [NSString stringWithFormat:@"%@ %@", [node objectForKey:@"name"], [node objectForKey:@"unit"]];
    item = itemNamed([kinds objectAtIndex:kind], name);
    set(item, @"sensor_value", valueOf(node, @"sensor-data", silent), kind);
    status = valueOf(node, @"sensor-status", silent);
    if (status) [item setObject:states[[status longLongValue] & 3] forKey:@"sensor_status"];
}

@implementation SPSensorsReporter

- (id)updateDictionary:(NSDictionary *)request
{
    static NSString *const names[Kinds] = { @"temperatures", @"fans", @"power_supplies" };
    NSMutableDictionary *report = [super updateDictionary:request];
    NSMutableArray *items = [report objectForKey:@"_items"];
    NSArray *sensors = opalNodes(@"sensors"), *kinds = [NSArray arrayWithObjects:[NSMutableArray array], [NSMutableArray array], [NSMutableArray array], nil];
    BOOL silent = NO, read = NO;
    unsigned i, k;

    [items removeAllObjects];
    sensors = [sensors count] ? [[sensors objectAtIndex:0] objectForKey:@"children"] : nil;
    for (i = 0; i < [sensors count]; i++)
        if (!fromServiceProcessor([sensors objectAtIndex:i], kinds, &silent)) fromChips([sensors objectAtIndex:i], kinds, &silent);
    for (k = 0; k < Kinds; k++) {
        NSArray *kind = [kinds objectAtIndex:k];

        if (![kind count]) continue;
        [items addObject:[NSDictionary dictionaryWithObjectsAndKeys:names[k], @"_name", kind, @"_items", nil]];
        for (i = 0; i < [kind count]; i++)
            if ([[kind objectAtIndex:i] objectForKey:@"sensor_value"] || [[kind objectAtIndex:i] objectForKey:@"sensor_status"]) read = YES;
    }
    return [items count] && !read ? nil : report;       /* nil: reporter_error; an empty list: no_info_found */
}

@end
