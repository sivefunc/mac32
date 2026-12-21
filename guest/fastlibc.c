#include <emmintrin.h>
typedef __SIZE_TYPE__ size;

// Leaf libc routines run as guest code, avoiding ~130 ns of bridge crossing per
// call. They must call nothing outside this file and touch no data but constants:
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

char *mac32_fast_strcpy(char *d, const char *s)
{
	return mac32_fast_memmove(d, s, mac32_fast_strlen(s) + 1);
}

char *mac32_fast_strcat(char *d, const char *s)
{
	mac32_fast_strcpy(d + mac32_fast_strlen(d), s);
	return d;
}

// Copies up to the end of s, which may have no room for the terminator, and clears the rest.
char *mac32_fast_strncpy(char *d, const char *s, size n)
{
	size i = 0;
	while (i < n && s[i]) i++;
	mac32_fast_memmove(d, s, i);
	mac32_fast_memset(d + i, 0, n - i);
	return d;
}

int mac32_fast_strncmp(const char *a, const char *b, size n)
{
	for (; n; n--, a++, b++) {
		unsigned char x = (unsigned char)*a, y = (unsigned char)*b;
		if (x != y) return x - y;
		if (!x) break;
	}
	return 0;
}

char *mac32_fast_strchr(const char *s, int c)
{
	for (;; s++) {
		if (*s == (char)c) return (char *)s;
		if (!*s) return 0;
	}
}

char *mac32_fast_strrchr(const char *s, int c)
{
	const char *found = 0;
	do if (*s == (char)c) found = s; while (*s++);
	return (char *)found;
}

typedef int compare(const void *, const void *);
#define NOINLINE __attribute__((noinline)) static

NOINLINE void sort_step4(int *p, size n, compare *cmp, size gap)
{
	int moving;
	for (size i = gap; i < n; i++) {
		size j = i;
		moving = p[i];
		for (; j >= gap && cmp(p + j - gap, &moving) > 0; j -= gap) p[j] = p[j - gap];
		p[j] = moving;
	}
}

NOINLINE void sort_step(char *b, size n, size sz, compare *cmp, char *moving, size gap)
{
	for (size i = gap; i < n; i++) {
		size j = i;
		mac32_fast_memmove(moving, b + i * sz, sz);
		for (; j >= gap && cmp(b + (j - gap) * sz, moving) > 0; j -= gap) mac32_fast_memmove(b + j * sz, b + (j - gap) * sz, sz);
		mac32_fast_memmove(b + j * sz, moving, sz);
	}
}

// A shell sort: the order it leaves equal elements in is the order they are drawn
// in, so keep the steps. The comparator gets a copy of the moving element second.
void mac32_fast_qsort(void *base, size n, size sz, compare *cmp)
{
	if (n < 2 || !sz) return;
	char *moving = sz == 4 ? 0 : __builtin_alloca(sz);
#define STEP(gap) if (n > gap) { if (moving) sort_step(base, n, sz, cmp, moving, gap); else sort_step4(base, n, cmp, gap); }
	STEP(701) STEP(301) STEP(132) STEP(57) STEP(23) STEP(10) STEP(4) STEP(1)
}

// CUtlRBTree::Find for the engine's two font caches, with their LessFunc built in:
// the originals call it through a pointer up to twice a level, 600 times a frame.
// MEMO remembers where each key was. An index is only trusted if that node of this
// very tree is in use and has the key, so a stale one costs a search, nothing more.
struct tree { void *less; const unsigned char *nodes; int allocated, grow; unsigned short root, count, first_free, total; };
struct links { unsigned short left, right, parent, tag; };
struct width_node { struct links l; int ch, abc; };				// COSXFont::abc_cache_t
struct glyph_node { struct links l; unsigned font; int ch; char rest[24]; };	// CFontTextureCache::cacheentry_t
#define MEMO ((unsigned short *)0x5eed0000)	// src/fastlibc.c puts the real address here
static inline unsigned slot(unsigned a, unsigned b) { return ((a ^ b * 0x01000193u) * 0x9e3779b1u) >> 20; }

unsigned mac32_fast_find_char_width(const struct tree *t, const int *key)
{
	const struct width_node *nodes = (const void *)t->nodes, *n;
	unsigned at = slot((unsigned)t, (unsigned)*key), i = MEMO[at];
	if (i < t->total && t->root != 0xffff && nodes[i].ch == *key && nodes[i].l.left != i) return i;
	for (i = t->root; i != 0xffff; i = *key < n->ch ? n->l.left : n->l.right) {
		n = &nodes[i];
		if (n->ch == *key) { MEMO[at] = (unsigned short)i; break; }
	}
	return i;
}

unsigned mac32_fast_find_glyph(const struct tree *t, const unsigned *key)	// ordered by font, then character
{
	const struct glyph_node *nodes = (const void *)t->nodes, *n;
	unsigned at = slot(key[0], key[1]), i = MEMO[at];
	if (i < t->total && t->root != 0xffff && nodes[i].ch == (int)key[1] && nodes[i].font == key[0] && nodes[i].l.left != i) return i;
	i = t->root;
	while (i != 0xffff) {
		n = &nodes[i];
		if (key[0] != n->font) i = key[0] < n->font ? n->l.left : n->l.right;
		else if ((int)key[1] != n->ch) i = (int)key[1] < n->ch ? n->l.left : n->l.right;
		else { MEMO[at] = (unsigned short)i; break; }
	}
	return i;
}

// The client's ConcatTransforms (drawing only), with the arithmetic of concat_transforms in patches/goldsrc_client_math.c.
void mac32_fast_concat_transforms(const float a[3][4], const float b[3][4], float out[3][4])
{
	__m128d low[3], high[3];
	__m128 rows[3];
	for (int k = 0; k < 3; k++) {
		__m128 r = _mm_loadu_ps(b[k]);
		low[k] = _mm_cvtps_pd(r), high[k] = _mm_cvtps_pd(_mm_movehl_ps(r, r));
	}
	for (int i = 0; i < 3; i++) {
		__m128d x = _mm_cvtps_pd(_mm_load1_ps(&a[i][0])), y = _mm_cvtps_pd(_mm_load1_ps(&a[i][1])), z = _mm_cvtps_pd(_mm_load1_ps(&a[i][2]));
		__m128d l = _mm_add_pd(_mm_add_pd(_mm_mul_pd(x, low[0]), _mm_mul_pd(y, low[1])), _mm_mul_pd(z, low[2]));
		__m128d h = _mm_add_pd(_mm_add_pd(_mm_mul_pd(x, high[0]), _mm_mul_pd(y, high[1])), _mm_mul_pd(z, high[2]));
		__m128d moved = _mm_add_sd(_mm_unpackhi_pd(h, h), _mm_cvtss_sd(_mm_setzero_pd(), _mm_load_ss(&a[i][3])));
		rows[i] = _mm_movelh_ps(_mm_cvtpd_ps(l), _mm_cvtpd_ps(_mm_unpacklo_pd(h, moved)));
	}
	for (int i = 0; i < 3; i++) _mm_storeu_ps(out[i], rows[i]);
}

// CL_InterpolateModel's arithmetic, for patches/goldsrc_exact.c: from is the older
// update and to the newer one, passed is the time since from. The original works in
// extended precision and rounds to float. This works in double and answers only if
// everything within its worst error rounds to the same float; otherwise it returns 2
// and the original runs. 0 and 1 are the original's own results.
struct update { float time, origin[3], angles[3]; };
static inline int same_float(double x, double error, float *out)
{
	float low = (float)(x - error), high = (float)(x + error);
	*out = low;
	return low == high && low != 0;		// 0 has two signs
}
int mac32_fast_interpolate(const struct update *to, const struct update *from, float to_time, float from_time, float passed, float *out)
{
	float r[6], frac;
	if (to_time == from_time) {
		for (int i = 0; i < 3; i++) out[i] = to->origin[i], out[3 + i] = to->angles[i];
		return 1;
	}
	double part = (double)passed / ((double)to_time - from_time);
	if (part < 0) return 0;
	if (part >= 1 + 0x1p-40) frac = 1;
	else if (passed == 0) frac = (float)part;	// -0 when the newer update has the lower time
	else if (!same_float(part, part * 0x1p-50, &frac)) return 2;
	for (int i = 0; i < 3; i++) {
		double a = from->origin[i], b = to->origin[i];
		float delta;
		if (a == b) { r[i] = (float)(a + frac * (b - a)); continue; }	// exact, and gives a zero the right sign
		if (!same_float(b - a, (__builtin_fabs(a) + __builtin_fabs(b)) * 0x1p-52, &delta)) return 2;
		double step = (double)frac * delta;
		if (!same_float(a + step, (__builtin_fabs(a) + __builtin_fabs(step)) * 0x1p-50, &r[i])) return 2;
	}
	for (int i = 0; i < 3; i++) {
		double a = from->angles[i], b = to->angles[i], turn = b - a, error = (__builtin_fabs(a) + __builtin_fabs(b) + 720) * 0x1p-50;
		if (a == b) {
			if (!(__builtin_fabs(a) <= 180)) return 2;
			r[3 + i] = (float)(a + frac * (b - a));
			continue;
		}
		if (__builtin_fabs(__builtin_fabs(turn) - 180) <= error) return 2;
		if (turn > 180) turn -= 360;
		else if (turn < -180) turn += 360;
		if (!same_float(a + turn * frac, error, &r[3 + i]) || !(__builtin_fabsf(r[3 + i]) <= 180)) return 2;
	}
	for (int i = 0; i < 6; i++) out[i] = r[i];
	return 1;
}
