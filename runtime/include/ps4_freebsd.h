// OpenOrbis's libc++ undefines __FreeBSD__ for its musl libc; the runtime's C++ needs it back, after libc++'s locale headers.
#ifndef MGPS4_FREEBSD_H
#define MGPS4_FREEBSD_H
#include <__config>
#include <__locale>
#include <locale>
#include <__threading_support>
#define __FreeBSD__ 12
#endif
