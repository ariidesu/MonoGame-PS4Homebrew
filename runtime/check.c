#define _GNU_SOURCE 1
#include <signal.h>
#include <ucontext.h>
#include <pthread.h>
#include <pthread_np.h>
#include <time.h>
#include <stddef.h>
_Static_assert(sizeof(mcontext_t) == 0x480, "mcontext");
_Static_assert(offsetof(mcontext_t, mc_rsi) == 0x10 && offsetof(mcontext_t, mc_rax) == 0x38 && offsetof(mcontext_t, mc_r15) == 0x78 && offsetof(mcontext_t, mc_err) == 0x98 && offsetof(mcontext_t, mc_rip) == 0xa0 && offsetof(mcontext_t, mc_rsp) == 0xb8 && offsetof(mcontext_t, mc_fpstate) == 0x100, "regs");
_Static_assert(offsetof(mcontext_t, mc_len) == 0xc8, "len");
_Static_assert(offsetof(ucontext_t, uc_mcontext) == 0x40 && offsetof(ucontext_t, uc_link) == 0x4c0 && offsetof(ucontext_t, uc_stack) == 0x4c8, "uc_mcontext");

_Static_assert(sizeof(struct sigaction) == 32, "sigaction");
_Static_assert(sizeof(stack_t) == 24, "stack");
_Static_assert(sizeof(pthread_mutexattr_t) == 8 && sizeof(pthread_condattr_t) == 8 && sizeof(pthread_once_t) == 16, "pthread");
_Static_assert(SIGBUS == 10 && SA_SIGINFO == 0x40 && SIG_SETMASK == 3 && CLOCK_MONOTONIC == 4 && FPE_INTDIV == 2 && SIGRTMIN == 65, "values");
void f(struct sigaction *a) { a->sa_sigaction = 0; }
_Static_assert(_Alignof(ucontext_t) <= 16, "align");
