/* The part Cluster of System Profiler for Mac OS X 10.5.8, below Hardware: an overview of the cluster this machine is in and an entry for each of its
 * nodes. The figures come from the service powerclusterd (src/p39-cluster), which has asked each node for its own; this program only lays them out.
 * Without settings of a cluster the report's list is empty, and System Profiler shows the sentence no_info_found of the bundle, as it does for SAS or
 * Serial-ATA on a machine without them. After an exception, raised when the service does not answer, it shows reporter_error. src/p36-leopard/levels.sh
 * makes the bundle, with the names and places of the lines. */
#import <Foundation/Foundation.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <stdio.h>
#include <unistd.h>

@interface SPReporter : NSObject        /* SPSupport.framework's */
{
    NSBundle *_bundle;
}
- (id)updateDictionary:(NSDictionary *)request;
- (id)localizedStringForKey:(NSString *)key;
@end

@interface SPClusterReporter : SPReporter
@end

static NSDictionary *askService(void)   /* nil when it does not answer */
{
    struct sockaddr_un place = { .sun_family = AF_UNIX, .sun_path = "/var/run/org.106power.cluster" };
    struct timeval patience = { 10, 0 };
    NSMutableData *answer = [NSMutableData data];
    char part[4096];
    ssize_t got;
    int s = socket(AF_UNIX, SOCK_STREAM, 0), on = 1;

    if (s < 0) return nil;
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof patience);
    if (connect(s, (struct sockaddr *)&place, sizeof place) == 0 && write(s, "nodes\n", 6) == 6)
        while ((got = read(s, part, sizeof part)) > 0) [answer appendBytes:part length:got];
    close(s);
    return [answer length] ? [NSPropertyListSerialization propertyListFromData:answer mutabilityOption:NSPropertyListImmutable format:NULL errorDescription:NULL] : nil;
}

static void put(NSMutableDictionary *item, NSString *line, id value) { if (value) [item setObject:value forKey:line]; }

static NSString *number(int n) { return [NSString stringWithFormat:@"%d", n]; }

static NSString *memory(uint64_t bytes)         /* as the Hardware list writes it */
{
    if (bytes % (1 << 30) == 0) return [NSString stringWithFormat:@"%llu GB", bytes >> 30];
    return bytes < (1 << 30) ? [NSString stringWithFormat:@"%llu MB", bytes >> 20] : [NSString stringWithFormat:@"%.2f GB", bytes / 1073741824.0];
}

static NSString *cache(uint64_t bytes) { return bytes % (1 << 20) ? [NSString stringWithFormat:@"%llu KB", bytes >> 10] : [NSString stringWithFormat:@"%llu MB", bytes >> 20]; }

static NSString *frequency(uint64_t hertz)      /* cut after two decimals, not rounded, as the Hardware list has it */
{
    unsigned hundredths = hertz / 10000000;

    if (hertz < 1000000000) return [NSString stringWithFormat:@"%u MHz", (unsigned)(hertz / 1000000)];
    if (hundredths % 100 == 0) return [NSString stringWithFormat:@"%u GHz", hundredths / 100];
    return [NSString stringWithFormat:hundredths % 10 ? @"%u.%02u GHz" : @"%u.%u GHz", hundredths / 100, hundredths % 10 ? hundredths % 100 : hundredths / 10 % 10];
}

static NSString *speed(uint64_t bits)           /* as the Fibre Channel page writes it */
{
    if (bits >= 1000000000) return [NSString stringWithFormat:@"%g Gigabit", bits / 1e9];
    return [NSString stringWithFormat:@"%g Megabit", bits / 1e6];
}

static NSDictionary *overview(NSDictionary *cluster, NSArray *nodes)
{
    NSMutableDictionary *item = [NSMutableDictionary dictionaryWithObject:@"cluster_overview" forKey:@"_name"];
    NSEnumerator *all = [nodes objectEnumerator];
    int up = 0, cpus = 0, cores = 0, threads = 0;
    uint64_t bytes = 0;
    NSMutableArray *here = [NSMutableArray array];
    NSDictionary *n;

    while ((n = [all nextObject])) if ([[n objectForKey:@"Up"] boolValue]) [here addObject:[n objectForKey:@"UUID"]];
    all = [nodes objectEnumerator];
    while ((n = [all nextObject])) {
        NSDictionary *hardware = [n objectForKey:@"Hardware"];
        if (![here containsObject:[n objectForKey:@"UUID"]]) continue;
        up++;
        if ([here containsObject:[n objectForKey:@"HostUUID"]]) continue;       /* its processors and memory are its host's, which is counted */
        cpus += [[hardware objectForKey:@"CPUs"] intValue];
        cores += [[hardware objectForKey:@"Cores"] intValue];
        threads += [[hardware objectForKey:@"Threads"] intValue];
        bytes += [[hardware objectForKey:@"MemoryBytes"] unsignedLongLongValue];
    }
    put(item, @"cluster_name", [cluster objectForKey:@"ClusterName"]);
    put(item, @"cluster_uuid", [cluster objectForKey:@"ClusterUUID"]);
    put(item, @"cluster_nodes", number([nodes count]));
    put(item, @"cluster_nodes_up", number(up));
    put(item, @"cluster_cpus", number(cpus));
    put(item, @"cluster_cores", number(cores));
    put(item, @"cluster_threads", number(threads));
    put(item, @"cluster_memory", memory(bytes));
    return item;
}

/* The lines of the Hardware list. A node with Mac OS X hands over its own; those of another system are made from its figures. */
static NSDictionary *hardwareList(NSDictionary *figures)
{
    static NSString *const lines[][2] = {
        { @"machine_name", @"ModelName" }, { @"machine_model", @"ModelIdentifier" }, { @"cpu_type", @"ProcessorName" }, { @"number_cpus", @"CPUs" },
        { @"number_chips", @"Chips" }, { @"number_cores", @"Cores" }, { @"number_threads", @"Threads" }, { @"serial_number", @"SerialNumber" },
        { @"platform_UUID", @"HardwareUUID" },
    };
    NSMutableDictionary *list = [NSMutableDictionary dictionary];
    NSNumber *n;
    int i;

    if ([[figures objectForKey:@"MacOSX"] count]) return [figures objectForKey:@"MacOSX"];
    for (i = 0; i < 9; i++) if ([figures objectForKey:lines[i][1]]) put(list, lines[i][0], [[figures objectForKey:lines[i][1]] description]);
    if ([[figures objectForKey:@"Cores"] intValue]) put(list, @"threads_core", number([[figures objectForKey:@"Threads"] intValue] / [[figures objectForKey:@"Cores"] intValue]));
    if ((n = [figures objectForKey:@"ProcessorHertz"])) put(list, @"current_processor_speed", frequency([n unsignedLongLongValue]));
    if ((n = [figures objectForKey:@"L2BytesPerCore"])) put(list, @"l2_cache_core", cache([n unsignedLongLongValue]));
    if ((n = [figures objectForKey:@"L3BytesPerCore"])) put(list, @"l3_cache_core", cache([n unsignedLongLongValue]));
    if ((n = [figures objectForKey:@"MemoryBytes"])) put(list, @"physical_memory", memory([n unsignedLongLongValue]));
    return list;
}

/* The kinds of programs a node runs, in Mac OS X's names where it has them. */
static NSString *programs(NSDictionary *kinds)
{
    static NSString *const names[][2] = {
        { @"ppc", @"PowerPC" }, { @"ppc64", @"PowerPC 64-bit" }, { @"ppc64le", @"PowerPC 64-bit Little Endian" }, { @"i386", @"Intel" },
        { @"x86_64", @"Intel 64-bit" }, { @"arm64", @"Apple Silicon" },
    };
    NSMutableArray *list = [NSMutableArray array];
    NSString *how;
    int i;

    for (i = 0; i < 6; i++)
        if ((how = [kinds objectForKey:names[i][0]])) [list addObject:[how isEqual:@"native"] ? names[i][1] : [NSString stringWithFormat:@"%@ (%@)", names[i][1], how]];
    return [list count] ? [list componentsJoinedByString:@", "] : nil;
}

/* The lines of one Ethernet port of a node. What only holds while the node answers is left out of one that is down. */
static NSDictionary *interface(NSDictionary *port, BOOL up)
{
    NSMutableDictionary *item = [NSMutableDictionary dictionary];
    NSArray *four = [port objectForKey:@"IPv4"], *six = [port objectForKey:@"IPv6"];
    NSNumber *rtt = [port objectForKey:@"SmoothedRTT"], *link = [port objectForKey:@"Link"], *bits = [port objectForKey:@"BitsPerSecond"];

    put(item, @"interface", [port objectForKey:@"Name"]);
    put(item, @"ethernet_address", [port objectForKey:@"EthernetAddress"]);
    if ([four count]) put(item, @"ip_address", [four componentsJoinedByString:@", "]);
    if ([six count]) put(item, @"ipv6_addresses", [six componentsJoinedByString:@", "]);
    put(item, @"link_cable", [port objectForKey:@"Cable"]);
    if (bits) put(item, @"link_speed", speed([bits unsignedLongLongValue]));
    if (up && link) put(item, @"link_status", [link boolValue] ? @"Link Established" : @"No Link Established");
    if (up && rtt) put(item, @"link_rtt", [NSString stringWithFormat:@"%.3f ms", [rtt intValue] / 1000.0]);
    return item;
}

static NSDictionary *node(NSDictionary *n, NSMutableDictionary *lines)
{
    NSDictionary *hardware = hardwareList([n objectForKey:@"Hardware"]), *port;
    NSMutableDictionary *item = [NSMutableDictionary dictionaryWithDictionary:hardware];
    NSEnumerator *ports = [[n objectForKey:@"Interfaces"] objectEnumerator];
    BOOL up = [[n objectForKey:@"Up"] boolValue];
    int seconds = [[n objectForKey:@"SecondsSinceBoot"] intValue];

    put(item, @"_name", [n objectForKey:@"NodeName"]);
    put(item, @"node_state", up ? @"Up" : @"Down");
    put(item, @"node_local", [[n objectForKey:@"Local"] boolValue] ? @"Yes" : @"No");
    put(item, @"node_uuid", [n objectForKey:@"UUID"]);
    if (!up) put(item, @"node_contact", [n objectForKey:@"LastContact"]);
    put(item, @"node_host", [n objectForKey:@"HostName"]);
    put(item, @"node_partition", [n objectForKey:@"Partition"]);
    put(item, @"os_version", [n objectForKey:@"SystemVersion"]);
    put(item, @"kernel_version", [n objectForKey:@"KernelVersion"]);
    put(item, @"node_programs", programs([n objectForKey:@"Programs"]));
    if (up && seconds) put(item, @"uptime", [NSString stringWithFormat:@"up %d:%d:%d:%d", seconds / 86400, seconds / 3600 % 24, seconds / 60 % 60, seconds % 60]);
    put(item, @"_cpus", [hardware objectForKey:@"number_cpus"]);         /* the columns of the table */
    put(item, @"_cores", [hardware objectForKey:@"number_cores"]);
    put(item, @"_threads", [hardware objectForKey:@"number_threads"]);
    put(item, @"_memory", [hardware objectForKey:@"physical_memory"]);
    while ((port = [ports nextObject])) {
        NSString *name = [@"Interface " stringByAppendingString:[port objectForKey:@"Name"]];
        put(item, name, interface(port, up));
        [lines setObject:[NSDictionary dictionaryWithObject:@"200" forKey:@"_order"] forKey:name];
    }
    return item;
}

@implementation SPClusterReporter

/* System Profiler asks this for every text it shows. "up <days>:<hours>:<minutes>:<seconds>" is read as the part Software reads it. */
- (id)localizedStringForKey:(NSString *)key
{
    NSMutableString *text = [NSMutableString string];
    int days, hours, minutes, seconds;

    if (sscanf([key UTF8String], "up %d:%d:%d:%d", &days, &hours, &minutes, &seconds) != 4) return [super localizedStringForKey:key];
    if (days > 1) [text appendFormat:[super localizedStringForKey:@"uptime_days_format"], days];
    else if (days == 1) [text appendString:[super localizedStringForKey:@"uptime_one_day_format"]];
    if (days == 1) [text appendString:@" "];
    if (hours > 0) [text appendFormat:[super localizedStringForKey:@"uptime_hours_and_minutes_format"], hours, minutes];
    else if (minutes > 1) [text appendFormat:[super localizedStringForKey:@"uptime_minutes_format"], minutes];
    else if (minutes == 1) [text appendString:[super localizedStringForKey:@"uptime_one_minute_format"]];
    else [text appendFormat:[super localizedStringForKey:@"uptime_seconds_format"], seconds];
    return text;
}

- (id)updateDictionary:(NSDictionary *)request
{
    NSMutableDictionary *report = [super updateDictionary:request];
    NSMutableArray *items = [report objectForKey:@"_items"];
    NSDictionary *settings = [NSDictionary dictionaryWithContentsOfFile:@"/Library/Preferences/org.106power.cluster.plist"], *cluster, *n;
    NSMutableDictionary *lines;
    NSArray *nodes;
    NSEnumerator *all;

    [items removeAllObjects];
    if (![settings objectForKey:@"ClusterName"]) return report;
    cluster = askService();
    if (![(nodes = [cluster objectForKey:@"Nodes"]) count])
        [NSException raise:NSGenericException format:@"%@", [cluster objectForKey:@"Problem"] ? [cluster objectForKey:@"Problem"] : @"the service powerclusterd does not answer"];
    lines = [NSMutableDictionary dictionaryWithDictionary:[report objectForKey:@"_properties"]];
    [items addObject:overview(cluster, nodes)];
    all = [nodes objectEnumerator];
    while ((n = [all nextObject])) [items addObject:node(n, lines)];
    [report setObject:lines forKey:@"_properties"];
    return report;
}

@end
