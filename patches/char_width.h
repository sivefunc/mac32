// BaseUISurface::GetCharABCwide in one go. The engine asks for the widths of each
// character it draws three times, each through four calls and a tree search. This
// remembers where in the tree a character was and checks that it still is there.
// Whatever is not known yet goes to the original.
#include <string.h>
#include <sys/mman.h>

extern const uint8_t char_width_start[], char_width_end[], char_width_manager[], char_width_hint[],
	char_width_new_hint[], char_width_rest[];
__asm__(
	".text\n.code32\n"
	"_char_width_start:\n"			// (surface, font, character, int *a, int *b, int *c)
	"pushl %ebx\n"
	"pushl %esi\n"
	"pushl %edi\n"
	"movl 20(%esp), %edx\n"
	"movl 24(%esp), %ebx\n"
	"imull $0x3c, %edx, %eax\n"
	".byte 0x03, 0x05\n"			// addl manager, %eax: the CFontAmalgam
	"_char_width_manager: .long 0\n"
	"movl 12(%eax), %ecx\n"
	"movl (%eax), %esi\n"
	"1: decl %ecx\n"			// the first range with this character
	"js 9f\n"
	"cmpl %ebx, (%esi)\n"
	"jg 2f\n"
	"cmpl %ebx, 4(%esi)\n"
	"jge 3f\n"
	"2: addl $12, %esi\n"
	"jmp 1b\n"
	"3: movl 8(%esi), %esi\n"		// its COSXFont
	"testl %esi, %esi\n"
	"je 9f\n"
	"movl 0x4c(%esi), %edi\n"		// the nodes of its widths
	"andl $15, %edx\n"
	"shll $8, %edx\n"
	"movb %bl, %dl\n"
	".byte 0x0f, 0xb7, 0x0c, 0x55\n"	// movzwl hints(,%edx,2), %ecx
	"_char_width_hint: .long 0\n"
	"movzwl 0x5a(%esi), %eax\n"
	"cmpl %eax, %ecx\n"
	"jae 5f\n"
	"shll $4, %ecx\n"
	"addl %edi, %ecx\n"
	"cmpl %ebx, 8(%ecx)\n"
	"jne 5f\n"
	"4: movl 28(%esp), %edx\n"
	"movsbl 14(%ecx), %eax\n"
	"movl %eax, (%edx)\n"
	"movl 32(%esp), %edx\n"
	"movswl 12(%ecx), %eax\n"
	"movl %eax, (%edx)\n"
	"movl 36(%esp), %edx\n"
	"movsbl 15(%ecx), %eax\n"
	"movl %eax, (%edx)\n"
	"popl %edi\n"
	"popl %esi\n"
	"popl %ebx\n"
	"ret\n"
	"5: movzwl 0x58(%esi), %eax\n"		// search, from the root
	"6: cmpl $0xffff, %eax\n"
	"je 9f\n"
	"movl %eax, %ecx\n"
	"shll $4, %ecx\n"
	"addl %edi, %ecx\n"
	"cmpl 8(%ecx), %ebx\n"
	"je 8f\n"
	"jl 7f\n"
	"movzwl 2(%ecx), %eax\n"
	"jmp 6b\n"
	"7: movzwl (%ecx), %eax\n"
	"jmp 6b\n"
	"8: .byte 0x66, 0x89, 0x04, 0x55\n"	// movw %ax, hints(,%edx,2)
	"_char_width_new_hint: .long 0\n"
	"jmp 4b\n"
	"9: popl %edi\n"
	"popl %esi\n"
	"popl %ebx\n"
	"pushl %ebp\n"				// the original's first instructions
	"movl %esp, %ebp\n"
	"pushl %ebx\n"
	"pushl %edi\n"
	".byte 0xe9\n"
	"_char_width_rest: .long 0\n"
	"_char_width_end:\n.code64\n");

// The code for the original at this address, or 0 if it is not what is expected.
// The engine's code cannot run yet, so FontManager() is read: call .+5; pop %eax; lea manager(%eax),%eax; ret
static g32 char_width_code(g32 original, g32 font_manager)
{
	static const uint8_t get[] = { 0xe8, 0, 0, 0, 0, 0x58, 0x8d, 0x80 };
	if (!font_manager || memcmp(G2H(font_manager), get, sizeof get) || *(uint8_t *)G2H(font_manager + 12) != 0xc3) return 0;
	g32 manager;
	memcpy(&manager, G2H(font_manager + sizeof get), 4);
	manager += font_manager + 5;
	enum { HINTS = 16 * 256 * 2, PAGE = 4096 };
	static const uint8_t start[] = { 0x55, 0x89, 0xe5, 0x53, 0x57 };
	if (!original || memcmp(G2H(original), start, sizeof start)) return 0;
	size_t size = (size_t)(char_width_end - char_width_start);
	g32 code = low_pages(PAGE, PROT_READ | PROT_WRITE | PROT_EXEC), hints = low_pages(HINTS, PROT_READ | PROT_WRITE);
	if (!code || !hints) return 0;
	memcpy(G2H(code), char_width_start, size);
	uint32_t rest = original + sizeof start - (code + (uint32_t)size);
	memcpy(G2H(code + (g32)(char_width_manager - char_width_start)), &manager, 4);
	memcpy(G2H(code + (g32)(char_width_hint - char_width_start)), &hints, 4);
	memcpy(G2H(code + (g32)(char_width_new_hint - char_width_start)), &hints, 4);
	memcpy(G2H(code + (g32)(char_width_rest - char_width_start)), &rest, 4);
	return code;
}
