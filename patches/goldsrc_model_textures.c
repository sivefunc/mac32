// Loads the textures of models with a level, not when a model is first drawn.
//
// Many models keep their textures in a file of their own, agruntt.mdl for agrunt.mdl. The
// engine loads the model with the level but its textures in R_LoadTextures, when it draws
// the model for the first time: a frame of 10 to 25 ms whenever a new kind of monster or
// weapon comes into view. This loads both together. R_LoadTextures then finds the file
// loaded, or loads it as before where this has left it out.
#include "../src/patches.h"
#include <string.h>

enum {
	CALL = 0x26e,					// CL_PrecacheResources: calll _Mod_ForName
	NAME = 64, KIND = 0x44, TEXTURES = 0xac, DATA = 0x184,	// model_t; its kind 3 has a skeleton
	TEXTURE_INDEX = 0xb8,				// studiohdr_t: 0 if they are in the other file
	// The engine quits when one of its tables is full: 1024 models, 4800 textures
	MODELS = 800, ALL_TEXTURES = 3500,
};
static g32 load_model, check, models, all_textures;

// model_t *Mod_ForName(name, whether to quit without the file, whether to note its checksum)
static void model_for(uint32_t *a, struct hres *r)
{
	const g32 model = (g32)gcall(load_model, 3, a[0], a[1], a[2]);
	r->rax = model;
	if (!model || *(uint32_t *)G2H(model + KIND) != 3) return;
	const g32 header = (g32)gcall(check, 1, model + DATA);
	if (!header) return;
	if (memcmp(G2H(header), "IDST", 4) == 0) goldsrc_hulls_ready(model, header);
	if (*(uint32_t *)G2H(header + TEXTURE_INDEX) || *(int *)G2H(models) >= MODELS || *(int *)G2H(all_textures) >= ALL_TEXTURES) return;
	const char *name = G2H(model);
	const size_t length = strnlen(name, NAME);
	if (length < 5 || length + 2 > NAME) return;
	const g32 other = gcalloc(1, NAME);
	memcpy(G2H(other), name, length - 4);
	strcpy((char *)G2H(other) + length - 4, "T.mdl");
	gcall(load_model, 3, other, 0, 0);
	gfree(other);
}

static int apply(struct image *img)
{
	static struct hfn native = R("mac32_goldsrc_model_for", model_for);
	const g32 fn = macho_local_sym(img, "_CL_PrecacheResources");
	load_model = macho_local_sym(img, "_Mod_ForName"), check = macho_local_sym(img, "_Cache_Check");
	models = macho_local_sym(img, "_mod_numknown"), all_textures = macho_local_sym(img, "_numgltextures");
	if (!fn || !load_model || !check || !models || !all_textures) return 0;
	uint8_t *call = G2H(fn + CALL);
	uint32_t by = load_model - (fn + CALL + 5);
	if (call[0] != 0xe8 || memcmp(call + 1, &by, 4)) return 0;
	by = hfn_stub(&native) - (fn + CALL + 5);
	memcpy(call + 1, &by, 4);
	return 1;
}

const struct guest_patch patch_goldsrc_model_textures = {
	.library = "hw.dylib",
	.sha256 = "df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a", .tested_games = CS16 | HALF_LIFE,
	.game = "GoldSrc",
	.what = "textures of models are loaded with the level",
	.apply = apply,
};
