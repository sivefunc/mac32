// src/x87exact.h may not change one bit. This writes random x87 programs, with
// branches, loops, conditional moves, integer conversions and 80-bit spills, runs
// each as it is and as its exact copy on the same inputs, ordinary ones and the
// worst there are, and compares all of memory and the value returned.
//
//   mac32-test-x87-exact [programs] [inputs per program] [first seed]
//   mac32-test-x87-exact --speed [name of a function, or part of it] [Half-Life folder]
//
// The second form times the game's own functions and their copies on ordinary
// inputs, long after Rosetta has translated both, and compares their results. With
// X87_EXACT_COUNT=1 it also says where the copies still ran x87 code, how often,
// and how many instructions.
#include <stdarg.h>
#define main render_main
#define low_pages render_low_pages
#include "test-x87-render.c"
#undef low_pages
#undef main

enum { RING = 0x10000000, RING_SIZE = 0x10000000, DATA = 0x58000000, DATA_SIZE = 0x1000, PROGRAM = 0x59000000, CALLEE = PROGRAM + 0x8000, HELPERS = 0x59010000 };
enum { FLOATS = 0, DOUBLES = 0x100, INTS = 0x200, WIDE = 0x300, RESULTS = 0x400, CW = 0x900 };	// offsets in DATA
static g32 ring = RING;
g32 low_pages(uint32_t size, int prot)
{
	(void)prot;
	size = (size + 4095) & ~4095u;
	if (ring + size > RING + RING_SIZE) ring = RING + 0x400000;	// the first pages hold the constants
	g32 at = ring;
	ring += size;
	return at;
}

static uint8_t *q;
#define WINDOW64 0	// 1: also fstl while fldcw truncates; such functions are refused
static int out_at, spilled;
static uint32_t counters;	// of loops: a function's own
static int callee;		// 0 none, 1 returns nothing, 2 a float
static void c(int n, ...) { va_list v; va_start(v, n); while (n--) *q++ = (uint8_t)va_arg(v, int); va_end(v); }
static void at(int op, int reg, uint32_t off) { *q++ = (uint8_t)op, *q++ = (uint8_t)(0x83 | reg << 3), memcpy(q, &off, 4), q += 4; }	// op reg, off(%ebx)
static uint32_t some(uint32_t base, uint32_t step) { return base + step * below(12); }
static uint32_t fresh(uint32_t n) { uint32_t o = RESULTS + (uint32_t)out_at; out_at = (out_at + 16) % 0x400; (void)n; return o; }

static int statement(int d, int budget);
static int to_depth(int d, int want)
{
	while (d > want) at(0xd9, 3, fresh(4)), d--;
	while (d < want) at(0xd9, 0, some(FLOATS, 4)), d++;
	return d;
}
static int block(int d, int n, int budget)	// ends at the depth it began with
{
	int now = d;
	for (int i = 0; i < n; i++) now = statement(now, budget);
	return to_depth(now, d);
}
static uint8_t *jcc(int cc) { c(2, 0x0f, 0x80 | cc), q += 4; return q; }
static void here(uint8_t *from) { int32_t rel = (int32_t)(q - from); memcpy(from - 4, &rel, 4); }
static const uint8_t arith_reg[6] = { 0, 1, 4, 5, 6, 7 };

// callees: at +0 returns its float argument divided by 3 and clobbers every xmm register, at +0x100 returns nothing, clobbers too
static void helpers(void)
{
	uint8_t *h = G2H(HELPERS);
	static const uint8_t clobber[] = { 0x66,0x0f,0x76,0xc0, 0x66,0x0f,0x76,0xc9, 0x66,0x0f,0x76,0xd2, 0x66,0x0f,0x76,0xdb, 0x66,0x0f,0x76,0xe4, 0x66,0x0f,0x76,0xed, 0x66,0x0f,0x76,0xf6, 0x66,0x0f,0x76,0xff };
	memcpy(h, clobber, 32); static const uint8_t f[] = { 0xd9,0x44,0x24,0x04, 0xd9,0xe8, 0xd8,0xc0, 0xd9,0xe8, 0xde,0xc1, 0xde,0xf9, 0xc3 }; memcpy(h + 32, f, sizeof f);
	memcpy(h + 0x100, clobber, 32); h[0x120] = 0xc3;
}
static uint32_t any(void) { return below(3) ? some(FLOATS, 4) : RESULTS + 16 * below(64); }
static int extra(int d, int budget)
{
	switch (below(22)) {
	case 0: case 1: if (d) { int i = (int)below((uint32_t)d); c(2, 0xdd, 0xd8 + i), d--; } break;		// fstp %st(i)
	case 2: if (d) c(2, 0xdd, 0xd0 + (int)below((uint32_t)d)); break;
	case 3: if (d < 8) at(0xdf, 5, below(2) ? some(INTS, 4) : some(DOUBLES, 8)), d++; break;		// fildll
	case 4: if (d) at(0xdf, 7, fresh(8)), d--; break;							// fistpll
	case 5: if (d) at(below(2) ? 0xdb : 0xdf, 2, fresh(4)); break;						// fist
	case 6: if (d) at(0xdb, 1, fresh(4)), d--; break;							// fisttpl
	case 7: if (d) c(2, 0xdc, 0xc0 + 8 * arith_reg[below(6)]); break;					// st0 op= st0
	case 8: if (d) c(2, 0xd8, 0xc0 + 8 * arith_reg[below(6)]); break;
	case 9: case 10: {	// flags kept in registers, over other x87 work
		if (d < 2) break;
		int i = 1 + (int)below((uint32_t)d - 1), pop = (int)below(2);
		c(2, pop ? 0xdf : 0xdb, (below(2) ? 0xe8 : 0xf0) + i), d -= pop;
		if (below(2)) d = to_depth(d, d ? d - 1 : 0);
		if (d && below(2)) c(2, 0xd9, (int[]){ 0xe0, 0xe1, 0xfa }[below(3)]);
		if (d && d < 8 && below(2)) at(0xdf, 5, some(INTS, 4)), d++;
		uint32_t to = fresh(4);
		switch (below(5)) {
		case 0: { static const uint8_t cc[] = { 2, 3, 4, 5, 6, 7, 10, 11 }; c(1, 0x0f), at(0x90 | cc[below(8)], 0, to); break; }
		case 1: c(2, 0x19, 0xc0), at(0x89, 0, to); break;	// sbb %eax,%eax
		case 2: c(2, 0x9c, 0x58), at(0x89, 0, to); break;	// pushf; pop %eax
		case 3: c(1, 0x9f), at(0x88, 4, to); break;		// lahf; mov %ah
		case 4: at(0x8b, 0, some(INTS, 4)), at(0x8b, 1, some(INTS, 4)), c(3, 0x0f, 0x40 | (int[]){ 2, 4, 7, 10 }[below(4)], 0xc1), at(0x89, 0, to); break;
		}
		break;
	}
	case 11: {	// a truncating window with other work in it
		if (d < 2) break;
		c(3, 0xd9, 0x7d, 0xf0), c(4, 0x66, 0x8b, 0x45, 0xf0), c(6, 0x66, 0xc7, 0x45, 0xf0, 0x7f, below(2) ? 0x0e : 0x0c);
		c(3, 0xd9, 0x6d, 0xf0), c(4, 0x66, 0x89, 0x45, 0xf0);
		if (below(2)) at(0xd9, 0, any()), d++, c(2, 0xd9, 0xc9);
		if (below(2)) c(2, 0xdb, 0xe8 + 1), c(1, 0x0f), at(0x97, 0, fresh(4));
		if (WINDOW64 && !below(3)) at(0xdd, 2, fresh(8));
		at(0xdb, 3, fresh(4)), d--;
		if (d && below(2)) at(0xdf, 7, fresh(8)), d--;
		c(3, 0xd9, 0x6d, 0xf0);
		break;
	}
	case 12: case 13: {	// a call, the stack empty
		d = to_depth(d, 0);
		int f = (int)below(2);
		at(0xff, 6, any());					// push
		c(1, 0xe8); int32_t rel = (int32_t)(HELPERS + (f ? 0 : 0x100) - (H2G(q) + 4)); memcpy(q, &rel, 4), q += 4;
		if (f) { if (below(2)) at(0xd9, 3, fresh(4)); else d = 1; }
		c(4, 0x8d, 0x64, 0x24, 0x04);				// lea 4(%esp),%esp
		break;
	}
	case 14: if (d < 8) at(0xd9, 0, RESULTS + 16 * below(64)), d++; break;
	case 15: if (d) { at(0xd8, arith_reg[below(6)], RESULTS + 16 * below(64)); if (below(2)) c(2, 0xd9, 0xfa); } break;
	case 16: case 17: {	// a rounding error made large: x / y * y - x, or (x + y) - x - y, then what can hide it
		if (d > 5) break;
		uint32_t x = some(FLOATS, 4), y = some(FLOATS, 4);
		at(0xd9, 0, x), d++;
		if (below(2)) at(0xd8, 6, y), at(0xd8, 1, y), at(0xd8, 4, x);
		else at(0xd8, 0, y), at(0xd8, below(2) ? 4 : 5, x), at(0xd8, 4, y);
		if (below(2)) c(2, 0xd9, 0xc0), d++;
		for (int n = (int)below(5); n--;) switch (below(6)) {
		case 0: case 1: c(2, 0xd9, 0xfa); break;
		case 2: c(2, 0xd9, 0xe0 + (int)below(2)); break;
		case 3: at(0xd8, arith_reg[below(6)], some(FLOATS, 4)); break;
		case 4: at(0xdc, below(2) ? 1 : 0, some(DOUBLES, 8)); break;
		case 5: c(2, 0xd9, 0xee), c(2, 0xde, below(2) ? 0xc9 : 0xc1); break;	// times 0, plus 0
		}
		break;
	}
	case 20: case 21: {	// several branches out to one place, as && and || make them; there only pops, exchanges and constants, or nothing
		if (d < 2 || budget < 1) break;
		uint8_t *out[4]; int n = 2 + (int)below(3), kept = spilled;
		for (int i = 0; i < n; i++) {
			if (below(3)) at(0xd9, 0, some(FLOATS, 4)), c(2, 0xdf, 0xe9); else c(2, 0xdb, 0xe8 + 1 + (int)below((uint32_t)d - 1));
			out[i] = jcc((int[]){ 2, 3, 4, 5, 6, 7, 10, 11 }[below(8)]);
			if (!below(3)) at(0x03, 1, some(INTS, 4));
		}
		int less = 1 + (int)below((uint32_t)d - 1);
		to_depth(block(d, (int)below(4), 1), d - less);
		c(1, 0xe9), q += 4;
		uint8_t *end = q;
		for (int i = 0; i < n; i++) here(out[i]);
		if (below(2)) c(2, 0xd9, 0xc9);
		for (int i = 0; i < less; i++) c(2, 0xdd, 0xd8 + (int)below(2) * (d - i > 1));
		if (below(4) == 0) c(1, 0x90);
		here(end);
		spilled = kept;
		d -= less;
		break;
	}
	case 18: case 19: {	// a product far below or above a float's range, then back
		if (d > 5) break;
		if (below(2)) at(0xdd, 0, some(DOUBLES, 8)); else at(0xd9, 0, some(FLOATS, 4));
		d++;
		for (int n = 1 + (int)below(7); n--;) switch (below(7)) {
		case 0: case 1: c(2, 0xd8, 0xc8); break;				// squared
		case 2: case 3: at(0xdc, 1, some(DOUBLES, 8)); break;
		case 4: at(0xd8, 1, some(FLOATS, 4)); break;
		case 5: at(0xdc, below(2) ? 6 : 7, some(DOUBLES, 8)); break;
		case 6: c(2, 0xd9, 0xfa); break;
		}
		if (below(2)) c(2, 0xd9, 0xee), c(2, 0xdf, 0xe9), c(1, 0x0f), at(0x90 | (int[]){ 2, 4, 7 }[below(3)], 0, fresh(4));	// against 0
		break;
	}
	}
	(void)budget;
	return d;
}
static int statement(int d, int budget)
{
	if (!below(3)) return extra(d, budget);
	if (callee && !d && !below(3)) {		// a call; the float it returns may be used, stored, compared or dropped
		*q++ = 0xe8;
		int32_t rel = (int32_t)((uint8_t *)G2H(CALLEE) - (q + 4));
		memcpy(q, &rel, 4), q += 4;
		if (callee == 1) return 0;
		if (!below(4)) at(0xd9, 3, fresh(4));	// as most callers do
		else if (!below(4)) c(2, 0xdd, 0xd8);	// fstp %st(0)
		else return 1;
		return 0;
	}
	switch (below(budget > 0 ? 26 : 21)) {
	case 0 ... 3: if (d < 7) at(0xd9, 0, some(FLOATS, 4)), d++; break;
	case 4: if (d < 7) { if (below(2)) at(0xdd, 0, some(DOUBLES, 8)); else at(below(2) ? 0xdb : 0xdf, 0, some(INTS, 4)); d++; } break;
	case 5: if (d < 7) c(2, 0xd9, below(2) ? 0xe8 : 0xee), d++; break;
	case 6: if (d && d < 7) c(2, 0xd9, 0xc0 + (int)below((uint32_t)d)), d++; break;
	case 7: case 8: if (d) at(below(5) ? 0xd8 : below(2) ? 0xdc : below(2) ? 0xda : 0xde, arith_reg[below(6)], some(FLOATS, 4)); break;
	case 9: case 10: if (d > 1) c(2, 0xd8, 0xc0 + 8 * arith_reg[below(6)] + (int)below((uint32_t)d)); break;
	case 11: case 12: if (d > 1) c(2, 0xde, 0xc0 + 8 * arith_reg[below(6)] + 1 + (int)below((uint32_t)d - 1)), d--; break;
	case 13: if (d > 1) c(2, 0xdc, 0xc0 + 8 * arith_reg[below(6)] + 1 + (int)below((uint32_t)d - 1)); break;
	case 14: if (d > 1) c(2, 0xd9, 0xc9 + (int)below((uint32_t)d - 1)); break;
	case 15: if (d) c(2, 0xd9, (int[]){ 0xe0, 0xe1, 0xfa }[below(3)]); break;
	case 16: case 17:
		if (!d) break;
		at(0xd9, below(3) ? (d--, 3) : 2, below(4) ? fresh(4) : some(FLOATS, 4));	// also over its inputs
		break;
	case 18:
		if (!d) break;
		switch (below(4)) {
		case 0: at(0xdd, below(2) ? (d--, 3) : 2, below(3) ? fresh(8) : some(DOUBLES, 8)); break;
		case 1: at(0xdb, 3, below(3) ? fresh(4) : some(INTS, 4)), d--; break;		// rounded
		case 2: at(below(2) ? 0xdd : 0xdf, below(2) ? 1 : 3, fresh(8)), d--; break;
		case 3:							// as compilers truncate
			c(3, 0xd9, 0x7d, 0xf0), c(4, 0x66, 0x8b, 0x45, 0xf0), c(6, 0x66, 0xc7, 0x45, 0xf0, 0x7f, below(2) ? 0x0e : 0x0c);
			c(3, 0xd9, 0x6d, 0xf0), c(4, 0x66, 0x89, 0x45, 0xf0), at(0xdb, 3, below(3) ? fresh(4) : some(INTS, 4)), d--, c(3, 0xd9, 0x6d, 0xf0);
			break;
		}
		break;
	case 19: {
		uint32_t w = WIDE + 16 * below(4);
		if (d && below(2)) at(0xdb, 7, w), d--, spilled |= 1 << ((w - WIDE) / 16);
		else if (d < 7 && spilled >> ((w - WIDE) / 16) & 1) at(0xdb, 5, w), d++;
		break;
	}
	case 20:								// integers in between
		if (below(2)) at(0x8b, below(2), some(FLOATS, 4)), at(0x89, 0, some(FLOATS, 4));
		else at(0x03, 1, some(INTS, 4));
		break;
	case 21: case 22: case 23: {		// if, maybe else, on a compare whose flags outlive other work
		if (d < 2) break;
		int pop = (int)below(2), i = 1 + (int)below((uint32_t)d - 1);
		c(2, pop ? 0xdf : 0xdb, 0xe8 + i), d -= pop;
		if (!below(3)) d = to_depth(d, d ? d - 1 : 0);			// a store before the branch
		static const uint8_t conditions[] = { 2, 3, 4, 5, 6, 7, 10, 11 };
		uint8_t *skip = jcc(conditions[below(8)]);
		int kept = spilled;
		block(d, 1 + (int)below(5), budget - 1);
		if (below(2)) {
			c(1, 0xe9), q += 4;
			uint8_t *end = q;
			here(skip);
			spilled = kept;
			block(d, 1 + (int)below(5), budget - 1);
			here(end);
		} else here(skip);
		spilled = kept;
		break;
	}
	case 24:
		if (d < 2) break;
		c(2, 0xdb, 0xe8 + 1 + (int)below((uint32_t)d - 1));
		c(2, below(2) ? 0xda : 0xdb, 0xc0 + 8 * (int)below(4) + 1 + (int)below((uint32_t)d - 1));
		break;
	case 25: {								// a loop
		if (budget < 3) break;
		uint32_t count = 1 + below(4), slot = counters + 4 * (uint32_t)budget;
		at(0xc7, 0, slot), memcpy(q, &count, 4), q += 4;
		uint8_t *top = q;
		int kept = spilled;
		block(d, 2 + (int)below(6), 1);
		at(0xff, 1, slot);						// decl
		uint8_t *again = jcc(5);
		int32_t rel = (int32_t)(top - again);
		memcpy(again - 4, &rel, 4);
		spilled = kept;
		break;
	}
	}
	return d;
}

static uint32_t odd_float(void)
{
	static const uint32_t odd[] = { 0, 0x80000000, 1, 0x80000001, 0x007fffff, 0x00800000, 0x7f7fffff, 0x7f800000, 0xff800000, 0x7fc00000, 0x7f800001, 0xffc12345, 0x3f800000, 0xbf800000, 0x3f800001, 0x4b800000, 0x4effffff, 0x4f000000 };
	return odd[below(sizeof odd / 4)];
}
static void fill(uint64_t seed, int kind)
{
	rng = seed;
	memset(G2H(DATA), 0, DATA_SIZE);
	static const float bases[] = { 1, 3, 100, 0x1p-126f, 0x1.8p-140f, 0x1p60f, 0.1f, 4096 };
	float base = kind == 6 ? bases[below(8)] : 0;
	for (uint32_t i = 0; i < 12; i++) {
		float v;
		switch (kind) {
		case 0: v = (float)((int)below(17) - 8) / 8; break;			// often equal, exact and zero
		case 1: v = coord_in(4096); break;
		case 2: v = uniform(-1, 1) * ldexpf(1, (int)below(60) - 30); break;
		case 5: v = ldexpf(uniform(-2, 2), (int)below(275) - 148); break;	// anywhere
		case 6: { uint32_t b; memcpy(&b, &base, 4), b += below(5) - 2, b |= below(4) ? 0 : 1u << 31, memcpy(&v, &b, 4); break; }	// neighbours: they cancel
		case 7: v = (float)((int)below(64) - 32) + (below(2) ? 0.5f : 0) + (below(3) ? 0 : ldexpf(1, -(int)below(20))); break;
		default: v = coord_in(100);
		}
		F(DATA + FLOATS)[i] = v;
		if (kind == 3 && !below(2)) U(DATA + FLOATS)[i] = odd_float();
		if (kind == 4) U(DATA + FLOATS)[i] = rnd();
		double e = below(3) ? (double)v : (double)v * (1 + 0x1p-40 * below(1000)) + uniform(-1, 1) * 1e-9;
		if (kind == 5) { double m = 1 + rnd() * 0x1p-32 + rnd() * 0x1p-52; static const int ex[] = { -400, -399, -401, -390, -200, 390, 398, 399, 400, -1074, -1030, 1000, 0, -128, -150 }; e = ldexp(below(2) ? m : 1, ex[below(15)]) * (below(2) ? 1 : -1); }
		if (kind == 7 && below(2)) e = ldexp(1 + rnd() * 0x1p-32, below(2) ? -395 + (int)below(100) : 300 + (int)below(95));
		if (kind == 6) { uint64_t b; memcpy(&b, &e, 8), b += below(7) - 3, memcpy(&e, &b, 8); }
		if (kind == 4 && below(2)) { uint64_t b = (uint64_t)rnd() << 32 | rnd(); memcpy(&e, &b, 8); }
		memcpy(G2H(DATA + DOUBLES + 8 * i), &e, 8);
		U(DATA + INTS)[i] = below(3) ? below(100) - 50 : rnd();
	}
}

#include "test-x87-speed.h"

// One whole function at `at`; returns its size
static uint32_t program(g32 to, int n, int ret)
{
	q = G2H(to), spilled = 0;
	c(7, 0x55, 0x89, 0xe5, 0x53, 0x83, 0xec, 0x20), c(1, 0xbb), *(uint32_t *)q = DATA, q += 4;	// ebx = DATA
	int d = 0;
	for (int i = 0; i < n; i++) d = statement(d, 3);
	to_depth(d, ret);
	if (ret && !below(3)) c(2, 0xd9, 0xfa);					// fsqrt, as a length is returned
	c(6, 0x83, 0xc4, 0x20, 0x5b, 0x5d, 0xc3);
	uint32_t size = (uint32_t)(q - (uint8_t *)G2H(to));
	memset(q, 0xcc, 64);
	return size;
}

// The square root that replaces fsqrt, on any 80 bits and on those whose root is close to halfway
extern g32 x87sse_exact_sqrt(void);
static unsigned roots_differ(unsigned n)
{
	g32 fn = x87sse_exact_sqrt(), loop = low_pages(4096, 0), in = RING + RING_SIZE - 0x100000, out = in + 0x40000, want = in + 0x80000;
	uint8_t code[] = { 0x56, 0x57, 0x53, 0x8b, 0x74, 0x24, 0x10, 0x8b, 0x7c, 0x24, 0x14, 0x8b, 0x5c, 0x24, 0x18,	// push; in, out, count
			   0xdb, 0x2e, 0xe8, 0, 0, 0, 0, 0xdb, 0x3f, 0x83, 0xc6, 16, 0x83, 0xc7, 16, 0x4b, 0x75, 0xee, 0x5b, 0x5f, 0x5e, 0xc3 };
	g32 loops[2] = { loop, loop + 128 };
	for (int k = 0; k < 2; k++) {
		if (k) memcpy(code + 17, (uint8_t[]){ 0xd9, 0xfa, 0x0f, 0x1f, 0 }, 5);			// fsqrt; nopl
		else { uint32_t rel = fn - (loop + 22); memcpy(code + 18, &rel, 4); }
		memcpy(G2H(loops[k]), code, sizeof code);
	}
	unsigned bad = 0;
	rng = 0x123456789abcdefu;
	for (unsigned done = 0; done < n; done += 0x4000) {
		memset(G2H(out), 0, 0x40000), memset(G2H(want), 0, 0x40000);
		for (uint32_t i = 0; i < 0x4000; i++) {
			uint64_t m = (uint64_t)rnd() << 32 | rnd() | 1ull << 63;
			uint32_t e = 0x3fff - 60 + below(120);
			switch (below(8)) {
			case 0: m &= ~0ull << below(64), m |= 1ull << 63; break;			// few bits
			case 1: e = below(0x10000); if (!below(4)) m = (uint64_t)rnd() << 32 | rnd(); break;
			case 2: case 3: {								// the square of r, or of r + 1/2, and next to it
				unsigned __int128 r = m, s = r * r + (below(2) ? r : 0);
				int odd = (int)(s >> 127);
				m = (uint64_t)(s >> (63 + odd)) + below(3) - 1, e = 0x3fff + 2 * below(30) + (uint32_t)odd;
				if (!(m >> 63)) m = 1ull << 63;
				break;
			}
			case 4: { double a = uniform(-300, 300), b = uniform(-300, 300); long double s = (long double)a * a + (long double)b * b; memcpy(&m, &s, 8), memcpy(&e, (char *)&s + 8, 2), e &= 0xffff; break; }
			}
			memcpy(G2H(in + 16 * i), &m, 8), U(in + 16 * i)[2] = e;
		}
		run(loops[0], 3, (uint32_t[]){ in, out, 0x4000 }, NULL), run(loops[1], 3, (uint32_t[]){ in, want, 0x4000 }, NULL);
		for (uint32_t i = 0; i < 0x4000; i++)
			if (memcmp(G2H(out + 16 * i), G2H(want + 16 * i), 10) && bad++ < 5)
				printf("the root of %04x %08x%08x: %04x %08x%08x, not %04x %08x%08x\n", U(in + 16 * i)[2] & 0xffff, U(in + 16 * i)[1], U(in + 16 * i)[0], U(out + 16 * i)[2], U(out + 16 * i)[1], U(out + 16 * i)[0], U(want + 16 * i)[2], U(want + 16 * i)[1], U(want + 16 * i)[0]);
	}
	return bad;
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "--speed")) return speed_main(argc - 2, argv + 2);
	unsigned programs = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 20000, tries = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 0) : 40, seed0 = argc > 3 ? (unsigned)strtoul(argv[3], NULL, 0) : 1;
	start_guest();
	map(RING, RING_SIZE), map(DATA, DATA_SIZE), map(PROGRAM, 0x30000), helpers();
	set_control_word(0x37f);
	unsigned nroots = programs * 50 < 0x100000 ? 0x100000 : programs * 50, wrong = roots_differ(nroots);
	printf("%u of %u square roots differ\n", wrong, nroots);
	unsigned bad = 0, refused = 0, done = 0;
	uint64_t x87 = 0, checks = 0, ns[2] = { 0 }, calls = 0;
	static uint8_t want[DATA_SIZE];
	struct { const char *why; unsigned n; } why[32] = { 0 };
	for (unsigned p = 0; p < programs; p++) {
		rng = (seed0 + p) * 0x9e3779b97f4a7c15u;
		out_at = 0, callee = 0;
		struct x87sse_result r;
		if (!below(3)) {		// something to call. Its copy is made first, or not at all: then the original runs
			int ret = below(4) != 0;
			counters = 0xa20;
			uint32_t size = program(CALLEE, 2 + (int)below(8), ret);
			callee = 1 + ret;
			// (then with another spelling of mov %esp, %ebp, or the copy of an earlier program's would be taken for its own)
			if (!below(8) || !x87sse_translate_exact(CALLEE, size, NULL, 0, NULL, &r)) memcpy(G2H(CALLEE + 1), (uint8_t[]){ 0x8b, 0xec }, 2);
		}
		counters = 0xa00;
		int ret = below(3) == 0;
		uint32_t size = program(PROGRAM, 3 + (int)below((seed0 + p) % 5 ? 14 : 40), ret);
		if (!x87sse_translate_exact(PROGRAM, size, NULL, 0, NULL, &r)) {
			refused++;
			for (int i = 0; i < 32; i++) if (!why[i].why || !strcmp(why[i].why, r.fail)) { why[i].why = r.fail, why[i].n++; break; }
			continue;
		}
		done++, x87 += r.x87, checks += r.checks;
		for (unsigned k = 0; k < tries; k++) {
			uint64_t seed = ((uint64_t)(seed0 + p) << 20 | k) * 0xbf58476d1ce4e5b9u;
			double st[2] = { 0 };
			fill(seed, (int)(k % 8));
			uint64_t t = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
			run(PROGRAM, 0, NULL, &st[0]);
			ns[0] += clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t;
			memcpy(want, G2H(DATA), DATA_SIZE);
			fill(seed, (int)(k % 8));
			t = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
			run(r.entry, 0, NULL, &st[1]);
			ns[1] += clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t;
			calls++;
			// what lies between a 10-byte spill and the next is not part of it; the control word is no result
			if (memcmp(want, G2H(DATA), DATA_SIZE) || (ret && memcmp(&st[0], &st[1], 8))) {
				if (bad++ < 5) {
					printf("program %u (%u bytes), input %u of kind %u differs:", seed0 + p, size, k, k % 8);
					for (int i = 0; i < DATA_SIZE; i += 4) if (memcmp(want + i, B(DATA) + i, 4)) printf(" +%#x %08x %08x", i, *(uint32_t *)(want + i), U(DATA)[i / 4]);
					if (ret) printf(" returned %a %a", st[0], st[1]);
					puts("");
					if (getenv("X87_EXACT_DUMP")) {
						FILE *f = fopen(getenv("X87_EXACT_DUMP"), "wb");
						fwrite(G2H(PROGRAM), 1, size, f), fclose(f);
						fill(seed, (int)(k % 8));
						for (uint32_t i = 0; i < 0x230; i += 4) if (U(DATA)[i / 4]) printf("  +%#x %08x %g\n", i, U(DATA)[i / 4], (double)F(DATA)[i / 4]);
					}
				}
				break;
			}
		}
	}
	printf("%u programs, %.0f x87 instructions and %.1f checks each, %u refused; %.0f ns, copies %.0f ns\n", done, (double)x87 / done, (double)checks / done, refused, (double)ns[0] / (double)calls, (double)ns[1] / (double)calls);
	for (int i = 0; i < 32 && why[i].why; i++) printf("  refused %u: %s\n", why[i].n, why[i].why);
	int failed = bad || wrong || done < programs / 2;
	if (failed) printf("FAILED: %u programs differ\n", bad);
	else puts("Every result is identical.");
	return failed;
}
