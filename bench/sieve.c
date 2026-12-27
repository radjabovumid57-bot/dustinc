#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

int main(void) {
    const long limit = 20000000;
    uint8_t *composite = calloc((size_t)limit, 1);
    if (!composite) return 1;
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
    printf("%ld\n", count);
    free(composite);
    return 0;
}
