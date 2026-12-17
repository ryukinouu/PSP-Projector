/*
 * Memory for the stream buffers.
 *
 * Nothing is allocated while no PC is streaming. When a stream starts, the
 * buffers are taken from the place that is least likely to be missed by the
 * game, and only if a reserve stays free there. The callers try, in order:
 *
 *   partition 9: 24 MB of extra kernel memory on PSP-2000 and later, which
 *                retail games cannot use at all
 *   partition 1: kernel memory
 *   partition 2: the game's own memory
 */
#ifndef PSPPROJECTOR_MEM_H
#define PSPPROJECTOR_MEM_H

#include <pspkernel.h>

#define MEM_PART_KERNEL     1
#define MEM_PART_USER       2
#define MEM_PART_VOLATILE   5
#define MEM_PART_EXTRA      9

typedef struct {
    SceUID id;          /* block id, < 0 when empty                         */
    void *ptr;          /* 64-byte aligned start                            */
    unsigned int size;  /* usable bytes from ptr                            */
    int partition;      /* partition the block came from, 0 when empty      */
} mem_block;

/*
 * Allocate `size` bytes, 64-byte aligned, from `partition`, but only if at
 * least `reserve` bytes stay free there afterwards. 0 on success; on failure
 * the block is left empty.
 */
int mem_alloc(mem_block *b, const char *name, unsigned int size,
              int partition, unsigned int reserve);

/* Release a block (safe on an empty block). */
void mem_free(mem_block *b);

/* Make a block empty without freeing anything. */
void mem_clear(mem_block *b);

/* Bytes free in a partition, 0 if it does not exist. */
unsigned int mem_free_bytes(int partition);

/* Physical address range of a partition; returns 0 if it does not exist. */
int mem_partition_range(int partition, unsigned int *start, unsigned int *size);

#endif
