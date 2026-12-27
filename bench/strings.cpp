#include <cstdio>
#include <string>
#include <vector>

int main() {
    long long total = 0;
    for (int round = 0; round < 5; round++) {
        std::vector<std::string> words;
        words.reserve(200000);
        for (long long i = 0; i < 200000; i++) {
            words.push_back("item " + std::to_string(i + round));
        }
        for (const std::string &word : words) {
            total += (long long)word.size();
        }
    }
    std::printf("%lld\n", total);
    return 0;
}
