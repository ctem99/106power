/* faults: where a refused access to memory ends, step by step, with a clock beside each step. On an S822 (2026-12-30, 160 processors) a 32-bit
 * dcbz ("fault") and remap stood still where they write into a page without write access; both run through under QEMU, and so did the 64-bit dcbz
 * on the machine. Each step runs in a child, so that one that does not end does not stop the others:
 *   jump      siglongjmp out of a handler, without a fault
 *   read      a load from no page
 *   none      a store into no page
 *   first     a store into a page that was read-only from its first mapping on, after a load from it
 *   changed   a store into a page that was written and then made read-only
 *   stay      the same, and the handler goes back to the store five times before it leaves
 * A step says "good" with the signal, DSISR, DAR and the instruction's address. One that has not ended after 5 s says how often its handler has
 * run and where the program is: at the store with no run of the handler, the kernel gives the store back each time; with many runs the
 * program and its handler go round. Exits 0 when all are good, 1 when not. */
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ucontext.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef __ppc64__
#define WIDTH 64
#else
#define WIDTH 32
#endif

static sigjmp_buf back;
static volatile int runs, times = 1, number;
static volatile unsigned long dsisr, dar, at, state;
static const char *step;

static void caught(int s, siginfo_t *info, void *context)
{
	ucontext_t *u = context;

	(void)info;
	number = s, dsisr = u->uc_mcontext->__es.__dsisr, dar = u->uc_mcontext->__es.__dar;
	at = u->uc_mcontext->__ss.__srr0, state = u->uc_mcontext->__ss.__srr1;
	if (++runs >= times)
		siglongjmp(back, 1);
}

static void late(int s, siginfo_t *info, void *context)
{
	ucontext_t *u = context;
	char text[300];

	(void)s, (void)info;
	snprintf(text, sizeof text, "faults: %d %s: BAD, not over after 5 s, %d runs of the handler; the program is at %lx, MSR %lx; the last fault: "
		"signal %d, DSISR %lx, DAR %lx, at %lx\n", WIDTH, step, runs, (unsigned long)u->uc_mcontext->__ss.__srr0,
		(unsigned long)u->uc_mcontext->__ss.__srr1, number, dsisr, dar, at);
	write(1, text, strlen(text));
	_exit(1);
}

static int child(void)
{
	struct sigaction action;
	volatile unsigned *page = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0), seen = 0;

	memset(&action, 0, sizeof action);
	action.sa_flags = SA_SIGINFO;
	action.sa_sigaction = caught;
	sigaction(SIGSEGV, &action, 0), sigaction(SIGBUS, &action, 0), sigaction(SIGUSR1, &action, 0);
	action.sa_sigaction = late;
	sigaction(SIGALRM, &action, 0);
	alarm(5);
	if (page == MAP_FAILED)
		return 1;
	if (!sigsetjmp(back, 1)) {
		if (!strcmp(step, "jump")) {
			raise(SIGUSR1);
		} else if (!strcmp(step, "read") || !strcmp(step, "none")) {
			munmap((void *)page, 4096);
			if (step[0] == 'r')
				seen = page[8];
			else
				page[8] = 1;
		} else if (!strcmp(step, "first")) {
			munmap((void *)page, 4096);
			page = mmap((void *)page, 4096, PROT_READ, MAP_ANON | MAP_PRIVATE | MAP_FIXED, -1, 0);
			seen = page[8];
			page[8] = 1;
		} else {
			page[8] = 1;
			mprotect((void *)page, 4096, PROT_READ);
			times = step[0] == 's' ? 5 : 1;
			page[8] = 2;
		}
		printf("faults: %d %s: BAD, it went on (%u)\n", WIDTH, step, seen);
		return 1;
	}
	alarm(0);
	printf("faults: %d %s: good, signal %d, DSISR %lx, DAR %lx, page %lx, at %lx, MSR %lx, %d runs of the handler\n", WIDTH, step, number, dsisr,
		dar, (unsigned long)page, at, state, runs);
	return 0;
}

int main(void)
{
	static const char *const steps[] = { "jump", "read", "none", "first", "changed", "stay" };
	int i, status, bad = 0;

	for (i = 0; i < (int)(sizeof steps / sizeof steps[0]); i++) {
		step = steps[i];
		if (!fork()) {
			status = child();
			fflush(stdout);
			_exit(status);
		}
		wait(&status);
		if (!WIFEXITED(status) || WEXITSTATUS(status))
			bad = 1;
		if (WIFSIGNALED(status))
			printf("faults: %d %s: BAD, ended by signal %d\n", WIDTH, step, WTERMSIG(status));
		fflush(stdout);
	}
	return bad;
}
