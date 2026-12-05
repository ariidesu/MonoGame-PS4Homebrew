#include_next <sys/mman.h>
// PS4 fix: FreeBSD values (OpenOrbis has Linux ones for madvise and some mmap flags).
#undef MAP_NORESERVE
#define MAP_NORESERVE 0
#undef MAP_STACK
#define MAP_STACK 0x400
#undef MAP_HUGETLB
#undef MADV_FREE
#undef MADV_REMOVE
#undef MADV_DONTFORK
#undef MADV_DOFORK
#undef MADV_MERGEABLE
#undef MADV_UNMERGEABLE
#undef MADV_HUGEPAGE
#undef MADV_NOHUGEPAGE
#undef MADV_DONTDUMP
#undef MADV_DODUMP
#undef MADV_WIPEONFORK
#undef MADV_KEEPONFORK
#undef MADV_COLD
#undef MADV_PAGEOUT
#define MADV_FREE 5
#define MADV_NOSYNC 6
#define MADV_AUTOSYNC 7
#define MADV_NOCORE 8
#define MADV_CORE 9
