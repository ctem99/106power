/* How nodes find each other: Bonjour, over the interface dns_sd.h, which mDNSResponder brings on every system it runs on. Plain C. */
#include <sys/select.h>

#define SERVICE "_powercluster._tcp"

/* Makes this node known and looks for others, over the ports of this machine given by their indices, or over all when <count> is 0; 0: not yet */
int showNode(const char *uuid, const char *cluster, unsigned short port, const unsigned *links, int count);
void hideNode(void);
int isShown(void);
int wasCopied(void);                    /* another machine is known by the same UUID, as after a disk was copied; says so once */
int watchBonjour(fd_set *set);          /* puts its sockets in; the highest */
void heedBonjour(fd_set *set);          /* what has come in on them */
