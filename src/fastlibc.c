// Leaf libc functions the guest can call without leaving 32-bit mode. Crossing to
// the host costs 130 ns or more, and Counter-Strike makes 1600 such calls a frame
// for functions this small. MAC32_NO_FASTLIBC=1 sends them all to the host.
#include "thunks.h"
#include <emmintrin.h>
#include <math.h>
#include <string.h>
#include <sys/mman.h>
#include <wchar.h>
#include "fastlibc.h"

// sin and cos keep their last results in a table looked up by the argument's
// bits, so what the guest gets is always exactly what the host computed.
enum { ENTRIES = 256 };
struct entry { uint64_t x; double y; };
static struct entry *tables[2];			// sin, cos

static unsigned slot(uint64_t x) { return (((uint32_t)x ^ (uint32_t)(x >> 32)) * 0x9e3779b1u) >> 24; }

static void fill(struct entry *table, double (*fn)(double), uint32_t *a, struct hres *r)
{
	struct entry e;
	double x;
	memcpy(&x, a, 8), memcpy(&e.x, a, 8);
	r->st0 = e.y = fn(x);
	r->flags |= F_ST0;
	// in one piece: another thread may be reading it
	_mm_store_si128((__m128i *)&table[slot(e.x)], _mm_loadu_si128((const __m128i *)&e));
}
static void fill_sin(uint32_t *a, struct hres *r) { fill(tables[0], sin, a, r); }
static void fill_cos(uint32_t *a, struct hres *r) { fill(tables[1], cos, a, r); }
static struct hfn misses[2] = { R("sin (first time)", fill_sin), R("cos (first time)", fill_cos) };

static g32 cached_math(int which, g32 (*stub)(struct hfn *))
{
	g32 page = low_pages(4096, PROT_READ | PROT_WRITE);
	tables[which] = G2H(page);
	if (which == 1) tables[1][0].y = 1;	// an empty entry reads as f(0)
	uint8_t code[] = {
		0x8b, 0x44, 0x24, 0x04,				// mov 4(%esp), %eax
		0x33, 0x44, 0x24, 0x08,				// xor 8(%esp), %eax
		0x69, 0xc0, 0xb1, 0x79, 0x37, 0x9e,		// imul $0x9e3779b1, %eax, %eax
		0xc1, 0xe8, 0x18,				// shr $24, %eax
		0xc1, 0xe0, 0x04,				// shl $4, %eax
		0x66, 0x0f, 0x6f, 0x88, 0, 0, 0, 0,		// movdqa table(%eax), %xmm1
		0xf3, 0x0f, 0x7e, 0x44, 0x24, 0x04,		// movq 4(%esp), %xmm0
		0x66, 0x0f, 0x76, 0xc1,				// pcmpeqd %xmm1, %xmm0
		0x66, 0x0f, 0xd7, 0xc0,				// pmovmskb %xmm0, %eax
		0xfe, 0xc0,					// inc %al
		0x0f, 0x85, 0, 0, 0, 0,				// jnz miss
		0x66, 0x0f, 0x17, 0x4c, 0x24, 0x04,		// movhpd %xmm1, 4(%esp)
		0xdd, 0x44, 0x24, 0x04,				// fldl 4(%esp)
		0xc3,						// ret
	};
	enum { TABLE = 24, MISS = 46 };
	static g32 pages;
	if (!pages) pages = low_pages(4096, PROT_READ | PROT_WRITE | PROT_EXEC);
	g32 at = pages + 128 * (g32)which, miss = stub(&misses[which]) - (at + MISS + 4);
	memcpy(code + TABLE, &page, 4);
	memcpy(code + MISS, &miss, 4);
	memcpy(G2H(at), code, sizeof code);
	return at;
}

// The guest code for a host function, or 0. stub makes a host stub; the caller holds its lock.
g32 fastlibc_code_for(const char *name, g32 (*stub)(struct hfn *))
{
	static g32 base;
	if (getenv("MAC32_NO_FASTLIBC")) return 0;
	if (!strcmp(name, "_sin")) return cached_math(0, stub);
	if (!strcmp(name, "_cos")) return cached_math(1, stub);
	if (!strcmp(name, "_memcpy")) name = "_memmove";
	for (unsigned i = 0; i < sizeof fastlibc_syms / sizeof *fastlibc_syms; i++) {
		if (strcmp(name, fastlibc_syms[i].name)) continue;
		if (!base) {
			base = low_pages(sizeof fastlibc_code, PROT_READ | PROT_WRITE | PROT_EXEC);
			memcpy(G2H(base), fastlibc_code, sizeof fastlibc_code);
		}
		return base + fastlibc_syms[i].offset;
	}
	return 0;
}

// Compares every function with the host's on random input, sizes and overlaps.
int fastlibc_test(void)
{
	enum { SIZE = 1024, RUNS = 200000 };
	g32 page = low_pages(8192, PROT_READ | PROT_WRITE);
	mprotect(G2H(page + 4096), 4096, PROT_NONE);		// reading past the end shows
	uint8_t *g = G2H(page + 4096 - SIZE), host[SIZE];
	g32 at = H2G(g), f[8];
	static const char *const names[8] = { "_memset", "_memcpy", "_memmove", "_memcmp", "_strlen", "_strcmp", "_wcslen", "_strcasecmp" };
	for (int i = 0; i < 8; i++) f[i] = host_lookup(names[i]);
	g32 trig[2] = { host_lookup("_sin"), host_lookup("_cos") };
	uint64_t s = 88172645463325252u;
#define RND(n) (s ^= s << 13, s ^= s >> 7, s ^= s << 17, (uint32_t)((s >> 32) % (n)))
#define SIGN(x) (((x) > 0) - ((x) < 0))
#define BAD(...) return fprintf(stderr, "fastlibc: " __VA_ARGS__), fputc('\n', stderr), 0
	for (int i = 0; i < RUNS; i++) {
		if (!(i % 512)) for (int k = 0; k < SIZE; k++) g[k] = host[k] = (uint8_t)RND(3);
		uint32_t n = RND(4) ? RND(80) : RND(SIZE), a = RND(4) ? RND(SIZE - n + 1) : SIZE - n, b = RND(SIZE - n + 1);
		int k = (int)RND(8), want, got;
		switch (k) {
		case 0: {
			int c = (int)RND(1000);
			memset(host + a, c, n);
			if ((g32)gcall(f[0], 3, at + a, c, n) != at + a) BAD("memset returned something else");
			break;
		}
		case 1: case 2:
			if (RND(2)) b = a + RND(33) < SIZE - n ? a + RND(33) : b;		// close together
			if (b + n > SIZE) b = SIZE - n;
			memmove(host + a, host + b, n);
			if ((g32)gcall(f[k], 3, at + a, at + b, n) != at + a) BAD("memmove returned something else");
			break;
		case 3:
			if (RND(2)) memcpy(g + a, g + b, n), memcpy(host + a, g + a, n);
			if (n && RND(2)) g[a + n - 1] ^= 0x80, host[a + n - 1] = g[a + n - 1];
			want = memcmp(host + a, host + b, n), got = (int)gcall(f[3], 3, at + a, at + b, n);
			if (SIGN(want) != SIGN(got)) BAD("memcmp %d, not %d", got, want);
			break;
		default: {
			g[SIZE - 1] = host[SIZE - 1] = 0;
			a %= SIZE, b %= SIZE;
			if (k == 6) {
				a = SIZE - 4 - 4 * RND(60);
				memset(g + SIZE - 4, 0, 4), memset(host + SIZE - 4, 0, 4);
				want = (int)wcslen((wchar_t *)(g + a)), got = (int)gcall(f[6], 1, at + a);
			} else if (k == 4) want = (int)strlen((char *)g + a), got = (int)gcall(f[4], 1, at + a);
			else {
				want = k == 5 ? strcmp((char *)g + a, (char *)g + b) : strcasecmp((char *)g + a, (char *)g + b);
				got = (int)gcall(f[k], 2, at + a, at + b);
				want = SIGN(want), got = SIGN(got);
			}
			if (want != got) BAD("%s %d, not %d", names[k] + 1, got, want);
		}
		}
		if (memcmp(g, host, SIZE)) BAD("%s(%u, %u, %u) wrote something else", names[k] + 1, a, b, n);
		// a few angles again and again, and new ones that push them out
		double x = RND(4) ? (double)(float)((int)RND(40) - 20) * 0.1 : (double)RND(1u << 31) * 1e-6, y;
		if (!RND(50)) x = -0.0;
		uint32_t bits[2];
		memcpy(bits, &x, 8);
		gcallv(trig[k & 1], 2, bits, &y);
		double expect = k & 1 ? cos(x) : sin(x);
		if (memcmp(&y, &expect, 8)) BAD("%s(%a) is %a, not %a", k & 1 ? "cos" : "sin", x, y, expect);
	}
	mprotect(G2H(page + 4096), 4096, PROT_READ | PROT_WRITE);
	low_free(page);
	return 1;
}
