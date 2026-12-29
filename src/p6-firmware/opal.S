/*
 * P6 firmware layer: OPAL calls from 64-bit mode, made from src/p13-payload/opal.S.
 *
 * The rules of doc/opal-spec.rst lines 146-169: r0 token, r2 OPAL base, r3..r10 arguments, r1 and
 * r13-r31 preserved, r12 scratch, entered in 64-bit HV real mode, big-endian, external interrupts
 * off. The payload never turns on the MMU or external interrupts, so it calls OPAL in the state it
 * runs in. LR, CR and the TOC pointer go to the caller's frame header (ELFv1 slots).
 */
#include "payload.h"

#define OPAL_CALL(name, token)			\
	FUNC_START(name)			\
	li	%r0, token;			\
	b	opal_call_common;		\
	FUNC_END(name)

	.section ".text"
	.align	2
opal_call_common:
	mflr	%r12
	std	%r12, STK_LR(%r1)
	mfcr	%r12
	stw	%r12, STK_CR(%r1)
	std	%r2, STK_TOC(%r1)
	addis	%r11, %r2, p6_opal_entry@toc@ha
	ld	%r11, p6_opal_entry@toc@l(%r11)
	mtctr	%r11
	addis	%r11, %r2, p6_opal_base@toc@ha
	ld	%r2, p6_opal_base@toc@l(%r11)
	bctrl
	ld	%r2, STK_TOC(%r1)
	lwz	%r12, STK_CR(%r1)
	mtcrf	0xff, %r12
	ld	%r12, STK_LR(%r1)
	mtlr	%r12
	blr

/* long opal_console_write(long term, int64_t *length, const char *buffer) */
OPAL_CALL(opal_console_write, OPAL_CONSOLE_WRITE)
/* long opal_cec_power_down(long request) */
OPAL_CALL(opal_cec_power_down, OPAL_CEC_POWER_DOWN)
/* long opal_query_cpu_status(uint64_t server, uint8_t *status) */
OPAL_CALL(opal_query_cpu_status, OPAL_QUERY_CPU_STATUS)
/* long opal_start_cpu(uint64_t server, uint64_t address): MSR = HV | SF there, r3 = the thread's number */
OPAL_CALL(opal_start_cpu, OPAL_START_CPU)
/* long opal_reinit_cpus(uint64_t flags) */
OPAL_CALL(opal_reinit_cpus, OPAL_REINIT_CPUS)
/* long opal_poll_events(uint64_t *events) */
OPAL_CALL(opal_poll_events, OPAL_POLL_EVENTS)
