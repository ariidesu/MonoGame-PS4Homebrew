// PS4 fix: libkernel stores a pointer in these (FreeBSD libthr); OpenOrbis declares 4 bytes, so init writes past them.
#ifndef MGPS4_ALLTYPES
#define MGPS4_ALLTYPES
typedef struct { void *__attr; } pthread_mutexattr_t;
#define __DEFINED_pthread_mutexattr_t
typedef struct { void *__attr; } pthread_condattr_t;
#define __DEFINED_pthread_condattr_t
typedef struct { void *__attr; } pthread_barrierattr_t;
#define __DEFINED_pthread_barrierattr_t
// FreeBSD pthread_once_t is { int state; pthread_mutex_t mutex; }, as OpenOrbis's own ORBIS_PTHREAD_ONCE_INIT shows.
typedef struct { int __state; void *__mutex; } pthread_once_t;
#define __DEFINED_pthread_once_t
#endif
#include_next <bits/alltypes.h>
