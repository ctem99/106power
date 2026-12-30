/* The names that the Finder of 10.4.6 and 10.5.8 asks of DesktopServicesPriv and 10.6 no longer has (build.sh). In 10.5.8 a program asked
   for the access rights of a file, and an event of its own kind carried them. The library of 10.6 sends no such event: the answer to
   the question is that there are none, and to an event the one 10.5.8 gives for every other kind. */
#include <stdint.h>

int32_t NodeGetAccessRights(void *node) { return -8072; }

int32_t NodeEventGetAccessRights(void *event, uint32_t *rights) {
  if (rights) *rights = 0;
  return -8072;
}
