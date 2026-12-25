/* Work handed from thread to thread: four make pieces, four take them, through a queue with room for few, once with a lock and
 * two conditions, once with a count that is exchanged; then a chain in which each thread passes on what it got. */
#include "threads.h"

#include <semaphore.h>
#include <stdatomic.h>

enum { pieces = 2000, room = 7 };

static struct { long number; char text[24]; } queue[room];
static int first, used, makers;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t not_full = PTHREAD_COND_INITIALIZER, not_empty = PTHREAD_COND_INITIALIZER;
static atomic_long taken, wrong;

static void *with_conditions(void *n)
{
    long sum = 0;
    if ((long)n % 2) {
        for (long k = 0; k < pieces; k++) {
            pthread_mutex_lock(&lock);
            while (used == room)
                pthread_cond_wait(&not_full, &lock);
            int at = (first + used++) % room;
            queue[at].number = (long)n * pieces + k;
            snprintf(queue[at].text, sizeof queue[at].text, "%ld", queue[at].number);
            pthread_cond_signal(&not_empty);
            pthread_mutex_unlock(&lock);
        }
        pthread_mutex_lock(&lock);
        if (--makers == 0)
            pthread_cond_broadcast(&not_empty);
        pthread_mutex_unlock(&lock);
        return 0;
    }
    for (;;) {
        pthread_mutex_lock(&lock);
        while (!used && makers)
            pthread_cond_wait(&not_empty, &lock);
        if (!used) {
            pthread_mutex_unlock(&lock);
            return (void *)sum;
        }
        long got = queue[first].number;
        wrong += atol(queue[first].text) != got;
        first = (first + 1) % room;
        used--;
        taken++;
        pthread_cond_signal(&not_full);
        pthread_mutex_unlock(&lock);
        sum += got;
    }
}

struct piece {
    struct piece *next;
    long number;
};
static struct piece *pile;
static sem_t there;

static void *with_exchange(void *n)                   /* whoever takes takes all, so that none comes back while another one looks at it */
{
    long sum = 0;
    if ((long)n % 2) {
        for (long k = 0; k < pieces; k++) {
            struct piece *p = malloc(sizeof *p);
            p->number = (long)n * pieces + k;
            p->next = __atomic_load_n(&pile, __ATOMIC_RELAXED);
            while (!__atomic_compare_exchange_n(&pile, &p->next, p, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {}
            sem_post(&there);
        }
        return 0;
    }
    for (long k = 0; k < pieces; k++) {
        sem_wait(&there);
        for (struct piece *p = __atomic_exchange_n(&pile, 0, __ATOMIC_SEQ_CST), *next; p; p = next) {
            next = p->next;
            sum += p->number;
            free(p);
        }
    }
    return (void *)sum;
}

static int passage[threads][2];

static void *passes_on(void *n)
{
    long number;
    for (int k = 0; k < 200; k++) {
        if ((long)n || k)
            if (read(passage[(long)n][0], &number, sizeof number) != sizeof number)
                return (void *)-1L;
        if (!(long)n && !k)
            number = 0;
        number += (long)n + 1;
        if (write(passage[((long)n + 1) % threads][1], &number, sizeof number) != sizeof number)
            return (void *)-1L;
    }
    return 0;
}

int main(void)
{
    const long all = (long)threads / 2 * pieces, sum = pieces * (1 + 3 + 5 + 7L) * pieces + threads / 2 * ((long)pieces * (pieces - 1) / 2);
    makers = threads / 2;
    number("handed over under a lock", at_once(with_conditions), sum);
    number("pieces", taken, all);
    number("wrong texts", wrong, 0);
    sem_init(&there, 0, 0);
    long got = at_once(with_exchange);
    for (struct piece *p = pile; p; p = p->next)
        got += p->number;
    number("handed over by exchange", got, sum);
    for (int n = 0; n < threads; n++)
        if (pipe(passage[n]))
            return 99;
    at_once(passes_on);
    long number_;
    check(read(passage[0][0], &number_, sizeof number_) == sizeof number_, "round by pipes");
    number("its sum", number_, 200L * threads * (threads + 1) / 2);
    fflush(stdout);
    return failed;
}
