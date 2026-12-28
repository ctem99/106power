#include "node.h"
#include "proof.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <syslog.h>
#include <unistd.h>
#ifndef CLOCK_MONOTONIC
#include <mach/mach_time.h>     /* Mac OS X before 10.12 */
#endif

#define VERSION  1              /* of the protocol */
#define EVERY    5              /* seconds from question to question */
#define SILENCE  20             /* seconds without an answer after which a node is down */
#define PATIENCE 3              /* seconds a node has for each step of an answer */
#define LINE     1024           /* bytes of a line at most, its end included */
#define LARGEST  (1 << 20)      /* bytes of a list at most */

typedef struct path {
    unsigned link;              /* the port of this machine */
    struct sockaddr_storage at; /* the family is 0 until it is found */
    double answered, rtt;       /* seconds */
    struct path *next;
} path;

typedef struct node {
    char uuid[37];
    path *paths;
    value *figures;             /* the last answer; NULL before the first and after the node is taken out */
    time_t contact;
    double answered;
    int followed, refused;
    struct node *next;
} node;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;        /* the nodes and all that is in them, and me */
static pthread_cond_t news;                                     /* a path was found */
static node *nodes;
static char me[37], *cluster, *clusterUUID, *key, *memory, *problem;
static volatile int leaving;

double seconds(void)
{
#ifdef CLOCK_MONOTONIC
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
#else
    static mach_timebase_info_data_t base;

    if (!base.denom) mach_timebase_info(&base);
    return (double)mach_absolute_time() * base.numer / base.denom / 1e9;
#endif
}

static void pauseFor(int duration)      /* with the lock, until there are news */
{
#ifdef __APPLE__
    struct timespec t = { duration, 0 };

    pthread_cond_timedwait_relative_np(&news, &lock, &t);
#else
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    t.tv_sec += duration;
    pthread_cond_timedwait(&news, &lock, &t);
#endif
}

static int detach(void *(*what)(void *), void *with)
{
    pthread_attr_t kind;
    pthread_t thread;
    int fault;

    pthread_attr_init(&kind);
    pthread_attr_setdetachstate(&kind, PTHREAD_CREATE_DETACHED);
    fault = pthread_create(&thread, &kind, what, with);
    pthread_attr_destroy(&kind);
    return fault == 0;
}

static char *kept(const char *text) { char *k = malloc(strlen(text) + 1); if (!k) abort(); return strcpy(k, text); }

static const char *nameIn(const value *figures, const char *otherwise)
{
    const char *name = textOfValue(get(figures, "NodeName"));

    return name ? name : otherwise;
}

/* ------------------------------------------------------------ what is said */

typedef struct { int s; double end; } talk;     /* a step has PATIENCE seconds, and by <end> all is said */

static talk begin(int s)
{
    struct timeval patience = { PATIENCE, 0 };
    talk t = { s, seconds() + 3 * PATIENCE };
    int on = 1;

    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof patience);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &patience, sizeof patience);
    return t;
}

static int say(int s, const char *text, size_t length)
{
    ssize_t went;

    for (; length; text += went, length -= went)
        if ((went = write(s, text, length)) <= 0) return 0;
    return 1;
}

static int hear(talk t, char line[LINE])        /* a line without its end */
{
    size_t n;

    for (n = 0; n < LINE && seconds() < t.end && read(t.s, line + n, 1) == 1; n++)
        if (line[n] == '\n') { line[n] = 0; return 1; }
    return 0;
}

static char *hearList(talk t, long length)
{
    char *list;
    ssize_t got;
    long n = 0;

    if (length <= 0 || length > LARGEST || !(list = malloc(length))) return NULL;
    while (n < length && seconds() < t.end && (got = read(t.s, list + n, length - n)) > 0) n += got;
    if (n == length) return list;
    free(list);
    return NULL;
}

static void proveLine(const char *said, const char *asked, const char *asker, const char *list, size_t length, char *proof)
{
    char head[2 * LINE];

    snprintf(head, sizeof head, "%s\n%s\n%s\n%s\n", cluster, asked, asker, said);
    prove(key, head, list, length, proof);
}

/* ------------------------------------------------------------ the nodes that are known */

static int isUp(const node *n) { return n->answered && seconds() - n->answered < SILENCE; }

static node *nodeOf(const char *uuid)
{
    node *n;

    for (n = nodes; n && strcmp(n->uuid, uuid); n = n->next) { }
    return n;
}

static node *addNode(const char *uuid)
{
    node *n = calloc(1, sizeof *n);

    if (!n) abort();
    snprintf(n->uuid, sizeof n->uuid, "%s", uuid);
    n->next = nodes;
    return nodes = n;
}

static void removeNode(node *gone)
{
    node **n;
    path *p;

    for (n = &nodes; *n != gone; n = &(*n)->next) { }
    *n = gone->next;
    while ((p = gone->paths)) { gone->paths = p->next; free(p); }
    discard(gone->figures);
    free(gone);
}

static path *pathOf(node *n, unsigned link)
{
    path *p;

    for (p = n->paths; p && p->link != link; p = p->next) { }
    return p;
}

static void keep(void)                  /* with the lock */
{
    char fresh[1100], *text;
    value *whole = newDict(), *known = newDict();
    size_t length;
    node *n;
    int f, well;

    for (n = nodes; n; n = n->next) {
        value *one;
        if (!n->figures) continue;
        set(one = newDict(), "Figures", copyOf(n->figures));
        set(one, "LastContact", newDate(n->contact));
        set(known, n->uuid, one);
    }
    set(whole, "UUID", newText(me));
    set(whole, "ClusterUUID", newText(clusterUUID));
    set(whole, "Nodes", known);
    text = writeList(whole, &length);
    snprintf(fresh, sizeof fresh, "%s.new", memory);
    f = open(fresh, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    well = f >= 0 && say(f, text, length) && fsync(f) == 0;
    if (f >= 0) close(f);
    if (!well || rename(fresh, memory)) syslog(LOG_ERR, "%s is not written: %s", memory, strerror(errno));
    free(text);
    discard(whole);
}

void saveNodes(void)
{
    pthread_mutex_lock(&lock);
    keep();
    pthread_mutex_unlock(&lock);
}

static time_t dateOf(const value *v)
{
    struct tm t;
    long days;

    memset(&t, 0, sizeof t);
    if (!v || v->kind != DATE || sscanf(v->text, "%d-%d-%dT%d:%d:%dZ", &t.tm_year, &t.tm_mon, &t.tm_mday, &t.tm_hour, &t.tm_min, &t.tm_sec) != 6) return 0;
    /* the days since 1 January 1970 in a calendar whose year begins in March; POSIX has no opposite of gmtime */
    if (t.tm_mon < 3) { t.tm_year--; t.tm_mon += 12; }
    days = 365L * t.tm_year + t.tm_year / 4 - t.tm_year / 100 + t.tm_year / 400 + (153 * (t.tm_mon - 3) + 2) / 5 + t.tm_mday - 1 - 719468;
    return days * 86400 + t.tm_hour * 3600 + t.tm_min * 60 + t.tm_sec;
}

static char *contentOf(const char *file, size_t *length)
{
    int f = open(file, O_RDONLY);
    struct stat about;
    char *text = NULL;

    if (f >= 0 && fstat(f, &about) == 0 && (text = malloc(about.st_size + 1))) *length = read(f, text, about.st_size) == about.st_size ? about.st_size : 0;
    if (f >= 0) close(f);
    return text;
}

void startNode(const char *name, const char *uuid, const char *secret, const char *file, const char *fresh)
{
    pthread_condattr_t kind;
    size_t length = 0;
    char *text = contentOf(file, &length);
    value *old = text ? readList(text, length) : NULL, *known = NULL;
    const char *own = textOfValue(get(old, "UUID")), *of = textOfValue(get(old, "ClusterUUID"));
    int i;

    pthread_condattr_init(&kind);
#ifndef __APPLE__
    pthread_condattr_setclock(&kind, CLOCK_MONOTONIC);
#endif
    pthread_cond_init(&news, &kind);
    cluster = kept(name);
    clusterUUID = kept(uuid);
    key = kept(secret);
    memory = kept(file);
    snprintf(me, sizeof me, "%s", own && strlen(own) == 36 ? own : fresh);
    if (of && !strcmp(of, uuid)) known = get(old, "Nodes");     /* those of another cluster are not taken over */
    for (i = 0; known && i < known->count; i++) {
        value *figures = get(known->items[i], "Figures");
        node *n;
        if (!figures || strlen(known->keys[i]) != 36) continue;
        n = addNode(known->keys[i]);
        n->figures = copyOf(figures);
        n->contact = dateOf(get(known->items[i], "LastContact"));
    }
    keep();
    discard(old);
    free(text);
}

void haveProblem(const char *why) { problem = why ? kept(why) : NULL; }
int isLeaving(void) { return leaving; }

void ownUUID(char uuid[37])
{
    pthread_mutex_lock(&lock);
    strcpy(uuid, me);
    pthread_mutex_unlock(&lock);
}

void renameNode(const char *uuid)
{
    pthread_mutex_lock(&lock);
    snprintf(me, sizeof me, "%s", uuid);
    keep();
    pthread_mutex_unlock(&lock);
}

/* Takes a node out: what is known of it goes. It comes in again when it answers again. */
static void forget(const char *uuid)
{
    node *n;

    pthread_mutex_lock(&lock);
    if ((n = nodeOf(uuid)) && n->figures) {
        syslog(LOG_NOTICE, "node %s is taken out of the cluster", nameIn(n->figures, uuid));
        discard(n->figures);
        n->figures = NULL;
        n->answered = 0;
        if (!n->followed) removeNode(n);
        keep();
    }
    pthread_mutex_unlock(&lock);
}

/* ------------------------------------------------------------ the asked */

static value *figures(void)
{
    value *f = systemFigures(), *abilities = newArray();
    char uuid[37];

    ownUUID(uuid);
    append(abilities, newText("figures"));
    set(f, "UUID", newText(uuid));
    set(f, "ClusterName", newText(cluster));
    set(f, "Abilities", abilities);
    return f;
}

static void answer(talk t)
{
    char number[33], line[LINE], said[LINE], uuid[37], right[DIGITS + 1], what[16], asker[37], meant[37], other[33], given[DIGITS + 1];
    int version;

    if (!freshNumber(number)) { syslog(LOG_ERR, "the system gives no random numbers"); return; }
    if (!say(t.s, line, snprintf(line, sizeof line, "powercluster %d %s\n", VERSION, number)) || !hear(t, line)) return;
    if (sscanf(line, "%d %15s %36s %36s %32s %64s", &version, what, asker, meant, other, given) != 6 || version != VERSION) { say(t.s, "unknown\n", 8); return; }
    snprintf(said, sizeof said, "%d %s %s %s", version, what, asker, meant);
    proveLine(said, number, other, NULL, 0, right);
    if (!isProof(given, right)) { say(t.s, "no\n", 3); return; }
    ownUUID(uuid);
    if (!strcmp(what, "forget")) {
        int up;
        pthread_mutex_lock(&lock);
        up = nodeOf(meant) && isUp(nodeOf(meant));
        pthread_mutex_unlock(&lock);
        if (strcmp(meant, uuid) && (!up || !strcmp(asker, meant))) forget(meant);       /* a node that is up is taken out by itself alone */
        say(t.s, "done\n", 5);
    } else if (!strcmp(what, "figures") && !strcmp(meant, uuid) && !leaving) {
        value *f = figures();
        size_t length;
        char *list = writeList(f, &length);
        proveLine("answer", number, other, list, length, right);
        if (say(t.s, line, snprintf(line, sizeof line, "figures %lu %s\n", (unsigned long)length, right))) say(t.s, list, length);
        free(list);
        discard(f);
    } else say(t.s, "unknown\n", 8);
}

static void *answering(void *s)
{
    answer(begin((int)(intptr_t)s));
    close((int)(intptr_t)s);
    return NULL;
}

void answerNode(int s) { if (!detach(answering, (void *)(intptr_t)s)) close(s); }

/* ------------------------------------------------------------ the asker */

/* Connects, and gives the time the link took there and back: that from the first packet to the answer of the other machine's kernel. */
static int reach(const struct sockaddr_storage *at, double *took)
{
    int s = socket(at->ss_family, SOCK_STREAM, 0), fault = 0;
    socklen_t size = sizeof fault;
    struct timeval patience = { PATIENCE, 0 };
    double start = seconds();
    fd_set set;

    if (s < 0) return -1;
    FD_ZERO(&set);
    if (s < FD_SETSIZE) {
        FD_SET(s, &set);
        fcntl(s, F_SETFL, O_NONBLOCK);
        if ((connect(s, (const struct sockaddr *)at, at->ss_family == AF_INET ? sizeof(struct sockaddr_in) : sizeof(struct sockaddr_in6)) == 0 || errno == EINPROGRESS)
                && select(s + 1, NULL, &set, NULL, &patience) == 1 && getsockopt(s, SOL_SOCKET, SO_ERROR, &fault, &size) == 0 && !fault) {
            *took = seconds() - start;
            fcntl(s, F_SETFL, 0);
            return s;
        }
    }
    close(s);
    return -1;
}

enum { SILENT, REFUSED, ANSWERED };

/* A question to the node <uuid>: "figures" gives its list, "forget" makes it take out the node <meant>. */
static int ask(int s, const char *what, const char *uuid, const char *meant, value **list)
{
    char line[LINE], said[LINE], self[37], asked[33], number[33], right[DIGITS + 1], given[DIGITS + 1], *text;
    talk t = begin(s);
    int version, result = SILENT;
    unsigned long length;
    const char *who;

    ownUUID(self);
    if (!freshNumber(number) || !hear(t, line) || sscanf(line, "powercluster %d %32s", &version, asked) != 2 || version < VERSION) return SILENT;
    snprintf(said, sizeof said, "%d %s %s %s", VERSION, what, self, meant);
    proveLine(said, asked, number, NULL, 0, right);
    if (!say(s, line, snprintf(line, sizeof line, "%s %s %s\n", said, number, right)) || !hear(t, line)) return SILENT;
    if (!strcmp(line, "no")) return REFUSED;
    if (!list) return strcmp(line, "done") ? SILENT : ANSWERED;
    if (sscanf(line, "figures %lu %64s", &length, given) != 2 || !(text = hearList(t, length))) return SILENT;
    proveLine("answer", asked, number, text, length, right);
    if (!isProof(given, right)) result = REFUSED;
    else if ((*list = readList(text, length))) {
        who = textOfValue(get(*list, "UUID"));
        if (who && !strcmp(who, uuid) && textOfValue(get(*list, "NodeName"))) result = ANSWERED;
        else { discard(*list); *list = NULL; }
    }
    free(text);
    return result;
}

static int addresses(node *n, path **list)      /* a copy of the paths, to work with while the lock is free */
{
    int count = 0;
    path *p;

    for (p = n->paths; p; p = p->next) count++;
    if (!(*list = malloc((count + 1) * sizeof **list))) abort();
    for (count = 0, p = n->paths; p; p = p->next) (*list)[count++] = *p;
    return count;
}

/* One thread for each node, so that one that does not answer holds up no other. */
static void *follow(void *with)
{
    node *n = with;

    pthread_mutex_lock(&lock);
    while (n->figures || n->paths) {
        value *list = NULL;
        int refused = 0, up = isUp(n), count, i;
        path *each, *p;

        count = addresses(n, &each);
        pthread_mutex_unlock(&lock);
        for (i = 0; i < count; i++) {
            double took = 0;
            int s = -1;

            if (each[i].at.ss_family || systemFind(n->uuid, each[i].link, &each[i].at)) s = reach(&each[i].at, &took);
            pthread_mutex_lock(&lock);
            if ((p = pathOf(n, each[i].link))) {
                if (s >= 0) {
                    /* The first packet after a silence waits until the other's Ethernet address is found, and says nothing of the link. The mean is
                     * that of TCP (RFC 6298). */
                    if (p->answered && seconds() - p->answered < SILENCE) p->rtt = p->rtt ? p->rtt * 7 / 8 + took / 8 : took;
                    p->answered = seconds();
                    p->at = each[i].at;
                } else memset(&p->at, 0, sizeof p->at);         /* it may come back at another place: it is looked for the next time */
            }
            pthread_mutex_unlock(&lock);
            if (s < 0) continue;
            if (!list) refused |= ask(s, "figures", n->uuid, n->uuid, &list) == REFUSED;
            close(s);
        }
        free(each);
        pthread_mutex_lock(&lock);
        if (list && !leaving) {
            int fresh = !n->figures;
            discard(n->figures);
            n->figures = list;
            n->contact = time(NULL);
            n->answered = seconds();
            n->refused = 0;
            if (!up) syslog(LOG_NOTICE, "node %s is up", nameIn(list, n->uuid));
            if (fresh || !up) keep();
        } else {
            discard(list);
            if (n->answered && !isUp(n)) {
                syslog(LOG_NOTICE, "node %s is down", nameIn(n->figures, n->uuid));
                n->answered = 0;
                keep();
            }
        }
        if (refused && !n->refused) { syslog(LOG_WARNING, "the machine %s has another key for the cluster and is not taken in", n->uuid); n->refused = 1; }
        pauseFor(EVERY);
    }
    removeNode(n);
    pthread_mutex_unlock(&lock);
    return NULL;
}

void addLink(const char *uuid, unsigned link)
{
    node *n;
    path *p;

    if (strlen(uuid) != 36) return;
    pthread_mutex_lock(&lock);
    if (strcmp(uuid, me)) {
        if (!(n = nodeOf(uuid))) n = addNode(uuid);
        if (!pathOf(n, link)) {
            if (!(p = calloc(1, sizeof *p))) abort();
            p->link = link;
            p->next = n->paths;
            n->paths = p;
        }
        if (!n->followed) n->followed = detach(follow, n);
        pthread_cond_broadcast(&news);
    }
    pthread_mutex_unlock(&lock);
}

void removeLink(const char *uuid, unsigned link)
{
    node *n;
    path **p, *gone;

    pthread_mutex_lock(&lock);
    if ((n = nodeOf(uuid)))
        for (p = &n->paths; *p; p = &(*p)->next)
            if ((*p)->link == link) { gone = *p; *p = gone->next; free(gone); break; }
    pthread_mutex_unlock(&lock);
}

/* ------------------------------------------------------------ the questions of this machine */

static int isAt(const value *port, const struct sockaddr_storage *at)          /* the address is one of that port's */
{
    char text[INET6_ADDRSTRLEN];
    const void *raw = at->ss_family == AF_INET ? (const void *)&((const struct sockaddr_in *)at)->sin_addr : (const void *)&((const struct sockaddr_in6 *)at)->sin6_addr;
    value *all = get(port, at->ss_family == AF_INET ? "IPv4" : "IPv6");
    int i;

    if (!at->ss_family || !inet_ntop(at->ss_family, raw, text, sizeof text)) return 0;
    for (i = 0; all && i < all->count; i++) if (textOfValue(all->items[i]) && !strcmp(all->items[i]->text, text)) return 1;
    return 0;
}

static int byName(const void *a, const void *b)
{
    const value *x = *(value *const *)a, *y = *(value *const *)b;
    int order = strcmp(nameIn(x, ""), nameIn(y, ""));

    return order ? order : strcmp(textOfValue(get(x, "UUID")), textOfValue(get(y, "UUID")));
}

static value *table(void)
{
    value *whole = newDict(), *list = newArray(), *one = figures(), *ports;
    node *n;
    path *p;
    int i;

    set(one, "Local", newTruth(1));
    set(one, "Up", newTruth(1));
    append(list, one);
    pthread_mutex_lock(&lock);
    for (n = nodes; n; n = n->next) {
        if (!n->figures) continue;
        one = copyOf(n->figures);
        set(one, "Local", newTruth(0));
        set(one, "Up", newTruth(isUp(n)));
        set(one, "LastContact", newDate(n->contact));
        if (isUp(n) && get(one, "SecondsSinceBoot")) set(one, "SecondsSinceBoot", newNumber(numberOfValue(get(one, "SecondsSinceBoot")) + (long long)(seconds() - n->answered)));
        ports = get(one, "Interfaces");
        for (i = 0; ports && i < ports->count; i++)
            for (p = n->paths; p; p = p->next)          /* the link to the node that ends at this port of it */
                if (ports->items[i]->kind == DICT && p->rtt && isAt(ports->items[i], &p->at)) set(ports->items[i], "SmoothedRTT", newNumber((long long)(p->rtt * 1e6 + 0.5)));
        append(list, one);
    }
    pthread_mutex_unlock(&lock);
    qsort(list->items + 1, list->count - 1, sizeof *list->items, byName);
    set(whole, "ClusterName", newText(cluster));
    set(whole, "ClusterUUID", newText(clusterUUID));
    set(whole, "Nodes", list);
    return whole;
}

/* Makes every node that can be reached take <meant> out; gives how many did, and how many others there are. */
static int tellAll(const char *meant, int *others)
{
    struct { char uuid[37]; path *paths; int count; } *all;
    int told = 0, count = 0, i, k, s;
    double took;
    node *n;

    pthread_mutex_lock(&lock);
    for (n = nodes; n; n = n->next) count++;
    if (!(all = calloc(count + 1, sizeof *all))) abort();
    for (i = 0, n = nodes; n; n = n->next)
        if (n->figures) { strcpy(all[i].uuid, n->uuid); all[i].count = addresses(n, &all[i].paths); i++; }
    pthread_mutex_unlock(&lock);
    for (*others = count = i, i = 0; i < count; i++) {
        int heard = 0;
        for (k = 0; k < all[i].count && !heard; k++) {
            if (!all[i].paths[k].at.ss_family && !systemFind(all[i].uuid, all[i].paths[k].link, &all[i].paths[k].at)) continue;
            if ((s = reach(&all[i].paths[k].at, &took)) < 0) continue;
            heard = ask(s, "forget", all[i].uuid, meant, NULL) == ANSWERED;
            close(s);
        }
        told += heard;
        free(all[i].paths);
    }
    free(all);
    return told;
}

typedef struct { int s, root; } visitor;

static void *answeringHere(void *with)
{
    visitor v = *(visitor *)with;
    char line[LINE], uuid[37], self[37], *text;
    value *found = NULL;
    size_t length;

    free(with);
    if (hear(begin(v.s), line)) {
        if (!cluster) {
            found = newDict();
            if (problem) set(found, "Problem", newText(problem));
        } else if (!strcmp(line, "nodes")) found = table();
        else if (v.root && sscanf(line, "forget %36s", uuid) == 1) {
            int told, others;
            ownUUID(self);
            if (!strcmp(uuid, self)) leaving = 1;       /* from here on no node gets figures, so that none takes it in again */
            else forget(uuid);
            told = tellAll(uuid, &others);
            set(found = newDict(), "Told", newNumber(told));
            set(found, "Others", newNumber(others));
        }
    }
    if (found) {
        text = writeList(found, &length);
        say(v.s, text, length);
        free(text);
        discard(found);
    }
    close(v.s);
    return NULL;
}

void answerHere(int s, int root)
{
    visitor *v = malloc(sizeof *v);

    if (!v) abort();
    v->s = s;
    v->root = root;
    if (!detach(answeringHere, v)) { close(s); free(v); }
}

/* ------------------------------------------------------------ sockets */

int listenForNodes(unsigned short *port)
{
    struct sockaddr_in6 at;
    socklen_t size = sizeof at;
    int s = socket(AF_INET6, SOCK_STREAM, 0), off = 0;

    memset(&at, 0, sizeof at);
    at.sin6_family = AF_INET6;
    if (s < 0) return -1;
    setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof off);
    if (bind(s, (struct sockaddr *)&at, sizeof at) || listen(s, 64) || getsockname(s, (struct sockaddr *)&at, &size)) { close(s); return -1; }
    *port = at.sin6_port;
    return s;
}

int listenHere(const char *file)
{
    struct sockaddr_un at;
    int s = socket(AF_UNIX, SOCK_STREAM, 0);

    memset(&at, 0, sizeof at);
    at.sun_family = AF_UNIX;
    snprintf(at.sun_path, sizeof at.sun_path, "%s", file);
    if (s < 0) return -1;
    unlink(file);
    if (bind(s, (struct sockaddr *)&at, sizeof at) || chmod(file, 0666) || listen(s, 64)) { close(s); return -1; }
    return s;
}
