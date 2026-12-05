// FreeBSD amd64 values (OpenOrbis has Linux's). Padding, not alignment, places mcontext at 0x40: copies are not 64-byte aligned.
#define MINSIGSTKSZ 2048
#define SIGSTKSZ (MINSIGSTKSZ + 32768)

typedef struct __mcontext {
	long mc_onstack;
	long mc_rdi, mc_rsi, mc_rdx, mc_rcx, mc_r8, mc_r9, mc_rax, mc_rbx, mc_rbp;
	long mc_r10, mc_r11, mc_r12, mc_r13, mc_r14, mc_r15;
	unsigned int mc_trapno;
	unsigned short mc_fs, mc_gs;
	long mc_addr;
	unsigned int mc_flags;
	unsigned short mc_es, mc_ds;
	long mc_err, mc_rip, mc_cs, mc_rflags, mc_rsp, mc_ss;
	long mc_len;
	long mc_fpformat, mc_ownedfp;
	// PS4: 4 Sony words, then FXSAVE state, then extended state; 0x480 bytes in all (measured, mc_len).
	long mc_ps4_spare[4];
	long mc_fpstate[64];
	long mc_ps4_xstate[48];
} mcontext_t;

struct sigaltstack {
	void *ss_sp;
	size_t ss_size;
	int ss_flags;
};

typedef struct __ucontext {
	sigset_t uc_sigmask;
	char __ps4_pad[48];
	mcontext_t uc_mcontext;
	struct __ucontext *uc_link;
	struct sigaltstack uc_stack;
	int uc_flags;
	int __spare__[4];
} ucontext_t;

#define SA_ONSTACK 0x0001
#define SA_RESTART 0x0002
#define SA_RESETHAND 0x0004
#define SA_NOCLDSTOP 0x0008
#define SA_NODEFER 0x0010
#define SA_NOCLDWAIT 0x0020
#define SA_SIGINFO 0x0040

#define SIGHUP 1
#define SIGINT 2
#define SIGQUIT 3
#define SIGILL 4
#define SIGTRAP 5
#define SIGABRT 6
#define SIGIOT SIGABRT
#define SIGEMT 7
#define SIGFPE 8
#define SIGKILL 9
#define SIGBUS 10
#define SIGSEGV 11
#define SIGSYS 12
#define SIGPIPE 13
#define SIGALRM 14
#define SIGTERM 15
#define SIGURG 16
#define SIGSTOP 17
#define SIGTSTP 18
#define SIGCONT 19
#define SIGCHLD 20
#define SIGTTIN 21
#define SIGTTOU 22
#define SIGIO 23
#define SIGPOLL SIGIO
#define SIGXCPU 24
#define SIGXFSZ 25
#define SIGVTALRM 26
#define SIGPROF 27
#define SIGWINCH 28
#define SIGINFO 29
#define SIGUSR1 30
#define SIGUSR2 31
#define SIGTHR 32
#define SIGLIBRT 33

#define _NSIG 128
