// PS4: FreeBSD's pthread_np.h is missing from OpenOrbis; libkernel exports these.
#ifndef MGPS4_PTHREAD_NP_H
#define MGPS4_PTHREAD_NP_H
#include <pthread.h>
#ifdef __cplusplus
extern "C" {
#endif
int pthread_attr_get_np(pthread_t, pthread_attr_t *);
int pthread_getthreadid_np(void);
int pthread_set_name_np(pthread_t, const char *);
#ifdef __cplusplus
}
#endif
#ifndef MAXCOMLEN
#define MAXCOMLEN 19
#endif
#ifndef pthread_setname_np
// pthread_set_name_np returns nothing on FreeBSD, so report success.
#define pthread_setname_np(thread, name) (pthread_set_name_np((thread), (name)), 0)
#endif
#endif
