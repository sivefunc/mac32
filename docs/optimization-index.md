# CS 1.6 optimization index

## Goal

Preserve original gameplay, visuals, effects, input, and networking while achieving consistently below 10 ms frame times, including firefights. Continue improving beyond that threshold. Small reproducible gains count. Steam server compatibility matters. VAC safety has not been established, and anti-cheat bypass is outside this work.

## Engine references

Use [Xash3D FWGS upstream](https://github.com/FWGS/xash3d-fwgs) as a primary source reference when understanding GoldSrc rendering, lightmaps, dynamic lights, particles, BSP traversal, studio models, and engine state. Consult relevant upstream routines before repeatedly reconstructing an algorithm solely from disassembly.

A shallow local clone is available at `/Users/vakesz/projects/references/xash3d-fwgs`. Search it with `rg` and record its current commit when citing implementation details. It is a reference checkout outside the Mac32 repository.

Confirm differences against the installed Steam engine and its disassembly. Similar source does not establish identical layouts, side effects, texture lifetime, or update order. Review licensing before reusing implementation code.

## Verification

Use normal-speed playback of the user's cstrike demos, including all three dHb recordings, plus live movement and firing. No timedemos. Serialize game launches and preserve configs. Report p95, p99, and the share of frames above 10 ms alongside FPS. Verify rendering and state equivalence. Keep proven improvements automatic and commit logical batches.

## Delegation

The parent orchestrates and reviews. OpenCode Qwen4 Strix is authorized. Codex delegates must use Luna or Terra. Check progress approximately every five minutes and help resolve blockers. Continue through experiments until the goal is met or a concrete blocker requires user input.
