#include <emmintrin.h>
typedef __SIZE_TYPE__ size;

// Leaf libc routines run as guest code, avoiding ~130 ns of bridge crossing per
// call. They must stay position independent, call nothing and touch no data:
// tools/gen-fastlibc.py extracts their machine code into src/fastlibc.h
// because Apple's linker can no longer produce i386 images.
int mac32_fast_strncasecmp(const char *a, const char *b, unsigned long n)
{
	while (n--) {
		unsigned x = (unsigned char)*a++, y = (unsigned char)*b++;
		if (x - 'A' < 26u) x += 32;
		if (y - 'A' < 26u) y += 32;
		if (x != y) return (int)x - (int)y;
		if (!x) return 0;
	}
	return 0;
}

int mac32_fast_strcasecmp(const char *a, const char *b)
{
	for (;;) {
		unsigned x = (unsigned char)*a++, y = (unsigned char)*b++;
		if (x - 'A' < 26u) x += 32;
		if (y - 'A' < 26u) y += 32;
		if (x != y) return (int)x - (int)y;
		if (!x) return 0;
	}
}

void *mac32_fast_memset(void *d, int c, size n)
{
	unsigned char *p = d, *end = p + n;
	if (n < 16) {
		if (n >= 8) { __m128i v = _mm_set1_epi8((char)c); _mm_storel_epi64((void *)p, v); _mm_storel_epi64((void *)(end - 8), v); return d; }
		while (p < end) { *(volatile unsigned char *)p = (unsigned char)c; p++; }
		return d;
	}
	__m128i v = _mm_set1_epi8((char)c);
	_mm_storeu_si128((void *)p, v);
	p = (unsigned char *)(((size)p + 16) & ~(size)15);
	for (; (size)(end - p) >= 64 && p < end; p += 64) {
		_mm_store_si128((void *)p, v);
		_mm_store_si128((void *)(p + 16), v);
		_mm_store_si128((void *)(p + 32), v);
		_mm_store_si128((void *)(p + 48), v);
	}
	for (; p + 16 <= end; p += 16) _mm_store_si128((void *)p, v);
	_mm_storeu_si128((void *)(end - 16), v);
	return d;
}

// Overlap is allowed: on the Mac memcpy is memmove, and games came to rely on it.
void *mac32_fast_memmove(void *d, const void *s, size n)
{
	unsigned char *p = d;
	const unsigned char *q = s;
	if (n < 16) {
		if (n >= 8) {
			__m128i a = _mm_loadl_epi64((const void *)q), b = _mm_loadl_epi64((const void *)(q + n - 8));
			_mm_storel_epi64((void *)p, a), _mm_storel_epi64((void *)(p + n - 8), b);
		} else if (n >= 4) {
			unsigned a = *(const unsigned *)q, b = *(const unsigned *)(q + n - 4);
			*(unsigned *)p = a, *(unsigned *)(p + n - 4) = b;
		} else if (n) {
			unsigned char a = q[0], b = q[n >> 1], c = q[n - 1];
			p[0] = a, p[n >> 1] = b, p[n - 1] = c;
		}
		return d;
	}
	__m128i first = _mm_loadu_si128((const void *)q), last = _mm_loadu_si128((const void *)(q + n - 16));
	if ((size)(p - q) >= n) {			// not onto the bytes still to be read
		size i = 16 - ((size)p & 15);
		for (; i + 64 <= n; i += 64) {
			__m128i a = _mm_loadu_si128((const void *)(q + i)), b = _mm_loadu_si128((const void *)(q + i + 16));
			__m128i c = _mm_loadu_si128((const void *)(q + i + 32)), e = _mm_loadu_si128((const void *)(q + i + 48));
			_mm_store_si128((void *)(p + i), a), _mm_store_si128((void *)(p + i + 16), b);
			_mm_store_si128((void *)(p + i + 32), c), _mm_store_si128((void *)(p + i + 48), e);
		}
		for (; i + 16 <= n; i += 16) _mm_store_si128((void *)(p + i), _mm_loadu_si128((const void *)(q + i)));
	} else {
		size i = n;
		for (; i >= 64 + 16; i -= 64) {
			__m128i a = _mm_loadu_si128((const void *)(q + i - 16)), b = _mm_loadu_si128((const void *)(q + i - 32));
			__m128i c = _mm_loadu_si128((const void *)(q + i - 48)), e = _mm_loadu_si128((const void *)(q + i - 64));
			_mm_storeu_si128((void *)(p + i - 16), a), _mm_storeu_si128((void *)(p + i - 32), b);
			_mm_storeu_si128((void *)(p + i - 48), c), _mm_storeu_si128((void *)(p + i - 64), e);
		}
		for (; i > 16; i -= i < 32 ? i - 16 : 16)
			_mm_storeu_si128((void *)(p + i - 16), _mm_loadu_si128((const void *)(q + i - 16)));
	}
	_mm_storeu_si128((void *)p, first);
	_mm_storeu_si128((void *)(p + n - 16), last);
	return d;
}

int mac32_fast_memcmp(const void *a, const void *b, size n)
{
	const unsigned char *p = a, *q = b;
	size i = 0;
	for (; i + 16 <= n; i += 16)
		if (_mm_movemask_epi8(_mm_cmpeq_epi8(_mm_loadu_si128((const void *)(p + i)), _mm_loadu_si128((const void *)(q + i)))) != 0xffff) break;
	for (; i < n; i++) if (p[i] != q[i]) return p[i] - q[i];
	return 0;
}

// Aligned loads never reach into a page the string does not.
size mac32_fast_strlen(const char *s)
{
	const __m128i *p = (const void *)((size)s & ~(size)15), zero = _mm_setzero_si128();
	unsigned m = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(_mm_load_si128(p), zero)) >> ((size)s & 15);
	if (m) return (size)__builtin_ctz(m);
	do m = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(_mm_load_si128(++p), zero)); while (!m);
	return (size)((const char *)p - s) + (size)__builtin_ctz(m);
}

int mac32_fast_strcmp(const char *a, const char *b)
{
	const unsigned char *p = (const void *)a, *q = (const void *)b;
	while (*p && *p == *q) p++, q++;
	return *p - *q;
}

size mac32_fast_wcslen(const int *s)
{
	size n = 0;
	while (s[n]) n++;
	return n;
}
