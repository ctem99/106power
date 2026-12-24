/*
 * Files over one TCP connection, both ways.
 *   tcpfile <port> <file to write or -> <file to send or ->
 * Waits for a connection on the port, says so, writes what comes until the other side ends to the one file and sends the other
 * at the same time. Prints the bytes of each. Exits 0; 1 when a call fails, with the reason.
 */
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static char buffer[256 * 1024];

static int move(int from, int to, const char *what)
{
    long long all = 0;
    ssize_t n, done, m;

    while ((n = read(from, buffer, sizeof(buffer))) > 0) {
        for (done = 0; done < n; done += m)
            if ((m = write(to, buffer + done, n - done)) <= 0)
                return perror("tcpfile: write"), 1;
        all += n;
    }
    if (n < 0)
        return perror("tcpfile: read"), 1;
    printf("%s %lld bytes\n", what, all);
    fflush(stdout);
    return 0;
}

int main(int argc, char **argv)
{
    struct sockaddr_in at;
    int s, c, f, one = 1, status, bad = 0;
    pid_t child;

    if (argc != 4)
        return fprintf(stderr, "usage: tcpfile <port> <file to write or -> <file to send or ->\n"), 2;
    memset(&at, 0, sizeof(at));
    at.sin_len = sizeof(at);
    at.sin_family = AF_INET;
    at.sin_port = htons(atoi(argv[1]));
    if ((s = socket(AF_INET, SOCK_STREAM, 0)) < 0 || setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) ||
        bind(s, (struct sockaddr *)&at, sizeof(at)) || listen(s, 1))
        return perror("tcpfile: listen"), 1;
    printf("waiting on port %s\n", argv[1]);
    fflush(stdout);
    if ((c = accept(s, NULL, NULL)) < 0)
        return perror("tcpfile: accept"), 1;
    if ((child = fork()) < 0)
        return perror("tcpfile: fork"), 1;
    if (!child) {
        if (strcmp(argv[3], "-")) {
            if ((f = open(argv[3], O_RDONLY)) < 0)
                return perror("tcpfile: open to send"), 1;
            bad = move(f, c, "sent");
        }
        return shutdown(c, SHUT_WR) ? perror("tcpfile: shutdown"), 1 : bad;
    }
    if (strcmp(argv[2], "-")) {
        if ((f = open(argv[2], O_WRONLY | O_CREAT | O_TRUNC, 0644)) < 0)
            return perror("tcpfile: open to write"), 1;
        bad = move(c, f, "received");
        if (fsync(f) || close(f))
            return perror("tcpfile: fsync"), 1;
    }
    if (waitpid(child, &status, 0) != child || status)
        bad = 1;
    return bad;
}
