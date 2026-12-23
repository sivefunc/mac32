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

static int apply(struct image *img) { return apply_cull(img); }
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
	.what = "SSE4.1 world frustum culling (MAC32_WORLD_CULL)",
	.apply = apply,
};
