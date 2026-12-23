#ifndef P29_PAYLOAD_H
#define P29_PAYLOAD_H

/* skiboot include/opal-api.h: the calls' numbers, and what OPAL_REINIT_CPUS is asked for */
#define OPAL_CONSOLE_WRITE              1
#define OPAL_CEC_POWER_DOWN             5
#define OPAL_REINIT_CPUS                70
#define OPAL_REINIT_CPUS_HILE_LE        (1 << 1)

#define SPR_HSPRG0      304
#define SPR_HSPRG1      305
#define SPR_HID0        1008

#define VECTOR_FIRST    0x100
#define VECTOR_END      0x1000
#define VECTOR_SIZE     0x100

/* What an interrupt leaves: r0-r31, then these */
#define FRAME_SRR0      (32 * 8)
#define FRAME_SRR1      (33 * 8)
#define FRAME_LR        (34 * 8)
#define FRAME_CTR       (35 * 8)
#define FRAME_XER       (36 * 8)
#define FRAME_CR        (37 * 8)
#define FRAME_VECTOR    (38 * 8)
#define FRAME_MSR       (39 * 8)        /* the MSR the handler runs with */
#define FRAME_COMMON    (40 * 8)        /* set beforehand: where the vectors go on */
#define FRAME_STACK     (41 * 8)        /* set beforehand: the handler's stack */
#define FRAME_TOC       (42 * 8)        /* set beforehand */
#define FRAME_SIZE      (43 * 8)

#ifndef __ASSEMBLER__
#include <stdint.h>

struct frame {
	uint64_t gpr[32];
	uint64_t srr0, srr1, lr, ctr, xer, cr, vector, msr;
	uint64_t common, stack, toc;
};
_Static_assert(sizeof(struct frame) == FRAME_SIZE, "struct frame and its offsets differ");

int64_t opal_call(uint64_t token, uint64_t a1, uint64_t a2, uint64_t a3);
void take_trap(void);
void exception_common(void);
extern const char vectors_start[], vectors_end[];
#endif

#endif
