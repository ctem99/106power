/*
 * What the unwinder does with a frame that has no unwind data, for ppc64: the stack ends there.
 *
 * The compiler's own version (gcc-5646, gcc/config/rs6000/darwin-fallback.c) is for the frame of a signal handler and reads all registers
 * from r13 on. In 64-bit programs r13 belongs to the system and no function saves it, so that version faults at every such frame. The
 * libgcc of 10.5.8 leaves the file out for ppc64 (#ifdef __ppc__ around it).
 */
#include <stdbool.h>

struct _Unwind_Context;

__attribute__((visibility("hidden"))) bool
_Unwind_fallback_frame_state_for(struct _Unwind_Context *context, void *state)
{
	(void)context;
	(void)state;
	return false;
}
