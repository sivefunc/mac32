// Opt-in SSE3 FISTTP specialization for GoldSrc particle color conversion.
#include "../src/patches.h"
#include <string.h>

static int has_sse3(void)
{
#if defined(__x86_64__) || defined(__i386__)
	return __builtin_cpu_supports("sse3");
#else
	return 0;
#endif
}

struct site { uint32_t fistp, cw_start, cw_restore; uint8_t disp, slot, reg; };
static const struct site sites[] = {
	{ 0xe0019, 0xdfff4, 0xe001c, 0x8c, 0x50, 0x95 },
	{ 0xe0064, 0xe0041, 0xe0067, 0x90, 0x4e, 0x95 },
	{ 0xe00b0, 0xe008d, 0xe00b3, 0x94, 0x4c, 0x85 },
	{ 0xe00ec, 0xe00c9, 0xe00ef, 0x88, 0x4a, 0x85 },
};

/* Validate the full save/change/restore-CW sequence through FXCH. */
static int exact_setup(const uint8_t *p, uint8_t s, uint8_t r)
{
	static const uint8_t expected[] = {
		0xd9,0xbd,0,0xff,0xff,0xff, 0x66,0x8b,0,0,0xff,0xff,0xff,
		0x66,0xc7,0x85,0,0xff,0xff,0xff,0x7f,0x0c, 0xd9,0xad,0,0xff,0xff,0xff,
		0x66,0x89,0,0,0xff,0xff,0xff
	};
	uint8_t b[sizeof expected];
	memcpy(b, p, sizeof b);
	for (unsigned i = 0; i < sizeof b; i++) if (expected[i] && b[i] != expected[i]) return 0;
	return b[2] == s && b[8] == r && b[9] == s && b[16] == s &&
	       b[24] == s && b[30] == r && b[31] == s;
}

static int apply(struct image *img)
{
	const char *enabled = getenv("MAC32_PARTICLES_FISTTP");
	if (!enabled || strcmp(enabled, "1") || !has_sse3()) return 0;
	g32 fn = macho_local_sym(img, "_R_DrawParticles");
	if (!fn || memcmp(G2H(fn), "\x55\x89\xe5\x53\x57\x56", 6)) return 0;
	for (unsigned i = 0; i < sizeof sites / sizeof sites[0]; i++) {
		const struct site *s = &sites[i];
		uint8_t *cw = G2H(fn + s->cw_start - 0xdfc90);
		uint8_t *op = G2H(fn + s->fistp - 0xdfc90);
		uint8_t *restore = G2H(fn + s->cw_restore - 0xdfc90);
		if (!exact_setup(cw, s->slot, s->reg) || op[0] != 0xdb || op[1] != 0x5d || op[2] != s->disp ||
		    restore[0] != 0xd9 || restore[1] != 0xad || restore[2] != s->slot ||
		    restore[3] != 0xff || restore[4] != 0xff || restore[5] != 0xff) return 0;
		if (s->fistp == 0xe0019 &&
		    (*(uint8_t *)G2H(fn + 0xe0017 - 0xdfc90) != 0xd9 ||
		     *((uint8_t *)G2H(fn + 0xe0017 - 0xdfc90) + 1) != 0xc9)) return 0;
	}
	for (unsigned i = 0; i < sizeof sites / sizeof sites[0]; i++) {
		const struct site *s = &sites[i];
		uint8_t *cw = G2H(fn + s->cw_start - 0xdfc90);
		uint8_t *op = G2H(fn + s->fistp - 0xdfc90);
		uint8_t *restore = G2H(fn + s->cw_restore - 0xdfc90);
		memset(cw, 0x90, 35);      // keep FXCH at +35
		op[1] = 0x4d;               // DB /1: FISTTP m32int
		memset(restore, 0x90, 6);
	}
	return 1;
}

const struct guest_patch patch_goldsrc_particles = {
	.library = "hw.dylib",
	.sha256 = "df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a",
	.game = "GoldSrc",
	.what = "opt-in SSE3 particle color conversion (MAC32_PARTICLES_FISTTP)",
	.apply = apply,
};
