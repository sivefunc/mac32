// patches/goldsrc_hulls.c and the copies of the skeleton's math in goldsrc_x87_exact.c
// against the engine's own R_StudioHull, on the game's models in random poses: every hit
// box must be the same to the last bit, worked out or remembered.
//
//   mac32-test-goldsrc-hulls <Half-Life folder> [poses per model]
#define main render_main
#define low_pages render_low_pages
#include "test-x87-render.c"
#undef main
#undef low_pages
g32 low_pages(uint32_t size, int prot);
#pragma push_macro("F")
#undef F
#define function exact_function
#define engine exact_engine
#define client exact_client
#define server exact_server
#define translate exact_translate
#define apply_engine exact_apply_engine
#define apply_client exact_apply_client
#include "../patches/goldsrc_x87_exact.c"
#pragma pop_macro("F")
#undef function
#undef engine
#undef client
#undef server
#undef translate
#undef apply_engine
#undef apply_client
// the first test has other things by these names
#define MODEL HULLS_MODEL
#define HULL HULLS_HULL
#define PLANES HULLS_PLANES
#include "../patches/goldsrc_hulls.c"
#include <glob.h>

int patch_jump(struct image *img, const char *name, struct hfn *h) { (void)img; (void)name; (void)h; return 1; }	// called directly here
uint64_t gcallv(g32 fn, int n, const uint32_t *args, double *st0) { return run(fn, n, args, st0); }

// every copy is made in pages of its own
g32 low_pages(uint32_t size, int prot)
{
	(void)prot;
	static g32 at = 0x10000000;
	const g32 was = at;
	at += (size + 4095) & ~4095u;
	map(was, at - was);
	return was;
}

enum { FILE_AT = 0x30000000, FILE_SIZE = 0x4000000, IN = ARENA, POSES = 24 };
g32 gcalloc(uint32_t n, uint32_t size) { (void)n, (void)size; return IN + 0x100; }	// for goldsrc_hulls_ready, which frees it again
void gfree(g32 p) { (void)p; }
static uint32_t word_of(uint32_t at) { return *U(FILE_AT + at); }

static void pose(uint32_t *a, uint64_t seed)
{
	rng = seed;
	for (int i = 0; i < 8; i++) rnd();
	a[MODEL] = ARENA + 0x1000;
	const uint32_t sequence = below(word_of(0xa4));
	float frame = below(4) ? uniform(0, 255) : (float)below(256);
	memcpy(&a[FRAME], &frame, 4);
	a[SEQUENCE] = word_of(word_of(0xa8) + 0xb0 * sequence + 0x9c) ? 0 : sequence;	// the others are in files of their own
	a[ANGLES] = IN, a[ORIGIN] = IN + 12, a[SIZE] = IN + 24, a[CONTROLLER] = IN + 36, a[BLENDING] = IN + 40, a[COUNT] = IN + 44, a[EDICT] = 0, a[SHIELD] = 0;
	for (int i = 0; i < 3; i++) F(IN)[i] = below(3) ? angle() : 0;
	coords(IN + 12, 3, 4096);
	for (int i = 0; i < 3; i++) F(IN + 24)[i] = below(2) ? 0 : (float)(16 + 2 * below(12));
	*U(IN + 36) = rnd(), *U(IN + 40) = rnd();
}
static uint64_t result(const uint32_t *a, uint32_t rax)
{
	const uint32_t n = *U(a[COUNT]);
	assert(rax == hulls && n <= BOXES);
	uint64_t h = n;
	for (uint32_t i = 0; i < n * HULL / 4; i++) h = (h ^ U(hulls)[i]) * 0x100000001b3u;
	for (uint32_t i = 0; i < n * PLANES / 4; i++) h = (h ^ U(planes)[i]) * 0x100000001b3u;
	for (uint32_t i = 0; i < n; i++) h = (h ^ U(groups)[i]) * 0x100000001b3u;
	return h;
}

int main(int argc, char **argv)
{
	if (argc < 2) return 2;
	const unsigned rounds = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 0) : 20;
	start_guest();
	map(FILE_AT, FILE_SIZE);
	memcpy(G2H(IMPORTS), i_sin, (size_t)(i_end - i_sin));
	*U(IMPORTS + 0x8000) = 0x1234abcd;
	load(&hw, argv[1], "hw.dylib");
	const uint8_t extradata[] = { 0xb8, 0, 0, 0, FILE_AT >> 24, 0xc3 };	// movl $FILE_AT, %eax; ret
	memcpy(G2H(sym(&hw, "_Mod_Extradata")), extradata, sizeof extradata);
	set_control_word(0x37f);
	assert(patch_goldsrc_hulls.apply(&hw) == 1);
	const g32 shipped = original;

	char pattern[2048];
	glob_t files = { 0 };
	snprintf(pattern, sizeof pattern, "%s/valve/models/*.mdl", argv[1]), glob(pattern, 0, NULL, &files);
	snprintf(pattern, sizeof pattern, "%s/cstrike/models/*/*.mdl", argv[1]), glob(pattern, GLOB_APPEND, NULL, &files);
	uint64_t took[3] = { 0 }, *first = calloc(files.gl_pathc * rounds * POSES, sizeof *first);
	unsigned models = 0, asked = 0, different = 0, boxes = 0;
	for (int patched = 0; patched < 2; patched++) {
		if (patched) assert(patch_goldsrc_x87_exact_engine.apply(&hw) == 1 && patch_goldsrc_hulls.apply(&hw) == 1 && original != shipped);
		for (size_t f = 0; f < files.gl_pathc; f++) {
			FILE *file = fopen(files.gl_pathv[f], "rb");
			const size_t n = file ? fread(G2H(FILE_AT), 1, FILE_SIZE, file) : 0;
			if (file) fclose(file);
			if (n < 0xf4 || memcmp(G2H(FILE_AT), "IDST", 4) || (int)word_of(0x9c) <= 0 || (int)word_of(0xa4) <= 0 || word_of(word_of(0xa8) + 0x9c)) continue;
			models += !patched;
			if (patched) goldsrc_hulls_ready(ARENA + 0x1000, FILE_AT);	// must not show in any answer
			for (unsigned round = 0; round < rounds; round++) {
				++*U(frame_count);		// a frame in which many models are asked for again and again
				for (int turn = patched; turn < 1 + 2 * patched; turn++)
					for (unsigned i = 0; i < POSES; i++) {
						uint32_t a[ARGS];
						struct hres r = { 0 };
						uint64_t *expected = &first[(f * rounds + round) * POSES + i];
						pose(a, ((uint64_t)f << 32 | (round * POSES + i)) * 0x9e3779b97f4a7c15u + 1);
						memset(G2H(planes), 0xcc, 128 * PLANES), *U(a[COUNT]) = 99;
						*F(keeps) = turn ? 1 : 0;	// the engine's own work, not its memory
						const uint64_t from = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
						if (turn) hull_for(a, &r);
						else r.rax = run(shipped, ARGS, a, NULL);
						took[turn] += clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - from;
						const uint64_t now = result(a, (uint32_t)r.rax);
						if (!turn) *expected = now, boxes += *U(a[COUNT]);
						else asked++, different += now != *expected;
					}
				assert(used == (patched ? POSES : 0));
			}
		}
	}
	const double each = models * (double)rounds * POSES * 1000;
	printf("%u models, %u hit boxes: %u of %u answers differ; the engine %.1f us, the copy %.1f, remembered %.2f\n",
	       models, boxes, different, asked, (double)took[0] / each, (double)took[1] / each, (double)took[2] / each);
	return different || !models;
}
