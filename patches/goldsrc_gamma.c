// Every frame the engine sees to it that brightness settings stay in range, and
// always finds lightgamma 1.8 below 1.8, as a float is. So it sets it to "1.8"
// again: a string freed, all of the engine's memory blocks checked, a string made.
// This leaves that out when the setting already has the text and the number that
// setting it to the same text gave the last time.
// MAC32_NO_GAMMA_PATCH=1 turns it off.
#include "../src/patches.h"
#include "../src/thunks.h"
#include <string.h>

struct cvar { g32 name, string; uint32_t flags, value; g32 next; };	// the value is a float
// Setting it does more than that for these: tell the server, clean the text, refuse it
enum { MORE_TO_DO = 0x3282 };

static g32 direct_set;

static void set_gamma(uint32_t *a, struct hres *r)
{
	static struct { g32 cvar, text; uint32_t value; } done[8];
	struct cvar *v = G2H(a[0]);
	unsigned i = 0;
	while (i < 8 && done[i].cvar && (done[i].cvar != a[0] || done[i].text != a[1])) i++;
	if (i < 8 && done[i].cvar && v->value == done[i].value && !(v->flags & MORE_TO_DO) && v->string && !strcmp(G2H(v->string), G2H(a[1]))) return;
	r->rax = gcall(direct_set, 2, a[0], a[1]);
	if (i < 8) done[i].cvar = a[0], done[i].text = a[1], done[i].value = v->value;
}

static int apply(struct image *img)
{
	if (getenv("MAC32_NO_GAMMA_PATCH")) return PATCH_OFF;
	static const uint16_t calls[] = { 0x2b, 0x43, 0x7d, 0xc1, 0x101, 0x141, 0x17d };
	static struct hfn hook = R("set_gamma", set_gamma);
	g32 filter = macho_local_sym(img, "_FilterLightParams");
	direct_set = macho_local_sym(img, "_Cvar_DirectSet");
	if (!filter || !direct_set) return 0;
	enum { CALLS = sizeof calls / sizeof calls[0] };
	for (int pass = 0; pass < 2; pass++) {
		for (unsigned i = 0; i < CALLS; i++) {
			uint8_t *p = G2H(filter + calls[i]);
			uint32_t d = direct_set - (filter + calls[i] + 5);
			if (!pass && (p[0] != 0xe8 || memcmp(p + 1, &d, 4))) return 0;
			d = hfn_stub(&hook) - (filter + calls[i] + 5);
			if (pass) memcpy(p + 1, &d, 4);
		}
	}
	return 1;
}

const struct guest_patch patch_goldsrc_gamma = {
	.library = "hw.dylib",
	.sha256 = "df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a",
	.game = "GoldSrc",
	.what = "sets brightness only when it changes",
	.apply = apply,
};
