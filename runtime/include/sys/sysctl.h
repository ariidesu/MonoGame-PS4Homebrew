// PS4: FreeBSD's sys/sysctl.h is missing from OpenOrbis; libkernel exports sysctl and sysctlbyname.
#ifndef MGPS4_SYS_SYSCTL_H
#define MGPS4_SYS_SYSCTL_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
#define CTL_KERN 1
#define CTL_HW 6
#define KERN_PROC 14
#define KERN_PROC_PID 1
#define KERN_PROC_PATHNAME 12
#define HW_NCPU 3
#define HW_PHYSMEM 5
int sysctl(const int *, unsigned int, void *, size_t *, const void *, size_t);
int sysctlbyname(const char *, void *, size_t *, const void *, size_t);
#ifdef __cplusplus
}
#endif
#endif
