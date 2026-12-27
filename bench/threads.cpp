#include <cstdio>
#include <thread>
#include <vector>

static long long count_primes(long long first, long long last) {
    long long found = 0;
    long long n = first;
    while (n < last) {
        bool prime = n > 1;
        long long d = 2;
        while (d * d <= n) {
            if (n % d == 0) {
                prime = false;
                break;
            }
            d++;
        }
        if (prime) found++;
        n += 4;
    }
    return found;
}

int main() {
    long long results[4] = {0, 0, 0, 0};
    std::vector<std::thread> tasks;
    for (long long i = 0; i < 4; i++) {
        tasks.emplace_back([i, &results] { results[i] = count_primes(i, 3000000); });
    }
    for (std::thread &task : tasks) task.join();
    long long total = 0;
    for (int i = 0; i < 4; i++) total += results[i];
    std::printf("%lld\n", total);
    return 0;
}
