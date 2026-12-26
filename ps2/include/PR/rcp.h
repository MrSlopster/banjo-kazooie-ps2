#ifndef _PS2_OVERRIDE_RCP_H_
#define _PS2_OVERRIDE_RCP_H_

#include_next <PR/rcp.h>

#if defined(TARGET_PS2) && !defined(_LANGUAGE_ASSEMBLY)
/* [port] PS2: lib/ultralib/include/PR/rcp.h uses a quoted `#include "R4300.h"`,
 * which resolves to lib/ultralib/include/PR/R4300.h before -I ps2/include.
 * Re-apply the identity K0/K1/PHYS overrides here so `<ultra64.h>` always gets
 * physical-address identity mappings under TARGET_PS2. */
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

#endif /* _PS2_OVERRIDE_RCP_H_ */
