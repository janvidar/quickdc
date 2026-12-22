/*
 * A length that went negative is "all of it" to glibc, so nothing shows here of
 * what is a write past the block elsewhere. Linked in with --wrap=strndup.
 */
#include <cstdio>
#include <sys/types.h>

extern "C" char* __real_strndup(const char*, size_t);

extern "C" char* __wrap_strndup(const char* s, size_t n)
{
	if (static_cast<ssize_t>(n) < 0)
	{
		fprintf(stderr, "ERROR: strndup() of a negative length, %zd\n", static_cast<ssize_t>(n));
		__builtin_trap();
	}
	return __real_strndup(s, n);
}
