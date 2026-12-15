// Time one fresh process on the guest. Startup and teardown are included.
#include <stdio.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static double ms(struct timespec t) {
    return 1000.0 * t.tv_sec + t.tv_nsec / 1e6;
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    int fd[2];
    if (pipe(fd)) return 1;
    struct timespec begin, end;
    if (clock_gettime(CLOCK_MONOTONIC, &begin)) return 1;
    pid_t pid = fork();
    if (pid < 0) return 1;
    if (!pid) {
        close(fd[0]);
        if (dup2(fd[1], STDOUT_FILENO) < 0) _exit(126);
        close(fd[1]);
        execv(argv[2], argv + 2);
        _exit(127);
    }
    close(fd[1]);
    FILE *out = fdopen(fd[0], "r");
    long primes, inner;
    char extra;
    int ok = out && fscanf(out, "%ld %ld %c", &primes, &inner, &extra) == 2;
    if (out) fclose(out);
    int status;
    struct rusage usage;
    if (wait4(pid, &status, 0, &usage) != pid || clock_gettime(CLOCK_MONOTONIC, &end)) return 1;
    if (!ok || !WIFEXITED(status) || WEXITSTATUS(status) || primes != 1270607 || inner <= 0) {
        fprintf(stderr, "%s failed or returned an invalid count or duration\n", argv[1]);
        return 1;
    }
    double cpu = 1000.0 * (usage.ru_utime.tv_sec + usage.ru_stime.tv_sec)
               + (usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) / 1000.0;
    printf("%s %ld %ld %.3f %.3f\n", argv[1], primes, inner, ms(end) - ms(begin), cpu);
}
