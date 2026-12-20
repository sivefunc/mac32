#include "../src/patches.h"
#include "lightmap_rect.h"
#include <OpenGL/gl.h>
#include <OpenGL/OpenGL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>

// Narrow-upload candidate for the GoldSrc lightmap strip upload.
//
// The engine uploads each dirty lightmap strip as a full 128-pixel-wide band
// (xoff=0, width=128) even when only columns [left, left+width) changed. The
// captured dirty rect lets us upload just those columns with
// GL_UNPACK_ROW_LENGTH=128, but only when the side columns the narrow upload
// would skip already hold the bytes the source has.
//
// The side-column check is a full-texture glGetTexImage readback. It is exact
// but expensive, so this mode validates applicability and correctness; it is
// NOT a performance claim, and the readback must not ship in the final
// version. The patch is gated behind MAC32_LIGHTMAP_RECT=1 for that reason.
// Every upload forwards through the engine's own QGL target so dispatch and
// pixel-transfer semantics are preserved, and every queried transfer
// parameter is restored. glGetError is consumed only inside the readback
// diagnostic, never on a forwarded upload.

static unsigned long long n_calls, n_eligible, n_narrowed, n_side_diff, n_full, n_guard, n_writes, n_cleared, n_create, n_unsafe;
static uint8_t *rb;
static size_t rb_cap;
static int rb_height;				// actual texture height the readback used
static int fwd_only;				// diagnostic: forward every upload, no GL queries
static int shadow_all, shadow_failed;
static int dumped_first;			// one-shot bounded argument dump
static int guard_dumped;			// one-shot bounded transfer-guard dump
static unsigned long long n_preerr;			// pending GL errors consumed before querying
static GLenum first_preerr;			// first pending error seen, for the dump
static unsigned long long n_strip_checked;		// post-upload full-strip verifies done
static unsigned long long n_strip_mismatch;		// post-upload strips that did not match source
static unsigned long long last_report_calls;
static double last_report_s;

static double now_s(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static void rect_report(void)
{
	fprintf(stderr, "[lightmap-rect] calls=%llu eligible=%llu narrowed=%llu side-diff=%llu full=%llu guard=%llu strip-checked=%llu strip-mismatch=%llu preerr=%llu writes=%llu creates=%llu cleared=%llu unsafe=%llu\n",
		n_calls, n_eligible, n_narrowed, n_side_diff, n_full, n_guard, n_strip_checked, n_strip_mismatch, n_preerr, n_writes, n_create, n_cleared, n_unsafe);
}

// Report the first call, then every 256 calls or every 2 seconds, whichever
// comes first. The harness ends the game with SIGTERM, so atexit never runs;
// a low call volume would otherwise hide behind a 4096-call report cadence.
static void maybe_report(void)
{
	double now = now_s();
	if (n_calls == 1 || n_calls - last_report_calls >= 256 || now - last_report_s >= 2.0) {
		last_report_calls = n_calls;
		last_report_s = now;
		rect_report();
	}
}

// Exact token match in a space-separated GL extension string.
static int gl_has_extension(const char *ext, const char *token)
{
	size_t n = strlen(token);
	const char *p = ext;
	for (;;) {
		p = strstr(p, token);
		if (!p) return 0;
		int before_ok = (p == ext || p[-1] == ' ');
		char after = p[n];
		if (before_ok && (after == ' ' || after == '\0')) return 1;
		p += n;
	}
}

// Pixel-transfer identity guard, queried fresh on every eligible call (no
// cross-call cache: the CGL context can be replaced, and stale capability
// flags would then describe the wrong context). Returns the level-0 texture
// height, or 0 when the upload/readback pair cannot be trusted:
//  - every GL_UNPACK_* parameter that can change how source bytes are read
//    must be at its default (512-byte rows are a multiple of every legal
//    alignment, so UNPACK_ALIGNMENT only needs to be <= 4),
//  - no pixel buffer objects may be bound on either transfer,
//  - the level-0 texture must be a 128-pixel-wide GL_RGBA8 with 8-bit
//    components, so a 4-byte-per-texel readback describes the real storage,
//  - the color pixel-transfer state must be the identity: GL_MAP_COLOR and
//    GL_MAP_STENCIL off, and the red/green/blue/alpha SCALE at 1.0 and BIAS
//    at 0.0. Any of these would distort the engine's upload or our readback
//    and invalidate the raw side-column byte comparison, so we forward.
static int transfer_identity(void)
{
	// Diagnostic (acknowledged to modify error flags; no performance claim):
	// consume and record any error pending from before this call, so the
	// guard's post-query error check reflects only the queries below and a
	// stale engine error cannot be mistaken for one of our own.
	{
		GLenum pre = glGetError();
		if (pre != GL_NO_ERROR) {
			if (!n_preerr) first_preerr = pre;
			n_preerr++;
		}
	}
	// Capture every guarded state value first, then evaluate with the shared
	// pure helper (unit-tested against synthetic nondefault states), so the
	// one-shot diagnostic can name the exact failing condition and print the
	// actuals.
	lm_rect_transfer_state s;
	memset(&s, 0, sizeof s);
	const char *v = (const char *)glGetString(GL_VERSION);
	int major = (v && v[0] >= '0' && v[0] <= '9') ? v[0] - '0' : 0;
	s.have_unpack = major >= 2;
	s.have_pbo = major >= 3;
	if (!s.have_pbo && v) {
		const char *ext = (const char *)glGetString(GL_EXTENSIONS);
		s.have_pbo = ext && gl_has_extension(ext, "GL_ARB_pixel_buffer_object");
	}
	if (s.have_unpack) {
		static const GLint names[8] = { GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_ROWS,
			GL_UNPACK_SKIP_PIXELS, GL_UNPACK_IMAGE_HEIGHT, GL_UNPACK_SKIP_IMAGES,
			GL_UNPACK_SWAP_BYTES, GL_UNPACK_LSB_FIRST, GL_UNPACK_ALIGNMENT };
		for (int i = 0; i < 8; i++) glGetIntegerv(names[i], &s.unpack[i]);
	}
	if (s.have_pbo) {
		GLint pbo = 0;
		glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &pbo);
		s.pbo = (unsigned)pbo;
	}
	{
		GLboolean map_color = GL_TRUE, map_stencil = GL_TRUE;
		glGetBooleanv(GL_MAP_COLOR, &map_color);
		glGetBooleanv(GL_MAP_STENCIL, &map_stencil);
		s.map_color = map_color;
		s.map_stencil = map_stencil;
	}
	{
		static const GLenum scales[4] = { GL_RED_SCALE, GL_GREEN_SCALE, GL_BLUE_SCALE, GL_ALPHA_SCALE };
		static const GLenum biases[4] = { GL_RED_BIAS, GL_GREEN_BIAS, GL_BLUE_BIAS, GL_ALPHA_BIAS };
		for (int i = 0; i < 4; i++) { glGetFloatv(scales[i], &s.scale[i]); glGetFloatv(biases[i], &s.bias[i]); }
	}
	{
		GLint internal = 0;
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &internal);
		s.internal = (unsigned)internal;
	}
	glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &s.w);
	glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &s.h);
	glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_RED_SIZE, &s.rs);
	glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_GREEN_SIZE, &s.gs);
	glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_BLUE_SIZE, &s.bs);
	glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_ALPHA_SIZE, &s.as_);
	s.err = glGetError();

	const char *fail = lm_rect_transfer_fail(&s);

	if (!guard_dumped) {
		guard_dumped = 1;
		fprintf(stderr, "[lightmap-rect] guard first call: %s | preerr=%#x(pre=%llu) unpack=[%d %d %d %d %d %d %d %d] pbo=%u map=%d/%d scale=[%g %g %g %g] bias=[%g %g %g %g] internal=%#x dims=%dx%d comp=%d/%d/%d/%d err=%#x\n",
			fail ? fail : "pass", first_preerr, n_preerr,
			s.unpack[0], s.unpack[1], s.unpack[2], s.unpack[3], s.unpack[4], s.unpack[5], s.unpack[6], s.unpack[7],
			s.pbo, s.map_color, s.map_stencil,
			s.scale[0], s.scale[1], s.scale[2], s.scale[3],
			s.bias[0], s.bias[1], s.bias[2], s.bias[3],
			s.internal, s.w, s.h, s.rs, s.gs, s.bs, s.as_, s.err);
	}
	if (fail) return 0;
	rb_height = s.h;
	return s.h;
}

// Read the whole bound level-0 texture with pinned pack state into rb.
// Fail-closed: returns 0 (caller forwards the original upload) on any GL
// error or a bound pack buffer.
static int readback(uint32_t format)
{
	static const GLint names[8] = { GL_PACK_ALIGNMENT, GL_PACK_SWAP_BYTES,
		GL_PACK_LSB_FIRST, GL_PACK_ROW_LENGTH, GL_PACK_IMAGE_HEIGHT,
		GL_PACK_SKIP_ROWS, GL_PACK_SKIP_PIXELS, GL_PACK_SKIP_IMAGES };
	GLint saved[8];
	for (int i = 0; i < 8; i++) glGetIntegerv(names[i], &saved[i]);
	GLint pbo = 0;
	glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pbo);
	if (pbo) { for (int i = 0; i < 8; i++) glPixelStorei(names[i], saved[i]); return 0; }
	for (int i = 0; i < 8; i++) glPixelStorei(names[i], i == 0 ? 1 : 0);
	int w = 0, h = 0;
	glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w);
	glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &h);
	if (w != 128 || h != rb_height) {
		for (int i = 0; i < 8; i++) glPixelStorei(names[i], saved[i]);
		return 0;
	}
	size_t need = (size_t)w * h * 4;
	if (need > rb_cap) {
		uint8_t *nb = realloc(rb, need);
		if (!nb) { for (int i = 0; i < 8; i++) glPixelStorei(names[i], saved[i]); return 0; }
		rb = nb; rb_cap = need;
	}
	glGetTexImage(GL_TEXTURE_2D, 0, format, GL_UNSIGNED_BYTE, rb);
	GLenum err = glGetError();
	for (int i = 0; i < 8; i++) glPixelStorei(names[i], saved[i]);
	return err == GL_NO_ERROR;
}

static lm_rect_row_safety lm_safety;
static CGLContextObj lm_context;
static struct { uint32_t base; GLint texture; int known; } lm_identity[LM_RECT_MAX_ATLASES];
static unsigned lm_own_upload_depth;

static void lm_reset(void)
{
	lm_rect_safety_init(&lm_safety);
	memset(lm_identity, 0, sizeof lm_identity);
}

static void lm_invalidate(void)
{
	if (!lm_own_upload_depth) lm_reset();
}

static int lm_texture_matches(uint32_t texture)
{
	for (unsigned i = 0; i < LM_RECT_MAX_ATLASES; i++)
		if (lm_identity[i].known && (uint32_t)lm_identity[i].texture == texture) return 1;
	return 0;
}

static uint64_t lm_forward_upload(g32 func, uint32_t *args)
{
	if (func != host_lookup("_glTexSubImage2D")) {
		lm_reset();
		return gcallv(func, 9, args, NULL);
	}
	lm_own_upload_depth++;
	uint64_t result = gcallv(func, 9, args, NULL);
	lm_own_upload_depth--;
	return result;
}

static void rect_upload(struct hfn *fn, uint32_t *args, struct hres *r)
{
	(void)fn;
	uint32_t *gl = args + 5;
	unsigned atlas = (args[3] & 15) ? LM_RECT_MAX_ATLASES : args[3] >> 4;
	uint32_t left = args[1], width = args[2];
	g32 func = args[0];
	n_calls++;
	CGLContextObj context = CGLGetCurrentContext();
	if (context != lm_context) { lm_reset(); lm_context = context; }
	if (context && atlas < LM_RECT_MAX_ATLASES && gl[3] < LM_RECT_ROWS) {
		GLint texture = 0;
		glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
		uint64_t offset = ((uint64_t)atlas * LM_RECT_ROWS + gl[3]) * 512;
		if (texture > 0 && offset <= gl[8]) {
			uint32_t base = gl[8] - (uint32_t)offset;
			if (!lm_identity[atlas].known || lm_identity[atlas].base != base || lm_identity[atlas].texture != texture) {
				memset(lm_safety.unsafe[atlas], 1, LM_RECT_ROWS);
				lm_identity[atlas].base = base; lm_identity[atlas].texture = texture; lm_identity[atlas].known = 1;
			}
		} else { memset(lm_safety.unsafe[atlas], 1, LM_RECT_ROWS); lm_identity[atlas].known = 0; }
	}

	// One-shot bounded dump of the handler's view of the call, before any GL
	// work: args[0]=func, args[1..2]=captured dirty rect (left, width),
	// args[3]=rect byte offset, args[4]=return address, args[5..13]=GL arguments.
	if (!dumped_first) {
		dumped_first = 1;
		fprintf(stderr, "[lightmap-rect] first call: func=%#x left=%u width=%u ret=%#x | target=%#x level=%u xoff=%u yoff=%u w=%u h=%u fmt=%#x type=%#x pixels=%#x\n",
			func, left, width, args[4], gl[0], gl[1], gl[2], gl[3], gl[4], gl[5], gl[6], gl[7], gl[8]);
	}

	int narrow = 0;
	if (fwd_only) {
		// Diagnostic isolation mode: prove the stub/ABI boundary and the
		// argument layout with zero GL queries and a plain forward.
		n_full++;
	} else if (!shadow_failed && func == host_lookup("_glTexSubImage2D") &&
	           lm_rect_callshape_ok(gl[0], gl[1], gl[2], gl[4], gl[6], gl[7], left, width)) {
		if (width == 128) {
			// Full width already: nothing to narrow, forward untouched.
			n_full++;
		} else {
			n_eligible++;
			int h = transfer_identity();
			uint32_t top = gl[3], height = gl[5];
			const uint8_t *src = (const uint8_t *)G2H(gl[8]);
			// The readback buffer holds rb_height rows; the dirty band must fit.
			// h > 0 gates the band check so a failed transfer guard counts as
			// n_guard, never n_side_diff.
			int fits = h > 0 && lm_rect_band_fits((unsigned)rb_height, top, height);
			if (fits && src && !lm_rect_safety_narrow_ok(&lm_safety, atlas, top, height)) {
				n_unsafe++;
			} else if (fits && src && readback(gl[6]) &&
			    lm_rect_sides_equal(rb + (size_t)top * 512, src, left, width, height)) {
				narrow = 1;
			} else if (fits && src) {
				n_side_diff++;
				if (shadow_all) shadow_failed = 1;
			} else {
				n_guard++;
			}
		}
	} else {
		n_guard++;
	}

	if (narrow) {
		uint32_t ngl[9];
		memcpy(ngl, gl, sizeof ngl);
		ngl[2] = left;			// xoff
		ngl[4] = width;		// width
		ngl[8] = gl[8] + left * 4;	// pixels: first dirty column of row 0
		GLint saved_rowlen = 0;
		glGetIntegerv(GL_UNPACK_ROW_LENGTH, &saved_rowlen);
		glPixelStorei(GL_UNPACK_ROW_LENGTH, 128);
		r->rax = lm_forward_upload(func, ngl);
		glPixelStorei(GL_UNPACK_ROW_LENGTH, saved_rowlen);
		n_narrowed++;
		// Post-upload verification (bounded to the first 32 narrow uploads):
		// read the whole strip back and require it to equal the source 128-wide
		// band the engine would have written with a full upload — sides AND dirty
		// columns. This proves the narrow upload wrote the intended dirty pixels,
		// not merely that the skipped sides were already correct.
		if (shadow_all || n_strip_checked < 32) {
			uint32_t top = gl[3], height = gl[5];
			const uint8_t *src = (const uint8_t *)G2H(gl[8]);
			if (src && readback(gl[6])) {
				n_strip_checked++;
				int bad_row = -1;
				for (uint32_t row = 0; row < height; row++) {
					if (memcmp(rb + (size_t)(top + row) * 512, src + (size_t)row * 512, 512) != 0) {
						bad_row = (int)row;
						break;
					}
				}
				if (bad_row >= 0) {
					n_strip_mismatch++;
					shadow_failed = 1;
					fprintf(stderr, "[lightmap-rect] strip MISMATCH #%llu: left=%u width=%u top=%u height=%u first-bad-row=%d\n",
						n_strip_checked, left, width, top, height, bad_row);
				} else if (!shadow_all) {
					fprintf(stderr, "[lightmap-rect] strip ok #%llu: left=%u width=%u top=%u height=%u (full 128-wide band matches source)\n",
						n_strip_checked, left, width, top, height);
				}
			} else if (shadow_all) shadow_failed = 1;
		}
	} else {
		r->rax = lm_forward_upload(func, gl);
		if (!fwd_only && lm_rect_callshape_ok(gl[0], gl[1], gl[2], gl[4], gl[6], gl[7], left, width) &&
		    transfer_identity() && lm_rect_band_fits((unsigned)rb_height, gl[3], gl[5]) &&
		    G2H(gl[8]) && readback(gl[6])) {
			const uint8_t *src = G2H(gl[8]);
			int equal = 1;
			for (uint32_t row = 0; row < gl[5]; row++)
				if (memcmp(rb + (size_t)(gl[3] + row) * 512, src + (size_t)row * 512, 512)) { equal = 0; break; }
			if (equal && context && atlas < LM_RECT_MAX_ATLASES && lm_identity[atlas].known) { lm_rect_safety_full_strip(&lm_safety, atlas, gl[3], gl[5]); n_cleared++; }
		}
	}

	maybe_report();
}

// --- Unaccounted-write marking: the two direct R_BuildLightMap callers -------
//
// R_ReUploadLightmap extends the dirty rect to the full surface extent before
// R_BuildLightMap writes, so those writes are accounted for by the rect. Two
// callers write the atlas through R_BuildLightMap WITHOUT extending the rect —
// R_RenderBrushPoly (0xd8256) and _GL_CreateSurfaceLightmap (0xd9a6f) — so a
// narrow upload that skips the side columns could leave stale GPU bytes there.
// A kind-'R' wrapper marks the touched atlas rows unsafe before forwarding to
// the original; the narrow-upload gate refuses to narrow a band carrying any
// unsafe row (see lm_rect_safety_narrow_ok).
//
// Surface lightmap fields, verified against R_ReUploadLightmap and
// GL_CreateSurfaceLightmap in the installed binary: lightmap index at +0x38,
// atlas y at +0x20, signed height extent at +0x1a. The lightmap height in
// texture rows is (height_extent >> 4) + 1, the engine's own packing formula.
static g32 lm_build_orig;			// original _R_BuildLightMap (guest)

static void lm_rect_build_write(uint32_t *args, struct hres *r)
{
	n_writes++;
	if (n_writes - n_create == 1) fprintf(stderr, "[lightmap-rect] brush writer reached\n");
	uint8_t *surf = G2H(args[0]);
	if (surf) {
		unsigned atlas = *(const uint32_t *)(surf + 0x38);
		unsigned top = *(const uint32_t *)(surf + 0x20);
		int16_t hext = *(const int16_t *)(surf + 0x1a);
		lm_rect_safety_mark_unaccounted(&lm_safety, atlas, top,
			(unsigned)((hext >> 4) + 1));
	} else {
		lm_rect_safety_mark_unaccounted(&lm_safety, LM_RECT_MAX_ATLASES, 0, 0);
	}
	r->rax = gcallv(lm_build_orig, 3, args, NULL);
}

static void lm_rect_create_write(uint32_t *args, struct hres *r)
{
	n_create++;
	if (n_create == 1) fprintf(stderr, "[lightmap-rect] creation writer reached\n");
	lm_reset();
	lm_rect_build_write(args, r);
}

// Rewrite one `call _R_BuildLightMap` site to the wrapper stub. The site must
// be an E8 whose rel32 currently resolves to the original; on any mismatch the
// site is left untouched and the hook fails, so the caller aborts the patch and
// an unhooked writer can never leave unsafe rows looking safe.
static int valid_build_site(g32 site)
{
	uint8_t *call = G2H(site);
	if (!call || *call != 0xe8) return 0;
	int32_t rel;
	memcpy(&rel, call + 1, sizeof rel);
	return (g32)(site + 5 + rel) == lm_build_orig;
}

static void hook_build_site(g32 site, g32 host)
{
	uint8_t *call = G2H(site);
	int32_t nrel = (int32_t)(host - (site + 5));
	memcpy(call + 1, &nrel, sizeof nrel);
}

static int apply(struct image *img)
{
	const char *enabled = getenv("MAC32_LIGHTMAP_RECT");
	if (!enabled || strcmp(enabled, "1")) return 0;
	fwd_only = getenv("MAC32_LIGHTMAP_RECT_FWD") != NULL;
	shadow_all = getenv("MAC32_LIGHTMAP_RECT_SHADOW") != NULL;
	g32 poly = macho_local_sym(img, "_R_DrawSequentialPoly");
	if (!poly) return 0;
	g32 site = poly + 0x6b8;
	static const uint8_t expected[] = { 0x8b, 0x45, 0xc4, 0xff, 0x10 };
	if (memcmp(G2H(site), expected, sizeof expected)) return 0;

	// Hook the two direct R_BuildLightMap writers that bypass the dirty rect
	// (R_RenderBrushPoly, _GL_CreateSurfaceLightmap) so their writes mark the
	// touched atlas rows unsafe. Both must hook or the patch aborts before the
	// upload stub is installed: an unhooked writer would leave unsafe rows
	// looking safe to the narrow gate.
	lm_build_orig = macho_local_sym(img, "_R_BuildLightMap");
	if (!lm_build_orig) return 0;
	static struct hfn build_entry = { .name = "_LightmapRectBuildWrite", .kind = 'R',
		.fn = (void *)lm_rect_build_write };
	g32 bhost = hfn_stub(&build_entry);
	if (!bhost) return 0;
	static struct hfn create_entry = { .name = "_LightmapRectCreateWrite", .kind = 'R',
		.fn = (void *)lm_rect_create_write };
	g32 chost = hfn_stub(&create_entry);
	if (!chost) return 0;
	g32 brush = macho_local_sym(img, "_R_RenderBrushPoly");
	g32 createsurf = macho_local_sym(img, "_GL_CreateSurfaceLightmap");
	if (!brush || !createsurf) return 0;
	if (!valid_build_site(brush + 0x216) || !valid_build_site(createsurf + 0x18f)) return 0;
	lm_rect_safety_init(&lm_safety);

	static struct hfn entry = { .name = "_LightmapRectUpload", .kind = 'C', .fn = (void *)rect_upload };
	g32 host = hfn_stub(&entry);
	if (!host) return 0;
	g32 stub = low_pages(4096, PROT_READ | PROT_WRITE | PROT_EXEC);
	if (!stub) return 0;
	hook_build_site(brush + 0x216, bhost);
	hook_build_site(createsurf + 0x18f, chost);
	fprintf(stderr, "[lightmap-rect] build-writers hooked: orig=%#x brush=%#x createsurf=%#x\n",
		lm_build_orig, brush + 0x216, createsurf + 0x18f);
	// Replace the 5-byte `mov eax,[ebp-0x3c]; call [eax]` with a call into
	// this stub. The stub pushes the captured dirty rect (width, left) and the
	// QGL texsub entry point, calls the handler, then pops. Layout seen by the
	// handler: args[0]=func, args[1]=left, args[2]=width, args[3]=rect offset,
	// args[4]=site return address, args[5..13]=the nine GL arguments. edi/esi (rect array, entry
	// offset) and ebp (the QGL spill) still hold the engine's values here.
	uint8_t code[] = {
		0x56,			// push esi (rect byte offset)
		0x8b, 0x44, 0x37, 0x08,	// mov eax,[edi+esi+8]  (rect width)
		0x50,			// push eax
		0x8b, 0x04, 0x37,		// mov eax,[edi+esi]     (rect left)
		0x50,			// push eax
		0x8b, 0x45, 0xc4,		// mov eax,[ebp-0x3c]     (QGL struct)
		0x8b, 0x00,			// mov eax,[eax]           (texsub entry)
		0x50,			// push eax
		0xe8, 0, 0, 0, 0,		// call host
		0x83, 0xc4, 0x10,		// add esp,16
		0xc3,			// ret
	};
	// The call operand begins at byte 17; the next instruction is at byte 21.
	uint32_t rel = host - (stub + 21);
	memcpy(code + 17, &rel, 4);
	memcpy(G2H(stub), code, sizeof code);
	uint8_t call[] = { 0xe8, 0, 0, 0, 0 };
	rel = stub - (site + 5);
	memcpy(call + 1, &rel, 4);
	memcpy(G2H(site), call, sizeof call);
	gl_texture_watch(lm_invalidate);
	gl_texture_watch_target(lm_texture_matches);
	fprintf(stderr, "[lightmap-rect] installed: site=%#x stub=%#x host=%#x\n", site, stub, host);
	atexit(rect_report);
	return 1;
}

const struct guest_patch patch_goldsrc_lightmap_rect = {
	.library = "hw.dylib",
	.sha256 = "df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a",
	.game = "GoldSrc",
	.what = "narrows lightmap strip uploads to the dirty columns when side columns already match",
	.apply = apply,
};
