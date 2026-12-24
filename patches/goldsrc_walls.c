// Put a wall into the GL queue as one command instead of three for each corner.
//
// R_DrawSequentialPoly draws nearly every wall of the map with glBegin, two texture
// coordinates and a position for each corner, and glEnd: about 5,000 calls a frame.
// The corners are already in memory as the seven floats those calls pass on. The
// code below copies them to the queue in one go; gl_batch.c draws them.
//
// Walls with a moving or a detail texture, other texture units, a thread that is not
// the queue's or a full queue: the engine's own loop draws those, as before.
#include "../src/gl_lightmaps.h"
#include "../src/patches.h"
#include "../src/thunks.h"
#include <string.h>
#include <sys/mman.h>

extern const uint8_t goldsrc_wall_start[], goldsrc_wall_end[];

// Called in place of glBegin, from the middle of the function: ebp is its frame, edi
// the surface, ebx its data. Sets what the skipped code would have. ecx: 1 if done.
// The 0x5afe.... numbers stand for addresses, filled in when the code is copied.
__asm__(
	".text\n\t"
	".code32\n\t"
	".globl _goldsrc_wall_start, _goldsrc_wall_end\n\t"
	"_goldsrc_wall_start:\n\t"
	"movl -0x30(%ebp), %eax\n\t"		// the corners: struct glpoly
	"leal 0x10(%eax), %ecx\n\t"
	"movl %ecx, -0x58(%ebp)\n\t"
	"movl %ebx, -0x4c(%ebp)\n\t"
	"cmpl $0, -0x34(%ebp)\n\t"		// a detail texture
	"jne 9f\n\t"
	"testb $0x20, 8(%edi)\n\t"		// a conveyor belt
	"jne 9f\n\t"
	"cmpl $0x84c0, 0x5afe0000\n\t"
	"jne 9f\n\t"
	"cmpl $0x84c1, 0x5afe0001\n\t"
	"jne 9f\n\t"
	"cmpl 0x5afe0002, %esp\n\t"
	"jb 9f\n\t"
	"cmpl 0x5afe0003, %esp\n\t"
	"jae 9f\n\t"
	"cmpl $1, 0x5afe0004\n\t"
	"jne 9f\n\t"
	"movl 0x5afe0005, %edx\n\t"
	"cmpl $0x5afe0006, %edx\n\t"
	"jae 9f\n\t"
	"movl 8(%eax), %ecx\n\t"		// how many: 1 to 64
	"decl %ecx\n\t"
	"cmpl $63, %ecx\n\t"
	"ja 9f\n\t"
	"incl %ecx\n\t"
	"pushl %esi\n\t"
	"movl 0x5afe0007, %esi\n\t"
	"cmpl $0x5afe0008, %esi\n\t"
	"ja 8f\n\t"
	"movl $0x5afe0009, (%edx)\n\t"
	"movl %ecx, 4(%edx)\n\t"
	"movl %esi, 8(%edx)\n\t"
	"addl $20, %edx\n\t"
	"movl %edx, 0x5afe0005\n\t"
	"1: movups 16(%eax), %xmm0\n\t"
	"movups 28(%eax), %xmm1\n\t"
	"movups %xmm0, (%esi)\n\t"
	"movups %xmm1, 12(%esi)\n\t"
	"addl $28, %eax\n\t"
	"addl $28, %esi\n\t"
	"decl %ecx\n\t"
	"jnz 1b\n\t"
	"movl %esi, 0x5afe0007\n\t"
	"popl %esi\n\t"
	"movl $1, %ecx\n\t"
	"retl\n\t"
	"8: popl %esi\n\t"
	"9: subl $12, %esp\n\t"
	"movl $9, (%esp)\n\t"			// GL_POLYGON
	"movl -0x5c(%ebp), %eax\n\t"
	"calll *(%eax)\n\t"
	"addl $12, %esp\n\t"
	"movl -0x30(%ebp), %eax\n\t"
	"xorl %ecx, %ecx\n\t"
	"retl\n\t"
	"_goldsrc_wall_end:\n\t"
	".code64\n");

static int apply(struct image *img)
{
	struct gl_wall_queue q;
	if (!gl_batch_wall_queue(&q)) return PATCH_OFF;
	const g32 fn = macho_local_sym(img, "_R_DrawSequentialPoly");
	const g32 unit0 = macho_local_sym(img, "_TEXTURE0_SGIS"), unit1 = macho_local_sym(img, "_TEXTURE1_SGIS");
	if (!fn || !unit0 || !unit1) return 0;

	enum { BEGIN = 0x76c, LOOP = 0x80a, SPARE = 0x903, END = 0x982, DONE = 0x98a };
	static const uint8_t begin[] = {
		0xc7,0x04,0x24,9,0,0,0,	// movl $9,(%esp)
		0xff,0x10,		// call *(%eax)
		0x8b,0x45,0xd0,		// mov -0x30(%ebp),%eax
		0x8d,0x48,0x10,		// lea 0x10(%eax),%ecx
		0x89,0x4d,0xa8,		// mov %ecx,-0x58(%ebp)
		0xf6,0x47,0x08,0x20,	// testb $0x20,8(%edi)
	};
	static const uint8_t loop[] = { 0x89,0x5d,0xb4,0x83,0x78,0x08,0 };	// mov %ebx,-0x4c(%ebp); cmpl $0,8(%eax)
	static const uint8_t spare[13] = { 0x66,0x66,0x66,0x66,0x2e,0x0f,0x1f,0x84 };	// a long nop
	static const uint8_t end[] = {
		0x8b,0xb3,0x76,0x02,0x0b,0,	// mov 0xb0276(%ebx),%esi
		0xff,0x16,			// call *(%esi): glEnd
		0x83,0x7d,0xcc,0,		// cmpl $0,-0x34(%ebp)
	};
	uint8_t *code = G2H(fn);
	if (memcmp(code + BEGIN, begin, sizeof begin) || memcmp(code + LOOP, loop, sizeof loop) ||
	    memcmp(code + SPARE, spare, sizeof spare) || memcmp(code + END, end, sizeof end)) return 0;

	const uint32_t values[] = {
		unit0, unit1, q.stack_lo, q.stack_hi, q.active, q.write, q.end, q.corner, q.last_corner, q.opcode,
	};
	const size_t size = goldsrc_wall_end - goldsrc_wall_start;
	const g32 stub = low_pages(size, PROT_READ | PROT_WRITE | PROT_EXEC);
	uint8_t *copy = G2H(stub);
	memcpy(copy, goldsrc_wall_start, size);
	unsigned filled = 0;
	for (size_t i = 0; i + 4 <= size; i++) {
		uint32_t v;
		memcpy(&v, copy + i, 4);
		if (v - 0x5afe0000 >= sizeof values / sizeof values[0]) continue;
		memcpy(copy + i, values + (v - 0x5afe0000), 4);
		filled++, i += 3;
	}
	if (filled != 12) return 0;

	uint32_t to = stub - (fn + BEGIN + 5);
	uint8_t call[18] = { 0xe8,0,0,0,0, 0x85,0xc9, 0x0f,0x85,0,0,0,0, 0x0f,0x1f,0x44,0,0 };	// call; test %ecx,%ecx; jne; nop
	memcpy(call + 1, &to, 4);
	to = SPARE + 2 - (BEGIN + 13);
	memcpy(call + 9, &to, 4);
	// on to just after glEnd, with esi as it is there
	uint8_t done[13] = { 0xeb,11, 0x8b,0xb3,0x76,0x02,0x0b,0, 0xe9 };
	to = DONE - (SPARE + 13);
	memcpy(done + 9, &to, 4);
	memcpy(code + SPARE, done, sizeof done);
	memcpy(code + BEGIN, call, sizeof call);
	const g32 maps = macho_local_sym(img, "_lightmaps");
	if (maps) lightmaps_source(maps, 64 * 128 * 128 * 4);
	return 1;
}

const struct guest_patch patch_goldsrc_walls = {
	.library = "hw.dylib",
	.sha256 = "df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a",
	.game = "GoldSrc",
	.what = "queues each wall as one command",
	.apply = apply,
};
