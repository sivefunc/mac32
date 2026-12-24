// fsincos in games' own code. Rosetta 2 emulates x87 in software, and Source turns
// angles into matrices and quaternions with it thousands of times a frame. Its
// compilers left the same bytes at nearly every place:
//
//	fldl  x(%ebp); fsincos; fxch; fstps s(%ebp); [movss loads]; fstps c(%ebp)
//
// Each becomes a jump to a call of _sincos in guest/fastlibc.c, which stores the
// very same two floats and keeps every register.
#include "patches.h"
#include <string.h>
#include <sys/mman.h>

// the displacement of an instruction on (%ebp) whose modrm byte is at p; 0 if it is another
static int on_frame(const uint8_t *p, uint8_t reg, int32_t *at)
{
	if (p[0] == (0x45 | reg << 3)) { *at = (int8_t)p[1]; return 2; }
	if (p[0] == (0x85 | reg << 3)) { memcpy(at, p + 1, 4); return 5; }
	return 0;
}
// the length of a movss load from memory into a register, 0 for anything else
static int movss_load(const uint8_t *p)
{
	if (p[0] != 0xf3 || p[1] != 0x0f || p[2] != 0x10) return 0;
	int mod = p[3] >> 6, rm = p[3] & 7;
	if (mod == 3 || rm == 4) return 0;
	return mod == 1 ? 5 : mod == 2 || rm == 5 ? 8 : 4;
}

// The code that takes the place of the site at p, written to out. 0 if it is not one.
static int replacement(const uint8_t *p, const uint8_t *end, g32 at, g32 to, g32 sincos, uint8_t *out)
{
	const uint8_t *q = p, *loads;
	int32_t x, s, c;
	int n;
	if (end - p < 64 || *q++ != 0xdd || !(n = on_frame(q, 0, &x))) return 0;
	q += n;
	if (memcmp(q, "\xd9\xfb\xd9\xc9\xd9", 5)) return 0;
	q += 5;
	if (!(n = on_frame(q, 3, &s))) return 0;
	loads = q += n;
	for (int i = 0; i < 4 && (n = movss_load(q)); i++) {
		q += n;
	}
	size_t between = (size_t)(q - loads);
	if (*q++ != 0xd9 || !(n = on_frame(q, 3, &c))) return 0;
	q += n;
	for (const uint8_t *l = loads; l < loads + between; l += movss_load(l)) {
		int32_t from;
		if (on_frame(l + 3, l[3] >> 3 & 7, &from) && from > c - 4 && from < c + 4) return 0;	// reads what was there before
	}
	uint8_t *o = out;
	*o++ = 0x50;							// push %eax
	const int32_t args[3] = { c, s, x };
	for (int i = 0; i < 3; i++) {
		*o++ = 0x8d, *o++ = 0x85, memcpy(o, &args[i], 4), o += 4;	// lea args[i](%ebp), %eax
		*o++ = 0x50;						// push %eax
	}
	*o++ = 0xe8;							// call sincos
	int32_t rel = (int32_t)(sincos - (to + (g32)(o - out) + 4));
	memcpy(o, &rel, 4), o += 4;
	memcpy(o, "\x83\xc4\x0c\x58", 4), o += 4;			// add $12, %esp; pop %eax
	memcpy(o, loads, between), o += between;
	*o++ = 0xe9;							// jmp back
	rel = (int32_t)(at + (g32)(q - p) - (to + (g32)(o - out) + 4));
	memcpy(o, &rel, 4), o += 4;
	return (int)(o - out);
}

// Every site in the code at start. SinCos is inline assembly, so no compiler
// keeps flags across it, and none jumps to the middle of it.
int patch_sincos(g32 start, uint32_t size)
{
	enum { ROOM = 96, PAGE = 8192 };
	static g32 page, used;
	g32 sincos = fastlibc_code_for("_sincos", NULL);
	int done = 0;
	const uint8_t *code = G2H(start), *end = code + size;
	for (const uint8_t *p = code; p + 64 < end; p++) {
		if (*p != 0xdd) continue;
		if (!page || used + ROOM > PAGE) page = low_pages(PAGE, PROT_READ | PROT_WRITE | PROT_EXEC), used = 0;
		g32 at = start + (g32)(p - code), to = page + used;
		int n = replacement(p, end, at, to, sincos, G2H(to));
		if (!n) continue;
		used += ((g32)n + 15) & ~15u;
		uint8_t *w = G2H(at);
		int32_t rel = (int32_t)(to - (at + 5));
		w[0] = 0xe9;
		memcpy(w + 1, &rel, 4);
		done++;
	}
	return done;
}
