/*
 * Read before macho-to-xcoff.c of BootX-81 (cc -include, src/p2-snowleopard/bootx.sh), so that the tool builds and works on a
 * Mac of today without a change to its source. It takes long for 32 bits wide, and swaps the bytes of a big-endian file only
 * where __i386__ is defined: here long is int in it, and __i386__ defined, once the system's headers have been read as they are.
 */
#define __srr0 srr0 /* as macho-to-xcoff.c has it, before the headers */
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <string.h>
#include <mach-o/loader.h>
#include <mach/thread_status.h>
#include <mach/ppc/thread_status.h> /* of cctools: the SDK of today has none */

#define long int
#ifndef __i386__
#define __i386__ 1
#endif
