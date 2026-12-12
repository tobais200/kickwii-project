/*
 * MEM2 helpers for KickWii.
 * Huge FFmpeg TX tables are linker-placed in a MEM2 NOLOAD section
 * (0x92000000). The System Menu / HBC DOL loader is not relied on to
 * load or zero that section. kickwii_mem2_init() zeros it and shrinks
 * Arena2 so the MEM2 heap cannot overlap the tables. The software
 * canvas is allocated from the remaining MEM2 arena at gfx_init.
 */
#ifndef KICKWII_MEM2_H
#define KICKWII_MEM2_H

#include <gctypes.h>

/* Big zero-initialised statics that do not need MEM1 (chat buffers): placed in the MEM2 NOLOAD section
   (.mem2bss.*, see ld/kickwii.ld), zeroed by kickwii_mem2_init() first thing in main(), before any use.
   Same lifetime/thread rules as a normal static; it only moves the bytes out of MEM1 .bss. */
#define KW_MEM2_BSS(tag) __attribute__((section(".mem2bss." tag), aligned(32)))

void  kickwii_mem2_init(void);
void *kickwii_mem2_alloc(u32 size, u32 align);
u32   kickwii_mem2_bss_start(void);
u32   kickwii_mem2_bss_end(void);
u32   kickwii_mem2_bss_size(void);

#endif
