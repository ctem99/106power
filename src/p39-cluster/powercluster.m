/* powercluster: joins this machine to a cluster, takes it out, and lists the nodes. The service powerclusterd does the rest; launchd starts it when the
 * settings this program writes are there. */
#import "cluster.h"
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <uuid/uuid.h>

static const char usage[] =
    "usage: powercluster create <name> [-i <interface>[,<interface> ...]]\n"
    "       powercluster join <key file> | <user>@<node> [-i <interface>[,<interface> ...]]\n"
    "       powercluster key\n"
    "       powercluster nodes\n"
    "       powercluster forget <node>\n"
    "       powercluster leave\n"
    "\n"
    "create  makes a cluster with this machine as its first node, and the cluster's key\n"
    "join    makes this machine a node of a cluster: with a copy of the key, or with the\n"
    "        key fetched by ssh from a node on which <user> may use sudo\n"
    "key     prints the key, for a file to be carried to another machine\n"
    "nodes   lists the nodes: their state, and what each can run (* through translation)\n"
    "forget  takes a node that is down out of the cluster, by its name or its UUID\n"
    "leave   takes this machine out of its cluster\n"
    "\n"
    "-i      the Ethernet ports the cluster is on, such as en1,en2; without it, all\n"
    "All but nodes require root: sudo powercluster ...\n";

static BOOL there(const char *file) { struct stat about; return lstat(file, &about) == 0; }

static void fail(NSString *form, ...)
{
    va_list all;

    if (!geteuid() && !there(SETTINGS)) switchOff();    /* ports that were switched on to reach a node */

    va_start(all, form);
    fprintf(stderr, "powercluster: %s\n", [[[[NSString alloc] initWithFormat:form arguments:all] autorelease] UTF8String]);
    exit(1);
}

/* A key file is never there with others' right to read it, and never there in part. */
static void writeKey(NSString *text)
{
    const char *fresh = KEY ".new";
    NSData *bytes = [text dataUsingEncoding:NSUTF8StringEncoding];
    int f;

    unlink(fresh);
    if ((f = open(fresh, O_WRONLY | O_CREAT | O_EXCL, 0600)) < 0 || write(f, [bytes bytes], [bytes length]) != (ssize_t)[bytes length] || fsync(f) || close(f) || rename(fresh, KEY))
        fail(@"%s: %s", KEY, strerror(errno));
}

static void join(NSString *text, NSArray *ports)
{
    NSDictionary *words = wordsOfKey(text);
    NSMutableDictionary *settings = [NSMutableDictionary dictionaryWithObject:[words objectForKey:@"cluster"] forKey:@"ClusterName"];
    int tries;

    if (ports) [settings setObject:ports forKey:@"Interfaces"];
    writeKey(text);
    if (![settings writeToFile:@SETTINGS atomically:YES] || chmod(SETTINGS, 0644)) fail(@"%s: %s", SETTINGS, strerror(errno));
    for (tries = 0; tries < 60; tries++) {              /* launchd sees the settings and starts the service */
        NSDictionary *answer = askService(@"nodes", 10);
        if ([answer objectForKey:@"Problem"]) fail(@"%@", [answer objectForKey:@"Problem"]);
        if ([answer objectForKey:@"Nodes"]) return;
        sleep(1);
    }
    fail(@"the settings are written, but the service powerclusterd does not answer: see /var/log/system.log");
}

/* A port that was just switched on takes some seconds until names on its link are found. */
static BOOL isFound(NSString *host)
{
    time_t end = time(NULL) + 30;
    struct addrinfo *found;

    do {
        if (getaddrinfo([host UTF8String], "ssh", NULL, &found) == 0) { freeaddrinfo(found); return YES; }
        sleep(1);
    } while (time(NULL) < end);
    return NO;
}

/* The key from a node, over ssh. ssh asks on the terminal for what it needs; the password for sudo is asked for here and goes in over the connection. */
static NSString *fetch(NSString *from)
{
    char *words[] = { "ssh", "-T", (char *)[from UTF8String], "sudo -k; sudo -S -p '' /usr/bin/powercluster key", NULL };
    char *typed = isFound([from substringFromIndex:NSMaxRange([from rangeOfString:@"@" options:NSBackwardsSearch])]) ? getpass([[NSString stringWithFormat:@"Password of %@ for sudo: ", from] UTF8String]) : NULL;
    NSData *line = [[NSString stringWithFormat:@"%s\n", typed] dataUsingEncoding:NSUTF8StringEncoding], *answer;
    int in[2], out[2], status;
    pid_t child = -1;

    if (!typed) fail(@"%@ is not found", from);
    if (pipe(in) || pipe(out) || (child = fork()) < 0) fail(@"%s", strerror(errno));
    if (!child) {
        dup2(in[0], 0); dup2(out[1], 1);
        close(in[0]); close(in[1]); close(out[0]); close(out[1]);
        execv("/usr/bin/ssh", words);
        _exit(127);
    }
    close(in[0]); close(out[1]);
    write(in[1], [line bytes], [line length]);
    close(in[1]);
    answer = [[[[NSFileHandle alloc] initWithFileDescriptor:out[0]] autorelease] readDataToEndOfFile];
    if (waitpid(child, &status, 0) != child || status) fail(@"%@ gives no key", from);
    return [[[NSString alloc] initWithData:answer encoding:NSUTF8StringEncoding] autorelease];
}

/* A table: each column as wide as its widest entry. What is not known is "-". */
static void show(NSArray *rows)
{
    int widths[16] = { 0 }, i;
    NSEnumerator *all = [rows objectEnumerator];
    NSArray *row;

    while ((row = [all nextObject])) for (i = 0; i < (int)[row count]; i++) widths[i] = MAX(widths[i], (int)[[row objectAtIndex:i] length]);
    all = [rows objectEnumerator];
    while ((row = [all nextObject])) {
        for (i = 0; i < (int)[row count]; i++) {
            NSString *entry = [row objectAtIndex:i];
            printf("%s%*s", [entry UTF8String], i + 1 < (int)[row count] ? widths[i] + 2 - (int)[entry length] : 0, "");
        }
        printf("\n");
    }
}

static NSString *text(id value) { return [value description] && [[value description] length] ? [value description] : @"-"; }

static NSString *amount(NSNumber *bytes)
{
    unsigned long long n = [bytes unsignedLongLongValue];

    if (!n) return @"-";
    if (n % (1 << 30) == 0) return [NSString stringWithFormat:@"%llu GB", n >> 30];
    return n < (1 << 20) ? [NSString stringWithFormat:@"%llu KB", n >> 10] : [NSString stringWithFormat:@"%llu MB", n >> 20];
}

static NSString *programs(NSDictionary *kinds)          /* a kind that is translated has a * */
{
    NSMutableArray *list = [NSMutableArray array];
    NSEnumerator *all = [[[kinds allKeys] sortedArrayUsingSelector:@selector(compare:)] objectEnumerator];
    NSString *kind;

    while ((kind = [all nextObject])) [list addObject:[[kinds objectForKey:kind] isEqual:@"native"] ? kind : [kind stringByAppendingString:@"*"]];
    return text([list componentsJoinedByString:@" "]);
}

static void nodes(void)
{
    NSDictionary *answer = askService(@"nodes", 10), *n;
    NSEnumerator *all = [[answer objectForKey:@"Nodes"] objectEnumerator];
    NSDateFormatter *clock = [[[NSDateFormatter alloc] init] autorelease];
    NSMutableArray *first = [NSMutableArray arrayWithObject:[@"Node Name,State,Local,CPUs,Cores,Threads,Memory,Smoothed RTT,Last Contact" componentsSeparatedByString:@","]];
    NSMutableArray *second = [NSMutableArray arrayWithObject:[@"Node Name,System,Processor,Threads Per Core,Byte Orders,Page Size,Programs,Features" componentsSeparatedByString:@","]];

    if (!answer && !there(SETTINGS)) { printf("This machine is not in a cluster.\n"); return; }
    if (!answer) fail(@"the service powerclusterd does not answer");
    if (![answer objectForKey:@"Nodes"]) fail(@"%@", [answer objectForKey:@"Problem"] ? [answer objectForKey:@"Problem"] : @"the settings name no cluster");
    [clock setDateFormat:@"yyyy-MM-dd HH:mm:ss"];
    while ((n = [all nextObject])) {
        NSDictionary *hardware = [n objectForKey:@"Hardware"], *chip = [n objectForKey:@"Processor"], *port;
        NSEnumerator *ports = [[n objectForKey:@"Interfaces"] objectEnumerator];
        BOOL up = [[n objectForKey:@"Up"] boolValue];
        NSNumber *least = nil, *rtt, *now = [chip objectForKey:@"ThreadsPerCore"], *most = [chip objectForKey:@"MostThreadsPerCore"];

        while ((port = [ports nextObject]))
            if ((rtt = [port objectForKey:@"SmoothedRTT"]) && (!least || [rtt compare:least] == NSOrderedAscending)) least = rtt;
        [first addObject:[NSArray arrayWithObjects:text([n objectForKey:@"NodeName"]), up ? @"Up" : @"Down", [[n objectForKey:@"Local"] boolValue] ? @"Yes" : @"No",
            text([hardware objectForKey:@"CPUs"]), text([hardware objectForKey:@"Cores"]), text([hardware objectForKey:@"Threads"]), amount([hardware objectForKey:@"MemoryBytes"]),
            up && least ? [NSString stringWithFormat:@"%.3f ms", [least intValue] / 1000.0] : @"-", up ? @"-" : text([clock stringFromDate:[n objectForKey:@"LastContact"]]), nil]];
        [second addObject:[NSArray arrayWithObjects:text([n objectForKey:@"NodeName"]), text([n objectForKey:@"Kind"]),
            text([[NSArray arrayWithObjects:[chip objectForKey:@"Generation"], [chip objectForKey:@"Version"], nil] componentsJoinedByString:@" "]),
            now ? [NSString stringWithFormat:@"%@ of %@", now, text(most)] : @"-", text([[n objectForKey:@"ByteOrders"] componentsJoinedByString:@" "]),
            amount([n objectForKey:@"PageBytes"]), programs([n objectForKey:@"Programs"]), text([[chip objectForKey:@"Features"] componentsJoinedByString:@" "]), nil]];
    }
    printf("Cluster Name: %s\nCluster UUID: %s\n\n", [text([answer objectForKey:@"ClusterName"]) UTF8String], [text([answer objectForKey:@"ClusterUUID"]) UTF8String]);
    show(first);
    printf("\n");
    show(second);
}

/* Has the service, and over it the other nodes, take a node out. */
static void tell(NSString *uuid, NSString *done)
{
    NSDictionary *answer = askService([@"forget " stringByAppendingString:uuid], 120);
    int told = [[answer objectForKey:@"Told"] intValue], others = [[answer objectForKey:@"Others"] intValue];

    if (!answer) fail(@"the service powerclusterd does not answer");
    if (told < others) printf("%d of %d other nodes %s; on the rest it is done by sudo powercluster forget.\n", told, others, [done UTF8String]);
}

static void forget(NSString *name)
{
    NSEnumerator *all = [[askService(@"nodes", 10) objectForKey:@"Nodes"] objectEnumerator];
    NSDictionary *n, *meant = nil;

    while ((n = [all nextObject])) {
        if (![name isEqual:[n objectForKey:@"NodeName"]] && [name caseInsensitiveCompare:[n objectForKey:@"UUID"]] != NSOrderedSame) continue;
        if (meant && [[n objectForKey:@"Up"] boolValue]) continue;              /* one that is down is meant before one that is up */
        if (meant && ![[meant objectForKey:@"Up"] boolValue]) fail(@"more than one node has the name %@: give its UUID, which System Profiler shows", name);
        meant = n;
    }
    if (!meant) fail(@"there is no node %@", name);
    if ([[meant objectForKey:@"Local"] boolValue]) fail(@"%@ is this machine: powercluster leave", name);
    if ([[meant objectForKey:@"Up"] boolValue]) fail(@"%@ is up: powercluster leave on it takes it out", name);
    tell([meant objectForKey:@"UUID"], [@"took out " stringByAppendingString:name]);
}

static void leave(void)
{
    NSEnumerator *all = [[askService(@"nodes", 10) objectForKey:@"Nodes"] objectEnumerator];
    NSDictionary *n;
    int tries;

    while ((n = [all nextObject]))                      /* the others take it out, so that they do not list it as down */
        if ([[n objectForKey:@"Local"] boolValue]) tell([n objectForKey:@"UUID"], @"took this machine out");
    if (unlink(SETTINGS) && errno != ENOENT) fail(@"%s: %s", SETTINGS, strerror(errno));
    unlink(KEY);
    unlink(MEMORY);
    for (tries = 0; tries < 30 && there(SOCKET); tries++) sleep(1);     /* the service ends, and switches off the ports that were off before */
}

int main(int count, char **words)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSString *what = count > 1 ? [NSString stringWithUTF8String:words[1]] : @"", *name = count > 2 ? [NSString stringWithUTF8String:words[2]] : nil;
    BOOL joins = [what isEqual:@"create"] || [what isEqual:@"join"], ported = joins && count == 5 && !strcmp(words[3], "-i");
    NSArray *ports = ported ? [[NSString stringWithUTF8String:words[4]] componentsSeparatedByString:@","] : nil;

    umask(022);
    if (count == 2 && [what isEqual:@"nodes"]) { nodes(); return 0; }
    if (!((joins && (count == 3 || ported)) || (count == 3 && [what isEqual:@"forget"]) || (count == 2 && ([what isEqual:@"leave"] || [what isEqual:@"key"])))) {
        fputs(usage, stderr);
        return 2;
    }
    if (geteuid()) fail(@"root is required: sudo powercluster %@", what);
    if (joins && there(SETTINGS)) fail(@"this machine is in a cluster already: powercluster leave takes it out");
    if (ports && [portsOf(ports) count] != [ports count]) fail(@"%s: the Ethernet ports of this machine are %@", words[4], [portsOf(nil) componentsJoinedByString:@","]);

    if ([what isEqual:@"create"]) {
        unsigned char secret[32];
        NSMutableString *made;
        uuid_t uuid;
        char id[37];
        int f = open("/dev/random", O_RDONLY), i;

        if (![name length] || [[name dataUsingEncoding:NSUTF8StringEncoding] length] > 200 || [name rangeOfCharacterFromSet:[NSCharacterSet controlCharacterSet]].length)
            fail(@"the name of a cluster is a line of at most 200 bytes");
        if (f < 0 || read(f, secret, sizeof secret) != sizeof secret) fail(@"/dev/random: %s", strerror(errno));
        uuid_generate_random(uuid);
        uuid_unparse_upper(uuid, id);
        made = [NSMutableString stringWithFormat:@"cluster %@\nuuid %s\nkey ", name, id];
        for (i = 0; i < (int)sizeof secret; i++) [made appendFormat:@"%02x", secret[i]];
        [made appendString:@"\n"];
        join(made, ports);
    } else if ([what isEqual:@"join"]) {
        NSString *given;
        if ([name rangeOfString:@"@"].length && !there([name fileSystemRepresentation])) {
            switchOn(ports ? ports : portsOf(nil));     /* the node may be reached only over a port that is still off */
            given = fetch(name);
        } else if (!(given = [NSString stringWithContentsOfFile:name encoding:NSUTF8StringEncoding error:NULL])) fail(@"%@: %s", name, strerror(errno));
        if (!wordsOfKey(given)) fail(@"%@ gives no key of a cluster", name);
        join(given, ports);
    } else if ([what isEqual:@"key"]) {
        NSString *own = [NSString stringWithContentsOfFile:@KEY encoding:NSUTF8StringEncoding error:NULL];
        if (!own) fail(@"this machine has no key of a cluster");
        fputs([own UTF8String], stdout);
    } else if ([what isEqual:@"forget"]) forget(name);
    else leave();
    [pool release];
    return 0;
}
