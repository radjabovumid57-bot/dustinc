#include <cstdio>

static long long fib(long long n) __attribute__((noinline));

static long long fib(long long n) {
    if (n < 2) return n;
    return fib(n - 1) + fib(n - 2);
}

int main() {
    volatile long long n = 35;
    std::printf("%lld\n", fib(n));
    return 0;
}
