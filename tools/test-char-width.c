// patches/char_width.h against BaseUISurface::GetCharABCwide as shipped, on made-up
// fonts: overlapping ranges, ranges without a font, characters nobody knows, and
// trees that grow or are thrown away between two questions.
//
//   mac32-test-char-width <Half-Life folder> [rounds]
#define main render_main
#include "test-x87-render.c"
#undef main
#include "../patches/char_width.h"

enum { FONTS = 20, OBJECTS = 6, MOST = 300, FONT_SPACE = 0x08000000, AMALGAMS = FONT_SPACE, RANGES = FONT_SPACE + 0x1000,
	OBJECT = FONT_SPACE + 0x2000, TREES = FONT_SPACE + 0x3000, ANSWERS = FONT_SPACE + 0x20000, LESS = FONT_SPACE + 0x21000, WIDEST = 1000000 };
struct tree { g32 less, nodes; int allocated, grow; uint16_t root, count; };
struct node { uint16_t left, right, parent, tag; int ch; int16_t b; int8_t a, c; };
static struct tree *tree_of(int i) { return G2H(OBJECT + 0x100 * (g32)i + 0x48); }

static void add(int object, int ch)
{
	struct tree *t = tree_of(object);
	struct node *n = G2H(t->nodes);
	uint16_t *link = &t->root;
	while (*link != 0xffff) {
		if (n[*link].ch == ch) return;
		link = ch < n[*link].ch ? &n[*link].left : &n[*link].right;
	}
	if (t->count == MOST) return;
	n[t->count] = (struct node){ 0xffff, 0xffff, 0, 1, ch, (int16_t)rnd(), (int8_t)rnd(), (int8_t)rnd() };
	*link = t->count++;
}
static int character(void) { return rnd() % 8 ? (int)below(260) - 20 : (int)rnd(); }

int main(int argc, char **argv)
{
	if (argc < 2) return 2;
	unsigned rounds = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 0) : 3000;
	rng = 0x9e3779b97f4a7c15u;
	start_guest();
	load(&hw, argv[1], "hw.dylib");
	set_control_word(0x37f);
	map(FONT_SPACE, 0x30000);
	const g32 original = sym(&hw, "__ZN13BaseUISurface14GetCharABCwideEmiRiS0_S0_"), widths = sym(&hw, "__ZN8COSXFont16GetCharABCWidthsEiRiS0_S0_");
	const g32 manager = (g32)run(sym(&hw, "__Z11FontManagerv"), 0, NULL, NULL);
	mprotect(G2H(original & ~4095u), 4096, PROT_READ | PROT_WRITE | PROT_EXEC);
	// The rest of the engine that this meets: two statics that are made once, what tells
	// which character is less, and macOS, which knows no further character.
	*(uint8_t *)G2H(widths + 0x11 + 0x83c3f) = *(uint8_t *)G2H(sym(&hw, "__ZNK10CUtlRBTreeIN8COSXFont11abc_cache_tEtE4FindERKS1_") + 0xe + 0x833c2) = 1;
	*(uint32_t *)G2H(widths + 0x11 + 0x83c37) = ~0u, *(uint32_t *)G2H(widths + 0x11 + 0x83c3b) = 0x1ffff;
	static const uint8_t less[] = { 0x8b, 0x44, 0x24, 4, 0x8b, 0x4c, 0x24, 8, 0x8b, 0, 0x3b, 1, 0x0f, 0x9c, 0xc0, 0xc3 };
	memcpy(G2H(LESS), less, sizeof less);
	static const uint8_t none[] = { 0xb8, 1, 0, 0, 0 };
	uint8_t *macos = G2H(widths + 0x128);
	assert(*macos == 0xe8);
	mprotect((void *)((uintptr_t)macos & ~(uintptr_t)4095), 8192, PROT_READ | PROT_WRITE | PROT_EXEC);
	memcpy(macos, none, sizeof none);
	*(g32 *)G2H(manager) = AMALGAMS;

	const g32 quick = char_width_code(original, sym(&hw, "__Z11FontManagerv"));
	assert(quick);
	unsigned asked = 0, unknown = 0, without_font = 0, wrong = 0;
	for (unsigned round = 0; round < rounds; round++) {
		for (int i = 0; i < OBJECTS; i++) if (!round || !below(6)) {
			*tree_of(i) = (struct tree){ LESS, TREES + (g32)i * MOST * sizeof(struct node), MOST, 0, 0xffff, 0 };
			for (int n = (int)below(500); n > 0; n--) add(i, character());
		}
		for (int i = 0; i < FONTS; i++) if (!round || !below(6)) {
			g32 at = RANGES + 0x80 * (g32)i;
			*(g32 *)G2H(AMALGAMS + 0x3c * (g32)i) = at;
			*(int *)G2H(AMALGAMS + 0x3c * (g32)i + 0x34) = WIDEST;
			int count = *(int *)G2H(AMALGAMS + 0x3c * (g32)i + 12) = (int)below(5);
			for (int k = 0; k < count; k++) {
				int *range = G2H(at + 12 * (g32)k);
				range[0] = (int)below(100) - 10, range[1] = range[0] + (int)below(300);
				range[2] = below(8) ? (int)(OBJECT + 0x100 * below(OBJECTS)) : 0;
			}
		}
		for (int k = 0; k < 200; k++) {
			uint32_t font = below(FONTS);
			int ch = character(), out[2][3];
			for (int which = 0; which < 2; which++) {
				int *o = G2H(ANSWERS);
				o[0] = 11, o[1] = 22, o[2] = 33;
				run(which ? quick : original, 6, (uint32_t[]){ 0, font, (uint32_t)ch, ANSWERS, ANSWERS + 4, ANSWERS + 8 }, NULL);
				memcpy(out[which], o, sizeof out[which]);
			}
			asked++;
			if (out[0][0] == 11) unknown++;
			else if (out[0][1] == WIDEST) without_font++;
			if (!memcmp(out[0], out[1], sizeof out[0])) continue;
			if (!wrong++) printf("font %u, character %d: %d %d %d, not %d %d %d\n", font, ch, out[1][0], out[1][1], out[1][2], out[0][0], out[0][1], out[0][2]);
		}
		add((int)below(OBJECTS), character());
	}
	unsigned known = asked - unknown - without_font;
	int failed = wrong || known < asked / 10 || unknown < asked / 10 || without_font < asked / 10;
	printf("%u widths asked: %u known, %u not known yet, %u without a font; %u wrong\n", asked, known, unknown, without_font, wrong);
	puts(failed ? "FAILED" : "Every width is the same.");
	return failed;
}
