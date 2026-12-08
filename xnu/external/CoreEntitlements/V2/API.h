/*
 * CoreEntitlements V2 interface, reconstructed.
 *
 * 12377 moved AMFI onto a V2 API whose headers Apple does not publish, while the
 * public tree still includes <CoreEntitlements/V2/API.h> from libkern/amfi/amfi.h.
 * The four types the kernel actually needs (CEError_t, CEQuery_t, CEQueryContext_t,
 * coreentitlements_t) come from the V1 headers that are shipped, so this header
 * adds only the two V2 types and the registration table. The engine behind the
 * table is Apple's; this port supplies the stub in libkern/amfi/.
 */
#ifndef _COREENTITLEMENTS_V2_API_H_
#define _COREENTITLEMENTS_V2_API_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The V1 private headers refuse to be included without this opt-in; amfi.h
 * sets it too, but only after it has already pulled in this header. */
#ifndef CORE_ENTITLEMENTS_I_KNOW_WHAT_IM_DOING
#define CORE_ENTITLEMENTS_I_KNOW_WHAT_IM_DOING 1
#endif

#include <CoreEntitlements/CoreEntitlements.h>
#include <CoreEntitlements/CoreEntitlementsPriv.h>
#include <CoreEntitlements/Entitlements.h>
#include <CoreEntitlements/Errors.h>

/* A parsed entitlement context is opaque to the kernel. */
typedef struct CEContext_s *CEContext_t;

typedef enum {
	kCEContextTypeUnknown = 0,
	kCEContextTypeEntitlements,
	kCEContextTypeProvisioningProfile,
	kCEContextTypeProvisioningProfileEntitlements,
} CEContextType_t;

/* The acceleration queries return this when a blob cannot be pre-evaluated. */
#ifndef kCEReturnSuccess
#define kCEReturnSuccess kCENoError
#endif

typedef struct CEKernelAPI_s {
	CEError_t (*contextInitWithTypeLegacy)(void *runtime, CEContextType_t type,
	    CEContext_t *storage, const uint8_t *data, size_t length);
	CEError_t (*contextValueForKey)(CEContext_t ctx, const char *key, CEQuery_t *value);
	CEError_t (*elementMatchBool)(CEQuery_t element, bool expected);
	CEError_t (*elementGetCEBuffer)(CEQuery_t element, coreentitlements_t *buffer);
	CEError_t (*contextCheckAcceleration)(CEContext_t ctx);
	CEError_t (*contextEvaluateAcceleration)(CEContext_t ctx, size_t *length);
	CEError_t (*contextAccelerate)(CEContext_t ctx);
	CEError_t (*contextGetLegacyContext)(CEContext_t ctx, CEContext_t *legacy);
} CEKernelAPI_t;

#endif /* _COREENTITLEMENTS_V2_API_H_ */
