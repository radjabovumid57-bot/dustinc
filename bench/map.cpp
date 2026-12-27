#include <cstdio>
#include <unordered_map>

int main() {
    std::unordered_map<long long, long long> numbers;
    numbers.reserve(1000000);
    for (long long i = 0; i < 1000000; i++) numbers[i * 7] = i;
    long long total = 0;
    for (long long i = 0; i < 3000000; i++) {
        auto it = numbers.find(i * 3);
        total += it != numbers.end() ? it->second : 1;
    }
    std::printf("%zu %lld\n", numbers.size(), total);
    return 0;
}
