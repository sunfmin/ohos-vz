// Same source, built for macOS and for the guest, to compare host vs VM.
// Each test runs REPS times and reports the best run, which filters out
// macOS putting a run on an efficiency core. Results feed a checksum that is
// printed, so the compiler cannot drop the work.
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define REPS 5
static uint64_t checksum;

#include <sys/mman.h>
#ifndef MAP_HUGETLB
#define MAP_HUGETLB 0x40000
#endif
// BENCH_HUGE=1: back big buffers with 2 MiB huge pages (Linux hugetlb), to test
// whether the VM slowdown is address translation.
static void *big(size_t n) {
    if (getenv("BENCH_HUGE")) {
        size_t r = (n + (2u << 20) - 1) & ~((size_t)(2u << 20) - 1);
        void *p = mmap(0, r, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB, -1, 0);
        if (p != MAP_FAILED) return p;
        perror("mmap MAP_HUGETLB");
        exit(1);
    }
    return malloc(n);
}
static void unbig(void *p, size_t n) {
    if (getenv("BENCH_HUGE")) munmap(p, (n + (2u << 20) - 1) & ~((size_t)(2u << 20) - 1));
    else free(p);
}

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

// Integer work: sieve of Eratosthenes to 20M. Seconds.
static double sieve(void) {
    const int n = 20000000;
    char *s = big(n);
    double t0 = now();
    memset(s, 1, n);
    int c = 0;
    for (int i = 2; i < n; i++)
        if (s[i]) { c++; for (long j = (long)i * i; j < n; j += i) s[j] = 0; }
    double dt = now() - t0;
    checksum += c;
    unbig(s, n);
    return dt;
}

// Floating point: 512x512 matrix multiply. Seconds.
static double matmul(void) {
    const int n = 512;
    double *a = malloc(sizeof(double) * n * n), *b = malloc(sizeof(double) * n * n),
           *c = calloc(n * n, sizeof(double));
    for (int i = 0; i < n * n; i++) { a[i] = i % 7; b[i] = i % 5; }
    double t0 = now();
    for (int i = 0; i < n; i++)
        for (int k = 0; k < n; k++) {
            double x = a[i * n + k];
            for (int j = 0; j < n; j++) c[i * n + j] += x * b[k * n + j];
        }
    double dt = now() - t0;
    double s = 0;
    for (int i = 0; i < n * n; i += 97) s += c[i];
    checksum += (uint64_t)s;
    free(a); free(b); free(c);
    return dt;
}

// Memory bandwidth: copy 256 MiB back and forth 8 times. GB/s.
static double membw(void) {
    const size_t sz = 256u << 20;
    char *a = big(sz), *b = big(sz);
    memset(a, 1, sz); memset(b, 2, sz);
    double t0 = now();
    for (int i = 0; i < 8; i++) {
        char *dst = i & 1 ? a : b, *src = i & 1 ? b : a;
        memcpy(dst, src, sz);
        dst[(size_t)i * 4099 % sz] = (char)i; // a write the next copy must carry
    }
    double dt = now() - t0;
    for (size_t i = 0; i < sz; i += 1 << 20) checksum += (unsigned char)a[i] + (unsigned char)b[i];
    unbig(a, sz); unbig(b, sz);
    return 8.0 * sz / dt / 1e9;
}

// Syscall round trip: getppid. ns per call.
static double syscall_ns(void) {
    const int n = 1000000;
    double t0 = now();
    for (int i = 0; i < n; i++) checksum += (uint64_t)getppid();
    return (now() - t0) / n * 1e9;
}

// Process creation: fork + _exit + waitpid. us per round.
static double fork_us(void) {
    const int n = 500;
    double t0 = now();
    for (int i = 0; i < n; i++) {
        pid_t p = fork();
        if (p == 0) _exit(0);
        waitpid(p, 0, 0);
    }
    return (now() - t0) / n * 1e6;
}

typedef double (*test)(void);
static double best(test f, int higher_is_better) {
    double b = f();
    for (int i = 1; i < REPS; i++) {
        double v = f();
        if (higher_is_better ? v > b : v < b) b = v;
    }
    return b;
}

// bench [TEST]: run one test (sieve matmul memcpy getppid fork) or all.
int main(int argc, char **argv) {
    setvbuf(stdout, 0, _IOLBF, 0); // line by line, so a VM crash shows where it was
    const char *only = argc > 1 ? argv[1] : 0;
#define RUN(name) (!only || !strcmp(only, name))
    if (RUN("sieve")) printf("sieve    %.3f s\n", best(sieve, 0));
    if (RUN("matmul")) printf("matmul   %.3f s\n", best(matmul, 0));
    if (RUN("memcpy")) printf("memcpy   %.2f GB/s\n", best(membw, 1));
    if (RUN("getppid")) printf("getppid  %.1f ns\n", best(syscall_ns, 0));
    if (RUN("fork")) printf("fork     %.1f us\n", best(fork_us, 0));
    printf("checksum %llu\n", (unsigned long long)checksum);
    return 0;
}
