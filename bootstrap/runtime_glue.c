// The link --wraps mmap, mprotect, sysconf, sysctlbyname and stat to the versions here.
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <errno.h>
#include <dlfcn.h>
#include <link.h>
#include <elf.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdlib.h>
#include <pthread.h>

int sceKernelDebugOutText(int, const char *);

static void Log(const char *format, ...)
{
	char text[256];
	va_list args;
	va_start(args, format);
	vsnprintf(text, sizeof(text), format, args);
	va_end(args);
	sceKernelDebugOutText(0, text);
}

// The PS4 refuses PROT_NONE anonymous mappings, the GC's reservations: reserve virtual ranges and back them on mprotect.
#define MAX_RESERVED 16
static struct { char *start, *end; } s_reserved[MAX_RESERVED];
static int s_reservedCount;
int32_t sceKernelReserveVirtualRange(void **, size_t, int32_t, size_t);
void *__real_mmap(void *, size_t, int, int, int, off_t);
int __real_mprotect(void *, size_t, int);

static int IsReserved(void *addr)
{
	for (int i = 0; i < s_reservedCount; i++)
		if ((char *)addr >= s_reserved[i].start && (char *)addr < s_reserved[i].end) return 1;
	return 0;
}

void *__wrap_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
	if (prot == PROT_NONE && (flags & MAP_ANON) && !(flags & MAP_FIXED) && s_reservedCount < MAX_RESERVED)
	{
		void *start = addr;
		if (sceKernelReserveVirtualRange(&start, (len + 0x3fff) & ~(size_t)0x3fff, 0, 0x4000) == 0)
		{
			s_reserved[s_reservedCount].start = (char *)start;
			s_reserved[s_reservedCount++].end = (char *)start + len;
			return start;
		}
	}
	if (prot == PROT_NONE && (flags & MAP_FIXED) && IsReserved(addr))
		return __real_mprotect(addr, len, PROT_NONE) == 0 ? addr : MAP_FAILED;
	void *result = __real_mmap(addr, len, prot, flags, fd, off);
	if (result == MAP_FAILED) Log("runtime: mmap %p 0x%zx prot %d flags 0x%x failed, errno %d\n", addr, len, prot, flags, errno);
	return result;
}

// Committing reserved pages maps fresh zeroed memory over them; the GC only commits pages that are not committed.
int __wrap_mprotect(void *addr, size_t len, int prot)
{
	if (prot != PROT_NONE && IsReserved(addr))
	{
		void *result = __real_mmap(addr, len, prot, MAP_ANON | MAP_FIXED | MAP_PRIVATE, -1, 0);
		if (result != addr) Log("runtime: commit %p 0x%zx failed, errno %d\n", addr, len, errno);
		return result == addr ? 0 : -1;
	}
	return __real_mprotect(addr, len, prot);
}

// OpenOrbis's musl sysconf reports 1 CPU; answer with the cores the PS4 lets this process use (6 on a base PS4).
int cpuset_getaffinity(int, int, long, size_t, void *);
long __real_sysconf(int);
long __wrap_sysconf(int name)
{
	if (name != _SC_NPROCESSORS_ONLN && name != _SC_NPROCESSORS_CONF) return __real_sysconf(name);
	uint64_t mask[2] = { 0, 0 };
	if (cpuset_getaffinity(3, 2, -1, sizeof(mask), mask) != 0) return __real_sysconf(name);
	return __builtin_popcountll(mask[0]) + __builtin_popcountll(mask[1]);
}

// No cache size sysctl on the PS4 leaves the GC a 256 KB gen0 budget; the Jaguar has 2 MB of L2 per 4-core cluster.
int __real_sysctlbyname(const char *, void *, size_t *, const void *, size_t);
int __wrap_sysctlbyname(const char *name, void *oldp, size_t *oldlenp, const void *newp, size_t newlen)
{
	if (oldp != NULL && oldlenp != NULL && *oldlenp == sizeof(int64_t) && strcmp(name, "hw.l2cachesize") == 0)
	{
		*(int64_t *)oldp = 2 * 1024 * 1024;
		return 0;
	}
	return __real_sysctlbyname(name, oldp, oldlenp, newp, newlen);
}

// OpenOrbis's musl struct stat does not match the kernel's (FreeBSD 9: mode and nlink 2 bytes), so ask the kernel.
struct Ps4Stat
{
	uint32_t dev, ino;
	uint16_t mode, nlink;
	uint32_t uid, gid, rdev;
	struct timespec atim, mtim, ctim;
	int64_t size, blocks;
	uint32_t blksize, flags, gen;
	int32_t lspare;
	struct timespec birthtim;
};
_Static_assert(sizeof(struct Ps4Stat) == 120, "FreeBSD 9 amd64 struct stat");
int32_t sceKernelStat(const char *, void *);
int32_t sceKernelFstat(int32_t, void *);

static int ConvertStat(int32_t result, const struct Ps4Stat *kernel, struct stat *st)
{
	if (result < 0)
	{
		// SCE kernel errors are 0x8002xxxx with the errno in the low bits.
		errno = result & 0xFFFF;
		return -1;
	}
	memset(st, 0, sizeof(*st));
	st->st_dev = kernel->dev;
	st->st_ino = kernel->ino;
	st->st_mode = kernel->mode;
	st->st_nlink = kernel->nlink;
	st->st_uid = kernel->uid;
	st->st_gid = kernel->gid;
	st->st_rdev = kernel->rdev;
	st->st_atim = kernel->atim;
	st->st_mtim = kernel->mtim;
	st->st_ctim = kernel->ctim;
	st->st_size = kernel->size;
	st->st_blocks = kernel->blocks;
	st->st_blksize = kernel->blksize;
	st->st_flags = kernel->flags;
	st->st_gen = kernel->gen;
	st->st_birthtim = kernel->birthtim;
	return 0;
}

int __wrap_stat(const char *path, struct stat *st)
{
	struct Ps4Stat kernelStat;
	return ConvertStat(sceKernelStat(path, &kernelStat), &kernelStat, st);
}

// The PS4 file systems a game reads have no symlinks, so lstat is stat.
int __wrap_lstat(const char *path, struct stat *st)
{
	return __wrap_stat(path, st);
}

int __wrap_fstat(int fd, struct stat *st)
{
	struct Ps4Stat kernelStat;
	return ConvertStat(sceKernelFstat(fd, &kernelStat), &kernelStat, st);
}

// libc's dladdr and dl_iterate_phdr are stubs in a static program; the unwinders need this module and its .eh_frame_hdr.
extern char ps4_image_base[], ps4_image_end[], ps4_ehhdr_start[], ps4_ehhdr_end[];
static Elf64_Phdr s_phdr[2];

int dladdr(const void *addr, Dl_info *info)
{
	if ((const char *)addr < ps4_image_base || (const char *)addr >= ps4_image_end) return 0;
	info->dli_fname = "eboot.bin";
	info->dli_fbase = ps4_image_base;
	info->dli_sname = 0;
	info->dli_saddr = 0;
	return 1;
}

int dl_iterate_phdr(int (*callback)(struct dl_phdr_info *, size_t, void *), void *data)
{
	s_phdr[0].p_type = PT_LOAD;
	s_phdr[0].p_flags = PF_R | PF_X;
	s_phdr[0].p_vaddr = 0;
	s_phdr[0].p_memsz = s_phdr[0].p_filesz = ps4_image_end - ps4_image_base;
	s_phdr[1].p_type = PT_GNU_EH_FRAME;
	s_phdr[1].p_flags = PF_R;
	s_phdr[1].p_vaddr = ps4_ehhdr_start - ps4_image_base;
	s_phdr[1].p_memsz = s_phdr[1].p_filesz = ps4_ehhdr_end - ps4_ehhdr_start;
	struct dl_phdr_info info;
	memset(&info, 0, sizeof(info));
	info.dlpi_addr = (Elf64_Addr)ps4_image_base;
	info.dlpi_name = "eboot.bin";
	info.dlpi_phdr = s_phdr;
	info.dlpi_phnum = 2;
	return callback(&info, sizeof(info), data);
}

// libc++abi's __cxa_thread_atexit needs this and OpenOrbis's musl has none: a pthread key runs each thread's list on exit.
struct ThreadDestructor
{
	void (*destructor)(void *);
	void *object;
	struct ThreadDestructor *next;
};

static pthread_key_t s_destructorKey;
static pthread_once_t s_destructorKeyOnce = PTHREAD_ONCE_INIT;

static void RunThreadDestructors(void *list)
{
	// Destructors that register more set the key again; pthread runs it again for those.
	for (struct ThreadDestructor *entry = list, *next; entry != NULL; entry = next)
	{
		next = entry->next;
		entry->destructor(entry->object);
		free(entry);
	}
}

static void CreateDestructorKey(void)
{
	pthread_key_create(&s_destructorKey, RunThreadDestructors);
}

int __cxa_thread_atexit_impl(void (*destructor)(void *), void *object, void *dso)
{
	(void)dso;
	pthread_once(&s_destructorKeyOnce, CreateDestructorKey);
	struct ThreadDestructor *entry = malloc(sizeof(*entry));
	if (entry == NULL)
		return -1;
	entry->destructor = destructor;
	entry->object = object;
	entry->next = pthread_getspecific(s_destructorKey);
	return pthread_setspecific(s_destructorKey, entry);
}
