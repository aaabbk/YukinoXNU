/*
 * Kernel-side half of the CoreEntitlements V2 interface. See V2/API.h: the
 * engine is Apple's, the table shape is reconstructed, and this header carries
 * only what the kernel includes expect to find here.
 */
#ifndef _COREENTITLEMENTS_V2_KERNEL_H_
#define _COREENTITLEMENTS_V2_KERNEL_H_

#include <CoreEntitlements/V2/API.h>

/* amfi.h declares amfi_core_entitlements_register() itself; this header only has
 * to make the table type visible before that declaration is parsed. */

#endif /* _COREENTITLEMENTS_V2_KERNEL_H_ */
