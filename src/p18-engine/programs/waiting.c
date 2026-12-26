/* Threads that wait for each other: locks of each kind, conditions, a number that is waited on, times that run out, and what
 * Linux's futex has beside waiting and waking. */
#include "threads.h"

#include <linux/futex.h>
#include <semaphore.h>
#include <stdatomic.h>

enum { rounds = 2000 };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER, second = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static pthread_rwlock_t many = PTHREAD_RWLOCK_INITIALIZER;
static sem_t places;
static long count, inside, most, turn;

static void *counts(void *n)
{
    for (int k = 0; k < rounds; k++) {
        pthread_mutex_lock(&lock);
        long there = count;
        if (k % 64 == (long)n)
            sched_yield();                            /* so that the others find it locked */
        count = there + 1;
        pthread_mutex_unlock(&lock);
    }
    return 0;
}

static void *takes_turns(void *n)                     /* one after the other, 100 times round */
{
    long right = 0;
    for (int k = 0; k < 100; k++) {
        pthread_mutex_lock(&lock);
        while (turn % threads != (long)n)
            pthread_cond_wait(&changed, &lock);
        right += turn == k * threads + (long)n;
        turn++;
        pthread_cond_broadcast(&changed);
        pthread_mutex_unlock(&lock);
    }
    return (void *)right;
}

static void *reads_or_writes(void *n)
{
    static long a, b;
    long same = 0;
    for (int k = 0; k < rounds; k++)
        if (k % 8 == (long)n) {
            pthread_rwlock_wrlock(&many);
            a++;
            b++;
            pthread_rwlock_unlock(&many);
            same++;
        } else {
            pthread_rwlock_rdlock(&many);
            same += a == b;
            pthread_rwlock_unlock(&many);
        }
    return (void *)same;
}

static void *takes_a_place(void *n)
{
    (void)n;
    for (int k = 0; k < rounds / 4; k++) {
        sem_wait(&places);
        long now = __atomic_add_fetch(&inside, 1, __ATOMIC_SEQ_CST);
        for (long was = most; now > was && !__atomic_compare_exchange_n(&most, &was, now, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);) {}
        __atomic_sub_fetch(&inside, 1, __ATOMIC_SEQ_CST);
        sem_post(&places);
    }
    return 0;
}

static struct timespec in(long milliseconds)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_nsec += milliseconds * 1000000;
    t.tv_sec += t.tv_nsec / 1000000000;
    t.tv_nsec %= 1000000000;
    return t;
}

static void times_out(void)
{
    struct timespec t = in(20);
    pthread_mutex_lock(&lock);
    check(pthread_cond_timedwait(&changed, &lock, &t) == ETIMEDOUT, "a condition that does not come");
    t = in(20);
    check(pthread_mutex_timedlock(&lock, &t) == ETIMEDOUT, "a lock that stays locked");
    pthread_mutex_unlock(&lock);
    int here = 5;
    struct timespec for_20_ms = {0, 20000000};
    errno = 0;
    check(syscall(SYS_futex, &here, FUTEX_WAIT, 5, &for_20_ms, 0, 0) == -1 && errno == ETIMEDOUT, "a number that stays");
    check(syscall(SYS_futex, &here, FUTEX_WAIT, 6, 0, 0, 0) == -1 && errno == EAGAIN, "a number that is another one");
}

static void taken_twice(void)
{
    pthread_mutexattr_t kind;
    pthread_mutexattr_init(&kind);
    pthread_mutexattr_settype(&kind, PTHREAD_MUTEX_ERRORCHECK);
    pthread_mutex_init(&second, &kind);
    pthread_mutex_lock(&second);
    check(pthread_mutex_lock(&second) == EDEADLK && !pthread_mutex_unlock(&second) && pthread_mutex_unlock(&second) == EPERM, "a lock taken twice");
    pthread_mutexattr_settype(&kind, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&second, &kind);
    pthread_mutex_lock(&second);
    check(!pthread_mutex_lock(&second) && !pthread_mutex_unlock(&second) && !pthread_mutex_unlock(&second), "one that may be");
}

static atomic_int here, there, woken, asleep;

static void *sleeps(void *n)
{
    asleep++;
    while (!atomic_load(&there))
        syscall(SYS_futex, &here, FUTEX_WAIT, 1, 0, 0, 0);
    woken++;
    return n;
}

static void by_futex(void)
{
    pthread_t thread[threads];
    here = 1;
    for (int n = 0; n < threads; n++)
        pthread_create(&thread[n], 0, sleeps, 0);
    while (asleep < threads)
        sched_yield();
    errno = 0;
    check(syscall(SYS_futex, &here, FUTEX_CMP_REQUEUE, 1, (void *)100L, &there, 2) == -1 && errno == EAGAIN, "moved if a number is there, which is not");
    long moved = 0;
    while (moved < threads) {                         /* those that do not sleep yet come later */
        long r = syscall(SYS_futex, &here, FUTEX_CMP_REQUEUE, 0, (void *)100L, &there, 1);
        moved += r > 0 ? r : 0;
        sched_yield();
    }
    number("moved", moved, threads);
    /* there = there + 3, wakes who waits here, and there if it was less than 1 */
    long r = syscall(SYS_futex, &here, FUTEX_WAKE_OP, 100, (void *)100L, &there, FUTEX_OP(FUTEX_OP_ADD, 3, FUTEX_OP_CMP_LT, 1));
    number("changed and woken", r, threads);
    number("the number", there, 3);
    for (int n = 0; n < threads; n++)
        pthread_join(thread[n], 0);
    number("awake", woken, threads);
    static const int how[][4] = {{FUTEX_OP_SET, 5, 5}, {FUTEX_OP_OR, 10, 15}, {FUTEX_OP_ANDN, 2, 13}, {FUTEX_OP_XOR, 15, 2}, {FUTEX_OP_OR | FUTEX_OP_OPARG_SHIFT, 31, (int)0x80000002}};
    int right = 0;
    for (unsigned k = 0; k < sizeof how / sizeof *how; k++) {
        syscall(SYS_futex, &here, FUTEX_WAKE_OP, 1, (void *)1L, &there, FUTEX_OP(how[k][0], how[k][1], FUTEX_OP_CMP_EQ, 0));
        right += there == how[k][2];
    }
    number("numbers changed", right, 5);
}

int main(void)
{
    at_once(counts);
    number("counted under a lock", count, (long)threads * rounds);
    number("in turn", at_once(takes_turns), threads * 100);
    number("read whole", at_once(reads_or_writes), (long)threads * rounds);
    sem_init(&places, 0, 3);
    at_once(takes_a_place);
    check(most >= 1 && most <= 3 && inside == 0, "three at most");
    times_out();
    taken_twice();
    by_futex();
    fflush(stdout);
    return failed;
}
