/* What the pages of System Profiler for an IBM machine share: the device tree the firmware layer hands over, in Foundation's objects, and
 * PowerNVSensors (src/p17-kexts/), which reads sensors and service indicators. The node /powernv,opal has OPAL's own nodes as skiboot made
 * them: vpd, ibm,firmware-versions, firmware, leds, sensors, nx, hwrng. */
#import <Foundation/Foundation.h>
#include <IOKit/IOKitLib.h>
#include <sys/types.h>
#include <sys/sysctl.h>

#define SHARED	static __attribute__((unused))

@interface SPReporter : NSObject        /* SPSupport.framework's */
{
    NSBundle *_bundle;
}
- (id)updateDictionary:(NSDictionary *)request;
@end

/* A node and all below it: name, unit, the unit address, properties, a dictionary, and children, an array of such dictionaries in the
 * tree's order */
SHARED NSDictionary *nodeOf(io_registry_entry_t entry)
{
    NSMutableArray *children = [NSMutableArray array];
    CFMutableDictionaryRef properties = NULL;
    io_iterator_t all = 0;
    io_registry_entry_t child;
    io_name_t name = "", unit = "";

    IORegistryEntryGetNameInPlane(entry, kIODeviceTreePlane, name);
    if (IORegistryEntryGetLocationInPlane(entry, kIODeviceTreePlane, unit)) unit[0] = 0;
    IORegistryEntryCreateCFProperties(entry, &properties, NULL, 0);
    if (!IORegistryEntryGetChildIterator(entry, kIODeviceTreePlane, &all)) {
        while ((child = IOIteratorNext(all))) {
            [children addObject:nodeOf(child)];
            IOObjectRelease(child);
        }
        IOObjectRelease(all);
    }
    return [NSDictionary dictionaryWithObjectsAndKeys:[NSString stringWithUTF8String:name], @"name", [NSString stringWithUTF8String:unit], @"unit",
        children, @"children", properties ? [(id)properties autorelease] : (id)[NSDictionary dictionary], @"properties", nil];
}

/* The children of a node of the tree, "/" or "/cpus", each with all below it, or those with one name; none when it is not there */
SHARED NSArray *childrenOf(NSString *path, NSString *name)
{
    io_registry_entry_t node = IORegistryEntryFromPath(kIOMasterPortDefault, [[@"IODeviceTree:" stringByAppendingString:path] UTF8String]), child;
    NSMutableArray *found = [NSMutableArray array];
    io_iterator_t all = 0;
    io_name_t called;

    if (!node) return found;
    if (!IORegistryEntryGetChildIterator(node, kIODeviceTreePlane, &all)) {
        while ((child = IOIteratorNext(all))) {
            if (!name || (!IORegistryEntryGetNameInPlane(child, kIODeviceTreePlane, called) && !strcmp(called, [name UTF8String])))
                [found addObject:nodeOf(child)];
            IOObjectRelease(child);
        }
        IOObjectRelease(all);
    }
    IOObjectRelease(node);
    return found;
}

/* OPAL's nodes of that name, one for vpd, one for each chip for nx */
SHARED NSArray *opalNodes(NSString *name)
{
    return childrenOf(@"/powernv,opal", name);
}

/* A property that is a text, without the blanks around it; nil when it is not there, empty or something else */
SHARED NSString *textOf(NSDictionary *node, NSString *property)
{
    NSData *value = [[node objectForKey:@"properties"] objectForKey:property];
    const char *bytes = [value isKindOfClass:[NSData class]] ? [value bytes] : NULL;
    unsigned length = bytes ? [value length] : 0, i;
    NSString *text;

    while (length && !bytes[length - 1]) length--;      /* ml-version has no 0 at its end, the others have */
    for (i = 0; i < length; i++)
        if (bytes[i] < ' ' || bytes[i] > '~') return nil;
    text = [[[NSString alloc] initWithBytes:bytes length:length encoding:NSASCIIStringEncoding] autorelease];
    text = [text stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
    return [text length] ? text : nil;
}

/* A property that is a number of one or two cells */
SHARED BOOL numberOf(NSDictionary *node, NSString *property, uint64_t *number)
{
    NSData *value = [[node objectForKey:@"properties"] objectForKey:property];
    const unsigned char *bytes;
    unsigned i;

    if (![value isKindOfClass:[NSData class]] || ([value length] != 4 && [value length] != 8)) return NO;
    bytes = [value bytes];
    for (*number = 0, i = 0; i < [value length]; i++) *number = *number << 8 | bytes[i];
    return YES;
}

/* Where a part sits, as IBM labels it: a location code without the enclosure's type, model and serial number before it, P1-C16 of
 * U78C9.001.<number>-P1-C16; a text of another form whole */
SHARED NSString *placeOf(NSString *location)
{
    NSRange dash = [location rangeOfString:@"-"];

    if (dash.location == NSNotFound || ![location hasPrefix:@"U"]) return location;
    return [location substringFromIndex:dash.location + 1];
}

/* A memory module of IBM's own kind, a CDIMM, has the memory buffer on it */
SHARED BOOL hasBuffer(NSDictionary *module)
{
    NSString *kind = textOf(module, @"description");

    return kind && [kind rangeOfString:@"CDIMM"].location != NSNotFound;
}

/* A text the firmware layer has put into the root of the device tree; nil on a machine without it */
SHARED NSString *firmware(NSString *name)
{
    io_registry_entry_t root = IORegistryEntryFromPath(kIOMasterPortDefault, "IODeviceTree:/");
    NSString *text = nil;
    id value;

    if (!root) return nil;
    value = (id)IORegistryEntryCreateCFProperty(root, (CFStringRef)name, NULL, 0);
    IOObjectRelease(root);
    if (value) text = textOf([NSDictionary dictionaryWithObject:[NSDictionary dictionaryWithObject:value forKey:name] forKey:@"properties"], name);
    [value release];
    return text;
}

/* PowerNVSensors asked for one sensor (kind "Sensor", a number) or the indicators of one place ("Indicator", a location code); the answer
 * comes under list and name. nil without one: *silent is set when the service processor did not answer in time or still owes an answer, and
 * nothing more is asked then, for each request would wait again */
SHARED id asked(NSString *kind, id what, NSString *list, NSString *name, BOOL *silent)
{
    io_service_t sensors;
    kern_return_t result;
    id answers = nil, answer = nil;

    if (*silent || !(sensors = IOServiceGetMatchingService(kIOMasterPortDefault, IOServiceMatching("org_106power_PowerNVSensors")))) return nil;
    result = IORegistryEntrySetCFProperty(sensors, (CFStringRef)kind, (CFTypeRef)what);
    if (result == kIOReturnSuccess) {
        answers = [(id)IORegistryEntryCreateCFProperty(sensors, (CFStringRef)list, NULL, 0) autorelease];
        answer = [answers isKindOfClass:[NSDictionary class]] ? [answers objectForKey:name] : nil;
    } else if (result == kIOReturnTimeout || result == kIOReturnBusy) *silent = YES;
    IOObjectRelease(sensors);
    return answer;
}

/* The list of one of Mac OS X's own reporters, which are asked first where a page is Mac OS X's: its entries, taken out of the report's own
 * list, for the dictionary handed to updateDictionary: has one _items array that goes through every call */
SHARED NSArray *entriesOfApple(NSBundle *apple, NSDictionary *request, NSMutableDictionary *report)
{
    SPReporter *reporter = [[[[apple principalClass] alloc] init] autorelease];
    NSMutableArray *items = [report objectForKey:@"_items"];
    NSArray *found = [NSArray arrayWithArray:[[reporter updateDictionary:request] objectForKey:@"_items"]];

    [items removeAllObjects];
    return found;
}
