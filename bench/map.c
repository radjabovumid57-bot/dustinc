#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CAPACITY ((size_t)1 << 21)
/* Keys are never negative, so -1 (all bytes 0xFF) marks a free slot. */
#define EMPTY INT64_C(-1)

static uint64_t hash_key(uint64_t x) {
    x ^= x >> 33;
    x *= UINT64_C(0xff51afd7ed558ccd);
    x ^= x >> 33;
    x *= UINT64_C(0xc4ceb9fe1a85ec53);
    x ^= x >> 33;
    return x;
}

static void put(int64_t *keys, int64_t *values, int64_t key, int64_t value) {
    size_t slot = (size_t)hash_key((uint64_t)key) & (CAPACITY - 1);
    while (keys[slot] != EMPTY && keys[slot] != key) slot = (slot + 1) & (CAPACITY - 1);
    keys[slot] = key;
    values[slot] = value;
}

static int64_t get_or(const int64_t *keys, const int64_t *values, int64_t key, int64_t fallback) {
    size_t slot = (size_t)hash_key((uint64_t)key) & (CAPACITY - 1);
    while (keys[slot] != EMPTY) {
        if (keys[slot] == key) return values[slot];
        slot = (slot + 1) & (CAPACITY - 1);
    }
    return fallback;
}

int main(void) {
    int64_t *keys = malloc(CAPACITY * sizeof(int64_t));
    int64_t *values = malloc(CAPACITY * sizeof(int64_t));
    if (!keys || !values) return 1;
    memset(keys, 0xFF, CAPACITY * sizeof(int64_t));
    for (int64_t i = 0; i < 1000000; i++) put(keys, values, i * 7, i);
    int64_t total = 0;
    for (int64_t i = 0; i < 3000000; i++) total += get_or(keys, values, i * 3, 1);
    printf("%d %lld\n", 1000000, total);
    free(keys);
    free(values);
    return 0;
}
