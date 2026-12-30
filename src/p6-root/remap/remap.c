/* usage: remap ROUNDS PROCESSES: whether an address still shows a page that is gone. ROUNDS may be a time, 5s: then each process
 * goes round until 5 seconds are over, and the last line says how many rounds that were in a second.
 *
 * Each process, in an address space of its own, goes ROUNDS times over the same addresses: it maps fresh memory, which has to
 * read as zero, writes a word of this round and page into each page and reads it back, unmaps it, and maps the pages of a file
 * there, first those of one file, then those of the other, which have to show that file. Then the pages are made read-only and
 * written: the write has to be refused. A translation that a processor keeps after the kernel took it back shows the page that
 * was there before, or lets the write through. All processes run at once, so that a page one gives back is used by the next,
 * and each reads its words again after the others had the processor.
 *
 * Says when all processes run, prints one line for each fault, eight at most for a process, and the sum; ends with 0 when nothing old was seen, 1 when
 * something was, 2 when a call failed. */
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define PAGE 4096
#define PAGES 24
#define FILES 2

/* the lowest one in a segment, and one in the last page of a segment and the first ones of the next */
static char *const place[] = { (char *)0x20000000, (char *)0x4FFFF000, (char *)0x77654000 };

static sigjmp_buf refused;
static int faults, me;

static void on_signal(int number)
{
	(void)number;
	siglongjmp(refused, 1);
}

static void must(int good, const char *what)
{
	if (!good) {
		perror(what);
		exit(2);
	}
}

static void fault(unsigned round, volatile unsigned *at, unsigned seen, unsigned right, const char *what)
{
	if (++faults <= 8)
		printf("process %d, round %u, %p: %s: %08x, not %08x\n", me, round, (void *)at, what, seen, right);
}

static unsigned word(unsigned round, int page)
{
	return 0x80000000u | (unsigned)me << 24 | (round & 0xFFFF) << 8 | page;
}

static unsigned in_file(int file, int page)
{
	return 0x40000000u | file << 8 | page;
}

static volatile unsigned *at(char *base, int page)
{
	return (volatile unsigned *)(base + page * PAGE + page * 64);
}

static void once(unsigned round, char *base, const int *file)
{
	int page, f;
	unsigned seen;

	must(mmap(base, PAGES * PAGE, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_FIXED, -1, 0) == base, "mmap");
	for (page = 0; page < PAGES; page++) {
		if ((seen = *at(base, page)) != 0)
			fault(round, at(base, page), seen, 0, "fresh memory");
		*at(base, page) = word(round, page);
	}
	if (round % 16 == 0)
		usleep(1);
	for (page = 0; page < PAGES; page++)
		if ((seen = *at(base, page)) != word(round, page))
			fault(round, at(base, page), seen, word(round, page), "a word just written");
	must(munmap(base, PAGES * PAGE) == 0, "munmap");

	for (f = 0; f < FILES; f++) {
		must(mmap(base, PAGES * PAGE, PROT_READ, MAP_SHARED | MAP_FIXED, file[f], 0) == base, "mmap of a file");
		for (page = 0; page < PAGES; page++)
			if ((seen = *at(base, page)) != in_file(f, page))
				fault(round, at(base, page), seen, in_file(f, page), "a page of a file");
		must(munmap(base, PAGES * PAGE) == 0, "munmap of a file");
	}

	must(mmap(base, PAGE, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_FIXED, -1, 0) == base, "mmap");
	*at(base, 0) = word(round, 0);
	must(mprotect(base, PAGE, PROT_READ) == 0, "mprotect");
	if (sigsetjmp(refused, 1) == 0) {
		*at(base, 0) = ~0u;
		fault(round, at(base, 0), *at(base, 0), word(round, 0), "written although read-only");
	}
	if ((seen = *at(base, 0)) != word(round, 0))
		fault(round, at(base, 0), seen, word(round, 0), "a read-only word");
	must(munmap(base, PAGE) == 0, "munmap");
}

int main(int argc, char **argv)
{
	unsigned rounds, round, seconds = 0;
	volatile unsigned *done;
	unsigned long long sum = 0;
	struct timeval start, end;
	double took;
	char *rest;
	int processes, status, worst = 0, file[FILES], f, page;
	char name[32];
	unsigned block[PAGE / sizeof(unsigned)];

	if (argc != 3 || (rounds = strtoul(argv[1], &rest, 10)) < 1 || (*rest && strcmp(rest, "s")) || (processes = atoi(argv[2])) < 1 ||
	    processes > 127) {
		fprintf(stderr, "usage: remap ROUNDS|SECONDSs PROCESSES (127 at most)\n");
		return 2;
	}
	if (*rest) {
		seconds = rounds;
		rounds = ~0u;
	}
	/* a cache line of 128 bytes for each process */
	done = mmap(NULL, 128 * 128, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
	must(done != MAP_FAILED, "mmap of the counts");
	/* the root may be read-only, so the files are shared memory without a name */
	for (f = 0; f < FILES; f++) {
		char *whole;

		snprintf(name, sizeof name, "/remap.%d.%d", (int)getpid(), f);
		must((file[f] = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600)) >= 0, "shm_open");
		must(shm_unlink(name) == 0, "shm_unlink");
		must(ftruncate(file[f], PAGES * PAGE) == 0, "ftruncate");
		whole = mmap(NULL, PAGES * PAGE, PROT_READ | PROT_WRITE, MAP_SHARED, file[f], 0);
		must(whole != MAP_FAILED, "mmap of a whole file");
		for (page = 0; page < PAGES; page++) {
			memset(block, 0, sizeof block);
			block[page * 64 / sizeof(unsigned)] = in_file(f, page);
			memcpy(whole + page * PAGE, block, PAGE);
		}
		must(munmap(whole, PAGES * PAGE) == 0, "munmap of a whole file");
	}
	fflush(stdout);
	gettimeofday(&start, NULL);
	for (me = 1; me <= processes; me++) {
		pid_t child = fork();

		must(child >= 0, "fork");
		if (child != 0)
			continue;
		signal(SIGBUS, on_signal);
		signal(SIGSEGV, on_signal);
		for (round = 0; round < rounds; round++) {
			once(round, place[round % (sizeof place / sizeof place[0])], file);
			done[me * 32] = round + 1;
			if (seconds) {
				gettimeofday(&end, NULL);
				if (end.tv_sec - start.tv_sec - (end.tv_usec < start.tv_usec) >= (long)seconds)
					break;
			}
		}
		if (faults > 0)
			printf("process %d: %d old contents\n", me, faults);
		fflush(stdout);
		_exit(faults > 0);
	}
	printf("%d processes run\n", processes);
	fflush(stdout);
	while (wait(&status) > 0) {
		int code = WIFEXITED(status) ? WEXITSTATUS(status) : 2;

		if (code > worst)
			worst = code;
	}
	gettimeofday(&end, NULL);
	took = end.tv_sec - start.tv_sec + (end.tv_usec - start.tv_usec) / 1e6;
	for (me = 1; me <= processes; me++)
		sum += done[me * 32];
	if (seconds)
		printf("%d processes, %.0f rounds/s: ", processes, sum / took);
	else
		printf("%d processes, %u rounds each: ", processes, rounds);
	printf("%s\n", worst == 0 ? "no old contents" : worst == 1 ? "OLD CONTENTS" : "a process did not come to its end");
	return worst;
}
