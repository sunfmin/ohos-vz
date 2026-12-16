// One private, raw serial link between AppKit and the foreground ArkUI surface.
// Only explicit copy/paste touches either clipboard. No terminal text is logged.
#define _GNU_SOURCE
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <termios.h>
#include <fcntl.h>
#include <unistd.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>

static int write_all(int fd, const char *p, size_t n) {
    while (n) {
        ssize_t k = write(fd, p, n);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return -1;
        n -= k;
        p += k;
    }
    return 0;
}

static int dispatch(int tty, int peer, char *line) {
    if (peer == -1) return 0;
    if (!strcmp(line, "C")) {
        FILE *f = popen("timeout 1 xclip -selection primary -out 2>/dev/null | head -c 65536 | base64 | tr -d '\\n'", "r");
        if (!f) return -1;
        static char reply[90000];
        size_t n = fread(reply, 1, sizeof(reply) - 1, f);
        pclose(f);
        reply[n] = '\n';
        if (write_all(tty, "COPY ", 5)) return -1;
        return write_all(tty, reply, n + 1);
    }
    if (!strncmp(line, "V ", 2) && line[2]) {
        FILE *f = popen("base64 -d | xclip -in -selection clipboard >/dev/null 2>&1", "w");
        if (!f) return -1;
        fputs(line + 2, f);
        if (pclose(f) != 0) return -1;
        // GTK receives the new X selection asynchronously after xclip exits.
        usleep(65000);
        line = "K 86 3"; // Ctrl + Shift + V
    }
    if (line[0] != 'K' && line[0] != 'W') return 0;
    if (write_all(peer, line, strlen(line))) return -1;
    return write_all(peer, "\n", 1);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    int tty = open("/dev/hvc1", O_RDWR | O_NOCTTY | O_CLOEXEC);
    struct termios settings;
    if (tty < 0 || tcgetattr(tty, &settings)) return 1;
    cfmakeraw(&settings);
    if (tcsetattr(tty, TCSAFLUSH, &settings)) return 1;
    struct stat dir;
    if (stat(".", &dir) || dir.st_uid == 0) return 2;
    int server = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un addr = {.sun_family=AF_UNIX, .sun_path="events.sock"};
    unlink(addr.sun_path);
    if (bind(server, (struct sockaddr *)&addr, sizeof(addr)) || listen(server, 1) ||
        lchown(addr.sun_path, dir.st_uid, dir.st_gid)) return 3;

    int peer = -1;
    static char line[90000];
    size_t used = 0;
    for (;;) {
        struct pollfd p[] = {{tty, POLLIN, 0}, {server, POLLIN, 0}, {peer, POLLIN, 0}};
        if (poll(p, 3, -1) < 0) { if (errno == EINTR) continue; return 4; }
        if (p[2].revents) {
            close(peer);
            peer = -1;
            used = 0;
            if (write_all(tty, "OFF\n", 4)) return 5;
        }
        if (p[0].revents) {
            char chunk[4096];
            ssize_t n = read(tty, chunk, sizeof(chunk));
            if (n <= 0) return 6;
            for (ssize_t i=0; i<n; i++) {
                if (chunk[i] == '\n') {
                    line[used] = 0;
                    if (dispatch(tty, peer, line) && peer != -1) shutdown(peer, SHUT_RDWR);
                    used = 0;
                } else if (used < sizeof(line)-1) line[used++] = chunk[i];
            }
        }
        if (p[1].revents) {
            int next = accept4(server, NULL, NULL, SOCK_CLOEXEC);
            if (next < 0) continue;
            struct ucred user;
            socklen_t len = sizeof(user);
            if (getsockopt(next, SOL_SOCKET, SO_PEERCRED, &user, &len) || user.uid != dir.st_uid) {
                close(next);
                continue;
            }
            if (peer >= 0) close(peer);
            peer = next;
            if (write_all(tty, "ON\n", 3)) return 7;
        }
    }
}
