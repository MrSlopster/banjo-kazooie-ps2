#ifndef _PS2_OVERRIDE_R4300_H_
#define _PS2_OVERRIDE_R4300_H_

#include_next <PR/R4300.h>

#if defined(TARGET_PS2) && !defined(_LANGUAGE_ASSEMBLY)
/* [port] PS2: the EE has no N64 K0/K1 windows, and this port keeps every
 * pointer PHYSICAL (osVirtualToPhysical strips aliases; see os_cache.c).
 * Override N64 K0/K1/PHYS macros to identity without modifying lib/ultralib. */
#undef K0_TO_K1
#undef K1_TO_K0
#undef K0_TO_PHYS
#undef K1_TO_PHYS
#undef KDM_TO_PHYS
#undef PHYS_TO_K0
#undef PHYS_TO_K1
#define K0_TO_K1(x)    ((u32)(x))
#define K1_TO_K0(x)    ((u32)(x))
#define K0_TO_PHYS(x)  ((u32)(x))
#define K1_TO_PHYS(x)  ((u32)(x))
#define KDM_TO_PHYS(x) ((u32)(x))
#define PHYS_TO_K0(x)  ((u32)(x))
#define PHYS_TO_K1(x)  ((u32)(x))
#endif

#endif /* _PS2_OVERRIDE_R4300_H_ */
