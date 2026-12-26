/* What lies beside code that others make and run on the same pages: numbers that locked instructions change across two of them,
 * and memory that the system writes: qemu-x86_64 11.1.4 now and then has the call fail there, so the numbers that are right are
 * here. No page is used for long, since a translator may give up watching one that is written often. */
#include "threads.h"

typedef unsigned char u8;
typedef int function(void);

enum { pairs = 120, rounds = 40, all = PROT_READ | PROT_WRITE | PROT_EXEC };

static const u8 gives_9[] = {0xB8, 9, 0, 0, 0, 0xC3}; /* mov eax, 9; ret */
static u8 *memory;
static int pipes[2];
static pthread_barrier_t barrier;

static long add_across(u8 *pages, int round)
{
    (void)round;
    __asm__ volatile("lock addq $1, %0" : "+m"(*(uint64_t *)(pages + page - 4)) : : "cc");
    return 1;
}

static long read_there(u8 *pages, int round)
{
    (void)round;
    long right = read(pipes[0], pages + 100, 8) == 8 && !memcmp(pages + 100, "xxxxxxxx", 8);
    memset(pages + 100, 0, 8);
    return right;
}

static long make_and_run(u8 *pages, int round)        /* the same function by several threads, some of them at one place */
{
    if (round % 8 == 0) {
        memcpy(pages + round, gives_9, sizeof gives_9);
        memcpy(pages + page + round, gives_9, sizeof gives_9);
    }
    return ((function *)(pages + round / 8 * 8))() + ((function *)(pages + page + round / 8 * 8))() == 18;
}

static void *run(void *n)
{
    long right = 0;
    for (int k = 0; k < pairs; k++) {
        u8 *pages = memory + 2L * page * k;
        pthread_barrier_wait(&barrier);
        for (int round = 0; round < rounds; round++)
            right += (long)n < 3 ? add_across(pages, round) : (long)n == 3 ? read_there(pages, round) : make_and_run(pages + 200 + 16 * (long)n, round);
    }
    return (void *)right;
}

static void *writes(void *n)
{
    for (int k = 0; k < pairs * rounds; k++)
        if (write(pipes[1], "xxxxxxxx", 8) != 8)
            abort();
    return n;
}

int main(void)
{
    memory = mmap(0, 2L * page * pairs, all, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    pthread_barrier_init(&barrier, 0, threads);
    pthread_t writer;
    if (memory == MAP_FAILED || pipe(pipes) || pthread_create(&writer, 0, writes, 0))
        return 99;
    number("right", at_once(run), threads * pairs * rounds);
    long sum = 0;
    for (int k = 0; k < pairs; k++) {
        uint64_t one;
        memcpy(&one, memory + 2L * page * k + page - 4, sizeof one);
        sum += (long)one;
    }
    number("added across two pages", sum, 3L * pairs * rounds);
    fflush(stdout);
    return failed;
}
