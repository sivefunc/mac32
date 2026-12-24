// Run the hot x87 code of GoldSrc's renderer as SSE2.
//
// Rosetta 2 emulates x87 in software. About 40% of the main thread's time in
// heavy frames goes to x87 instructions spread over dozens of functions, too
// many to rewrite by hand, so src/x87sse.c translates them as they are.
//
// This is NOT bit-exact. The game runs x87 at 64-bit precision; the copies
// compute with doubles, so a stored float now and then differs in its last
// bit, and a compare or integer conversion near a tie can go the other way.
// tools/test-x87-render.c measures how far they drift, and tools/test-x87-any.c
// checks at 53 bits, where not one bit may differ, that each does what it should.
// Therefore the lists below hold client-side drawing only. Player movement,
// prediction, user commands, delta coding, interpolation, traces, hull checks
// and the server stay with the original code.
//
// The exception is a function that does no arithmetic. Loading a float, comparing
// it and storing it gives the same bits either way, so a few busy ones outside
// drawing are listed too, marked EXACT. The test demands that not one bit differs.
//
// Two things here trace. A lamp's glow asks every frame whether it is in sight;
// GlowBlend calls the translated copy. Smoke puffs ask whether they hit a wall. particleman.dylib, which moves and draws them and nothing else,
// has its own copy of the engine's function table, so only the entries in that
// copy lead to the translated trace. Everyone else's lead to the original.
//
// Helpers that both sides use (VectorMA, QuaternionSlerp...) are not hooked: their translated
// copies are reached only from the drawing functions that call them.
#include "../src/patches.h"
#include "../src/x87sse.h"
#include <string.h>
#include <sys/mman.h>

enum {
	PRIVATE = 1,		// for translated callers only: leave the original in place
	EXACT = 0,		// a note, not a switch: only copies and compares floats, so not one bit can differ
	FROM_FILE = 2,		// other patches put faster blocks inside; translate the code as shipped
};
struct function { const char *name; uint32_t at, size; int flags; };

// Callees come before their callers, so that the calls link directly.
static const struct function engine[] = {
	{ "_VectorMA", 0x254a0, 0x30, PRIVATE | FROM_FILE },
	{ "_VectorScale", 0x25650, 0x30, PRIVATE },
	{ "_VectorNormalize", 0x255d0, 0x60, PRIVATE },
	{ "_Length", 0x255b0, 0x20, PRIVATE },
	{ "_VectorCompare", 0x25460, 0x40, EXACT },
	{ "_SignbitsForPlane", 0xc75a0, 0x30, PRIVATE },
	{ "_BoxOnPlaneSide", 0x243b0, 0x1b0, PRIVATE },
	{ "_AngleVectors", 0x24bd0, 0x1d0, PRIVATE | FROM_FILE },
	{ "_R_CullBox", 0xc5640, 0x60, PRIVATE },
	{ "_SurfaceAtPoint", 0x2cd90, 0x250, PRIVATE },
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
	{ "_tri_GL_Color4f", 0xfead0, 0x160, 0 },
	{ "_CrossProduct", 0x25570, 0x40, PRIVATE },
	{ "_R_ConcatRotations", 0x258b0, 0xf0, PRIVATE },
	{ "_RotatePointAroundVector", 0xc5320, 0x320, PRIVATE },
	{ "_R_SetFrustum", 0xc75d0, 0x320, 0 },
	{ "_InvertMatrix", 0x24560, 0x670, PRIVATE },
	{ "_ScreenTransform", 0xe2ee0, 0x90, 0 },
	{ "_R_LightStrength", 0x392b0, 0x1a0, 0 },
	{ "_R_LightLambert", 0x39450, 0x390, 0 },
	{ "_R_StudioChrome", 0x397e0, 0x2c0, 0 },
	{ "_BuildGlowShellVerts", 0x36570, 0x230, 0 },
	{ "_R_SetupGL", 0xc7f00, 0x7b0, 0 },
	{ "_R_MarkLeaves", 0xd9290, 0x170, 0 },
	{ "_R_DecalMPoly", 0xdc0f0, 0x140, 0 },
	{ "_studioapi_GetViewInfo", 0x3fba0, 0x80, 0 },
	{ "_tri_GL_Color4ub", 0xfecb0, 0xa0, 0 },
	{ "__ZN13BaseUISurface15DrawUnicodeCharEw", 0x10d3c0, 0x190, 0 },
	{ "__ZN13BaseUISurface13DrawPrintCharEiiiiffff", 0x10df30, 0x60, 0 },
	{ "_R_StudioLighting", 0x38720, 0x160, 0 },
	{ "_R_GLStudioDrawPoints", 0x3d9f0, 0xc60, 0 },
	{ "_studioapi_SetupRenderer", 0x3f710, 0xd0, 0 },
	{ "_studioapi_RestoreRenderer", 0x3f7e0, 0xa0, 0 },
	{ "_studioapi_SetChromeOrigin", 0x3f880, 0x30, 0 },
	{ "_studioapi_GL_StudioDrawShadow", 0x3fec0, 0x1b0, 0 },
	{ "_Draw_SetTextColor", 0xa7c70, 0xc0, 0 },
	{ "_NET_DrawString", 0x72a60, 0x90, 0 },
	{ "_NET_DrawTextFields", 0x731e0, 0x4e0, 0 },
	{ "_Draw_FillRGBA", 0xa97d0, 0x200, 0 },
	{ "_SCR_NetGraph", 0x73b30, 0x1060, 0 },
	{ "_SCR_DrawFPS", 0x74b90, 0xd0, 0 },
	{ "_CL_FxBlend", 0xa16b0, 0x4c0, 0 },
	{ "_FilterLightParams", 0xc2430, 0x190, 0 },
	{ "_V_FadeAlpha", 0xc38d0, 0x160, 0 },
	{ "_R_DrawEntitiesOnList", 0xc68d0, 0x280, 0 },
	{ "_R_LightPoint", 0xdcfe0, 0x100, 0 },
	{ "_R_DrawViewModel", 0xc6b50, 0x460, 0 },
	{ "_R_Clear", 0xc86b0, 0x180, 0 },
	{ "_R_SetRenderMode", 0xd8520, 0x200, 0 },
	{ "_R_PushDlights", 0xdcad0, 0xb0, 0 },
	{ "_R_StreakSplash", 0xde520, 0x190, 0 },
	{ "_Con_DrawDebugAreas", 0xe8f20, 0xd0, 0 },
	{ "_R_RenderFog", 0xfe9d0, 0x90, 0 },
	{ "_R_DrawTEntitiesOnList", 0xff5e0, 0x3b0, 0 },
	{ "_Sbar_Draw", 0x100bc0, 0x1e0, 0 },
	// not drawing, but EXACT
	{ "_CL_AddStateToEntlist", 0x846c0, 0x2e0, EXACT },
	{ "_CL_SetSolidPlayers", 0x85150, 0x320, EXACT },
	{ "_CL_FindInterpolationUpdates", 0x8aac0, 0xe0, EXACT },
	{ "_CL_IsDevOverviewMode", 0x8b0f0, 0x50, EXACT },
	{ "_hudGetClientTime", 0xb12f0, 0x30, EXACT },
	// for particleman.dylib only, see give_particles_copies
	{ "_PM_HullPointContents", 0x2a0f0, 0xd0, PRIVATE | FROM_FILE },
	{ "_PM_RecursiveHullCheck", 0x2b790, 0x440, PRIVATE | FROM_FILE },
	{ "_AngleVectorsTranspose", 0x24da0, 0x160, PRIVATE },
	{ "__PM_PlayerTrace", 0x2ad10, 0xa80, PRIVATE | FROM_FILE },
	{ "_PM_PlayerTrace", 0x2ac60, 0x70, PRIVATE },
	{ "_EV_PlayerTrace", 0xffd00, 0x50, PRIVATE },
	{ "_GlowBlend", 0xff130, 0x1a0, 0 },
	{ "_NET_GetFrameData", 0x72eb0, 0x2a0, 0 },	// the net graph's numbers
	{ "_Draw_Frame", 0xa9040, 0x370, 0 },
	{ "__Z19ScissorRect_TCoordsiiiiffffP6RECT_sP10TCoordRect", 0xbedd0, 0x380, 0 },
	{ "__ZN13EngineSurface13drawPrintCharEiiiiffff", 0xbf7b0, 0x190, 0 },
	{ "__ZN13EngineSurface16drawPrintCharAddEiiiiffff", 0xbf940, 0x210, 0 },
	{ "__ZN13BaseUISurface18DrawUnicodeCharAddEw", 0x10d550, 0x160, 0 },
	// water, and what draws the world without two textures at once
	{ "_EmitWireFrameWaterPolys", 0xd30d0, 0x380, 0 },
	{ "_EmitWaterPolys", 0xd3450, 0x430, 0 },
	{ "_DrawGLWaterPoly", 0xd7780, 0x150, 0 },
	{ "_DrawGLWaterPolyLightmap", 0xd78d0, 0x150, 0 },
	{ "_R_BlendLightmaps", 0xd7ab0, 0x590, 0 },
	{ "_R_RenderDynamicLightmaps", 0xd6ef0, 0xc0, 0 },
	{ "_R_RenderBrushPoly", 0xd8040, 0x230, 0 },
	{ "_DrawTextureChains", 0xd8310, 0x210, 0 },
	{ "_R_DrawWorld", 0xd8f70, 0x320, 0 },
	{ "_R_AnimateLight", 0xdc420, 0xa0, 0 },
	{ "_R_RenderDlight", 0xdc510, 0x230, 0 },
	{ "_R_RenderDlights", 0xdc740, 0x150, 0 },
	{ "_R_PolyBlend", 0xc72c0, 0x2e0, 0 },
	{ "_R_SetupFrame", 0xc7cc0, 0x1d0, 0 },
	// beams and lightning
	{ "_Noise", 0xe2e00, 0x70, 0 },
	{ "_SineNoise", 0xe2e70, 0x70, 0 },
	{ "_R_DrawSegs", 0xe3020, 0x810, 0 },
	{ "_R_DrawTorus", 0xe3830, 0x4d0, 0 },
	{ "_R_DrawDisk", 0xe3d00, 0x210, 0 },
	{ "_R_DrawCylinder", 0xe3f10, 0x230, 0 },
	{ "_R_DrawBeamFollow", 0xe4140, 0x850, 0 },
	{ "_R_DrawRing", 0xe4990, 0x780, 0 },
	{ "_R_BeamCull", 0xe2550, 0x100, 0 },
	{ "_R_BeamDraw", 0xe1780, 0x7d0, 0 },
	{ "_R_BeamSetup", 0xe1340, 0x170, 0 },
	{ "_R_DrawBeamEntList", 0xe14e0, 0x2a0, 0 },
	{ "_R_BeamDrawList", 0xe1120, 0x130, 0 },
	// pictures on the HUD, tracers and trails
	{ "_CL_TempEntUpdate", 0xa1640, 0x70, 0 },
	{ "_Draw_Pic", 0xa7de0, 0x220, 0 },
	{ "_Draw_AlphaSubPic", 0xa8000, 0x2b0, 0 },
	{ "_Draw_AlphaPic", 0xa82b0, 0x270, 0 },
	{ "_Draw_AlphaAddPic", 0xa8520, 0x2b0, 0 },
	{ "_Draw_Pic2", 0xa87d0, 0x200, 0 },
	{ "_SCR_DrawCenterString", 0xc3c40, 0x1e0, 0 },
	{ "_SCR_CheckDrawCenterString", 0xc3e20, 0x70, 0 },
	{ "_Draw_FadeScreen", 0xa9c90, 0x120, 0 },
	{ "_R_TracerParticles", 0xddf70, 0x90, 0 },
	{ "_R_RocketTrail", 0xdf660, 0x1ac0, 0 },
};
static const struct function client[] = {
	{ "__ZN11cl_entity_sC2ERKS_", 0x42790, 0x980, 0 },
	{ "__Z15QuaternionSlerpPfS_fS_", 0x7e00, 0x290, PRIVATE },
	{ "__ZN20CStudioModelRenderer16StudioSlerpBonesEPA4_fPA3_fS1_S3_f", 0x5dfd0, 0x130, PRIVATE },	// the native one in goldsrc_client_math.c stays
	{ "__Z11VectorScalePKffPf", 0x62f10, 0x30, PRIVATE },
	{ "__ZN17CPartSmokeGrenade5ThinkEf", 0x61ed0, 0x230, 0 },
	{ "__Z15VectorTransformPKfPA4_fPf", 0x7b60, 0x60, PRIVATE },
	{ "_AngleVectors", 0x88280, 0x180, PRIVATE },
	{ "__ZN20CStudioModelRenderer17StudioCalcBoneAdjEfPfPKhS2_h", 0x5d950, 0x200, 0 },
	{ "__ZN20CStudioModelRenderer25StudioEstimateInterpolantEv", 0x5e550, 0x60, 0 },
	{ "__ZN20CStudioModelRenderer19StudioEstimateFrameEP16mstudioseqdesc_t", 0x5e970, 0x110, 0 },
	{ "__ZN20CStudioModelRenderer19StudioCalcRotationsEPA3_fPA4_fP16mstudioseqdesc_tP13mstudioanim_tf", 0x5e5b0, 0x260, 0 },
	{ "__ZN20CStudioModelRenderer20StudioSetUpTransformEi", 0x5e2c0, 0x290, 0 },
	{ "__ZN20CStudioModelRenderer16StudioSetupBonesEv", 0x5ea80, 0xa70, 0 },
	{ "__ZN24CGameStudioModelRenderer18StudioEstimateGaitEP14entity_state_s", 0x40690, 0x400, 0 },
	{ "__ZN24CGameStudioModelRenderer17CalculateYawBlendEP14entity_state_s", 0x40bc0, 0x1b0, 0 },
	{ "__ZN24CGameStudioModelRenderer17StudioProcessGaitEP14entity_state_s", 0x40d70, 0x110, 0 },
	{ "__ZN24CGameStudioModelRenderer16StudioSetupBonesEv", 0x3f430, 0x1260, 0 },
	{ "__ZN10CHudHealth9DrawRadarEf", 0x449d0, 0xb00, 0 },
	{ "__ZN14CHudVGUI2Print15DrawVGUI2StringEPwiifff", 0x51de0, 0x890, 0 },
	{ "_HUD_TempEntUpdate", 0x3e0a0, 0xd70, 0 },
	{ "__ZN12CEnvironment10UpdateWindEv", 0x667f0, 0x3a0, 0 },
	{ "__ZN13CBaseParticle7AnimateEf", 0x62af0, 0x30, 0 },
	{ "__ZN13CBaseParticle13AnimateAndDieEf", 0x62b20, 0x30, 0 },
	{ "__ZN13CBaseParticle6ExpandEf", 0x62b50, 0x30, 0 },
	{ "__ZN13CBaseParticle8ContractEf", 0x62b80, 0x30, 0 },
	{ "__ZN13CBaseParticle4FadeEf", 0x62bb0, 0x30, 0 },
	{ "__ZN13CBaseParticle4SpinEf", 0x62be0, 0x30, 0 },
	{ "__ZN13CBaseParticle17CalculateVelocityEf", 0x62c10, 0x30, 0 },
	{ "__ZN13CBaseParticle14CheckCollisionEf", 0x62c40, 0x30, 0 },
	{ "__ZN11CHudMessage16MessageScanStartEv", 0x2e110, 0x1a0, 0 },
	{ "__ZN11CHudMessage15MessageDrawScanEPNS_16client_message_tEfj", 0x2e2b0, 0x830, 0 },
	{ "__ZN11CHudMessage4DrawEf", 0x2eae0, 0x700, 0 },
	{ "__ZN8CHudAmmo13DrawCrosshairEfi", 0x39370, 0x930, 0 },
	{ "__Z11ScaleColorsRiS_S_i", 0x4bc70, 0xd0, 0 },
	{ "__ZN15HistoryResource15DrawAmmoHistoryEf", 0x3b6e0, 0x5a0, 0 },
	{ "__ZN8CHudAmmo4DrawEf", 0x38cc0, 0x6b0, 0 },
	{ "__ZN18CHudAccountBalance4DrawEf", 0x3aa70, 0x550, 0 },
	{ "__ZN11CHudBattery4DrawEf", 0x3beb0, 0x350, 0 },
	{ "__ZN15CHudDeathNotice4DrawEf", 0x3d580, 0x3f0, 0 },
	{ "__ZN14CHudFlashlight4DrawEf", 0x3f0f0, 0x250, 0 },
	{ "__ZN24CGameStudioModelRenderer17StudioPlayerBlendEP16mstudioseqdesc_tPiPf", 0x40a90, 0xb0, 0 },
	{ "__ZN24CGameStudioModelRenderer19CalculatePitchBlendEP14entity_state_s", 0x40b40, 0x80, 0 },
	{ "__ZN24CGameStudioModelRenderer17_StudioDrawPlayerEiP14entity_state_s", 0x41af0, 0x710, 0 },
	{ "__ZN10CHudHealth8DrawPainEf", 0x45780, 0x5e0, 0 },
	{ "__ZN10CHudHealth4DrawEf", 0x446b0, 0x2c0, 0 },
	{ "__ZN14CHudRoundTimer4DrawEf", 0x45f00, 0x410, 0 },
	{ "__ZN15CHudProgressBar4DrawEf", 0x465f0, 0x210, 0 },
	{ "__ZN10CHudHealth12DrawRadarDotEiifiiiiii", 0x46800, 0x400, 0 },
	{ "__ZN4CHud6RedrawEfi", 0x4b4e0, 0x790, 0 },
	{ "__ZN11SayTextLine4DrawEiifff", 0x59ac0, 0x130, 0 },
	{ "__ZN11CHudSayText4DrawEf", 0x5a580, 0x300, 0 },
	{ "__ZN13CHudStatusBar4DrawEf", 0x5d590, 0x190, 0 },
	{ "__ZN20CStudioModelRenderer16StudioMergeBonesEP7model_s", 0x5f5a0, 0x310, 0 },
	{ "__ZN20CStudioModelRenderer26StudioRenderFinal_HardwareEv", 0x60e50, 0x150, 0 },
	{ "__ZN12CEnvironment11UpdateGrassEv", 0x66b90, 0x360, 0 },
	{ "__ZN12CEnvironment6UpdateEv", 0x666a0, 0x150, 0 },
	{ "_HUD_DrawTransparentTriangles", 0x61d60, 0x170, 0 },
	{ "_HUD_ProcessPlayerState", 0x3dbc0, 0x1c0, EXACT },
};
// Half-Life's own client: the same skeleton code as Counter-Strike's, and a HUD of its own
static const struct function halflife_client[] = {
	{ "__ZN11cl_entity_sC2ERKS_", 0x2b930, 0x980, 0 },
	{ "__Z11VectorScalePKffPf", 0x2d030, 0x30, PRIVATE },
	{ "__Z8VectorMAPKffS0_Pf", 0x2d060, 0x30, PRIVATE },
	{ "__Z6LengthPKf", 0x2ceb0, 0x20, PRIVATE },
	{ "__Z15VectorNormalizePf", 0x2cfb0, 0x60, PRIVATE },
	{ "__Z15VectorTransformPKfPA4_fPf", 0x27de0, 0x60, PRIVATE },
	{ "_AngleVectors", 0x68f50, 0x180, PRIVATE },
	{ "__ZN20CStudioModelRenderer17StudioCalcBoneAdjEfPfPKhS2_h", 0x28640, 0x200, 0 },
	{ "__ZN20CStudioModelRenderer25StudioEstimateInterpolantEv", 0x293d0, 0x60, 0 },
	{ "__ZN20CStudioModelRenderer19StudioEstimateFrameEP16mstudioseqdesc_t", 0x297f0, 0x110, 0 },
	{ "__ZN20CStudioModelRenderer19StudioCalcRotationsEPA3_fPA4_fP16mstudioseqdesc_tP13mstudioanim_tf", 0x29430, 0x260, 0 },
	{ "__ZN20CStudioModelRenderer20StudioSetUpTransformEi", 0x28fb0, 0x420, 0 },
	{ "__ZN20CStudioModelRenderer17StudioFxTransformEP11cl_entity_sPA4_f", 0x29690, 0x160, 0 },
	{ "__ZN20CStudioModelRenderer16StudioSetupBonesEv", 0x29900, 0xa40, 0 },
	{ "__ZN20CStudioModelRenderer16StudioMergeBonesEP7model_s", 0x2a3f0, 0x320, 0 },
	{ "__ZN20CStudioModelRenderer17StudioPlayerBlendEP16mstudioseqdesc_tPiPf", 0x28ec0, 0xf0, 0 },
	{ "__ZN20CStudioModelRenderer18StudioEstimateGaitEP14entity_state_s", 0x2aa10, 0x2e0, 0 },
	{ "__ZN20CStudioModelRenderer17StudioProcessGaitEP14entity_state_s", 0x2acf0, 0x350, 0 },
	{ "__ZN20CStudioModelRenderer15StudioDrawModelEi", 0x2a710, 0x300, 0 },
	{ "__ZN20CStudioModelRenderer16StudioDrawPlayerEiP14entity_state_s", 0x2b040, 0x4c0, 0 },
	{ "__ZN20CStudioModelRenderer26StudioRenderFinal_HardwareEv", 0x2b7b0, 0x150, 0 },
	{ "_HUD_TempEntUpdate", 0x17d20, 0xdc0, 0 },
	{ "__ZN11CHudMessage9FadeBlendEffff", 0x249f0, 0x80, 0 },
	{ "__ZN11CHudMessage9XPositionEfii", 0x24a70, 0xe0, 0 },
	{ "__ZN11CHudMessage9YPositionEfi", 0x24b50, 0x110, 0 },
	{ "__ZN11CHudMessage19MessageScanNextCharEv", 0x24c60, 0x210, 0 },
	{ "__ZN11CHudMessage16MessageScanStartEv", 0x24e70, 0x1a0, 0 },
	{ "__ZN11CHudMessage15MessageDrawScanEP20client_textmessage_sf", 0x25010, 0x520, 0 },
	{ "__ZN11CHudMessage4DrawEf", 0x25530, 0x700, 0 },
	{ "__Z11ScaleColorsRiS_S_i", 0x1dd30, 0xd0, 0 },
	{ "__Z7DrawBariiiif", 0x14ca0, 0x100, 0 },
	{ "__Z11DrawAmmoBarP6WEAPONiiii", 0x14da0, 0x250, 0 },
	{ "__ZN15HistoryResource15DrawAmmoHistoryEf", 0x15750, 0x5b0, 0 },
	{ "__ZN8CHudAmmo4DrawEf", 0x140f0, 0x490, 0 },
	{ "__ZN17CHudAmmoSecondary4DrawEf", 0x152b0, 0x290, 0 },
	{ "__ZN11CHudBattery4DrawEf", 0x15e90, 0x340, 0 },
	{ "__ZN15CHudDeathNotice4DrawEf", 0x172f0, 0x2e0, 0 },
	{ "__ZN14CHudFlashlight4DrawEf", 0x19270, 0x230, 0 },
	{ "__ZN10CHudGeiger4DrawEf", 0x197b0, 0x230, 0 },
	{ "__ZN10CHudHealth11UpdateTilesEfl", 0x19e60, 0x110, 0 },
	{ "__ZN10CHudHealth8DrawPainEf", 0x1a750, 0x5c0, 0 },
	{ "__ZN10CHudHealth10DrawDamageEf", 0x1a4b0, 0x2a0, 0 },
	{ "__ZN10CHudHealth4DrawEf", 0x1a1d0, 0x2e0, 0 },
	{ "__ZN8CHudMenu4DrawEf", 0x24320, 0x390, 0 },
	{ "__ZN13CHudStatusBar4DrawEf", 0x27a40, 0x1c0, 0 },
	{ "__ZN4CHud6RedrawEfi", 0x1da30, 0x300, 0 },
	{ "_HUD_ProcessPlayerState", 0x17800, 0x1b0, EXACT },
};
// All of it is effects: nothing in this library reaches the game's rules.
static const struct function particles[] = {
	{ "__Z11VectorScalePKffPf", 0x22f0, 0x30, 0 },
	{ "__Z8VectorMAPKffS0_Pf", 0x2460, 0x30, 0 },
	{ "__Z15VectorNormalizePf", 0x2400, 0x60, 0 },
	{ "__Z12VectorAnglesPKfPf", 0x2320, 0xe0, 0 },
	{ "__ZN8CFrustum21NormalizeFrustumPlaneEPA4_fi", 0xc20, 0x50, 0 },
	{ "__ZN8CFrustum16CalculateFrustumEv", 0xc70, 0x640, 0 },
	{ "__ZN8CFrustum18PointInsideFrustumEfff", 0x12b0, 0x70, 0 },
	{ "__ZN8CFrustum19SphereInsideFrustumEffff", 0x1320, 0x70, 0 },
	{ "__ZN8CFrustum18PlaneInsideFrustumEffff", 0x1390, 0x200, 0 },
	{ "__ZN9ForceList11UpdateForceEf", 0x1db0, 0x140, 0 },
	{ "__Z14ParticleSortFnPKvS0_", 0x2b30, 0x30, 0 },
	{ "__ZN19CCoreTriangleEffect15CheckVisibilityEv", 0x3840, 0x170, 0 },
	{ "__ZN19CCoreTriangleEffect4DrawEv", 0x39b0, 0x460, 0 },
	{ "__ZN19CCoreTriangleEffect7AnimateEf", 0x3e10, 0x60, 0 },
	{ "__ZN19CCoreTriangleEffect13AnimateAndDieEf", 0x3e70, 0x90, 0 },
	{ "__ZN19CCoreTriangleEffect6ExpandEf", 0x3f00, 0x50, 0 },
	{ "__ZN19CCoreTriangleEffect8ContractEf", 0x3f50, 0x50, 0 },
	{ "__ZN19CCoreTriangleEffect4FadeEf", 0x3fa0, 0x80, 0 },
	{ "__ZN19CCoreTriangleEffect4SpinEf", 0x4020, 0xe0, 0 },
	{ "__ZN19CCoreTriangleEffect17CalculateVelocityEf", 0x4100, 0x140, 0 },
	{ "__ZN19CCoreTriangleEffect14CheckCollisionEf", 0x4240, 0x630, 0 },
	{ "__ZN19CCoreTriangleEffect5ThinkEf", 0x48a0, 0xa0, 0 },
	{ "__ZN19IParticleMan_Active9CoreThinkEP19CCoreTriangleEffectf", 0x1af0, 0x20, 0 },
	{ "__ZN19IParticleMan_Active11CoreAnimateEP19CCoreTriangleEffectf", 0x1b30, 0x20, 0 },
	{ "__ZN19IParticleMan_Active17CoreAnimateAndDieEP19CCoreTriangleEffectf", 0x1b50, 0x20, 0 },
	{ "__ZN19IParticleMan_Active10CoreExpandEP19CCoreTriangleEffectf", 0x1b70, 0x20, 0 },
	{ "__ZN19IParticleMan_Active12CoreContractEP19CCoreTriangleEffectf", 0x1b90, 0x20, 0 },
	{ "__ZN19IParticleMan_Active8CoreFadeEP19CCoreTriangleEffectf", 0x1bb0, 0x20, 0 },
	{ "__ZN19IParticleMan_Active8CoreSpinEP19CCoreTriangleEffectf", 0x1bd0, 0x20, 0 },
	{ "__ZN19IParticleMan_Active21CoreCalculateVelocityEP19CCoreTriangleEffectf", 0x1bf0, 0x20, 0 },
	{ "__ZN19IParticleMan_Active18CoreCheckCollisionEP19CCoreTriangleEffectf", 0x1c10, 0x20, 0 },
	{ "__Z12IsGamePausedv", 0x15b0, 0x30, 0 },
	{ "__ZN19IParticleMan_Active6UpdateEv", 0x1650, 0xe0, 0 },
	{ "__ZN8CMiniMem10ApplyForceE6VectorS0_ff", 0x2db0, 0x390, 0 },
	{ "__ZN8CMiniMem10ProcessAllEv", 0x2b60, 0x250, 0 },
};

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

// Half-Life's server also asks this one what comes along to the next map, so there
// goldsrc_x87_exact.c copies it instead, which is slower.
static const struct function cs16_engine[] = { { "_PVSNode", 0x2d8e0, 0xf0, 0 } };

static int apply(struct image *img, const struct function *list, size_t count)
{
	unsigned hooked = 0, helpers = 0, refused = 0, x87 = 0, bytes = 0;
	for (size_t i = 0; i < count; i++) {
		const struct function *f = &list[i];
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
static int apply_cs16(struct image *img) { return apply(img, cs16_engine, sizeof cs16_engine / sizeof cs16_engine[0]); }
static int apply_halflife_client(struct image *img) { return apply(img, halflife_client, sizeof halflife_client / sizeof halflife_client[0]); }
static int apply_client(struct image *img) { return apply(img, client, sizeof client / sizeof client[0]); }

enum { SETUP_COPIES = 0x1605, ANGLE_VECTORS = 0x60, EVENT_API = 0x150, PLAYER_TRACE = 0x3c, EVENT_API_SIZE = 0x58 };

// Stands in for the memcpy of IParticleMan_Active::SetUp, which takes a copy of
// the engine's function table. Sends the two costly entries to the translated copies.
static void give_particles_copies(uint32_t *a, struct hres *r)
{
	uint8_t *table = memcpy(G2H(a[0]), G2H(a[1]), a[2]);
	r->rax = a[0];
	static g32 events;		// our own copy of event_api_t: the engine's is shared
	g32 api, trace, angles;
	memcpy(&angles, table + ANGLE_VECTORS, 4);
	if ((angles = x87sse_copy(angles))) memcpy(table + ANGLE_VECTORS, &angles, 4);
	memcpy(&api, table + EVENT_API, 4);
	if (!api) return;
	memcpy(&trace, G2H(api + PLAYER_TRACE), 4);
	if (!(trace = x87sse_copy(trace))) return;
	if (!events) events = low_pages(4096, PROT_READ | PROT_WRITE);
	memcpy(G2H(events), G2H(api), EVENT_API_SIZE);
	memcpy(G2H(events + PLAYER_TRACE), &trace, 4);
	memcpy(table + EVENT_API, &events, 4);
}

static int apply_particles(struct image *img)
{
	int ok = apply(img, particles, sizeof particles / sizeof particles[0]);
	static const uint8_t before[] = { 0xc7, 0x44, 0x24, 0x08, 0x1c, 0x02, 0x00, 0x00, 0xe8 };	// movl $0x21c, 8(%esp); call memcpy
	static struct hfn hook = R("particleman_setup_copy", give_particles_copies);
	g32 setup = macho_local_sym(img, "__ZN19IParticleMan_Active5SetUpEP16cl_enginefuncs_s"), at = setup + SETUP_COPIES - 0x15e0;
	if (!setup || memcmp(G2H(at + 1 - sizeof before), before, sizeof before)) return ok;
	uint32_t d = hfn_stub(&hook) - (at + 5);
	memcpy(G2H(at + 1), &d, 4);
	return 1;
}

const struct guest_patch patch_goldsrc_x87_engine = {
	.library = "hw.dylib",
	.sha256 = "df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a", .tested_games = CS16 | HALF_LIFE,
	.game = "GoldSrc",
	.what = "x87 drawing code as SSE2",
	.apply = apply_engine,
};
const struct guest_patch patch_goldsrc_x87_cs16 = {
	.library = "hw.dylib",
	.sha256 = "df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a", .tested_games = CS16,
	.game = "GoldSrc",
	.what = "x87 visibility code as SSE2",
	.apply = apply_cs16,
};
const struct guest_patch patch_goldsrc_x87_client = {
	.library = "client.dylib",
	.sha256 = "f52ffe4e1058f08f3cc21e73a16ed3b9f3afb1fada4df05c260adb6e4242836b",
	.game = "Counter-Strike 1.6",
	.what = "x87 drawing code as SSE2",
	.apply = apply_client,
};
const struct guest_patch patch_halflife_x87_client = {
	.library = "client.dylib",
	.sha256 = "ad30fb6a7eff0433d6076bfced572014757975fafd60cd9e473f3b94b7ffd728",
	.game = "Half-Life",
	.what = "x87 drawing code as SSE2",
	.apply = apply_halflife_client,
};
const struct guest_patch patch_goldsrc_x87_particles = {
	.library = "particleman.dylib",
	.sha256 = "231f301e0f9b5c6458a82c171490ce2d1a4b65f4a0f3e55c0a7b332d634113bc", .tested_games = CS16 | HALF_LIFE,
	.game = "Half-Life",
	.what = "x87 smoke and particle code as SSE2",
	.apply = apply_particles,
};
