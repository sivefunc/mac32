// Translate x87 code of 32-bit guest functions to scalar SSE2 at load time.
// Rosetta 2 emulates x87 in software (20 ns or more per instruction); SSE2
// becomes plain arm64 floating point. Doubles in xmm registers round exactly as
// x87 does at 53-bit precision, but not as it does at 64-bit precision, the
// Mac default.
#pragma once
#include "mac32.h"

struct x87sse_result {
	g32 entry;		// the translated copy, guarded: runs the original at any other control word
	uint32_t insns, x87;	// guest instructions translated, and how many were x87
	uint32_t bytes;		// emitted code
	const char *fail;	// why not, if refused
	g32 fail_at;		// the guest instruction at fault
	uint32_t checks;	// exact copies: places where x87 may have to step in
};

// Emit a translated copy of the size-byte function at fn; installs nothing.
// 0 if any instruction or stack depth in it is not fully understood.
int x87sse_translate(g32 fn, uint32_t size, struct x87sse_result *r);
// The same, but the copy also runs at 64-bit precision (control word & 0xf3f ==
// 0x33f). There the results are NOT equal to the original's: every operation
// rounds to 53 bits instead of 64. Only for code where that cannot matter.
// Calls to functions translated earlier this way go straight to their copies,
// installed or not; for that, a function without x87 code is accepted too.
int x87sse_translate_extended(g32 fn, uint32_t size, struct x87sse_result *r);
// A copy whose every result is the original's to the last bit, at 64-bit precision.
// It computes in double and checks; what is not certain x87 does as before (see
// x87exact.h). entries: offsets where other code may enter the function, with an
// empty x87 stack; at gets their places in the copy.
// Such a copy keeps values at fixed addresses: only for code that one thread runs.
int x87sse_translate_exact(g32 fn, uint32_t size, const uint32_t *entries, int nentries, g32 *at, struct x87sse_result *r);
// Overwrite fn's first 5 bytes with a jump to entry. fn must be writable and
// must still hold the bytes that were translated.
int x87sse_install(g32 fn, g32 entry);
// The entry of the extended copy made of the function at fn, or 0.
g32 x87sse_copy(g32 fn);
