/* What the service powerclusterd and the command powercluster share: the files, the names, and the socket over which the service is asked on its
 * own machine. src/p20-kextd/SPClusterReporter.m, the page of System Profiler, asks over the same socket. */
#import <Foundation/Foundation.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <spawn.h>
#include <string.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#define SETTINGS "/Library/Preferences/org.106power.cluster.plist"      /* ClusterName; Interfaces, an array of BSD names, when it is not all */
#define KEY      "/Library/Preferences/org.106power.cluster.key"        /* three lines: cluster <name>, uuid <UUID>, key <64 digits>; root's alone */
#define MEMORY   "/var/db/org.106power.cluster.nodes"                   /* this node's UUID and what is known of the others; root's alone */
#define SOCKET   "/var/run/org.106power.cluster"
#define PORTS    "/var/run/org.106power.cluster.ports"                  /* the ports that were off and are on for the cluster */

/* The three words of a key file; nil when it is none. */
static inline NSDictionary *wordsOfKey(NSString *text)
{
    NSMutableDictionary *words = [NSMutableDictionary dictionary];
    NSEnumerator *lines = [[text componentsSeparatedByString:@"\n"] objectEnumerator];
    NSString *line;

    while ((line = [lines nextObject])) {
        NSRange space = [line rangeOfString:@" "];
        if (space.length) [words setObject:[line substringFromIndex:space.location + 1] forKey:[line substringToIndex:space.location]];
    }
    return [[words objectForKey:@"cluster"] length] && [[words objectForKey:@"uuid"] length] == 36 && [[words objectForKey:@"key"] length] == 64 ? words : nil;
}

/* The answer of the service to one line; nil when it does not run or says nothing for so many seconds. */
static inline id askService(NSString *line, int seconds)
{
    struct sockaddr_un place = { .sun_family = AF_UNIX, .sun_path = SOCKET };
    struct timeval patience = { seconds, 0 };
    NSMutableData *answer = [NSMutableData data];
    const char *text = [[line stringByAppendingString:@"\n"] UTF8String];
    char part[4096];
    ssize_t got;
    int s = socket(AF_UNIX, SOCK_STREAM, 0), on = 1;

    if (s < 0) return nil;
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof patience);
    if (connect(s, (struct sockaddr *)&place, sizeof place) == 0 && write(s, text, strlen(text)) == (ssize_t)strlen(text))
        while ((got = read(s, part, sizeof part)) > 0) [answer appendBytes:part length:got];
    close(s);
    if (![answer length]) return nil;
    return [NSPropertyListSerialization propertyListFromData:answer mutabilityOption:NSPropertyListMutableContainers format:NULL errorDescription:NULL];
}

/* Runs one of the system's programs and waits for it. */
static inline int run(const char *program, const char *a, const char *b, const char *c)
{
    extern char **environ;
    char *words[] = { (char *)program, (char *)a, (char *)b, (char *)c, NULL };
    int status = -1;
    pid_t child;

    if (posix_spawn(&child, program, NULL, NULL, words, environ)) return -1;
    return waitpid(child, &status, 0) == child ? status : -1;
}

/* The Ethernet ports the cluster is on: all, or those the settings name. */
NSArray *portsOf(NSArray *named);
/* Mac OS X leaves a port off for which its network settings have no entry, as it is with one that was put in later. Such a port is switched on, with
 * the address IPv6 makes for the link by itself, and without taking routes or addresses from a router there: the way to the internet, the DNS settings
 * and the order of the services stay as they are. One that has an entry, or an address, is not touched. */
void switchOn(NSArray *ports);
void switchOff(void);           /* those that were off, when the machine is in a cluster no more */
