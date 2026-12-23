// Leaf libc functions the guest can call without leaving 32-bit mode. Crossing to
// the host costs 130 ns or more, and Counter-Strike makes 1600 such calls a frame
// for functions this small. MAC32_NO_FASTLIBC=1 sends them all to the host.
#include "thunks.h"
#include <emmintrin.h>
#include <ctype.h>
#include <math.h>
#include <string.h>
#include <sys/mman.h>
#include <wchar.h>
#include "fastlibc.h"
#include "../patches/bone_math.h"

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

// ASCII is the same in every locale the game may pick; the host answers for the rest.
static g32 cached_case(int upper, struct hfn *host, g32 (*stub)(struct hfn *))
{
	static g32 page;
	if (!page) page = low_pages(4096, PROT_READ | PROT_WRITE | PROT_EXEC);
	uint8_t code[] = {
		0x8b, 0x44, 0x24, 0x04,				// mov 4(%esp), %eax
		0x83, 0xf8, 0x7f,				// cmp $127, %eax
		0x77, 0x08,					// ja miss
		0x0f, 0xb6, 0x80, 0, 0, 0, 0,			// movzbl table(%eax), %eax
		0xc3,						// ret
		0xe9, 0, 0, 0, 0,				// miss: jmp host
	};
	g32 at = page + 256 * (g32)upper, table = at + 128;
	uint8_t *t = G2H(table);
	for (int c = 0; c < 128; c++) t[c] = (uint8_t)(upper ? c >= 'a' && c <= 'z' ? c - 32 : c : c >= 'A' && c <= 'Z' ? c + 32 : c);
	g32 miss = stub(host) - (at + sizeof code);
	memcpy(code + 12, &table, 4);
	memcpy(code + sizeof code - 4, &miss, 4);
	memcpy(G2H(at), code, sizeof code);
	return at;
}
static int host_tolower(int c) { return tolower(c); }
static int host_toupper(int c) { return toupper(c); }
static struct hfn case_misses[2] = { G("tolower (not ASCII)", host_tolower, "i:i"), G("toupper (not ASCII)", host_toupper, "i:i") };

// The guest code for a host function, or 0. stub makes a host stub; the caller holds its lock.
g32 fastlibc_code_for(const char *name, g32 (*stub)(struct hfn *))
{
	static g32 base;
	if (getenv("MAC32_NO_FASTLIBC")) return 0;
	if (!strcmp(name, "_sin")) return cached_math(0, stub);
	if (!strcmp(name, "_cos")) return cached_math(1, stub);
	if (!strcmp(name, "_tolower") || !strcmp(name, "___tolower") || !strcmp(name, "_toupper") || !strcmp(name, "___toupper")) {
		static g32 at[2];
		int upper = strstr(name, "upper") != NULL;
		return at[upper] ? at[upper] : (at[upper] = cached_case(upper, &case_misses[upper], stub));
	}
	if (!strcmp(name, "_memcpy")) name = "_memmove";
	for (unsigned i = 0; i < sizeof fastlibc_syms / sizeof *fastlibc_syms; i++) {
		if (strcmp(name, fastlibc_syms[i].name)) continue;
		if (!base) {
			base = low_pages(sizeof fastlibc_code, PROT_READ | PROT_WRITE | PROT_EXEC);
			memcpy(G2H(base), fastlibc_code, sizeof fastlibc_code);
			for (unsigned k = 0; k < sizeof fastlibc_fixups / sizeof *fastlibc_fixups; k++) *(uint32_t *)G2H(base + fastlibc_fixups[k]) += base;
			g32 memo = low_pages(8192, PROT_READ | PROT_WRITE);
			for (unsigned k = 0; k < sizeof fastlibc_memo / sizeof *fastlibc_memo; k++) memcpy(G2H(base + fastlibc_memo[k]), &memo, 4);
		}
		return base + fastlibc_syms[i].offset;
	}
	return 0;
}

static uint64_t random_bits(uint64_t *s) { return *s ^= *s << 13, *s ^= *s >> 7, *s ^= *s << 17; }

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
#define RND(n) ((uint32_t)((random_bits(&s) >> 32) % (n)))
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
	// Names that mostly agree, in both cases and with any other bytes, up to the page's end.
	g32 no_case = host_lookup("_strcasecmp"), no_case_n = host_lookup("_strncasecmp");
	for (int i = 0; i < RUNS; i++) {
		static const char around[] = "@AZ[`az{Mm";
		uint32_t len = RND(3) ? RND(24) : RND(70), room = RND(3), a = SIZE - 1 - len - (RND(2) ? 0 : RND(200)), b = RND(200);
		if (room) { uint32_t was = a; a = b, b = was; }
		for (uint32_t k = 0; k < len; k++) {
			uint8_t c = RND(3) ? (uint8_t)around[RND(10)] : (uint8_t)(1 + RND(255));
			g[a + k] = c, g[b + k] = isalpha(c) && c < 128 && RND(2) ? c ^ 32 : c;
		}
		g[a + len] = g[b + len] = 0;
		for (uint32_t k = RND(3); k-- && len;) {
			uint32_t where = RND(2) ? a : b;
			where += RND(len);
			g[where] = RND(6) ? (uint8_t)RND(256) : 0;
		}
		uint32_t n = RND(3) ? RND(80) : ~0u - RND(5);
		int want[2] = { 0, 0 };
		for (int which = 0; which < 2; which++)
			for (uint32_t k = 0; which || k < n; k++) {
				int x = g[a + k], y = g[b + k];
				x += x >= 'A' && x <= 'Z' ? 32 : 0, y += y >= 'A' && y <= 'Z' ? 32 : 0;
				if ((want[which] = x - y) || !x) break;
			}
		int got_n = (int)gcall(no_case_n, 3, at + a, at + b, n), got = (int)gcall(no_case, 2, at + a, at + b);
		if (got_n != want[0] || got != want[1]) BAD("strcasecmp %d and strncasecmp %d, not %d and %d", got, got_n, want[1], want[0]);
	}
	static const char *const strings[8] = { "_strcpy", "_strcat", "_strncpy", "_strncmp", "_strchr", "_strrchr", "_tolower", "_toupper" };
	for (int i = 0; i < 8; i++) f[i] = host_lookup(strings[i]);
	for (int i = 0; i < RUNS; i++) {
		int k = (int)RND(8);
		if (!(i % 16)) for (int j = 0; j < SIZE; j++) g[j] = host[j] = (uint8_t)(RND(24) ? RND(3) + 0x7f : 0);
		// the source ends right before the unreadable page
		uint32_t a = SIZE - 1 - (RND(4) ? RND(40) : RND(300)), b = RND(300), n = RND(4) ? RND(60) : RND(400);
		g[SIZE - 1] = host[SIZE - 1] = 0;
		uint32_t want, got;
		if (k == 1) g[b + 40] = host[b + 40] = 0;
		switch (k) {
		case 0: strcpy((char *)host + b, (char *)host + a), want = at + b, got = (g32)gcall(f[0], 2, at + b, at + a); break;
		case 1: strcat((char *)host + b, (char *)host + a), want = at + b, got = (g32)gcall(f[1], 2, at + b, at + a); break;
		case 2: strncpy((char *)host + b, (char *)host + a, n), want = at + b, got = (g32)gcall(f[2], 3, at + b, at + a, n); break;
		case 3: {
			int w, x;
			if (RND(2)) b = a;
			w = strncmp((char *)host + a, (char *)host + b, n), x = (int)gcall(f[3], 3, at + a, at + b, n);
			want = (uint32_t)SIGN(w), got = (uint32_t)SIGN(x);
			break;
		}
		case 4: case 5: {
			int c = (int)RND(5);
			c += RND(2) ? 0x7d : 0x17d;
			if (!RND(5)) c = 0;
			char *h = k == 4 ? strchr((char *)host + a, c) : strrchr((char *)host + a, c);
			want = h ? at + (uint32_t)((uint8_t *)h - host) : 0, got = (g32)gcall(f[k], 2, at + a, c);
			break;
		}
		default: {
			int c = (int)RND(258) - 1;
			want = (uint32_t)(k == 6 ? tolower(c) : toupper(c)), got = (uint32_t)gcall(f[k], 1, c);
		}
		}
		if (want != got) BAD("%s is %x, not %x", strings[k] + 1, got, want);
		if (memcmp(g, host, SIZE)) BAD("%s wrote something else", strings[k] + 1);
	}
	mprotect(G2H(page + 4096), 4096, PROT_READ | PROT_WRITE);
	// Sorting by the first byte alone: equal keys must end up where the shell sort leaves them.
	static const uint32_t gaps[8] = { 701, 301, 132, 57, 23, 10, 4, 1 }, sizes[4] = { 1, 4, 12, 40 };
	g32 sort = host_lookup("_qsort"), order = low_pages(4096, PROT_READ | PROT_WRITE | PROT_EXEC);
	static const uint8_t by_first_byte[] = {
		0x8b, 0x44, 0x24, 0x04, 0x8b, 0x4c, 0x24, 0x08,	// mov 4(%esp), %eax; mov 8(%esp), %ecx
		0x0f, 0xb6, 0x00, 0x0f, 0xb6, 0x09,			// movzbl (%eax), %eax; movzbl (%ecx), %ecx
		0x29, 0xc8, 0xc3,					// sub %ecx, %eax; ret
	};
	memcpy(G2H(order), by_first_byte, sizeof by_first_byte);
	for (int run = 0; run < 2000; run++) {
		static uint8_t want[8192];
		uint8_t moving[40], *b = G2H(page);
		uint32_t sz = sizes[RND(4)], n = RND(8) ? RND(60) : RND(8192 / sz + 1), keys = 1 + RND(255);
		for (uint32_t k = 0; k < n * sz; k++) want[k] = b[k] = (uint8_t)RND(k % sz ? 256 : keys);
		for (int k = 0; k < 8; k++) for (uint32_t i = gaps[k], j; i < n; i++) {
			memcpy(moving, want + i * sz, sz);
			for (j = i; j >= gaps[k] && want[(j - gaps[k]) * sz] > moving[0]; j -= gaps[k]) memcpy(want + j * sz, want + (j - gaps[k]) * sz, sz);
			memcpy(want + j * sz, moving, sz);
		}
		gcall(sort, 4, page, n, sz, order);
		if (memcmp(want, b, n * sz)) BAD("qsort of %u elements of %u bytes came out in another order", n, sz);
	}
	// Search trees of up to 90 keys: glyph keys are a font and a character, widths have the character alone.
	for (int run = 0; run < 4000; run++) {
		int glyph = run & 1;
		g32 find = fastlibc_code_for(glyph ? "_find_glyph" : "_find_char_width", NULL), tree = page + 4096 - 32, key = tree - 8;
		uint32_t stride = glyph ? 40 : 16, n = RND(90), nkeys = 0;
		uint8_t *nodes = G2H(page);
		uint32_t *t = G2H(tree), *k = G2H(key);
		t[0] = 0, t[1] = page, t[4] = 0xffff, t[5] = 0xffff;
		struct { uint32_t font; int ch; } keys[90], q;
		for (uint32_t i = 0; i <= n + 20; i++) {
			q.font = RND(3), q.ch = (int)RND(60) - 20;
			q.font += RND(2) ? 0xfffffffeu : 1;
			if (!glyph) q.font = (uint32_t)q.ch;
			k[0] = q.font, k[1] = (uint32_t)q.ch;
			uint32_t want = 0;
			while (want < nkeys && (keys[want].font != q.font || keys[want].ch != q.ch)) want++;
			uint32_t got = (uint32_t)gcall(find, 2, tree, key);
			if (got != (want < nkeys ? want : 0xffff)) BAD("tree search found %u of %u, not %u", got, nkeys, want);
			if (want < nkeys || nkeys == n) continue;
			uint16_t *link = (uint16_t *)&t[4];		// insert it as a leaf
			while (*link != 0xffff) {
				uint16_t *l = (uint16_t *)(nodes + stride * *link);
				int less = !glyph ? q.ch < keys[*link].ch : q.font != keys[*link].font ? q.font < keys[*link].font : q.ch < keys[*link].ch;
				link = l + !less;
			}
			*link = (uint16_t)nkeys;
			uint8_t *node = nodes + stride * nkeys;
			memset(node, 0xff, 4), memcpy(node + 8, k, glyph ? 8 : 4);
			keys[nkeys++] = q;
			((uint16_t *)&t[4])[3] = (uint16_t)nkeys;
		}
	}
	// Three rows of a matrix product, against the same sums in C, also with the output on top of an input.
	for (int run = 0; run < 20000; run++) {
		float *m = G2H(page), want[3][4];
		for (int k = 0; k < 36; k++) m[k] = (float)((int)RND(2000001) - 1000000) * (RND(2) ? 1e-6f : 1.37e-3f);
		const float (*a)[4] = (void *)m, (*b)[4] = (void *)(m + 12);
		for (int i = 0; i < 3; i++) for (int j = 0; j < 4; j++) {
			double sum = (double)a[i][0] * b[0][j] + (double)a[i][1] * b[1][j] + (double)a[i][2] * b[2][j];
			want[i][j] = (float)(j == 3 ? sum + a[i][3] : sum);
		}
		g32 out = page + 48 * RND(3);
		gcall(fastlibc_code_for("_concat_transforms", NULL), 3, page, page + 48, out);
		if (memcmp(want, G2H(out), sizeof want)) BAD("concat_transforms differs from the host");
	}
	// Divisions of 64-bit numbers of every length, and with quotients next to a step
	g32 quotient = host_lookup("___udivdi3"), rest = host_lookup("___umoddi3"), remainder = host_lookup("_fmod");
	for (int i = 0; i < RUNS; i++) {
#define WIDE (random_bits(&s) >> RND(64))
		uint64_t a = WIDE, b = WIDE;
		b += !b;
		if (!RND(4)) a = a / b * b - RND(2);
		uint32_t args[4] = { (uint32_t)a, (uint32_t)(a >> 32), (uint32_t)b, (uint32_t)(b >> 32) };
		uint64_t q = gcallv(quotient, 4, args, NULL), left = gcallv(rest, 4, args, NULL);
		if (q != a / b || left != a % b) BAD("%llu / %llu is %llu, %llu left", (unsigned long long)a, (unsigned long long)b, (unsigned long long)q, (unsigned long long)left);
		double x[2], got, want;
		uint64_t bits[2] = { WIDE ^ (uint64_t)RND(2) << 63, WIDE ^ (uint64_t)RND(2) << 63 };
		switch (RND(7)) {
		case 0: memcpy(x, bits, sizeof x); break;		// any numbers, also none
		case 1: x[0] = (double)(float)((int)RND(2000001) - 1000000) * 0.01, x[1] = RND(2) ? 360 : 256; break;
		case 2: x[0] = (double)RND(1u << 31) * 1.2345e-4, x[1] = 1 + RND(100) * 0.1; break;
		case 3: x[1] = (double)bits[1] * 1e-7 + 1e-9, x[0] = x[1] * RND(1u << 31); break;
		case 4:							// around the limits of its quick way
		case 5: {
			static const int from[4] = { -1070, -860, 850, 940 };
			x[1] = ldexp((double)(WIDE | 1), from[RND(4)] - 40 + (int)RND(80));
			x[0] = x[1] * ldexp((double)(WIDE | 1), (int)RND(40) - 30);
			break;
		}
		default: x[1] = (double)(1 + RND(1000)) * 0.1, x[0] = nextafter(x[1] * RND(1000), RND(2) ? 1e300 : -1e300);
		}
		memcpy(args, x, sizeof x);
		gcallv(remainder, 4, args, &got);
		want = fmod(x[0], x[1]);
		if (memcmp(&got, &want, 8) && !(isnan(got) && isnan(want))) BAD("fmod(%a, %a) is %a, not %a", x[0], x[1], got, want);
	}
	// Wide strings that part early or late, and clearing
	g32 wide = host_lookup("_wcscmp"), clear[2] = { host_lookup("_bzero"), host_lookup("___bzero") };
	for (int run = 0; run < 20000; run++) {
		int *a = G2H(page), *b = G2H(page + 512), n = (int)RND(100);
		for (int k = 0; k < n; k++) a[k] = b[k] = RND(9) ? (int)(1 + RND(400)) : -(int)RND(1u << 31);
		a[n] = b[n] = 0;
		if (RND(3)) (RND(2) ? a : b)[RND((uint32_t)n + 1)] = RND(2) ? 0 : (int)RND(500);
		if ((int)gcall(wide, 2, page, page + 512) != wcscmp(a, b)) BAD("wcscmp differs");
		uint8_t *g = G2H(page + 1024), want[600];
		uint32_t at = RND(40), len = RND(500);
		memset(g, 7, 600), memset(want, 7, 600), memset(want + at, 0, len);
		gcall(clear[run & 1], 2, page + 1024 + at, len);
		if (memcmp(g, want, 600)) BAD("bzero cleared something else");
	}
	for (int run = 0; run < 20000; run++) {
		float *q = G2H(page), want[3][4], (*m)[4] = G2H(page + 64);
		for (int k = 0; k < 4; k++) q[k] = (float)((int)RND(2000001) - 1000000) * (RND(2) ? 1e-6f : 1.37e-6f);
		for (int k = 0; k < 12; k++) want[k / 4][k % 4] = m[k / 4][k % 4] = (float)k;
		quaternion_matrix_math(q, want);
		gcall(fastlibc_code_for("_quaternion_matrix", NULL), 2, page, page + 64);
		if (memcmp(want, m, sizeof want)) BAD("quaternion_matrix differs from the host");
	}
	low_free(order);
	low_free(page);
	return 1;
}
