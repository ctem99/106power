/* state: what a program finds of its registers on a POWER8 after the kernel or another program has run. PPR (its priority) and
 * AMR (the storage keys it has closed, which a program reaches as SPR 13) beside the floating-point and AltiVec registers.
 *   turns    two processes hand a byte to each other over pipes, 1000 times and back, so that each waits for the other every time.
 *            Each has its own PPR, AMR, FPR 0 to 31 and VR 0 to 31; the first two are read in every round, after its system calls
 *   spin     two processes compute beside each other without a system call, so that the clock switches them; the same registers
 *   key0     AMR written with all ones: key 0, every page's, stays open, the program goes on, its system calls read and write
 *   signal   a handler finds what the program had, and the program has it after the handler
 *   other    a thread's state read and written by another thread (thread_get_state, thread_set_state): it keeps its own
 *   begin    a child after fork has its parent's; a new thread and a program after exec start at medium with every key open
 * The registers are set, used and read by code made at run time, since a 32-bit program's assembler has no 64-bit loads.
 * One line a check: "state: <width> <case> <what>: good" or "BAD", with what was seen. Exits 0 when all are good, 1 when not. */
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>

#define PPR		896
#define UAMR		13		/* AMR for a program */
#define VRSAVE		256
#define LOW		0x0008000000000000ULL	/* PPR's bits 11 to 13: 010 */
#define MEDIUM_LOW	0x000c000000000000ULL	/* 011 */
#define MEDIUM		0x0010000000000000ULL	/* 100 */
#define PRIORITY	0x001c000000000000ULL
#define KEYS_A		0x0fffffffffffffffULL	/* two bits a key, key 0 the first: keys 2 to 31 closed */
#define KEYS_B		0x3000000000000005ULL	/* key 1 closed, stores with keys 30 and 31 */
#define KEYS_ALL	0x3fffffffffffffffULL	/* all but key 0 */

struct state {
	uint64_t ppr, amr;		/* 0 8: what to set */
	uint64_t ppr_other, amr_other;	/* 16 24: the bits that were others in any round */
	uint32_t rounds, left;		/* 32 36 */
	int in, out;			/* 40 44 */
	uint32_t vrsave, pad;		/* 48 */
	char byte[8];			/* 56 */
	uint64_t gpr[18];		/* 64: r14 to r31 of the caller */
	double keep_f[18];		/* 208: f14 to f31 */
	uint64_t f[32], f_found[32];
	uint32_t keep_v[12][4] __attribute__((aligned(16)));	/* v20 to v31 */
	uint32_t v[32][4], v_found[32][4];
} __attribute__((aligned(16)));

static const int width = sizeof(long) * 8;
static const char *which = "";
static int bad;
static char *self;

static int say(int good, const char *format, ...)
{
	va_list list;

	printf("state: %d %s ", width, which);
	va_start(list, format);
	vprintf(format, list);
	va_end(list);
	printf(": %s\n", good ? "good" : "BAD");
	fflush(stdout);
	if (!good)
		bad = 1;
	return good;
}

/* the code */
static uint32_t *code, *at;
#define OFF(field)	((int)offsetof(struct state, field))
static void emit(uint32_t word) { *at++ = word; }
static void d_form(int op, int reg, int base, int off) { emit((uint32_t)op << 26 | reg << 21 | base << 16 | (off & 0xffff)); }
static void li(int reg, int value) { d_form(14, reg, 0, value); }
static void addi(int reg, int base, int value) { d_form(14, reg, base, value); }
static void lwz(int reg, int off) { d_form(32, reg, 31, off); }
static void stw(int reg, int off) { d_form(36, reg, 31, off); }
static void ld(int reg, int base, int off) { d_form(58, reg, base, off); }
static void std(int reg, int base, int off) { d_form(62, reg, base, off); }
static void lfd(int reg, int off) { d_form(50, reg, 31, off); }
static void stfd(int reg, int off) { d_form(54, reg, 31, off); }
static void lvx(int reg, int off) { li(4, off); emit(0x7c0000ce | reg << 21 | 31 << 16 | 4 << 11); }
static void stvx(int reg, int off) { li(4, off); emit(0x7c0001ce | reg << 21 | 31 << 16 | 4 << 11); }
static uint32_t spr(int n) { return (n & 31) << 16 | n >> 5 << 11; }
static void mfspr(int reg, int n) { emit(0x7c0002a6 | reg << 21 | spr(n)); }
static void mtspr(int n, int reg) { emit(0x7c0003a6 | reg << 21 | spr(n)); }
static void bne(uint32_t *to) { emit(0x40820000 | ((to - at) * 4 & 0xfffc)); }
static void b(uint32_t *to) { emit(0x48000000 | ((to - at) * 4 & 0x3fffffc)); }

/* a system call on one byte; the instruction behind sc is that of an error, a good one goes on behind it */
static void one_byte(int call, int fd, uint32_t *failed)
{
	li(0, call);
	lwz(3, fd);
	addi(4, 31, OFF(byte));
	li(5, 1);
	emit(0x44000002);			/* sc */
	b(failed);
}

enum { WRITES_FIRST, READS_FIRST, NO_CALLS };

/* makes the code: f(struct state *) sets the registers, does its rounds, stores what it finds */
static void (*make(int kind))(struct state *)
{
	uint32_t *begin = at, *enter, *end, *loop;
	int i;

	/* the end first, so that every branch to it goes back */
	enter = at++;				/* b over it */
	end = at;
	stw(27, OFF(left));
	std(26, 31, OFF(ppr_other));
	std(25, 31, OFF(amr_other));
	for (i = 0; i < 32; i++)
		stfd(i, OFF(f_found) + 8 * i);
	for (i = 0; i < 32; i++)
		stvx(i, OFF(v_found) + 16 * i);
	li(3, 0);
	mtspr(UAMR, 3);
	emit(0x7c421378);			/* or 2,2,2: medium */
	for (i = 14; i < 32; i++)
		lfd(i, OFF(keep_f) + 8 * (i - 14));
	for (i = 20; i < 32; i++)
		lvx(i, OFF(keep_v) + 16 * (i - 20));
	lwz(3, OFF(vrsave));
	mtspr(VRSAVE, 3);
	for (i = 14; i < 32; i++)		/* r31 last */
		ld(i, 31, OFF(gpr) + 8 * (i - 14));
	emit(0x4e800020);			/* blr */

	*enter = 0x48000000 | (at - enter) * 4;
	for (i = 14; i < 32; i++)
		std(i, 3, OFF(gpr) + 8 * (i - 14));
	emit(0x7c7f1b78);			/* mr r31,r3 */
	mfspr(3, VRSAVE);
	stw(3, OFF(vrsave));
	li(3, -1);
	mtspr(VRSAVE, 3);
	for (i = 14; i < 32; i++)
		stfd(i, OFF(keep_f) + 8 * (i - 14));
	for (i = 20; i < 32; i++)
		stvx(i, OFF(keep_v) + 16 * (i - 20));
	for (i = 0; i < 32; i++)
		lfd(i, OFF(f) + 8 * i);
	for (i = 0; i < 32; i++)
		lvx(i, OFF(v) + 16 * i);
	lwz(27, OFF(rounds));
	ld(29, 31, OFF(ppr));
	ld(28, 31, OFF(amr));
	li(26, 0);
	li(25, 0);
	mtspr(PPR, 29);
	mtspr(UAMR, 28);
	loop = at;
	if (kind == WRITES_FIRST)
		one_byte(SYS_write, OFF(out), end);
	if (kind != NO_CALLS)
		one_byte(SYS_read, OFF(in), end);
	if (kind == READS_FIRST)
		one_byte(SYS_write, OFF(out), end);
	mfspr(3, PPR);
	mfspr(4, UAMR);
	emit(0x7c63ea78);			/* xor r3,r3,r29 */
	emit(0x7c84e278);			/* xor r4,r4,r28 */
	emit(0x7f5a1b78);			/* or r26,r26,r3 */
	emit(0x7f392378);			/* or r25,r25,r4 */
	emit(0xfc000090);			/* fmr f0,f0, so that the unit is used after every switch */
	emit(0x10000484);			/* vor v0,v0,v0 */
	emit(0x377bffff);			/* addic. r27,r27,-1 */
	bne(loop);
	b(end);
	sys_icache_invalidate(begin, (at - begin) * 4);
	return (void (*)(struct state *))(uintptr_t)begin;
}

static void fill(struct state *s, int who)
{
	int i, j;

	memset(s, 0, sizeof *s);
	s->ppr = who ? MEDIUM_LOW : LOW;
	s->amr = who ? KEYS_B : KEYS_A;
	for (i = 0; i < 32; i++) {
		s->f[i] = 0x4000000000000000ULL + ((uint64_t)(who + 1) << 40) + i;	/* a normal number */
		for (j = 0; j < 4; j++)
			s->v[i][j] = (who + 1) << 24 | i << 8 | j;
	}
}

static int switches(void)
{
	task_events_info_data_t events;
	mach_msg_type_number_t count = TASK_EVENTS_INFO_COUNT;

	return task_info(mach_task_self(), TASK_EVENTS_INFO, (task_info_t)&events, &count) == KERN_SUCCESS ? events.csw : -1;
}

/* the checks of one process of a pair */
static void judge(struct state *s, int who, int least)
{
	int i, f = 0, v = 0, csw = switches();

	for (i = 0; i < 32; i++) {
		f += s->f[i] == s->f_found[i];
		v += !memcmp(s->v[i], s->v_found[i], 16);
	}
	say(s->left == 0 && csw >= least, "%c went %u of %u rounds, switched at least %d times (%d)", 'A' + who, s->rounds - s->left,
	    s->rounds, least, least > csw ? csw : least);
	say(!(s->ppr_other & PRIORITY), "%c PPR %016llx, bits that were others: %016llx", 'A' + who, s->ppr, s->ppr_other);
	say(!s->amr_other, "%c AMR %016llx, bits that were others: %016llx", 'A' + who, s->amr, s->amr_other);
	say(f == 32, "%c %d of 32 FPRs its own", 'A' + who, f);
	say(v == 32, "%c %d of 32 VRs its own", 'A' + who, v);
}

static struct state states[2];

static void pair(int calls, int rounds, int least)
{
	int ab[2], ba[2], who, status;
	pid_t child[2];

	if (pipe(ab) || pipe(ba))
		exit(2);
	for (who = 0; who < 2; who++)
		if (!(child[who] = fork())) {
			struct state *s = &states[who];

			fill(s, who);
			s->rounds = rounds;
			s->in = who ? ab[0] : ba[0];
			s->out = who ? ba[1] : ab[1];
			close(who ? ab[1] : ba[1]);		/* so that the end of one is the end of the other */
			close(who ? ba[0] : ab[0]);
			make(calls ? who ? READS_FIRST : WRITES_FIRST : NO_CALLS)(s);
			close(s->in);
			close(s->out);
			judge(s, who, least);
			_exit(bad);
		}
	close(ab[0]); close(ab[1]); close(ba[0]); close(ba[1]);
	for (who = 0; who < 2; who++)
		if (waitpid(child[who], &status, 0) != child[who] || status)
			bad = 1;
}

/* small pieces: read and write the two registers from C */
static void (*get_code)(uint64_t *), (*set_code)(const uint64_t *);

static void make_small(void)
{
	get_code = (void (*)(uint64_t *))(uintptr_t)at;
	mfspr(4, PPR); std(4, 3, 0);
	mfspr(4, UAMR); std(4, 3, 8);
	emit(0x4e800020);
	set_code = (void (*)(const uint64_t *))(uintptr_t)at;
	ld(4, 3, 0); mtspr(PPR, 4);
	ld(4, 3, 8); mtspr(UAMR, 4);
	emit(0x4e800020);
	sys_icache_invalidate(code, (at - code) * 4);
}
static void set(uint64_t ppr, uint64_t amr) { uint64_t two[2]; two[0] = ppr; two[1] = amr; set_code(two); }
static int has(const uint64_t *two, uint64_t ppr, uint64_t amr) { return (two[0] & PRIORITY) == ppr && two[1] == amr; }

static uint64_t in_handler[2];
static void handler(int number) { (void)number; get_code(in_handler); }

static uint64_t in_thread[2], after[2];
static volatile int ready, go;
static void *fresh(void *unused) { get_code(in_thread); return unused; }
static void *waits(void *unused)
{
	set(LOW, KEYS_A);
	ready = 1;
	while (!go)
		;
	get_code(after);
	set(MEDIUM, 0);
	return unused;
}

int main(int count, char **args)
{
	uint64_t now[2];
	char text[64];
	int ends[2], status;
	pthread_t thread;
	pid_t child;

	self = args[0];
	code = at = mmap(0, 65536, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
	if (code == MAP_FAILED)
		return 2;
	make_small();
	which = "begin";
	if (count > 1) {			/* the program that begin starts */
		get_code(now);
		say(has(now, MEDIUM, 0), "a program after exec has PPR %016llx AMR %016llx", now[0], now[1]);
		return bad;
	}

	which = "turns";
	pair(1, 1000, 1000);
	which = "spin";
	pair(0, 1000000, 10);

	which = "key0";
	set(MEDIUM, ~0ULL);
	get_code(now);
	say(now[1] == KEYS_ALL, "AMR of all ones becomes %016llx", now[1]);
	memset(text, 0, sizeof text);
	status = pipe(ends) == 0 && write(ends[1], "through", 7) == 7 && read(ends[0], text, sizeof text) == 7 && !strcmp(text, "through");
	set(MEDIUM, 0);
	say(status, "a pipe carries seven bytes with every other key closed");

	which = "signal";
	signal(SIGUSR1, handler);
	set(LOW, KEYS_B);
	raise(SIGUSR1);
	get_code(now);
	set(MEDIUM, 0);
	say(has(in_handler, LOW, KEYS_B), "the handler has PPR %016llx AMR %016llx", in_handler[0], in_handler[1]);
	say(has(now, LOW, KEYS_B), "the program behind it has PPR %016llx AMR %016llx", now[0], now[1]);

	which = "other";
	if (pthread_create(&thread, 0, waits, 0))
		return 2;
	while (!ready)
		usleep(1000);
	{
		thread_act_t port = pthread_mach_thread_np(thread);
#ifdef __ppc64__
		ppc_thread_state64_t regs;
		mach_msg_type_number_t size = PPC_THREAD_STATE64_COUNT;
		int flavor = PPC_THREAD_STATE64;
#else
		ppc_thread_state_t regs;
		mach_msg_type_number_t size = PPC_THREAD_STATE_COUNT;
		int flavor = PPC_THREAD_STATE;
#endif
		status = thread_suspend(port) || thread_get_state(port, flavor, (thread_state_t)&regs, &size)
		    || thread_set_state(port, flavor, (thread_state_t)&regs, size) || thread_resume(port);
	}
	go = 1;
	pthread_join(thread, 0);
	say(!status && has(after, LOW, KEYS_A), "the thread has PPR %016llx AMR %016llx, calls %s", after[0], after[1], status ? "failed" : "went");

	which = "begin";
	set(LOW, KEYS_A);
	status = pthread_create(&thread, 0, fresh, 0);
	set(MEDIUM, 0);
	if (status)
		return 2;
	pthread_join(thread, 0);
	say(has(in_thread, MEDIUM, 0), "a new thread has PPR %016llx AMR %016llx", in_thread[0], in_thread[1]);
	set(LOW, KEYS_A);
	if (!(child = fork())) {
		get_code(now);
		set(MEDIUM, 0);
		say(has(now, LOW, KEYS_A), "a child after fork has PPR %016llx AMR %016llx", now[0], now[1]);
		set(LOW, KEYS_A);
		execl(self, self, "begun", (char *)0);
		_exit(2);
	}
	set(MEDIUM, 0);
	if (waitpid(child, &status, 0) != child || status)
		bad = 1;
	printf("state: %d over\n", width);
	return bad;
}
