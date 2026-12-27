#include <stdio.h>

static long long fib(long long n) __attribute__((noinline));

static long long fib(long long n) {
    if (n < 2) return n;
    return fib(n - 1) + fib(n - 2);
}

int main(void) {
    volatile long long n = 35; /* keep the compiler from folding the call away */
    printf("%lld\n", fib(n));
    return 0;
}
