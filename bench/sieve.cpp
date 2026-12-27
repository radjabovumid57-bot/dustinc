#include <cstdint>
#include <cstdio>
#include <vector>

int main() {
    const long limit = 20000000;
    std::vector<uint8_t> composite((size_t)limit, 0);
    long count = 0;
    for (long i = 2; i < limit; i++) {
        if (!composite[i]) {
            count++;
            long long j = (long long)i * i;
            while (j < limit) {
                composite[j] = 1;
                j += i;
            }
        }
    }
    std::printf("%ld\n", count);
    return 0;
}
