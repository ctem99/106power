/* The Ethernet ports of this machine: which there are, their addresses, and what the driver says of the cable. */
#import "cluster.h"
#import "ports.h"
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <IOKit/IOKitLib.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <net/if_media.h>
#include <net/if_types.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <SystemConfiguration/SystemConfiguration.h>
#include <sys/sockio.h>

NSArray *portsOf(NSArray *named)
{
    NSMutableArray *ports = [NSMutableArray array];
    CFMutableDictionaryRef match = IOServiceMatching("IOEthernetInterface");
    io_iterator_t all;
    io_object_t one;

    if (IOServiceGetMatchingServices(kIOMasterPortDefault, match, &all)) return ports;
    while ((one = IOIteratorNext(all))) {
        id name = [(id)IORegistryEntryCreateCFProperty(one, CFSTR("BSD Name"), NULL, 0) autorelease];
        if ([name isKindOfClass:[NSString class]] && (!named || [named containsObject:name])) [ports addObject:name];
        IOObjectRelease(one);
    }
    IOObjectRelease(all);
    return [ports sortedArrayUsingSelector:@selector(compare:)];
}

static NSArray *withoutEntry(NSArray *ports)     /* in the network settings, those of every location */
{
    NSMutableArray *bare = [NSMutableArray arrayWithArray:ports];
    SCPreferencesRef settings = SCPreferencesCreate(NULL, CFSTR("powercluster"), NULL);
    NSEnumerator *entries = [[(NSArray *)(settings ? SCNetworkServiceCopyAll(settings) : NULL) autorelease] objectEnumerator];
    id entry;

    while ((entry = [entries nextObject])) {
        SCNetworkInterfaceRef port = SCNetworkServiceGetInterface((SCNetworkServiceRef)entry);
        if (port && SCNetworkInterfaceGetBSDName(port)) [bare removeObject:(NSString *)SCNetworkInterfaceGetBSDName(port)];
    }
    if (settings) CFRelease(settings);
    return bare;
}

static NSArray *switchedOn(void)
{
    return [[NSString stringWithContentsOfFile:@PORTS encoding:NSUTF8StringEncoding error:NULL] componentsSeparatedByString:@"\n"];
}

void switchOff(void)
{
    NSEnumerator *names = [withoutEntry(portsOf(switchedOn() ? switchedOn() : [NSArray array])) objectEnumerator];
    NSString *name;

    while ((name = [names nextObject])) {
        run("/usr/sbin/ip6", "-d", [name UTF8String], NULL);
        run("/sbin/ifconfig", [name UTF8String], "down", NULL);
    }
    unlink(PORTS);
}

void switchOn(NSArray *ports)
{
    NSMutableArray *bare = [NSMutableArray arrayWithArray:withoutEntry(ports)], *on = [NSMutableArray arrayWithArray:switchedOn()];
    struct ifaddrs *all, *a;
    NSEnumerator *names;
    NSString *name;

    if (getifaddrs(&all)) return;
    for (a = all; a; a = a->ifa_next)
        if (a->ifa_addr && (a->ifa_addr->sa_family == AF_INET || a->ifa_addr->sa_family == AF_INET6)) [bare removeObject:[NSString stringWithUTF8String:a->ifa_name]];
    freeifaddrs(all);
    names = [bare objectEnumerator];
    while ((name = [names nextObject])) {
        if (![on containsObject:name]) [on addObject:name];
        run("/sbin/ifconfig", [name UTF8String], "up", NULL);
        run("/usr/sbin/ip6", "-u", [name UTF8String], NULL);
    }
    if ([bare count]) [[on componentsJoinedByString:@"\n"] writeToFile:@PORTS atomically:YES encoding:NSUTF8StringEncoding error:NULL];
}

NSString *textOf(const struct sockaddr *address)
{
    char text[INET6_ADDRSTRLEN];
    struct in6_addr six;

    if (address->sa_family == AF_INET) return [NSString stringWithUTF8String:inet_ntop(AF_INET, &((struct sockaddr_in *)address)->sin_addr, text, sizeof text)];
    if (address->sa_family != AF_INET6) return nil;
    six = ((struct sockaddr_in6 *)address)->sin6_addr;
    if (IN6_IS_ADDR_V4MAPPED(&six)) return [NSString stringWithUTF8String:inet_ntop(AF_INET, &six.s6_addr[12], text, sizeof text)];
    if (IN6_IS_ADDR_LINKLOCAL(&six)) six.s6_addr[2] = six.s6_addr[3] = 0;       /* the kernel keeps the port's number there */
    return [NSString stringWithUTF8String:inet_ntop(AF_INET6, &six, text, sizeof text)];
}

/* The speed of the link as the driver has it, in bits a second; 0 when it does not say. */
static uint64_t speedOf(NSString *name)
{
    CFMutableDictionaryRef match = IOBSDNameMatching(kIOMasterPortDefault, 0, [name UTF8String]);
    io_service_t port = IOServiceGetMatchingService(kIOMasterPortDefault, match);
    id speed;

    if (!port) return 0;
    speed = [(id)IORegistryEntrySearchCFProperty(port, kIOServicePlane, CFSTR("IOLinkSpeed"), NULL, kIORegistryIterateRecursively | kIORegistryIterateParents) autorelease];
    IOObjectRelease(port);
    return [speed isKindOfClass:[NSNumber class]] ? [speed unsignedLongLongValue] : 0;
}

static NSString *cableOf(int media)
{
    switch (IFM_SUBTYPE(media)) {
    case IFM_10_T: case IFM_100_TX: case IFM_100_T4: case IFM_100_T2: case IFM_1000_T: case IFM_1000_CX: case IFM_10G_CX4: case IFM_10G_T: return @"Copper";
    case IFM_10_FL: case IFM_100_FX: case IFM_1000_SX: case IFM_1000_LX: case IFM_10G_SR: case IFM_10G_LR: return @"Fiber Optic";
    }
    return nil;                 /* not named by the driver, or a kind Mac OS X has no number for */
}

NSArray *describePorts(NSArray *ports)
{
    NSMutableArray *list = [NSMutableArray array];
    NSEnumerator *names = [ports objectEnumerator];
    struct ifaddrs *all = NULL, *a;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    NSString *name;

    getifaddrs(&all);
    while ((name = [names nextObject])) {
        NSMutableDictionary *port = [NSMutableDictionary dictionaryWithObject:name forKey:@"Name"];
        NSMutableArray *four = [NSMutableArray array], *six = [NSMutableArray array];
        struct ifmediareq media;
        uint64_t speed = speedOf(name);

        for (a = all; a; a = a->ifa_next) {
            if (!a->ifa_addr || strcmp(a->ifa_name, [name UTF8String])) continue;
            if (a->ifa_addr->sa_family == AF_INET) [four addObject:textOf(a->ifa_addr)];
            if (a->ifa_addr->sa_family == AF_INET6) [six addObject:textOf(a->ifa_addr)];
            if (a->ifa_addr->sa_family == AF_LINK) {
                const struct sockaddr_dl *link = (const struct sockaddr_dl *)a->ifa_addr;
                const unsigned char *b = (const unsigned char *)LLADDR(link);
                if (link->sdl_alen == ETHER_ADDR_LEN)
                    [port setObject:[NSString stringWithFormat:@"%02x:%02x:%02x:%02x:%02x:%02x", b[0], b[1], b[2], b[3], b[4], b[5]] forKey:@"EthernetAddress"];
            }
        }
        [port setObject:four forKey:@"IPv4"];
        [port setObject:six forKey:@"IPv6"];
        memset(&media, 0, sizeof media);
        strlcpy(media.ifm_name, [name UTF8String], sizeof media.ifm_name);
        if (s >= 0 && ioctl(s, SIOCGIFMEDIA, &media) == 0 && (media.ifm_status & IFM_AVALID)) {
            BOOL there = (media.ifm_status & IFM_ACTIVE) != 0;
            [port setObject:[NSNumber numberWithBool:there] forKey:@"Link"];
            if (there && cableOf(media.ifm_active)) [port setObject:cableOf(media.ifm_active) forKey:@"Cable"];
            if (there && speed) [port setObject:[NSNumber numberWithUnsignedLongLong:speed] forKey:@"BitsPerSecond"];
        }
        [list addObject:port];
    }
    if (all) freeifaddrs(all);
    if (s >= 0) close(s);
    return list;
}
