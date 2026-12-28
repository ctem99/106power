#include "bonjour.h"
#include "node.h"
#include <arpa/inet.h>
#include <dns_sd.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>

#define MOST     64             /* ports named one by one */
#define PATIENCE 3              /* seconds for an answer from the link */

static DNSServiceRef refs[1 + MOST];    /* the search, and this node on every port or on each named one */
static int count, copied, named;
static unsigned ours[MOST];
static char name[256];                  /* of the cluster */

/* ------------------------------------------------------------ this node made known, and the others found */

static void DNSSD_API browsed(DNSServiceRef r, DNSServiceFlags f, uint32_t link, DNSServiceErrorType e, const char *uuid, const char *type, const char *domain, void *with)
{
    int i;

    (void)r; (void)type; (void)domain; (void)with;
    if (e || !link || link == kDNSServiceInterfaceIndexLocalOnly) return;
    for (i = 0; i < named && ours[i] != link; i++) { }
    if (named && i == named) return;
    if (f & kDNSServiceFlagsAdd) addLink(uuid, link);
    else removeLink(uuid, link);
}

static void DNSSD_API registered(DNSServiceRef r, DNSServiceFlags f, DNSServiceErrorType e, const char *uuid, const char *type, const char *domain, void *with)
{
    (void)r; (void)f; (void)type; (void)domain; (void)with;
    if (e == kDNSServiceErr_NameConflict) copied = 1;
    else if (e) syslog(LOG_ERR, "Bonjour does not take the name %s: error %d", uuid ? uuid : "", (int)e);
}

void hideNode(void) { while (count) DNSServiceRefDeallocate(refs[--count]); }
int isShown(void) { return count > 0; }
int wasCopied(void) { int was = copied; copied = 0; return was; }

int showNode(const char *uuid, const char *cluster, unsigned short port, const unsigned *links, int most)
{
    TXTRecordRef text;
    int i = 0, well;

    hideNode();
    named = most < MOST ? most : MOST;
    if (named) memcpy(ours, links, named * sizeof *ours);
    strncpy(name, cluster, sizeof name - 1);
    TXTRecordCreate(&text, 0, NULL);
    TXTRecordSetValue(&text, "txtvers", 1, "1");
    TXTRecordSetValue(&text, "cluster", strlen(name), name);
    well = DNSServiceBrowse(&refs[count], 0, 0, SERVICE, "local.", browsed, NULL) == 0;
    count += well;
    do {
        well = well && DNSServiceRegister(&refs[count], kDNSServiceFlagsNoAutoRename, named ? ours[i] : 0, uuid, SERVICE, "local.", NULL, port,
            TXTRecordGetLength(&text), TXTRecordGetBytesPtr(&text), registered, NULL) == 0;
        count += well;
    } while (well && ++i < named);
    TXTRecordDeallocate(&text);
    if (!well) hideNode();
    return well;
}

int watchBonjour(fd_set *set)
{
    int i, s, most = -1;

    for (i = 0; i < count; i++) {
        s = DNSServiceRefSockFD(refs[i]);
        FD_SET(s, set);
        if (s > most) most = s;
    }
    return most;
}

void heedBonjour(fd_set *set)
{
    int i;

    for (i = 0; i < count; i++)
        if (FD_ISSET(DNSServiceRefSockFD(refs[i]), set) && DNSServiceProcessResult(refs[i])) { hideNode(); return; }    /* mDNSResponder ended: shown again later */
}

/* ------------------------------------------------------------ where a node answers */

typedef struct { char host[kDNSServiceMaxDomainName]; uint16_t port; int ours, done; struct sockaddr_in6 six; struct sockaddr_in four; } spot;

static void DNSSD_API resolved(DNSServiceRef r, DNSServiceFlags f, uint32_t link, DNSServiceErrorType e, const char *full, const char *host, uint16_t port,
                               uint16_t length, const unsigned char *text, void *with)
{
    spot *p = with;
    uint8_t size = 0;
    const void *cluster = TXTRecordGetValuePtr(length, text, "cluster", &size);

    (void)r; (void)f; (void)link; (void)full;
    p->done = 1;
    if (e) return;
    strncpy(p->host, host, sizeof p->host - 1);
    p->port = port;
    p->ours = cluster && size == strlen(name) && !memcmp(cluster, name, size);
}

static void DNSSD_API addressed(DNSServiceRef r, DNSServiceFlags f, uint32_t link, DNSServiceErrorType e, const char *host, const struct sockaddr *a, uint32_t ttl, void *with)
{
    spot *p = with;

    (void)r; (void)link; (void)host; (void)ttl;
    if (e || !(f & kDNSServiceFlagsAdd)) return;
    if (a->sa_family == AF_INET) p->four = *(const struct sockaddr_in *)a;
    if (a->sa_family == AF_INET6 && (!p->six.sin6_family || IN6_IS_ADDR_LINKLOCAL(&((const struct sockaddr_in6 *)a)->sin6_addr))) p->six = *(const struct sockaddr_in6 *)a;
    if (p->six.sin6_family && IN6_IS_ADDR_LINKLOCAL(&p->six.sin6_addr)) p->done = 1;
}

static void await(DNSServiceRef r, spot *p, double duration)
{
    double end = seconds() + duration;
    int s = DNSServiceRefSockFD(r);

    p->done = 0;
    while (!p->done && s < FD_SETSIZE && seconds() < end) {
        struct timeval step = { 0, 200000 };
        fd_set set;
        FD_ZERO(&set);
        FD_SET(s, &set);
        if (select(s + 1, &set, NULL, NULL, &step) == 1 && DNSServiceProcessResult(r)) break;
    }
    DNSServiceRefDeallocate(r);
}

/* IPv6's address of the link is taken before others: every port has one, and it cannot lead over another port. */
int systemFind(const char *uuid, unsigned link, struct sockaddr_storage *at)
{
    spot p;
    DNSServiceRef r;

    memset(&p, 0, sizeof p);
    memset(at, 0, sizeof *at);
    if (DNSServiceResolve(&r, 0, link, uuid, SERVICE, "local.", resolved, &p)) return 0;
    await(r, &p, PATIENCE);
    if (!p.host[0] || !p.ours) return 0;
    if (DNSServiceGetAddrInfo(&r, 0, link, kDNSServiceProtocol_IPv4 | kDNSServiceProtocol_IPv6, p.host, addressed, &p)) return 0;
    await(r, &p, PATIENCE / 2.0);
    if (p.six.sin6_family) {
        p.six.sin6_port = p.port;
        if (IN6_IS_ADDR_LINKLOCAL(&p.six.sin6_addr)) p.six.sin6_scope_id = link;
        memcpy(at, &p.six, sizeof p.six);
    } else if (p.four.sin_family) {
        p.four.sin_port = p.port;
        memcpy(at, &p.four, sizeof p.four);
    } else return 0;
    return 1;
}
