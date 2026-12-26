/* What the programs with threads share. They use the C library and print nothing that another machine, or another order of the
 * threads, would change; the exit status is the number of checks that failed.
 *   x86_64-linux-gnu-gcc -O2 -static -pthread -o NAME NAME.c -lm */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

enum { threads = 8, page = 4096 };

static int failed;

__attribute__((unused)) static void check(int good, const char *what)
{
    printf("%s: %s\n", what, good ? "yes" : "NO");
    failed += !good;
}

__attribute__((unused)) static void number(const char *what, long got, long wanted)
{
    printf("%s: %ld%s\n", what, got, got == wanted ? "" : ", which is wrong");
    failed += got != wanted;
}

/* Runs all of them at once, each with its number, and gives the sum of what they return. */
static long at_once(void *(*run)(void *))
{
    pthread_t thread[threads];
    long sum = 0;
    for (long n = 0; n < threads; n++)
        if (pthread_create(&thread[n], 0, run, (void *)n))
            abort();
    for (long n = 0; n < threads; n++) {
        void *result;
        if (pthread_join(thread[n], &result))
            abort();
        sum += (long)result;
    }
    return sum;
}
