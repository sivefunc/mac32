// patches/goldsrc_light.c against the engine's own code on random maps and models:
// at 53-bit precision, and against the translated copies it replaces, not one bit may differ.
//
//   mac32-test-goldsrc-light <Half-Life folder> [inputs]
#define main render_main
#include "test-x87-render.c"
#undef main
#include "../src/fastlibc.h"
#include "../patches/goldsrc_light.c"

g32 fastlibc_code_for(const char *name, g32 (*stub)(struct hfn *))
{
	(void)stub;
	static g32 base;
	if (!base) {
		base = low_pages(sizeof fastlibc_code, 0);
		memcpy(G2H(base), fastlibc_code, sizeof fastlibc_code);
		for (unsigned k = 0; k < sizeof fastlibc_fixups / sizeof *fastlibc_fixups; k++) *U(base + fastlibc_fixups[k]) += base;
	}
	for (unsigned i = 0; i < sizeof fastlibc_syms / sizeof *fastlibc_syms; i++)
		if (!strcmp(name, fastlibc_syms[i].name)) return base + fastlibc_syms[i].offset;
	return 0;
}

static uint64_t hash(uint64_t h, const void *p, size_t n)
{
	for (const uint8_t *b = p; n--; b++) h = (h ^ *b) * 0x100000001b3u;
	return h;
}
static uint64_t now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

#define SEED(i) (((uint64_t)(i) + 1) * 0x9e3779b97f4a7c15u)
static g32 spot, plane_at;
static unsigned lit, dark, met, unlit, sampleless, tiled, second_styles;

static void lightstyles(void)
{
	static g32 value;
	if (!value) value = sym(&hw, "_d_lightstylevalue");
	for (int i = 0; i < 2; i++) I(value)[i] = (int32_t)below(550);
}

// The random map of test-x87-render.c with larger surfaces. Every PER_MAP lines share one.
enum { PER_MAP = 16 };
static void map_of(uint64_t seed)
{
	rng = seed;
	world();
	lightstyles();
	for (g32 s = 0; s < NNODES * PER_NODE; s++) {
		g32 surf = SURFS + s * 0x5c;
		for (int k = 0; k < 2; k++) H(surf + 0x14)[k] = (int16_t)(-16 * (int)below(32)), H(surf + 0x18)[k] = (int16_t)(16 * (1 + (int)below(32)));
		if (!below(8)) *I(surf + 8) = 0x20;
		if (!below(8)) *U(surf + 0x54) = 0;
		else *U(surf + 0x54) = LIGHTS + below(300);
		if (!below(8)) *U(surf + 0x3c) = 0x01000100;	// all four styles
		else if (!below(8)) *U(surf + 0x3c) = 0xffffffff;
	}
}
// A line that often starts or ends on a plane
static void map_and_line(unsigned i)
{
	if (i % PER_MAP == 0) map_of(SEED(i));
	rng = SEED(i) ^ 0x5555;
	coords(A, 6, WORLD / 2);
	if (rnd() & 1) F(A)[3] = F(A)[0], F(A)[4] = F(A)[1], F(A)[5] = F(A)[2] - 2048;
	if (!below(4)) {
		const float *p = F(PLANES + 20 * below(NNODES));
		int k = fabsf(p[0]) > 0.5f ? 0 : fabsf(p[1]) > 0.5f ? 1 : 2, e = 3 * (int)below(2);
		double d = p[3];
		for (int j = 0; j < 3; j++) if (j != k) d -= (double)p[j] * F(A)[e + j];
		F(A)[e + k] = (float)(d / p[k]);
	}
	if (!below(50)) U(A)[below(6)] = (uint32_t[]){ 0x7f800000, 0xff800000, 0x7fc00000, 0x80000000 }[below(4)];
	U(spot)[0] = U(spot)[1] = U(spot)[2] = *U(plane_at) = 0;
	memset(G2H(OUT), 0x55, 16);
}
static uint64_t light_line(unsigned i, g32 fn)
{
	map_and_line(i);
	run(fn, 4, (uint32_t[]){ OUT, NODES, A, A + 12 }, NULL);
	return hash(hash(hash(1, G2H(OUT), 16), G2H(spot), 12), G2H(plane_at), 4);
}
static uint64_t first_surface(unsigned i, g32 fn)
{
	map_and_line(i);
	return run(fn, 4, (uint32_t[]){ MODEL, NODES, A, A + 12 }, NULL) & 0xffffffff;
}

enum { PART = ARENA + 0x50000, BONES = ARENA + 0x51000, POINTS = ARENA + 0x52000, LAMPS = ARENA + 0x54000, RAN = ARENA + 0x60000, MOST = 100 };
static g32 loop_code, strength_out, ages, positions;
// Runs the loop inside R_GLStudioDrawPoints alone: enters it as the code before it does and leaves where it ends.
static void make_loop(g32 draw)
{
	enum { PIC = 0x11 };
	g32 back = loop_code = low_pages(4096, 0), pic = draw + PIC, part = pic + 0x17bea7;
	uint8_t *p = G2H(loop_code), *from = p;
	*U(part) = PART;
	strength_out = pic + 0x1aca9f;
#define CODE(...) (memcpy(p, (uint8_t[]){ __VA_ARGS__ }, sizeof (uint8_t[]){ __VA_ARGS__ }), p += sizeof (uint8_t[]){ __VA_ARGS__ })
#define CODE4(v) (memcpy(p, (uint32_t[]){ v }, 4), p += 4)
	CODE(0x55, 0x89, 0xe5, 0x53, 0x57, 0x56, 0x81, 0xec, 0x9c, 0, 0, 0);	// the function's own beginning
	CODE(0xbb), CODE4(pic);
	CODE(0xa1), CODE4(part);
	CODE(0xc7, 0x45, 0xa8), CODE4(BONES);
	CODE(0xba), CODE4(POINTS);
	CODE(0xbf), CODE4(strength_out);
	CODE(0x31, 0xf6);
	CODE(0xe9), CODE4(draw + LOOP - (loop_code + (g32)(p - from) + 4));
	back = loop_code + (g32)(p - from);
	CODE(0xa3), CODE4(RAN);					// eax and ebx must be as they were
	CODE(0x89, 0x1d), CODE4(RAN + 4);
	CODE(0x8d, 0x45, 0x0c), CODE(0x81, 0xc4, 0x9c, 0, 0, 0, 0x5e, 0x5f, 0x5b, 0x5d);
	CODE(0x29, 0xe0), CODE(0xa3), CODE4(RAN + 8), CODE(0xc3);	// and the stack
	branch(draw + LOOP_DONE, 0xe9, back);
}
static uint64_t strengths(uint64_t seed)
{
	rng = seed;
	uint32_t n = 1 + below(MOST), count = below(3) ? 0 : 1 + below(3), frame = 1 + below(1000);
	*U(PART + 0x50) = n;
	*U(global(&hw, 0x186434)) = frame;
	*U(sym(&hw, "_numlights")) = count;
	for (g32 b = 0; b < 16; b++) {
		matrix(global(&hw, 0x186408) + 48 * b);
		*U(ages + 4 * b) = below(4) ? 0 : frame;
		coords(positions + 36 * b, 9, 100);
	}
	for (g32 i = 0; i < 3; i++) coords(LAMPS + 0x28 * i, 3, 1024), *U(sym(&hw, "_locallight") + 4 * i) = LAMPS + 0x28 * i;
	for (uint32_t i = 0; i < n; i++) B(BONES)[i] = (uint8_t)(i && below(3) ? B(BONES)[i - 1] : below(16)), coords(POINTS + 12 * i, 3, 64);
	memset(G2H(strength_out), 0x55, MOST * 48);
	run(loop_code, 0, NULL, NULL);
	return hash(hash(hash(hash(1, G2H(RAN), 12), G2H(strength_out), MOST * 48), G2H(ages), 64), G2H(positions), 16 * 36);
}

int main(int argc, char **argv)
{
	if (argc < 2) return 2;
	unsigned n = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 0) : 1000000, few = n / 20;
	start_guest();
	memcpy(G2H(IMPORTS), i_sin, (size_t)(i_end - i_sin));
	*U(IMPORTS + 0x8000) = 0x1234abcd;
	load(&hw, argv[1], "hw.dylib");
	g_cl = sym(&hw, "_cl");
	spot = sym(&hw, "_lightspot"), plane_at = sym(&hw, "_lightplane");
	ages = sym(&hw, "_lightage"), positions = sym(&hw, "_lightbonepos");
	g32 point = sym(&hw, "_RecursiveLightPoint"), surface = sym(&hw, "_SurfaceAtPoint");
	make_loop(sym(&hw, "_R_GLStudioDrawPoints"));
	struct x87sse_result r;
	assert(x87sse_translate_extended(point, 0x390, &r));
	g32 point_copy = r.entry;
	assert(x87sse_translate_extended(surface, 0x250, &r));
	g32 surface_copy = r.entry, fast_surface = fastlibc_code_for("_surface_at", NULL);

	enum { LINES, SURFACES_MET, LOOPS, KINDS };
	static const char *const what[KINDS] = { "light lines", "first surfaces", "loops over points" };
	uint64_t *want[2][KINDS], *near = malloc(8 * (size_t)n), took[2][KINDS] = { { 0 } };
	unsigned bad[2][KINDS] = { { 0 } }, drift = 0;
	for (int p = 0; p < 2; p++) for (int k = 0; k < KINDS; k++) want[p][k] = malloc(8 * (size_t)n);
	// p = 0: the engine's own code at 53 bits. 1: the copies, at the game's 64 bits.
	for (int patched = 0; patched < 2; patched++) {
		if (patched) {
			setenv("MAC32_X87SSE", "1", 1);
			assert(patch_goldsrc_light.apply(&hw) == 1);
		}
		for (int p = 0; p < 2; p++) {
			set_control_word(p ? 0x37f : 0x27f);
			g32 fn[2] = { patched || !p ? point : point_copy, patched ? fast_surface : p ? surface_copy : surface };
			for (int k = 0; k < KINDS; k++) {
				unsigned count = k == LOOPS ? few : n;
				uint64_t from = now();
				for (unsigned i = 0; i < count; i++) {
					uint64_t h = k == LINES ? light_line(i, fn[0]) : k == SURFACES_MET ? first_surface(i, fn[1]) : strengths(SEED(i));
					if (patched) bad[p][k] += h != want[p][k][i];
					else want[p][k][i] = h;
					if (patched || p) continue;
					if (k == LINES) {
						if (!U(OUT)[0]) dark++;
						else lit++;
					} else if (k == SURFACES_MET) {
						if (!h) unlit++;
						else met++, sampleless += !*U((g32)h + 0x54), tiled += *I((g32)h + 8) == 0x20, second_styles += *U((g32)h + 0x3c) == 0x01000100;
					}
				}
				if (p) took[patched][k] = now() - from;
			}
		}
		if (!patched) {			// how far the game's own precision is from both
			for (unsigned i = 0; i < few; i++) near[i] = light_line(i, point);
			for (unsigned i = 0; i < few; i++) drift += light_line(i, point_copy) != near[i];
		}
	}
	// the time without making the input: the last lines again and again
	double each[2][2] = { { 0 } };
	for (int patched = 0; patched < 2; patched++)
		for (int k = 0; k < 2; k++) {
			g32 fn = k ? patched ? fast_surface : surface_copy : patched ? point : point_copy;
			for (unsigned i = 0; i < 64 * PER_MAP; i++) {
				map_and_line(i);
				uint32_t args[4] = { k ? MODEL : OUT, NODES, A, A + 12 };
				uint64_t from = now();
				for (int times = 0; times < 100; times++) run(fn, 4, args, NULL);
				each[patched][k] += (double)(now() - from) / 100 / (64 * PER_MAP);
			}
		}
	int fail = 0;
	for (int k = 0; k < KINDS; k++) {
		unsigned count = k == LOOPS ? few : n;
		printf("%s: %u of %u differ from the engine at 53 bits, %u from the copies; %.0f ns, then %.0f\n", what[k], bad[0][k], count, bad[1][k],
		       k == LOOPS ? (double)took[0][k] / count : each[0][k], k == LOOPS ? (double)took[1][k] / count : each[1][k]);
		fail |= bad[0][k] || bad[1][k];
	}
	printf("%u lines lit and %u dark; %u met a surface (%u without light, %u tiled, %u with four styles) and %u none\n", lit, dark, met, sampleless, tiled, second_styles, unlit);
	printf("the copies replaced differed from the engine at 64 bits in %u of %u\n", drift, few);
	if (lit < n / 10 || dark < n / 10 || met < n / 10 || unlit < n / 10 || !sampleless || !tiled || !second_styles) puts("some kind of input is missing"), fail = 1;
	return fail;
}
