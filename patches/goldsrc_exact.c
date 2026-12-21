// Shortcuts in the engine that give exactly the result the original gives, so
// they may also be used by code that movement and prediction depend on. Each
// old floating-point (x87) instruction costs about 20 ns under Rosetta.
// MAC32_NO_EXACT=1 turns them off.
#include "../src/patches.h"
#include "../src/thunks.h"
#include <math.h>
#include <string.h>
#include <sys/mman.h>

#if defined(__x86_64__)
extern const uint8_t exact_start[], exact_is_zero[], exact_angles[], exact_angles_rest[], exact_interpolate[], exact_interpolate_call[],
                     exact_interpolate_done[], exact_interpolate_rest[], exact_line[], exact_line_call[], exact_line_rest[],
                     exact_point[], exact_point_call[], exact_point_rest[], exact_ma[], exact_ma_call[],
                     exact_things[], exact_things_globals[], exact_things_call[], exact_things_done[], exact_things_first[], exact_things_next[],
                     exact_axes[], exact_axes_call[], exact_axes_constant[], exact_axes_rest[], exact_end[];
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

	// int PM_RecursiveHullCheck(hull, num, p1f, p2f, p1, p2, trace)
	".p2align 4\n"
	"_exact_line:\n"
	"pushl 28(%esp)\n"
	"pushl 28(%esp)\n"
	"pushl 28(%esp)\n"
	"pushl 28(%esp)\n"
	"pushl 28(%esp)\n"
	"pushl 28(%esp)\n"
	"pushl 28(%esp)\n"
	".byte 0xe8\n"
	"_exact_line_call: .long 0\n"
	"addl $28, %esp\n"
	"cmpl $2, %eax\n"
	"je 4f\n"
	"ret\n"
	"4: pushl %ebp\n"			// the original's first five instructions
	"movl %esp, %ebp\n"
	"pushl %ebx\n"
	"pushl %edi\n"
	"pushl %esi\n"
	".byte 0xe9\n"
	"_exact_line_rest: .long 0\n"

	// int PM_HullPointContents(hull, num, p)
	".p2align 4\n"
	"_exact_point:\n"
	"pushl 12(%esp)\n"
	"pushl 12(%esp)\n"
	"pushl 12(%esp)\n"
	".byte 0xe8\n"
	"_exact_point_call: .long 0\n"
	"addl $12, %esp\n"
	"testl %eax, %eax\n"
	"jns 7f\n"
	"ret\n"
	"7: movl %eax, 8(%esp)\n"
	"pushl %ebp\n"				// the original's first five instructions
	"movl %esp, %ebp\n"
	"pushl %ebx\n"
	"pushl %edi\n"
	"pushl %esi\n"
	".byte 0xe9\n"
	"_exact_point_rest: .long 0\n"

	// The loop over physents in _PM_PlayerTrace; %ebx is the number of the next one
	".p2align 4\n"
	"_exact_things:\n"
	".byte 0x68\n"				// pushl globals
	"_exact_things_globals: .long 0\n"
	"pushl %ebx\n"
	"pushl %ebp\n"
	".byte 0xe8\n"
	"_exact_things_call: .long 0\n"
	"addl $12, %esp\n"
	"movl %eax, %ebx\n"
	"cmpl 0x18(%ebp), %eax\n"
	"jl 10f\n"
	".byte 0xe9\n"
	"_exact_things_done: .long 0\n"
	"10: movl 0x1c(%ebp), %edx\n"
	"movl 0x24(%ebp), %ecx\n"
	"testl %ebx, %ebx\n"			// the two instructions replaced
	"jnz 11f\n"
	".byte 0xe9\n"
	"_exact_things_first: .long 0\n"
	"11: .byte 0xe9\n"
	"_exact_things_next: .long 0\n"

	// void VectorMA(a, scale, b, out)
	".p2align 4\n"
	"_exact_ma:\n"
	"pushl 16(%esp)\n"
	"pushl 16(%esp)\n"
	"pushl 16(%esp)\n"
	"pushl 16(%esp)\n"
	".byte 0xe8\n"
	"_exact_ma_call: .long 0\n"
	"addl $16, %esp\n"
	"testl %eax, %eax\n"
	"jz 8f\n"
	"ret\n"
	"8: movl 16(%esp), %eax\n"		// the original
	"movl 4(%esp), %ecx\n"
	"movl 12(%esp), %edx\n"
	"flds 8(%esp)\n"
	"fld %st(0)\n fmuls (%edx)\n fadds (%ecx)\n fstps (%eax)\n"
	"fld %st(0)\n fmuls 4(%edx)\n fadds 4(%ecx)\n fstps 4(%eax)\n"
	"fmuls 8(%edx)\n fadds 8(%ecx)\n fstps 8(%eax)\n"
	"ret\n"

	// AngleVectors, after the call that may change its four pointers
	".p2align 4\n"
	"_exact_axes:\n"
	"leal -0x18(%ebp), %eax\n"
	"movl %eax, (%esp)\n"
	".byte 0xe8\n"
	"_exact_axes_call: .long 0\n"
	"testl %eax, %eax\n"
	"jz 9f\n"
	"addl $0x70, %esp\n"
	"popl %esi\n"
	"popl %edi\n"
	"popl %ebp\n"
	"ret\n"
	"9: movl -0xc(%ebp), %esi\n"		// the two instructions replaced
	".byte 0xdd, 0x05\n"			// fldl constant
	"_exact_axes_constant: .long 0\n"
	".byte 0xe9\n"
	"_exact_axes_rest: .long 0\n"
	"_exact_end:\n.code64\n");

// x + y to float, where x is rounded from a product of three floats and y is an exact product
static int sum(double x, double y, float *out)
{
	double r = x + y, error = (fabs(x) + fabs(y)) * 0x1p-51;
	float low = (float)(r - error), high = (float)(r + error);
	*out = x == 0 && y == 0 ? (float)r : low;
	return (x == 0 && y == 0) || (low == high && low != 0);
}
static double per_degree;

// axes(up, right, forward, angles): 1, or 0 if a rounding could differ from the original's
static void axes(uint32_t *a, struct hres *r)
{
	const g32 *at = G2H(a[0]);
	const float *angles = G2H(at[3]);
	float s[3], c[3], right[3], up[3];
	r->rax = 0;
	static const int order[3] = { 1, 0, 2 };
	for (int k = 0; k < 3; k++) {
		int i = order[k];
		double exact = per_degree * angles[i], error = fabs(exact) * 0x1p-51;
		float low = (float)(exact - error), high = (float)(exact + error);
		if (!(low == high)) return;
		s[i] = (float)sin((double)low), c[i] = (float)cos((double)low);
	}
	double sp = s[0], cp = c[0], sy = s[1], cy = c[1], sr = s[2], cr = c[2], t = sp * -sr, q = cr * sp;
	if (at[1] && !(sum(t * cy, cr * sy, &right[0]) && sum(t * sy, -(cr * cy), &right[1]))) return;
	if (at[0] && !(sum(q * cy, sr * sy, &up[0]) && sum(q * sy, -(sr * cy), &up[1]))) return;
	if (at[2]) {
		float *forward = G2H(at[2]);
		forward[0] = (float)(cp * cy), forward[1] = (float)(cp * sy), forward[2] = -s[0];
	}
	if (at[1]) right[2] = (float)(-sr * cp), memcpy(G2H(at[1]), right, sizeof right);
	if (at[0]) up[2] = (float)(cr * cp), memcpy(G2H(at[0]), up, sizeof up);
	r->rax = 1;
}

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
	g32 line = macho_local_sym(img, "_PM_RecursiveHullCheck"), point = macho_local_sym(img, "_PM_HullPointContents");
	g32 hull_line = fastlibc_code_for("_hull_trace", NULL), hull_point = fastlibc_code_for("_hull_point", NULL);
	static const uint8_t line_begin[] = { 0x55, 0x89, 0xe5, 0x53, 0x57, 0x56, 0x83, 0xec, 0x6c }, point_begin[] = { 0x55, 0x89, 0xe5, 0x53, 0x57, 0x56, 0x83, 0xec, 0x0c };
	enum { KEPT = 6 };
	if (!line || !point || !hull_line || !hull_point || memcmp(G2H(line), line_begin, sizeof line_begin)
	    || memcmp(G2H(point), point_begin, sizeof point_begin)) return 0;
	g32 ma = macho_local_sym(img, "_VectorMA"), vectors = macho_local_sym(img, "_AngleVectors"), vector_ma = fastlibc_code_for("_vector_ma", NULL);
	static const uint8_t ma_begin[] = { 0x8b, 0x44, 0x24, 0x10, 0x8b, 0x4c, 0x24, 0x04, 0x8b, 0x54, 0x24, 0x0c, 0xd9, 0x44, 0x24, 0x08 };
	enum { AXES = 0x4a, AXES_REST = AXES + 9, AXES_PIC = 0xd };
	static const uint8_t at_axes[] = { 0x8b, 0x75, 0xf4, 0xdd, 0x87 };
	if (!ma || !vectors || !vector_ma || memcmp(G2H(ma), ma_begin, sizeof ma_begin) || memcmp(G2H(vectors + AXES), at_axes, sizeof at_axes)) return 0;
	uint32_t constant;
	memcpy(&constant, G2H(vectors + AXES + 5), 4);
	constant += vectors + AXES_PIC;
	memcpy(&per_degree, G2H(constant), 8);
	static struct hfn native_axes = R("mac32_goldsrc_angle_vectors", axes);
	enum { TRACE_PIC = 0x11, THINGS = 0xa30, THINGS_FIRST = 0xc0, THINGS_NEXT = 0xa38, THINGS_DONE = 0xa45 };
	static const uint8_t at_things[] = { 0x85, 0xdb, 0x0f, 0x84, 0x88, 0xf6, 0xff, 0xff };		// test %ebx, %ebx; je first
	g32 trace = macho_local_sym(img, "__PM_PlayerTrace"), player_trace = fastlibc_code_for("_player_trace", NULL);
	if (!trace || !player_trace || memcmp(G2H(trace + THINGS), at_things, sizeof at_things)) return 0;
	g32 pointers[5];
	static const uint32_t pointers_at[5] = { 0x15b597, 0x15b4c7, 0x15b4c3, 0x15b59f, 0x15b5a3 };	// &pmove, player_mins, player_maxs, box_hull, box_planes
	for (int i = 0; i < 5; i++) memcpy(&pointers[i], G2H(trace + TRACE_PIC + pointers_at[i]), 4);
	g32 globals = low_pages(4096, PROT_READ | PROT_WRITE);
	memcpy(G2H(globals), pointers, sizeof pointers);
	size_t size = (size_t)(exact_end - exact_start);
	g32 code = low_pages((uint32_t)size, PROT_READ | PROT_WRITE | PROT_EXEC);
	memcpy(G2H(code), exact_start, size);
	branch(code + (uint32_t)(exact_angles_rest - exact_start) - 1, 0xe9, angles + sizeof begin);
	branch(code + (uint32_t)(exact_interpolate_call - exact_start) - 1, 0xe8, interpolate);
	branch(code + (uint32_t)(exact_interpolate_done - exact_start) - 1, 0xe9, model + DONE);
	branch(code + (uint32_t)(exact_interpolate_rest - exact_start) - 1, 0xe9, model + FOUND + 9);
	branch(code + (uint32_t)(exact_line_call - exact_start) - 1, 0xe8, hull_line);
	branch(code + (uint32_t)(exact_line_rest - exact_start) - 1, 0xe9, line + KEPT);
	branch(code + (uint32_t)(exact_point_call - exact_start) - 1, 0xe8, hull_point);
	branch(code + (uint32_t)(exact_point_rest - exact_start) - 1, 0xe9, point + KEPT);
	branch(code + (uint32_t)(exact_ma_call - exact_start) - 1, 0xe8, vector_ma);
	branch(code + (uint32_t)(exact_axes_call - exact_start) - 1, 0xe8, hfn_stub(&native_axes));
	branch(code + (uint32_t)(exact_axes_rest - exact_start) - 1, 0xe9, vectors + AXES_REST);
	memcpy(G2H(code + (uint32_t)(exact_axes_constant - exact_start)), &constant, 4);
	branch(ma, 0xe9, code + (uint32_t)(exact_ma - exact_start));
	branch(vectors + AXES, 0xe9, code + (uint32_t)(exact_axes - exact_start));
	memcpy(G2H(code + (uint32_t)(exact_things_globals - exact_start)), &globals, 4);
	branch(code + (uint32_t)(exact_things_call - exact_start) - 1, 0xe8, player_trace);
	branch(code + (uint32_t)(exact_things_done - exact_start) - 1, 0xe9, trace + THINGS_DONE);
	branch(code + (uint32_t)(exact_things_first - exact_start) - 1, 0xe9, trace + THINGS_FIRST);
	branch(code + (uint32_t)(exact_things_next - exact_start) - 1, 0xe9, trace + THINGS_NEXT);
	branch(trace + THINGS, 0xe9, code + (uint32_t)(exact_things - exact_start));
	branch(line, 0xe9, code + (uint32_t)(exact_line - exact_start));
	branch(point, 0xe9, code + (uint32_t)(exact_point - exact_start));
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
	.what = "exact interpolation, hull checks and vector math without x87",
	.apply = install,
};
