// Shortcuts in the engine that give exactly the result the original gives, so
// they may also be used by code that movement and prediction depend on. Each
// old floating-point (x87) instruction costs about 20 ns under Rosetta.
// MAC32_NO_EXACT=1 turns them off.
#include "../src/patches.h"
#include <string.h>
#include <sys/mman.h>

#if defined(__x86_64__)
extern const uint8_t exact_start[], exact_is_zero[], exact_angles[], exact_angles_rest[], exact_interpolate[], exact_interpolate_call[],
                     exact_interpolate_done[], exact_interpolate_rest[], exact_end[];
__asm__(
	".text\n.code32\n"
	"_exact_start:\n"

	// float Length(float v[3]) for a caller that only compares it with 0: the
	// length is 0 only for three zeros, since no float's square underflows.
	"_exact_is_zero:\n"
	"movl 4(%esp), %eax\n"
	"pushl %ecx\n"
	"movl (%eax), %ecx\n"
	"orl 4(%eax), %ecx\n"
	"orl 8(%eax), %ecx\n"
	"addl %ecx, %ecx\n"			// drops the sign: -0 is 0
	"popl %ecx\n"
	"jz 1f\n"
	"fld1\n"
	"ret\n"
	"1: fldz\n"
	"ret\n"

	// void COM_NormalizeAngles(float a[3]) leaves angles from -180 to 180 alone.
	".p2align 4\n"
	"_exact_angles:\n"
	"pushl %ebx\n"
	"movl 8(%esp), %ecx\n"
	"movl (%ecx), %eax\n"
	"movl 4(%ecx), %edx\n"
	"movl 8(%ecx), %ebx\n"
	"andl $0x7fffffff, %eax\n"
	"andl $0x7fffffff, %edx\n"
	"andl $0x7fffffff, %ebx\n"
	"cmpl $0x43340000, %eax\n"		// 180
	"ja 2f\n"
	"cmpl $0x43340000, %edx\n"
	"ja 2f\n"
	"cmpl $0x43340000, %ebx\n"
	"ja 2f\n"
	"popl %ebx\n"
	"ret\n"
	"2: popl %ebx\n"
	"pushl %ebp\n"				// the original's first five instructions
	"movl %esp, %ebp\n"
	"pushl %edi\n"
	"pushl %esi\n"
	"subl $0x30, %esp\n"
	".byte 0xe9\n"
	"_exact_angles_rest: .long 0\n"

	// CL_InterpolateModel, once it has the two updates to go between
	".p2align 4\n"
	"_exact_interpolate:\n"
	"leal 0xb48(%ebx), %eax\n"		// entity origin and angles
	"pushl %eax\n"
	"pushl -0x50(%ebp)\n"			// time since the older update
	"pushl -0x48(%ebp)\n"			// time of the older update
	"pushl -0x44(%ebp)\n"			// time of the newer one
	"pushl -0x3c(%ebp)\n"			// the older update
	"pushl -0x38(%ebp)\n"			// the newer one
	".byte 0xe8\n"
	"_exact_interpolate_call: .long 0\n"
	"addl $24, %esp\n"
	"cmpl $2, %eax\n"
	"je 3f\n"
	".byte 0xe9\n"
	"_exact_interpolate_done: .long 0\n"
	"3: movl -0x38(%ebp), %ecx\n"		// the three instructions replaced
	"flds 4(%ecx)\n"
	"flds -0x48(%ebp)\n"
	".byte 0xe9\n"
	"_exact_interpolate_rest: .long 0\n"
	"_exact_end:\n.code64\n");

static void branch(g32 at, uint8_t op, g32 to)
{
	uint8_t *p = G2H(at);
	uint32_t rel = to - (at + 5);
	p[0] = op;
	memcpy(p + 1, &rel, 4);
}

static int install(struct image *img)
{
	if (getenv("MAC32_NO_EXACT")) return PATCH_OFF;
	g32 length = macho_local_sym(img, "_Length"), solid = macho_local_sym(img, "_CL_SetSolidEntities"), angles = macho_local_sym(img, "_COM_NormalizeAngles");
	if (!length || !solid || !angles) return 0;
	enum { CALL = 0x2e1, PIC = 0x0d };
	static const uint8_t compare[] = {		// mov %esi, %eax; ...; fldz; fxch; fucompi; fstp; jne; jnp
		0x89, 0xf0, 0x8b, 0x75, 0xd0, 0x8b, 0x55, 0xd4, 0xd9, 0xee, 0xd9, 0xc9, 0xdf, 0xe9, 0xdd, 0xd8, 0x75, 0x06, 0x0f, 0x8b,
	};
	static const uint8_t begin[] = { 0x55, 0x89, 0xe5, 0x57, 0x56, 0x83, 0xec, 0x30 };
	uint32_t rel;
	const uint8_t *call = G2H(solid + CALL);
	memcpy(&rel, call + 1, 4);
	float limit[2];
	memcpy(limit, G2H(angles + PIC + 0x1637cb), sizeof limit);
	if (call[0] != 0xe8 || solid + CALL + 5 + rel != length || memcmp(call + 5, compare, sizeof compare)
	    || memcmp(G2H(angles), begin, sizeof begin) || limit[0] != 180 || limit[1] != -180) return 0;
	enum { FOUND = 0x1ae, DONE = 0x142 };
	static const uint8_t found[] = {	// mov -0x38(%ebp), %ecx; flds 4(%ecx); flds -0x48(%ebp); flds -0x44(%ebp); fucomi
		0x8b, 0x4d, 0xc8, 0xd9, 0x41, 0x04, 0xd9, 0x45, 0xb8, 0xd9, 0x45, 0xbc, 0xdb, 0xe9,
	};
	static const uint8_t done[] = { 0xd9, 0xee, 0xdd, 0xd8, 0x8b, 0x0f, 0x3b, 0x4d, 0xf0 };	// fldz; fstp; the stack check
	g32 model = macho_local_sym(img, "_CL_InterpolateModel"), interpolate = fastlibc_code_for("_interpolate", NULL);
	if (!model || !interpolate || memcmp(G2H(model + FOUND), found, sizeof found) || memcmp(G2H(model + DONE), done, sizeof done)) return 0;
	size_t size = (size_t)(exact_end - exact_start);
	g32 code = low_pages((uint32_t)size, PROT_READ | PROT_WRITE | PROT_EXEC);
	memcpy(G2H(code), exact_start, size);
	branch(code + (uint32_t)(exact_angles_rest - exact_start) - 1, 0xe9, angles + sizeof begin);
	branch(code + (uint32_t)(exact_interpolate_call - exact_start) - 1, 0xe8, interpolate);
	branch(code + (uint32_t)(exact_interpolate_done - exact_start) - 1, 0xe9, model + DONE);
	branch(code + (uint32_t)(exact_interpolate_rest - exact_start) - 1, 0xe9, model + FOUND + 9);
	branch(model + FOUND, 0xe9, code + (uint32_t)(exact_interpolate - exact_start));
	branch(solid + CALL, 0xe8, code + (uint32_t)(exact_is_zero - exact_start));
	branch(angles, 0xe9, code + (uint32_t)(exact_angles - exact_start));
	return 1;
}
#else
static int install(struct image *img) { (void)img; return PATCH_OFF; }
#endif

const struct guest_patch patch_goldsrc_exact = {
	.library = "hw.dylib",
	.sha256 = "df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a",
	.game = "GoldSrc",
	.what = "exact interpolation, zero sizes and normal angles without x87",
	.apply = install,
};
