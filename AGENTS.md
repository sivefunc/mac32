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

## Stay focused and deliver

- Start each assignment with one concrete outcome, the files you own, and the next verification command. Follow the parent's assigned interface and scope unless evidence shows a specific problem.
- Work in a short loop. Inspect the relevant code, state one testable hypothesis, make the smallest coherent edit, run the focused check, and inspect its result. Expand only when that result requires it.
- Aim for a concrete artifact within five minutes, such as a patch, compiler result, failing test, measurement, or specific blocker. Large changes can take longer. Send the parent an actual intermediate result rather than repeatedly describing intentions.
- Read each relevant source range once and retain concise notes. Re-read only after it changes or when a named missing detail matters. Search for an exact symbol or caller before reading another whole file.
- Limit an unresolved design choice to two plausible approaches. Choose the simplest approach that preserves correctness and test it. If an assigned approach has a concrete flaw, report the failure case and a narrow replacement.
- Do not repeatedly paraphrase the assignment, speculate about source locations, invent API availability, or cycle through the same options. Inspect the local source, headers, binary, or command output to resolve uncertainty.
- When blocked, immediately tell the parent the exact failed command or missing dependency, the observed result, what you tried, and the smallest help needed. Continue independent work. Do not silently wait for another agent's interface when a small stub or focused test can advance your part.
- Updates should state what changed, what was tested, the result, and the next action. Clearly distinguish plans, implemented code, and verified results. Avoid unsupported success claims.
- Finish an authorized implementation through verification and a logical commit. Do not end after a plan, one failed attempt, or one experiment while useful assigned work remains. Preserve working changes when paused.
- If a review finds a defect, provide the exact location, a concrete failure case, and the smallest correction. The parent assigns an owner and follows through to a test. Repeatedly reporting the same unresolved warning is not progress.
- The parent should narrow or reassign a stalled task after repeated checks show no artifact. Keep ownership explicit and avoid sending conflicting design changes while an agent is implementing an agreed approach.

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
