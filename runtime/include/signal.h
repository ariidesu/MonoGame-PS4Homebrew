#include_next <signal.h>
// PS4 fix: FreeBSD values the PS4 kernel uses (OpenOrbis has Linux ones). Signal numbers and sa_flags are in bits/signal.h.
#undef sa_sigaction
#define sa_sigaction __sa_handler.__sa_sigaction
#undef SIG_BLOCK
#undef SIG_UNBLOCK
#undef SIG_SETMASK
#define SIG_BLOCK 1
#define SIG_UNBLOCK 2
#define SIG_SETMASK 3
#undef SI_ASYNCNL
#undef SI_TKILL
#undef SI_SIGIO
#undef SI_ASYNCIO
#undef SI_MESGQ
#undef SI_TIMER
#undef SI_QUEUE
#undef SI_USER
#undef SI_KERNEL
#define SI_NOINFO 0
#define SI_USER 0x10001
#define SI_QUEUE 0x10002
#define SI_TIMER 0x10003
#define SI_ASYNCIO 0x10004
#define SI_MESGQ 0x10005
#define SI_KERNEL 0x10006
#define SI_LWP 0x10007
#undef FPE_INTDIV
#undef FPE_INTOVF
#define FPE_INTOVF 1
#define FPE_INTDIV 2
#undef SIGEV_SIGNAL
#undef SIGEV_NONE
#define SIGEV_NONE 0
#define SIGEV_SIGNAL 1
#undef SS_DISABLE
#define SS_DISABLE 4
#undef SIGRTMIN
#undef SIGRTMAX
#define SIGRTMIN 65
#define SIGRTMAX 126
