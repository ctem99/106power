/* powerclusterd on Mac OS X: what this machine is, its settings and its Ethernet ports, around the core that is the same on every system (node.c).
 * launchd starts it where the settings name a cluster (cluster.h). It makes the machine known on its links, finds the other nodes, asks each every few
 * seconds for its figures, and keeps the last answer of each, over restarts too, until the node is taken out. `powercluster` and System Profiler ask it
 * over a socket of this machine. */
#import "cluster.h"
#import "ports.h"
#include "bonjour.h"
#include "node.h"
#include <errno.h>
#include <fcntl.h>
#include <mach/machine.h>
#include <net/if.h>
#include <signal.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <SystemConfiguration/SystemConfiguration.h>
#include <syslog.h>
#include <uuid/uuid.h>

#define EVERY 5                 /* seconds from look to look at the settings and the ports */

static NSArray *named;          /* the ports of the settings; nil: all */
static NSDictionary *settings, *constant;       /* what does not change while the system runs */

/* ------------------------------------------------------------ what this machine is */

static NSNumber *kernelNumber(const char *name)         /* nil when the kernel has it not or it is 0 */
{
    uint64_t wide = 0;
    uint32_t narrow = 0;
    size_t size = sizeof wide;

    if (sysctlbyname(name, NULL, &size, NULL, 0)) return nil;
    if (size == sizeof narrow ? sysctlbyname(name, &narrow, &size, NULL, 0) : sysctlbyname(name, &wide, &size, NULL, 0)) return nil;
    if (size == sizeof narrow) wide = narrow;
    return wide ? [NSNumber numberWithUnsignedLongLong:wide] : nil;
}

static void put(NSMutableDictionary *list, NSString *k, id value) { if (value) [list setObject:value forKey:k]; }

/* What this machine can run, all by the kernel's own answers. The kinds of programs: those of its processor type and byte order; those it says it takes
 * beside them, hw.optional.<kind>; and those for which it has a translator, kern.exec.archhandler.<kind>, the path of one that is there. The features:
 * those hw.optional names, which are the ones it lets programs use. A kernel whose threads can have either byte order has hw.optional.byteorders. */
static NSDictionary *whatRuns(NSString *processor)
{
    static const struct { NSString *name; const char *asked; } features[] = {
        { @"vmx", "hw.optional.altivec" }, { @"vsx", "hw.optional.vsx" }, { @"dfp", "hw.optional.dfp" }, { @"htm", "hw.optional.htm" }, { @"crypto", "hw.optional.crypto" },
        { @"842", "hw.optional.842" }, { @"rng", "hw.optional.rng" }, { @"mma", "hw.optional.mma" },
    };
    static NSString *const kinds[] = { @"ppc", @"ppc64", @"ppc64le", @"i386", @"x86_64", @"arm64" };
    NSMutableDictionary *whole = [NSMutableDictionary dictionary], *chip = [NSMutableDictionary dictionary], *programs = [NSMutableDictionary dictionary];
    NSMutableArray *has = [NSMutableArray array], *orders = [NSMutableArray array];
    NSRange version = [processor rangeOfString:@" ("];
    NSString *own = [kernelNumber("hw.byteorder") intValue] == 4321 ? @"big" : @"little", *generation = version.length ? [processor substringToIndex:version.location] : processor;
    NSNumber *threads = kernelNumber("hw.logicalcpu"), *cores = kernelNumber("hw.physicalcpu"), *most = kernelNumber("hw.logicalcpu_max"), *all = kernelNumber("hw.physicalcpu_max");
    BOOL power = [kernelNumber("hw.cputype") intValue] == CPU_TYPE_POWERPC, both = kernelNumber("hw.optional.byteorders") != nil, big = [own isEqual:@"big"];
    unsigned i;

    if ([generation hasPrefix:@"G"]) generation = [@"PowerPC " stringByAppendingString:generation];     /* the Hardware list leaves that word out */
    put(chip, @"Generation", generation);
    if (version.length && [processor hasSuffix:@")"])
        put(chip, @"Version", [processor substringWithRange:NSMakeRange(NSMaxRange(version), [processor length] - NSMaxRange(version) - 1)]);
    if (cores) put(chip, @"ThreadsPerCore", [NSNumber numberWithInt:[threads intValue] / [cores intValue]]);
    if (all) put(chip, @"MostThreadsPerCore", [NSNumber numberWithInt:[most intValue] / [all intValue]]);
    for (i = 0; i < sizeof features / sizeof *features; i++) if (kernelNumber(features[i].asked)) [has addObject:features[i].name];
    put(chip, @"Features", has);
    put(whole, @"Processor", chip);

    [orders addObject:own];
    if (both) [orders addObject:big ? @"little" : @"big"];
    put(whole, @"ByteOrder", own);
    put(whole, @"ByteOrders", orders);
    put(whole, @"PageBytes", kernelNumber("hw.pagesize"));

    if (power && big) put(programs, @"ppc", @"native");
    if (power && kernelNumber("hw.cpu64bit_capable")) put(programs, big ? @"ppc64" : @"ppc64le", @"native");
    for (i = 0; i < sizeof kinds / sizeof *kinds; i++) {
        char path[1024] = "";
        size_t size = sizeof path - 1;
        if (kernelNumber([[@"hw.optional." stringByAppendingString:kinds[i]] UTF8String])) put(programs, kinds[i], @"native");
        if (![programs objectForKey:kinds[i]] && !sysctlbyname([[@"kern.exec.archhandler." stringByAppendingString:kinds[i]] UTF8String], path, &size, NULL, 0) && path[0] && !access(path, X_OK))
            put(programs, kinds[i], @"translated");
    }
    put(whole, @"Programs", programs);
    return whole;
}

/* The first entry of a list of System Profiler: its texts, and its numbers as texts. */
static NSDictionary *listOf(NSArray *report, NSString *type)
{
    NSMutableDictionary *texts = [NSMutableDictionary dictionary];
    NSEnumerator *parts = [report objectEnumerator], *keys;
    NSDictionary *part, *found = nil;
    NSString *k;

    while ((part = [parts nextObject]))
        if ([[part objectForKey:@"_dataType"] isEqual:type] && [[part objectForKey:@"_items"] count]) found = [[part objectForKey:@"_items"] objectAtIndex:0];
    keys = [found keyEnumerator];
    while ((k = [keys nextObject]))
        if (![k hasPrefix:@"_"] && ([[found objectForKey:k] isKindOfClass:[NSString class]] || [[found objectForKey:k] isKindOfClass:[NSNumber class]]))
            [texts setObject:[[found objectForKey:k] description] forKey:k];
    return texts;
}

/* The Hardware list as its page has it, under the names a node's list has. In the report Mac OS X's own entries stand beside those of the page
 * (src/p20-kextd/SPHardwareReporter.m): number_cpus is the cores there, machine_name and machine_model are the Power Mac the machine is taken for. */
static NSDictionary *asShown(NSDictionary *list)
{
    static NSString *const names[][2] = {
        { @"system_name", @"machine_name" }, { @"system_model", @"machine_model" }, { @"packages", @"number_cpus" }, { @"number_processors", @"number_cores" },
    };
    static NSString *const hidden[] = { @"bus_speed", @"l2_cache_size", @"l3_cache_size" };
    NSMutableDictionary *shown = [NSMutableDictionary dictionaryWithDictionary:list];
    unsigned i;

    if (![list objectForKey:@"packages"]) {             /* a Mac without the project's list */
        if ([list objectForKey:@"number_cpus"]) [shown setObject:[list objectForKey:@"number_cpus"] forKey:@"number_cores"];
        if (kernelNumber("hw.packages")) [shown setObject:[kernelNumber("hw.packages") description] forKey:@"number_cpus"];
        return shown;
    }
    for (i = 0; i < sizeof names / sizeof *names; i++)
        if ([list objectForKey:names[i][0]]) {
            [shown setObject:[list objectForKey:names[i][0]] forKey:names[i][1]];
            [shown removeObjectForKey:names[i][0]];
        }
    for (i = 0; i < sizeof hidden / sizeof *hidden; i++) [shown removeObjectForKey:hidden[i]];
    if ([[list objectForKey:@"cpu_type"] hasPrefix:@"PowerPC POWER"]) [shown setObject:[[list objectForKey:@"cpu_type"] substringFromIndex:8] forKey:@"cpu_type"];
    return shown;
}

/* The Hardware list and the versions as System Profiler has them on this machine: its own program is run once, at the start. So a node looks the same on
 * every machine. The numbers beside them are the kernel's. */
static void lookAtThis(void)
{
    static const struct { NSString *key; const char *name; } numbers[] = {
        { @"CPUs", "hw.packages" }, { @"Chips", "hw.chips" }, { @"Cores", "hw.physicalcpu_max" }, { @"Threads", "hw.logicalcpu_max" },
        { @"ProcessorHertz", "hw.cpufrequency_max" }, { @"L2BytesPerCore", "hw.l2cachesize" }, { @"L3BytesPerCore", "hw.l3cachesize" }, { @"MemoryBytes", "hw.memsize" },
    };
    FILE *profiler = popen("/usr/sbin/system_profiler -xml SPHardwareDataType SPSoftwareDataType 2> /dev/null", "r");
    NSData *text = profiler ? [[[[NSFileHandle alloc] initWithFileDescriptor:fileno(profiler)] autorelease] readDataToEndOfFile] : nil;
    NSArray *report = text ? [NSPropertyListSerialization propertyListFromData:text mutabilityOption:NSPropertyListImmutable format:NULL errorDescription:NULL] : nil;
    NSDictionary *list = asShown(listOf(report, @"SPHardwareDataType")), *software = listOf(report, @"SPSoftwareDataType");
    NSBundle *names = [NSBundle bundleWithPath:@"/Library/SystemProfiler/SPHardwareReporter.spreporter"];
    NSMutableDictionary *hardware = [NSMutableDictionary dictionary], *whole = [NSMutableDictionary dictionary];
    NSString *model = [list objectForKey:@"machine_name"];
    unsigned i;

    if (profiler) pclose(profiler);
    if (![list count]) syslog(LOG_ERR, "system_profiler gives no Hardware list");
    put(hardware, @"MacOSX", list);
    put(hardware, @"ModelName", names && model ? [names localizedStringForKey:model value:model table:nil] : model);
    put(hardware, @"ModelIdentifier", [list objectForKey:@"machine_model"]);
    put(hardware, @"ProcessorName", [list objectForKey:@"cpu_type"]);
    put(hardware, @"SerialNumber", [list objectForKey:@"serial_number"]);
    put(hardware, @"HardwareUUID", [list objectForKey:@"platform_UUID"]);
    for (i = 0; i < sizeof numbers / sizeof *numbers; i++) put(hardware, numbers[i].key, kernelNumber(numbers[i].name));
    put(whole, @"Hardware", hardware);
    put(whole, @"Kind", @"macosx");
    [whole addEntriesFromDictionary:whatRuns([list objectForKey:@"cpu_type"])];
    put(whole, @"Architecture", kernelNumber("hw.cpu64bit_capable") || kernelNumber("hw.optional.64bitops") ? @"ppc64" : @"ppc");
    put(whole, @"SystemVersion", [software objectForKey:@"os_version"]);
    put(whole, @"KernelVersion", [software objectForKey:@"kernel_version"]);
    put(whole, @"HostName", [settings objectForKey:@"HostName"]);
    put(whole, @"HostUUID", [settings objectForKey:@"HostUUID"]);
    put(whole, @"Partition", [settings objectForKey:@"Partition"]);
    constant = [whole retain];
}

value *systemFigures(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSMutableDictionary *figures = [NSMutableDictionary dictionaryWithDictionary:constant];
    NSString *name = [(NSString *)SCDynamicStoreCopyLocalHostName(NULL) autorelease];
    struct timeval boot = { 0, 0 };
    size_t size = sizeof boot;
    char host[256] = "";
    NSData *text;
    value *list;

    gethostname(host, sizeof host - 1);
    put(figures, @"NodeName", [name length] ? name : [NSString stringWithUTF8String:host]);
    put(figures, @"Interfaces", describePorts(portsOf(named)));
    if (sysctlbyname("kern.boottime", &boot, &size, NULL, 0) == 0 && boot.tv_sec) put(figures, @"SecondsSinceBoot", [NSNumber numberWithInt:(int)(time(NULL) - boot.tv_sec)]);
    text = [NSPropertyListSerialization dataFromPropertyList:figures format:NSPropertyListXMLFormat_v1_0 errorDescription:NULL];
    list = readList([text bytes], [text length]);
    [pool release];
    return list ? list : newDict();
}

/* ------------------------------------------------------------ settings */

static NSString *freshUUID(void)
{
    uuid_t fresh;
    char text[37];

    uuid_generate_random(fresh);
    uuid_unparse_upper(fresh, text);
    return [NSString stringWithUTF8String:text];
}

static BOOL not(NSString *why)
{
    syslog(LOG_ERR, "%s", [why UTF8String]);
    haveProblem([why UTF8String]);
    return NO;
}

static BOOL settled(void)               /* NO when settings and key make no node of this machine */
{
    NSString *name;
    NSDictionary *words;
    struct stat about;

    settings = [[NSDictionary alloc] initWithContentsOfFile:@SETTINGS];
    name = [settings objectForKey:@"ClusterName"];
    if (![name isKindOfClass:[NSString class]] || ![name length]) return NO;
    if (stat(KEY, &about)) return not([NSString stringWithFormat:@"the key %s: %s", KEY, strerror(errno)]);
    if (about.st_uid || (about.st_mode & 077)) return not(@"the key " KEY " can be read by others than root and is not taken");
    words = wordsOfKey([NSString stringWithContentsOfFile:@KEY encoding:NSUTF8StringEncoding error:NULL]);
    if (![[words objectForKey:@"cluster"] isEqual:name]) return not([NSString stringWithFormat:@"%s is no key of the cluster %@", KEY, name]);
    named = [[settings objectForKey:@"Interfaces"] retain];
    if (![named isKindOfClass:[NSArray class]] || ![named count]) named = nil;
    startNode([name UTF8String], [[words objectForKey:@"uuid"] UTF8String], [[words objectForKey:@"key"] UTF8String], MEMORY, [freshUUID() UTF8String]);
    return YES;
}

static NSString *stateOfFiles(void)     /* nil without settings */
{
    struct stat a, b;

    if (stat(SETTINGS, &a)) return nil;
    if (stat(KEY, &b)) memset(&b, 0, sizeof b);
    return [NSString stringWithFormat:@"%ld %lld %ld %lld %o", (long)a.st_mtime, (long long)a.st_ino, (long)b.st_mtime, (long long)b.st_ino, b.st_mode];
}

/* ------------------------------------------------------------ start, watch, end */

static int ending[2];
static void end(int signal) { write(ending[1], "", 1); }

static BOOL show(unsigned short port)
{
    NSEnumerator *all = [named objectEnumerator];
    unsigned links[64];
    int count = 0;
    char uuid[37];
    NSString *name;

    while (count < 64 && (name = [all nextObject])) if ((links[count] = if_nametoindex([name UTF8String]))) count++;
    if (named && !count) return NO;
    ownUUID(uuid);
    return showNode(uuid, [[settings objectForKey:@"ClusterName"] UTF8String], port, links, count);
}

static BOOL cameOverOurs(int s)         /* over one of the ports the settings name */
{
    struct sockaddr_storage at;
    socklen_t size = sizeof at;
    NSEnumerator *all = [describePorts(portsOf(named)) objectEnumerator];
    NSDictionary *port;
    NSString *address;

    if (!named) return YES;
    if (getsockname(s, (struct sockaddr *)&at, &size) || !(address = textOf((struct sockaddr *)&at))) return NO;
    while ((port = [all nextObject]))
        if ([[port objectForKey:@"IPv4"] containsObject:address] || [[port objectForKey:@"IPv6"] containsObject:address]) return YES;
    return NO;
}

@interface Nothing : NSObject @end
@implementation Nothing
+ (void)nothing:(id)unused { }
@end

int main(void)
{
    NSAutoreleasePool *whole = [[NSAutoreleasePool alloc] init];
    NSString *files = [stateOfFiles() retain];
    NSArray *ports = nil;
    double looked = 0, switched = 0;
    unsigned short port = 0;
    int here, there = -1;
    BOOL node;

    if (!files) return 0;               /* launchd starts it again when the settings are there */
    openlog("powerclusterd", LOG_PID, LOG_DAEMON);
    umask(077);
    pipe(ending);
    signal(SIGTERM, end);
    signal(SIGPIPE, SIG_IGN);
    [NSThread detachNewThreadSelector:@selector(nothing:) toTarget:[Nothing class] withObject:nil];     /* the core's threads are POSIX's: Foundation must lock */
    if ((node = settled())) {
        char uuid[37];
        lookAtThis();
        if ((there = listenForNodes(&port)) < 0) { syslog(LOG_ERR, "no port to listen on: %m"); return 1; }
        ownUUID(uuid);
        syslog(LOG_NOTICE, "this machine is the node %s of the cluster %s", uuid, [[settings objectForKey:@"ClusterName"] UTF8String]);
    }
    else switchOff();
    if ((here = listenHere(SOCKET)) < 0) { syslog(LOG_ERR, "%s: %m", SOCKET); return 1; }

    for (;;) {
        NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
        struct timeval step = { 1, 0 };
        int s, most;
        fd_set set;

        if (seconds() - looked >= EVERY) {
            looked = seconds();
            if (![files isEqual:stateOfFiles()]) break;                 /* launchd starts it afresh with the new ones */
            if (wasCopied()) {
                syslog(LOG_NOTICE, "another machine has this node's UUID, as after a disk was copied: this one gets a UUID of its own");
                hideNode();
                renameNode([freshUUID() UTF8String]);
            }
            if (node && (![ports isEqual:portsOf(named)] || seconds() - switched >= 60)) {
                [ports release];
                ports = [portsOf(named) retain];
                switchOn(ports);
                switched = seconds();
            }
            if (node && !isLeaving() && !isShown()) show(port);
        }
        FD_ZERO(&set);
        FD_SET(here, &set);
        FD_SET(ending[0], &set);
        if (there >= 0) FD_SET(there, &set);
        most = MAX(MAX(here, there), MAX(ending[0], watchBonjour(&set)));
        if (select(most + 1, &set, NULL, NULL, &step) > 0) {
            if (FD_ISSET(ending[0], &set)) break;
            if (FD_ISSET(here, &set) && (s = accept(here, NULL, NULL)) >= 0) {
                uid_t user = -1;
                gid_t group;
                answerHere(s, getpeereid(s, &user, &group) == 0 && user == 0);
            }
            if (there >= 0 && FD_ISSET(there, &set) && (s = accept(there, NULL, NULL)) >= 0) {
                if (cameOverOurs(s)) answerNode(s);
                else close(s);
            }
            heedBonjour(&set);
        }
        [pool release];
    }
    hideNode();
    if (!stateOfFiles()) {
        sleep(2);                                       /* Bonjour says goodbye on the links before they are switched off */
        switchOff();
    }
    else if (node) saveNodes();                         /* with the times of the last contacts */
    unlink(SOCKET);
    [whole release];
    _exit(0);
}
