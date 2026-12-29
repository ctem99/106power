/* rwwait <threads> <rounds>: threads of one task map, write, check and unmap memory of their own, so all of them take the lock of
 * the task's one map: mmap and munmap for writing, a page's first touch for reading, and the first touch of a new mapping, which has
 * no object yet, for reading and then for writing */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <mach/mach_time.h>

enum { PAGE = 4096, PAGES = 4 };
static int		rounds;
struct job { pthread_t thread; unsigned n, good; };

static void *
map(void *p)
{
	struct job	*j = p;
	int			i, k;

	for (i = 0; i < rounds; i++) {
		unsigned	*m = mmap(0, PAGES * PAGE, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0), right = 0;
		if (m == MAP_FAILED)
			continue;
		for (k = 0; k < PAGES; k++)
			m[k * PAGE / 4 + j->n] = j->n << 24 | (i << 4 & 0xFFFFF0) | k;
		for (k = 0; k < PAGES; k++)
			right += m[k * PAGE / 4 + j->n] == (j->n << 24 | (i << 4 & 0xFFFFF0) | k) && m[k * PAGE / 4 + j->n + 1] == 0;
		j->good += right == PAGES && munmap(m, PAGES * PAGE) == 0;
	}
	return p;
}

int
main(int argc, char **argv)
{
	static struct job	jobs[256];
	int					n = argc > 1 ? atoi(argv[1]) : 0, i;
	unsigned			good = 0;
	uint64_t			t = mach_absolute_time();

	if (argc != 3 || n < 1 || n > 256)
		return 2;
	rounds = atoi(argv[2]);
	for (i = 0; i < n; i++) {
		jobs[i].n = i;
		pthread_create(&jobs[i].thread, 0, map, &jobs[i]);
	}
	for (i = 0; i < n; i++) {
		pthread_join(jobs[i].thread, 0);
		good += jobs[i].good;
	}
	printf("rwwait: %d threads, %u right rounds of %u, %llu ticks\n", n, good, (unsigned)n * rounds,
		(unsigned long long)(mach_absolute_time() - t));
	return good != (unsigned)n * rounds;
}
