// The MP3 decoder of the Source games, as SSE2.
//
// Miles, their sound library, loads it from bin/osx32/mssmp3.asi, a Windows DLL,
// with a loader of its own. Its three transforms are x87 code almost without a branch,
// 20 us each, and in a busy fight they took a fifth of the main thread's time. The
// copies take 0.5 us. They compute with doubles instead of 64-bit mantissas, but in
// thousands of runs on random input every float they stored was the same.
#include "../src/patches.h"
#include "../src/x87sse.h"
#include <string.h>

#define U32(a) (*(uint32_t *)G2H(a))
enum { RELOCATE_CALL = 0x31597, RELOCATE = 0x59420 };	// in libMilesX86.dylib
enum { TIMESTAMP = 0x50b4008b, CHECKSUM = 0x16e05 };	// of the one mssmp3.asi this is for
static const struct { uint32_t at, size; } transforms[] = { { 0x8eb0, 0x839 }, { 0x96e9, 0x4fd }, { 0x9be6, 0x980 } };
static g32 relocate;

static void loaded(uint32_t *a, struct hres *r)
{
	r->rax = gcall(relocate, 1, a[0]);
	const g32 dll = a[0], header = dll + U32(dll + 0x3c);
	if (!(uint32_t)r->rax || header - dll > 0x400 || U32(header) != 0x4550 || U32(header + 8) != TIMESTAMP || U32(header + 0x58) != CHECKSUM) return;
	unsigned done = 0;
	for (size_t i = 0; i < sizeof transforms / sizeof *transforms; i++) {
		struct x87sse_result copy;
		const g32 fn = dll + transforms[i].at;
		if (x87sse_translate_extended(fn, transforms[i].size, &copy)) done += (unsigned)x87sse_install(fn, copy.entry);
		else fprintf(stderr, "[mac32] MP3 decoder at +%#x left alone: %s at +%#x\n", transforms[i].at, copy.fail, copy.fail_at - dll);
	}
	fprintf(stderr, "[mac32] MP3 decoder: %u of %zu transforms run as SSE2\n", done, sizeof transforms / sizeof *transforms);
}
static struct hfn hook = R("miles_dll_loaded", loaded);

static int apply(struct image *img)
{
	const g32 text = macho_local_sym(img, "_AIL_debug_log") - 0xfba0, call = text + RELOCATE_CALL;
	int32_t to;
	memcpy(&to, G2H(call + 1), 4);
	if (*(uint8_t *)G2H(call) != 0xe8 || call + 5 + (g32)to != text + RELOCATE) return 0;
	relocate = text + RELOCATE;
	to = (int32_t)(hfn_stub(&hook) - (call + 5));
	memcpy(G2H(call + 1), &to, 4);
	return 1;
}

const struct guest_patch patch_miles_mp3 = {
	.library = "libMilesX86.dylib",
	.sha256 = "64bd2ce2a4f1d222972fea4eed2aa522cbfbf383c3d79af2f80fade208b4e3aa",
	.game = "Source games",
	.what = "MP3 decoder as SSE2",
	.apply = apply,
};
