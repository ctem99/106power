/* Threads made and ended: what each has of its own, how it is waited for, a process made by one of several, threads made by
 * clone without the C library. With an argument the first thread ends before the others, and the last one ends the program. */
#include "threads.h"

#include <fenv.h>
#include <linux/futex.h>
#include <sched.h>
#include <stdatomic.h>
#include <sys/wait.h>

static __thread long own = 5;
static __thread char own_text[100] = "thread";
static pthread_key_t key;
static atomic_long ended;
static pthread_barrier_t barrier;

static void at_end(void *value) { ended += (long)value; }

static void *with_own(void *n)
{
    pthread_setspecific(key, (void *)((long)n + 1));
    own += (long)n;
    sprintf(own_text + 6, " %ld", (long)n);
    pthread_barrier_wait(&barrier);                   /* all have written theirs before one reads */
    long sum = own;
    for (int k = 0; k < 1000; k++)
        sum += own_text[7] - '0' == (long)n && own == 5 + (long)n;
    if ((long)n % 2)
        pthread_exit((void *)sum);
    return (void *)sum;
}

static void *short_one(void *n) { return n; }

static void *deep(void *n)                            /* more frames than the engine has room for on its own stack */
{
    volatile char here[64];
    here[0] = 1;
    return (long)n >= 40000 ? (void *)0 : (void *)((long)deep((void *)((long)n + 1)) + here[0]);
}

static void *rounding(void *number_)                  /* the mode is that of the thread that made this one, and then its own */
{
    int found = fegetround() == FE_UPWARD, n = (int)(long)number_;
    static const int modes[] = {FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO};
    fesetround(modes[n % 4]);
    pthread_barrier_wait(&barrier);
    volatile double one = 1, three = 3;
    double third = one / three;
    long double long_third = (long double)one / three;
    static const double wanted[] = {0x1.5555555555555p-2, 0x1.5555555555555p-2, 0x1.5555555555556p-2, 0x1.5555555555555p-2};
    return (void *)(long)(found && third == wanted[n % 4] && (long_third < 1 / 3.0L) == (n % 2));
}

static void *in_a_copy(void *n)                       /* the copy has this thread alone */
{
    pid_t child = fork();
    if (child == 0) {
        char *text = malloc(100000);
        memset(text, 1, 100000);
        _exit(own != 5 || text[99999] != 1 ? 99 : (int)(long)n + 7);         /* more threads there are too much for qemu-x86_64 11.1.4 */
    }
    int status = -1;
    return (void *)(long)(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == (int)(long)n + 7);
}

static atomic_int from_raw[threads];
static int raw_number[threads], raw_told[threads];

static int raw(void *n)
{
    int k = (int)(long)n;
    from_raw[k] = (int)syscall(SYS_gettid) == atomic_load((atomic_int *)&raw_told[k]) ? k + 1 : -100;
    return 0;
}

static void without_library(void)
{
    enum { size = 65536 };
    char *stacks = mmap(0, threads * size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    int sum = 0, numbers = 1;
    for (long n = 0; n < threads; n++) {
        raw_number[n] = -1;
        int made = clone(raw, stacks + (n + 1) * size, CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD | CLONE_SYSVSEM
                         | CLONE_PARENT_SETTID | CLONE_CHILD_SETTID | CLONE_CHILD_CLEARTID, (void *)n, &raw_told[n], 0, &raw_number[n]);
        numbers &= made > 0;
        for (int there; (there = atomic_load((atomic_int *)&raw_number[n]));)      /* made 0 at its end, with a wake */
            syscall(SYS_futex, &raw_number[n], FUTEX_WAIT, there, 0, 0, 0);
        numbers &= raw_told[n] == made;
        sum += from_raw[n];
    }
    number("threads by clone", sum, threads * (threads + 1) / 2);
    check(numbers, "their numbers");
    errno = 0;
    check(clone(raw, stacks + size, CLONE_VM | CLONE_THREAD, 0) == -1 && errno == EINVAL, "a thread that shares no handlers is refused");
}

static void *after_the_first(void *n)
{
    static atomic_int left = threads;
    (void)n;
    usleep(50000);
    if (!--left) {
        puts("the first one has ended, and this is the last");
        fflush(stdout);
        _exit(23);
    }
    syscall(SYS_exit, 0);
    return 0;
}

int main(int count, char **argument)
{
    (void)argument;
    if (count > 1) {
        pthread_t other;
        for (int n = 0; n < threads; n++)
            pthread_create(&other, 0, after_the_first, 0);
        syscall(SYS_exit, 0);
    }
    pthread_barrier_init(&barrier, 0, threads);
    pthread_key_create(&key, at_end);
    number("what each has of its own", at_once(with_own), threads * 1005 + threads * (threads - 1) / 2);
    number("destructors", ended, threads * (threads + 1) / 2);
    long sum = 0;
    for (int round = 0; round < 25; round++)
        sum += at_once(short_one);
    number("200 threads", sum, 25 * threads * (threads - 1) / 2);
    number("40000 calls deep", at_once(deep), threads * 40000L - threads * (threads - 1) / 2);
    fesetround(FE_UPWARD);
    number("modes of rounding", at_once(rounding), threads);
    fesetround(FE_TONEAREST);
    fflush(stdout);
    number("processes made by threads", at_once(in_a_copy), threads);
    without_library();
    fflush(stdout);
    return failed;
}
