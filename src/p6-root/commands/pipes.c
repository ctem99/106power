/* usage: pipes P N: starts P processes in a chain, each reading from a pipe and writing to the next. The numbers 1 to N
 * go in at the front as 32-bit words; process i (from 1) multiplies each by i + 1 and adds i. What comes out at the end is
 * added up here, and the processes' exit statuses are collected: each ends with the count of numbers it passed on modulo
 * 251. The pipes hold less than N words when N is large, so the processes must run in turn. */
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static void fail(const char *what)
{
	perror(what);
	exit(1);
}

/* a whole word, or 0 at the end of the pipe */
static int get(int fd, unsigned *w)
{
	size_t have = 0;
	ssize_t n;

	while (have < sizeof *w) {
		n = read(fd, (char *)w + have, sizeof *w - have);
		if (n < 0)
			fail("read");
		if (n == 0)
			return 0;
		have += n;
	}
	return 1;
}

static void put(int fd, unsigned w)
{
	if (write(fd, &w, sizeof w) != sizeof w)
		fail("write");
}

int main(int argc, char **argv)
{
	unsigned processes, numbers, i, w, count = 0;
	unsigned long long sum = 0;
	int front[2], next[2], in, status, wrong = 0;
	pid_t feeder, *pid;

	if (argc != 3 || (processes = strtoul(argv[1], NULL, 10)) < 1 || processes > 100 ||
	    (numbers = strtoul(argv[2], NULL, 10)) < 1) {
		fprintf(stderr, "usage: pipes P N\n");
		return 2;
	}
	if (!(pid = calloc(processes, sizeof *pid)))
		fail("calloc");
	if (pipe(front) < 0)
		fail("pipe");
	if ((feeder = fork()) < 0)
		fail("fork");
	if (feeder == 0) {
		close(front[0]);
		for (i = 1; i <= numbers; i++)
			put(front[1], i);
		_exit(0);
	}
	close(front[1]);
	in = front[0];
	for (i = 1; i <= processes; i++) {
		if (pipe(next) < 0)
			fail("pipe");
		if ((pid[i - 1] = fork()) < 0)
			fail("fork");
		if (pid[i - 1] == 0) {
			close(next[0]);
			while (get(in, &w)) {
				put(next[1], w * (i + 1) + i);
				count++;
			}
			_exit(count % 251);
		}
		close(in);
		close(next[1]);
		in = next[0];
	}
	while (get(in, &w)) {
		sum += w;
		count++;
	}
	if (waitpid(feeder, &status, 0) != feeder || status != 0)
		wrong++;
	for (i = 0; i < processes; i++)
		if (waitpid(pid[i], &status, 0) != pid[i] || !WIFEXITED(status) || WEXITSTATUS(status) != (int)(numbers % 251))
			wrong++;
	printf("%u numbers through %u processes, their sum %llu, %d ended wrongly\n", count, processes, sum, wrong);
	return wrong != 0;
}
