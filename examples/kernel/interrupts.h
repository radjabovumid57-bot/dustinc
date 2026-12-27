/* Interrupts of a PC: the tables and the interrupt controller are in
   interrupts.c, the handlers themselves can be dustinc functions. */
#pragma once
#include <stdint.h>

void interrupts_start(int32_t ticks_per_second);
void interrupts_on(int32_t irq, void (*handler)(void));
void interrupts_wait(void); /* sleeps until the next interrupt */
