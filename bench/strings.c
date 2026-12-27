#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void) {
    long long total = 0;
    const long count = 200000;
    for (int round = 0; round < 5; round++) {
        char **words = malloc((size_t)count * sizeof(char *));
        if (!words) return 1;
        for (long long i = 0; i < count; i++) {
            char buffer[32];
            int len = snprintf(buffer, sizeof buffer, "item %lld", i + round);
            words[i] = malloc((size_t)len + 1);
            if (!words[i]) return 1;
            memcpy(words[i], buffer, (size_t)len + 1);
        }
        for (long i = 0; i < count; i++) {
            total += (long long)strlen(words[i]);
            free(words[i]);
        }
        free(words);
    }
    printf("%lld\n", total);
    return 0;
}
