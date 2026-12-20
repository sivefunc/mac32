# Lightmap dirty-rect invariants — static write-path enumeration

Installed `hw.dylib` SHA-256: `df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a`.
Addresses are unslid i386 from `otool -tvV`. Reference algorithm cross-checked against
Xash3D FWGS `5c0b95ca825d4aec0facf64828c47f5e5ac95249` (`ref/gl/gl_rsurf.c`, GPLv3 —
consulted for structure only, no code copied).

## The rect mechanism

Per-surface 16-byte dirty rect, indexed by `surface+0x38` (lightmap index):
`left +0, top +4, width +8, height +12`. Empty state is `left=top=0x80, width=height=0`.

- **`R_ReUploadLightmap` (0xd7560)** — the ONLY rect writer. On requeue it:
  - sets a per-index dirty flag (`movl $0x1, (%ecx,%eax,4)` via `0xb0072`, 0xd757e),
  - lowers `top` to `surface+0x20` extending nonzero height (0xd7594–0xd75bd),
  - lowers `left` to `surface+0x1c` extending nonzero width (0xd75c2–0xd7609),
  - extends `width`/`height` to the surface right/bottom edge using
    `(extent@0x18 >> 4)+1` / `(extent@0x1a >> 4)+1` (0xd7614–0xd765d),
  - then calls `R_BuildLightMap` with the atlas destination (0xd7694).
- **`R_DrawSequentialPoly` (upload site 0xd6747–0xd67bb)** uploads the full 128-wide
  strip `xoff=0, yoff=top, width=128, height=height`, then resets
  `left=top=0x80, width=height=0` (0xd67bd–0xd67d4).

## CPU atlas writers (all `R_BuildLightMap` call sites)

| Caller | Rect state at write time |
|---|---|
| `R_ReUploadLightmap` 0xd7694 | rect extended to full surface extent **immediately before** the write |
| `R_DrawSequentialPoly` 0xd6310 | calls `R_ReUploadLightmap` first (which extends rect, then writes) |
| `R_DrawWorld` 0xd9103 | calls `R_ReUploadLightmap` per surface |
| `R_ReUploadLightmaps` 0xd7743 | calls `R_ReUploadLightmap` per surface (full requeue loop) |
| `R_RenderBrushPoly` 0xd8256 | sets dirty flag (`0xaf592`) but does **NOT** extend the rect before `R_BuildLightMap` |
| `_GL_CreateSurfaceLightmap` 0xd9a6f | stores lightmap index at `0x38`, calls `R_BuildLightMap` directly — **no rect extension** |

`R_BuildLightMap` itself writes only `[0, smax) × [0, tmax)` texels of the destination
(extents from `surface+0x18/0x1a`, identical formula to Xash3D's `smax/tmax`), so each
write stays inside the surface's own atlas block.

## The invariant — and its exact gap

**Proven:** every write via `R_ReUploadLightmap` is covered, because the rect is extended
to the full surface extent in the same call, immediately before the write, and the rect
is not reset until the next `R_DrawSequentialPoly` upload consumes it.

**Gap (exact symbols):** `R_RenderBrushPoly` (0xd8256) and `_GL_CreateSurfaceLightmap`
(0xd9a6f) call `R_BuildLightMap` **without** extending the rect first. They set the
per-index dirty flag (`0xaf592` / `0xb0072` array) but leave the rect stale. If the rect
is empty (post-reset) or smaller than the surface extent when these run, the CPU writes
atlas bytes the rect does not describe. A subsequent narrow upload of that rect would
skip side columns whose CPU bytes changed through these paths — the full strip upload
would have refreshed them; the narrow one would not.

This is precisely the caveat in `lightmap-upload-analysis.md`: *"The original full strip
can refresh side columns changed by some other path; dirty-rectangle union alone does not
prove equivalence."* The two callers above are those other paths.

## Consequence for the readback-free candidate

A fast (no-readback) narrow upload is **not provably correct** on the installed binary
until one of:

1. `R_RenderBrushPoly` / `_GL_CreateSurfaceLightmap` are shown to always run only when
   the rect already covers the surface (needs dynamic evidence or a proof that these
   paths imply a prior `R_ReUploadLightmap`), or
2. the rect is extended at those two call sites (engine patch — out of scope here), or
3. the readback side-column check remains as the runtime safety net (current mode).

Until then, the readback mode is the correctness proof; the narrow upload is only safe
when the side columns are verified equal at runtime. No performance claim is made for
the readback mode — the readback is the expensive diagnostic that makes the narrow
upload *correct*, not fast.

## Verified applicability (runtime, 3 demos, offset 10s/20s)

`MAC32_LIGHTMAP_RECT=1` diagnostic build; per-parent direction, diagnostics stopped here.

| Demo | calls | eligible | narrowed | side-diff | guard | strip-checked | strip-mismatch |
|---|---|---|---|---|---|---|---|
| rec_1 | 1686+ | 1686+ | 1682+ | 0 | 4 | 32 | 0 |
| rec_2 | 5057 | 5057 | 5057 | 0 | 0 | 32 | 0 |
| rec_3 | 6582 | 6582 | 6582 | 0 | 0 | 32 | 0 |

Every eligible call narrowed; the full 128-wide band (sides AND dirty columns) matched
the source on all 32 post-upload verifies per demo. The pre-existing pending `0x501`
(GL_INVALID_VALUE) is consumed before querying and is not caused by the guard's queries
(`err=0` after the query sequence, `pass`).

## Hybrid experiment rejected

The readback-seeded row-safety candidate was compared with the original path
using the same signed engine, normal-speed rec_2 playback, a 10-second offset,
and complete 20-second windows, in ABBA order. The original path measured
128.75 and 129.74 FPS, p95 11.531 and 11.238 ms, p99 16.065 and 16.045 ms,
and 302 and 307 frames over 10 ms. The candidate measured 78.53 and 78.71 FPS,
p95 22.781 and 22.766 ms, p99 37.809 and 37.497 ms, and 1142 and 1133 frames
over 10 ms. It is removed; no performance gain was demonstrated. A separate
instrumented run measured substantial watcher dispatch and upload-handler cost;
those measurements describe the rejected candidate, not the baseline engine.
