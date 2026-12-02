/* Saturn OS: cart RAM memory manager (public domain) */
#ifndef SATURN_OS_CMEM_H
#define SATURN_OS_CMEM_H

/* The OS's own fixed areas are in the first 4 MB of cart RAM (CS0
   0x22000000-0x223FFFFF: the cart header copy, the cover icon cache, the
   game debugger at 0x22360000 and its last stop at 0x223BF000, the restart
   copy). Everything above it is the pool these calls hand out:
   0x22400000 up to 0x23000000 (16 MB cart RAM) or 0x24000000 (32 MB, with
   the SAROO's AA24 line on). Blocks are whole 64 KB pieces. */
#define CMEM_POOL_START 0x22400000u
#define CMEM_PIECE      0x10000u

void         cmem_init(unsigned int pool_end);       /* 0x23000000 or 0x24000000 */
void        *cmem_alloc(unsigned int bytes);         /* 0 if no free block is big enough */
void         cmem_free(void *p);                     /* 0 is ignored */
unsigned int cmem_free_bytes(void);
unsigned int cmem_largest(void);                     /* the biggest block cmem_alloc() can give now */
unsigned int cmem_pool_bytes(void);

#endif
