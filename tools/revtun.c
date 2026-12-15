// revtun: reverse TCP tunnel agent that runs in the guest.
//   revtun HOST PORT LOCALPORT
// Keeps one idle connection open to HOST:PORT. When the host sends the first
// bytes on it, connects to 127.0.0.1:LOCALPORT, forwards both ways in a child
// process, and opens a new idle connection. Needed because this Mac cannot
// connect into the VZ NAT network, while the guest can connect out.
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int dial(const char *ip, int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port)};
    inet_pton(AF_INET, ip, &a.sin_addr);
    if (connect(s, (struct sockaddr *)&a, sizeof a) < 0) { close(s); return -1; }
    return s;
}

static int write_all(int fd, const char *p, ssize_t n) {
    while (n > 0) {
        ssize_t w = write(fd, p, n);
        if (w <= 0) return -1;
        p += w; n -= w;
    }
    return 0;
}

static void splice_fds(int a, int b) {
    char buf[65536];
    struct pollfd p[2] = {{a, POLLIN, 0}, {b, POLLIN, 0}};
    for (;;) {
        if (poll(p, 2, -1) < 0 && errno != EINTR) return;
        for (int i = 0; i < 2; i++) {
            if (!(p[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            ssize_t n = read(p[i].fd, buf, sizeof buf);
            if (n <= 0 || write_all(p[1 - i].fd, buf, n) < 0) return;
        }
    }
}

int main(int argc, char **argv) {
    if (argc != 4) { fprintf(stderr, "usage: revtun HOST PORT LOCALPORT\n"); return 2; }
    signal(SIGCHLD, SIG_IGN); // children reaped automatically
    signal(SIGPIPE, SIG_IGN);
    const char *host = argv[1];
    int port = atoi(argv[2]), local = atoi(argv[3]);
    for (;;) {
        int up = dial(host, port);
        if (up < 0) { sleep(1); continue; }
        // Wait for the host to pair this connection with a client.
        char buf[65536];
        ssize_t n = read(up, buf, sizeof buf);
        if (n <= 0) { close(up); continue; }
        if (fork() == 0) {
            int down = dial("127.0.0.1", local);
            if (down >= 0 && write_all(down, buf, n) == 0) splice_fds(up, down);
            _exit(0);
        }
        close(up);
    }
}
