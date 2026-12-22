// Runs x87 code that movement, prediction and the server depend on as SSE2,
// exact to the bit. src/x87exact.h makes the copies: they compute in double,
// prove for each value that leaves a register that x87 would have given the same,
// and let x87 work it out where that cannot be proved.
//
// This comes last, when the other patches are in, and copies each function from
// the shipped bytes. Of what other patches changed inside, a copy
//   - keeps the calls into host code named in the table (kept),
//   - takes back the runs goldsrc_copies.c converted: the copy stores floats with
//     SSE anyway, and those runs would lead back into the original,
//   - refuses anything else, and the function stays as it is.
// Functions whose first instruction already leads to faster code stay as they are,
// but for two that the copies make faster yet (over).
// Calls in the copies go through the patched entries, so those are still used.
// tools/test-goldsrc-x87-exact.c runs all of it against the shipped libraries.
//
// MAC32_NO_EXACT=1 or MAC32_NO_X87_EXACT=1 turns this off. MAC32_X87_EXACT_ONLY=a,b,...
// limits it to the named functions, to find one that misbehaves.
#include "../src/patches.h"
#include "../src/x87sse.h"
#include <string.h>
#include <sys/mman.h>

struct function { const char *name; uint32_t at, size; struct { uint16_t from, to; } kept[2]; int over; };	// over: also where goldsrc_move_math.c put a jump at the start

#define F(n, a, ...) { .name = n, .at = a, .size = __VA_ARGS__ }

// Callees come before their callers, so that the calls link directly. Not here because
// a copy is no faster: _PM_SplineFraction, _PM_SimpleSpline, and in client.dylib, where
// goldsrc_copies.c has done them, _PM_PlayStepSound and _PM_GetRandomStuckOffsets.
static const struct function engine[] = {
	F("__PM_TestPlayerPosition", 0x2a670, 0x5f0),
	F("__PM_PlayerTrace", 0x2ad10, 0xa80, .kept = { { 0xa30, 0xa35 } }),	// the loop in goldsrc_exact.c
	F("_CL_RunUsercmd", 0x892f0, 0x970),
	F("_CL_PredictMove", 0x89f30, 0xa10),
	F("_CL_DecayLights", 0x97770, 0x170),
	F("_Mod_PointInLeaf", 0xaca10, 0xa0),
	F("_SV_AddToFatPVS", 0x52140, 0xe0),
	F("_SV_AddToFatPAS", 0x52290, 0xf0),
	F("_SV_Physics_Pusher", 0x60160, 0x280),
	F("_SV_Physics", 0x61da0, 0x3a0),
	F("_SV_SetupMove", 0x66250, 0x7a0),
	F("_SV_QueryMovevarsChanged", 0x49b60, 0x520),
	F("_DELTA_MarkSendFields", 0xdff0, 0x2f0),
	F("_DELTA_ParseDelta", 0xea30, 0xae0),
	F("_SPR_Set", 0x85b50, 0xd0),
	F("_Draw_FillRGBABlend", 0xa99d0, 0x200),
	F("_SND_Spatialize", 0xeae70, 0x260),
	F("_Length", 0x255b0, 0x20),
	F("_VectorNormalize", 0x255d0, 0x60),
	F("_InterpolateAngles", 0x25210, 0x1f0),
	F("_CL_PureOrigin", 0x8ad20, 0x250),		// where the others are between two updates
	F("_CL_ComputePlayerOrigin", 0x8af70, 0xb0),
	F("_CL_LinkPlayers", 0x841b0, 0x510),
	F("_CL_InterpolateModel", 0x81d00, 0x390),	// everything that is not a player
	F("_CL_ParametricMove", 0x815c0, 0x180),
	F("_CL_UpdatePositions", 0x8abd0, 0x80),
	F("_R_UpdateLatchedVars", 0x3eae0, 0xe0),
	F("_CL_ProcessEntityUpdate", 0x81740, 0x1e0),
	F("_CL_AddModelEffects", 0x83680, 0x1d0),
	F("_CL_AddVisibleEntity", 0xa1540, 0x100),
	F("_CL_LinkPacketEntities", 0x83940, 0x870),
	F("_CL_SetSolidEntities", 0x849a0, 0x3d0),
};
static const struct function client[] = {
	F("__Z6LengthPKf", 0x62d90, 0x20),
	F("__Z15VectorTransformPKfPA4_fPf", 0x7b60, 0x60),
	F("__Z20HUD_WeaponsPostThinkP13local_state_sS0_P9usercmd_sdj", 0x6540, 0xc80, .kept = { { 0x5e, 0x6f }, { 0x9a6, 0x9c4 } }),	// the loops in goldsrc_weapons.c
	F("_Length", 0x88b40, 0x20),
	F("_VectorScale", 0x88dc0, 0x30),
	F("_VectorMA", 0x88c00, 0x30),
	F("_VectorNormalize", 0x88d40, 0x60, .over = 1),		// the copies call these two without going through st0, which is faster still
	F("_PM_CatagorizeTextureType", 0x89c90, 0x190),
	F("_PM_UpdateStepSound", 0x89e20, 0x2c0),
	F("_PM_AddToTouched", 0x8a0e0, 0xc0),
	F("_PM_CheckVelocity", 0x8a1a0, 0x170, .over = 1),
	F("_PM_ClipVelocity", 0x8a310, 0xc0),
	F("_PM_AddCorrectGravity", 0x8a3d0, 0x80),
	F("_PM_FixupGravityVelocity", 0x8a450, 0x60),
	F("_PM_FlyMove", 0x8a4b0, 0x9f0),
	F("_PM_Accelerate", 0x8aea0, 0xf0),
	F("_PM_WalkMove", 0x8af90, 0x670),
	F("_PM_Friction", 0x8b600, 0x1d0),
	F("_PM_AirAccelerate", 0x8b7d0, 0xf0),
	F("_PM_WaterMove", 0x8b8c0, 0x340),
	F("_PM_AirMove", 0x8bc00, 0x1f0),
	F("_PM_CheckWater", 0x8be10, 0x1e0),
	F("_PM_CatagorizePosition", 0x8bff0, 0x350),
	F("_PM_CheckStuck", 0x8c3d0, 0x3e0),
	F("_PM_SpectatorMove", 0x8c7b0, 0x3c0),
	F("_PM_FixPlayerCrouchStuck", 0x8cbd0, 0xc0),
	F("_PM_Duck", 0x8cc90, 0x430),
	F("_PM_LadderMove", 0x8d0c0, 0x3e0),
	F("_PM_Ladder", 0x8d4a0, 0x100),
	F("_PM_WaterJump", 0x8d5a0, 0xc0),
	F("_PM_AddGravity", 0x8d660, 0x60),
	F("_PM_PushEntity", 0x8d6c0, 0x3a0),
	F("_PM_Physics_Toss", 0x8da60, 0x440),
	F("_PM_NoClip", 0x8dea0, 0xf0),
	F("_PM_PreventMegaBunnyJumping", 0x8df90, 0x70),
	F("_PM_Jump", 0x8e000, 0x3c0),
	F("_PM_CheckWaterJump", 0x8e3c0, 0x2b0),
	F("_PM_CheckFalling", 0x8e670, 0x1d0),
	F("_PM_CalcRoll", 0x8e920, 0xb0),
	F("_PM_DropPunchAngle", 0x8e9d0, 0x60),
	F("_PM_CheckParamters", 0x8ea30, 0x2c0),
	F("_PM_ReduceTimers", 0x8ecf0, 0x130),
	F("_PM_PlayerMove", 0x8ee30, 0x7d0),
};
static const struct function server[] = {
	F("_Length", 0xb3ef0, 0x20),
	F("_VectorScale", 0xb4170, 0x30),
	F("_VectorMA", 0xb3fb0, 0x30),
	F("_VectorNormalize", 0xb40f0, 0x60),
	F("_AngleVectors", 0xb3630, 0x180),
	F("_PM_PlayStepSound", 0xad180, 0x590),
	F("_PM_CatagorizeTextureType", 0xad7a0, 0x190),
	F("_PM_UpdateStepSound", 0xad930, 0x2c0),
	F("_PM_AddToTouched", 0xadbf0, 0xc0),
	F("_PM_CheckVelocity", 0xadcb0, 0x170),
	F("_PM_ClipVelocity", 0xade20, 0xc0),
	F("_PM_AddCorrectGravity", 0xadee0, 0x80),
	F("_PM_FixupGravityVelocity", 0xadf60, 0x60),
	F("_PM_FlyMove", 0xadfc0, 0x9f0),
	F("_PM_Accelerate", 0xae9b0, 0xf0),
	F("_PM_WalkMove", 0xaeaa0, 0x670),
	F("_PM_Friction", 0xaf110, 0x1d0),
	F("_PM_AirAccelerate", 0xaf2e0, 0xf0),
	F("_PM_WaterMove", 0xaf3d0, 0x340),
	F("_PM_AirMove", 0xaf710, 0x1f0),
	F("_PM_CheckWater", 0xaf920, 0x1e0),
	F("_PM_CatagorizePosition", 0xafb00, 0x350),
	F("_PM_GetRandomStuckOffsets", 0xafe50, 0x70),
	F("_PM_CheckStuck", 0xafee0, 0x3e0),
	F("_PM_SpectatorMove", 0xb02c0, 0x330),
	F("_PM_FixPlayerCrouchStuck", 0xb0650, 0xc0),
	F("_PM_Duck", 0xb0710, 0x430),
	F("_PM_LadderMove", 0xb0b40, 0x3e0),
	F("_PM_Ladder", 0xb0f20, 0x100),
	F("_PM_WaterJump", 0xb1020, 0xc0),
	F("_PM_AddGravity", 0xb10e0, 0x60),
	F("_PM_PushEntity", 0xb1140, 0x3a0),
	F("_PM_Physics_Toss", 0xb14e0, 0x440),
	F("_PM_NoClip", 0xb1920, 0xf0),
	F("_PM_PreventMegaBunnyJumping", 0xb1a10, 0x70),
	F("_PM_Jump", 0xb1a80, 0x3c0),
	F("_PM_CheckWaterJump", 0xb1e40, 0x2b0),
	F("_PM_CheckFalling", 0xb20f0, 0x1d0),
	F("_PM_CalcRoll", 0xb23a0, 0xb0),
	F("_PM_DropPunchAngle", 0xb2450, 0x60),
	F("_PM_CheckParamters", 0xb24b0, 0x2c0),
	F("_PM_ReduceTimers", 0xb2770, 0x130),
	F("_PM_PlayerMove", 0xb28d0, 0x7d0),
	F("__Z13AddToFullPackP14entity_state_siP7edict_sS2_iiPh", 0x1cf20, 0x6c0),
	F("__ZL21SetObjectCollisionBoxP9entvars_s", 0xf270, 0x1a0),
};

#undef F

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

static g32 target(const uint8_t *jump)		// of a jmp or call rel32
{
	uint32_t rel;
	memcpy(&rel, jump + 1, 4);
	return H2G(jump) + 5 + rel;
}

// Puts what the copy is to be made from in place of the function's own bytes. NULL, or why not
static const char *source(const struct function *f, g32 fn, const uint8_t *file, uint8_t *bytes, uint32_t *at)
{
	const uint8_t *now = G2H(fn);
	memcpy(bytes, file + f->at, f->size);
	for (int k = 0; k < 2; k++) memcpy(bytes + f->kept[k].from, now + f->kept[k].from, f->kept[k].to - f->kept[k].from);
	for (uint32_t o = *at = 0; o < f->size; *at = o) {
		if (now[o] == bytes[o]) { o++; continue; }
		if (now[o] != 0xe9) return "changed by another patch";
		if (!o && !f->over) return "leads to faster code already";
		g32 to = target(now + o);
		if (to - fn < f->size) return "changed by another patch";
		for (o += 5; o < f->size && now[o] == 0xcc; o++) ;		// goldsrc_copies.c fills up like this
	}
	return NULL;
}

// The loop over things to hit calls host code and jumps back into _PM_PlayerTrace.
// A copy needs its own way there and back: a second one of the stub in goldsrc_exact.c.
enum { THINGS = 0xa30, THINGS_NEXT = 0xa38, THINGS_DONE = 0xa45, THINGS_FIRST = 0xc0 };
static const uint8_t loop[] = {
	0x68, 0, 0, 0, 0, 0x53, 0x55, 0xe8, 0, 0, 0, 0,				// pushl globals; pushl %ebx; pushl %ebp; call
	0x83, 0xc4, 0x0c, 0x89, 0xc3, 0x3b, 0x45, 0x18, 0x7c, 0x05, 0xe9, 0, 0, 0, 0,	// ...; jmp done
	0x8b, 0x55, 0x1c, 0x8b, 0x4d, 0x24, 0x85, 0xdb, 0x75, 0x05, 0xe9, 0, 0, 0, 0,	// ...; jmp first
	0xe9, 0, 0, 0, 0,								// jmp next
};
enum { LOOP_CALL = 7, LOOP_JUMPS = 20, LOOP_DONE = 22, LOOP_FIRST = 37, LOOP_NEXT = 42 };
static void lead(uint8_t *jump, g32 to)
{
	uint32_t rel = to - (H2G(jump) + 5);
	memcpy(jump + 1, &rel, 4);
}
static uint8_t *copy_loop(const uint8_t *from, g32 fn)
{
	// the same up to the jumps, whose length is the assembler's choice, and then jumps to the same places
	static const uint8_t numbers[] = { 1, LOOP_CALL + 1 };
	uint8_t plain[LOOP_JUMPS];
	memcpy(plain, from, sizeof plain);
	for (size_t i = 0; i < sizeof numbers; i++) memset(plain + numbers[i], 0, 4);
	if (memcmp(plain, loop, sizeof plain)) return NULL;
	const uint32_t ways[] = { THINGS_DONE, THINGS_FIRST, THINGS_NEXT };
	size_t found = 0;
	for (const uint8_t *p = from + LOOP_JUMPS; found < 3; p++) {
		if (p == from + 64) return NULL;
		if (*p == 0xe9 && target(p) == fn + ways[found]) found++;
	}
	uint8_t *to = G2H(low_pages(4096, PROT_READ | PROT_WRITE | PROT_EXEC));
	if (!to) return NULL;
	memcpy(to, loop, sizeof loop);
	memcpy(to + 1, from + 1, 4);
	lead(to + LOOP_CALL, target(from + LOOP_CALL));
	return to;
}

static int translate(const struct function *f, g32 fn, const uint8_t *file, struct x87sse_result *r)
{
	uint8_t *patched = malloc(f->size), *bytes = malloc(f->size), *things = NULL;
	uint32_t at = 0, entries[] = { THINGS_FIRST, THINGS_NEXT, THINGS_DONE };
	g32 places[3];
	int ok = 0;
	if (!patched || !bytes) { r->fail = "out of memory"; goto out; }
	memcpy(patched, G2H(fn), f->size);
	if ((r->fail = source(f, fn, file, bytes, &at))) { r->fail_at = fn + at; goto out; }
	if (f->kept[0].from == THINGS && bytes[THINGS] == 0xe9 && !(things = copy_loop(G2H(target(G2H(fn + THINGS))), fn))) {
		r->fail = "its loop is not the one known", r->fail_at = fn + THINGS;
		goto out;
	}
	memcpy(G2H(fn), bytes, f->size);
	if (things) lead(G2H(fn + THINGS), H2G(things));
	ok = x87sse_translate_exact(fn, f->size, entries, things ? 3 : 0, places, r);
	memcpy(G2H(fn), patched, f->size);
	if (ok && things) lead(things + LOOP_FIRST, places[0]), lead(things + LOOP_NEXT, places[1]), lead(things + LOOP_DONE, places[2]);
out:
	free(patched); free(bytes);
	return ok;
}

static int make_copies(struct image *img, const char *library, const struct function *list, size_t count)
{
	if (getenv("MAC32_NO_EXACT") || getenv("MAC32_NO_X87_EXACT")) return PATCH_OFF;
	const char *only = getenv("MAC32_X87_EXACT_ONLY");
	size_t length;
	const uint8_t *file = macho_file_bytes(img, &length);		// __TEXT starts the file, and its code has no relocations
	unsigned done = 0, refused = 0, x87 = 0, checks = 0, bytes = 0;
	for (size_t i = 0; i < count; i++) {
		const struct function *f = &list[i];
		if (only && !listed(only, f->name)) continue;
		struct x87sse_result r = { 0 };
		g32 fn = macho_local_sym(img, f->name);
		if (!fn) r.fail = "symbol not found";
		else if (!file || f->at + (size_t)f->size > length) r.fail = "cannot read the original";
		else if (translate(f, fn, file, &r) && x87sse_install(fn, r.entry)) {
			done++, x87 += r.x87, checks += r.checks, bytes += r.bytes;
			continue;
		}
		fprintf(stderr, "[x87exact] %s left alone: %s at +%#x\n", f->name, r.fail ? r.fail : "not installed", r.fail_at ? r.fail_at - fn : 0);
		refused++;
	}
	fprintf(stderr, "[x87exact] %s: %u functions copied (%u x87 instructions, %u bytes, %u checks), %u refused\n", library, done, x87, bytes, checks, refused);
	return done != 0;
}

static int apply_engine(struct image *img) { return make_copies(img, "hw.dylib", engine, sizeof engine / sizeof *engine); }
static int apply_client(struct image *img) { return make_copies(img, "client.dylib", client, sizeof client / sizeof *client); }
static int apply_server(struct image *img) { return make_copies(img, "cs.dylib", server, sizeof server / sizeof *server); }

const struct guest_patch patch_goldsrc_x87_exact_engine = {
	.library = "hw.dylib",
	.sha256 = "df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a",
	.game = "GoldSrc",
	.what = "exact SSE2 copies of x87 code for traces, prediction and the server",
	.apply = apply_engine,
};
const struct guest_patch patch_goldsrc_x87_exact_client = {
	.library = "client.dylib",
	.sha256 = "f52ffe4e1058f08f3cc21e73a16ed3b9f3afb1fada4df05c260adb6e4242836b",
	.game = "Counter-Strike 1.6",
	.what = "exact SSE2 copies of x87 code for movement and weapons",
	.apply = apply_client,
};
const struct guest_patch patch_goldsrc_x87_exact_server = {
	.library = "cs.dylib",
	.sha256 = "f0003f7ff3964c3862f2a22c908f0f19163ec55693d24de3538f93a64c776c2d",
	.game = "Counter-Strike 1.6",
	.what = "exact SSE2 copies of x87 code for the server's movement",
	.apply = apply_server,
};
