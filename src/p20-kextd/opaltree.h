/* What the pages of System Profiler for an IBM machine share: the device tree the firmware layer hands over, in Foundation's objects, and
 * PowerNVSensors (src/p17-kexts/), which reads sensors and service indicators. The node /powernv,opal has OPAL's own nodes as skiboot made
 * them: vpd, ibm,firmware-versions, firmware, leds, sensors, nx, hwrng. Their names, compatible and device_type have "opal," before them
 * there, so that no driver takes one for its own; here the names are OPAL's again.
 * Programs that are not this system's read these pages through system_profiler. The pages and their keys are the project's own; what Mac OS X
 * says itself stays as it is. */
#import <Foundation/Foundation.h>
#include <IOKit/IOKitLib.h>
#include <sys/types.h>
#include <sys/sysctl.h>
#include <unistd.h>

#define SHARED	static __attribute__((unused))

@interface SPReporter : NSObject        /* SPSupport.framework's */
{
    NSBundle *_bundle;
}
- (id)updateDictionary:(NSDictionary *)request;
@end

/* OPAL's name for a node of that name */
SHARED NSString *opalName(const char *name)
{
    return [NSString stringWithUTF8String:strncmp(name, "opal,", 5) ? name : name + 5];
}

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
    return [NSDictionary dictionaryWithObjectsAndKeys:opalName(name), @"name", [NSString stringWithUTF8String:unit], @"unit",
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
            if (!name || (!IORegistryEntryGetNameInPlane(child, kIODeviceTreePlane, called) && [opalName(called) isEqualToString:name]))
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

/* May this page wait for a service processor? Only when it was asked for by its name, on system_profiler's command line, or is being shown in
 * System Profiler: a program that asks for every page is not to be held up by one of them */
SHARED BOOL mayWait(NSString *page)
{
    return [[[NSProcessInfo processInfo] arguments] containsObject:page] || [[[NSBundle mainBundle] bundleIdentifier] isEqualToString:@"com.apple.SystemProfiler"];
}

/* PowerNVSensors asked for one sensor (kind "Sensor", a number) or the indicators of one place ("Indicator", a location code); the answer
 * comes under list and name, nil without one. An answer that is still to come is asked for again as long as *wait is YES, five seconds at
 * most; after that *wait is NO, and nothing more is waited for */
SHARED id asked(NSString *kind, id what, NSString *list, NSString *name, BOOL *wait)
{
    io_service_t sensors = IOServiceGetMatchingService(kIOMasterPortDefault, IOServiceMatching("org_106power_PowerNVSensors"));
    kern_return_t result;
    id answers, answer = nil;
    int looks = 250;

    if (!sensors) return nil;
    while ((result = IORegistryEntrySetCFProperty(sensors, (CFStringRef)kind, (CFTypeRef)what)) == kIOReturnNotReady || result == kIOReturnBusy) {
        if (*wait && !looks--) *wait = NO;
        if (!*wait) break;
        usleep(20000);
    }
    if (result == kIOReturnSuccess) {
        answers = [(id)IORegistryEntryCreateCFProperty(sensors, (CFStringRef)list, NULL, 0) autorelease];
        answer = [answers isKindOfClass:[NSDictionary class]] ? [answers objectForKey:name] : nil;
    }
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
