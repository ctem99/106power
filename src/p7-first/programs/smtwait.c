/* smtwait spin <threads> <turns>    threads count under one OSSpinLock, which is the common page's
 * smtwait busy <threads> <seconds>  threads compute; each one's sum must be that of its steps, and every processor must have been busy
 * smtwait stop <processor> <seconds>  processor_exit, a pause, processor_start */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <libkern/OSAtomic.h>
#include <mach/mach.h>
#include <mach/mach_time.h>

static OSSpinLock			lock = OS_SPINLOCK_INIT;
static volatile unsigned	count, inside, wrong;
static volatile int			stop;
static int					turns;
struct job { pthread_t thread; unsigned s, first; unsigned long long n; };

static void *
spin(void *p)
{
	int i;

	for (i = 0; i < turns; i++) {
		OSSpinLockLock(&lock);
		if (inside++)
			wrong++;
		count++;
		inside--;
		OSSpinLockUnlock(&lock);
	}
	return p;
}

static void *
busy(void *p)
{
	struct job			*j = p;
	unsigned			s = j->first;
	unsigned long long	n = 0;

	while (!stop) {
		int i;
		for (i = 0; i < 1000; i++)
			s = (unsigned)((s * 69069ULL + 1) % 1000003);
		n += 1000;
	}
	j->s = s;
	j->n = n;
	return p;
}

static unsigned
stepped(unsigned long long s, unsigned long long n)
{
	unsigned long long a = 69069, b = 1, factor = 1, add = 0, m = 1000003;

	for (; n; n >>= 1) {
		if (n & 1) {
			factor = factor * a % m;
			add = (add * a + b) % m;
		}
		b = (a * b + b) % m;
		a = a * a % m;
	}
	return (unsigned)((s * factor + add) % m);
}

static unsigned
load(unsigned *user)
{
	processor_cpu_load_info_t	info;
	mach_msg_type_number_t		size;
	natural_t					n = 0, i;

	if (host_processor_info(mach_host_self(), PROCESSOR_CPU_LOAD_INFO, &n, (processor_info_array_t *)&info, &size))
		return 0;
	for (i = 0; i < n && i < 256; i++)
		user[i] = info[i].cpu_ticks[CPU_STATE_USER] + info[i].cpu_ticks[CPU_STATE_NICE];
	return n;
}

int
main(int argc, char **argv)
{
	static struct job	jobs[256];
	static unsigned		before[256], after[256];
	int					n = argc > 2 ? atoi(argv[2]) : 0, m = argc > 3 ? atoi(argv[3]) : 0, i, good = 0;

	if (argc != 4 || n < 0 || n > 256)
		return 2;
	if (!strcmp(argv[1], "spin")) {
		uint64_t t = mach_absolute_time();
		turns = m;
		for (i = 0; i < n; i++)
			pthread_create(&jobs[i].thread, 0, spin, 0);
		for (i = 0; i < n; i++)
			pthread_join(jobs[i].thread, 0);
		printf("spin: %d threads, %u counted of %u, %u met another inside, %llu ticks\n", n, count, (unsigned)n * m, wrong,
			(unsigned long long)(mach_absolute_time() - t));
		return !(count == (unsigned)n * m && !wrong);
	}
	if (!strcmp(argv[1], "busy")) {
		unsigned cpus, used = 0;
		for (i = 0; i < n; i++) {
			jobs[i].first = i + 1;
			pthread_create(&jobs[i].thread, 0, busy, &jobs[i]);
		}
		sleep(2);
		load(before);
		sleep(m);
		cpus = load(after);
		stop = 1;
		for (i = 0; i < n; i++) {
			pthread_join(jobs[i].thread, 0);
			good += jobs[i].n && jobs[i].s == stepped(jobs[i].first, jobs[i].n);
		}
		for (i = 0; i < (int)cpus; i++)
			used += after[i] != before[i];
		printf("busy: %d threads, %d right sums, %u of %u processors ran programs; ticks:", n, good, used, cpus);
		for (i = 0; i < (int)cpus; i++)
			printf(" %u", after[i] - before[i]);
		printf("\n");
		return !(good == n && used == cpus);
	}
	if (!strcmp(argv[1], "stop")) {
		host_priv_t				host = mach_host_self();
		processor_array_t		list;
		mach_msg_type_number_t	have = 0;
		kern_return_t			r = host_processors(host, &list, &have);

		printf("stop: host_processors %d, %u processors\n", r, have);
		if (r || n >= (int)have)
			return 1;
		fflush(stdout);
		r = processor_exit(list[n]);
		printf("stop: processor_exit(%d) %d\n", n, r);
		fflush(stdout);
		sleep(m);
		r = processor_start(list[n]);
		printf("stop: processor_start(%d) %d\n", n, r);
		return r != 0;
	}
	return 2;
}
