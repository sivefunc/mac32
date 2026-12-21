// Opt-in SSE2 billboard geometry for GoldSrc.
#include "../src/patches.h"
#include <string.h>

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
extern const uint8_t particle_submit_start[], particle_submit_constants[], particle_submit_fallback_resume[];
extern const uint8_t particle_submit_middle[], particle_submit_finish[], particle_submit_resume[], particle_submit_end[];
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
	"_particle_submit_start:\n\t"
	".byte 0xba\n\t"
	"_particle_submit_constants: .long 0\n\t"
	"mov (%edx), %eax\n\t"
	"lea -4(%esp), %ecx\n\t"
	"cmp 4(%eax), %ecx\n\t"
	"jb 1f\n\t"
	"cmp 8(%eax), %ecx\n\t"
	"jae 1f\n\t"
	"cmpl $1, (%eax)\n\t"
	"jne 1f\n\t"
	"mov 12(%eax), %eax\n\t"
	"cmp 4(%edx), %eax\n\t"
	"ja 1f\n\t"
	"mov 0xa727b(%edi), %ecx\n\t"
	"mov (%ecx), %ecx\n\t"
	"cmp 12(%edx), %ecx\n\t"
	"jne 1f\n\t"
	"mov 0xa66f7(%edi), %ecx\n\t"
	"mov %ecx, -0xdc(%ebp)\n\t"
	"mov (%ecx), %ecx\n\t"
	"cmp 16(%edx), %ecx\n\t"
	"jne 1f\n\t"
	"mov 0xa6707(%edi), %ecx\n\t"
	"mov (%ecx), %ecx\n\t"
	"cmp 20(%edx), %ecx\n\t"
	"jne 1f\n\t"
	"mov 0xa6703(%edi), %ecx\n\t"
	"mov (%ecx), %ecx\n\t"
	"cmp 24(%edx), %ecx\n\t"
	"je 2f\n\t"
	"1: mov 0xa727b(%edi), %eax\n\t"
	PARTICLE_RESUME("_particle_submit_fallback")
	"2: mov %eax, %ebx\n\t"
	"mov 8(%edx), %eax\n\t"
	"mov %eax, (%ebx)\n\t"
	"mov -0x5c(%ebp), %eax\n\t"
	"mov %eax, 4(%ebx)\n\t"
	"mov (%esi), %eax\n\t"
	"mov %eax, 8(%ebx)\n\t"
	"mov 4(%esi), %eax\n\t"
	"mov %eax, 12(%ebx)\n\t"
	"mov 8(%esi), %eax\n\t"
	"mov %eax, 16(%ebx)\n\t"
	"_particle_submit_middle:\n\t"
	"mov (%esp), %eax\n\t"
	"mov %eax, 24(%ebx)\n\t"
	"mov 4(%esp), %eax\n\t"
	"mov %eax, 28(%ebx)\n\t"
	"mov 8(%esp), %eax\n\t"
	"mov %eax, 32(%ebx)\n\t"
	"_particle_submit_finish:\n\t"
	"mov (%esp), %eax\n\t"
	"mov %eax, 44(%ebx)\n\t"
	"mov 4(%esp), %eax\n\t"
	"mov %eax, 48(%ebx)\n\t"
	"mov 8(%esp), %eax\n\t"
	"mov %eax, 52(%ebx)\n\t"
	"lea 60(%ebx), %eax\n\t"
	"mov (%edx), %edx\n\t"
	"mov %eax, 12(%edx)\n\t"
	"mov 0xa6703(%edi), %ebx\n\t"
	PARTICLE_RESUME("_particle_submit")
	"_particle_submit_end:\n\t"
	".code64\n");

static void particle_jump(g32 from, g32 to)
{
	uint8_t *code = G2H(from);
	uint32_t rel = to - (from + 5);
	code[0] = 0xe9;
	memcpy(code + 1, &rel, sizeof rel);
}

static g32 particle_copy(g32 at, const uint8_t *start, const uint8_t *end)
{
	size_t length = (uintptr_t)end - (uintptr_t)start;
	memcpy(G2H(at), start, length);
	return at + (g32)length;
}

static g32 particle_submit_corner(g32 at, const uint8_t *start, const uint8_t *end,
                                  const uint8_t *resume, const uint8_t *original, size_t length)
{
	g32 fallback = particle_copy(at, start, end);
	memcpy(G2H(fallback), original, length);
	g32 next = fallback + (g32)length;
	particle_jump(at + ((uintptr_t)resume - (uintptr_t)start), next);
	return next;
}

static void install_submission(g32 fn, g32 at, const uint8_t *first, size_t first_len,
                               const uint8_t *second, size_t second_len)
{
	const char *enabled = getenv("MAC32_GL_PARTICLE_RECORD");
	if (!enabled || strcmp(enabled, "1")) return;
	g32 entry = fn + 0xe0113 - 0xdfc90;
	if (memcmp(G2H(entry), "\x8b\x87\x7b\x72\x0a\x00", 6)) return;
	struct {
		struct gl_particle_queue queue;
		g32 color, uv, origin, corner;
	} constants = {
		.color = host_lookup("_glColor3ubv"),
		.uv = host_lookup("_glTexCoord2f"),
		.origin = host_lookup("_glVertex3fv"),
		.corner = host_lookup("_glVertex3f"),
	};
	if (!constants.color || !constants.uv || !constants.origin || !constants.corner ||
	    !gl_batch_particle_queue(&constants.queue)) return;

	memcpy(G2H(at), &constants, sizeof constants);
	g32 start = at + sizeof constants;
	g32 next = particle_copy(start, particle_submit_start, particle_submit_middle);
	g32 data_field = start + ((uintptr_t)particle_submit_constants - (uintptr_t)particle_submit_start);
	memcpy(G2H(data_field), &at, sizeof at);
	particle_jump(start + ((uintptr_t)particle_submit_fallback_resume - (uintptr_t)particle_submit_start), entry + 6);
	next = particle_submit_corner(next, particle_first_start, particle_first_end, particle_first_resume, first, first_len);
	next = particle_copy(next, particle_submit_middle, particle_submit_finish);
	next = particle_submit_corner(next, particle_second_start, particle_second_end, particle_second_resume, second, second_len);
	particle_copy(next, particle_submit_finish, particle_submit_end);
	particle_jump(next + ((uintptr_t)particle_submit_resume - (uintptr_t)particle_submit_finish), fn + 0xe01d5 - 0xdfc90);
	particle_jump(entry, start);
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
	install_submission(fn, copy, first, sizeof first, second, sizeof second);
	return 1;
}
#endif

static int apply(struct image *img)
{
	const char *geometry = getenv("MAC32_PARTICLES_SSE2");
	int use_geometry = geometry && !strcmp(geometry, "1");
	if (!use_geometry) return PATCH_OFF;
	g32 fn = macho_local_sym(img, "_R_DrawParticles");
	if (!fn || memcmp(G2H(fn), "\x55\x89\xe5\x53\x57\x56", 6)) return 0;
	int applied = 0;
#if defined(__x86_64__)
	applied = install_geometry(fn);
#endif
	return applied;
}

const struct guest_patch patch_goldsrc_particles = {
	.library = "hw.dylib",
	.sha256 = "df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a",
	.game = "GoldSrc",
	.what = "optional particle geometry (MAC32_PARTICLES_SSE2)",
	.apply = apply,
};
