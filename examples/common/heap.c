/* A first-fit allocator over a fixed block of memory, for programs without an
   operating system (x86 and ARM Cortex-M). Interrupts are off while it works,
   so a handler may allocate too. */
#include <stddef.h>
#include <stdint.h>

#include "heap.h"

#ifndef HEAP_BYTES
#define HEAP_BYTES (4u << 20)
#endif
#define ALIGN 16u

typedef struct block {
    uint32_t size; /* of the data after this header */
    uint32_t used;
    uint32_t pad[2];
} block;

static uint8_t memory[HEAP_BYTES] __attribute__((aligned(ALIGN)));
static uint32_t given;
static int ready;

void* memcpy(void* to, const void* from, size_t count);

static block* after(block* b) { return (block*)((uint8_t*)(b + 1) + b->size); }
static int inside(block* b) { return (uint8_t*)b < memory + HEAP_BYTES; }

#ifdef __arm__
static uint32_t stop(void) {
    uint32_t flags;
    __asm__ __volatile__("mrs %0, primask\n cpsid i" : "=r"(flags) : : "memory");
    return flags;
}
static void resume(uint32_t flags) {
    __asm__ __volatile__("msr primask, %0" : : "r"(flags) : "memory");
}
#else
static uint32_t stop(void) {
    uint32_t flags;
    __asm__ __volatile__("pushfl; popl %0; cli" : "=r"(flags) : : "memory");
    return flags;
}
static void resume(uint32_t flags) {
    __asm__ __volatile__("pushl %0; popfl" : : "r"(flags) : "memory", "cc");
}
#endif

static void* take(uint32_t size) {
    block* b = (block*)memory;
    if (!ready) {
        b->size = HEAP_BYTES - sizeof *b;
        b->used = 0;
        ready = 1;
    }
    for (; inside(b); b = after(b)) {
        if (b->used) continue;
        /* Join the free blocks that follow. */
        while (inside(after(b)) && !after(b)->used) b->size += sizeof *b + after(b)->size;
        if (b->size < size) continue;
        if (b->size >= size + sizeof *b + ALIGN) {
            block* rest = (block*)((uint8_t*)(b + 1) + size);
            rest->size = b->size - size - sizeof *b;
            rest->used = 0;
            b->size = size;
        }
        b->used = 1;
        given += b->size;
        return b + 1;
    }
    return NULL;
}

static void give_back(void* data) {
    block* b = (block*)data - 1;
    b->used = 0;
    given -= b->size;
}

void* dust_heap_resize(void* data, size_t bytes) {
    if (bytes > HEAP_BYTES) return NULL;
    const uint32_t size = bytes ? ((uint32_t)bytes + ALIGN - 1) & ~(ALIGN - 1) : ALIGN;
    const uint32_t flags = stop();
    void* grown = data;
    if (!data || ((block*)data - 1)->size < size) {
        grown = take(size);
        if (grown && data) {
            memcpy(grown, data, ((block*)data - 1)->size);
            give_back(data);
        }
    }
    resume(flags);
    return grown;
}

void dust_heap_free(void* data) {
    if (!data) return;
    const uint32_t flags = stop();
    give_back(data);
    resume(flags);
}

int64_t heap_used(void) { return given; }
int64_t heap_size(void) { return HEAP_BYTES; }
