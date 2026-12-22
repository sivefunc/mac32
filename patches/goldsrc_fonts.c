// The engine looks the width of every character it draws up in a tree, and the
// client asks for the widths of all 256 twice a frame (hudGetScreenInfo).
// This makes the lookup cheap and answers the 256 in one go, from memory as long
// as the trees are what they were.
#include "../src/patches.h"
#include "../src/thunks.h"
#include <string.h>
#include <sys/mman.h>
#include "char_width.h"

struct font_range { int first, last; g32 font; };
struct amalgam { g32 ranges; int allocated, grow, count; uint8_t rest[0x3c - 16]; };	// CFontAmalgam
struct tree { g32 less, nodes; int allocated, grow; uint16_t root, count; };
struct node { uint16_t left, right, parent, tag; int ch; int16_t b; int8_t a, c; };	// of COSXFont's widths
_Static_assert(sizeof(struct amalgam) == 0x3c && sizeof(struct node) == 16, "engine layout");
enum { WIDTHS = 0x48 };				// the tree in COSXFont

static g32 surface, manager, get_width;

// The last answers, each with a copy of all it was read from.
enum { KEPT = 4, KEPT_RANGES = 4, KEPT_NODES = 1024 };
static struct answer {
	uint32_t font;
	int count;
	struct font_range ranges[KEPT_RANGES];
	struct tree trees[KEPT_RANGES];
	struct node nodes[KEPT_RANGES][KEPT_NODES];
	int16_t widths[256];
} answers[KEPT];

static int still_true(const struct answer *a, const struct amalgam *font)
{
	if (!a->count || a->count != font->count || memcmp(a->ranges, G2H(font->ranges), (size_t)a->count * sizeof a->ranges[0])) return 0;
	for (int i = 0; i < a->count; i++) {
		if (!a->ranges[i].font) continue;
		const struct tree *t = G2H(a->ranges[i].font + WIDTHS);
		if (memcmp(t, &a->trees[i], sizeof *t) || memcmp(a->nodes[i], G2H(t->nodes), (size_t)t->allocated * sizeof(struct node))) return 0;
	}
	return 1;
}

static void keep(struct answer *a, uint32_t id, const struct amalgam *font, const int16_t *widths)
{
	a->count = 0;
	if (font->count > KEPT_RANGES) return;
	memcpy(a->ranges, G2H(font->ranges), (size_t)font->count * sizeof a->ranges[0]);
	for (int i = 0; i < font->count; i++) {
		if (!a->ranges[i].font) continue;
		const struct tree *t = G2H(a->ranges[i].font + WIDTHS);
		if (t->allocated < 0 || t->allocated > KEPT_NODES) return;
		a->trees[i] = *t;
		memcpy(a->nodes[i], G2H(t->nodes), (size_t)t->allocated * sizeof(struct node));
	}
	memcpy(a->widths, widths, sizeof a->widths);
	a->font = id, a->count = font->count;
}

// char_widths(short *widths, font): 1 if all 256 were known
static void char_widths(uint32_t *a, struct hres *r)
{
	r->rax = 0;
	// the engine's own surface, with its own GetCharABCwide?
	g32 object = (g32)gcall(surface, 0);
	if (!object || ((g32 *)G2H(*(g32 *)G2H(object)))[0x100 / 4] != get_width) return;
	const struct amalgam *all = G2H(*(g32 *)G2H((g32)gcall(manager, 0))), *font = &all[a[1]];
	const struct font_range *ranges = G2H(font->ranges);
	struct answer *kept = &answers[a[1] % KEPT];
	if (kept->font == a[1] && still_true(kept, font)) {
		memcpy(G2H(a[0]), kept->widths, sizeof kept->widths);
		r->rax = 1;
		return;
	}
	int16_t widths[256];
	for (int ch = 0; ch < 256; ch++) {
		int i = 0;
		while (i < font->count && !(ranges[i].first <= ch && ch <= ranges[i].last)) i++;
		if (i >= font->count || !ranges[i].font) return;
		const struct tree *t = G2H(ranges[i].font + WIDTHS);
		const struct node *nodes = G2H(t->nodes), *n;
		uint16_t at = t->root;
		for (;; at = ch < n->ch ? n->left : n->right) {
			if (at == 0xffff) return;
			n = &nodes[at];
			if (n->ch == ch) break;
		}
		widths[ch] = (int16_t)(n->a + n->b + n->c);
	}
	keep(kept, a[1], font, widths);
	memcpy(G2H(a[0]), widths, sizeof widths);
	r->rax = 1;
}

static void jump(g32 at, g32 to)
{
	uint32_t d = to - (at + 5);
	*(uint8_t *)G2H(at) = 0xe9;
	memcpy(G2H(at + 1), &d, 4);
}

static int apply(struct image *img)
{
	if (getenv("MAC32_NO_FONT_CACHE")) return PATCH_OFF;
	g32 find_width = macho_local_sym(img, "__ZNK10CUtlRBTreeIN8COSXFont11abc_cache_tEtE4FindERKS1_");
	g32 find_glyph = macho_local_sym(img, "__ZNK10CUtlRBTreeIN17CFontTextureCache12cacheentry_tEtE4FindERKS1_");
	g32 info = macho_local_sym(img, "_VGUI2_MessageFontInfo");
	surface = macho_local_sym(img, "__ZN5vgui27surfaceEv"), manager = macho_local_sym(img, "__Z11FontManagerv");
	get_width = macho_local_sym(img, "__ZN13BaseUISurface14GetCharABCwideEmiRiS0_S0_");
	g32 width = fastlibc_code_for("_find_char_width", NULL), glyph = fastlibc_code_for("_find_glyph", NULL);
	if (!find_width || !find_glyph || !info || !surface || !manager || !get_width || !width || !glyph) return 0;
	g32 widths = char_width_code(get_width, manager);
	if (!widths) return 0;
	enum { LOOP = 0x24, LOOP_BODY = 0x30, DONE = 0x73 };
	static const uint8_t before[] = { 0x85, 0xf6, 0x74, 0x4f, 0x31, 0xdb };		// test esi,esi; je done; xor ebx,ebx
	if (memcmp(G2H(info + LOOP - 4), before, sizeof before)) return 0;
	static struct hfn native = R("font_char_widths", char_widths);
	g32 code = low_pages(4096, PROT_READ | PROT_WRITE | PROT_EXEC);
	uint8_t stub[] = {
		0x89, 0x34, 0x24,		// mov %esi, (%esp)
		0x89, 0x7c, 0x24, 0x04,		// mov %edi, 4(%esp)
		0xe8, 0, 0, 0, 0,		// call char_widths
		0x31, 0xdb,			// xor %ebx, %ebx
		0x85, 0xc0,			// test %eax, %eax
		0x0f, 0x85, 0, 0, 0, 0,		// jnz done
	};
	uint32_t call = hfn_stub(&native) - (code + 12), done = info + DONE - (code + 22);
	memcpy(stub + 8, &call, 4), memcpy(stub + 18, &done, 4);
	memcpy(G2H(code), stub, sizeof stub);
	jump(code + sizeof stub, info + LOOP_BODY);
	jump(info + LOOP, code);
	jump(find_width, width), jump(find_glyph, glyph), jump(get_width, widths);
	return 1;
}

const struct guest_patch patch_goldsrc_fonts = {
	.library = "hw.dylib",
	.sha256 = "df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a",
	.game = "GoldSrc",
	.what = "quick character widths",
	.apply = apply,
};
