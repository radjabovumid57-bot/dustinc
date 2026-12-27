/* The kernel's memory, seen from dustinc. */
#pragma once
#include <stdint.h>

int64_t heap_used(void); /* bytes given out and not yet returned */
int64_t heap_size(void);
