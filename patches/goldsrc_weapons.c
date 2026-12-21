// The client runs its weapon code again for every command the server has not
// confirmed: about ten times a frame at 100 ms. Each run copies all weapons in
// and out and moves their timers on, some 2000 x87 instructions. The same two
// loops in host code, exact to the bit: weapon prediction depends on them.
#include "../src/patches.h"
#include "../src/thunks.h"
#include <string.h>

enum { WEAPONS = 32, DATA = 0x330, DATA_SIZE = 0x58 };		// local_state_t's weapon_data_t[32]
enum { IN = 0x5e, IN_END = 0x125, OUT_LOOP = 0x9a6, OUT_END = 0xc22 };	// in HUD_WeaponsPostThink
enum { PIC = 0x11, TABLE = 0x10c7bf, THOUSAND = 0xe24fb, UNSET = 0xe24ff, MINUS_THOUSAND = 0xe2503, SMALL = 0xe250f };

static float unset;		// a timer with this value stands still
static double small;		// the least a timer goes down to: -0.001 (as a double; stored as a float)
enum { SMALL_FLOAT = 0xba83126f, MINUS_ONE = 0xbf800000 };

static uint32_t get(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static float getf(const uint8_t *p) { float v; memcpy(&v, p, 4); return v; }
static void put(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void putf(uint8_t *p, float v) { memcpy(p, &v, 4); }
// what loading and storing a float does to the bits: only a signaling NaN changes
static uint32_t loaded(uint32_t v) { return (v & 0x7fffffff) > 0x7f800000 ? v | 0x400000 : v; }

// (float)(x - q) as x87 rounds it: first to 64 bits, then to 24
struct step { long double q; double near; };
static float less(float x, struct step s)
{
	double r = (double)x - s.near, e = (__builtin_fabs((double)x) + s.near) * 0x1p-51;
	float a = (float)(r - e), b = (float)(r + e);
	uint32_t i, j;
	memcpy(&i, &a, 4), memcpy(&j, &b, 4);
	if (__builtin_expect(i == j && e < 1e30, 1)) return a;	// no rounding on the way can matter
	return (float)((long double)x - s.q);
}

// weapons_in(const local_state_t *from, weapon **weapons)
static void weapons_in(uint32_t *a, struct hres *r)
{
	const uint8_t *d = (const uint8_t *)G2H(a[0]) + DATA;
	const g32 *weapon = G2H(a[1]);
	r->rax = 0;
	for (int i = 0; i < WEAPONS; i++, d += DATA_SIZE) {
		if (!weapon[i]) continue;
		uint8_t *w = G2H(weapon[i]);
		put(w + 0xe8, get(d + 0x14));
		put(w + 0xec, get(d + 0x18));
		put(w + 0xdc, get(d + 0x04));
		put(w + 0xc8, loaded(get(d + 0x08)));
		put(w + 0xcc, loaded(get(d + 0x0c)));
		put(w + 0x13c, loaded(get(d + 0x1c)));
		put(w + 0xd0, loaded(get(d + 0x10)));
		put(w + 0x110, get(d + 0x30));
		put(w + 0x88, loaded(get(d + 0x4c)));
		put(w + 0x8c, loaded(get(d + 0x50)));
		put(w + 0x90, get(d + 0x38));
		put(w + 0x138, get(d + 0x34));
		put(w + 0x10c, loaded(get(d + 0x28)));
	}
}

static void timer(uint8_t *to, float from, struct step s, double least, uint32_t least_bits)
{
	float v = less(from, s);
	putf(to, v);
	if (least > (double)v) put(to, least_bits);
}

// weapons_out(local_state_t *to, weapon **weapons, const usercmd_t *cmd)
static void weapons_out(uint32_t *a, struct hres *r)
{
	uint8_t *d = (uint8_t *)G2H(a[0]) + DATA;
	const g32 *weapon = G2H(a[1]);
	struct step s = { .q = (long double)*((const uint8_t *)G2H(a[2]) + 2) / 1000 };	// cmd->msec
	s.near = (double)s.q;
	r->rax = 0;
	for (int i = 0; i < WEAPONS; i++, d += DATA_SIZE) {
		if (!weapon[i]) { memset(d, 0, DATA_SIZE); continue; }
		const uint8_t *w = G2H(weapon[i]);
		put(d + 0x14, get(w + 0xe8));
		put(d + 0x18, get(w + 0xec));
		put(d + 0x04, get(w + 0xdc));
		put(d + 0x34, get(w + 0x138));
		put(d + 0x30, get(w + 0x110));
		put(d + 0x28, loaded(get(w + 0x10c)));
		put(d + 0x4c, loaded(get(w + 0x88)));
		put(d + 0x50, loaded(get(w + 0x8c)));
		put(d + 0x38, get(w + 0x90));
		timer(d + 0x1c, getf(w + 0x13c), s, small, SMALL_FLOAT);
		timer(d + 0x2c, getf(d + 0x2c), s, -1, MINUS_ONE);
		timer(d + 0x08, getf(w + 0xc8), s, -1, MINUS_ONE);
		timer(d + 0x0c, getf(w + 0xcc), s, small, SMALL_FLOAT);
		timer(d + 0x10, getf(w + 0xd0), s, small, SMALL_FLOAT);
		float v = getf(d + 0x20);
		if (v != unset) timer(d + 0x20, v, s, small, SMALL_FLOAT);
	}
}

static g32 patch_call(g32 at, struct hfn *h)
{
	uint8_t *p = G2H(at);
	uint32_t rel = hfn_stub(h) - (at + 5);
	p[0] = 0xe8, memcpy(p + 1, &rel, 4);
	return at + 5;
}
static void patch_leave(g32 at, g32 to)
{
	uint8_t *p = G2H(at);
	uint32_t rel = to - (at + 5);
	p[0] = 0xe9, memcpy(p + 1, &rel, 4);
}

static int install(struct image *img)
{
	if (getenv("MAC32_NO_EXACT")) return PATCH_OFF;
	g32 fn = macho_local_sym(img, "__Z20HUD_WeaponsPostThinkP13local_state_sS0_P9usercmd_sdj");
	if (!fn) return 0;
	static const uint8_t in[] = { 0x31, 0xd2, 0x8b, 0x31, 0x85, 0xf6 }, in_end[] = { 0xd9, 0x87, 0x24, 0x03, 0, 0 };
	static const uint8_t out[] = { 0x31, 0xf6, 0xd9, 0x80 }, out_end[] = { 0x8b, 0x45, 0x10, 0x0f, 0xb6, 0x40, 0x02 };
	if (memcmp(G2H(fn + IN), in, sizeof in) || memcmp(G2H(fn + IN_END), in_end, sizeof in_end)
	    || memcmp(G2H(fn + OUT_LOOP), out, sizeof out) || memcmp(G2H(fn + OUT_END), out_end, sizeof out_end)) return 0;
	g32 pic = fn + PIC;
	memcpy(&unset, G2H(pic + UNSET), 4), memcpy(&small, G2H(pic + SMALL), 8);
	if (*(float *)G2H(pic + THOUSAND) != 1000 || *(float *)G2H(pic + MINUS_THOUSAND) != -1000 || small != -0.001) return 0;
	static struct hfn native_in = R("mac32_client_weapons_in", weapons_in), native_out = R("mac32_client_weapons_out", weapons_out);

	static const uint8_t in_args[] = { 0x89, 0x3c, 0x24, 0x89, 0x4c, 0x24, 0x04 };		// mov %edi, (%esp); mov %ecx, 4(%esp)
	memcpy(G2H(fn + IN), in_args, sizeof in_args);
	patch_leave(patch_call(fn + IN + sizeof in_args, &native_in), fn + IN_END);

	static const uint8_t out_args[] = {	// mov %ebx, (%esp); mov %edx, 4(%esp); mov 16(%ebp), %ecx; mov %ecx, 8(%esp)
		0x89, 0x1c, 0x24, 0x89, 0x54, 0x24, 0x04, 0x8b, 0x4d, 0x10, 0x89, 0x4c, 0x24, 0x08,
	};
	memcpy(G2H(fn + OUT_LOOP), out_args, sizeof out_args);
	g32 at = patch_call(fn + OUT_LOOP + sizeof out_args, &native_out), constant = pic + SMALL;
	memcpy(G2H(at), (uint8_t[]){ 0xdd, 0x05 }, 2), memcpy(G2H(at + 2), &constant, 4);	// fldl constant: the rest expects it
	patch_leave(at + 6, fn + OUT_END);
	return 1;
}

const struct guest_patch patch_goldsrc_weapons = {
	.library = "client.dylib",
	.sha256 = "f52ffe4e1058f08f3cc21e73a16ed3b9f3afb1fada4df05c260adb6e4242836b",
	.game = "Counter-Strike 1.6",
	.what = "exact weapon timers without x87",
	.apply = install,
};
