#ifndef STDLIB_H
#define STDLIB_H

#include "stdint.h"

/* Null pointer constant. */
#ifndef NULL
#define NULL ((void *)0)
#endif

typedef struct Block {
    size_t size;         // Size of the block
    int free;            // 1 if free, 0 if allocated
    struct Block *next;  // Pointer to the next block
    uint64_t reserved;   // Keep headers 16-byte sized on x86_64
} Block;

#define POOL_SIZE (16U * 1024U * 1024U) /* 16 MiB; ACPI namespaces can be large. */

void *malloc(size_t size);
void free(void *ptr);
void *realloc(void *ptr, size_t new_size);
void *calloc(size_t num, size_t size);

#endif
