// Run the hot x87 code of GoldSrc's renderer as SSE2.
//
// Rosetta 2 emulates x87 in software. About 40% of the main thread's time in
// heavy frames goes to x87 instructions spread over dozens of functions, too
// many to rewrite by hand, so src/x87sse.c translates them as they are.
//
// This is NOT bit-exact. The game runs x87 at 64-bit precision; the copies
// compute with doubles, so a stored float now and then differs in its last
// bit, and a compare or integer conversion near a tie can go the other way.
// tools/test-x87-render.c measures how far they drift.
// Therefore only client-side drawing is on the lists below. Player movement,
// prediction, user commands, delta coding, interpolation, traces, hull checks
// and the server stay with the original code.
//
// Helpers that both sides use (VectorMA, QuaternionSlerp...) are not hooked: their translated
// copies are reached only from the drawing functions that call them.
//
// MAC32_X87SSE=1 enables the patch. MAC32_X87SSE_ONLY=a,b,... limits it to the
// named functions, to find one that misbehaves.
#include "../src/patches.h"
#include "../src/x87sse.h"
#include <string.h>

enum {
	PRIVATE = 1,		// for translated callers only: leave the original in place
	FROM_FILE = 2,		// other patches put faster blocks inside; translate the code as shipped
};
struct function { const char *name; uint32_t at, size; int flags; };

// Callees come before their callers, so that the calls link directly.
static const struct function engine[] = {
	{ "_VectorMA", 0x254a0, 0x30, PRIVATE },
	{ "_VectorScale", 0x25650, 0x30, PRIVATE },
	{ "_VectorNormalize", 0x255d0, 0x60, PRIVATE },
	{ "_Length", 0x255b0, 0x20, PRIVATE },
	{ "_VectorCompare", 0x25460, 0x40, PRIVATE },
	{ "_SignbitsForPlane", 0xc75a0, 0x30, PRIVATE },
	{ "_BoxOnPlaneSide", 0x243b0, 0x1b0, PRIVATE },
	{ "_AngleVectors", 0x24bd0, 0x1d0, PRIVATE },
	{ "_R_CullBox", 0xc5640, 0x60, PRIVATE },
	{ "_SurfaceAtPoint", 0x2cd90, 0x250, PRIVATE },
	{ "_RecursiveLightPoint", 0xdcb80, 0x390, PRIVATE | FROM_FILE },
	{ "_R_LightVec", 0xdcf10, 0xd0, PRIVATE },
	{ "_R_StudioSetupLighting", 0x3a5f0, 0x180, 0 },
	{ "_R_StudioEntityLight", 0x3c740, 0x280, 0 },
	{ "_R_StudioDynamicLight", 0x3bc80, 0xac0, 0 },
	{ "_R_StudioCheckBBox", 0x36090, 0x360, 0 },
	{ "_R_AddDynamicLights", 0xd55b0, 0x2e0, 0 },
	{ "_R_BuildLightMap", 0xd5890, 0x5a0, 0 },
	{ "_R_TextureAnimation", 0xd5e30, 0x230, 0 },
	{ "_DT_SetRenderState", 0xd1c20, 0x270, 0 },
	{ "_DT_SetTextureCoordinates", 0xd1e90, 0x40, 0 },
	{ "_DrawGLSolidPoly", 0xd6d40, 0x1b0, 0 },
	{ "_DrawGLPolyScroll", 0xd7440, 0x120, 0 },
	{ "_Intersect", 0xdb9a0, 0xd0, 0 },
	{ "_SHClip", 0xdba70, 0x170, 0 },
	{ "_R_DecalVertsClip", 0xdbcc0, 0x250, 0 },
	{ "_R_DrawDecals", 0xd7060, 0x3e0, 0 },
	{ "_R_DrawSequentialPoly", 0xd6100, 0xc40, 0 },
	{ "_DrawSkyPolygon", 0xd45b0, 0x1e0, 0 },
	{ "_ClipSkyPolygon", 0xd4790, 0x340, 0 },
	{ "_MakeSkyVec", 0xd4f20, 0x1b0, 0 },
	{ "_R_DrawSkyBox", 0xd4bf0, 0x270, 0 },
	{ "_R_DrawSkyChain", 0xd4ad0, 0x120, 0 },
	{ "_R_MarkLights", 0xdc890, 0x240, 0 },
	{ "_R_RecursiveWorldNode", 0xd8ce0, 0x290, 0 },
	{ "_R_RotateForEntity", 0xc56a0, 0x260, 0 },
	{ "_R_DrawBrushModel", 0xd8720, 0x5c0, 0 },
	{ "_R_GetSpriteAxes", 0xa1d30, 0x310, 0 },
	{ "_R_SpriteColor", 0xa2040, 0x160, 0 },
	{ "_R_DrawSpriteModel", 0xc5900, 0x650, 0 },
	{ "_AddTEntity", 0xff3a0, 0x150, 0 },
	{ "_R_DrawParticles", 0xdfc90, 0x1490, FROM_FILE },
	{ "_tri_GL_Brightness", 0xfed50, 0x60, 0 },
	{ "_Draw_Frame", 0xa9040, 0x370, 0 },
	{ "__Z19ScissorRect_TCoordsiiiiffffP6RECT_sP10TCoordRect", 0xbedd0, 0x380, 0 },
	{ "__ZN13EngineSurface13drawPrintCharEiiiiffff", 0xbf7b0, 0x190, 0 },
	{ "__ZN13EngineSurface16drawPrintCharAddEiiiiffff", 0xbf940, 0x210, 0 },
	{ "__ZN13BaseUISurface18DrawUnicodeCharAddEw", 0x10d550, 0x160, 0 },
};
static const struct function client[] = {
	{ "__ZN11cl_entity_sC2ERKS_", 0x42790, 0x980, 0 },
	{ "__Z15QuaternionSlerpPfS_fS_", 0x7e00, 0x290, PRIVATE },
	{ "__ZN20CStudioModelRenderer16StudioSlerpBonesEPA4_fPA3_fS1_S3_f", 0x5dfd0, 0x130, 0 },
};

// Is name in the comma-separated list (with or without its leading underscore)?
static int listed(const char *list, const char *name)
{
	size_t n = strlen(name);
	for (const char *p = list; p && *p; p = strchr(p, ','), p = p ? p + 1 : NULL) {
		size_t len = strcspn(p, ",");
		if ((len == n && !strncmp(p, name, n)) || (len == n - 1 && !strncmp(p, name + 1, len))) return 1;
	}
	return 0;
}

static int translate(struct image *img, const struct function *f, g32 fn, struct x87sse_result *r)
{
	if (!(f->flags & FROM_FILE)) return x87sse_translate_extended(fn, f->size, r);
	// __TEXT starts the file, and its code has no relocations
	size_t length;
	const uint8_t *file = macho_file_bytes(img, &length);
	if (f->at + (size_t)f->size > length) return 0;
	uint8_t *patched = malloc(f->size);
	if (!patched) return 0;
	memcpy(patched, G2H(fn), f->size);
	int ok = 0;
	if (memcmp(patched, file + f->at, 5)) r->fail = "hooked by another patch";
	else {
		memcpy(G2H(fn), file + f->at, f->size);
		ok = x87sse_translate_extended(fn, f->size, r);
		memcpy(G2H(fn), patched, f->size);
	}
	free(patched);
	return ok;
}

static int apply(struct image *img, const struct function *list, size_t count)
{
	const char *enabled = getenv("MAC32_X87SSE"), *only = getenv("MAC32_X87SSE_ONLY");
	if (!enabled || strcmp(enabled, "1")) return 0;
	unsigned hooked = 0, helpers = 0, refused = 0, x87 = 0, bytes = 0;
	for (size_t i = 0; i < count; i++) {
		const struct function *f = &list[i];
		if (only && !listed(only, f->name)) continue;
		struct x87sse_result r = { 0 };
		g32 fn = macho_local_sym(img, f->name);
		if (!fn) r.fail = "symbol not found";
		if (!fn || !translate(img, f, fn, &r)) {
			fprintf(stderr, "[x87sse] %s left alone: %s at +%#x\n", f->name,
			        r.fail ? r.fail : "cannot read the original", r.fail_at ? r.fail_at - fn : 0);
			refused++;
			continue;
		}
		x87 += r.x87;
		bytes += r.bytes;
		if (f->flags & PRIVATE) helpers++;
		else hooked += (unsigned)x87sse_install(fn, r.entry);
	}
	fprintf(stderr, "[x87sse] %u functions and %u helpers translated (%u x87 instructions, %u bytes), %u refused; "
	        "results are not bit-equal to x87\n", hooked, helpers, x87, bytes, refused);
	return hooked != 0;
}

static int apply_engine(struct image *img) { return apply(img, engine, sizeof engine / sizeof engine[0]); }
static int apply_client(struct image *img) { return apply(img, client, sizeof client / sizeof client[0]); }

const struct guest_patch patch_goldsrc_x87_engine = {
	.library = "hw.dylib",
	.sha256 = "df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a",
	.game = "GoldSrc",
	.what = "x87 drawing code as SSE2 (MAC32_X87SSE)",
	.apply = apply_engine,
};
const struct guest_patch patch_goldsrc_x87_client = {
	.library = "client.dylib",
	.sha256 = "f52ffe4e1058f08f3cc21e73a16ed3b9f3afb1fada4df05c260adb6e4242836b",
	.game = "Counter-Strike 1.6",
	.what = "x87 drawing code as SSE2 (MAC32_X87SSE)",
	.apply = apply_client,
};
