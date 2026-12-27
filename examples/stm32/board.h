/* The little that dustinc cannot say about a Cortex-M processor. */
#pragma once
#include <stdint.h>

/* Runs `handler` on an interrupt: -1 is the SysTick timer, 0 and up the chip's
   own interrupts, which are also switched on. */
void board_on(int32_t irq, void (*handler)(void));
void board_wait(void); /* sleeps until the next interrupt */
void board_exit(void); /* ends the emulator; on a real board it just stops */
