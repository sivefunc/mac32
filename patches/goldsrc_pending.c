// The engine remembers 64 commands. Each frame makes one, and one is free again
// when the server has confirmed it, so at 100 ms no more than about 600 frames
// a second fit. Past that the engine stops predicting: the view moves only
// when the server answers. This spaces the frames so that it never gets there.
// With MAC32_FRAMESTATS it reports how many commands were waiting.
#include "../src/patches.h"
#include <string.h>
#include <sys/mman.h>
#include <time.h>

// client_static_t: the connection state, the last command confirmed and the next one, whether a demo plays
// and whether it is HLTV. With either of these CL_PredictMove predicts nothing, so there is nothing to wait for.
enum { STATE = 0, CONFIRMED = 0x3c, NEXT = 0x48, DEMO = 0x4060, HLTV = 0x4384, ACTIVE = 5 };
enum { START = 40, WANTED = 54, STOPS = 63, REMEMBERED = 128 };
#define LONGEST 8000000u			// ns between frames, so a wait alone never makes a long frame; past it (430 ms) prediction stops as before

static g32 cls, filter;
static uint64_t sent[REMEMBERED], last, reported;
static int stats;
static unsigned frames, stopped, waited, most;

static uint64_t now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
static void wait_until(uint64_t then)
{
	enum { OVERSLEEP = 300000 };		// ns
	for (uint64_t t; (t = now()) < then;)
		if (then - t > OVERSLEEP) nanosleep(&(struct timespec){ .tv_nsec = (long)(then - t - OVERSLEEP) }, NULL);
}

static void frame(uint32_t *a, struct hres *r)
{
	(void)a;
	r->rax = 0;
	uint32_t state, confirmed, next, demo, hltv;
	const uint8_t *c = G2H(cls);
	memcpy(&state, c + STATE, 4), memcpy(&confirmed, c + CONFIRMED, 4), memcpy(&next, c + NEXT, 4), memcpy(&demo, c + DEMO, 4), memcpy(&hltv, c + HLTV, 4);
	if (state != ACTIVE || demo || hltv) return;
	uint32_t pending = next - confirmed;
	uint64_t t = now();
	if (stats) {
		frames++, stopped += pending + 1 >= STOPS;
		if (pending > most && pending < 10000) most = pending;
		if (t - reported > 5000000000u) {
			fprintf(stderr, "[mac32] pending: at most %u commands; %u of %u frames without prediction, %u held back\n", most, stopped, frames, waited);
			reported = t, frames = stopped = waited = most = 0;
		}
	}
	if (pending >= START && pending < REMEMBERED) {
		uint64_t between = (t - sent[(confirmed + 1) % REMEMBERED]) / WANTED;	// the oldest one has waited this long
		if (between > LONGEST) between = LONGEST;
		if (last + between > t) waited++, wait_until(last + between), t = now();
	}
	sent[next % REMEMBERED] = last = t;
}

static int install(struct image *img)
{
	stats = getenv("MAC32_FRAMESTATS") != NULL;
	enum { PREDICT_PIC = 0x0e, CLS_LOAD = 0x1d, PENDING = 0xa3 };		// in CL_PredictMove
	g32 predict = macho_local_sym(img, "_CL_PredictMove"), host = macho_local_sym(img, "__Host_Frame");
	filter = macho_local_sym(img, "_Host_FilterTime");
	if (!predict || !host || !filter) return 0;
	static const uint8_t load[] = { 0x8b, 0xb7 }, pending[] = { 0x8b, 0x46, 0x48, 0x40, 0x2b, 0x46, 0x3c };	// movl cls, %esi; movl NEXT; incl; subl CONFIRMED
	if (memcmp(G2H(predict + CLS_LOAD), load, sizeof load) || memcmp(G2H(predict + PENDING), pending, sizeof pending)) return 0;
	uint32_t slot;
	memcpy(&slot, G2H(predict + CLS_LOAD + 2), 4);
	memcpy(&cls, G2H(predict + PREDICT_PIC + slot), 4);
	uint8_t *call = NULL;
	for (uint8_t *p = G2H(host); p < (uint8_t *)G2H(host) + 0x100; p++) {
		uint32_t rel;
		memcpy(&rel, p + 1, 4);
		if (*p == 0xe8 && H2G(p) + 5 + rel == filter) { call = p; break; }
	}
	if (!cls || !call) return 0;
	static struct hfn native = R("mac32_goldsrc_pending", frame);
	uint8_t *p = G2H(low_pages(16, PROT_READ | PROT_WRITE | PROT_EXEC));
	uint32_t rel = hfn_stub(&native) - (H2G(p) + 5);
	p[0] = 0xe8, memcpy(p + 1, &rel, 4);
	rel = filter - (H2G(p) + 10);
	p[5] = 0xe9, memcpy(p + 6, &rel, 4);
	rel = H2G(p) - (H2G(call) + 5);
	memcpy(call + 1, &rel, 4);
	return 1;
}

const struct guest_patch patch_goldsrc_pending = {
	.library = "hw.dylib",
	.sha256 = "df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a",
	.game = "GoldSrc",
	.what = "keeps the frame rate within what prediction can remember",
	.apply = install,
};
