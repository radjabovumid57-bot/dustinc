#include <stdint.h>

#include "interrupts.h"
#include "port.h"

void dust_panic_handler(const char* file, int line, const char* message);

/* 0-31 are processor exceptions, 32-47 the sixteen device interrupts, and 48
   is how a task gives up the processor. */
__asm__(".section .text\n"
        ".irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,"
        "25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48\n"
        "stub_\\n:\n"
        "    pushal\n"
        "    cld\n"
        "    pushl %esp\n"
        "    pushl $\\n\n"
        "    call interrupt_dispatch\n"
        "    movl %eax, %esp\n" /* perhaps another task's stack */
        "    popal\n"
        "    iretl\n"
        ".endr\n"
        ".section .rodata\n"
        ".globl stubs\n"
        "stubs:\n"
        ".irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,"
        "25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48\n"
        "    .long stub_\\n\n"
        ".endr\n"
        ".section .text\n");

extern const uint32_t stubs[49];

typedef struct __attribute__((packed)) {
    uint16_t low, segment;
    uint8_t zero, kind;
    uint16_t high;
} gate;

typedef struct __attribute__((packed)) {
    uint16_t limit;
    uint32_t base;
} table;

/* Flat code and data covering all memory. */
static const uint64_t gdt[3] = {0, 0x00CF9A000000FFFFULL, 0x00CF92000000FFFFULL};
static gate idt[49];
static void (*handlers[16])(void);

uint32_t tasks_schedule(uint32_t stack, int tick);
void tasks_hz(int32_t ticks_per_second);

/* `stack` points at the saved registers; the result at the ones to restore. */
uint32_t interrupt_dispatch(int32_t number, uint32_t stack) {
    if (number < 32) dust_panic_handler("cpu", number, "processor exception");
    if (number == 48) return tasks_schedule(stack, 0);
    const int irq = number - 32;
    if (handlers[irq]) handlers[irq]();
    if (irq >= 8) port_out(0xA0, 0x20); /* end of interrupt */
    port_out(0x20, 0x20);
    return irq == 0 ? tasks_schedule(stack, 1) : stack;
}

static void load_tables(void) {
    const table g = {sizeof gdt - 1, (uint32_t)gdt};
    __asm__ __volatile__("lgdt %0\n"
                         "ljmp $0x08, $1f\n"
                         "1: movw $0x10, %%ax\n"
                         "movw %%ax, %%ds\n movw %%ax, %%es\n movw %%ax, %%fs\n"
                         "movw %%ax, %%gs\n movw %%ax, %%ss"
                         : : "m"(g) : "eax", "memory");
    for (int i = 0; i < 49; ++i) {
        idt[i].low = (uint16_t)stubs[i];
        idt[i].segment = 0x08;
        idt[i].zero = 0;
        idt[i].kind = 0x8E; /* present, ring 0, interrupt gate */
        idt[i].high = (uint16_t)(stubs[i] >> 16);
    }
    const table d = {sizeof idt - 1, (uint32_t)idt};
    __asm__ __volatile__("lidt %0" : : "m"(d) : "memory");
}

void interrupts_start(int32_t ticks_per_second) {
    load_tables();
    tasks_hz(ticks_per_second);
    /* The controllers would otherwise use numbers that belong to exceptions. */
    port_out(0x20, 0x11), port_out(0xA0, 0x11);
    port_out(0x21, 32), port_out(0xA1, 40);
    port_out(0x21, 4), port_out(0xA1, 2);
    port_out(0x21, 1), port_out(0xA1, 1);
    port_out(0x21, 0xFB), port_out(0xA1, 0xFF); /* all off except the cascade */
    const uint32_t divisor = 1193182u / (uint32_t)(ticks_per_second < 19 ? 19 : ticks_per_second);
    port_out(0x43, 0x36);
    port_out(0x40, (uint8_t)divisor);
    port_out(0x40, (uint8_t)(divisor >> 8));
    __asm__ __volatile__("sti" : : : "memory");
}

void interrupts_on(int32_t irq, void (*handler)(void)) {
    if (irq < 0 || irq > 15) return;
    handlers[irq] = handler;
    const uint16_t mask = irq < 8 ? 0x21 : 0xA1;
    port_out(mask, (uint8_t)(port_in(mask) & ~(1u << (irq & 7))));
}

void interrupts_wait(void) { __asm__ __volatile__("sti; hlt" : : : "memory"); }
