#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

extern void dust_entry(void);

static uint32_t device[3] = {0x10, 0x01, 0};

uint64_t device_address(void) { return (uint64_t)(uintptr_t)device; }
void log_value(uint32_t x) { printf("%u\n", (unsigned)x); }

void dust_panic_handler(const char* file, int line, const char* message) {
    printf("panic %s:%d %s\n", file, line, message);
    exit(0);
}

int main(void) {
    dust_entry();
    return 1; /* the program above ends in a panic */
}
