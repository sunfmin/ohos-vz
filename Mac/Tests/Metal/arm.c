#include <stdint.h>
#include <stdio.h>
#include <time.h>
static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + (double)t.tv_nsec * 1e-9;
}
int main(void) {
    uint64_t x = 0x379ae7, y = 0x2273944553;
    double t = now();
    uint64_t n = 120000000;
    __asm__ volatile("1: add %0, %0, %1, lsr #13\n"
                     "eor %1, %1, %0, ror #29\n"
                     "mul %0, %0, %1\n"
                     "eor %1, %1, %0, ror #7\n"
                     "subs %2, %2, #1\n"
                     "b.ne 1b\n"
                     : "+r"(x), "+r"(y), "+r"(n)
                     :
                     : "cc", "memory");
    printf("CPU %.3f %llx\n", (now() - t) * 1e3, (unsigned long long)(x ^ y));
    return 0;
}
