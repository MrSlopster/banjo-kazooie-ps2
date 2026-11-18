#ifndef BANJO_KAZOOIE_CORE1_PARALLEL_H
#define BANJO_KAZOOIE_CORE1_PARALLEL_H

#include <ultra64.h>

void parallel_readDMA(void *vaddr, s32 devaddr, s32 size);
#ifdef TARGET_PS2
/* [port] PS2: parallel_readDMA is RAW (verbatim cart byte order; byte-stream
 * consumers like rarezip need it). parallel_readDMAsw word-swaps for
 * word-typed consumers. */
void parallel_readDMAsw(void *vaddr, s32 devaddr, s32 size);
#endif
void parallel_init(void);

#endif
