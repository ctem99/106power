// The front end of the window language of 10.13 to 27: the 21 requests of window27.defs.
#ifndef P48_FRONT27_H
#define P48_FRONT27_H
#include "core.h"
#include <mach/mach.h>
kern_return_t front27_start(mach_port_t ports, mach_port_t *server); // the port that a program finds by the service name
bool front27_answer(mach_msg_header_t *in, mach_msg_header_t *out);  // false: a number the language does not have here
const char *front27_name(mach_msg_id_t number);
void front27_window_changed(struct window *w);                       // its page is written anew
#endif
