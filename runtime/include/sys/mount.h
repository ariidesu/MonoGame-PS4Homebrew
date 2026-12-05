// PS4: FreeBSD declares struct statfs and statfs() in sys/mount.h; OpenOrbis's is musl's Linux one.
#ifndef MGPS4_SYS_MOUNT_H
#define MGPS4_SYS_MOUNT_H
#include_next <sys/mount.h>
#include <sys/statfs.h>
#endif
