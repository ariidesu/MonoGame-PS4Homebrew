// The out-of-line libc++ pieces this layer uses; libc++.a would pull in a second libunwind beside the runtime's.
#include <stdlib.h>
#include <new>

void* operator new(size_t size)
{
	void* block = malloc(size ? size : 1);
	if (block == nullptr)
		abort();
	return block;
}

void* operator new[](size_t size)
{
	return operator new(size);
}

extern "C" [[noreturn]] void mgps4_vector_length_error() __asm__("_ZNKSt3__120__vector_base_commonILb1EE20__throw_length_errorEv");
extern "C" [[noreturn]] void mgps4_string_length_error() __asm__("_ZNKSt3__121__basic_string_commonILb1EE20__throw_length_errorEv");

void mgps4_vector_length_error()
{
	abort();
}

void mgps4_string_length_error()
{
	abort();
}
