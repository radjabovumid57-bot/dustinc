/* A round-robin scheduler. The timer interrupt switches tasks, so a task that
   never waits cannot keep the processor to itself. */
#include <stddef.h>
#include <stdint.h>

#include "tasks.h"

void* dust_heap_resize(void* block, size_t bytes);
void dust_heap_free(void* block);
void dust_panic_handler(const char* file, int line, const char* message);

#define TASKS 8          /* besides the one that runs main() */
#define IDLE (TASKS + 1) /* runs when nobody else can */
#define STACK 16384
#define CANARY 0x5AFE57ACu

enum { FREE, READY, BLOCKED, SLEEPING, DONE };

typedef struct {
    uint32_t stack; /* saved while another task runs */
    int state;
    uint32_t wake;   /* tick to wake at */
    const void* waits; /* the semaphore or task waited for */
} task;

static task tasks[TASKS + 2] = {{0, READY, 0, NULL}};
static uint8_t stacks[TASKS + 2][STACK] __attribute__((aligned(16)));
static int current;
static uint32_t ticks;
static int32_t hz = 100;

void tasks_hz(int32_t ticks_per_second) { hz = ticks_per_second < 19 ? 19 : ticks_per_second; }

static uint32_t stop(void) {
    uint32_t flags;
    __asm__ __volatile__("pushfl; popl %0; cli" : "=r"(flags) : : "memory");
    return flags;
}
static void resume(uint32_t flags) {
    __asm__ __volatile__("pushl %0; popfl" : : "r"(flags) : "memory", "cc");
}
/* Lets the scheduler run; returns when this task is chosen again. */
static void give_up(void) { __asm__ __volatile__("int $48" : : : "memory"); }

static void idle(void) {
    for (;;) __asm__ __volatile__("sti; hlt");
}

static void wake(const void* what) {
    for (int i = 0; i <= TASKS; ++i)
        if (tasks[i].state == BLOCKED && tasks[i].waits == what) tasks[i].state = READY;
}

static void task_main(void (*run)(void*), void* argument) {
    run(argument);
    stop();
    tasks[current].state = DONE;
    wake(&tasks[current]);
    give_up(); /* never comes back */
}

/* Makes a stack that looks as if the task had been interrupted at its start. */
static void prepare(int i, uint32_t entry, uint32_t first, uint32_t second) {
    uint32_t* top = (uint32_t*)(stacks[i] + STACK);
    *(uint32_t*)stacks[i] = CANARY;
    *--top = second;
    *--top = first;
    *--top = 0;     /* where task_main would return to */
    *--top = 0x202; /* flags: interrupts on */
    *--top = 0x08;  /* code segment */
    *--top = entry;
    for (int r = 0; r < 8; ++r) *--top = 0;
    tasks[i].stack = (uint32_t)top;
}

uint32_t tasks_schedule(uint32_t stack, int tick) {
    if (tick) {
        ++ticks;
        for (int i = 0; i <= TASKS; ++i)
            if (tasks[i].state == SLEEPING && (int32_t)(ticks - tasks[i].wake) >= 0)
                tasks[i].state = READY;
    }
    if (current != 0 && *(uint32_t*)stacks[current] != CANARY)
        dust_panic_handler("task", current, "stack overflow");
    tasks[current].stack = stack;
    int next = IDLE;
    for (int n = 1; n <= TASKS + 1; ++n) {
        const int i = ((current == IDLE ? 0 : current) + n) % (TASKS + 1);
        if (tasks[i].state == READY) {
            next = i;
            break;
        }
    }
    if (next == IDLE && !tasks[IDLE].stack) prepare(IDLE, (uint32_t)idle, 0, 0);
    current = next;
    return tasks[next].stack;
}

int32_t dust_task_start(void (*run)(void*), void* argument) {
    const uint32_t flags = stop();
    int32_t found = -1;
    for (int i = 1; i <= TASKS && found < 0; ++i)
        if (tasks[i].state == FREE) found = i;
    if (found >= 0) {
        prepare(found, (uint32_t)task_main, (uint32_t)run, (uint32_t)argument);
        tasks[found].state = READY;
    }
    resume(flags);
    return found;
}

void dust_task_wait(int32_t i) {
    const uint32_t flags = stop();
    while (tasks[i].state != DONE) {
        tasks[current].state = BLOCKED;
        tasks[current].waits = &tasks[i];
        give_up();
    }
    tasks[i].state = FREE;
    resume(flags);
}

typedef struct { int32_t count; } semaphore;

void* dust_sem_new(int32_t count) {
    semaphore* s = (semaphore*)dust_heap_resize(NULL, sizeof *s);
    if (s) s->count = count;
    return s;
}
void dust_sem_take(void* handle) {
    semaphore* s = (semaphore*)handle;
    const uint32_t flags = stop();
    while (s->count == 0) {
        tasks[current].state = BLOCKED;
        tasks[current].waits = s;
        give_up();
    }
    --s->count;
    resume(flags);
}
void dust_sem_give(void* handle) {
    semaphore* s = (semaphore*)handle;
    const uint32_t flags = stop();
    ++s->count;
    wake(s);
    resume(flags);
}
void dust_sem_drop(void* handle) { dust_heap_free(handle); }

void tasks_sleep(int32_t milliseconds) {
    if (milliseconds <= 0) return;
    const uint32_t flags = stop();
    tasks[current].state = SLEEPING;
    tasks[current].wake = ticks + (uint32_t)(((int64_t)milliseconds * hz + 999) / 1000);
    give_up();
    resume(flags);
}

int32_t tasks_ticks(void) { return (int32_t)ticks; }
