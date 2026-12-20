#import <Cocoa/Cocoa.h>
#import <OpenGL/gl.h>
#include "../patches/lightmap_rect.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#define N 128
#define B 4
int main(void) {
 @autoreleasepool {
  NSOpenGLPixelFormatAttribute attrs[]={NSOpenGLPFAColorSize,32,0};
  NSOpenGLPixelFormat *pf=[[NSOpenGLPixelFormat alloc] initWithAttributes:attrs];
  NSOpenGLContext *ctx=[[NSOpenGLContext alloc] initWithFormat:pf shareContext:nil];
  if (!ctx) return 2;
  [ctx makeCurrentContext];
  GLuint t[2]; glGenTextures(2,t);
  unsigned char *src=calloc(N*N,B), *a=malloc(N*N*B), *b=malloc(N*N*B);
  if(!src||!a||!b)return 2;
  const int rects[][4]={{0,0,1,1},{127,127,1,1},{3,8,64,5},{0,30,128,40},{80,32,48,70},{5,40,90,25}};
  const GLenum formats[]={GL_RGBA,GL_BGRA};
  for(size_t f=0;f<2;f++) {
   GLenum fmt=formats[f]; memset(src,0,N*N*B);
   for(int i=0;i<2;i++){ glBindTexture(GL_TEXTURE_2D,t[i]); glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,N,N,0,fmt,GL_UNSIGNED_BYTE,src); }
   for(size_t k=0;k<sizeof(rects)/sizeof(rects[0]);k++) {
    int x=rects[k][0],y=rects[k][1],w=rects[k][2],h=rects[k][3];
    for(int row=y;row<y+h;row++) for(int col=x;col<x+w;col++) for(int c=0;c<B;c++) src[(row*N+col)*B+c]=(unsigned char)(k*31+row+col+c);
    glBindTexture(GL_TEXTURE_2D,t[0]); glTexSubImage2D(GL_TEXTURE_2D,0,0,y,N,h,fmt,GL_UNSIGNED_BYTE,src+y*N*B);
    glBindTexture(GL_TEXTURE_2D,t[1]); glPixelStorei(GL_UNPACK_ROW_LENGTH,N); glTexSubImage2D(GL_TEXTURE_2D,0,x,y,w,h,fmt,GL_UNSIGNED_BYTE,src+(y*N+x)*B); glPixelStorei(GL_UNPACK_ROW_LENGTH,0);
    glGetTexImage(GL_TEXTURE_2D,0,fmt,GL_UNSIGNED_BYTE,b); glBindTexture(GL_TEXTURE_2D,t[0]); glGetTexImage(GL_TEXTURE_2D,0,fmt,GL_UNSIGNED_BYTE,a);
    if(glGetError()!=GL_NO_ERROR || memcmp(a,b,N*N*B)){fprintf(stderr,"rect parity failed format=%x rect=%zu\n",fmt,k);return 1;}
    if(!lm_rect_sides_equal(a,src,x,w,N)){fprintf(stderr,"side-column positive failed\n");return 1;}
    if(x>0 || x+w<N) {
     int side=(x+w<N)?x+w:x-1;
     a[((size_t)y*N+side)*B]^=1;
     if(lm_rect_sides_equal(a,src,x,w,N)){fprintf(stderr,"side-column negative failed\n");return 1;}
    }
   }
  }
  // Callshape guard: the exact strip-upload shape plus the dirty-rect bounds.
  if (!lm_rect_callshape_ok(0xde1, 0, 0, 128, 0x1908, 0x1401, 3, 64) ||
      !lm_rect_callshape_ok(0xde1, 0, 0, 128, 0x80e1, 0x1401, 0, 128) ||
       lm_rect_callshape_ok(0xde1, 0, 0, 64, 0x1908, 0x1401, 3, 64) ||
       lm_rect_callshape_ok(0xde1, 1, 0, 128, 0x1908, 0x1401, 3, 64) ||
       lm_rect_callshape_ok(0xde1, 0, 8, 128, 0x1908, 0x1401, 3, 64) ||
       lm_rect_callshape_ok(0xde1, 0, 0, 128, 0x8001, 0x1401, 3, 64) ||
       lm_rect_callshape_ok(0xde1, 0, 0, 128, 0x1908, 0x1400, 3, 64) ||
       lm_rect_callshape_ok(0xde1, 0, 0, 128, 0x1908, 0x1401, 128, 1) ||
       lm_rect_callshape_ok(0xde1, 0, 0, 128, 0x1908, 0x1401, 3, 0) ||
       lm_rect_callshape_ok(0xde1, 0, 0, 128, 0x1908, 0x1401, 100, 29)) {
    fprintf(stderr, "callshape guard failed\n"); return 1;
  }
  // Transfer-guard fallbacks: every nondefault parameter must fail with its
  // named condition; the all-identity state must pass. This is the same pure
  // evaluator the patch uses (lm_rect_transfer_fail in lightmap_rect.h), so
  // the fallback logic is covered without a live GL context per state.
  lm_rect_transfer_state s;
  memset(&s, 0, sizeof s);
  s.have_unpack = 1; s.unpack[7] = 4;   // UNPACK_ALIGNMENT defaults to 4
  s.have_pbo = 1;
  s.scale[0] = s.scale[1] = s.scale[2] = s.scale[3] = 1.0f;
  s.internal = 0x8058;                  // GL_RGBA8
  s.w = 128; s.h = 128;
  s.rs = s.gs = s.bs = s.as_ = 8;
  if (lm_rect_transfer_fail(&s)) { fprintf(stderr, "transfer identity state failed\n"); return 1; }
#define EXPECT_TRANSFER_FAIL(setstmt, want) do { \
   lm_rect_transfer_state ts = s; setstmt; \
   const char *f_ = lm_rect_transfer_fail(&ts); \
   if (!f_ || strcmp(f_, want)) { \
    fprintf(stderr, "transfer fallback failed: %s -> %s\n", #setstmt, f_ ? f_ : "pass"); return 1; \
   } \
  } while (0)
  EXPECT_TRANSFER_FAIL((ts.unpack[0] = 4), "unpack");           // UNPACK_ROW_LENGTH
  EXPECT_TRANSFER_FAIL((ts.unpack[1] = 1), "unpack");           // UNPACK_SKIP_ROWS
  EXPECT_TRANSFER_FAIL((ts.unpack[7] = 8), "unpack");           // ALIGNMENT > 4
  EXPECT_TRANSFER_FAIL((ts.pbo = 1), "pbo");
  EXPECT_TRANSFER_FAIL((ts.map_color = 1), "map-color/stencil");
  EXPECT_TRANSFER_FAIL((ts.map_stencil = 1), "map-color/stencil");
  EXPECT_TRANSFER_FAIL((ts.scale[2] = 2.0f), "scale/bias");
  EXPECT_TRANSFER_FAIL((ts.bias[0] = 0.5f), "scale/bias");
  EXPECT_TRANSFER_FAIL((ts.internal = 0x1908), "internal-format"); // GL_RGBA, not RGBA8
  EXPECT_TRANSFER_FAIL((ts.w = 64), "dimensions");
  EXPECT_TRANSFER_FAIL((ts.h = 0), "dimensions");
  EXPECT_TRANSFER_FAIL((ts.h = 4097), "dimensions");
  EXPECT_TRANSFER_FAIL((ts.rs = 4), "component-size");
  EXPECT_TRANSFER_FAIL((ts.as_ = 0), "component-size");
  EXPECT_TRANSFER_FAIL((ts.err = 0x502), "glGetError");
  // State that cannot be queried must not block the upload.
  { lm_rect_transfer_state ts = s; ts.have_unpack = 0; ts.have_pbo = 0;
    if (lm_rect_transfer_fail(&ts)) { fprintf(stderr, "unqueryable-state fallback failed\n"); return 1; } }
  // Readback band bounds: the dirty band must lie inside the buffer.
  if (!lm_rect_band_fits(128, 0, 75) || !lm_rect_band_fits(128, 100, 28) ||
      lm_rect_band_fits(128, 100, 29) || lm_rect_band_fits(128, 129, 0) ||
      lm_rect_band_fits(0, 0, 5)) { fprintf(stderr, "band fits failed\n"); return 1; }
  // Row-safety metadata: conservative init, unaccounted-write marking,
  // full-strip clearing, and the narrow gate. Same helpers the patch uses.
  {
   lm_rect_row_safety rs;
   lm_rect_safety_init(&rs);
   // Initial state is all-unsafe: narrow must fall back everywhere.
   if (lm_rect_safety_narrow_ok(&rs, 0, 0, 128)) { fprintf(stderr, "safety init not conservative\n"); return 1; }
   // Full strip over the whole block restores it to safe; narrow then allowed.
   lm_rect_safety_full_strip(&rs, 0, 0, 128);
   if (!lm_rect_safety_narrow_ok(&rs, 0, 0, 128)) { fprintf(stderr, "full strip did not clear\n"); return 1; }
   // A zero-height band must fall back (degenerate narrow).
   if (lm_rect_safety_narrow_ok(&rs, 0, 0, 0)) { fprintf(stderr, "zero-height narrow allowed\n"); return 1; }
   // A direct (unaccounted) write to one row makes that row unsafe: a narrow
   // band covering it must fall back, while a band avoiding it stays allowed.
   lm_rect_safety_mark_unaccounted(&rs, 0, 40, 8);   // rows 40..47
   if (lm_rect_safety_narrow_ok(&rs, 0, 38, 4)) { fprintf(stderr, "unaccounted write not caught (band above)\n"); return 1; }
   if (!lm_rect_safety_narrow_ok(&rs, 0, 30, 10)) { fprintf(stderr, "clean band wrongly blocked\n"); return 1; }
   if (lm_rect_safety_narrow_ok(&rs, 0, 40, 8)) { fprintf(stderr, "unaccounted write not caught (band over)\n"); return 1; }
   // Full strip over the dirty band clears it again.
   lm_rect_safety_full_strip(&rs, 0, 40, 8);
   if (!lm_rect_safety_narrow_ok(&rs, 0, 40, 8)) { fprintf(stderr, "full strip did not clear dirty band\n"); return 1; }
   // An unattributable band on a KNOWN atlas invalidates the WHOLE atlas, not
   // just the invalid band: a previously-safe row outside the band must now
   // block narrowing too.
   lm_rect_safety_mark_unaccounted(&rs, 0, 121, 8);  // 121+8 > 128: invalid band
   if (lm_rect_safety_narrow_ok(&rs, 0, 0, 128)) { fprintf(stderr, "invalid band did not invalidate whole atlas\n"); return 1; }
   if (lm_rect_safety_narrow_ok(&rs, 0, 0, 8)) { fprintf(stderr, "invalid band did not invalidate whole atlas (clean band)\n"); return 1; }
   // Restore atlas 0 only; atlas 1 must be unaffected by atlas-0 invalidation.
   lm_rect_safety_full_strip(&rs, 0, 0, 128);
   if (!lm_rect_safety_narrow_ok(&rs, 0, 0, 128)) { fprintf(stderr, "atlas 0 not restored\n"); return 1; }
   if (lm_rect_safety_narrow_ok(&rs, 1, 0, 128)) { fprintf(stderr, "atlas 1 wrongly safe (never uploaded)\n"); return 1; }
   // An unattributable write with an UNKNOWN atlas index invalidates ALL
   // atlases: after making atlas 1 safe, an oob-atlas mark must block it too.
   lm_rect_safety_full_strip(&rs, 1, 0, 128);
   if (!lm_rect_safety_narrow_ok(&rs, 1, 0, 128)) { fprintf(stderr, "atlas 1 not safe before oob mark\n"); return 1; }
   lm_rect_safety_mark_unaccounted(&rs, LM_RECT_MAX_ATLASES, 0, 8);  // oob atlas
   if (lm_rect_safety_narrow_ok(&rs, 0, 0, 128)) { fprintf(stderr, "oob atlas did not invalidate all (atlas 0)\n"); return 1; }
   if (lm_rect_safety_narrow_ok(&rs, 1, 0, 128)) { fprintf(stderr, "oob atlas did not invalidate all (atlas 1)\n"); return 1; }
   // An invalid band on a FULL strip is ignored (no clear happened, so rows
   // stay unsafe) — conservative, not a corruption.
   lm_rect_safety_init(&rs);
   lm_rect_safety_full_strip(&rs, 0, 121, 8);        // invalid band, ignored
   if (lm_rect_safety_narrow_ok(&rs, 0, 0, 128)) { fprintf(stderr, "invalid full-strip band cleared state\n"); return 1; }
   // Bounds on the narrow gate: out-of-range atlas and bands past the row
   // count => fallback.
   lm_rect_safety_init(&rs);
   lm_rect_safety_full_strip(&rs, 0, 0, 128);
   if (lm_rect_safety_narrow_ok(&rs, LM_RECT_MAX_ATLASES, 0, 8)) { fprintf(stderr, "oob atlas narrow allowed\n"); return 1; }
   if (lm_rect_safety_narrow_ok(&rs, 0, 121, 8)) { fprintf(stderr, "oob band narrow allowed\n"); return 1; }
   if (lm_rect_safety_narrow_ok(&rs, 0, 128, 1)) { fprintf(stderr, "oob band start narrow allowed\n"); return 1; }
   // Out-of-range full-strip ops must not corrupt other atlases.
   lm_rect_safety_full_strip(&rs, LM_RECT_MAX_ATLASES, 0, 8);
   lm_rect_safety_full_strip(&rs, 0, 129, 0);
   if (!lm_rect_safety_narrow_ok(&rs, 0, 0, 128)) { fprintf(stderr, "oob full-strip op corrupted state\n"); return 1; }
  }
  puts("lightmap rectangle parity passed (RGBA/BGRA, edges, overlap, side-column check, callshape guard, transfer fallbacks, band bounds, row safety)"); return 0;
 }
}
