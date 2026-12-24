// Team Fortress 2, January 2024: vguimatsurface.dylib looks up each character it draws in
// two trees and calls a function for up to two comparisons on each level. The searches of
// guest/fastlibc.c, made for the same trees of Counter-Strike 1.6, remember the place.
#include "../src/patches.h"
#include <string.h>

// At `at`, where the search begins: calls find(tree, key), keeps the index and goes on at `then`
static int search(g32 at, g32 then, const uint8_t *was, const uint8_t *key_and_tree, size_t n, const uint8_t *keep, size_t keep_n, const char *find)
{
	uint8_t *p = G2H(at), *o = p;
	const g32 code = fastlibc_code_for(find, NULL);
	if (!code || memcmp(p, was, 8)) return 0;
	memcpy(o, key_and_tree, n), o += n;			// push the key, push the tree
	g32 rel = code - (at + (g32)(o - p) + 5);
	*o++ = 0xe8, memcpy(o, &rel, 4), o += 4;		// call find
	*o++ = 0x83, *o++ = 0xc4, *o++ = 8;			// add $8, %esp
	memcpy(o, keep, keep_n), o += keep_n;
	rel = then - (at + (g32)(o - p) + 5);
	*o++ = 0xe9, memcpy(o, &rel, 4);			// jmp then
	return 1;
}

static int apply(struct image *img)
{
	const g32 width = macho_local_sym(img, "__ZN8COSXFont16GetCharABCWidthsEiRiS0_S0_");
	const g32 glyph = macho_local_sym(img, "__ZN17CFontTextureCache18GetTextureForCharsEjN4vgui14FontDrawType_tEPKwPiPPfi");
	if (!width || !glyph) return 0;
	static const uint8_t width_was[8] = { 0x0f, 0xb7, 0x4b, 0x4c, 0x81, 0xf9, 0xff, 0xff }, glyph_was[8] = { 0x0f, 0xb7, 0x4f, 0x10, 0x81, 0xf9, 0xff, 0xff };
	static const uint8_t width_args[] = { 0x8d, 0x45, 0xe8, 0x50, 0xff, 0x75, 0x90 };	// lea -0x18(%ebp), %eax; push %eax; push -0x70(%ebp)
	static const uint8_t width_keep[] = { 0x89, 0x45, 0x94 };				// mov %eax, -0x6c(%ebp)
	static const uint8_t glyph_args[] = { 0x53, 0x57 };					// push %ebx; push %edi
	static const uint8_t glyph_keep[] = { 0x89, 0x45, 0x84, 0x89, 0xfe };			// mov %eax, -0x7c(%ebp); mov %edi, %esi
	return search(width + 0x32, width + 0xae, width_was, width_args, sizeof width_args, width_keep, sizeof width_keep, "_find_char_width") &&
	       search(glyph + 0x132, glyph + 0x1ae, glyph_was, glyph_args, sizeof glyph_args, glyph_keep, sizeof glyph_keep, "_find_glyph");
}

const struct guest_patch patch_tf2_fonts = {
	.library = "vguimatsurface.dylib",
	.sha256 = "a498f86720ae2df54d1f50d0a9dfb342f0695a34ab1c0d1852c0d42eeb3f10f2",
	.game = "Team Fortress 2",
	.what = "characters are found without calls",
	.apply = apply,
};
