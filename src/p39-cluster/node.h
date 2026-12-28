/* The core of a node: what two nodes say to each other (PROTOCOL.md), and the list of the nodes with their last figures. Plain C for POSIX systems;
 * what differs from system to system is asked of the functions at the end, which the program around it brings. */
#include "plist.h"
#include <sys/socket.h>

/* Start. <memory> is the file that keeps this node's UUID and what is known of the others, <fresh> a UUID for a node that has none yet. */
void startNode(const char *cluster, const char *clusterUUID, const char *key, const char *memory, const char *fresh);
int listenForNodes(unsigned short *port);                       /* a socket for IPv6 and IPv4; the port in the order of the network */
int listenHere(const char *path);                               /* a socket for this machine's programs */
void answerNode(int s);                                         /* a connection taken from either: answered in a thread of its own, then closed */
void answerHere(int s, int root);
void haveProblem(const char *why);                              /* no node, and why: what answerHere says then; NULL: no cluster is named */

void addLink(const char *uuid, unsigned link);                  /* a node was found over a port of this machine, given by its index */
void removeLink(const char *uuid, unsigned link);
void renameNode(const char *uuid);                              /* this node gets another UUID */
void ownUUID(char uuid[37]);
int isLeaving(void);                                            /* it was taken out: it must no more be found */
void saveNodes(void);
double seconds(void);                                           /* that go on evenly when the clock is set */

/* ---- brought by the program around it */
value *systemFigures(void);                                     /* this machine's: PROTOCOL.md, without UUID, ClusterName and Abilities */
int systemFind(const char *uuid, unsigned link, struct sockaddr_storage *at);  /* where the node answers on that link; 0: not found, or of another cluster */
