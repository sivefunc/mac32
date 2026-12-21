// patches/goldsrc_copies.c may not change one bit. Every run it lists is run as
// shipped and as converted, from the same registers and memory: all registers,
// all of memory and the x87 state must come out the same. Then the one thing
// that differs, how a float is copied, is checked on every special value and
// millions of others.
//
//   mac32-test-goldsrc-copies <Half-Life folder> [tries per run]
#define main render_main
#include "test-x87-render.c"
#undef main
#include "../patches/goldsrc_copies.c"

#include <signal.h>

// The memory a run sees: every byte is 0x10..0x27, so every word read from it,
// aligned or not, and the sum of two such words, is again an address in it. Pages appear when first touched,
// filled from their address and the try's seed, so both versions see the same.
enum { SPACE = 0x10000000, SPACE_SIZE = 0x40000000, VALUES = 1 << 22, SCRATCH_SIZE = 0x1000, VALUE_SPACE = 0x08000000 };
static uint64_t page_seed;
static g32 touched[4096];
static unsigned ntouched;
static void reset(uint64_t seed)
{
	void *p = mmap(G2H(SPACE), SPACE_SIZE, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
	assert(p == G2H(SPACE));
	page_seed = seed, ntouched = 0;
}
static void on_fault(int sig, siginfo_t *info, void *context)
{
	(void)context;
	uintptr_t a = (uintptr_t)info->si_addr & ~(uintptr_t)4095;
	if (a < SPACE || a >= (uintptr_t)SPACE + SPACE_SIZE || ntouched == sizeof touched / sizeof *touched) {
		signal(sig, SIG_DFL);
		return;
	}
	mprotect((void *)a, 4096, PROT_READ | PROT_WRITE);
	uint64_t h = (a ^ page_seed) * 0x9e3779b97f4a7c15u;
	uint8_t *b = (uint8_t *)a;
	for (int i = 0; i < 4096; i++) h ^= h >> 29, h *= 0xbf58476d1ce4e5b9u, b[i] = (uint8_t)(0x10 + (h >> 40) % 0x18);
	touched[ntouched++] = (g32)a;
}
static uint32_t inside(void) { uint32_t v = 0; for (int i = 0; i < 4; i++) v |= (0x10 + below(0x18)) << 8 * i; return v; }

// enter: loads eax..esp from regs[0..7] and jumps to regs[8]; the code jumps to
// leave, which stores the registers to regs[9..16] and returns
static g32 enter, leave, saved, regs;
static void build(void)
{
	enter = low_pages(4096, 0), leave = enter + 0x100, saved = enter + 0x200, regs = enter + 0x300;
	uint8_t *o = G2H(enter);
	*o++ = 0x55, *o++ = 0x53, *o++ = 0x56, *o++ = 0x57;		// push ebp, ebx, esi, edi
	*o++ = 0x89, *o++ = 0x25, memcpy(o, &saved, 4), o += 4;		// mov %esp, saved
	static const uint8_t reg_of[8] = { 0, 1, 2, 3, 6, 7, 5, 4 };	// eax ecx edx ebx esi edi ebp esp
	for (int k = 7; k >= 0; k--) {
		g32 at = regs + 4 * (uint32_t)k;
		*o++ = 0x8b, *o++ = (uint8_t)(0x05 | reg_of[k] << 3), memcpy(o, &at, 4), o += 4;
	}
	g32 target = regs + 32;
	*o++ = 0xff, *o++ = 0x25, memcpy(o, &target, 4), o += 4;	// jmp *regs[8]
	o = G2H(leave);
	for (int k = 0; k < 8; k++) {
		g32 at = regs + 36 + 4 * (uint32_t)k;
		*o++ = 0x89, *o++ = (uint8_t)(0x05 | reg_of[k] << 3), memcpy(o, &at, 4), o += 4;
	}
	*o++ = 0x8b, *o++ = 0x25, memcpy(o, &saved, 4), o += 4;	// mov saved, %esp
	*o++ = 0x5f, *o++ = 0x5e, *o++ = 0x5b, *o++ = 0x5d, *o++ = 0xc3;
}

static uint64_t hash(uint64_t h, const void *p, size_t n)
{
	const uint64_t *w = p;
	for (size_t i = 0; i < n / 8; i++) h = (h ^ w[i]) * 0x100000001b3u;
	return h;
}

// The registers a run uses as an index: they get small values, not pointers
static unsigned indexes(const uint8_t *p, uint32_t size)
{
	unsigned used = 0;
	for (uint32_t i = 0; i < size;) {
		const uint8_t *q = p + i;
		if (q[0] == 0xa1 || q[0] == 0xa3 || (q[0] >= 0xb8 && q[0] <= 0xbf)) { i += 5; continue; }
		unsigned m = q[1], n = operand(q + 1);
		if (m >> 6 != 3 && (m & 7) == 4 && ((q[2] >> 3) & 7) != 4) used |= 1u << ((q[2] >> 3) & 7);
		i += 1 + (n ? n : 1) + (q[0] == 0xc7 ? 4 : 0);
	}
	return used;
}

// Runs code from the same start; returns a hash of the registers, the memory it touched and the x87 tags
static uint64_t once(g32 code, uint64_t seed, unsigned small)
{
	reset(seed);
	rng = seed;
	for (int k = 0; k < 8; k++) U(regs)[k] = inside();
	static const uint8_t slot[8] = { 0, 1, 2, 3, 7, 6, 4, 5 };	// encoding -> eax ecx edx ebx esp ebp esi edi
	for (int r = 0; r < 8; r++) if (small >> r & 1) U(regs)[slot[r]] = below(256) * 4;
	U(regs)[8] = code;
	run(enter, 0, NULL, NULL);
	uint8_t x87[108];
	__asm__ volatile("fnsave %0\n frstor %0" : "=m"(x87));
	uint64_t h = hash(1, G2H(regs + 36), 32);
	h = hash(h, x87 + 8, 4);
	for (unsigned i = 0; i < ntouched; i++) h = hash(h ^ touched[i], G2H(touched[i]), 4096);
	return h;
}
// flds/fstps against the conversion's three instructions over many values
static unsigned values_differ(void)
{
	g32 in = VALUE_SPACE, x87out = VALUE_SPACE + 4 * VALUES, sseout = x87out + 4 * VALUES, loop = low_pages(4096, 0);
	static const uint32_t odd[] = { 0, 0x80000000, 1, 0x80000001, 0x007fffff, 0x807fffff, 0x00800000, 0x7f7fffff, 0x7f800000, 0xff800000,
				       0x7f800001, 0x7fbfffff, 0x7fc00000, 0x7fffffff, 0xff800001, 0xffbfffff, 0xffc00000, 0xffffffff, 0x3f800000 };
	rng = 5;
	for (uint32_t i = 0; i < VALUES; i++) U(in)[i] = i < sizeof odd / 4 ? odd[i] : i < 1 << 20 ? (rnd() & 0xff8fffff) | (below(2) ? 0x7f800000 : 0) : rnd();
	// for (ecx = n; ecx; ecx--, esi += 4, edi += 4) copy
	uint8_t *o = G2H(loop);
	static const uint8_t head[] = { 0x56, 0x57, 0x8b, 0x74, 0x24, 0x0c, 0x8b, 0x7c, 0x24, 0x10, 0x8b, 0x4c, 0x24, 0x14 };
	static const uint8_t tail[] = { 0x83, 0xc6, 0x04, 0x83, 0xc7, 0x04, 0x49, 0x75, 0x00, 0x5f, 0x5e, 0xc3 };
	g32 starts[2];
	for (int k = 0; k < 2; k++) {
		starts[k] = H2G(o);
		memcpy(o, head, sizeof head), o += sizeof head;
		uint8_t *body = o;
		static const uint8_t x87_copy[] = { 0xd9, 0x06, 0xd9, 0x1f };			// flds (%esi); fstps (%edi)
		uint8_t converted[64];
		size_t n = k ? convert(x87_copy, sizeof x87_copy, converted) : sizeof x87_copy;
		memcpy(o, k ? converted : x87_copy, n), o += n;
		memcpy(o, tail, sizeof tail);
		o[8] = (uint8_t)(body - (o + 9));
		o += sizeof tail;
	}
	run(starts[0], 3, (uint32_t[]){ in, x87out, VALUES }, NULL);
	run(starts[1], 3, (uint32_t[]){ in, sseout, VALUES }, NULL);
	unsigned bad = 0;
	for (uint32_t i = 0; i < VALUES; i++) bad += U(x87out)[i] != U(sseout)[i];
	return bad;
}

static unsigned runs_differ(struct image *img, uint32_t known_at, const char *known, const struct run *list, size_t count, unsigned tries, unsigned *converted)
{
	size_t length;
	const uint8_t *file = macho_file_bytes(img, &length);
	(void)known, (void)known_at;
	g32 scratch = low_pages(2 * SCRATCH_SIZE, 0);
	unsigned bad = 0;
	*converted = 0;
	for (size_t k = 0; k < count; k++) {
		uint8_t *a = G2H(scratch), *b = G2H(scratch + SCRATCH_SIZE);
		memcpy(a, file + list[k].at, list[k].size);
		size_t n = convert(file + list[k].at, list[k].size, b);
		if (!n) continue;
		++*converted;
		uint32_t rel = leave - (scratch + list[k].size + 5);
		a[list[k].size] = 0xe9, memcpy(a + list[k].size + 1, &rel, 4);
		rel = leave - (scratch + SCRATCH_SIZE + (uint32_t)n + 5);
		b[n] = 0xe9, memcpy(b + n + 1, &rel, 4);
		unsigned small = indexes(file + list[k].at, list[k].size);
		for (unsigned t = 0; t < tries; t++) {
			uint64_t seed = (k * 131 + t + 1) * 0x9e3779b97f4a7c15u;
			if (once(scratch, seed, small) != once(scratch + SCRATCH_SIZE, seed, small)) { bad++; printf("run at %#x differs\n", list[k].at); break; }
		}
	}
	return bad;
}

int main(int argc, char **argv)
{
	if (argc < 2) return 2;
	unsigned tries = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 0) : 32;
	start_guest();
	void *free_space = mmap(G2H(VALUE_SPACE), SPACE + SPACE_SIZE - VALUE_SPACE, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
	assert(free_space == G2H(VALUE_SPACE));			// nothing of ours is there
	map(VALUE_SPACE, 3 * 4 * VALUES);
	stack_t alt = { .ss_sp = malloc(1 << 20), .ss_size = 1 << 20 };		// the run's %esp is no stack
	sigaltstack(&alt, NULL);
	struct sigaction act = { .sa_sigaction = on_fault, .sa_flags = SA_SIGINFO | SA_NODEFER | SA_ONSTACK };
	sigaction(SIGSEGV, &act, NULL), sigaction(SIGBUS, &act, NULL);
	load(&hw, argv[1], "hw.dylib");
	load(&cl, argv[1], "cstrike/cl_dlls/client.dylib");
	set_control_word(0x37f);
	build();
	unsigned engine_done, client_done;
	unsigned engine_bad = runs_differ(&hw, 0x892f0, "_CL_RunUsercmd", engine_runs, sizeof engine_runs / sizeof *engine_runs, tries, &engine_done);
	unsigned client_bad = runs_differ(&cl, 0x8fa20, "_PM_Move", client_runs, sizeof client_runs / sizeof *client_runs, tries, &client_done);
	unsigned values_bad = values_differ();
	printf("differ: engine runs %u of %u (%zu listed), client runs %u of %u (%zu listed), %u tries each; copied values %u of %u\n",
	       engine_bad, engine_done, sizeof engine_runs / sizeof *engine_runs, client_bad, client_done, sizeof client_runs / sizeof *client_runs, tries, values_bad, VALUES);
	int failed = engine_bad || client_bad || values_bad || engine_done != sizeof engine_runs / sizeof *engine_runs || client_done != sizeof client_runs / sizeof *client_runs;
	puts(failed ? "FAILED" : "Every result is identical.");
	return failed;
}
