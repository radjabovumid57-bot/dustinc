/* What runs before and around the dustinc code. A Multiboot loader (QEMU's
   -kernel is one) enters _start in 32-bit protected mode. */
#include <stddef.h>
#include <stdint.h>

#include "port.h"

__asm__(".section .multiboot, \"a\"\n"
        ".align 4\n"
        ".long 0x1BADB002\n"
        ".long 0\n"
        ".long -0x1BADB002\n"
        ".section .bss\n"
        ".align 16\n"
        ".space 262144\n"
        "stack_top:\n"
        ".section .text\n"
        ".globl _start\n"
        "_start:\n"
        "    mov $stack_top, %esp\n"
        "    call dust_entry\n"
        "1:  cli\n"
        "    hlt\n"
        "    jmp 1b\n");

/* The compiler may call these even though no C library exists. */
void* memset(void* to, int value, size_t count) {
    unsigned char* t = (unsigned char*)to;
    while (count--) *t++ = (unsigned char)value;
    return to;
}
void* memcpy(void* to, const void* from, size_t count) {
    unsigned char* t = (unsigned char*)to;
    const unsigned char* f = (const unsigned char*)from;
    while (count--) *t++ = *f++;
    return to;
}

static void serial_text(const char* s) {
    while (*s) {
        while (!(port_in(0x3FD) & 0x20)) {}
        port_out(0x3F8, (uint8_t)*s++);
    }
}

/* 64-bit division, which a 32-bit processor lacks and no library provides here. */
static uint64_t divide(uint64_t a, uint64_t b, uint64_t* left) {
    uint64_t q = 0, r = 0;
    for (int i = 63; i >= 0; --i) {
        r = (r << 1) | ((a >> i) & 1);
        if (r >= b) r -= b, q |= (uint64_t)1 << i;
    }
    if (left) *left = r;
    return q;
}
uint64_t __udivdi3(uint64_t a, uint64_t b) { return divide(a, b, 0); }
uint64_t __umoddi3(uint64_t a, uint64_t b) {
    uint64_t r;
    divide(a, b, &r);
    return r;
}
static uint64_t size_of(int64_t x) { return x < 0 ? 0 - (uint64_t)x : (uint64_t)x; }
int64_t __divdi3(int64_t a, int64_t b) {
    const uint64_t q = divide(size_of(a), size_of(b), 0);
    return (int64_t)((a < 0) != (b < 0) ? 0 - q : q);
}
int64_t __moddi3(int64_t a, int64_t b) {
    uint64_t r;
    divide(size_of(a), size_of(b), &r);
    return (int64_t)(a < 0 ? 0 - r : r);
}

/* A failed check (bounds, division by zero...) ends up here. */
void dust_panic_handler(const char* file, int line, const char* message) {
    char number[12];
    int at = sizeof number - 1;
    number[at] = 0;
    do number[--at] = (char)('0' + line % 10);
    while (line /= 10);
    serial_text("KERNEL PANIC at ");
    serial_text(file);
    serial_text(":");
    serial_text(number + at);
    serial_text(": ");
    serial_text(message);
    serial_text("\n");
    port_out(0xF4, 1); /* ends QEMU when started with isa-debug-exit */
    for (;;) __asm__ __volatile__("cli; hlt");
}
