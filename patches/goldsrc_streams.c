// Lets a sentence be made of streamed sounds, and gives a streamed sound enough memory.
//
// A sound whose name starts with * is read from its file while it plays. Each channel has
// a place for that open file. Three things go wrong in the engine:
//  - S_CheckWavEnd loads the next word of a sentence without closing the file of the last
//    one, and the word is then read from that file.
//  - S_FreeChannel closes the file only on channels of the stream kind. A sentence plays on
//    another kind, so its last file stays open for the next streamed sound on the channel.
//  - All channels that play the same sound share one cache block, but S_LoadStreamSound makes
//    it only as large as what the first channel has read. Another one writes past its end.
// Together they overwrite the header of the next cache block, and the engine crashes in
// Cache_TryAlloc. The sentences of *buttons/blip1.wav and *buttons/blip2.wav do it.
#include "../src/patches.h"
#include <string.h>
#include <sys/mman.h>

enum {
	KIND = 0x15, STREAM = 0x1a, OTHERS = 0x78,	// S_FreeChannel: the test of the kind, and its two ways on
	NEXT_WORD = 0x1bd,				// S_CheckWavEnd: calll _S_LoadSound
	SIZE = 0x235,					// S_LoadStreamSound: the size of the block
};

static g32 place(uint8_t *code, unsigned size, const unsigned (*jumps)[2], unsigned count)
{
	const g32 at = low_pages(size, PROT_READ | PROT_WRITE | PROT_EXEC);
	for (unsigned i = 0; i < count; i++) {
		const uint32_t to = jumps[i][1] - (at + jumps[i][0] + 4);
		memcpy(code + jumps[i][0], &to, 4);
	}
	memcpy(G2H(at), code, size);
	return at;
}

static void jump(g32 from, uint8_t opcode, g32 to)
{
	const uint32_t by = to - (from + 5);
	*(uint8_t *)G2H(from) = opcode;
	memcpy(G2H(from + 1), &by, 4);
}

static int apply(struct image *img)
{
	static const uint8_t kind[] = { 0x83,0xf8,0x05, 0x75,0x5e, 0x89,0xf8 };			// cmpl $5, %eax; jne; movl %edi, %eax
	static const uint8_t others[] = { 0x8d,0x48,0xf9 };					// leal -7(%eax), %ecx
	static const uint8_t least[] = { 0xb9,0x18,0x80,0,0, 0x0f,0x4c,0xc8 };			// movl $0x8018, %ecx; cmovll %eax, %ecx
	const g32 release = macho_local_sym(img, "_S_FreeChannel"), end = macho_local_sym(img, "_S_CheckWavEnd"), stream = macho_local_sym(img, "_S_LoadStreamSound");
	const g32 load = macho_local_sym(img, "_S_LoadSound"), close = macho_local_sym(img, "_Wavstream_Close"), channels = macho_local_sym(img, "_channels");
	if (!release || !end || !stream || !load || !close || !channels) return 0;
	uint8_t call[5] = { 0xe8 };
	const uint32_t by = load - (end + NEXT_WORD + 5);
	memcpy(call + 1, &by, 4);
	if (memcmp(G2H(release + KIND), kind, sizeof kind) || memcmp(G2H(release + OTHERS), others, sizeof others)
		|| memcmp(G2H(end + NEXT_WORD), call, sizeof call) || memcmp(G2H(stream + SIZE), least, sizeof least)) return 0;

	// Wavstream_Close does nothing if the channel has no file.
	uint8_t freed[] = {
		0x83,0xf8,0x05,			// cmpl $5, %eax: the kind of the channel in edi
		0x0f,0x84,0,0,0,0,		// je: the engine closes the file itself
		0x89,0xf8,			// movl %edi, %eax
		0x2d,0,0,0,0,			// subl $channels, %eax
		0xc1,0xf8,0x06,			// sarl $6, %eax
		0x89,0x04,0x24,			// movl %eax, (%esp)
		0xe8,0,0,0,0,			// calll _Wavstream_Close
		0x8b,0x47,0x1c,			// movl 0x1c(%edi), %eax
		0xe9,0,0,0,0,			// jmp
	};
	memcpy(freed + 12, &channels, 4);
	uint8_t next[] = {
		0x8b,0x44,0x24,0x08,		// movl 8(%esp), %eax: the channel
		0x83,0xec,0x0c,			// subl $12, %esp
		0x2d,0,0,0,0,			// subl $channels, %eax
		0xc1,0xf8,0x06,			// sarl $6, %eax
		0x89,0x04,0x24,			// movl %eax, (%esp)
		0xe8,0,0,0,0,			// calll _Wavstream_Close
		0x83,0xc4,0x0c,			// addl $12, %esp
		0xe9,0,0,0,0,			// jmp _S_LoadSound
	};
	memcpy(next + 8, &channels, 4);
	jump(release + KIND, 0xe9, place(freed, sizeof freed, (const unsigned[][2]){ { 5, release + STREAM }, { 23, close }, { 31, release + OTHERS } }, 3));
	jump(end + NEXT_WORD, 0xe8, place(next, sizeof next, (const unsigned[][2]){ { 19, close }, { 27, load } }, 2));
	// The engine reads at most 0x8000 bytes at a time, so its largest block is enough for every channel.
	memcpy(G2H(stream + SIZE + 5), (const uint8_t[]){ 0x0f,0x1f,0x00 }, 3);
	return 1;
}

const struct guest_patch patch_goldsrc_streams = {
	.library = "hw.dylib",
	.sha256 = "df2a9e439cd6bbd0110741336e96b97824c777e092e6c4cb8e6fce75c41fbd6a", .tested_games = CS16 | HALF_LIFE,
	.game = "GoldSrc",
	.what = "closes the files of streamed sounds and gives them enough memory",
	.apply = apply,
};
