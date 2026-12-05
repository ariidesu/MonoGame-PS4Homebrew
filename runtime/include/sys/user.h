// The kernel's (FreeBSD 9.0) struct kinfo_proc, in kernel-sized types: musl's sigset_t, dev_t and rusage are Linux's.
#ifndef MGPS4_SYS_USER_H
#define MGPS4_SYS_USER_H
#include_next <sys/user.h>
#include <stdint.h>

#define P_TRACED 0x00800

struct kinfo_timeval
{
	int64_t tv_sec;
	int64_t tv_usec;
};

struct kinfo_rusage
{
	struct kinfo_timeval ru_utime;
	struct kinfo_timeval ru_stime;
	long ru_counters[14];
};

struct kinfo_proc
{
	int ki_structsize;
	int ki_layout;
	void *ki_args;
	void *ki_paddr;
	void *ki_addr;
	void *ki_tracep;
	void *ki_textvp;
	void *ki_fd;
	void *ki_vmspace;
	void *ki_wchan;
	int32_t ki_pid;
	int32_t ki_ppid;
	int32_t ki_pgid;
	int32_t ki_tpgid;
	int32_t ki_sid;
	int32_t ki_tsid;
	short ki_jobc;
	short ki_spare_short1;
	uint32_t ki_tdev;
	uint32_t ki_siglist[4];
	uint32_t ki_sigmask[4];
	uint32_t ki_sigignore[4];
	uint32_t ki_sigcatch[4];
	uint32_t ki_uid;
	uint32_t ki_ruid;
	uint32_t ki_svuid;
	uint32_t ki_rgid;
	uint32_t ki_svgid;
	short ki_ngroups;
	short ki_spare_short2;
	uint32_t ki_groups[16];
	uint64_t ki_size;
	int64_t ki_rssize;
	int64_t ki_swrss;
	int64_t ki_tsize;
	int64_t ki_dsize;
	int64_t ki_ssize;
	uint16_t ki_xstat;
	uint16_t ki_acflag;
	uint32_t ki_pctcpu;
	uint32_t ki_estcpu;
	uint32_t ki_slptime;
	uint32_t ki_swtime;
	int ki_spareint1;
	uint64_t ki_runtime;
	struct kinfo_timeval ki_start;
	struct kinfo_timeval ki_childtime;
	long ki_flag;
	long ki_kiflag;
	int ki_traceflag;
	char ki_stat;
	signed char ki_nice;
	char ki_lock;
	char ki_rqindex;
	unsigned char ki_oncpu;
	unsigned char ki_lastcpu;
	char ki_tdname[17];
	char ki_wmesg[9];
	char ki_login[18];
	char ki_lockname[9];
	char ki_comm[20];
	char ki_emul[17];
	char ki_loginclass[18];
	char ki_sparestrings[50];
	int ki_spareints[9];
	uint32_t ki_cr_flags;
	int ki_jid;
	int ki_numthreads;
	int32_t ki_tid;
	unsigned char ki_pri[4];
	struct kinfo_rusage ki_rusage;
	struct kinfo_rusage ki_rusage_ch;
	void *ki_pcb;
	void *ki_kstack;
	void *ki_udata;
	void *ki_tdaddr;
	void *ki_spareptrs[6];
	long ki_sparelongs[12];
	long ki_sflag;
	long ki_tdflags;
};
_Static_assert(sizeof(struct kinfo_proc) == 1088, "FreeBSD 9 amd64 KINFO_PROC_SIZE");
#endif
