/* One thread changes code that the others call: code it made, the program's own functions, code while others are in it, wait in it
 * or go round in it for ever. With an argument the code is written at another address of the same memory: there qemu-x86_64 11.1.4
 * goes on running the old one, and the numbers that are right are here. As the processor asks (Intel's manual, "Handling Self-
 * and Cross-Modifying Code"), who runs changed code learns of it by a number and does cpuid first; then it finds the new code. */
#include "threads.h"

#include <linux/futex.h>
#include <stdatomic.h>

typedef unsigned char u8;
typedef int function(void);

enum { all = PROT_READ | PROT_WRITE | PROT_EXEC, changes = 300, stops = 1000000 };

static void in_order(void)
{
    unsigned a = 0, b, c = 0, d;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d) : : "memory");
}

/* mov eax, n; ret. The number begins at the second byte; a store of 4 bytes there is whole when the code lies at 4k + 3. */
static const u8 gives_number[] = {0xB8, 0, 0, 0, 0, 0xC3};

static atomic_int version, seen[threads];
static _Atomic(function *) called;
static u8 *written;                                   /* where the first thread writes what is run at `called` */
static atomic_long calls;

static void write_number(int n) { __atomic_store_n((int *)(written + 1), n, __ATOMIC_RELAXED); }

/* The first thread writes n and then says so; the others may find a later number, never one before what they were told. */
static void *calls_or_changes(void *n)
{
    long wrong = 0;
    if (!n) {
        for (int k = 1; k <= changes; k++) {
            write_number(k);
            atomic_store(&version, k);
            if (k % 4 == 0)                           /* until another one has seen it: else all may come too late */
                while (atomic_load(&seen[1 + k / 4 % (threads - 1)]) < k)
                    sched_yield();
        }
        write_number(stops);
        atomic_store(&version, stops);
        return 0;
    }
    for (int told = 0; told < stops;) {
        told = atomic_load(&version);
        in_order();
        int got = called();
        wrong += got < told;
        if (told < stops)
            atomic_store(&seen[(long)n], told);
        calls++;
    }
    return (void *)wrong;
}

static void change(const char *what, u8 *at, u8 *writable)
{
    called = (function *)at;
    written = writable;
    version = 0;
    for (int n = 0; n < threads; n++)
        seen[n] = 0;
    write_number(0);
    number(what, at_once(calls_or_changes), 0);
}

/* The program's own. `own_number` and what calls it lie on pages of their own; `goes_round` does so until its jump is another one. */
int own_number(void), calls_own(void), goes_round(void), waits_in_it(int *);
extern u8 round_jump[], after_wait[];
__asm__(
    ".text\n.balign 4096\n .skip 3\n"
    ".globl own_number\nown_number: movl $0, %eax\n ret\n"
    ".balign 4096\n"
    ".globl calls_own\ncalls_own: subq $8, %rsp\n call own_number\n movl %eax, %ecx\n call own_number\n"
    " cmpl %ecx, %eax\n cmovg %ecx, %eax\n addq $8, %rsp\n ret\n"
    ".balign 4096\n"
    ".globl goes_round\ngoes_round: xorl %eax, %eax\n .balign 8\nround_jump: jmp round_jump\n .skip 6, 0x90\n movl $77, %eax\n ret\n"
    ".balign 4096\n"
    ".globl waits_in_it\nwaits_in_it: movl $202, %eax\n xorl %esi, %esi\n xorl %edx, %edx\n xorl %r10d, %r10d\n syscall\n"
    " .balign 4\n .skip 3, 0x90\nafter_wait: movl $1, %eax\n ret\n"
    ".balign 4096\n");

static atomic_int in_it;

static void *in_the_round(void *n)
{
    if (n) {
        in_it++;
        return (void *)(long)goes_round();
    }
    while (in_it < threads - 1)
        sched_yield();
    usleep(20000);
    __atomic_store_n((unsigned short *)round_jump, 0x9090, __ATOMIC_SEQ_CST);  /* two nops */
    return 0;
}

static int still = 0;

static void *in_a_wait(void *n)                       /* they come back from the system into code that is another one */
{
    if (n) {
        in_it++;
        return (void *)(long)waits_in_it(&still);
    }
    while (in_it < threads - 1)
        sched_yield();
    usleep(20000);
    __atomic_store_n((int *)(after_wait + 1), 5, __ATOMIC_SEQ_CST);
    __atomic_store_n(&still, 1, __ATOMIC_SEQ_CST);
    syscall(SYS_futex, &still, FUTEX_WAKE, threads);
    return 0;
}

static void *both(void *n)                            /* four change functions of their own on one page, four call them all */
{
    static atomic_int now[4];
    u8 *const code = written;
    long k = (long)n, wrong = 0;
    if (k < 4) {
        for (int v = 1; v <= changes; v++) {
            __atomic_store_n((int *)(code + 64 * k + 1), v, __ATOMIC_RELAXED);
            atomic_store(&now[k], v);
        }
        return 0;
    }
    for (int left = changes; left;)
        for (k = 0, left = 0; k < 4; k++) {
            int told = atomic_load(&now[k]);
            in_order();
            wrong += ((function *)(code + 64 * k))() < told;
            left |= told < changes;
        }
    return (void *)wrong;
}

static int at_another_address(void)
{
    int file = (int)syscall(SYS_memfd_create, "code", 0);
    u8 *to_write, *to_run;
    if (file < 0 || ftruncate(file, page) || (to_write = mmap(0, page, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0)) == MAP_FAILED
        || (to_run = mmap(0, page, PROT_READ | PROT_EXEC, MAP_SHARED, file, 0)) == MAP_FAILED)
        return 99;
    memcpy(to_write + 3, gives_number, sizeof gives_number);
    change("written at another address", to_run + 3, to_write + 3);
    fflush(stdout);
    return failed;
}

int main(int count, char **argument)
{
    (void)argument;
    if (count > 1)
        return at_another_address();
    u8 *code = mmap(0, 2 * page, all, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memcpy(code + 3, gives_number, sizeof gives_number);
    change("code that was made", code + 3, code + 3);

    mprotect((void *)((uintptr_t)own_number & -page), 4 * page, all);
    change("the program's own", (u8 *)calls_own, (u8 *)own_number);
    number("who goes round in it comes out", at_once(in_the_round), 77 * (threads - 1));
    in_it = 0;
    number("who waits in it finds the new", at_once(in_a_wait), 5 * (threads - 1));

    for (int k = 0; k < 4; k++)
        memcpy(code + page + 3 + 64 * k, gives_number, sizeof gives_number);
    written = code + page + 3;
    number("several change one page", at_once(both), 0);

    check(calls > 6 * threads, "they were called");
    fflush(stdout);
    return failed;
}
