/* measure [-s SECONDS] [-r ROWS] [-c CYCLES] [-n NAMES] [NAME ...]: what the kernel's time goes into when many processors ask it at once.
 * measure [-r ROWS] [-c CYCLES] [-n NAMES] -x COMMAND: the same while a command of the shell runs; its answer goes out as it comes.
 *
 * Each test below runs for SECONDS (3) with its number of processes or threads; while it runs every processor is sampled by the kernel
 * (kern.measure_*, osfmk/ppc/measure.h of src/p20-xnu; run by the superuser), and then one line says how much was done and the lines below it
 * where the processors were:
 *
 *   == NAME N: OPS UNIT/s, US us each, user U s, system S s, of T s of P processors; samples K: kernel, user, idle
 *   PERCENT  place+offset  < caller  [lock]          the ROWS (24) most frequent, in percent of the samples in the kernel
 *   mutex, rwlock  COUNT x US us  < caller  [lock]   sleeps on mutexes and read-write locks, by who wanted the lock
 * A lock is named, or [P% ADDRESS of N]: N locks without a name, the most frequent of them with its share.
 *
  * The names come from /usr/local/share/kernel.names or NAMES (src/p20-measure/disk.sh makes it), when its first line is this kernel's kern.version
 * and size; else places are addresses.  NAME: only tests whose name begins so, the number
 * included: "remap", "remap 60".  -l lists them.
 *
 * near: the threads of one core; far: one thread of each core; else the scheduler places them.
 * Ends with 0 when every test ran, 1 when one failed, 2 on usage or when the kernel does not measure. */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define PAGE		4096
static const char *names_file = "/usr/local/share/kernel.names";
#define CPUS		4096

struct measured {			/* osfmk/ppc/measure.h */
	uint64_t	place, caller, lock, ticks;
	uint32_t	count;
	uint16_t	cpu, kind;
};
enum { KERNEL = 1, USER, IDLE, MUTEX, RW };

/* What the processes of a test share */
struct shared {
	volatile int		go, stop, ready, failed;
	volatile uint64_t	done[CPUS][16];			/* A cache line each */
};
static struct shared	*all;
static int				threads_of_core = 8, processors, seconds = 3, rows = 24, cycles, mode = 1;

static double
now(void)
{
	struct timeval t;

	gettimeofday(&t, NULL);
	return t.tv_sec + t.tv_usec / 1e6;
}

static int
get(const char *name)
{
	int value = 0;
	size_t size = sizeof value;

	if (sysctlbyname(name, &value, &size, NULL, 0))
		return -1;
	return value;
}

static int
put(const char *name, int value)
{
	return sysctlbyname(name, NULL, NULL, &value, sizeof value);
}

static void
must(int good, const char *what)
{
	if (good)
		return;
	fprintf(stderr, "measure: %s: %s\n", what, strerror(errno));
	__sync_fetch_and_add(&all->failed, 1);
	_exit(1);
}

/* The work: each does it until all->stop and counts what it did */

static void
null_call(int me, int n)
{
	int i;

	while (!all->stop) {
		for (i = 0; i < 64; i++)
			(void)getppid();
		all->done[me][0] += 64;
	}
}

static void
touch(char *base, size_t size, int me)
{
	size_t at;

	for (at = 0; at < size; at += PAGE)
		base[at] = 1;
	all->done[me][0] += size / PAGE;
}

/* Fresh pages: 1 MB is mapped, written page by page and unmapped; counted by the page */
static void
fault(int me, int n)
{
	size_t size = 1024 * 1024;

	while (!all->stop) {
		char *base = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);

		must(base != MAP_FAILED, "mmap");
		touch(base, size, me);
		must(munmap(base, size) == 0, "munmap");
	}
}

/* The same pages of one file, mapped by all: as the text of a library */
static char		*common;
static int		common_file;
static void
share(int me, int n)
{
	size_t size = 256 * 1024, at;
	volatile char seen;

	while (!all->stop) {
		char *base = mmap(NULL, size, PROT_READ, MAP_SHARED, common_file, 0);

		must(base != MAP_FAILED, "mmap of a file");
		for (at = 0; at < size; at += PAGE)
			seen = base[at];
		all->done[me][0] += size / PAGE;
		must(munmap(base, size) == 0, "munmap of a file");
	}
}

/* One page mapped, written, unmapped */
static void
map(int me, int n)
{
	while (!all->stop) {
		char *base = mmap(NULL, PAGE, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);

		must(base != MAP_FAILED, "mmap");
		base[0] = 1;
		must(munmap(base, PAGE) == 0, "munmap");
		all->done[me][0]++;
	}
}

/* A page's protection taken and given again */
static void
protect(int me, int n)
{
	char *base = mmap(NULL, PAGE, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);

	must(base != MAP_FAILED, "mmap");
	while (!all->stop) {
		base[0] = 1;
		must(mprotect(base, PAGE, PROT_READ) == 0, "mprotect");
		must(mprotect(base, PAGE, PROT_READ | PROT_WRITE) == 0, "mprotect");
		all->done[me][0]++;
	}
}

static void
fork_exit(int me, int n)
{
	int status;

	while (!all->stop) {
		pid_t child = fork();

		must(child >= 0, "fork");
		if (child == 0)
			_exit(0);
		must(waitpid(child, &status, 0) == child && status == 0, "a child's end");
		all->done[me][0]++;
	}
}

/* Two processes pass a word to and fro, through two pipes of their own */
static int	(*pairs)[4];
static void
pass(int me, int n)
{
	int *p = pairs[me / 2], from = me & 1 ? p[0] : p[2], to = me & 1 ? p[3] : p[1], i;
	int word = 0;

	/* the other ends are closed, so that the end of one is seen by the other */
	for (i = 0; i < n / 2; i++) {
		int e;
		for (e = 0; e < 4; e++)
			if (pairs[i][e] != from && pairs[i][e] != to)
				close(pairs[i][e]);
	}
	signal(SIGPIPE, SIG_IGN);
	if (!(me & 1))
		(void)write(to, &word, sizeof word);
	while (read(from, &word, sizeof word) == sizeof word) {
		if (all->stop)
			break;
		word++;
		if (write(to, &word, sizeof word) != sizeof word)
			break;
		all->done[me][0]++;
	}
}

enum { ANYWHERE, NEAR, FAR };
static const struct test {
	const char	*name, *unit;
	void		(*work)(int me, int n);
	short		n, threads, where;	/* n: how many; 0: a processor each; threads: of one process */
	const char	*command;			/* or a program, whose own words say how much */
} tests[] = {
	{ "null", "calls", null_call, 1 },
	{ "null", "calls", null_call, 20 },
	{ "null", "calls", null_call, 0 },
	{ "null near", "calls", null_call, 8, 0, NEAR },
	{ "null far", "calls", null_call, 8, 0, FAR },
	{ "null threads", "calls", null_call, 0, 1 },
	{ "fault", "pages", fault, 1 },
	{ "fault near", "pages", fault, 8, 0, NEAR },
	{ "fault far", "pages", fault, 8, 0, FAR },
	{ "fault", "pages", fault, 20 },
	{ "fault", "pages", fault, 60 },
	{ "fault", "pages", fault, 0 },
	{ "fault threads", "pages", fault, 20, 1 },
	{ "share", "pages", share, 1 },
	{ "share", "pages", share, 60 },
	{ "map", "maps", map, 1 },
	{ "map", "maps", map, 60 },
	{ "protect", "turns", protect, 1 },
	{ "protect", "turns", protect, 60 },
	{ "fork", "children", fork_exit, 1 },
	{ "fork", "children", fork_exit, 20 },
	{ "fork", "children", fork_exit, 60 },
	{ "pass", "words", pass, 2 },
	{ "pass near", "words", pass, 2, 0, NEAR },
	{ "pass far", "words", pass, 2, 0, FAR },
	{ "pass", "words", pass, 40 },
	{ "pass", "words", pass, 0 },
	{ "remap", NULL, NULL, 1, 0, 0, "/usr/local/bin/remap %ds 1" },
	{ "remap", NULL, NULL, 6, 0, 0, "/usr/local/bin/remap %ds 6" },
	{ "remap", NULL, NULL, 20, 0, 0, "/usr/local/bin/remap %ds 20" },
	{ "remap", NULL, NULL, 60, 0, 0, "/usr/local/bin/remap %ds 60" },
	{ "remap", NULL, NULL, 120, 0, 0, "/usr/local/bin/remap %ds 120" },
	{ "pipes", NULL, NULL, 40, 0, 0, "/usr/local/bin/pipes 40 5000" },
};

/* The names of the kernel's places */

static struct name { uint64_t at; const char *text; } *names;
static int name_count;

static void
read_names(void)
{
	char version[512], *text, *line, *next;
	size_t size = sizeof version, length;
	int file = open(names_file, O_RDONLY), n = 0;

	if (file < 0 || (length = lseek(file, 0, SEEK_END)) <= 0 || !(text = malloc(length + 1)) ||
	    pread(file, text, length, 0) != (ssize_t)length)
		return;
	text[length] = 0;
	close(file);
	if (sysctlbyname("kern.version", version, &size, NULL, 0) || !(next = strchr(text, '\n')))
		return;
	*next++ = 0;
	version[strcspn(version, "\n")] = 0;
	if (strcmp(version, text)) {
		printf("measure: %s is of another kernel: %s\n", names_file, text);
		return;
	}
	for (line = next; (line = strchr(line, '\n')); line++)
		n++;
	if (!(names = calloc(n + 1, sizeof *names)))
		return;
	for (line = next; line && *line; line = next) {
		if ((next = strchr(line, '\n')))
			*next++ = 0;
		names[name_count].at = strtoull(line, &line, 16);
		names[name_count++].text = line + 1;
	}
}

static int
named(uint64_t at)			/* The last name at or before this place, -1 for none */
{
	int low = 0, high = name_count;

	while (low < high) {
		int middle = (low + high) / 2;

		if (names[middle].at <= at)
			low = middle + 1;
		else
			high = middle;
	}
	if (low == 0 || (low == name_count && at - names[low - 1].at > 0x10000))
		return -1;
	return low - 1;
}

static const char *
place(uint64_t at, int offset, char *to)
{
	int n = named(at);

	if (n < 0)
		sprintf(to, "%llx", (unsigned long long)at);
	else if (offset && at != names[n].at)
		sprintf(to, "%.48s+%x", names[n].text, (unsigned)(at - names[n].at));
	else
		sprintf(to, "%.48s", names[n].text);
	return to;
}

/* A row: what one place, called from one other, waits for or does */
struct row { uint64_t place, caller, lock, one, ticks; uint32_t count, most, one_count, locks; int kind; };

static int
by_key(const void *x, const void *y)
{
	const struct row *a = x, *b = y;

#define ORDER(f) if (a->f != b->f) return a->f < b->f ? -1 : 1
	ORDER(kind);
	ORDER(place);
	ORDER(caller);
	ORDER(lock);
	return 0;
}

static int
by_count(const void *x, const void *y)
{
	const struct row *a = x, *b = y;

	return a->count < b->count ? 1 : a->count > b->count ? -1 : by_key(x, y);
}

static int
by_ticks(const void *x, const void *y)
{
	const struct row *a = x, *b = y;

	return a->ticks < b->ticks ? 1 : a->ticks > b->ticks ? -1 : by_key(x, y);
}

static uint64_t
start_of(uint64_t at)
{
	int n = named(at);

	return n < 0 ? at : names[n].at;
}

/* The locks of one row become those of another too */
static void
another(struct row *to, const struct row *from)
{
	if (from->one == to->one) {
		to->one_count += from->one_count;
		return;
	}
	to->locks += from->locks;
	if (from->one_count > to->one_count) {
		to->one = from->one;
		to->one_count = from->one_count;
	}
}

static void
say_lock(const struct row *r, char *room)
{
	if (r->lock > 1)
		printf("  [%s]", place(r->lock, 1, room));
	else if (r->lock)
		printf("  [%u%% %llx of %u]", (unsigned)(r->one_count * 100ULL / r->count), (unsigned long long)r->one, r->locks);
	printf("\n");
}

/* Reads the samples and prints the rows */
static void
report(uint64_t sum[8])
{
	struct measured *m;
	struct row *r;
	uint64_t *exact;
	size_t size = 0;
	int n, i, j, k, printed;
	char a[80], b[80], c[80];
	uint64_t frequency = 512000000;
	size_t fs = sizeof frequency;

	memset(sum, 0, 8 * sizeof sum[0]);
	(void)sysctlbyname("hw.tbfrequency", &frequency, &fs, NULL, 0);
	if (sysctlbyname("kern.measure_samples", NULL, &size, NULL, 0) || size == 0)
		return;
	size += size / 4 + 65536;
	if (!(m = malloc(size)) || sysctlbyname("kern.measure_samples", m, &size, NULL, 0)) {
		perror("measure: kern.measure_samples");
		return;
	}
	n = size / sizeof *m;
	r = calloc(n + 1, sizeof *r);
	exact = calloc(n + 1, sizeof *exact);
	/* first the same place of all processors together, to know the most frequent offset */
	for (i = 0; i < n; i++) {
		sum[m[i].kind & 7] += m[i].count;
		r[i].kind = m[i].kind;
		r[i].place = m[i].place;
		r[i].caller = start_of(m[i].caller);
		r[i].lock = m[i].lock;
		r[i].ticks = m[i].ticks;
		r[i].count = m[i].count;
	}
	qsort(r, n, sizeof *r, by_key);
	for (i = 0, j = -1; i < n; i++)
		if (j >= 0 && by_key(&r[i], &r[j]) == 0) {
			r[j].count += r[i].count;
			r[j].ticks += r[i].ticks;
		} else
			r[++j] = r[i];
	n = j + 1;
	/* locks without a name go into one row, which keeps the most frequent of them */
	for (i = 0; i < n; i++) {
		r[i].most = r[i].count;
		if (r[i].lock && named(r[i].lock) < 0) {
			r[i].one = r[i].lock;
			r[i].one_count = r[i].count;
			r[i].locks = 1;
			r[i].lock = 1;
		}
	}
	/* then by the names, each with its most frequent place */
	for (i = 0; i < n; i++) {
		uint64_t from = start_of(r[i].place);

		if (r[i].kind != KERNEL || r[i].count == 0)
			continue;
		for (j = i + 1; j < n && r[j].kind == KERNEL && start_of(r[j].place) == from; j++)
			if (r[j].count && r[j].caller == r[i].caller && r[j].lock == r[i].lock) {
				r[i].count += r[j].count;
				r[j].count = 0;
				another(&r[i], &r[j]);
				if (r[j].most > r[i].most) {
					r[i].most = r[j].most;
					r[i].place = r[j].place;
				}
			}
	}
	qsort(r, n, sizeof *r, by_count);
	for (i = printed = 0; i < n && printed < rows; i++) {
		if (r[i].kind != KERNEL)
			continue;
		if (r[i].count * 500ULL < sum[KERNEL])			/* less than a fifth of a percent */
			break;
		printf("%5.1f%%  %s  < %s", r[i].count * 100.0 / sum[KERNEL], place(r[i].place, 1, a), place(r[i].caller, 0, b));
		say_lock(&r[i], c);
		printed++;
	}
	/* sleeps by the caller, all locks together but the named ones */
	for (i = 0; i < n; i++)
		if (r[i].kind == MUTEX || r[i].kind == RW)
			for (k = i + 1; k < n; k++)
				if (r[k].kind == r[i].kind && r[k].caller == r[i].caller && r[k].lock == r[i].lock && r[k].count) {
					r[i].count += r[k].count;
					another(&r[i], &r[k]);
					r[i].ticks += r[k].ticks;
					r[k].count = r[k].ticks = 0;
				}
	qsort(r, n, sizeof *r, by_ticks);
	for (i = printed = 0; i < n && printed < 6; i++)
		if ((r[i].kind == MUTEX || r[i].kind == RW) && r[i].count) {
			c[0] = 0;
			printf("%s  %u x %.0f us  < %s", r[i].kind == MUTEX ? "mutex " : "rwlock", r[i].count,
			       r[i].ticks * 1e6 / frequency / r[i].count, place(r[i].caller, 0, b));
			say_lock(&r[i], c);
			printed++;
		}
	free(m);
	free(r);
	free(exact);
}

static const struct test *running;
static int running_n;

static void
place_me(int me)
{
	if (running->where == ANYWHERE)
		return;
	/* the first core is left alone: it has the interruptions of the devices */
	must(put("kern.measure_bind", running->where == NEAR ? (threads_of_core + me) % processors : (me + 1) * threads_of_core % processors) == 0,
	     "kern.measure_bind");
}

static void
worker(int me)
{
	place_me(me);
	__sync_fetch_and_add(&all->ready, 1);
	while (!all->go)
		usleep(1000);
	running->work(me, running_n);
}

static void *
thread(void *me)
{
	worker((int)(intptr_t)me);
	return NULL;
}

static int
run(const struct test *t)
{
	int n = t->n ? t->n : processors, i, status, bad = 0;
	pid_t *child = calloc(n, sizeof *child);
	pthread_t id;
	double from, took;
	uint64_t ops = 0, sum[8];
	struct rusage before, after;
	double user, system;
	char line[256];

	if (t->where == FAR && n > processors / threads_of_core)
		n = processors / threads_of_core;
	if (t->where == NEAR && n > threads_of_core)
		n = threads_of_core;
	if (t->work == pass)
		n &= ~1;
	if (n < 1 || (t->work == pass && n < 2))
		return 0;
	running = t;
	running_n = n;
	memset((void *)all, 0, sizeof *all);
	if (t->work == pass) {
		pairs = calloc(n / 2, sizeof *pairs);
		for (i = 0; i < n / 2; i++)
			if (pipe(&pairs[i][0]) || pipe(&pairs[i][2])) {
				perror("measure: pipe");
				return 1;
			}
	}
	getrusage(RUSAGE_CHILDREN, &before);
	fflush(stdout);
		if (t->command) {
		int p[2] = { -1, -1 };

		if (t->unit == NULL)
			snprintf(line, sizeof line, t->command, seconds);
		if (t->unit == NULL && pipe(p))
			return 1;
		if (put("kern.measure_start", mode)) {
			perror("measure: kern.measure_start");
			return 1;
		}
		from = now();
		if ((child[0] = fork()) == 0) {
						if (t->unit == NULL) {
				dup2(p[1], 1);
				close(p[0]);
				close(p[1]);
			}
			execl("/bin/sh", "sh", "-c", t->unit ? t->command : line, (char *)0);
			_exit(127);
		}
				close(p[1]);
		waitpid(child[0], &status, 0);
		took = now() - from;
		put("kern.measure_start", 0);
		i = t->unit ? snprintf(line, sizeof line, "status %d", WIFEXITED(status) ? WEXITSTATUS(status) : -1) : read(p[0], line, sizeof line - 1);
		line[i > 0 ? i : 0] = 0;
		for (i = 0; line[i]; i++)
			if (line[i] == '\n')
				line[i] = line[i + 1] ? ';' : 0;
		close(p[0]);
		bad = status != 0;
	} else {
		int started = t->threads ? 1 : n;

		for (i = 0; i < started; i++) {
			if ((child[i] = fork()) == 0) {
				if (t->threads) {
					for (i = 1; i < n; i++)
						must(pthread_create(&id, NULL, thread, (void *)(intptr_t)i) == 0, "a thread");
					worker(0);
					usleep(300000);			/* the others end by themselves; this ends them */
				} else
					worker(i);
				_exit(0);
			}
			if (child[i] < 0) {
				perror("measure: fork");
				bad = 1;
				all->stop = all->go = 1;
				n = started = i;
			}
		}
		if (pairs)
			for (i = 0; i < n / 2; i++)
				for (status = 0; status < 4; status++)
					close(pairs[i][status]);
		for (i = 0; all->ready < n && i < 3000 && !all->failed; i++)
			usleep(10000);
		if (all->ready < n) {
			printf("measure: %d of %d are ready\n", all->ready, n);
			bad = 1;
		}
		if (put("kern.measure_start", mode)) {
			perror("measure: kern.measure_start");
			bad = 1;
		}
		from = now();
		all->go = 1;
		usleep(seconds * 1000000);
		for (i = 0; i < n; i++)
			ops += all->done[i][0];
		took = now() - from;
		put("kern.measure_start", 0);
		all->stop = 1;
		for (i = 0; i < started; i++)
			if (waitpid(child[i], &status, 0) != child[i] || status)
				bad = 1;
		snprintf(line, sizeof line, "%.0f %s/s, %.2f us each", ops / took, t->unit, ops ? took * n * 1e6 / ops : 0.0);
	}
	free(pairs);
	pairs = NULL;
	free(child);
	getrusage(RUSAGE_CHILDREN, &after);
#define SPENT(f) (after.f.tv_sec - before.f.tv_sec + (after.f.tv_usec - before.f.tv_usec) / 1e6)
	user = SPENT(ru_utime);
	system = SPENT(ru_stime);
	printf("== %s %d: %s, user %.2f s, system %.2f s, of %.2f s", t->name, n, line, user, system, took);
	/* the sums stand below the rows, since report() makes both */
	printf(" of %d processors%s\n", processors, bad ? ", FAILED" : "");
	report(sum);
	printf("samples %llu: kernel %llu, user %llu, idle %llu\n", sum[KERNEL] + sum[USER] + sum[IDLE], sum[KERNEL], sum[USER], sum[IDLE]);
	fflush(stdout);
	return bad;
}

int
main(int argc, char **argv)
{
		/* unit says that the command is the shell's own and not one of the tests */
	struct test given = { "command", "", NULL, 1 };
	unsigned i;
	int c, bad = 0, list = 0, ran = 0, cores, a;
	char version[512] = "", name[32];
	size_t size = sizeof version;

	while ((c = getopt(argc, argv, "s:r:c:n:x:l")) != -1)
		switch (c) {
		case 's': seconds = atoi(optarg); break;
		case 'r': rows = atoi(optarg); break;
		case 'c': cycles = atoi(optarg); break;
				case 'l': list = 1; break;
		case 'n': names_file = optarg; break;
		case 'x': given.command = optarg; break;
		default:
			fprintf(stderr, "usage: measure [-s SECONDS] [-r ROWS] [-c CYCLES] [-n NAMES] [-l | -x COMMAND | NAME ...]\n");
			return 2;
		}
	if (seconds < 1 || (processors = get("hw.logicalcpu")) < 1 || processors > CPUS)
		return 2;
	if ((cores = get("hw.physicalcpu")) > 0)
		threads_of_core = processors / cores;
	all = mmap(NULL, sizeof *all, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
	snprintf(name, sizeof name, "/measure.%d", (int)getpid());
	if (all == MAP_FAILED || (common_file = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600)) < 0 || shm_unlink(name) ||
	    ftruncate(common_file, 256 * 1024) ||
	    (common = mmap(NULL, 256 * 1024, PROT_READ | PROT_WRITE, MAP_SHARED, common_file, 0)) == MAP_FAILED) {
		perror("measure: memory");
		return 2;
	}
		memset(common, 1, 256 * 1024);
	{
		struct rlimit files = { 4 * CPUS, 4 * CPUS };			/* two pipes for each pair */

		if (setrlimit(RLIMIT_NOFILE, &files)) {
			files.rlim_cur = files.rlim_max = 10240;
			(void)setrlimit(RLIMIT_NOFILE, &files);
		}
	}
	if (!list && get("kern.measure_start") < 0) {
		fprintf(stderr, "measure: this kernel does not measure: %s\n", strerror(errno));
		return 2;
	}
	if (cycles && put("kern.measure_cycles", cycles))
		perror("measure: kern.measure_cycles");
	if (!list) {
		/* a tenth of a second by cycles: a processor without that is sampled by its timer's interruptions, which see less */
		uint64_t count = 0;
		size_t length = 0;
		double end = now() + 0.1;

		if (put("kern.measure_start", 1) == 0) {
			while (now() < end)
				count++;
			put("kern.measure_start", 0);
			if (sysctlbyname("kern.measure_samples", NULL, &length, NULL, 0) || length == 0) {
				printf("measure: no samples by cycles; the timer's interruptions take them\n");
				mode = 2;
			}
		}
	}
	read_names();
	(void)sysctlbyname("kern.version", version, &size, NULL, 0);
	version[strcspn(version, "\n")] = 0;
	if (!list)
		printf("measure: %s\nmeasure: %d processors, %d of a core, %d s each, a sample every %d cycles, %d names\n", version, processors,
		       threads_of_core, seconds, get("kern.measure_cycles"), name_count);
		if (given.command && !list) {
		bad = run(&given);
		ran = 1;
	}
	for (i = 0; !given.command && i < sizeof tests / sizeof *tests; i++) {
		int wanted = optind == argc;

				snprintf(name, sizeof name, "%s %d", tests[i].name, tests[i].n ? tests[i].n : processors);
		for (a = optind; a < argc; a++)
			wanted |= !strncmp(name, argv[a], strlen(argv[a]));
		if (!wanted)
			continue;
		if (list)
			printf("%s %d\n", tests[i].name, tests[i].n ? tests[i].n : processors);
		else
			bad |= run(&tests[i]);
		ran++;
	}
	if (!list)
		printf("measure: %d tests%s, %d processors measured, %d samples lost\n", ran, bad ? ", some FAILED" : " ran", get("kern.measure_processors"),
		       get("kern.measure_lost"));
	return bad;
}
