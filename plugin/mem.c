#include <pspkernel.h>
#include <pspsysmem_kernel.h>
#include "mem.h"

int mem_partition_range(int partition, unsigned int *start, unsigned int *size)
{
    PspSysmemPartitionInfo info;

    /*
     * This query is the only safe way to learn whether a partition exists:
     * the free-size functions dereference the partition without checking.
     */
    info.size = sizeof(info);
    info.startaddr = 0;
    info.memsize = 0;
    info.attr = 0;
    if (sceKernelQueryMemoryPartitionInfo(partition, &info) < 0)
        return 0;
    if (info.memsize == 0)
        return 0;
    if (start)
        *start = info.startaddr & 0x1FFFFFFF;
    if (size)
        *size = info.memsize;
    return 1;
}

unsigned int mem_free_bytes(int partition)
{
    unsigned int n;

    if (!mem_partition_range(partition, NULL, NULL))
        return 0;
    n = sceKernelPartitionTotalFreeMemSize(partition);
    return ((int)n < 0) ? 0 : n;
}

void mem_clear(mem_block *b)
{
    b->id = -1;
    b->ptr = NULL;
    b->size = 0;
    b->partition = 0;
}

int mem_alloc(mem_block *b, const char *name, unsigned int size,
              int partition, unsigned int reserve)
{
    /* Extra room to align the start to 64 bytes. */
    unsigned int need = size + 64;
    unsigned int total, largest;
    SceUID id;
    void *head;

    mem_clear(b);

    if (!mem_partition_range(partition, NULL, NULL))
        return -1;
    total = sceKernelPartitionTotalFreeMemSize(partition);
    largest = sceKernelPartitionMaxFreeMemSize(partition);
    if ((int)total < 0 || (int)largest < 0)
        return -1;
    /* 256 bytes of slack: the allocator rounds block sizes up. */
    if (largest < need + 256 || total < need + 256 + reserve)
        return -1;

    id = sceKernelAllocPartitionMemory(partition, name, PSP_SMEM_High, need, NULL);
    if (id < 0)
        return -1;
    head = sceKernelGetBlockHeadAddr(id);
    if (head == NULL) {
        sceKernelFreePartitionMemory(id);
        return -1;
    }
    b->id = id;
    b->ptr = (void *)(((unsigned int)head + 63) & ~63u);
    b->size = size;
    b->partition = partition;
    return 0;
}

void mem_free(mem_block *b)
{
    /* A zero-filled block (static storage) counts as empty. */
    if (b->ptr != NULL && b->id >= 0)
        sceKernelFreePartitionMemory(b->id);
    mem_clear(b);
}
