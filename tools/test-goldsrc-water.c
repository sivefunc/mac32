// patches/goldsrc_water.c against the engine's own EmitWaterPolys on random polygons:
// what the engine sends to OpenGL and what lies in the queue must be the same, to the
// last bit at 53-bit precision. Now and then the queue is full or not this thread's.
//
//   mac32-test-goldsrc-water <Half-Life folder> [surfaces]
#define main render_main
#include "test-x87-render.c"
#undef main
#include "../src/fastlibc.h"
#include "../patches/goldsrc_water.c"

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

enum { QUEUE = ARENA + 0x60000, COMMANDS = QUEUE + 0x100, CORNERS = ARENA + 0x62000, POLYS = ARENA + 0x20000, MOST = 12, WATER = 77 };
int gl_batch_wall_queue(struct gl_wall_queue *q)
{
	*q = (struct gl_wall_queue){ .stack_lo = QUEUE, .stack_hi = QUEUE + 4, .active = QUEUE + 8, .write = QUEUE + 12, .corner = QUEUE + 16,
		.end = COMMANDS + 20 * 8, .last_corner = CORNERS + 28 * 200, .water = WATER };
	return 1;
}

static g32 view_height;
static int surface(uint64_t seed)	// how many polygons
{
	rng = seed;
	entity();
	textured();
	*D(g_time) = uniform(1, 3600) + 1e-5 * below(1000);
	F(*U(g_currententity))[0x2f0 / 4] = below(8) ? uniform(0, 8) : 0;
	F(view_height)[0x78 / 4] = coord();
	*U(A + 0x40 + 0x44) = A + 0xa0;		// the palette with the colour of the fog under water
	const int n = 1 + (int)below(MOST);
	for (int i = 0; i < n; i++) {
		const g32 at = POLYS + 0x800 * (g32)i;
		polygon(at, 1 + below(below(5) ? 8 : 64));
		for (uint32_t k = 0; k < *U(at + 8); k++) for (int e = 3; e < 5; e++) F(at + 16 + 28 * k)[e] = coord_in(2048);
		*U(at) = i + 1 < n ? at + 0x800 : 0;
	}
	*U(SURFS + 0x24) = POLYS;
	return n;
}

struct seen { unsigned n, polygons, queued; uint32_t v[MOST * 64 * 5 + MOST]; };
static void corner(struct seen *s, const uint32_t *at) { memcpy(s->v + s->n, at, 20), s->n += 5; }
static unsigned ids[4];		// Begin, End, TexCoord2f, Vertex3fv
static void called(struct seen *s)
{
	uint32_t st[2] = { 0 }, all[5];
	unsigned count = 0, start = 0;
	for (g32 a = GL_LOG + 16; a < *U(GL_LOG_POS);) {
		const uint32_t *v = U(a), id = *v++;
		if (id == ids[0]) start = s->n++, count = 0, a += 8, assert(*v == 9);
		else if (id == ids[1]) s->v[start] = count, s->polygons++, a += 4;
		else if (id == ids[2]) memcpy(st, v, 8), a += 12;
		else if (id == ids[3]) memcpy(all, v, 12), memcpy(all + 3, st, 8), corner(s, all), count++, a += 16;
		else assert(!"an unexpected GL call");
	}
}
int main(int argc, char **argv)
{
	if (argc < 2) return 2;
	unsigned n = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 0) : 20000;
	start_guest();
	memcpy(G2H(IMPORTS), i_sin, (size_t)(i_end - i_sin));
	*U(IMPORTS + 0x8000) = 0x1234abcd;
	load(&hw, argv[1], "hw.dylib"), load(&pm, argv[1], "valve/cl_dlls/particleman.dylib");
	g_cl = sym(&hw, "_cl"), g_time = g_cl + 0x2af94, g_currententity = sym(&hw, "_currententity");
	stub_gl();
	const char *const names[4] = { "_qglBegin", "_qglEnd", "_qglTexCoord2f", "_qglVertex3fv" };
	for (int i = 0; i < 4; i++) ids[i] = *U(*U(sym(&hw, names[i])) + 7);
	const g32 fn = sym(&hw, "_EmitWaterPolys");
	view_height = *U(fn + 0xe + 0xb3022);

	uint64_t took[2] = { 0 };
	unsigned different = 0, whole = 0, split = 0, none = 0, corners = 0;
	struct seen *seen = calloc(1, sizeof *seen);
	uint64_t *sums = calloc(n, sizeof *sums);
	for (int patched = 0; patched < 2; patched++) {
		if (patched) assert(patch_goldsrc_water.apply(&hw) == 1);
		for (int speed = 0; speed < 2; speed++) {
			set_control_word(speed ? 0x37f : 0x27f);
			for (unsigned i = 0; i < (speed ? n / 20 : n); i++) {
				const int polygons = surface(((uint64_t)i + 1) * 0x9e3779b97f4a7c15u);
				const int backwards = (int)below(2), other = !below(10);
				uint32_t *q = U(QUEUE);
				q[0] = STACK, q[1] = other ? STACK + 16 : STACK + STACK_SIZE, q[2] = 1;
				q[3] = COMMANDS + (speed ? 0 : 20 * below(9)), q[4] = CORNERS + (speed ? 0 : 28 * below(210));
				const uint32_t first = q[3];
				*U(GL_LOG_POS) = GL_LOG + 16;
				uint64_t from = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
				run(fn, 2, (uint32_t[]){ SURFS, (uint32_t)backwards }, NULL);
				if (speed) { took[patched] += clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - from; continue; }
				seen->n = seen->polygons = seen->queued = 0;
				if (patched) {		// what is in the queue comes before what went to OpenGL
					for (g32 c = first; c < q[3]; c += 20) {
						assert(U(c)[0] == WATER);
						seen->v[seen->n++] = U(c)[1], seen->polygons++, seen->queued++;
						for (uint32_t k = 0; k < U(c)[1]; k++) corner(seen, U(U(c)[2] + 28 * k));
					}
				}
				called(seen);
				assert(seen->polygons == (unsigned)polygons);
				uint64_t h = 1;
				for (unsigned k = 0; k < seen->n; k++) h = (h ^ seen->v[k]) * 0x100000001b3u;
				if (!patched) { sums[i] = h, corners += seen->n / 5; continue; }
				different += h != sums[i];
				if (!seen->queued) none++; else if (seen->queued == (unsigned)polygons) whole++; else split++;
			}
		}
	}
	printf("%u of %u surfaces with %u corners differ; %u went into the queue whole, %u in part, %u not; %.0f ns a surface, then %.0f\n",
	       different, n, corners, whole, split, none, (double)took[0] / (n / 20), (double)took[1] / (n / 20));
	return different || !whole || !split || !none;
}
