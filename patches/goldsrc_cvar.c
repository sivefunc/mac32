// Some variables are set again in every frame, to the text they already have. Each time
// the engine frees that text, looks for room for the same one and copies it there. This
// leaves that out when Cvar_DirectSet has found the text to be the same. All else it
// does stays, also reading the number again: parts of the engine change that alone.
#include "../src/patches.h"
#include <string.h>
#include <sys/mman.h>

static int apply(struct image *img)
{
	enum { COPY = 0x409, NUMBER = 0x434 };		// Z_Free(var->string) and what follows, up to Q_atof(var->string)
	static const uint8_t compared[] = { 0x89, 0x85, 0xe0, 0xfb, 0xff, 0xff };	// movl %eax, -0x420(%ebp): what Q_strcmp said
	static const uint8_t copy[] = { 0x8b, 0x43, 0x04, 0x89, 0x04, 0x24, 0xe8 };	// movl 4(%ebx), %eax; movl %eax, (%esp); call
	static const uint8_t number[] = { 0x8b, 0x43, 0x04, 0x89, 0x04, 0x24, 0xe8 };
	g32 set = macho_local_sym(img, "_Cvar_DirectSet");
	if (!set || memcmp(G2H(set + 0x213), compared, sizeof compared) || memcmp(G2H(set + COPY), copy, sizeof copy) ||
	    memcmp(G2H(set + NUMBER), number, sizeof number)) return 0;
	uint8_t code[] = {
		0x83, 0xbd, 0xe0, 0xfb, 0xff, 0xff, 0x00,	// cmpl $0, -0x420(%ebp)
		0x0f, 0x84, 0, 0, 0, 0,				// je number
		0x8b, 0x43, 0x04, 0x89, 0x04, 0x24,		// what the jump here replaced
		0xe9, 0, 0, 0, 0,				// jmp back
	};
	g32 at = low_pages(sizeof code, PROT_READ | PROT_WRITE | PROT_EXEC);
	uint32_t rel = set + NUMBER - (at + 13);
	memcpy(code + 9, &rel, 4);
	rel = set + COPY + 6 - (at + (g32)sizeof code);
	memcpy(code + sizeof code - 4, &rel, 4);
	memcpy(G2H(at), code, sizeof code);
	uint8_t *p = G2H(set + COPY);
	rel = at - (set + COPY + 5);
	p[0] = 0xe9, memcpy(p + 1, &rel, 4), p[5] = 0x90;
	return 1;
}

const struct guest_patch patch_goldsrc_cvar = {
	.library = "hw.dylib",
	.sha256 = "df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a", .tested_games = CS16 | HALF_LIFE,
	.game = "GoldSrc",
	.what = "keeps the text of a variable that is set to what it is",
	.apply = apply,
};
