/* Locks whose owner ends with them: Linux marks them, and wakes one that waits, by the list each thread gives it. qemu-x86_64
 * 11.1.4 has no set_robust_list, so there the program waits for ever; the numbers that are right are here. */
#include "threads.h"

#include <stdatomic.h>
#include <sys/wait.h>

static pthread_mutex_t robust;
static atomic_int locked;

static void *ends_with_it(void *n)
{
    (void)n;
    pthread_mutex_lock(&robust);
    return 0;
}

static void *takes_it(void *n)
{
    (void)n;
    while (!locked)
        sched_yield();
    int found = pthread_mutex_lock(&robust);
    if (found == EOWNERDEAD)
        pthread_mutex_consistent(&robust);
    pthread_mutex_unlock(&robust);
    return (void *)(long)(found == EOWNERDEAD ? 1 : found ? 1000 : 0);
}

static void *holds_or_takes(void *n)                  /* the first one ends when the others have had time to wait in the kernel */
{
    if (n)
        return takes_it(n);
    pthread_mutex_lock(&robust);
    locked = 1;
    usleep(100000);
    return 0;
}

int main(void)
{
    pthread_mutexattr_t kind;
    pthread_mutexattr_init(&kind);
    check(pthread_mutexattr_setrobust(&kind, PTHREAD_MUTEX_ROBUST) == 0, "robust locks");
    pthread_mutex_init(&robust, &kind);
    pthread_t owner;
    pthread_create(&owner, 0, ends_with_it, 0);
    pthread_join(owner, 0);
    locked = 1;
    number("one finds that the owner has ended", at_once(takes_it), 1);
    locked = 0;
    number("one that waits is told", at_once(holds_or_takes), 1);

    pthread_mutexattr_setpshared(&kind, PTHREAD_PROCESS_SHARED);
    pthread_mutex_t *shared = mmap(0, page, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    pthread_mutex_init(shared, &kind);
    fflush(stdout);
    pid_t child = fork();
    if (!child) {
        pthread_mutex_lock(shared);
        _exit(0);
    }
    waitpid(child, 0, 0);
    check(pthread_mutex_lock(shared) == EOWNERDEAD, "an owner in another process");
    void *head = 0;
    size_t size = 0;
    check(syscall(SYS_get_robust_list, 0, &head, &size) == 0 && head && size == 24, "the list");
    fflush(stdout);
    return failed;
}
