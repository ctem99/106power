/* What a program with the C library asks of Linux: files and their directory, memory, time, pipes and processes. Works in
 * the new directory system.files; prints nothing that another machine or another day would change. The exit status is the
 * number of checks that failed. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysinfo.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static int failed;

static void check(int good, const char *what)
{
    int error = errno;
    if (good)
        printf("%s: yes\n", what);
    else
        printf("%s: NO (errno %d, %s)\n", what, error, strerror(error));
    failed += !good;
    errno = 0;
}

static void refused(long result, int error, const char *what)
{
    int found = errno;
    printf("%s: %s\n", what, result == -1 ? strerror(found) : "done");
    failed += result != -1 || found != error;
    errno = 0;
}

static void files(void)
{
    struct stat s, t;
    char text[64] = {0};
    check(mkdir("system.files", 0755) == 0 && chdir("system.files") == 0, "a new directory");
    umask(022);
    int f = open("first", O_RDWR | O_CREAT | O_EXCL, 0666);
    check(f >= 0 && write(f, "0123456789", 10) == 10, "a file written");
    check(fstat(f, &s) == 0 && S_ISREG(s.st_mode), "its state");
    printf("size %lld, mode %o, links %d, blocks of %s\n", (long long)s.st_size, s.st_mode, (int)s.st_nlink, s.st_blksize >= 512 ? "some size" : "none");
    check(lseek(f, -4, SEEK_END) == 6 && read(f, text, sizeof text) == 4 && !strcmp(text, "6789"), "its end read");
    check(pwrite(f, "abc", 3, 1LL << 33) == 3 && fstat(f, &s) == 0 && s.st_size == (1LL << 33) + 3, "a hole of 8 GB");
    check(ftruncate(f, 5) == 0 && pread(f, text, sizeof text, 0) == 5, "cut to 5 bytes");
    check((fcntl(f, F_GETFL) & (O_ACCMODE | O_APPEND)) == O_RDWR && fcntl(f, F_SETFL, O_APPEND | O_NONBLOCK) == 0
          && (fcntl(f, F_GETFL) & (O_APPEND | O_NONBLOCK | O_DIRECT)) == (O_APPEND | O_NONBLOCK), "its flags");
    struct flock lock = {.l_type = F_WRLCK, .l_whence = SEEK_SET, .l_start = 1, .l_len = 3};
    check(fcntl(f, F_SETLK, &lock) == 0 && fcntl(f, F_GETLK, &lock) == 0 && lock.l_type == F_UNLCK, "a lock of its own");
    pid_t child = fork();
    if (!child) {
        lock.l_type = F_WRLCK, lock.l_start = 0, lock.l_len = 0;
        _exit(fcntl(f, F_GETLK, &lock) == 0 && lock.l_type == F_WRLCK && lock.l_start == 1 && lock.l_len == 3 && lock.l_pid == getppid() ? 7 : 8);
    }
    int status = 0;
    check(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 7, "the lock as another process sees it");
    struct iovec parts[3] = {{"one ", 4}, {"two ", 4}, {"three", 5}};
    check(writev(f, parts, 3) == 13 && lseek(f, 5, SEEK_SET) == 5, "written from 3 places");
    parts[0] = (struct iovec){text, 6}, parts[1] = (struct iovec){text + 32, 20};
    check(readv(f, parts, 2) == 13 && !memcmp(text, "one tw", 6) && !memcmp(text + 32, "o three", 7), "read into 2");
    close(f);
    refused(read(f, text, 1), EBADF, "reading a closed file");
    refused(open("first", O_CREAT | O_EXCL | O_WRONLY, 0666), EEXIST, "making it again");
    refused(open("first", O_RDONLY | O_DIRECTORY), ENOTDIR, "opening it as a directory");
    refused(open("nowhere/file", O_RDONLY), ENOENT, "a file in no directory");
    check(symlink("first", "sign") == 0 && readlink("sign", text, sizeof text) == 5 && lstat("sign", &s) == 0 && S_ISLNK(s.st_mode), "a symbolic link");
    refused(open("sign", O_RDONLY | O_NOFOLLOW), ELOOP, "opening the link itself");
    check(link("first", "second") == 0 && stat("sign", &s) == 0 && stat("second", &t) == 0 && s.st_ino == t.st_ino && s.st_nlink == 2, "two names");
    check(rename("second", "third") == 0 && access("second", F_OK) == -1 && access("third", R_OK) == 0, "another name");
    struct timespec times[2] = {{1000000000, 123456789}, {86400LL * 365 * 200, 5}};
    check(utimensat(AT_FDCWD, "third", times, 0) == 0 && stat("first", &s) == 0, "its times set");
    printf("read %lld.%09ld, written %lld.%09ld\n", (long long)s.st_atim.tv_sec, s.st_atim.tv_nsec, (long long)s.st_mtim.tv_sec, s.st_mtim.tv_nsec);
    struct statx x;
    check(statx(AT_FDCWD, "third", 0, STATX_BASIC_STATS, &x) == 0 && x.stx_size == 18 && x.stx_mtime.tv_nsec == 5 && x.stx_ino == s.st_ino, "statx");
    check(chmod("third", 0640) == 0 && stat("third", &s) == 0 && (s.st_mode & 07777) == 0640, "its mode");
    struct statvfs v;
    check(statvfs(".", &v) == 0 && v.f_namemax == 255 && v.f_bsize >= 512 && v.f_blocks >= v.f_bavail, "the file system");

    for (int k = 0; k < 300; k++) {
        sprintf(text, "many.%03d.%.*s", k, k % 40, "a name of another length in every entry");
        close(open(text, O_CREAT | O_WRONLY, 0600));
    }
    struct dirent **entry;
    int count = scandir(".", &entry, 0, alphasort);
    printf("%d entries:", count);
    for (int k = 0; k < count; k++) {
        if (k < 4 || k > count - 4)
            printf(" %s (%d)", entry[k]->d_name, entry[k]->d_type);
        if (!strncmp(entry[k]->d_name, "many", 4) && unlink(entry[k]->d_name))
            failed++;
        free(entry[k]);
    }
    puts("");
    free(entry);
    char *here = getcwd(0, 0);
    check(here && strlen(here) > 13 && !strcmp(here + strlen(here) - 13, "/system.files"), "where it is");
    free(here);
    refused(rmdir("."), EINVAL, "removing the directory it is in");
}

static void memories(void)
{
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    printf("pages of %zu\n", page);
    char *a = mmap(0, 16 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    check(a != MAP_FAILED && !((uintptr_t)a % page) && !a[16 * page - 1], "memory");
    memset(a, 1, 16 * page);
    check(munmap(a + 4 * page, 4 * page) == 0, "a hole in it");
    check(mmap(a + 5 * page, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == a + 5 * page && !a[5 * page], "a page in the hole");
    check(mprotect(a, page, PROT_READ) == 0 && a[0] == 1, "a page to be read only");
    int f = open("mapped", O_RDWR | O_CREAT | O_TRUNC, 0644);
    check(ftruncate(f, 3 * page) == 0, "a file of 3 pages");
    refused((long)read(open("/dev/zero", O_RDONLY), a, page), EFAULT, "reading into the page");
    char *shared = mmap(0, 3 * page, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0), *own = mmap(0, page, PROT_READ | PROT_WRITE, MAP_PRIVATE, f, page);
    check(shared != MAP_FAILED && own != MAP_FAILED, "the file as memory");
    strcpy(shared + page, "from the memory");
    own[0] = 'F';
    char text[16] = {0};
    check(msync(shared, 3 * page, MS_SYNC) == 0 && pread(f, text, 15, page) == 15 && !strcmp(text, "from the memory"), "written through the memory");
    close(f);
    a = mremap(a + 8 * page, 8 * page, 4096 * page, MREMAP_MAYMOVE);
    check(a != MAP_FAILED && a[0] == 1 && a[8 * page - 1] == 1 && !a[8 * page] && !a[4096 * page - 1], "memory that grows");
    check(munmap(a, 4096 * page) == 0 && munmap(shared, 3 * page) == 0, "given back");

    char *before = sbrk(0);
    check(sbrk(10 * page + 100) == before && !before[0] && !before[10 * page + 99], "the break moved up");
    before[0] = 1;
    check(sbrk(-(intptr_t)(10 * page + 100)) == before + 10 * page + 100 && sbrk(0) == before, "and back");
    size_t total = 0;
    void *kept[200] = {0};
    for (int k = 0; k < 20000; k++) {
        size_t size = (size_t)k * 7919 % (k % 50 ? 3000 : 400000);
        void **at = &kept[k * 31 % 200];
        free(*at);
        if ((*at = malloc(size)))
            memset(*at, k, size), total += size;
    }
    for (int k = 0; k < 200; k++)
        free(kept[k]);
    printf("%zu bytes had and freed\n", total);
}

static void times_of_day(void)
{
    struct timespec one, two, wait = {0, 20000000}, small;
    struct timeval day;
    struct tms used;
    struct rusage use;
    check(clock_gettime(CLOCK_MONOTONIC, &one) == 0 && nanosleep(&wait, 0) == 0 && clock_gettime(CLOCK_MONOTONIC, &two) == 0
          && (two.tv_sec - one.tv_sec) * 1000000000LL + two.tv_nsec - one.tv_nsec >= 20000000, "20 ms slept");
    time_t now = time(0);
    check(gettimeofday(&day, 0) == 0 && day.tv_sec - now >= 0 && day.tv_sec - now < 100 && now > 1700000000 && day.tv_usec < 1000000, "the time of day");
    check(clock_getres(CLOCK_REALTIME, &small) == 0 && small.tv_sec == 0 && small.tv_nsec > 0, "its steps");
    check(times(&used) != (clock_t)-1 && used.tms_cutime >= 0 && getrusage(RUSAGE_SELF, &use) == 0 && use.ru_maxrss > 0 && use.ru_utime.tv_usec < 1000000, "the time used");
    time_t then = 1234567890;
    char text[64];
    strftime(text, sizeof text, "%A, %d %B %Y %H:%M:%S %Z, day %j", gmtime(&then));
    puts(text);
    struct sysinfo i;
    check(sysinfo(&i) == 0 && i.uptime > 0 && i.totalram >= i.freeram && i.mem_unit >= 1 && i.mem_unit <= 65536, "sysinfo");
}

static void processes(void)
{
    int p[2], status;
    char text[64] = {0};
    fflush(stdout);
    check(pipe2(p, O_CLOEXEC) == 0 && fcntl(p[0], F_GETFD) == FD_CLOEXEC, "a pipe");
    struct pollfd ends[2] = {{p[0], POLLIN, 0}, {p[1], POLLOUT, 0}};
    check(poll(ends, 2, 0) == 1 && ends[0].revents == 0 && ends[1].revents == POLLOUT, "it can be written");
    pid_t parent = getpid(), child = fork();
    if (!child) {
        dprintf(p[1], "child of %s", getppid() == parent && getpid() != parent ? "its parent" : "another");
        _exit(42);
    }
    check(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 42, "a child ended");
    fd_set sets;
    FD_ZERO(&sets);
    FD_SET(p[0], &sets);
    struct timeval none = {0, 0};
    int ready = 0;
    check(ioctl(p[0], FIONREAD, &ready) == 0 && ready == 19 && select(p[0] + 1, &sets, 0, 0, &none) == 1 && FD_ISSET(p[0], &sets), "it wrote");
    printf("%zd bytes: %s\n", read(p[0], text, sizeof text), text);
    refused(waitpid(-1, &status, 0), ECHILD, "waiting for another");
    child = fork();
    if (!child) {
        struct rlimit no_core = {0, 0};
        setrlimit(RLIMIT_CORE, &no_core);
        abort();
    }
    struct rusage use;
    check(wait4(child, &status, 0, &use) == child && WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT, "a child that aborted");
    child = fork();
    if (!child)
        for (;;)
            pause();
    check(waitpid(child, &status, WNOHANG) == 0 && kill(child, SIGKILL) == 0 && waitpid(child, &status, 0) == child && WTERMSIG(status) == SIGKILL, "a child killed");

    struct sigaction old, next = {.sa_handler = SIG_IGN};
    check(sigaction(SIGUSR1, &next, &old) == 0 && old.sa_handler == SIG_DFL && raise(SIGUSR1) == 0, "a signal ignored");
    next.sa_sigaction = (void (*)(int, siginfo_t *, void *))processes, next.sa_flags = SA_SIGINFO;
    sigaddset(&next.sa_mask, SIGUSR2);
    check(sigaction(SIGUSR1, &next, &old) == 0 && old.sa_handler == SIG_IGN && sigaction(SIGUSR1, 0, &old) == 0
          && old.sa_sigaction == next.sa_sigaction && sigismember(&old.sa_mask, SIGUSR2) == 1 && old.sa_flags & SA_SIGINFO, "a handler kept");
    signal(SIGUSR1, SIG_DFL);
    sigset_t block, was;
    sigemptyset(&block);
    sigaddset(&block, SIGUSR1);
    sigaddset(&block, SIGRTMIN + 3);
    check(sigprocmask(SIG_BLOCK, &block, 0) == 0 && raise(SIGUSR1) == 0 && sigpending(&was) == 0 && sigismember(&was, SIGUSR1) == 1
          && sigprocmask(SIG_SETMASK, 0, &was) == 0 && sigismember(&was, SIGRTMIN + 3) == 1 && !sigismember(&was, SIGUSR2), "signals blocked");

    struct utsname u;
    check(uname(&u) == 0, "uname");
    printf("%s on %s\n", u.sysname, u.machine);
    struct rlimit limit;
    check(getrlimit(RLIMIT_NOFILE, &limit) == 0 && limit.rlim_cur <= limit.rlim_max && limit.rlim_cur > 2, "limits");
    cpu_set_t cpus;
    check(sched_getaffinity(0, sizeof cpus, &cpus) == 0 && CPU_COUNT(&cpus) >= 1 && CPU_COUNT(&cpus) <= CPU_SETSIZE, "processors");
    uint64_t random[2] = {0};
    check(getrandom(random, sizeof random, 0) == sizeof random && random[0] != random[1], "random bytes");
    struct termios settings;
    refused(tcgetattr(p[0], &settings), ENOTTY, "the settings of a pipe as a terminal");
}

int main(int count, char **argument)
{
    printf("%d arguments, HOME %s\n", count - 1, getenv("HOME") ? "set" : "not set");
    (void)argument;
    files();
    memories();
    times_of_day();
    processes();
    fflush(stdout);
    return failed;
}
