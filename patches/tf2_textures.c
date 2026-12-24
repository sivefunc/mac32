// Team Fortress 2, January 2024: when a texture is loaded during play, libtogl.dylib clears
// memory for the whole of it, just before the game overwrites most of that.
#include "../src/patches.h"
#include <string.h>

static int apply(struct image *img)
{
	const g32 lock = macho_local_sym(img, "__ZN7CGLMTex4LockEP16GLMTexLockParamsPPcPiS4_"), code = fastlibc_code_for("_clear_texture", NULL);
	if (!lock || !code) return 0;
	const g32 at = lock + 0xfd;		// mov %esi, (%esp); call ___bzero; mov %esi, 0x3c(%edi)
	uint8_t *p = G2H(at);
	if (p[-3] != 0x89 || p[0] != 0xe8 || p[5] != 0x89 || p[6] != 0x77 || p[7] != 0x3c) return 0;
	const g32 rel = code - (at + 5);
	memcpy(p + 1, &rel, 4);
	return 1;
}

const struct guest_patch patch_tf2_textures = {
	.library = "libtogl.dylib",
	.sha256 = "b64960f301f9b550affeb6d882cadd5a2bf63faf100f5ac46bf0ef8238b5689f",
	.game = "Team Fortress 2",
	.what = "textures loaded during play are not cleared before they are written",
	.apply = apply,
};
