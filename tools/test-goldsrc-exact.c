// patches/goldsrc_exact.c may not change one bit. This runs the engine's own
// functions on random input, installs the patch, and runs them again.
//
//   mac32-test-goldsrc-exact <Half-Life folder> [inputs]
#define main render_main
#include "test-x87-render.c"
#undef main
#include "../patches/goldsrc_exact.c"
#include "../src/fastlibc.h"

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

enum { ENTITY = ARENA + 0x8000, ENTITY_SIZE = 0xc00, HISTORY = ENTITY + 0x408, UPDATE = 0x1c, NOBODY = ARENA + 0x9000 };
static uint64_t hash(uint64_t h, const void *p, size_t n)
{
	for (const uint8_t *b = p; n--; b++) h = (h ^ *b) * 0x100000001b3u;
	return h;
}

static uint32_t angles(uint64_t seed, g32 fn)
{
	rng = seed;
	for (int i = 0; i < 3; i++) F(ARENA)[i] = below(8) ? angle() : below(2) ? uniform(-720, 720) : (float[]){ 180, -180, -0.f, 0, 180.00002f, -180.00002f, 1e30f, NAN }[below(8)];
	run(fn, 1, (uint32_t[]){ ARENA }, NULL);
	return (uint32_t)hash(1, F(ARENA), 12);
}

// An entity with a history like the network gives it: some stand still, some turn or jump.
static uint32_t interpolate(uint64_t seed, g32 fn, int *answer)
{
	rng = seed;
	memset(G2H(ENTITY), 0, ENTITY_SIZE);
	U(ENTITY)[0] = 5;
	*U(ENTITY + 0xb94) = NOBODY;
	double now = below(2) ? uniform(1, 100) : uniform(100, 40000);
	float interp = below(4) ? 0.01f : uniform(0.01f, 0.1f), at = (float)(now - interp + (double)uniform(-0.05f, 0.05f));
	*D(g_time) = now;
	uint32_t newest = below(64);
	*U(ENTITY + 0x404) = newest;
	float step = below(3) ? 0.01f : uniform(0.005f, 0.1f), p[6];
	for (int i = 0; i < 6; i++) p[i] = !below(4) ? (below(8) ? 0 : -0.f) : i < 3 ? coord() : angle();
	int moves = below(3) != 0, turns = below(3) != 0;
	for (uint32_t k = 0; k < 8; k++) {
		float *u = F(HISTORY + UPDATE * ((newest - k) & 63));
		u[0] = below(40) ? at - step * (float)((int)k - 2) : 0;
		memcpy(u + 1, p, sizeof p);
		if (!below(60)) memset(u + 1, 0, 12);
		if (moves) for (int i = 0; i < 3; i++) if (below(3)) p[i] += coord_in(below(20) ? 8 : 300);
		if (turns) for (int i = 3; i < 6; i++) if (below(3)) p[i] = below(3) ? p[i] + uniform(-9, 9) : angle();
	}
	if (!below(20)) {		// exactly at an update, sometimes with a newest one that has no time
		F(HISTORY + UPDATE * ((newest - 1) & 63))[0] = (float)(now - (double)0.01f);
		if (below(2)) F(HISTORY + UPDATE * newest)[0] = 0;
	}
	coords(ENTITY + 0x2c0, 6, 100);
	*answer = (int)run(fn, 1, (uint32_t[]){ ENTITY }, NULL);
	return (uint32_t)hash((uint64_t)(uint32_t)*answer, G2H(ENTITY), ENTITY_SIZE);
}

int main(int argc, char **argv)
{
	if (argc < 2) return 2;
	unsigned n = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 0) : 1000000, bad[3] = { 0 }, seen[2] = { 0 }, zeros = 0;
	start_guest();
	memcpy(G2H(IMPORTS), i_sin, (size_t)(i_end - i_sin));
	*U(IMPORTS + 0x8000) = 0x1234abcd;
	load(&hw, argv[1], "hw.dylib");
	g32 normalize = sym(&hw, "_COM_NormalizeAngles"), length = sym(&hw, "_Length"), model = sym(&hw, "_CL_InterpolateModel"), solid = sym(&hw, "_CL_SetSolidEntities");
	g_cl = sym(&hw, "_cl"), g_time = g_cl + 0x2af94;
	g32 pic = model + 0xe, cvar = *U(pic + 0x10494a);
	assert(*U(pic + 0x1042fe) == g_cl);
	*F(cvar + 0xc) = 0.01f;				// ex_interp
	strcpy(G2H(NOBODY), "models/player.mdl");
	uint32_t *want = malloc(4 * (size_t)n), *first = malloc(4 * (size_t)n);
	set_control_word(0x37f);
	for (int pass = 0; pass < 2; pass++) {
		if (pass) assert(patch_goldsrc_exact.apply(&hw) == 1);
		struct timespec a, b;
		clock_gettime(CLOCK_MONOTONIC, &a);
		for (unsigned i = 0; i < n; i++) {
			uint64_t seed = (i + 1) * 0x9e3779b97f4a7c15u;
			int answer;
			uint32_t h = angles(seed, normalize), m = interpolate(seed, model, &answer);
			if (!pass) want[i] = h, first[i] = m, seen[answer & 1]++;
			else bad[0] += h != want[i], bad[1] += m != first[i];
		}
		clock_gettime(CLOCK_MONOTONIC, &b);
		printf("%s: %.0f ns for both\n", pass ? "patched" : "original", ((double)(b.tv_sec - a.tv_sec) * 1e9 + (double)(b.tv_nsec - a.tv_nsec)) / n);
	}
	uint32_t rel = *U(solid + 0x2e1 + 1);
	for (unsigned i = 0; i < n; i++) {
		rng = (i + 1) * 0x9e3779b97f4a7c15u;
		for (int k = 0; k < 3; k++) U(ARENA)[k] = below(3) ? below(2) << 31 : below(2) ? rnd() : below(4) | below(2) << 31;
		double x, y;
		run(length, 1, (uint32_t[]){ ARENA }, &x), run(solid + 0x2e1 + 5 + rel, 1, (uint32_t[]){ ARENA }, &y);
		zeros += x == 0;
		bad[2] += (x == 0) != (y == 0);
	}
	// How often does the interpolation have to leave it to the original?
	g32 leaf = fastlibc_code_for("_interpolate", NULL);
	unsigned asked = 0, left = 0;
	for (unsigned i = 0; i < n / 10; i++) {
		int answer;
		interpolate((i + 1) * 0x9e3779b97f4a7c15u, model, &answer);
		uint32_t k = *U(ENTITY + 0x404);
		float *to = F(HISTORY + UPDATE * ((k - 1) & 63)), *from = F(HISTORY + UPDATE * ((k - 2) & 63));
		if (!to[0] || !from[0]) continue;
		asked++;
		left += (int)run(leaf, 6, (uint32_t[]){ H2G(to), H2G(from), bits(to[0]), bits(from[0]), bits((to[0] - from[0]) * uniform(0, 1.2f)), ARENA }, NULL) == 2;
	}
	printf("differ: angles %u, interpolation %u (%u returned 0, %u returned 1), zero length %u (%u zeros) of %u; %u of %u left to the original\n",
	       bad[0], bad[1], seen[0], seen[1], bad[2], zeros, n, left, asked);
	int failed = bad[0] || bad[1] || bad[2] || !seen[0] || !seen[1] || !zeros;
	puts(failed ? "FAILED" : "Every result is identical.");
	return failed;
}
