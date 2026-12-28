#include <sys/socket.h>

NSArray *describePorts(NSArray *ports);                 /* the list Interfaces of PROTOCOL.md */
NSString *textOf(const struct sockaddr *address);       /* without the port of the link */
