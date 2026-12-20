// Opt-in SSE2 billboard geometry and SSE3 particle color conversion for GoldSrc.
#include "../src/patches.h"
#include <string.h>

static int has_sse3(void)
{
#if defined(__x86_64__) || defined(__i386__)
	return __builtin_cpu_supports("sse3");
#else
	return 0;
#endif
}

struct site { uint32_t fistp, cw_start, cw_restore; uint8_t disp, slot, reg; };
static const struct site sites[] = {
	{ 0xe0019, 0xdfff4, 0xe001c, 0x8c, 0x50, 0x95 },
	{ 0xe0064, 0xe0041, 0xe0067, 0x90, 0x4e, 0x95 },
	{ 0xe00b0, 0xe008d, 0xe00b3, 0x94, 0x4c, 0x85 },
	{ 0xe00ec, 0xe00c9, 0xe00ef, 0x88, 0x4a, 0x85 },
};

/* Validate the full save/change/restore-CW sequence through FXCH. */
static int exact_setup(const uint8_t *p, uint8_t s, uint8_t r)
{
	static const uint8_t expected[] = {
		0xd9,0xbd,0,0xff,0xff,0xff, 0x66,0x8b,0,0,0xff,0xff,0xff,
		0x66,0xc7,0x85,0,0xff,0xff,0xff,0x7f,0x0c, 0xd9,0xad,0,0xff,0xff,0xff,
		0x66,0x89,0,0,0xff,0xff,0xff
	};
	uint8_t b[sizeof expected];
	memcpy(b, p, sizeof b);
	for (unsigned i = 0; i < sizeof b; i++) if (expected[i] && b[i] != expected[i]) return 0;
	return b[2] == s && b[8] == r && b[9] == s && b[16] == s &&
	       b[24] == s && b[30] == r && b[31] == s;
}

#if defined(__x86_64__)
#include <sys/mman.h>

/* ESP + 0x14 is unused by the draw calls. Check the current FP modes at
 * each block because the calls between them can change the environment.
 * Restore MXCSR before returning or replaying the x87 block.
 */
#define PARTICLE_FPU_SLOT "-0x164(%ebp)"
#define PARTICLE_FAST_GATE \
	"fnstcw " PARTICLE_FPU_SLOT "\n\t" \
	"movzwl " PARTICLE_FPU_SLOT ", %eax\n\t" \
	"and $0xe3f, %eax\n\t" \
	"cmp $0x23f, %eax\n\t" \
	"jne 8f\n\t" \
	"stmxcsr " PARTICLE_FPU_SLOT "\n\t" \
	"movl " PARTICLE_FPU_SLOT ", %eax\n\t" \
	"and $0xffc0, %eax\n\t" \
	"cmp $0x1f80, %eax\n\t" \
	"jne 8f\n\t"
#define PARTICLE_RESTORE_MXCSR "ldmxcsr " PARTICLE_FPU_SLOT "\n\t"
#define PARTICLE_RESUME(label) label "_resume:\n\t.byte 0xe9\n\t.long 0\n\t"
#define PARTICLE_FALLBACK "9:\n\t" PARTICLE_RESTORE_MXCSR "8:\n\t"

#define PARTICLE_LOAD_VEC3(address, reg) \
	"movss 8(" address "), " reg "\n\t" \
	"movlhps " reg ", " reg "\n\t" \
	"movlps (" address "), " reg "\n\t"

/* Each billboard offset is float*float + float. Its product is exact in
 * binary64. A binary64 sum can round differently from x87 when it lands on a
 * binary32 midpoint. Check the midpoint bits for XY and Z, and replay x87
 * for tiny or non-finite intermediate sums.
 */
#define PARTICLE_CORNER(label, axis, axis_z) \
	PARTICLE_FAST_GATE \
	"movss -0xcc(%ebp), %xmm0\n\t" \
	"cvtss2sd %xmm0, %xmm0\n\t" \
	"unpcklpd %xmm0, %xmm0\n\t" \
	"cvtps2pd " axis "(%ebp), %xmm1\n\t" \
	"cvtps2pd (%esi), %xmm2\n\t" \
	"mulpd %xmm0, %xmm1\n\t" \
	"addpd %xmm2, %xmm1\n\t" \
	"cvtss2sd " axis_z "(%ebp), %xmm3\n\t" \
	"cvtss2sd 8(%esi), %xmm4\n\t" \
	"mulsd %xmm0, %xmm3\n\t" \
	"addsd %xmm4, %xmm3\n\t" \
	"movaps %xmm1, %xmm2\n\t" \
	"shufps $0x88, %xmm3, %xmm2\n\t" \
	"pslld $3, %xmm2\n\t" \
	"mov $0x80000000, %eax\n\t" \
	"movd %eax, %xmm4\n\t" \
	"pshufd $0, %xmm4, %xmm4\n\t" \
	"pcmpeqd %xmm4, %xmm2\n\t" \
	"movmskps %xmm2, %eax\n\t" \
	"test $7, %al\n\t" \
	"jnz 9f\n\t" \
	"movaps %xmm1, %xmm2\n\t" \
	"shufps $0xdd, %xmm3, %xmm2\n\t" \
	"pslld $1, %xmm2\n\t" \
	"psrld $21, %xmm2\n\t" \
	"mov $897, %eax\n\t" \
	"movd %eax, %xmm4\n\t" \
	"pshufd $0, %xmm4, %xmm4\n\t" \
	"psubd %xmm4, %xmm2\n\t" \
	"psrld $8, %xmm2\n\t" \
	"pxor %xmm4, %xmm4\n\t" \
	"pcmpeqd %xmm4, %xmm2\n\t" \
	"movmskps %xmm2, %eax\n\t" \
	"and $7, %al\n\t" \
	"cmp $7, %al\n\t" \
	"jne 9f\n\t" \
	"cvtpd2ps %xmm1, %xmm1\n\t" \
	"cvtsd2ss %xmm3, %xmm3\n\t" \
	"movlps %xmm1, (%esp)\n\t" \
	"movss %xmm3, 8(%esp)\n\t" \
	PARTICLE_RESTORE_MXCSR \
	PARTICLE_RESUME(label) \
	PARTICLE_FALLBACK

extern const uint8_t particle_projection_start[], particle_projection_end[];
extern const uint8_t particle_projection_resume[], particle_projection_constants[];
extern const uint8_t particle_first_start[], particle_first_end[], particle_first_resume[];
extern const uint8_t particle_second_start[], particle_second_end[], particle_second_resume[];
__asm__(
	".text\n\t.code32\n\t"
	"_particle_projection_start:\n\t"
	PARTICLE_FAST_GATE
	"mov 0xa6553(%edi), %eax\n\t"
	"mov 0xa673f(%edi), %ecx\n\t"
	".byte 0xba\n\t"                  // mov edx, projected depth constants
	"_particle_projection_constants:\n\t"
	".long 0\n\t"
	PARTICLE_LOAD_VEC3("%esi", "%xmm0")
	PARTICLE_LOAD_VEC3("%eax", "%xmm1")
	PARTICLE_LOAD_VEC3("%ecx", "%xmm2")
	"movaps %xmm0, %xmm3\n\t"
	"movaps %xmm1, %xmm4\n\t"
	"movaps %xmm2, %xmm5\n\t"
	"andps (%edx), %xmm3\n\t"
	"andps (%edx), %xmm4\n\t"
	"andps (%edx), %xmm5\n\t"
	"cmpnleps 16(%edx), %xmm3\n\t"
	"cmpnleps 16(%edx), %xmm4\n\t"
	"cmpnleps 32(%edx), %xmm5\n\t"
	"orps %xmm4, %xmm3\n\t"
	"orps %xmm5, %xmm3\n\t"
	"movmskps %xmm3, %eax\n\t"
	"test $7, %al\n\t"
	"jnz 9f\n\t"
	"cvtps2pd %xmm0, %xmm3\n\t"
	"cvtps2pd %xmm1, %xmm4\n\t"
	"cvtps2pd %xmm2, %xmm5\n\t"
	"subpd %xmm4, %xmm3\n\t"
	"mulpd %xmm5, %xmm3\n\t"
	"movhlps %xmm0, %xmm0\n\t"
	"movhlps %xmm1, %xmm1\n\t"
	"movhlps %xmm2, %xmm2\n\t"
	"cvtss2sd %xmm0, %xmm0\n\t"
	"cvtss2sd %xmm1, %xmm1\n\t"
	"cvtss2sd %xmm2, %xmm2\n\t"
	"subsd %xmm1, %xmm0\n\t"
	"mulsd %xmm2, %xmm0\n\t"
	"movhlps %xmm3, %xmm4\n\t"
	"addsd %xmm4, %xmm3\n\t"
	"addsd %xmm0, %xmm3\n\t"
	"ucomisd 56(%edx), %xmm3\n\t"
	"jb 2f\n\t"
	"ucomisd 64(%edx), %xmm3\n\t"
	"jbe 9f\n\t"
	"mulsd 0x8ae67(%edi), %xmm3\n\t"
	"addsd 48(%edx), %xmm3\n\t"
	"movd %xmm3, %eax\n\t"
	"shl $3, %eax\n\t"
	"add $0x82000000, %eax\n\t"
	"cmp $0x04000001, %eax\n\t"
	"jb 9f\n\t"
	"cvtsd2ss %xmm3, %xmm3\n\t"
	"movss %xmm3, -0xcc(%ebp)\n\t"
	"jmp 3f\n\t"
	"2: movl $0x3f800000, -0xcc(%ebp)\n\t"
	"3:\n\t"
	PARTICLE_RESTORE_MXCSR
	PARTICLE_RESUME("_particle_projection")
	PARTICLE_FALLBACK
	"_particle_projection_end:\n\t"
	"_particle_first_start:\n\t"
	PARTICLE_CORNER("_particle_first", "-0x4c", "-0x44")
	"_particle_first_end:\n\t"
	"_particle_second_start:\n\t"
	PARTICLE_CORNER("_particle_second", "-0x58", "-0x50")
	"_particle_second_end:\n\t"
	".code64\n");

static void particle_jump(g32 from, g32 to)
{
	uint8_t *code = G2H(from);
	uint32_t rel = to - (from + 5);
	code[0] = 0xe9;
	memcpy(code + 1, &rel, sizeof rel);
}

static int install_ramp_conversion(g32 fn)
{
	/* The conversion at 0xe0290 leaves the temporary control word active
	 * for subsequent arithmetic. Only replace sites that restore it
	 * immediately after FISTP.
	 */
	static const struct {
		g32 address;
		uint8_t saved_cw, result;
	} sites[] = {
		{0xe03c6, 0x48, 0x6c},
		{0xe0436, 0x46, 0x70},
		{0xe04b8, 0x44, 0x74},
	};
	uint8_t originals[3][47];
	for (size_t i = 0; i < sizeof sites / sizeof sites[0]; i++) {
		uint8_t cw = sites[i].saved_cw;
		const uint8_t expected[] = {
			0xd9,0xbd,cw,0xff,0xff,0xff,               // fnstcw [ebp+cw]
			0x66,0x8b,0x85,cw,0xff,0xff,0xff,          // mov ax,[ebp+cw]
			0x66,0xc7,0x85,cw,0xff,0xff,0xff,0x7f,0x0c,
			0xd9,0xad,cw,0xff,0xff,0xff,               // fldcw [ebp+cw]
			0x66,0x89,0x85,cw,0xff,0xff,0xff,          // mov [ebp+cw],ax
			0xdb,0x9d,sites[i].result,0xff,0xff,0xff,   // fistp m32int
			0xd9,0xad,cw,0xff,0xff,0xff,               // fldcw [ebp+cw]
		};
		g32 at = fn + sites[i].address - 0xdfc90;
		if (memcmp(G2H(at), expected, sizeof expected)) return 0;
		memcpy(originals[i], expected, sizeof expected);
	}

	g32 code = low_pages(4096, PROT_READ | PROT_WRITE | PROT_EXEC);
	for (size_t i = 0; i < sizeof sites / sizeof sites[0]; i++) {
		uint8_t cw = sites[i].saved_cw;
		/* Preserve flags on both paths. The original AX scratch value is
		 * dead after FLDCW because the continuation reloads EAX.
		 */
		const uint8_t fast[] = {
			0x9c,                                      // pushfd
			0xd9,0xbd,cw,0xff,0xff,0xff,                // fnstcw [ebp+cw]
			0x8a,0x85,cw,0xff,0xff,0xff,                // mov al,[ebp+cw]
			0x24,0x3f,                                 // and al,0x3f
			0x3c,0x3f,                                 // cmp al,0x3f
			0x75,12,                                   // jne fallback
			0x9d,                                      // popfd
			0xdb,0x8d,sites[i].result,0xff,0xff,0xff,    // fisttp m32int
			0xe9,0,0,0,0,                              // jmp continuation
			0x9d,                                      // fallback: popfd
		};
		g32 at = fn + sites[i].address - 0xdfc90;
		g32 resume = at + sizeof originals[i];
		memcpy(G2H(code), fast, sizeof fast);
		particle_jump(code + sizeof fast - 6, resume);
		g32 fallback = code + sizeof fast;
		memcpy(G2H(fallback), originals[i], sizeof originals[i]);
		particle_jump(fallback + sizeof originals[i], resume);
		particle_jump(at, code);
		code = fallback + sizeof originals[i] + 5;
	}
	return 1;
}

static int install_particle_loop_cleanup(g32 fn)
{
	static const uint8_t expected[] = {
		0xd9,0xee,0xd9,0xee,0xd9,0xee,0xd9,0xee,0xd9,0xee,0xd9,0xee,
		0xd9,0xcb,0xd9,0xcd,0xd9,0xcb,0xd9,0xcc,0xd9,0xca,0xd9,0xcb,
		0xdd,0xd8,0xdd,0xd9,0xdd,0xdb,0xdd,0xd8,0xdd,0xd9,0xdd,0xd8,
		0x8b,0x76,0x10,0x85,0xf6,0xd9,0xee,
	};
	/* Skip the six zero pushes, their exchanges, and matching pops.
	 * Jump to the next-particle load. Other branches enter the pop
	 * sequence at 0xe05bf with live temporaries and still need it.
	 */
	g32 at = fn + 0xe05a7 - 0xdfc90;
	if (memcmp(G2H(at), expected, sizeof expected)) return 0;
	particle_jump(at, at + 36);
	return 1;
}

static int install_geometry(g32 fn)
{
	static const uint8_t projection[] = {
		0xd9,0x06,0x8b,0x87,0x53,0x65,0x0a,0x00,0xd8,0x20,0x8b,0x8f,0x3f,0x67,0x0a,0x00,
		0xd8,0x09,0xd9,0x46,0x04,0xd8,0x60,0x04,0xd8,0x49,0x04,0xde,0xc1,0xd9,0x46,0x08,
		0xd8,0x60,0x08,0xd8,0x49,0x08,0xde,0xc1,0xd9,0x87,0xcb,0xac,0x08,0x00,0xdf,0xe9,
		0xd9,0xe8,0x77,0x16,0xdd,0xd8,0xdc,0x8f,0x67,0xae,0x08,0x00,0xd9,0xe8,0xde,0xc1,
		0xd9,0x5d,0x98,0xd9,0x45,0x98,0xd9,0xee,0xd9,0xc9,0xdd,0xd9,0xd9,0x9d,0x34,0xff,
		0xff,0xff
	};
	static const uint8_t first[] = {
		0xd9,0x85,0x34,0xff,0xff,0xff,0xd9,0x95,0x34,0xff,0xff,0xff,0xd9,0xc0,0xd8,0x4d,
		0xb4,0xd8,0x06,0xd9,0xc1,0xd8,0x4d,0xb8,0xd8,0x46,0x04,0xd9,0xca,0xd8,0x4d,0xbc,
		0xd8,0x46,0x08,0xd9,0x5c,0x24,0x08,0xd9,0xc9,0xd9,0x5c,0x24,0x04,0xd9,0x1c,0x24
	};
	static const uint8_t second[] = {
		0xd9,0x85,0x34,0xff,0xff,0xff,0xd9,0xc0,0xd8,0x4d,0xa8,0xd8,0x06,0xd9,0xc1,0xd8,
		0x4d,0xac,0xd8,0x46,0x04,0xd9,0xca,0xd8,0x4d,0xb0,0xd8,0x46,0x08,0xd9,0x5c,0x24,
		0x08,0xd9,0xc9,0xd9,0x5c,0x24,0x04,0xd9,0x1c,0x24
	};
	const struct {
		uint32_t address;
		const uint8_t *original, *start, *end, *success_jump;
		size_t length;
	} blocks[] = {
		{0xdff60, projection, particle_projection_start, particle_projection_end,
		 particle_projection_resume, sizeof projection},
		{0xe0160, first, particle_first_start, particle_first_end, particle_first_resume, sizeof first},
		{0xe01a9, second, particle_second_start, particle_second_end, particle_second_resume, sizeof second},
	};
	for (size_t i = 0; i < sizeof blocks / sizeof blocks[0]; i++) {
		g32 at = fn + blocks[i].address - 0xdfc90;
		if (memcmp(G2H(at), blocks[i].original, blocks[i].length)) return 0;
	}
	/* With position and camera coordinates bounded by 2^19 and each direction
	 * component by 2, the depth error is below 2^-24 across both FPU precisions.
	 * The scale error is below 2^-30. For scale >= 1, the midpoint guard uses
	 * at least that much slack, growing with the scale's exponent.
	 */
	static const struct {
		uint32_t absolute[4];
		float coordinate_max[4], direction_max[4];
		double one, lower_depth, upper_depth;
	} limits = {
		{0x7fffffff, 0x7fffffff, 0x7fffffff, 0},
		{0x1p19f, 0x1p19f, 0x1p19f, 0}, {2, 2, 2, 0},
		1, 20 - 0x1p-24, 20 + 0x1p-24
	};
	g32 data = low_pages(4096, PROT_READ | PROT_WRITE | PROT_EXEC);
	memcpy(G2H(data), &limits, sizeof limits);
	g32 copy = data + 128;
	for (size_t i = 0; i < sizeof blocks / sizeof blocks[0]; i++) {
		g32 at = fn + blocks[i].address - 0xdfc90;
		g32 resume = at + blocks[i].length;
		size_t fast_length = (uintptr_t)blocks[i].end - (uintptr_t)blocks[i].start;
		memcpy(G2H(copy), blocks[i].start, fast_length);
		if (blocks[i].start == particle_projection_start) {
			g32 constants = copy + ((uintptr_t)particle_projection_constants -
			                         (uintptr_t)particle_projection_start);
			memcpy(G2H(constants), &data, sizeof data);
		}
		size_t success_jump = (uintptr_t)blocks[i].success_jump - (uintptr_t)blocks[i].start;
		particle_jump(copy + success_jump, resume);
		memcpy(G2H(copy + fast_length), blocks[i].original, blocks[i].length);
		particle_jump(copy + fast_length + blocks[i].length, resume);
		particle_jump(at, copy);
		copy += fast_length + blocks[i].length + 5;
	}
	return 1;
}
#endif

static int apply(struct image *img)
{
	const char *enabled = getenv("MAC32_PARTICLES_FISTTP");
	const char *geometry = getenv("MAC32_PARTICLES_SSE2");
	const char *ramp = getenv("MAC32_PARTICLES_RAMP");
	const char *cleanup = getenv("MAC32_PARTICLES_LOOP");
	int use_fisttp = enabled && !strcmp(enabled, "1") && has_sse3();
	int use_geometry = geometry && !strcmp(geometry, "1");
	int use_ramp = ramp && !strcmp(ramp, "1") && has_sse3();
	int use_cleanup = cleanup && !strcmp(cleanup, "1");
	if (!use_fisttp && !use_geometry && !use_ramp && !use_cleanup) return 0;
	g32 fn = macho_local_sym(img, "_R_DrawParticles");
	if (!fn || memcmp(G2H(fn), "\x55\x89\xe5\x53\x57\x56", 6)) return 0;
	int applied = 0;
#if defined(__x86_64__)
	if (use_geometry) applied = install_geometry(fn);
	if (use_ramp) applied |= install_ramp_conversion(fn);
	if (use_cleanup) applied |= install_particle_loop_cleanup(fn);
#endif
	if (!use_fisttp) return applied;
	// Validate every FISTTP site before rewriting any, so a mismatch skips the
	// feature instead of leaving earlier features patched while apply() reports
	// failure (the partial-install pattern fixed for the Lambert patch).
	for (unsigned i = 0; i < sizeof sites / sizeof sites[0]; i++) {
		const struct site *s = &sites[i];
		uint8_t *cw = G2H(fn + s->cw_start - 0xdfc90);
		uint8_t *op = G2H(fn + s->fistp - 0xdfc90);
		uint8_t *restore = G2H(fn + s->cw_restore - 0xdfc90);
		if (!exact_setup(cw, s->slot, s->reg) || op[0] != 0xdb || op[1] != 0x5d || op[2] != s->disp ||
		    restore[0] != 0xd9 || restore[1] != 0xad || restore[2] != s->slot ||
		    restore[3] != 0xff || restore[4] != 0xff || restore[5] != 0xff) {
			fprintf(stderr, "[particles] FISTTP skipped (site validation failed)\n");
			return applied;
		}
		if (s->fistp == 0xe0019 &&
		    (*(uint8_t *)G2H(fn + 0xe0017 - 0xdfc90) != 0xd9 ||
		     *((uint8_t *)G2H(fn + 0xe0017 - 0xdfc90) + 1) != 0xc9)) {
			fprintf(stderr, "[particles] FISTTP skipped (site validation failed)\n");
			return applied;
		}
	}
	for (unsigned i = 0; i < sizeof sites / sizeof sites[0]; i++) {
		const struct site *s = &sites[i];
		uint8_t *cw = G2H(fn + s->cw_start - 0xdfc90);
		uint8_t *op = G2H(fn + s->fistp - 0xdfc90);
		uint8_t *restore = G2H(fn + s->cw_restore - 0xdfc90);
		memset(cw, 0x90, 35);      // keep FXCH at +35
		op[1] = 0x4d;               // DB /1: FISTTP m32int
		memset(restore, 0x90, 6);
	}
	return 1;
}

const struct guest_patch patch_goldsrc_particles = {
	.library = "hw.dylib",
	.sha256 = "df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a",
	.game = "GoldSrc",
	.what = "optional particle geometry (MAC32_PARTICLES_SSE2), color (MAC32_PARTICLES_FISTTP), ramp (MAC32_PARTICLES_RAMP) and loop cleanup (MAC32_PARTICLES_LOOP)",
	.apply = apply,
};
