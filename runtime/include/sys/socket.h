#include_next <sys/socket.h>
// PS4 fix: FreeBSD has no AF_PACKET (OpenOrbis aliases it to AF_UNSPEC); FreeBSD flag values.
#undef AF_PACKET
#undef PF_PACKET
#undef SOCK_NONBLOCK
#undef SOCK_CLOEXEC
#undef MSG_NOSIGNAL
#define SOCK_CLOEXEC 0x10000000
#define SOCK_NONBLOCK 0x20000000
#define MSG_NOSIGNAL 0x20000
