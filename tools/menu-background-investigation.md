# CS 1.6 startup background investigation

## Evidence from installed GameUI

Inspected `valve/cl_dlls/gameui.dylib` from the installed Half-Life directory with `xcrun llvm-objdump --macho --disassemble --symbolize-operands`.

- `_CBasePanel::ApplySchemeSettings(IScheme*)` is at guest image offset `0x195c0`. It loads a layout file, then iterates parsed entries in 0x18-byte records. The layout parser branch compares the token against `scaled` at `0x19777`; the existing hook maps `fit` to that accepted token.
- `_CBasePanel::DrawBackgroundImage()` is at `0x19390`. It calls `Panel::GetSize` at `0x193ad`, surface `GetScreenSize` via vtable offset `0x84` at `0x193ca`, then calculates `screenWidth / panelWidth` and `screenHeight / panelHeight` using x87 at `0x193d0-0x193fd`.
- Per layout entry it computes rounded tile coordinates/sizes with `ceilf` using those ratios. The final surface `DrawTexturedRect` call is through vtable offset `0x78` at `0x19594`, with x/y/width/height in stack arguments. This is the lowest-noise measurement point: log screen dimensions, panel size, entry fields, scaled draw rectangle, and background state at that call. Compare first startup frames with the final menu.
- `PaintBackground` at `0x19250` calls `DrawBackgroundImage` on its default path (`0x19369`). It uses its own background state switch and may take a solid-color branch first.

The images are consistent with either layout tile size/coordinate scaling or a screen-size value changing between startup and the menu. The disassembly does not establish which. Logging `GL_VIEWPORT` alone would not prove the VGUI coordinate size because `DrawBackgroundImage` explicitly queries VGUI `GetScreenSize`.

## Diagnostic patch plan

Add an opt-in hook in `patches/goldsrc_gameui.c` (for example `MAC32_MENU_BG_TRACE=1`) around `DrawTexturedRect` call site `0x19594`, guarded by exact callsite signature and the existing GameUI SHA. Before forwarding, report:

1. `Panel::GetSize` results from `0x193ad` (panel width/height).
2. VGUI `GetScreenSize` outputs from `0x193ca` (screen width/height).
3. Current tile entry fields from `this + 0x74` buffer with stride `0x18`, count at `this + 0x80`; identify source fields by following setup at `ApplySchemeSettings` entries around `0x19900`.
4. Final DrawTexturedRect x/y/w/h arguments at `0x19594`.
5. Optionally query GL viewport once per transition for comparison, but do not assume it should match VGUI logical screen dimensions.

Use a bounded log (first several calls per panel and then only changes) to avoid frame-rate distortion. No rendering state should be changed. A follow-up should compare startup, server-starting, and final-menu values before changing layout or screen scaling.

## Xash3D comparison

Xash3D FWGS `mainui_cpp` is a separate C++ main-menu toolkit; its background path is not the same `CBasePanel` VGUI code used by this CS binary. It is not a suitable direct implementation reference for this bug.
