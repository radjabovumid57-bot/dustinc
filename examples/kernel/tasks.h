/* What a task may ask of the scheduler. Tasks themselves are made with spawn. */
#pragma once
#include <stdint.h>

void tasks_sleep(int32_t milliseconds);
int32_t tasks_ticks(void);
