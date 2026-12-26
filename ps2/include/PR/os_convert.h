#ifndef _PS2_OVERRIDE_OS_CONVERT_H_
#define _PS2_OVERRIDE_OS_CONVERT_H_

#include_next <PR/os_convert.h>

#ifdef TARGET_PS2
/* [port] PS2: identity — see ps2/include/PR/R4300.h. Pointers are physical. */
#undef OS_K0_TO_PHYSICAL
#undef OS_K1_TO_PHYSICAL
#undef OS_PHYSICAL_TO_K0
#undef OS_PHYSICAL_TO_K1
#define OS_K0_TO_PHYSICAL(x) ((u32)(x))
#define OS_K1_TO_PHYSICAL(x) ((u32)(x))
#define OS_PHYSICAL_TO_K0(x) (void *)((u32)(x))
#define OS_PHYSICAL_TO_K1(x) (void *)((u32)(x))
#endif

#endif /* _PS2_OVERRIDE_OS_CONVERT_H_ */
