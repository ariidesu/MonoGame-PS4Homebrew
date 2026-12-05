#include_next <pthread.h>
// PS4 fix: FreeBSD values (OpenOrbis has Linux ones).
#undef PTHREAD_ONCE_INIT
#define PTHREAD_ONCE_INIT { 0, 0 }
#undef PTHREAD_SCOPE_SYSTEM
#undef PTHREAD_SCOPE_PROCESS
#define PTHREAD_SCOPE_PROCESS 0
#define PTHREAD_SCOPE_SYSTEM 2
