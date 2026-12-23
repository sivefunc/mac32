// While it draws a frame the engine calls S_ExtraUpdate about three times, and
// each of them asks macOS for new events, which takes 0.04 ms. That kept the
// mouse alive on machines that needed 50 ms for a frame. What it collects is
// not used before the next frame, and that one begins by asking for events
// itself. This leaves the extra calls out unless the last one was 10 ms ago.
//
// It asks twice there: CGame::SleepUntilInput calls SDL_PumpEvents, and next
// SDL_WaitEventTimeout, which does the same first unless SDL_PollEvent has not
// yet said that the last events were all. The engine always waits for that, so
// the first call goes.
// MAC32_NO_EVENTS_PATCH=1 turns it off.
#include "../src/patches.h"
#include <string.h>
#include <sys/mman.h>
#include <time.h>

#if defined(__x86_64__)
#include <x86intrin.h>
extern const uint8_t events_start[], events_last1[], events_last2[], events_limit[], events_pump[], events_end[];
__asm__(
	".text\n.code32\n"
	"_events_start:\n"			// void SDL_PumpEvents(void)
	"rdtsc\n"
	"movl %eax, %ecx\n"
	".byte 0x2b, 0x05\n"			// sub last, %eax
	"_events_last1: .long 0\n"
	".byte 0x3d\n"				// cmp $limit, %eax
	"_events_limit: .long 0\n"
	"jae 1f\n"
	"ret\n"
	"1: .byte 0x89, 0x0d\n"		// mov %ecx, last
	"_events_last2: .long 0\n"
	".byte 0xe9\n"
	"_events_pump: .long 0\n"
	"_events_end:\n.code64\n");

static uint64_t now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

static int apply(struct image *img)
{
	if (getenv("MAC32_NO_EVENTS_PATCH")) return PATCH_OFF;
	enum { CALL = 0x14, STUB = 0x169014 };
	static const uint8_t before[] = { 0x55, 0x89, 0xe5, 0x56, 0x50, 0xe8, 0, 0, 0, 0, 0x5e };
	g32 extra = macho_local_sym(img, "_S_ExtraUpdate"), accumulate = macho_local_sym(img, "_ClientDLL_IN_Accumulate");
	if (!extra || !accumulate || memcmp(G2H(extra), before, sizeof before)) return 0;
	const uint8_t *call = G2H(extra + CALL);
	uint32_t pump, after;
	memcpy(&pump, call + 1, 4), memcpy(&after, call + 6, 4);
	pump += extra + CALL + 5, after += extra + CALL + 10;
	// the call goes to the stub of SDL_PumpEvents, 0xebf20 being this function's place in the file
	if (call[0] != 0xe8 || call[5] != 0xe8 || after != accumulate || pump - extra != STUB - 0xebf20) return 0;

	enum { FIRST = 0x23, WAIT_STUB = 0x16906e, INPUT = 0x1030d0 };
	static const uint8_t then[] = { 0x89, 0x74, 0x24, 0x04, 0x8d, 0x7d, 0xb8, 0x89, 0x3c, 0x24, 0xe8 };	// SDL_WaitEventTimeout(&event, esi)
	g32 input = macho_local_sym(img, "__ZN5CGame15SleepUntilInputEi");
	uint8_t *first = G2H(input + FIRST);
	uint32_t asks, waits;
	if (!input || first[0] != 0xe8 || memcmp(first + 5, then, sizeof then)) return 0;
	memcpy(&asks, first + 1, 4), memcpy(&waits, first + 5 + sizeof then, 4);
	if (asks + input + FIRST + 5 != pump || waits + FIRST + 9 + sizeof then != WAIT_STUB - INPUT) return 0;

	uint64_t from = now(), ticks = __rdtsc();
	while (now() - from < 1000000) ;
	uint64_t limit = (__rdtsc() - ticks) * 10;
	if (!limit || limit >= UINT32_MAX / 2) return 0;

	size_t size = (size_t)(events_end - events_start);
	g32 code = low_pages((uint32_t)size, PROT_READ | PROT_WRITE | PROT_EXEC), last = low_pages(4, PROT_READ | PROT_WRITE);
	uint8_t *p = G2H(code);
	uint32_t ticks32 = (uint32_t)limit, at = (uint32_t)(events_pump - events_start), rel = pump - (code + at + 4);
	memcpy(p, events_start, size);
	memcpy(p + (events_last1 - events_start), &last, 4);
	memcpy(p + (events_last2 - events_start), &last, 4);
	memcpy(p + (events_limit - events_start), &ticks32, 4);
	memcpy(p + at, &rel, 4);
	rel = code - (extra + CALL + 5);
	memcpy(G2H(extra + CALL + 1), &rel, 4);
	memcpy(first, (const uint8_t[]){ 0x0f, 0x1f, 0x44, 0, 0 }, 5);		// nop
	return 1;
}
#else
static int apply(struct image *img) { (void)img; return PATCH_OFF; }
#endif

const struct guest_patch patch_goldsrc_events = {
	.library = "hw.dylib",
	.sha256 = "df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a",
	.game = "GoldSrc",
	.what = "asks for events once a frame, not also while drawing",
	.apply = apply,
};
