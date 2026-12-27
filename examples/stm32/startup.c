/* Vector table, memory set-up and what the compiler expects to exist. */
#include <stddef.h>
#include <stdint.h>

#include "board.h"

#define IRQS 60
#define REGISTER(address) (*(volatile uint32_t*)(address))

extern uint32_t _stack_top, _data_start, _data_end, _data_load, _bss_start, _bss_end;
void dust_entry(void);
void dust_panic_handler(const char* file, int line, const char* message);

static void (*tick_handler)(void);
static void (*handlers[IRQS])(void);

/* Every exception comes here; the processor says which one it is. */
static void dispatch(void) {
    uint32_t number;
    __asm__ __volatile__("mrs %0, ipsr" : "=r"(number));
    if (number == 15) {
        if (tick_handler) tick_handler();
    } else if (number >= 16 && number < 16 + IRQS && handlers[number - 16]) {
        handlers[number - 16]();
    } else {
        dust_panic_handler("cpu", (int)number, "processor fault");
    }
}

static void reset(void) {
    uint32_t* from = &_data_load;
    for (uint32_t* to = &_data_start; to < &_data_end;) *to++ = *from++;
    for (uint32_t* to = &_bss_start; to < &_bss_end;) *to++ = 0;
    dust_entry();
    board_exit();
}

typedef void (*vector)(void);
__attribute__((section(".vectors"), used)) static const vector vectors[16 + IRQS] = {
    (vector)&_stack_top,
    reset,
    [2 ... 15 + IRQS] = dispatch,
};

void board_on(int32_t irq, void (*handler)(void)) {
    if (irq == -1) {
        tick_handler = handler;
    } else if (irq >= 0 && irq < IRQS) {
        handlers[irq] = handler;
        REGISTER(0xE000E100 + 4 * (irq / 32)) = 1u << (irq % 32); /* NVIC enable */
    }
}

void board_wait(void) { __asm__ __volatile__("wfi" : : : "memory"); }

void board_exit(void) {
#ifdef SEMIHOSTING /* only an emulator or a debugger understands this */
    register uint32_t operation __asm__("r0") = 0x18, reason __asm__("r1") = 0x20026;
    __asm__ __volatile__("bkpt 0xAB" : : "r"(operation), "r"(reason));
#endif
    for (;;) __asm__ __volatile__("cpsid i\n wfi");
}

/* ---- output of last resort, straight to USART1 ---- */

static void text(const char* s) {
    while (*s) {
        while (!(REGISTER(0x40013800) & 0x80)) {}
        REGISTER(0x40013804) = (uint8_t)*s++;
    }
}

void dust_panic_handler(const char* file, int line, const char* message) {
    char number[12];
    int at = sizeof number - 1;
    __asm__ __volatile__("cpsid i");
    number[at] = 0;
    do number[--at] = (char)('0' + line % 10);
    while (line /= 10);
    text("PANIC at ");
    text(file);
    text(":");
    text(number + at);
    text(": ");
    text(message);
    text("\r\n");
#ifdef SEMIHOSTING
    {
        static uint32_t block[2] = {0x20026, 3}; /* exit code 3 */
        register uint32_t operation __asm__("r0") = 0x20;
        register uint32_t* argument __asm__("r1") = block;
        __asm__ __volatile__("bkpt 0xAB" : : "r"(operation), "r"(argument) : "memory");
    }
#endif
    for (;;) __asm__ __volatile__("wfi");
}

/* ---- what clang calls on ARM and no library provides here ---- */

void* memcpy(void* to, const void* from, size_t count) {
    unsigned char* t = (unsigned char*)to;
    const unsigned char* f = (const unsigned char*)from;
    while (count--) *t++ = *f++;
    return to;
}
void* memset(void* to, int value, size_t count) {
    unsigned char* t = (unsigned char*)to;
    while (count--) *t++ = (unsigned char)value;
    return to;
}
void __aeabi_memcpy(void* to, const void* from, size_t count) { memcpy(to, from, count); }
void __aeabi_memcpy4(void* to, const void* from, size_t count) { memcpy(to, from, count); }
void __aeabi_memcpy8(void* to, const void* from, size_t count) { memcpy(to, from, count); }
void __aeabi_memset(void* to, size_t count, int value) { memset(to, value, count); }
void __aeabi_memset4(void* to, size_t count, int value) { memset(to, value, count); }
void __aeabi_memclr(void* to, size_t count) { memset(to, 0, count); }
void __aeabi_memclr4(void* to, size_t count) { memset(to, 0, count); }
void __aeabi_memclr8(void* to, size_t count) { memset(to, 0, count); }

/* 64-bit division: the processor only divides 32 bits. */
static __attribute__((used)) void divide(uint64_t a, uint64_t b, uint64_t out[2]) {
    uint64_t q = 0, r = 0;
    for (int i = 63; i >= 0; --i) {
        r = (r << 1) | ((a >> i) & 1);
        if (r >= b) r -= b, q |= (uint64_t)1 << i;
    }
    out[0] = q;
    out[1] = r;
}
static __attribute__((used)) void divide_signed(int64_t a, int64_t b, uint64_t out[2]) {
    divide(a < 0 ? 0 - (uint64_t)a : (uint64_t)a, b < 0 ? 0 - (uint64_t)b : (uint64_t)b, out);
    if ((a < 0) != (b < 0)) out[0] = 0 - out[0];
    if (a < 0) out[1] = 0 - out[1];
}
/* The ARM rule: quotient comes back in r0:r1, remainder in r2:r3. */
#define DIVISION(name, core)                                                     \
    __attribute__((naked)) void name(void) {                                     \
        __asm__ __volatile__("push {r4, lr}\n sub sp, #24\n add r4, sp, #8\n"    \
                             "str r4, [sp]\n bl " core "\n"                      \
                             "add r4, sp, #8\n ldm r4, {r0, r1, r2, r3}\n"       \
                             "add sp, #24\n pop {r4, pc}");                      \
    }
DIVISION(__aeabi_uldivmod, "divide")
DIVISION(__aeabi_ldivmod, "divide_signed")
