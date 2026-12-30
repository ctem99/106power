/* dcbz <case> ...: what a program's 32-byte dcbz does, for a processor whose dcbz clears 128 bytes. The cases:
 *   clear    each of the four places in a 128-byte line, with ra 0 and with a register, at the start of its block and inside it:
 *            says which bytes of a patterned buffer were cleared, good when they are the block's 32; dcbzl clears the line's 128
 *   fault    into a page without write access and into no page: the signal, its code and its address are those of an stw there,
 *            and nothing is cleared
 *   made     code written at run time: into a page mapped for everything, rewritten and run again; into a page made executable
 *            afterwards, and there by vm_write; into a page held by mlock; from a page that stores into itself; run by one thread while another writes beside it
 *   file     after the code ran its file, read and mapped, has the true words, and so has a debugger's vm_read of the page; a page of the
 *            file thrown out of memory and read in again runs right
 *   shared   a child after fork runs the parent's code, writes into its own copy of that page and runs it again; the parent goes on
 * One line a check: "dcbz: <width> <case> <what>: good" or "BAD", with what was seen. Exits 0 when all are good, 1 when not. */
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/ucontext.h>
#include <sys/wait.h>
#include <unistd.h>
#include <mach/mach.h>

#define BLR		0x4e800020u
#define DCBZ_0_R3	0x7c001fecu	/* dcbz 0,r3 */
#define DCBZ_MASK	0xffe007ffu
#define DCBZ		0x7c0007ecu
#define REPLACED	0x140007ecu	/* what the kernel puts there for its own use: nobody but the processor may see it */

/* the forms, as words, so that no assembler chooses another */
__asm__(".text\n\t.align 12\n"
	".globl _run_ra0\n_run_ra0:\n\t.long 0x7c001fec\n\tblr\n"	/* dcbz  0,r3 */
	".globl _run_ra\n_run_ra:\n\t.long 0x7c0327ec\n\tblr\n"		/* dcbz  r3,r4 */
	".globl _run_long\n_run_long:\n\t.long 0x7c201fec\n\tblr\n"	/* dcbzl 0,r3 */
	".globl _run_store\n_run_store:\n\tstw r3,0(r3)\n\tblr\n"
	"\t.align 12\n");
extern void run_ra0(void *), run_ra(long, void *), run_long(void *), run_store(void *);

static const int width = sizeof(long) * 8;
static int bad;
static unsigned char room[1024];
static unsigned char *line;		/* 128-byte aligned, with room before and behind */
static const char *which;

static int say(int good, const char *format, ...)
{
	va_list list;

	printf("dcbz: %d %s ", width, which);
	va_start(list, format);
	vprintf(format, list);
	va_end(list);
	printf(": %s\n", good ? "good" : "BAD");
	fflush(stdout);
	if (!good)
		bad = 1;
	return good;
}

static void pattern(void)
{
	unsigned i;

	for (i = 0; i < sizeof room; i++)
		room[i] = i % 251 + 1;
}

/* the first and the last cleared byte, from the line's start; 1 when all between them are and no other */
static int cleared(int *first, int *last)
{
	int i, n = 0, from = room - line;

	*first = *last = 0;
	for (i = 0; i < (int)sizeof room; i++)
		if (room[i] != i % 251 + 1) {
			if (room[i])
				return 0;
			if (!n++)
				*first = from + i;
			*last = from + i;
		}
	return n && *last - *first + 1 == n;
}

static int right(int place)
{
	int first, last;

	return cleared(&first, &last) && first == place * 32 && last == first + 31;
}

static void sync_code(void *p, int bytes)
{
	int i;

	for (i = 0; i < bytes; i += 32)
		__asm__ volatile("dcbst 0,%0\n\tsync\n\ticbi 0,%0" : : "b" ((char *)p + i));
	__asm__ volatile("sync\n\tisync");
}

static void clear(void)
{
	int form, place, inside, first, last, one;

	for (form = 0; form < 2; form++)
		for (place = 0; place < 4; place++)
			for (inside = 0; inside < 32; inside += 29) {
				pattern();
				if (form)
					run_ra(place * 32 + inside, line);
				else
					run_ra0(line + place * 32 + inside);
				one = cleared(&first, &last);
				say(one && first == place * 32 && last == first + 31, "%s at %d clears %d to %d%s", form ? "ra" : "ra0",
				    place * 32 + inside, first, last, one ? "" : " with gaps");
			}
	pattern();
	run_long(line + 40);
	one = cleared(&first, &last);
	say(one && first == 0 && last == 127, "dcbzl at 40 clears %d to %d", first, last);
}

static sigjmp_buf back;
static struct { int number, code; void *address; unsigned long dar; } got;

static void caught(int number, siginfo_t *info, void *context)
{
	got.number = number;
	got.code = info->si_code;
	got.address = info->si_addr;
	if (width == 64)
		got.dar = ((ucontext64_t *)context)->uc_mcontext64->__es.__dar;
	else
		got.dar = ((ucontext_t *)context)->uc_mcontext->__es.__dar;
	siglongjmp(back, 1);
}

static void refused(const char *what, unsigned char *at, int readable)
{
	struct sigaction action;
	int first[2], i, form, touched;

	memset(&action, 0, sizeof action);
	action.sa_sigaction = caught;
	action.sa_flags = SA_SIGINFO;
	sigaction(SIGSEGV, &action, 0);
	sigaction(SIGBUS, &action, 0);
	memset(&got, 0, sizeof got);
	if (!sigsetjmp(back, 1))
		run_store(at);
	first[0] = got.number, first[1] = got.code;
	say(got.number && got.dar == (unsigned long)at, "%s: stw gives signal %d, code %d, at +%ld", what, got.number, got.code,
	    (long)(got.dar - (unsigned long)at));
	for (form = 0; form < 2; form++) {
		void *stored = got.address;

		memset(&got, 0, sizeof got);
		if (!sigsetjmp(back, 1)) {
			if (form)
				run_ra(64, at - 64);
			else
				run_ra0(at);
		}
		for (touched = i = 0; readable && i < 4096; i++)
			touched += ((unsigned char *)((unsigned long)at & -4096UL))[i] != 0x5a;
		say(got.number == first[0] && got.code == first[1] && got.dar == (unsigned long)at &&
		    (form || (got.address == stored || width == 32)) && !touched,
		    "%s: dcbz %s gives signal %d, code %d, at +%ld, %d bytes changed", what, form ? "ra" : "ra0", got.number, got.code,
		    (long)(got.dar - (unsigned long)at), touched);
	}
}

static void fault(void)
{
	unsigned char *page = mmap(0, 3 * 4096, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);

	if (page == MAP_FAILED || memset(page, 0x5a, 3 * 4096) != page || mprotect(page + 4096, 4096, PROT_READ) || munmap(page + 8192, 4096)) {
		say(0, "no pages");
		return;
	}
	refused("page without write access", page + 4096 + 32, 1);
	refused("no page", page + 8192 + 96, 0);
	/* the page is writable again and the instruction goes on */
	mprotect(page + 4096, 4096, PROT_READ | PROT_WRITE);
	run_ra0(page + 4096 + 32);
	say(page[4096 + 31] == 0x5a && !page[4096 + 32] && !page[4096 + 63] && page[4096 + 64] == 0x5a, "then with write access");
}

typedef int (*code)(void *);
static volatile int stop;
static volatile unsigned beside;

static void *writer(void *word)
{
	while (!stop) {
		++*(volatile unsigned *)word;
		beside++;
	}
	return 0;
}

static int runs(void);

static void made(void)
{
	unsigned *page = mmap(0, 4 * 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
	unsigned *later = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
	int i, good, answer;
	pthread_t thread;

	if (page == MAP_FAILED || later == MAP_FAILED) {
		say(0, "no pages");
		return;
	}
	page[0] = DCBZ_0_R3, page[1] = BLR;
	sync_code(page, 8);
	pattern(), ((code)page)(line + 64);
	say(right(2), "in a page for everything");
	page[0] = 0x38600007;			/* li r3,7 */
	sync_code(page, 8);
	answer = ((code)page)(line);
	say(answer == 7, "other code in its place gives %d", answer);
	for (good = i = 0; i < 100; i++) {	/* the place moves, so an old copy of the page would show */
		page[i] = 0x60000000, page[i + 1] = DCBZ_0_R3, page[i + 2] = BLR;
		sync_code(page, 4096);
		pattern(), ((code)page)(line + i % 4 * 32);
		good += right(i % 4);
	}
	say(good == 100, "written and run in turn, %d of 100", good);

	later[0] = DCBZ_0_R3, later[1] = BLR;
	sync_code(later, 8);
	mprotect(later, 4096, PROT_READ | PROT_EXEC);
	pattern(), ((code)later)(line + 32);
	say(right(1), "in a page made executable afterwards");

	{					/* as a debugger writes it */
		unsigned patch[3] = { 0x60000000, DCBZ_0_R3, BLR };
		vm_address_t at = (vm_address_t)later;

		if (vm_protect(mach_task_self(), at, 4096, FALSE, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY) != KERN_SUCCESS ||
		    vm_write(mach_task_self(), at, (vm_offset_t)patch, sizeof patch) != KERN_SUCCESS ||
		    vm_protect(mach_task_self(), at, 4096, FALSE, VM_PROT_READ | VM_PROT_EXECUTE) != KERN_SUCCESS)
			say(0, "vm_write");
		sync_code(later, 12);
		pattern(), ((code)later)(line + 96);
		say(right(3), "written there by vm_write");
	}

	answer = mlock(page + 2048 + 1024, 4096);	/* a wired page of the program's own, and its file's */
	page[3072] = DCBZ_0_R3, page[3073] = BLR;
	sync_code(page + 3072, 8);
	pattern(), ((code)(page + 3072))(line + 64);
	good = right(2);
	page[3072] = 0x60000000, page[3073] = DCBZ_0_R3, page[3074] = BLR;
	sync_code(page + 3072, 12);
	pattern(), ((code)(page + 3072))(line);
	good += right(0);
	munlock(page + 3072, 4096);
	pattern(), ((code)(page + 3072))(line + 32);
	good += right(1);
	say(!answer && good == 3, "in a page held by mlock, rewritten, let go, %d of 3", good);
	answer = mlock((void *)((unsigned long)run_ra0 & -4096UL), 4096);
	good = runs();
	munlock((void *)((unsigned long)run_ra0 & -4096UL), 4096);
	good += runs();
	say(!answer && good == 8, "in the file's page held by mlock and let go, %d of 8", good);

	page += 1024;				/* code that stores into its own page, r3 is kept */
	page[0] = 0x7c0802a6;			/* mflr r0 */
	page[1] = 0x429f0005;			/* bcl 20,31,.+4 */
	page[2] = 0x7ca802a6;			/* mflr r5 */
	page[3] = 0x7c0803a6;			/* mtlr r0 */
	page[4] = 0x80850100;			/* lwz r4,256(r5) */
	page[5] = 0x38840001;			/* addi r4,r4,1 */
	page[6] = 0x90850100;			/* stw r4,256(r5) */
	page[7] = DCBZ_0_R3;
	page[8] = BLR;
	sync_code(page, 36);
	for (good = i = 0; i < 1000; i++) {
		if (i < 8 || i > 992)
			pattern();
		((code)page)(line + 96);
		good += right(3);
	}
	say(good == 1000 && page[2 + 64] == 1000, "in a page that stores into itself, %d of 1000, %u stores", good, page[2 + 64]);

	page += 1024;
	page[0] = DCBZ_0_R3, page[1] = BLR;
	sync_code(page, 8);
	pthread_create(&thread, 0, writer, page + 512);
	while (!beside)
		sched_yield();
	for (good = i = 0; i < 2000; i++) {
		pattern(), ((code)page)(line + i % 4 * 32);
		good += right(i % 4);
	}
	stop = 1;
	pthread_join(thread, 0);
	say(good == 2000 && page[512] == beside, "while a thread writes beside it, %d of 2000, its stores all there", good);
}

/* the 32-byte dcbz among some words, and the replaced ones */
static int count(const unsigned *word, size_t words, int *replaced)
{
	int n = 0;

	for (*replaced = 0; words--; word++) {
		n += (*word & DCBZ_MASK) == DCBZ;
		*replaced += (*word & DCBZ_MASK) == REPLACED;
	}
	return n;
}

static void file(const char *path)
{
	const unsigned *here = (const unsigned *)run_ra0;
	int fd = open(path, O_RDONLY), n, m, i;
	struct stat about;
	unsigned *copy, *map;
	size_t at;
	vm_offset_t seen;
	mach_msg_type_number_t size;

	if (fd < 0 || fstat(fd, &about) || !(copy = malloc(about.st_size))) {
		say(0, "cannot read %s", path);
		return;
	}
	pattern(), run_ra0(line), run_ra0(line + 32);
	if (read(fd, copy, about.st_size) != about.st_size) {
		say(0, "short read");
		return;
	}
	n = count(copy, about.st_size / 4, &m);
	say(n >= 2 && !m, "read: %d true words, %d replaced", n, m);
	map = mmap(0, about.st_size, PROT_READ, MAP_FILE | MAP_PRIVATE, fd, 0);
	if (map == MAP_FAILED)
		say(0, "no mapping");
	else
		say(!memcmp(map, copy, about.st_size), "mapped: the same as read");

	if (vm_read(mach_task_self(), (vm_address_t)here & -4096UL, 4096, &seen, &size) == KERN_SUCCESS) {
		n = count((unsigned *)seen, size / 4, &m);
		say(n == 2 && !m, "vm_read of the code: %d true words, %d replaced", n, m);
	} else
		say(0, "vm_read");
	n = count((unsigned *)((unsigned long)here & -4096UL), 1024, &m);
	printf("dcbz: %d file the program itself sees %d true words, %d replaced\n", width, n, m);

	/* the code's page in the file: .align 12 puts it at a page's start in both */
	for (at = 0; at < (size_t)about.st_size / 4; at += 1024)
		if (copy[at] == DCBZ_0_R3 && copy[at + 1] == BLR)
			break;
	map = at < (size_t)about.st_size / 4 ? mmap(0, 4096, PROT_READ | PROT_EXEC, MAP_FILE | MAP_SHARED, fd, at * 4) : MAP_FAILED;
	if (map == MAP_FAILED) {
		say(0, "no mapping of the code");
		return;
	}
	for (n = i = 0; i < 20; i++) {
		pattern(), ((code)map)(line + i % 4 * 32);
		n += right(i % 4);
		if (msync(map, 4096, MS_SYNC | MS_INVALIDATE))
			n = -100;
	}
	say(n == 20, "thrown out and read in again, %d of 20", n);
}

static int runs(void)
{
	int i, n = 0;

	for (i = 0; i < 4; i++) {
		pattern(), run_ra0(line + i * 32);
		n += right(i);
	}
	return n;
}

static void shared(void)
{
	unsigned *page = (unsigned *)((unsigned long)run_ra0 & -4096UL);
	int status = 0, n, round;
	pid_t child;

	for (round = 0; round < 3; round++) {
		n = runs();
		fflush(stdout);
		if (!(child = fork())) {
			if (runs() != 4)
				_exit(1);
			if (vm_protect(mach_task_self(), (vm_address_t)page, 4096, FALSE, VM_PROT_ALL) != KERN_SUCCESS)
				_exit(2);
			page[1000] = 0x12345678;
			if (runs() != 4)
				_exit(3);
			page[0] = 0x60000000, page[1] = DCBZ_0_R3, page[2] = BLR;
			sync_code(page, 12);
			_exit(runs() == 4 && page[1000] == 0x12345678 ? 0 : 4);
		}
		waitpid(child, &status, 0);
		n += runs();
		say(n == 8 && !status && page[1000] != 0x12345678, "round %d: parent %d of 8, child's status %d", round, n, status >> 8);
	}
}

int main(int argc, char **argv)
{
	static char text[4096];

	/* a buffer of stdout's own would be mapped at the first line, into the page "fault" has just given back */
	setvbuf(stdout, text, _IOLBF, sizeof text);
	line = (unsigned char *)(((unsigned long)room + 256 + 127) & -128UL);
	while (*++argv) {
		which = *argv;
		if (!strcmp(which, "clear"))
			clear();
		else if (!strcmp(which, "fault"))
			fault();
		else if (!strcmp(which, "made"))
			made();
		else if (!strcmp(which, "file"))
			file(width == 64 ? "/usr/local/bin/dcbz64" : "/usr/local/bin/dcbz");
		else if (!strcmp(which, "shared"))
			shared();
		else
			return 2;
	}
	return bad;
}
