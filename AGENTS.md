# Mac32 working guide

## Environment

This machine runs macOS with zsh. Write shell commands for zsh and install dependencies with Homebrew. Search source with `rg`.

## Current goal

Deliver enjoyable, faithful Counter-Strike 1.6 gameplay on macOS, with consistently below 10 ms frame times including firefights. Continue optimizing further when possible. Small reproducible gains count. Preserve original gameplay, visuals, effects, input, and networking.

Steam server compatibility matters. VAC safety has not been established. Do not bypass anti-cheat or claim compatibility based only on a successful launch.

## Source references

Use Xash3D FWGS to understand GoldSrc algorithms before repeatedly reconstructing them from assembly. Local reference checkout is `/Users/vakesz/projects/references/xash3d-fwgs`, upstream is https://github.com/FWGS/xash3d-fwgs. Record the reference commit when citing implementation details. Confirm exact installed engine behavior, layouts, and side effects independently. Check licensing before reusing code.

## Delegation and persistence

The parent orchestrates and reviews. Prefer inexpensive implementation agents. OpenCode Qwen4 Strix is authorized. Use only Luna or Terra for Codex delegates. Assign separate file ownership and serialize builds and game launches when sharing this checkout. Only the parent assigns the next game slot.

Check progress approximately every five minutes using supported orchestration messages and notifications. Help resolve blockers. Continue beyond a single experiment. Honor an explicit user pause immediately and stop scheduled supervision while paused.

## Verification

Use normal-speed playback through `tools/benchmark-cs16-replay.py` and live movement, jumping, and repeated firing through the live test tools. No timedemos. Test multiple recordings in the installed `cstrike` directory, including `dHb_gg_rec_1.dem`, `dHb_gg_rec_2.dem`, and `dHb_gg_rec_3.dem`. Short local recordings need shorter measurement windows.

Confirm playback and complete frame-data coverage. Preserve and restore game configs around tests. Leave Godot running. Measure unprofiled performance separately from intrusive tracing or capture. Report p95, p99, and the share above 10 ms alongside FPS. Discard overlapping game runs and contaminated measurements.

Prove rendering and state equivalence before enabling changes. Hash equality alone does not establish byte equality or current GPU texture contents. Account for texture identity, overlapping writes, resource lifetime, context, and pixel transfer state when optimizing uploads.

Keep validated improvements automatic. Remove failed experiments and unnecessary final flags. Commit changes in logical batches. Do not install unfinished work merely because it compiles.

## Build and installation

Use `make app` and the relevant parity tests. Avoid `make -B app` on this machine because the current toolchain cannot rebuild i386 guest libraries. Reuse the existing guest libraries and disclose that choice when reporting an installation.

Run signed GL and guest selftests. Back up `/Applications/Mac32.app` before replacement, install the tested bundle, verify its code signature and binary identity, and confirm the desktop CS launcher resolves to it. Do not replace only the executable and leave the bundle unsigned.

## Instruction files

`AGENTS.md` is the canonical guide. Alternate agent instruction filenames and `docs/optimization-index.md` are symlinks to this file. Edit this file to update shared instructions.
