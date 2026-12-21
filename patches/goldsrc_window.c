// The engine asks where its window is every frame. In fullscreen SDL then asks
// Cocoa for the window's frame and screen, which takes nine calls to the host.
// This keeps the answer while SDL's record of the window stays the same, and
// asks again at least every 64 frames for what that record does not show.
// MAC32_NO_WINDOW_CACHE=1 turns it off.
#include "../src/patches.h"
#include <string.h>
#include <sys/mman.h>

#if defined(__x86_64__)
extern const uint8_t display_index_start[], display_index_data1[], display_index_data2[], display_index_rest[], display_index_end[];
__asm__(
	".text\n.code32\n"
	"_display_index_start:\n"		// int (SDL_VideoDevice *, SDL_Window *)
	".byte 0xba\n"				// mov $data, %edx
	"_display_index_data1: .long 0\n"
	"movl 8(%esp), %ecx\n"
	"decl (%edx)\n"
	"js 1f\n"
	"cmpl 4(%edx), %ecx\n"
	"jne 1f\n"
	"movl 0x10(%ecx), %eax\n"		// x, y, w, h, flags
	"cmpl 8(%edx), %eax\n"
	"jne 1f\n"
	"movl 0x14(%ecx), %eax\n"
	"cmpl 12(%edx), %eax\n"
	"jne 1f\n"
	"movl 0x18(%ecx), %eax\n"
	"cmpl 16(%edx), %eax\n"
	"jne 1f\n"
	"movl 0x1c(%ecx), %eax\n"
	"cmpl 20(%edx), %eax\n"
	"jne 1f\n"
	"movl 0x30(%ecx), %eax\n"
	"cmpl 24(%edx), %eax\n"
	"jne 1f\n"
	"movl 28(%edx), %eax\n"
	"ret\n"

	"1: movl $0, (%edx)\n"
	"subl $4, %esp\n"			// the callee sees the stack aligned as before
	"pushl 12(%esp)\n"
	"pushl 12(%esp)\n"
	"call 2f\n"
	"addl $12, %esp\n"
	"testl %eax, %eax\n"
	"js 3f\n"
	".byte 0xba\n"
	"_display_index_data2: .long 0\n"
	"movl 8(%esp), %ecx\n"
	"movl %ecx, 4(%edx)\n"
	"movl %eax, 28(%edx)\n"
	"movl 0x10(%ecx), %eax\n"
	"movl %eax, 8(%edx)\n"
	"movl 0x14(%ecx), %eax\n"
	"movl %eax, 12(%edx)\n"
	"movl 0x18(%ecx), %eax\n"
	"movl %eax, 16(%edx)\n"
	"movl 0x1c(%ecx), %eax\n"
	"movl %eax, 20(%edx)\n"
	"movl 0x30(%ecx), %eax\n"
	"movl %eax, 24(%edx)\n"
	"movl $63, (%edx)\n"
	"movl 28(%edx), %eax\n"
	"3: ret\n"

	"2: pushl %ebp\n"			// the original's first four instructions
	"movl %esp, %ebp\n"
	"pushl %esi\n"
	"subl $0x94, %esp\n"
	".byte 0xe9\n"
	"_display_index_rest: .long 0\n"
	"_display_index_end:\n.code64\n");

static int apply(struct image *img)
{
	if (getenv("MAC32_NO_WINDOW_CACHE")) return PATCH_OFF;
	static const uint8_t begin[] = { 0x55, 0x89, 0xe5, 0x56, 0x81, 0xec, 0x94, 0, 0, 0 };
	g32 at = macho_local_sym(img, "_Cocoa_GetWindowDisplayIndex");
	if (!at || memcmp(G2H(at), begin, sizeof begin)) return 0;
	size_t size = (size_t)(display_index_end - display_index_start);
	g32 code = low_pages((uint32_t)size, PROT_READ | PROT_WRITE | PROT_EXEC), data = low_pages(32, PROT_READ | PROT_WRITE);
	uint8_t *p = G2H(code);
	memcpy(p, display_index_start, size);
	memcpy(p + (display_index_data1 - display_index_start), &data, 4);
	memcpy(p + (display_index_data2 - display_index_start), &data, 4);
	uint32_t rest = (uint32_t)(display_index_rest - display_index_start), rel = at + sizeof begin - (code + rest + 4);
	memcpy(p + rest, &rel, 4);
	uint8_t jump[] = { 0xe9, 0, 0, 0, 0 };
	rel = code - (at + 5);
	memcpy(jump + 1, &rel, 4);
	memcpy(G2H(at), jump, sizeof jump);
	return 1;
}
#else
static int apply(struct image *img) { (void)img; return PATCH_OFF; }
#endif

const struct guest_patch patch_goldsrc_window = {
	.library = "libSDL2-2.0.0.dylib",
	.sha256 = "0c3b392c687a35c58f3b0f170312612a5cb56ad7c8d37a1ba0c53861309ef496",
	.game = "GoldSrc SDL",
	.what = "remembers which screen the window is on",
	.apply = apply,
};
