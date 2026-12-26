/* Threads that make code at once: each on pages of its own, all on the same pages, functions that call those of other threads,
 * and memory that is given back and taken again while the others make and run theirs. */
#include "threads.h"

#include <stdatomic.h>

typedef unsigned char u8;
typedef long function(long);

enum { all = PROT_READ | PROT_WRITE | PROT_EXEC };

static u8 *memory(size_t size, int rights) { return mmap(0, size, rights, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); }

static u8 *put(u8 *to, const void *from, size_t size)
{
    memcpy(to, from, size);
    return to + size;
}

/* A function that adds up `steps` numbers from `first` on, in a loop, and adds that to its argument. */
static u8 *summing(u8 *at, int first, int steps)
{
    at = put(at, "\x48\x89\xF8\xB9", 4);              /* mov rax, rdi; mov ecx, first */
    at = put(at, &first, 4);
    int end = first + steps;
    at = put(at, "\x48\x01\xC8\xFF\xC1\x81\xF9", 7);  /* add rax, rcx; inc ecx; cmp ecx, end; jne to the add */
    at = put(at, &end, 4);
    return put(at, "\x75\xF3\xC3", 3);
}
static long sum_of(long first, long steps) { return first * steps + steps * (steps - 1) / 2; }

static void *on_own_pages(void *n)
{
    u8 *code = memory(4 * page, all);
    long right = 0;
    for (int k = 0; k < 150; k++) {                   /* the same places again and again */
        u8 *at = code + k % 40 * 128 + (long)n;
        summing(at, k, 1 + (int)(long)n);
        right += ((function *)at)(k) == k + sum_of(k, 1 + (long)n);
    }
    munmap(code, 4 * page);
    return (void *)right;
}

static u8 *common;

static void *on_the_same_pages(void *n)               /* each writes beside what the others run */
{
    long right = 0;
    for (int k = 0; k < 150; k++) {
        u8 *at = common + ((long)n + k % 16 * threads) * 64;
        summing(at, k + (int)(long)n, 5);
        right += ((function *)at)(1) == 1 + sum_of(k + (long)n, 5);
    }
    return (void *)right;
}

/* Each makes a function, tells the next thread where it is, and calls the one it is told of. */
static _Atomic(function *) told[threads];

static void *for_the_next(void *n)
{
    u8 *code = memory(16 * page, all), *at = code;
    long right = 0;
    for (int k = 0; k < 150; k++) {
        summing(at, k, 3);
        for (function *before = 0; !atomic_compare_exchange_weak(&told[((long)n + 1) % threads], &before, (function *)at); before = 0)
            sched_yield();
        function *mine;
        while (!(mine = atomic_exchange(&told[(long)n], 0)))
            sched_yield();
        right += mine((long)n) == (long)n + sum_of(k, 3);
        at += 48;
    }
    return (void *)right;
}

static void *by_turns(void *n)                        /* never to be written and run at the same time; new memory each time */
{
    long right = 0;
    for (int k = 0; k < 40; k++) {
        u8 *code = memory(2 * page, PROT_READ | PROT_WRITE);
        summing(code + page - 8, k, 2);
        mprotect(code, 2 * page, PROT_READ | PROT_EXEC);
        right += ((function *)(code + page - 8))((long)n) == (long)n + sum_of(k, 2);
        mprotect(code, 2 * page, PROT_READ | PROT_WRITE);
        summing(code + page - 8, k + 1, 2);
        mprotect(code, 2 * page, PROT_READ | PROT_EXEC);
        right += ((function *)(code + page - 8))((long)n) == (long)n + sum_of(k + 1, 2);
        munmap(code, 2 * page);
    }
    return (void *)right;
}

static void *much(void *n)                            /* different code for each number, so that none is found again */
{
    u8 *code = memory(64 * page, all), *at = code;
    long right = 0, made = 0;
    for (int k = 0; at < code + 60 * page; k++, made++) {
        u8 *const from = at;
        at = put(at, "\x48\x89\xF8", 3);              /* mov rax, rdi; then add rax, number and xor rax, number by turns */
        long v = k;
        for (int i = 0; i < 24; i++) {
            int number_ = k * 31 + i + (int)(long)n;
            at = put(at, i % 2 ? "\x48\x35" : "\x48\x05", 2);
            at = put(at, &number_, 4);
            v = i % 2 ? v ^ number_ : v + number_;
        }
        *at++ = 0xC3;
        right += ((function *)from)(k) == v;
    }
    munmap(code, 64 * page);
    return (void *)(long)(right == made);
}

int main(void)
{
    number("on pages of their own", at_once(on_own_pages), threads * 150);
    common = memory(2 * page, all);
    number("on the same pages", at_once(on_the_same_pages), threads * 150);
    number("for another thread", at_once(for_the_next), threads * 150);
    number("in memory that changes its rights", at_once(by_turns), threads * 80);
    number("much code", at_once(much), threads);
    fflush(stdout);
    return failed;
}
