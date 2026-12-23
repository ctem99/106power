/*
 * Stand-in for a header that is not published with the kernel's source: the types and sizes that
 * bsd/sys/trust_caches.h and osfmk/vm/pmap_cs.h need to be read. No code compiled here uses a value of them.
 */
#ifndef TRIAL_TRUSTCACHE_API_H
#define TRIAL_TRUSTCACHE_API_H

#include <stdint.h>

typedef uint32_t TCType_t;
typedef uint32_t TCQueryType_t;
typedef uint64_t TCCapabilities_t;
typedef struct trial_tc_token {
	const void *words[2];
} TrustCacheQueryToken_t;

#define kUUIDSize               16
#define kTCEntryHashSize        20

#endif
