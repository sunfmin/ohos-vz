// Same source, built for macOS and for the guest, to compare host vs VM.
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

// Integer work: sieve of Eratosthenes, repeated.
static double sieve(void) {
    const int n = 20000000;
    char *s = malloc(n);
    double t0 = now();
    volatile int count = 0;
    for (int rep = 0; rep < 5; rep++) {
        memset(s, 1, n);
        int c = 0;
        for (int i = 2; i < n; i++)
            if (s[i]) { c++; for (long j = (long)i * i; j < n; j += i) s[j] = 0; }
        count = c;
    }
    double dt = now() - t0;
    free(s);
    return dt;
}

// Floating point: naive matrix multiply.
static double matmul(void) {
    const int n = 384;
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
    volatile double sink = c[n + 1];
    (void)sink;
    free(a); free(b); free(c);
    return dt;
}

// Memory bandwidth: copy 256 MiB 10 times; returns GB/s.
static double membw(void) {
    const size_t sz = 256u << 20;
    char *a = malloc(sz), *b = malloc(sz);
    memset(a, 1, sz); memset(b, 2, sz);
    double t0 = now();
    for (int i = 0; i < 10; i++) memcpy(i & 1 ? a : b, i & 1 ? b : a, sz);
    double dt = now() - t0;
    free(a); free(b);
    return 10.0 * sz / dt / 1e9;
}

// Syscall round trip: getppid, ns per call.
static double syscall_ns(void) {
    const int n = 2000000;
    double t0 = now();
    for (int i = 0; i < n; i++) (void)getppid();
    return (now() - t0) / n * 1e9;
}

// Process creation: fork+exit+wait, us per round.
#include <sys/wait.h>
static double fork_us(void) {
    const int n = 2000;
    double t0 = now();
    for (int i = 0; i < n; i++) {
        pid_t p = fork();
        if (p == 0) _exit(0);
        waitpid(p, 0, 0);
    }
    return (now() - t0) / n * 1e6;
}

int main(void) {
    printf("sieve    %.3f s\n", sieve());
    printf("matmul   %.3f s\n", matmul());
    printf("memcpy   %.2f GB/s\n", membw());
    printf("getppid  %.1f ns\n", syscall_ns());
    printf("fork     %.1f us\n", fork_us());
    return 0;
}
