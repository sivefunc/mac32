#include "../src/patches.h"
#include <stdatomic.h>
#include <string.h>
#include <sys/mman.h>

#if defined(__x86_64__)
struct world_cull_constants {
	uint32_t absolute[4];
	float bounds[4];
	float plane[4];
	float positive_margin, negative_margin;
};

static const struct world_cull_constants constants = {
	.absolute = { 0x7fffffff, 0x7fffffff, 0x7fffffff, 0x7fffffff },
	.bounds = { 0x1p17f, 0x1p17f, 0x1p17f, 0 },
	.plane = { 2, 2, 2, 0x1p21f },
	.positive_margin = 0.5f,
	.negative_margin = -0.5f,
};

#define LOAD_VECTOR(address, reg) \
	"movss 8(" address "), " reg "\n\t" \
	"movlhps " reg ", " reg "\n\t" \
	"movlps (" address "), " reg "\n\t"

extern const uint8_t world_cull_start[], world_cull_end[], world_cull_fallback[];
extern const uint8_t world_cull_constants_pointer[], world_cull_frustum_pointer[];

/*
 * For ordered bounds and matching sign bits, the selected corner maximizes
 * the plane dot product. Classify only when it is clearly on one side.
 * For these input limits each product is <= 2^18 and any partial sum is
 * <= 3*2^18. At 24-bit nearest precision, three product roundings and two
 * sum roundings contribute at most 7/64 per dot (including at the range
 * endpoints). The SSE subtraction from dist contributes at most 1/8.
 * The 1/2 margin therefore also covers the x87 reference's dot rounding
 * for either corner. The same bound holds at higher x87 precision.
 */
__asm__(
	".text\n\t.code32\n\t"
	"_world_cull_start:\n\t"
	"pushl %ebx\n\t"
	"subl $8, %esp\n\t"
	"fnstcw 4(%esp)\n\t"
	"movzwl 4(%esp), %eax\n\t"
	"andl $0x0c3f, %eax\n\t"
	"cmpl $0x003f, %eax\n\t"
	"jne 8f\n\t"
	"testb $1, 5(%esp)\n\t"
	"jz 1f\n\t"
	"testb $2, 5(%esp)\n\t"
	"jz 8f\n\t"
	"1: stmxcsr (%esp)\n\t"
	"movl (%esp), %eax\n\t"
	"andl $0xffc0, %eax\n\t"
	"cmpl $0x1f80, %eax\n\t"
	"jne 8f\n\t"
	".byte 0xbb\n\t" /* movl $constants, %ebx */
	"_world_cull_constants_pointer: .long 0\n\t"
	"movl 16(%esp), %eax\n\t"
	LOAD_VECTOR("%eax", "%xmm1")
	"movl 20(%esp), %eax\n\t"
	LOAD_VECTOR("%eax", "%xmm2")
	"movaps %xmm1, %xmm4\n\t"
	"movaps %xmm2, %xmm5\n\t"
	"andps (%ebx), %xmm4\n\t"
	"andps (%ebx), %xmm5\n\t"
	"cmpnleps 16(%ebx), %xmm4\n\t"
	"cmpnleps 16(%ebx), %xmm5\n\t"
	"orps %xmm5, %xmm4\n\t"
	"movaps %xmm1, %xmm5\n\t"
	"cmpnleps %xmm2, %xmm5\n\t"
	"orps %xmm5, %xmm4\n\t"
	"movmskps %xmm4, %eax\n\t"
	"testl %eax, %eax\n\t"
	"jnz 7f\n\t"
	".byte 0x8b, 0x0d\n\t" /* movl frustum_slot, %ecx */
	"_world_cull_frustum_pointer: .long 0\n\t"
	"movl $4, %edx\n\t"
	"2: movups (%ecx), %xmm3\n\t"
	"movaps %xmm3, %xmm4\n\t"
	"andps (%ebx), %xmm4\n\t"
	"cmpnleps 32(%ebx), %xmm4\n\t"
	"movmskps %xmm4, %eax\n\t"
	"testl %eax, %eax\n\t"
	"jnz 7f\n\t"
	"movmskps %xmm3, %eax\n\t"
	"andl $7, %eax\n\t"
	"cmpb 17(%ecx), %al\n\t"
	"jne 7f\n\t"
	"movaps %xmm3, %xmm0\n\t"
	"movaps %xmm2, %xmm5\n\t"
	"blendvps %xmm0, %xmm1, %xmm5\n\t"
	"dpps $0x71, %xmm3, %xmm5\n\t"
	"shufps $0xff, %xmm3, %xmm3\n\t"
	"subss %xmm3, %xmm5\n\t"
	"ucomiss 48(%ebx), %xmm5\n\t"
	"ja 3f\n\t"
	"ucomiss 52(%ebx), %xmm5\n\t"
	"jae 7f\n\t"
	"movl $1, %eax\n\t"
	"jmp 4f\n\t"
	"3: addl $20, %ecx\n\t"
	"decl %edx\n\t"
	"jnz 2b\n\t"
	"xorl %eax, %eax\n\t"
	"4: ldmxcsr (%esp)\n\t"
	"addl $8, %esp\n\t"
	"popl %ebx\n\t"
	"retl\n\t"
	"7: ldmxcsr (%esp)\n\t"
	"8: addl $8, %esp\n\t"
	"popl %ebx\n\t"
	"_world_cull_fallback:\n\t"
	"movl $-1, %eax\n\t"
	"retl\n\t"
	"_world_cull_end:\n\t"
	".code64\n");

static g32 original_cull, candidate_cull;
static atomic_uint checked, fallbacks;
static atomic_bool mismatch;

static void verify_cull(uint32_t *args, struct hres *r)
{
	if (!atomic_load_explicit(&mismatch, memory_order_relaxed)) {
		uint32_t result = (uint32_t)gcallv(candidate_cull, 2, args, NULL);
		r->rax = gcallv(original_cull, 2, args, NULL);
		if (result == UINT32_MAX) {
			atomic_fetch_add_explicit(&fallbacks, 1, memory_order_relaxed);
			return;
		}
		if (result != (uint32_t)r->rax) {
			if (!atomic_exchange_explicit(&mismatch, 1, memory_order_relaxed))
				fprintf(stderr, "[world-cull] mismatch SSE=%u guest=%u; using guest culling\n",
				        result, (unsigned)r->rax);
			return;
		}
		unsigned count = atomic_fetch_add_explicit(&checked, 1, memory_order_relaxed) + 1;
		if (count == 1 || !(count % 65536))
			fprintf(stderr, "[world-cull] verified=%u fallbacks=%u mismatches=0\n",
			        count, atomic_load_explicit(&fallbacks, memory_order_relaxed));
		return;
	}
	r->rax = gcallv(original_cull, 2, args, NULL);
}

static struct hfn verify_entry = R("mac32_verify_world_cull", verify_cull);

static size_t code_offset(const uint8_t *label)
{
	return (uintptr_t)label - (uintptr_t)world_cull_start;
}

static void branch(g32 from, uint8_t opcode, g32 to)
{
	uint8_t *bytes = G2H(from);
	uint32_t displacement = to - (from + 5);
	bytes[0] = opcode;
	memcpy(bytes + 1, &displacement, sizeof displacement);
}

static int enabled(const char *name)
{
	const char *value = getenv(name);
	return value && !strcmp(value, "1");
}

static int apply_cull(struct image *img)
{
	int verify = enabled("MAC32_WORLD_CULL_VERIFY");
	if (!verify && !enabled("MAC32_WORLD_CULL")) return 0;
	if (!__builtin_cpu_supports("sse4.1")) return 0;

	g32 world = macho_local_sym(img, "_R_RecursiveWorldNode");
	g32 cull = macho_local_sym(img, "_R_CullBox");
	g32 frustum = macho_local_sym(img, "_frustum");
	if (!world || !cull || !frustum) return 0;

	static const uint8_t cull_start[] = {
		0x55,0x89,0xe5,0x53,0x57,0x56,0x83,0xec,0x0c,
		0xe8,0,0,0,0,0x58,0x8b,0x7d,0x08,0x31,0xdb,0x8b,0xb0,0x72,0x1e,0x0c,0
	};
	static const uint8_t world_call[] = {
		0x8d,0x46,0x08,0x8d,0x4e,0x14,0x89,0x4c,0x24,0x04,0x89,0x04,0x24,0xe8
	};
	g32 site = world + 0x5b;
	if (memcmp(G2H(cull), cull_start, sizeof cull_start) ||
	    memcmp(G2H(site - (sizeof world_call - 1)), world_call, sizeof world_call))
		return 0;

	uint32_t displacement;
	memcpy(&displacement, G2H(site + 1), sizeof displacement);
	if (site + 5 + displacement != cull) return 0;
	g32 frustum_slot = cull + 0x0e + 0xc1e72;
	g32 linked_frustum;
	memcpy(&linked_frustum, G2H(frustum_slot), sizeof linked_frustum);
	if (linked_frustum != frustum) return 0;

	// Keep the table aligned for SSE memory operands.
	size_t constants_offset = (code_offset(world_cull_end) + 15) & ~(size_t)15;
	g32 code = low_pages((uint32_t)(constants_offset + sizeof constants),
	                     PROT_READ | PROT_WRITE | PROT_EXEC);
	g32 table = code + (g32)constants_offset;
	memcpy(G2H(code), world_cull_start, code_offset(world_cull_end));
	memcpy(G2H(table), &constants, sizeof constants);
	memcpy(G2H(code + code_offset(world_cull_constants_pointer)), &table, sizeof table);
	memcpy(G2H(code + code_offset(world_cull_frustum_pointer)), &frustum_slot, sizeof frustum_slot);

	original_cull = cull;
	candidate_cull = code;
	if (!verify) branch(code + code_offset(world_cull_fallback), 0xe9, cull);
	branch(site, 0xe8, verify ? hfn_stub(&verify_entry) : code);
	fprintf(stderr, "[world-cull] %s enabled\n", verify ? "shadow verification" : "SSE4.1");
	return 1;
}

struct axial_light_constants {
	uint32_t absolute[4], finite[4], exponent[4], axis[3][4];
#if defined(MAC32_LIGHT_AXIAL_TEST)
	uint32_t disabled, shortcuts;
#endif
};
_Static_assert(offsetof(struct axial_light_constants, axis) == 48, "guest axial plane table");
#if defined(MAC32_LIGHT_AXIAL_TEST)
_Static_assert(offsetof(struct axial_light_constants, disabled) == 96, "guest axial test state");
#endif

static const struct axial_light_constants axial_light_constants = {
	.absolute = {0x7fffffff,0x7fffffff,0x7fffffff,0x7fffffff},
	.finite = {0x7f7fffff,0x7f7fffff,0x7f7fffff,0x7f7fffff},
	.exponent = {0x7f800000,0x7f800000,0x7f800000,0x7f800000},
	.axis = {{0x3f800000,0,0,0},{0,0x3f800000,0,0},{0,0,0x3f800000,0}},
};

extern const uint8_t axial_light_start[], axial_light_end[], axial_light_table[];
extern const uint8_t axial_light_next[], axial_light_original[];

#define CHECK_LIGHT_VECTOR(reg) \
	"andps (%edx), " reg "\n\t" \
	"movdqa " reg ", %xmm4\n\t" \
	"pcmpgtd 16(%edx), %xmm4\n\t" \
	"movdqa " reg ", %xmm5\n\t" \
	"pand 32(%edx), %xmm5\n\t" \
	"pcmpeqd %xmm3, %xmm5\n\t" \
	"pcmpeqd %xmm3, " reg "\n\t" \
	"pxor " reg ", %xmm5\n\t" \
	"por %xmm5, %xmm4\n\t" \
	"por %xmm4, %xmm6\n\t"

__asm__(
	".text\n.code32\n"
	"_axial_light_start:\n\t"
	"pushl %ebx\n\t"
	"pushl %ecx\n\t"
	"pushl %edx\n\t"
	"movzbl 16(%edi), %ecx\n\t"
	"cmpl $2, %ecx\n\t"
	"ja 1f\n\t"
	"cmpl $0x3f800000, (%edi,%ecx,4)\n\t"
	"jne 1f\n\t"
	".byte 0xba\n\t"
	"_axial_light_table: .long 0\n\t"
#if defined(MAC32_LIGHT_AXIAL_TEST)
	"cmpl $0, 96(%edx)\n\t"
	"jne 1f\n\t"
#endif
	"movups (%edi), %xmm0\n\t"
	"andps (%edx), %xmm0\n\t"
	"movl %ecx, %ebx\n\t"
	"shll $4, %ebx\n\t"
	"movdqa %xmm0, %xmm1\n\t"
	"pcmpeqd 48(%edx,%ebx), %xmm1\n\t"
	"movmskps %xmm1, %ebx\n\t"
	"andl $7, %ebx\n\t"
	"cmpl $7, %ebx\n\t"
	"jne 1f\n\t"

	// Multiplication by one and addition of signed zero are exact here.
	// Allow only finite normal floats and signed zeros in the two endpoints
	// and plane, so omitted x87 operations would not raise any exceptions.
	"pxor %xmm3, %xmm3\n\t"
	"pxor %xmm6, %xmm6\n\t"
	"movl 20(%ebp), %ebx\n\t"
	LOAD_VECTOR("%eax", "%xmm1")
	LOAD_VECTOR("%ebx", "%xmm2")
	CHECK_LIGHT_VECTOR("%xmm0")
	CHECK_LIGHT_VECTOR("%xmm1")
	CHECK_LIGHT_VECTOR("%xmm2")
	"movmskps %xmm6, %ebx\n\t"
	"testl %ebx, %ebx\n\t"
	"jnz 1f\n\t"
	"fnstcw -0x50(%ebp)\n\t"
	"movzwl -0x50(%ebp), %ebx\n\t"
	"andl $0x3f, %ebx\n\t"
	"cmpl $0x3f, %ebx\n\t"
	"jne 1f\n\t"

	// Keep the x87 subtraction and comparison so the precision, rounding,
	// and exception flags match the guest even when a subtraction is inexact.
	"movl 20(%ebp), %ebx\n\t"
	"flds (%eax,%ecx,4)\n\t"
	"fsubs 12(%edi)\n\t"
	"flds (%ebx,%ecx,4)\n\t"
	"fsubs 12(%edi)\n\t"
	"fldz\n\t"
	"fucomi %st(2), %st\n\t"
	"seta %cl\n\t"
	"fucomip %st(1), %st\n\t"
	"seta %ch\n\t"
	"fstp %st(0)\n\t"
	"fstp %st(0)\n\t"
	"cmpb %cl, %ch\n\t"
	"jne 1f\n\t"
	"movzbl %cl, %ecx\n\t"
	"movl %ecx, -0x44(%ebp)\n\t"
#if defined(MAC32_LIGHT_AXIAL_TEST)
	"incl 100(%edx)\n\t"
#endif
	"popl %edx\n\t"
	"popl %ecx\n\t"
	"addl $4, %esp\n\t"
	".byte 0xe9\n\t"
	"_axial_light_next: .long 0\n\t"

	"1: popl %edx\n\t"
	"popl %ecx\n\t"
	"popl %ebx\n\t"
	"flds (%eax)\n\t"
	"fsts -0x50(%ebp)\n\t"
	".byte 0xe9\n\t"
	"_axial_light_original: .long 0\n\t"
	"_axial_light_end:\n\t.code64\n");
#undef CHECK_LIGHT_VECTOR

static size_t axial_light_offset(const uint8_t *label)
{
	return (uintptr_t)label - (uintptr_t)axial_light_start;
}

#if defined(MAC32_LIGHT_AXIAL_TEST)
static struct axial_light_constants *axial_test_constants;
static g32 axial_test_recursive;

struct axial_fp_state { uint32_t mxcsr; uint16_t control, status; };

static struct axial_fp_state axial_fp_state(void)
{
	struct axial_fp_state state;
	__asm__ volatile("stmxcsr %0\n\tfnstcw %1\n\tfnstsw %2" :
	                 "=m"(state.mxcsr), "=m"(state.control), "=m"(state.status));
	return state;
}

static void verify_axial_light(uint32_t *args, struct hres *r)
{
	static unsigned rays, mismatches;
	_Alignas(16) uint8_t before[512];
	__asm__ volatile("fxsave64 %0" : "=m"(before));
	uint64_t candidate = gcallv(axial_test_recursive, 4, args, NULL);
	struct axial_fp_state candidate_fp = axial_fp_state();
	uint32_t color[4];
	memcpy(color, G2H(args[0]), sizeof color);
	axial_test_constants->disabled = 1;
	__asm__ volatile("fxrstor64 %0" : : "m"(before) : "memory",
	                 "st", "st(1)", "st(2)", "st(3)", "st(4)", "st(5)", "st(6)", "st(7)",
	                 "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
	                 "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15");
	r->rax = gcallv(axial_test_recursive, 4, args, NULL);
	struct axial_fp_state original_fp = axial_fp_state();
	r->flags |= F_POP4;
	axial_test_constants->disabled = 0;
	if (memcmp(color, G2H(args[0]), sizeof color) || (uint32_t)candidate != (uint32_t)r->rax ||
	    candidate_fp.mxcsr != original_fp.mxcsr || candidate_fp.control != original_fp.control ||
	    (candidate_fp.status & 0x38ff) != (original_fp.status & 0x38ff)) {
		if (mismatches++ < 10)
			fprintf(stderr, "[axial-light] mismatch ray=%u fp=%04x/%04x\n", rays,
			        candidate_fp.status, original_fp.status);
	}
	if (++rays == 1 || !(rays % 4096))
		fprintf(stderr, "[axial-light] verified=%u shortcuts=%u mismatches=%u\n",
		        rays, axial_test_constants->shortcuts, mismatches);
}
#endif

static int install_axial_light(struct image *img)
{
	static const uint8_t start[] = {0xd9,0x00,0xd9,0x55,0xb0,0xd9,0x07};
	static const uint8_t tail[] = {0x8b,0x4d,0xbc,0x8b,0x4c,0x8e,0x28};
	g32 recursive = macho_local_sym(img, "_RecursiveLightPoint");
	if (!recursive || memcmp(G2H(recursive + 0x35), start, sizeof start) ||
	    memcmp(G2H(recursive + 0x144), tail, sizeof tail))
		return 0;
	size_t table_offset = (axial_light_offset(axial_light_end) + 15) & ~(size_t)15;
	g32 code = low_pages((uint32_t)(table_offset + sizeof axial_light_constants),
	                     PROT_READ | PROT_WRITE | PROT_EXEC);
	g32 table = code + table_offset;
	memcpy(G2H(code), axial_light_start, axial_light_offset(axial_light_end));
	memcpy(G2H(table), &axial_light_constants, sizeof axial_light_constants);
	memcpy(G2H(code + axial_light_offset(axial_light_table)), &table, sizeof table);
	branch(code + axial_light_offset(axial_light_next) - 1, 0xe9, recursive + 0x144);
	branch(code + axial_light_offset(axial_light_original) - 1, 0xe9, recursive + 0x3a);
#if defined(MAC32_LIGHT_AXIAL_TEST)
	static struct hfn entry = R("mac32_verify_axial_light", verify_axial_light);
	g32 ray = macho_local_sym(img, "_R_LightVec");
	g32 call = ray + 0x45;
	uint32_t rel;
	if (!ray || *(const uint8_t *)G2H(call) != 0xe8) return 0;
	memcpy(&rel, G2H(call + 1), sizeof rel);
	if (call + 5 + rel != recursive) return 0;
	g32 verify = hfn_stub(&entry);
	if (!verify) return 0;
	axial_test_recursive = recursive;
	axial_test_constants = G2H(table);
	branch(call, 0xe8, verify);
#endif
	branch(recursive + 0x35, 0xe9, code);
	fprintf(stderr, "[axial-light] enabled\n");
	return 1;
}

static int apply(struct image *img)
{
	int installed = apply_cull(img);
	installed |= install_axial_light(img);
	return installed;
}
#else
static int apply(struct image *img)
{
	(void)img;
	return 0;
}
#endif

const struct guest_patch patch_goldsrc_world = {
	.library = "hw.dylib",
	.sha256 = "df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a",
	.game = "GoldSrc",
	.what = "axial BSP lighting and optional SSE4.1 world frustum culling",
	.apply = apply,
};
