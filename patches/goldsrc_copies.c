// Copying a float through x87 (flds, then fstps) costs two of Rosetta's slow
// x87 instructions. SSE does the same copy: cvtss2sd/cvtsd2ss keep every value,
// denormals too, and quiet a signaling NaN exactly as an x87 load does. So each
// run of such copies in the code that predicts and runs player movement is
// done with %xmm7, which neither library uses. Nothing else in the run changes.
// The runs are listed by offset: no jump or call lands inside one, and each
// must still hold the shipped bytes. tools/test-goldsrc-copies.c checks them.
// MAC32_NO_EXACT=1 turns this off.
#include "../src/patches.h"
#include <string.h>
#include <sys/mman.h>

struct run { uint32_t at, size; };
static const struct run engine_runs[] = {
	{ 0x2a8da, 13 },
	{ 0x2a9c3, 10 },
	{ 0x2aa6c, 9 },
	{ 0x2aa78, 9 },
	{ 0x2ad6e, 26 },
	{ 0x2afcc, 9 },
	{ 0x2afd8, 9 },
	{ 0x2b1da, 26 },
	{ 0x2b2b3, 26 },
	{ 0x2b585, 9 },
	{ 0x2b591, 9 },
	{ 0x2b601, 10 },
	{ 0x2b6f5, 10 },
	{ 0x65578, 51 },
	{ 0x655c4, 31 },
	{ 0x656c0, 40 },
	{ 0x6573b, 30 },
	{ 0x657a7, 14 },
	{ 0x6580e, 342 },
	{ 0x65a0d, 295 },
	{ 0x65bd1, 261 },
	{ 0x65d28, 115 },
	{ 0x65da8, 74 },
	{ 0x65e6c, 14 },
	{ 0x65f12, 254 },
	{ 0x6610a, 138 },
	{ 0x66367, 128 },
	{ 0x66639, 36 },
	{ 0x668c3, 7 },
	{ 0x66968, 33 },
	{ 0x66c15, 51 },
	{ 0x674a4, 12 },
	{ 0x6753b, 27 },
	{ 0x67843, 40 },
	{ 0x84e2a, 7 },
	{ 0x84e4c, 7 },
	{ 0x84e6e, 7 },
	{ 0x84e90, 7 },
	{ 0x84eb2, 7 },
	{ 0x84efd, 50 },
	{ 0x85001, 7 },
	{ 0x85023, 7 },
	{ 0x85045, 7 },
	{ 0x85067, 7 },
	{ 0x85089, 7 },
	{ 0x850d4, 50 },
	{ 0x891e0, 26 },
	{ 0x89274, 14 },
	{ 0x8928c, 41 },
	{ 0x89546, 236 },
	{ 0x8968f, 53 },
	{ 0x896f6, 25 },
	{ 0x89761, 224 },
	{ 0x899ac, 200 },
	{ 0x89a85, 356 },
	{ 0x89fef, 36 },
	{ 0x8a280, 28 },
	{ 0x8a3be, 28 },
	{ 0x8a641, 135 },
	{ 0x8a6d4, 24 },
};
static const struct run client_runs[] = {
	{ 0x65d1, 130 },
	{ 0x67da, 117 },
	{ 0x6d2e, 60 },
	{ 0x6ef4, 12 },
	{ 0x6f8f, 39 },
	{ 0x7a4b7, 6 },
	{ 0x7cef6, 6 },
	{ 0x848fa, 6 },
	{ 0x87582, 12 },
	{ 0x87627, 7 },
	{ 0x8768f, 6 },
	{ 0x87703, 7 },
	{ 0x877a3, 7 },
	{ 0x87843, 7 },
	{ 0x878e3, 7 },
	{ 0x8799a, 39 },
	{ 0x87aa9, 84 },
	{ 0x87c85, 10 },
	{ 0x87cad, 10 },
	{ 0x87cd8, 10 },
	{ 0x87d00, 10 },
	{ 0x87d2b, 10 },
	{ 0x87e68, 10 },
	{ 0x87e8f, 10 },
	{ 0x87ebc, 10 },
	{ 0x87ee6, 10 },
	{ 0x87f0e, 10 },
	{ 0x87f72, 6 },
	{ 0x88046, 7 },
	{ 0x8806a, 7 },
	{ 0x88094, 7 },
	{ 0x880bb, 7 },
	{ 0x880e0, 7 },
	{ 0x8967f, 6 },
	{ 0x89708, 7 },
	{ 0x89732, 7 },
	{ 0x89741, 7 },
	{ 0x89750, 7 },
	{ 0x8975f, 7 },
	{ 0x897ad, 7 },
	{ 0x897cc, 7 },
	{ 0x897eb, 7 },
	{ 0x89836, 7 },
	{ 0x8985c, 7 },
	{ 0x898a8, 7 },
	{ 0x898ce, 7 },
	{ 0x898f4, 7 },
	{ 0x89906, 7 },
	{ 0x89918, 7 },
	{ 0x8992a, 7 },
	{ 0x8993c, 7 },
	{ 0x8994e, 7 },
	{ 0x89960, 7 },
	{ 0x89972, 7 },
	{ 0x89984, 7 },
	{ 0x89996, 7 },
	{ 0x899a8, 7 },
	{ 0x899ba, 7 },
	{ 0x899cc, 7 },
	{ 0x899de, 7 },
	{ 0x899f0, 7 },
	{ 0x89a02, 7 },
	{ 0x89a14, 7 },
	{ 0x89a26, 7 },
	{ 0x89a38, 7 },
	{ 0x89a4a, 7 },
	{ 0x89a5c, 7 },
	{ 0x89a6e, 7 },
	{ 0x89a86, 7 },
	{ 0x89a9b, 7 },
	{ 0x89ab0, 7 },
	{ 0x89ac5, 7 },
	{ 0x89b00, 7 },
	{ 0x89b12, 7 },
	{ 0x89b24, 7 },
	{ 0x89cb0, 30 },
	{ 0x89e9e, 36 },
	{ 0x8a13b, 12 },
	{ 0x8a50f, 9 },
	{ 0x8a62c, 24 },
	{ 0x8a6bf, 24 },
	{ 0x8a785, 18 },
	{ 0x8a86b, 26 },
	{ 0x8a8b9, 26 },
	{ 0x8adae, 35 },
	{ 0x8adf7, 23 },
	{ 0x8ae1d, 17 },
	{ 0x8ae52, 37 },
	{ 0x8b003, 24 },
	{ 0x8b1bd, 6 },
	{ 0x8b202, 12 },
	{ 0x8b275, 36 },
	{ 0x8b2a4, 156 },
	{ 0x8b3df, 12 },
	{ 0x8b53b, 30 },
	{ 0x8b5a7, 39 },
	{ 0x8b5da, 9 },
	{ 0x8b9bd, 12 },
	{ 0x8b9f6, 18 },
	{ 0x8bb2c, 12 },
	{ 0x8bc1f, 18 },
	{ 0x8c018, 12 },
	{ 0x8c1ce, 9 },
	{ 0x8c2f4, 13 },
	{ 0x8c380, 29 },
	{ 0x8c411, 18 },
	{ 0x8c72d, 30 },
	{ 0x8c759, 24 },
	{ 0x8c7f2, 111 },
	{ 0x8c8e0, 131 },
	{ 0x8c981, 35 },
	{ 0x8c9fa, 18 },
	{ 0x8cc0a, 12 },
	{ 0x8cc66, 30 },
	{ 0x8ce20, 12 },
	{ 0x8cf62, 18 },
	{ 0x8d04f, 18 },
	{ 0x8d06c, 24 },
	{ 0x8d15b, 12 },
	{ 0x8d315, 10 },
	{ 0x8d633, 18 },
	{ 0x8d787, 9 },
	{ 0x8d85e, 27 },
	{ 0x8d892, 12 },
	{ 0x8d8b0, 12 },
	{ 0x8d994, 39 },
	{ 0x8da23, 9 },
	{ 0x8dbfc, 18 },
	{ 0x8dc39, 35 },
	{ 0x8de57, 35 },
	{ 0x8debf, 18 },
	{ 0x8e418, 12 },
	{ 0x8e442, 12 },
	{ 0x8e4a2, 12 },
	{ 0x8e92f, 12 },
	{ 0x8eb97, 30 },
	{ 0x8ebf8, 12 },
	{ 0x8ec7b, 24 },
	{ 0x8f1ce, 18 },
	{ 0x8f223, 18 },
};

// Length of the ModRM operand at p (with SIB and displacement), or 0 for a register
static unsigned operand(const uint8_t *p)
{
	unsigned mod = p[0] >> 6, rm = p[0] & 7, n = 1;
	if (mod == 3) return 0;
	if (rm == 4) n++;
	if (mod == 1) n += 1;
	else if (mod == 2 || (mod == 0 && (rm == 5 || (rm == 4 && (p[1] & 7) == 5)))) n += 4;
	return n;
}

// Writes the run's SSE version to out; 0 if something in it is not a copy or a move
static size_t convert(const uint8_t *in, uint32_t size, uint8_t *out)
{
	uint8_t *o = out;
	for (uint32_t i = 0; i < size;) {
		const uint8_t *p = in + i;
		unsigned n;
		if (p[0] == 0xd9 && ((p[1] >> 3) & 7) == 0 && (n = operand(p + 1))) {		// flds m32
			*o++ = 0xf3, *o++ = 0x0f, *o++ = 0x5a, *o++ = (uint8_t)(p[1] | 7 << 3);	// cvtss2sd m32, %xmm7
			memcpy(o, p + 2, n - 1), o += n - 1;
			*o++ = 0xf2, *o++ = 0x0f, *o++ = 0x5a, *o++ = 0xff;			// cvtsd2ss %xmm7, %xmm7
			i += 1 + n;
		} else if (p[0] == 0xd9 && ((p[1] >> 3) & 7) == 3 && (n = operand(p + 1))) {	// fstps m32
			*o++ = 0xf3, *o++ = 0x0f, *o++ = 0x11, *o++ = (uint8_t)((p[1] & 0xc7) | 7 << 3);	// movss %xmm7, m32
			memcpy(o, p + 2, n - 1), o += n - 1;
			i += 1 + n;
		} else if (p[0] == 0x8b || p[0] == 0x89) {					// movl
			n = operand(p + 1);
			n = n ? n : 1;
			memcpy(o, p, 1 + n), o += 1 + n;
			i += 1 + n;
		} else if (p[0] == 0xc7 && ((p[1] >> 3) & 7) == 0 && (n = operand(p + 1))) {	// movl $imm, m32
			memcpy(o, p, 1 + n + 4), o += 1 + n + 4;
			i += 1 + n + 4;
		} else if (p[0] == 0xa1 || p[0] == 0xa3 || (p[0] >= 0xb8 && p[0] <= 0xbf)) {
			memcpy(o, p, 5), o += 5;
			i += 5;
		} else return 0;
		if (i > size) return 0;
	}
	// it must be copies only: as many loads as stores, a store after each load
	int depth = 0;
	for (uint32_t i = 0; i < size;) {
		const uint8_t *p = in + i;
		unsigned n = p[0] == 0xd9 || p[0] == 0x8b || p[0] == 0x89 || p[0] == 0xc7 ? operand(p + 1) : 4;
		if (p[0] == 0xd9) depth += ((p[1] >> 3) & 7) == 0 ? 1 : -1;
		if (depth < 0 || depth > 1) return 0;
		i += 1 + (n ? n : 1) + (p[0] == 0xc7 ? 4 : 0);
	}
	return depth ? 0 : (size_t)(o - out);
}

// where the library is loaded: a symbol's address less its place in the file
static int apply_runs(struct image *img, const char *known, uint32_t known_at, const struct run *runs, size_t count)
{
	if (getenv("MAC32_NO_EXACT")) return PATCH_OFF;
	size_t length;
	const uint8_t *file = macho_file_bytes(img, &length);
	g32 symbol = macho_local_sym(img, known), text = symbol - known_at;
	if (!file || !symbol) return 0;
	uint32_t room = 0;
	for (size_t k = 0; k < count; k++) room += (runs[k].size * 4 + 5 + 15) & ~15u;	// each two bytes become at most eight
	g32 code = low_pages(room, PROT_READ | PROT_WRITE | PROT_EXEC);
	uint8_t *o = G2H(code);
	unsigned done = 0;
	for (size_t k = 0; k < count; k++) {
		const struct run *r = &runs[k];
		uint8_t *at = G2H(text + r->at);
		if (r->at + r->size > length || r->size < 5 || memcmp(at, file + r->at, r->size)) continue;	// another patch is there
		size_t n = convert(at, r->size, o);
		if (!n) continue;
		uint32_t rel = (text + r->at + r->size) - (H2G(o) + n + 5);
		o[n] = 0xe9, memcpy(o + n + 1, &rel, 4);
		rel = H2G(o) - (text + r->at + 5);
		at[0] = 0xe9, memcpy(at + 1, &rel, 4);
		memset(at + 5, 0xcc, r->size - 5);
		o += (n + 5 + 15) & ~(size_t)15;
		done++;
	}
	return done > 0;
}

static int engine_copies(struct image *img) { return apply_runs(img, "_CL_RunUsercmd", 0x892f0, engine_runs, sizeof engine_runs / sizeof *engine_runs); }
static int client_copies(struct image *img) { return apply_runs(img, "_PM_Move", 0x8fa20, client_runs, sizeof client_runs / sizeof *client_runs); }

const struct guest_patch patch_goldsrc_engine_copies = {
	.library = "hw.dylib",
	.sha256 = "df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a",
	.game = "GoldSrc",
	.what = "copies floats in player movement with SSE",
	.apply = engine_copies,
};
const struct guest_patch patch_goldsrc_client_copies = {
	.library = "client.dylib",
	.sha256 = "f52ffe4e1058f08f3cc21e73a16ed3b9f3afb1fada4df05c260adb6e4242836b",
	.game = "Counter-Strike 1.6",
	.what = "copies floats in player movement with SSE",
	.apply = client_copies,
};
