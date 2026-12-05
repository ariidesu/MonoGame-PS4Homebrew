#include_next <sys/ioctl.h>
// PS4 fix: FreeBSD ioctl codes (missing or Linux in OpenOrbis).
#undef FIONREAD
#undef FIONBIO
#define FIONREAD 0x4004667f
#define FIONBIO 0x8004667e
