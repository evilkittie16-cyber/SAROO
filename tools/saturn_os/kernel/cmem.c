/*
 * Saturn OS: cart RAM memory manager (public domain).
 *
 * First fit over a list of blocks, kept in address order; a freed block
 * joins its free neighbours. Whole 64 KB pieces, so the list stays short
 * (a few files open at once: the tracker's module, a MIDI file, the text
 * shown, a picture being loaded).
 */
#include "cmem.h"

#define CMEM_BLOCKS 64

typedef struct
{
    unsigned int start, size;
    int          used;
} cblock;

static cblock       blk[CMEM_BLOCKS];
static int          nblk;
static unsigned int pool_bytes;

void cmem_init(unsigned int pool_end)
{
    pool_bytes = pool_end > CMEM_POOL_START ? pool_end - CMEM_POOL_START : 0;
    blk[0].start = CMEM_POOL_START;
    blk[0].size = pool_bytes;
    blk[0].used = 0;
    nblk = pool_bytes ? 1 : 0;
}

void *cmem_alloc(unsigned int bytes)
{
    unsigned int size = (bytes + CMEM_PIECE - 1) & ~(CMEM_PIECE - 1);
    int i, k;

    if (size == 0)
        size = CMEM_PIECE;
    for (i = 0; i < nblk; i++)
    {
        if (blk[i].used || blk[i].size < size)
            continue;
        if (blk[i].size > size)                     /* split: the rest stays free */
        {
            if (nblk >= CMEM_BLOCKS)
                return 0;
            for (k = nblk; k > i + 1; k--)
                blk[k] = blk[k - 1];
            ++nblk;
            blk[i + 1].start = blk[i].start + size;
            blk[i + 1].size = blk[i].size - size;
            blk[i + 1].used = 0;
            blk[i].size = size;
        }
        blk[i].used = 1;
        return (void *)blk[i].start;
    }
    return 0;
}

void cmem_free(void *p)
{
    unsigned int a = (unsigned int)p;
    int i, k;

    for (i = 0; i < nblk && !(blk[i].used && blk[i].start == a); i++)
        ;
    if (!p || i == nblk)
        return;
    blk[i].used = 0;
    if (i + 1 < nblk && !blk[i + 1].used)           /* join the next */
    {
        blk[i].size += blk[i + 1].size;
        for (k = i + 1; k < nblk - 1; k++)
            blk[k] = blk[k + 1];
        --nblk;
    }
    if (i > 0 && !blk[i - 1].used)                  /* and the one before */
    {
        blk[i - 1].size += blk[i].size;
        for (k = i; k < nblk - 1; k++)
            blk[k] = blk[k + 1];
        --nblk;
    }
}

unsigned int cmem_free_bytes(void)
{
    unsigned int n = 0;
    int i;

    for (i = 0; i < nblk; i++)
        if (!blk[i].used)
            n += blk[i].size;
    return n;
}

unsigned int cmem_largest(void)
{
    unsigned int n = 0;
    int i;

    for (i = 0; i < nblk; i++)
        if (!blk[i].used && blk[i].size > n)
            n = blk[i].size;
    return n;
}

unsigned int cmem_pool_bytes(void)
{
    return pool_bytes;
}
