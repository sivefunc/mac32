// patches/goldsrc_weapons.c may not change one bit. This runs the client's own
// two weapon loops on random input, and the replacements on the same input.
//
//   mac32-test-goldsrc-weapons <Half-Life folder> [inputs]
#define main render_main
#include "test-x87-render.c"
#undef main
static g32 return_stub;
static g32 test_stub(struct hfn *h) { (void)h; return return_stub; }
#define hfn_stub test_stub
#include "../patches/goldsrc_weapons.c"

enum { FROM = ARENA + 0x1000, TO = ARENA + 0x3000, CMD = ARENA + 0x5000, GUNS = ARENA + 0x8000, GUN = 0x200, STATE = DATA + WEAPONS * DATA_SIZE };

static uint32_t value(void)
{
	static const uint32_t odd[] = { 0, 0x80000000, 0x7f800000, 0xff800000, 0x7fc00000, 0x7f800001, 0xffa00000, 1, 0x80000001, 0x7f7fffff, SMALL_FLOAT, MINUS_ONE, 0x447a0000, 0x42c80000 };
	switch (below(8)) {
	case 0: return rnd();
	case 1: return odd[below(sizeof odd / sizeof *odd)];
	case 2: return bits((float)below(3000) / 1000);				// close to where a timer ends
	case 3: return bits((float)below(256) / 1000 + uniform(-0.002f, 0.002f));
	case 4: return bits((float)below(256) / 1000) + below(5) - 2;		// a few bits from it
	case 5: { float f = uniform(-1, 1); return bits(f * ldexpf(1, -(int)below(40))); }
	default: return bits(uniform(-1.1f, 10));
	}
}

static void fill(uint64_t seed, g32 table)
{
	rng = seed;
	for (int i = 0; i < STATE / 4; i++) U(FROM)[i] = value(), U(TO)[i] = value();
	for (int i = 0; i < WEAPONS; i++) {
		U(table)[i] = below(5) ? GUNS + (uint32_t)i * GUN : 0;
		for (int k = 0; k < GUN / 4; k++) U(GUNS + (uint32_t)i * GUN)[k] = value();
	}
	*U(CMD) = rnd();
	if (!below(4)) B(CMD)[2] = 0;
}

int main(int argc, char **argv)
{
	if (argc < 2) return 2;
	unsigned n = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 0) : 200000, bad = 0, glue = 0;
	start_guest();
	load(&cl, argv[1], "cstrike/cl_dlls/client.dylib");
	g32 fn = sym(&cl, "__Z20HUD_WeaponsPostThinkP13local_state_sS0_P9usercmd_sdj"), pic = fn + PIC, table = pic + TABLE;
	return_stub = low_pages(4096, 0), *B(return_stub) = 0xc3;

	// enter at the first loop, go from its end to the second one, and leave after that
	g32 enter = low_pages(4096, 0), middle = enter + 64, leave = enter + 128;
	uint8_t begin[] = { 0x55, 0x89, 0xe5, 0x53, 0x57, 0x56, 0x81, 0xec, 0xcc, 0, 0, 0,		// as the function begins
			    0xbe, 0, 0, 0, 0, 0xb9, 0, 0, 0, 0,				// mov pic, %esi; mov table, %ecx
			    0x8b, 0x7d, 0x08, 0x8b, 0x5d, 0x0c, 0x89, 0xb5, 0x48, 0xff, 0xff, 0xff };	// from, to; mov %esi, -0xb8(%ebp)
	memcpy(begin + 13, &pic, 4), memcpy(begin + 18, &table, 4);
	memcpy(G2H(enter), begin, sizeof begin);
	patch_leave(enter + sizeof begin, fn + IN);
	*B(middle) = 0xbe, memcpy(G2H(middle + 1), &pic, 4);
	patch_leave(middle + 5, fn + 0x998);						// leal table, %edx; ...
	static const uint8_t end[] = { 0x81, 0xc4, 0xcc, 0, 0, 0, 0x5e, 0x5f, 0x5b, 0x5d, 0xc3 };
	memcpy(G2H(leave), end, sizeof end);

	uint8_t in_end[5], out_end[5];
	memcpy(in_end, G2H(fn + IN_END), 5), memcpy(out_end, G2H(fn + OUT_END), 5);
	set_control_word(0x37f);
	uint8_t *want = malloc(STATE), *guns = malloc(WEAPONS * GUN);
	uint32_t call[3] = { FROM, TO, CMD }, in[2] = { FROM, table }, out[3] = { TO, table, CMD };
	uint64_t ns[2] = { 0 };
	unset = *F(pic + UNSET), small = *D(pic + SMALL);
	patch_leave(fn + IN_END, middle), patch_leave(fn + OUT_END, leave);
	for (unsigned i = 0; i < n; i++) {
		uint64_t seed = (i + 1) * 0x9e3779b97f4a7c15u;
		double left = 0;
		struct hres r;
		fill(seed, table);
		uint64_t t = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
		run(enter, 3, call, &left);
		ns[0] += clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t;
		glue += left != -0.001;
		memcpy(want, G2H(TO), STATE), memcpy(guns, G2H(GUNS), WEAPONS * GUN);
		fill(seed, table);
		t = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
		weapons_in(in, &r), weapons_out(out, &r);
		ns[1] += clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t;
		int differ = memcmp(want, G2H(TO), STATE) || memcmp(guns, G2H(GUNS), WEAPONS * GUN);
		if (differ && bad++ < 5)
			for (int k = 0; k < STATE / 4; k++)
				if (((uint32_t *)want)[k] != U(TO)[k]) printf("input %u, +%#x: %08x, not %08x\n", i, k * 4, U(TO)[k], ((uint32_t *)want)[k]);
	}
	// the patched function must pass through the same places with the same constant left on the x87 stack
	memcpy(G2H(fn + IN_END), in_end, 5), memcpy(G2H(fn + OUT_END), out_end, 5);
	assert(install(&cl) == 1);
	patch_leave(fn + IN_END, middle), patch_leave(fn + OUT_END, leave);
	double left = 0;
	run(enter, 3, call, &left);
	glue += left != -0.001;
	printf("original %.0f ns, replacement %.0f ns; %u of %u inputs differ, %u wrong exits\n", (double)ns[0] / n, (double)ns[1] / n, bad, n, glue);
	puts(bad || glue ? "FAILED" : "Every result is identical.");
	return bad || glue;
}
