#include_next <fcntl.h>
// PS4 fix: FreeBSD value (OpenOrbis has Linux's 1030).
#undef F_DUPFD_CLOEXEC
#define F_DUPFD_CLOEXEC 17
