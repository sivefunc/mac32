#include "../src/patches.h"
#include "../src/thunks.h"
#include <string.h>
#include <sys/mman.h>

static void relative(uint8_t *displacement, g32 target)
{
	uint32_t value = target - (H2G(displacement) + 4);
	memcpy(displacement, &value, sizeof value);
}

static int apply(struct image *img)
{
	const g32 flush = macho_local_sym(img, "__ZN13EngineSurface13drawFlushTextEv");
	const g32 count = macho_local_sym(img, "__ZL26g_iVertexBufferEntriesUsed");
	const g32 vertices = macho_local_sym(img, "__ZL14g_VertexBuffer");
	const uint8_t original[] = {0x8b, 0x7d, 0x08, 0x8b, 0x9e, 0xc2, 0x5e, 0x0c, 0x00};
	if (!flush || !count || !vertices || vertices != count + 4 ||
	    memcmp(G2H(flush + 0x1f), original, sizeof original)) return 0;
	// GoldSrc can resolve OpenGL lazily through SDL after this image is patched.
	host_lookup("_glVertexPointer");
	const g32 record = gl_batch_vgui_text_stub();
	if (!record) return 1;
	// ESI is the original PIC base and the outgoing stack area has room for two arguments.
	uint8_t instructions[] = {
		0x83,0x3d,0,0,0,0,0x04,         // cmp dword [count],4
		0x75,0x35,                      // jne original
		0x8b,0x7d,0x08,                 // mov edi,[ebp+8]
		0x31,0xc0,                      // xor eax,eax
		0xb0,0xff,                      // mov al,255
		0x2a,0x47,0x24,                 // sub al,[edi+36]
		0xc1,0xe0,0x08,                 // shl eax,8
		0x8a,0x47,0x20,                 // mov al,[edi+32]
		0xc1,0xe0,0x08,                 // shl eax,8
		0x8a,0x47,0x1c,                 // mov al,[edi+28]
		0xc1,0xe0,0x08,                 // shl eax,8
		0x8a,0x47,0x18,                 // mov al,[edi+24]
		0x89,0x44,0x24,0x04,            // mov [esp+4],eax
		0xc7,0x04,0x24,0,0,0,0,         // mov dword [esp],vertices
		0xe8,0,0,0,0,                   // call record
		0x85,0xc0,                      // test eax,eax
		0x74,0x05,                      // jz original
		0xe9,0,0,0,0,                   // jmp original count reset
	};
	uint8_t *stub = G2H(low_pages(256, PROT_READ | PROT_WRITE | PROT_EXEC));
	memcpy(stub, instructions, sizeof instructions);
	memcpy(stub + 2, &count, sizeof count);
	memcpy(stub + 44, &vertices, sizeof vertices);
	relative(stub + 49, record);
	relative(stub + 58, flush + 0x138);
	memcpy(stub + sizeof instructions, original, sizeof original);
	stub[sizeof instructions + sizeof original] = 0xe9;
	relative(stub + sizeof instructions + sizeof original + 1, flush + 0x1f + sizeof original);
	uint8_t *entry = G2H(flush + 0x1f);
	entry[0] = 0xe9;
	relative(entry + 1, H2G(stub));
	return 1;
}

const struct guest_patch patch_goldsrc_vgui_text = {
	.library = "hw.dylib",
	.sha256 = "df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a",
	.game = "GoldSrc",
	.what = "batches adjacent VGUI text glyphs",
	.apply = apply,
};
