# Installed GoldSrc lightmap dirty rectangle

Installed `hw.dylib` SHA-256: `df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a`. Addresses below are unslid i386 addresses from `otool -tvV`.

`R_ReUploadLightmap` at 0xd7560 indexes 16-byte entries by surface lightmap index at surface+0x38. Fields are four 32-bit integers: left +0, top +4, width +8, height +12. Surface lightmap x and y are at +0x1c and +0x20; signed 16-bit extents at +0x18 and +0x1a yield dimensions `(extent >> 4) + 1`.

At 0xd7594–0xd75bd the top is lowered to surface y if needed, extending existing nonzero height by the difference. At 0xd75c2–0xd7609 the same operation lowers left to surface x, extending existing nonzero width. At 0xd7614–0xd7639 width is extended if the surface right edge exceeds the current right edge; 0xd763d–0xd765d does the same for bottom and height. These are integer operations, not x87 operations. At 0xd7664–0xd7694 the engine rebuilds the surface at atlas base + `(index*16384 + y*128 + x)*bytes_per_texel`, passing row stride `128*bytes_per_texel` to `R_BuildLightMap`.

At 0xd6747–0xd67bb `R_DrawSequentialPoly` uploads x=0, y=top, width=128, height=height, with source base + `(index*128+top)*bytes_per_texel*128`. It then resets left/top to 128 and width/height to zero. A candidate may use left and width, add `left*bytes_per_texel` to the source, and set `GL_UNPACK_ROW_LENGTH=128`, but must preserve all existing pixel transfer semantics and restore prior state. The original full strip can refresh side columns changed by some other path; dirty-rectangle union alone does not prove equivalence. Compare complete GPU texture contents against baseline at runtime, accounting for context, texture lifetime, overlapping writes and unpack state, before enabling.
