// The light on models without x87.
//
// To light a model the engine follows five lines through the map to the first
// lit surface, and one towards the sun: RecursiveLightPoint and SurfaceAtPoint
// go down the BSP tree and call themselves at every split. guest/fastlibc.c has
// both as loops in SSE2. Like the translated copies of patches/goldsrc_x87.c
// they compute in double, so this too is for drawing only and not bit-exact at
// the game's 64-bit precision; tools/test-goldsrc-light.c checks that they give
// what those copies give, and what the engine gives at 53 bits, to the last bit.
// SurfaceAtPoint also finds the texture a player walks on. That caller keeps
// the original; only the one that lights models is changed.
//
// R_GLStudioDrawPoints calls R_LightStrength for every point of a model, even
// if no lamp is near, when there is nothing to do. That loop is now a function
// too, exact to the last bit.
//
// Part of MAC32_X87SSE=1.
#include "../src/patches.h"
#include "../src/thunks.h"
#include <string.h>
#include <sys/mman.h>

#if defined(__x86_64__)
extern const uint8_t light_start[], light_point[], light_point_globals[], light_point_call[], light_loop[],
	light_loop_globals[], light_loop_call[], light_loop_rest[], light_end[];
__asm__(
	".text\n.code32\n"
	// colorVec RecursiveLightPoint(node, start, end): the caller passes the place for the result, the callee drops it
	"_light_start:\n"
	"_light_point:\n"
	"subl $8, %esp\n"
	"pushl 24(%esp)\n"
	"pushl 24(%esp)\n"
	"pushl 24(%esp)\n"
	"pushl 24(%esp)\n"
	".byte 0x68\n"
	"_light_point_globals: .long 0\n"
	".byte 0xe8\n"
	"_light_point_call: .long 0\n"
	"addl $28, %esp\n"
	"movl 4(%esp), %eax\n"
	"ret $4\n"

	// the loop: eax = the model part, edx = its points, edi = where the results go
	".p2align 4\n"
	"_light_loop:\n"
	"pushl %eax\n"
	"subl $8, %esp\n"
	"pushl 0x50(%eax)\n"
	"pushl %edi\n"
	"pushl %edx\n"
	"pushl -0x58(%ebp)\n"
	".byte 0x68\n"
	"_light_loop_globals: .long 0\n"
	".byte 0xe8\n"
	"_light_loop_call: .long 0\n"
	"addl $28, %esp\n"
	"popl %eax\n"
	".byte 0xe9\n"
	"_light_loop_rest: .long 0\n"
	"_light_end:\n.code64\n");

static void branch(g32 at, uint8_t op, g32 to)
{
	uint8_t *p = G2H(at);
	uint32_t rel = to - (at + 5);
	p[0] = op;
	memcpy(p + 1, &rel, 4);
}
enum { POINT_PIC = 0xe, STRENGTH_PIC = 0xc, SUN = 0x1df, LOOP = 0x2b0, LOOP_DONE = 0x2df };
static g32 word(g32 at) { g32 v; memcpy(&v, G2H(at), 4); return v; }

static int install(struct image *img)
{
	const char *enabled = getenv("MAC32_X87SSE");
	if (!enabled || strcmp(enabled, "1")) return PATCH_OFF;
	g32 point = macho_local_sym(img, "_RecursiveLightPoint"), surface = macho_local_sym(img, "_SurfaceAtPoint"),
	    lighting = macho_local_sym(img, "_R_StudioDynamicLight"), strength = macho_local_sym(img, "_R_LightStrength"),
	    draw = macho_local_sym(img, "_R_GLStudioDrawPoints");
	g32 fast_point = fastlibc_code_for("_light_point", NULL), fast_surface = fastlibc_code_for("_surface_at", NULL),
	    fast_strengths = fastlibc_code_for("_light_strengths", NULL);
	if (!point || !surface || !lighting || !strength || !draw || !fast_point || !fast_surface || !fast_strengths) return 0;

	static const uint8_t point_begin[] = { 0x55, 0x89, 0xe5, 0x53, 0x57, 0x56, 0x83, 0xec, 0x6c, 0xe8, 0, 0, 0, 0, 0x59 };
	static const uint8_t strength_begin[] = { 0x55, 0x53, 0x57, 0x56, 0x83, 0xec, 0x28, 0xe8, 0, 0, 0, 0, 0x58 };
	static const uint8_t loop[] = {
		0x89,0x55,0xb4,0x8b,0x45,0xa8,0x0f,0xb6,0x04,0x30,0x89,0x7c,0x24,0x08,0x89,0x54,
		0x24,0x04,0x89,0x04,0x24,0xe8,0xf6,0xb5,0xff,0xff,0x8b,0x55,0xb4,0x46,0x83,0xc2,
		0x0c,0x8b,0x83,0xa7,0xbe,0x17,0x00,0x83,0xc7,0x30,0x3b,0x70,0x50,0x7c,0xd1,
	};
	if (memcmp(G2H(point), point_begin, sizeof point_begin) || memcmp(G2H(strength), strength_begin, sizeof strength_begin) ||
	    memcmp(G2H(draw + LOOP), loop, sizeof loop) || *(uint8_t *)G2H(lighting + SUN) != 0xe8 ||
	    lighting + SUN + 5 + word(lighting + SUN + 1) != surface) return 0;

	g32 globals = low_pages(4096, PROT_READ | PROT_WRITE);
	uint32_t *g = G2H(globals);
	g[0] = word(point + POINT_PIC + 0xa97c6);		// lightspot
	g[1] = word(point + POINT_PIC + 0xaaa72);		// lightplane
	g[2] = word(point + POINT_PIC + 0xa947e);		// cl
	g[3] = word(point + POINT_PIC + 0xaaa02);		// d_lightstylevalue
	g[4] = word(strength + STRENGTH_PIC + 0x14d178);	// the number of the model being drawn
	g[5] = strength + STRENGTH_PIC + 0x187c04;		// lightage
	g[6] = strength + STRENGTH_PIC + 0x187e04;		// numlights
	g[7] = strength + STRENGTH_PIC + 0x187e14;		// lightbonepos
	g[8] = strength;
	if (g[0] != macho_local_sym(img, "_lightspot") || g[5] != macho_local_sym(img, "_lightage") ||
	    g[6] != macho_local_sym(img, "_numlights") || g[7] != macho_local_sym(img, "_lightbonepos")) return 0;

	size_t size = (size_t)(light_end - light_start);
	g32 code = low_pages((uint32_t)size, PROT_READ | PROT_WRITE | PROT_EXEC);
#define AT(label) (code + (uint32_t)(label - light_start))
	memcpy(G2H(code), light_start, size);
	memcpy(G2H(AT(light_point_globals)), &globals, 4);
	branch(AT(light_point_call) - 1, 0xe8, fast_point);
	g32 strengths = globals + 16;
	memcpy(G2H(AT(light_loop_globals)), &strengths, 4);
	branch(AT(light_loop_call) - 1, 0xe8, fast_strengths);
	branch(AT(light_loop_rest) - 1, 0xe9, draw + LOOP_DONE);
	branch(point, 0xe9, AT(light_point));
	branch(lighting + SUN, 0xe8, fast_surface);
	branch(draw + LOOP, 0xe9, AT(light_loop));
#undef AT
	return 1;
}
#else
static int install(struct image *img) { (void)img; return PATCH_OFF; }
#endif

const struct guest_patch patch_goldsrc_light = {
	.library = "hw.dylib",
	.sha256 = "df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a",
	.game = "GoldSrc",
	.what = "light on models without x87 (MAC32_X87SSE)",
	.apply = install,
};
