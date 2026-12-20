#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
/* GPU bytes and source use the same external GL format and 128-pixel rows. */
static int lm_rect_sides_equal(const uint8_t *gpu, const uint8_t *src, unsigned left, unsigned width, unsigned height)
{
 if (left > 128 || width > 128-left) return 0;
 for (unsigned y=0;y<height;y++) {
  const uint8_t *a=gpu+(size_t)y*512, *b=src+(size_t)y*512;
  if (memcmp(a,b,left*4) || memcmp(a+(left+width)*4,b+(left+width)*4,(128-left-width)*4)) return 0;
 }
 return 1;
}
/* Callshape guard for the narrow candidate: the exact strip-upload shape the
   engine emits at R_DrawSequentialPoly+0x6b8 — GL_TEXTURE_2D level 0 at
   xoff 0, full 128-pixel width, GL_UNSIGNED_BYTE, and a known 4-byte-per-texel
   external format (GL_RGBA or GL_BGRA over a GL_RGBA8 internal format). The
   captured dirty rect must be a proper sub-band: left < 128 and
   0 < width <= 128-left. Anything else forwards the original upload. */
static int lm_rect_callshape_ok(uint32_t target, uint32_t level, uint32_t xoff,
                                uint32_t width, uint32_t format, uint32_t type,
                                uint32_t left, uint32_t dirty)
{
 return target == 0xde1 && level == 0 && xoff == 0 && width == 128 &&
        type == 0x1401 && (format == 0x1908 || format == 0x80e1) &&
        left < 128 && dirty != 0 && dirty <= 128 - left;
}
/* Pixel-transfer state that must be the identity for the raw side-column
   byte comparison (and the readback that feeds it) to describe real texture
   storage. The patch captures these with glGet*; this pure evaluator decides
   pass/fail so the same logic is unit-tested with synthetic nondefault
   states instead of only against a live GL context. */
typedef struct {
 int have_unpack;         /* GL_UNPACK_* queries legal (context GL >= 2) */
 int unpack[8];           /* ROW_LENGTH, SKIP_ROWS, SKIP_PIXELS,
                             IMAGE_HEIGHT, SKIP_IMAGES, SWAP_BYTES,
                             LSB_FIRST, ALIGNMENT */
 int have_pbo;            /* PBO query legal (GL >= 3 or ARB extension) */
 unsigned pbo;            /* GL_PIXEL_UNPACK_BUFFER_BINDING */
 int map_color;           /* GL_MAP_COLOR */
 int map_stencil;         /* GL_MAP_STENCIL */
 float scale[4];          /* red/green/blue/alpha pixel-transfer scale */
 float bias[4];           /* red/green/blue/alpha pixel-transfer bias */
 unsigned internal;       /* GL_TEXTURE_INTERNAL_FORMAT of level 0 */
 int w, h;                /* level-0 dimensions */
 int rs, gs, bs, as_;     /* level-0 component sizes */
 unsigned err;            /* error pending after the queries */
} lm_rect_transfer_state;
/* Returns NULL when every guarded parameter is at the identity, else a
   static string naming the first failing condition. */
static const char *lm_rect_transfer_fail(const lm_rect_transfer_state *s)
{
 if (s->err != 0) return "glGetError";
 if (s->have_unpack)
  for (int i = 0; i < 8; i++)
   if (i == 7 ? s->unpack[i] > 4 : s->unpack[i] != 0) return "unpack";
 if (s->have_pbo && s->pbo) return "pbo";
 if (s->map_color || s->map_stencil) return "map-color/stencil";
 for (int i = 0; i < 4; i++)
  if (s->scale[i] != 1.0f || s->bias[i] != 0.0f) return "scale/bias";
 if (s->internal != 0x8058 /* GL_RGBA8 */) return "internal-format";
 if (s->w != 128 || s->h <= 0 || s->h > 4096) return "dimensions";
 if (s->rs != 8 || s->gs != 8 || s->bs != 8 || s->as_ != 8) return "component-size";
 return NULL;
}
/* The readback buffer holds rb_height rows of the 128-wide strip; the dirty
   band [top, top+height) must lie inside it. Unsigned: top and height come
   straight from the GL call's yoff/height arguments. */
static int lm_rect_band_fits(unsigned rb_height, unsigned top, unsigned height)
{
 return rb_height > 0 && top <= rb_height && height <= rb_height - top;
}

/* Row-safety metadata for the narrow-upload candidate.
 *
 * The engine's dirty rect only accounts for lightmap writes routed through
 * R_ReUploadLightmap, which extends the rect to the full surface extent in
 * the same call before R_BuildLightMap writes. Two callers write the atlas
 * through R_BuildLightMap WITHOUT extending the rect — R_RenderBrushPoly
 * (0xd8256) and _GL_CreateSurfaceLightmap (0xd9a6f) — so those writes are
 * "unaccounted": the rect does not describe them, and a narrow upload that
 * skips the side columns could leave stale GPU bytes there (see
 * tools/lightmap-rect-invariants.md).
 *
 * This is a deliberately coarse, conservative model — no pixel/tile caches:
 *  - unsafe[atlas][row] is set when an unaccounted write touches that row of
 *    that atlas block since the last full-strip upload of the row.
 *  - a full 128-wide strip upload rewrites every column of its rows, so it
 *    clears them back to safe.
 *  - a narrow upload may skip the side columns only while every row of the
 *    band is safe; any unsafe row forces the original full strip.
 *  - the initial / map-reset / creation state is all-unsafe, so nothing is
 *    narrowed until a real full upload proves the rows match.
 *
 * Writes accounted by the engine rect (the R_ReUploadLightmap path) never
 * call lm_rect_safety_mark_unaccounted; only the two direct callers do. The
 * atlas index is the engine's per-surface lightmap index (surface+0x38);
 * out-of-range indices are treated as unsafe so narrow always falls back. */
#define LM_RECT_MAX_ATLASES 1024
#define LM_RECT_ROWS 128

typedef struct {
 uint8_t unsafe[LM_RECT_MAX_ATLASES][LM_RECT_ROWS];
} lm_rect_row_safety;

/* Conservative init: every row unsafe until a full upload clears it. */
static void lm_rect_safety_init(lm_rect_row_safety *s)
{
 memset(s->unsafe, 1, sizeof s->unsafe);
}

/* Record an unaccounted (direct R_BuildLightMap) write touching rows
 * [top, top+height) of atlas block `atlas`.
 *
 * Conservative invalidation (a write we cannot attribute must never leave a
 * previously-safe row looking safe):
 *  - unknown atlas index => the write cannot be tied to any block, so every
 *    atlas is invalidated;
 *  - known atlas but a band that does not fit the 128 rows => the write
 *    happened somewhere in that block but its extent is unattributable, so
 *    the WHOLE atlas is invalidated (not just the invalid band). */
static void lm_rect_safety_mark_unaccounted(lm_rect_row_safety *s,
 unsigned atlas, unsigned top, unsigned height)
{
 if (atlas >= LM_RECT_MAX_ATLASES) {
  memset(s->unsafe, 1, sizeof s->unsafe);
  return;
 }
 if (top > LM_RECT_ROWS || height > LM_RECT_ROWS - top) {
  memset(s->unsafe[atlas], 1, LM_RECT_ROWS);
  return;
 }
 memset(&s->unsafe[atlas][top], 1, height);
}

/* A full 128-wide strip upload rewrites every column of rows [top, top+height):
 * those rows now match the CPU atlas and are safe. Out-of-range bands ignored. */
static void lm_rect_safety_full_strip(lm_rect_row_safety *s,
 unsigned atlas, unsigned top, unsigned height)
{
 if (atlas >= LM_RECT_MAX_ATLASES) return;
 if (top > LM_RECT_ROWS || height > LM_RECT_ROWS - top) return;
 memset(&s->unsafe[atlas][top], 0, height);
}

/* Narrow upload of rows [top, top+height) may skip the side columns only if
 * no row of the band carries an unaccounted write since the last full upload.
 * Returns 1 when narrowing is allowed, 0 when the caller must fall back to the
 * original full strip. A zero-height band, an unknown atlas, or a band past the
 * row count => 0 (fall back). */
static int lm_rect_safety_narrow_ok(const lm_rect_row_safety *s,
 unsigned atlas, unsigned top, unsigned height)
{
 if (height == 0) return 0;
 if (atlas >= LM_RECT_MAX_ATLASES) return 0;
 if (top > LM_RECT_ROWS || height > LM_RECT_ROWS - top) return 0;
 for (unsigned r = top; r < top + height; r++)
  if (s->unsafe[atlas][r]) return 0;
 return 1;
}
