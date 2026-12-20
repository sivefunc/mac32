// Build and run on macOS with Rosetta 2 and the i386 hw.dylib named by the patch:
// xcrun clang -arch x86_64 -O2 -Wall -Wextra -Werror -Wl,-pagezero_size,0x1000 tools/test-goldsrc-particles.c src/tramp.s -o /tmp/mac32-test-goldsrc-particles
// codesign --force --sign - /tmp/mac32-test-goldsrc-particles
// arch -x86_64 /tmp/mac32-test-goldsrc-particles "$HOME/Library/Application Support/Steam/steamapps/common/Half-Life/hw.dylib"
#include <architecture/i386/table.h>
#include <assert.h>
#include <CommonCrypto/CommonDigest.h>
#include <fcntl.h>
#include <i386/user_ldt.h>
#include <immintrin.h>
#include <pthread.h>
#include <unistd.h>
#include "../patches/goldsrc_particles.c"

enum {
	base = 0x60000000, map_size = 0x800000, pic = base + 0xdfca1,
	trampoline = base + 0x400000, geometry = base + 0x404000,
	runner = base + 0x405000, guest_stack = base + 0x500000,
	original_submit = base + 0x413000,
	origin_end = base + 0x610000, direction_end = base + 0x612000, particle_end = base + 0x614000,
	frame = base + 0x605000, output = base + 0x606000,
	queue = base + 0x608000, qgl = base + 0x609000,
};
static const uint32_t starts[] = {0xdff60, 0xe0160, 0xe01a9};
static const uint32_t ends[] = {0xdffb2, 0xe0190, 0xe01d3};

g32 low_pages(uint32_t size, int prot)
{
	assert(size == 4096 && prot == (PROT_READ | PROT_WRITE | PROT_EXEC));
	return geometry;
}

g32 macho_local_sym(struct image *img, const char *name)
{
	(void)img;
	return strcmp(name, "_R_DrawParticles") ? 0 : base + 0xdfc90;
}

g32 host_lookup(const char *name)
{
	static const char *names[] = {"_glColor3ubv", "_glTexCoord2f", "_glVertex3fv", "_glVertex3f"};
	for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++)
		if (!strcmp(name, names[i])) return qgl + 32 + 4 * i;
	return 0;
}

int gl_batch_particle_queue(struct gl_particle_queue *descriptor)
{
	*descriptor = (struct gl_particle_queue){queue, queue + 16, 99};
	return 1;
}

extern const uint8_t test_start[], test_end[], test_project[], test_corner[], test_submit_return[];
__asm__(
	".text\n\t.code32\n\t"
	"_test_start:\n\t"
	"push %ebp\n\t"
	"push %esi\n\t"
	"push %edi\n\t"
	"push %ebx\n\t"
	"mov 20(%esp), %eax\n\t"
	"mov 24(%esp), %ebp\n\t"
	"mov 28(%esp), %esi\n\t"
	"mov 32(%esp), %edi\n\t"
	"mov 36(%esp), %ebx\n\t"
	"sub $12, %esp\n\t"
	"cmpl $0, 52(%esp)\n\t"
	"je 2f\n\t"
	"fnclex\n\t"
	"fld1\n\t"
	"2: jmp *%eax\n\t"
	"_test_project:\n\t"
	"mov -0xcc(%ebp), %eax\n\t"
	"mov %eax, (%ebx)\n\t"
	"jmp 1f\n\t"
	"_test_corner:\n\t"
	"mov (%esp), %eax\n\t"
	"mov %eax, (%ebx)\n\t"
	"mov 4(%esp), %eax\n\t"
	"mov %eax, 4(%ebx)\n\t"
	"mov 8(%esp), %eax\n\t"
	"mov %eax, 8(%ebx)\n\t"
	"jmp 1f\n\t"
	"_test_submit_return:\n\t"
	"mov 48(%esp), %eax\n\t"
	"mov %ebx, (%eax)\n\t"
	"mov %esi, 4(%eax)\n\t"
	"mov %edi, 8(%eax)\n\t"
	"mov %ebp, 12(%eax)\n\t"
	"fnstcw 16(%eax)\n\t"
	"fnstsw 18(%eax)\n\t"
	"stmxcsr 20(%eax)\n\t"
	"cmpl $0, 52(%esp)\n\t"
	"je 1f\n\t"
	"fstpl 24(%eax)\n\t"
	"1: add $12, %esp\n\t"
	"pop %ebx\n\t"
	"pop %edi\n\t"
	"pop %esi\n\t"
	"pop %ebp\n\t"
	"ret\n\t"
	"_test_end:\n\t"
	".code64\n");

extern const uint8_t t_start[], t_end[], t_call32[], t_cs32[], t_tsd_off[];
static uint64_t (*call32)(g32 ip, g32 stack, double *st0);

static size_t offset(const uint8_t *start, const uint8_t *label)
{
	return (uintptr_t)label - (uintptr_t)start;
}

static void init_runner(void)
{
	union ldt_entry entry = {0};
	entry.code.limit00 = 0xffff;
	entry.code.limit16 = 0xf;
	entry.code.type = DESC_CODE_READ;
	entry.code.dpl = 3;
	entry.code.present = 1;
	entry.code.opsz = 1;
	entry.code.granular = 1;
	int selector = -1;
	for (int i = 16; i < 8192 && selector < 0; i++)
		selector = i386_set_ldt(i, &entry, 1);
	assert(selector >= 0);
	pthread_key_t key;
	assert(pthread_key_create(&key, NULL) == 0);

	memcpy(G2H(trampoline), t_start, offset(t_start, t_end));
	*(uint16_t *)G2H(trampoline + offset(t_start, t_cs32)) = (selector << 3) | 7;
	*(uint64_t *)G2H(trampoline + offset(t_start, t_tsd_off)) = key * 8;
	call32 = G2H(trampoline + offset(t_start, t_call32));
	memcpy(G2H(runner), test_start, offset(test_start, test_end));
}

static void execute_case(g32 fn, g32 particle, g32 result, uint32_t seed_fp)
{
	const uint32_t args[] = {fn, frame, particle, pic, result, seed_fp};
	memcpy(G2H(guest_stack), args, sizeof args);
	call32(runner, guest_stack, NULL);
}

static void execute(g32 fn, g32 particle, g32 result)
{
	execute_case(fn, particle, result, 0);
}

static uint32_t random_state = 99;

static uint32_t next(void)
{
	random_state ^= random_state << 13;
	random_state ^= random_state >> 17;
	random_state ^= random_state << 5;
	return random_state;
}

static float random_float(float scale)
{
	return ((int32_t)next() / 0x1p31f) * scale;
}

static void load_image(const char *path)
{
	assert(mmap(G2H(base), map_size, PROT_READ | PROT_WRITE | PROT_EXEC,
	            MAP_PRIVATE | MAP_ANON, -1, 0) == G2H(base));
	int fd = open(path, O_RDONLY);
	if (fd < 0) {
		perror(path);
		exit(1);
	}
	off_t length = lseek(fd, 0, SEEK_END);
	assert(length >= 0x180000 && length < trampoline - base);
	assert(pread(fd, G2H(base), length, 0) == length);
	close(fd);

	uint8_t digest[CC_SHA256_DIGEST_LENGTH];
	char hash[2 * sizeof digest + 1];
	CC_SHA256(G2H(base), (CC_LONG)length, digest);
	for (size_t i = 0; i < sizeof digest; i++) snprintf(hash + 2 * i, 3, "%02x", digest[i]);
	if (strcmp(hash, patch_goldsrc_particles.sha256)) {
		fprintf(stderr, "%s does not match the SHA-256 of the supported i386 hw.dylib\n", path);
		exit(1);
	}
}

int main(int argc, char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "Usage: %s <i386 hw.dylib>\n", argv[0]);
		return 1;
	}

	load_image(argv[1]);
	init_runner();
	g32 original_blocks[] = {base + 0x410000, base + 0x411000, base + 0x412000};
	const size_t submit_length = 0xe01d5 - 0xe0113;
	memcpy(G2H(original_submit), G2H(base + 0xe0113), submit_length);
	for (unsigned i = 0; i < 3; i++) {
		size_t length = ends[i] - starts[i];
		memcpy(G2H(original_blocks[i]), G2H(base + starts[i]), length);
		particle_jump(original_blocks[i] + length, base + ends[i]);
	}
	uint8_t *bad_site = G2H(base + starts[2]);
	*bad_site ^= 1;
	assert(!install_geometry(base + 0xdfc90));
	assert(!memcmp(G2H(base + starts[0]), G2H(original_blocks[0]), ends[0] - starts[0]));
	assert(!memcmp(G2H(base + starts[1]), G2H(original_blocks[1]), ends[1] - starts[1]));
	*bad_site ^= 1;
	assert(!setenv("MAC32_GL_PARTICLE_RECORD", "1", 1));
	assert(install_geometry(base + 0xdfc90));
	g32 submit_return = runner + offset(test_start, test_submit_return);
	particle_jump(original_submit + submit_length, submit_return);
	particle_jump(base + 0xe0119, submit_return);
	particle_jump(base + 0xe01d5, submit_return);
	static const struct { uint32_t slot; const char *name; } qgl_slots[] = {
		{0xa727b, "_glColor3ubv"}, {0xa66f7, "_glTexCoord2f"},
		{0xa6707, "_glVertex3fv"}, {0xa6703, "_glVertex3f"},
	};
	for (unsigned i = 0; i < sizeof qgl_slots / sizeof qgl_slots[0]; i++) {
		g32 slot = qgl + 4 * i;
		*(g32 *)G2H(pic + qgl_slots[i].slot) = slot;
		*(g32 *)G2H(slot) = host_lookup(qgl_slots[i].name);
		*(uint8_t *)G2H(host_lookup(qgl_slots[i].name)) = 0xc3;
	}
	uint32_t *recording = G2H(queue);
	recording[0] = 1;
	recording[1] = guest_stack - 4096;
	recording[2] = guest_stack + 4096;
	*(uint32_t *)G2H(frame - 0x5c) = 0xe517729e;
	for (unsigned i = 0; i < 3; i++) {
		const uint8_t *continuation = i == 0 ? test_project : test_corner;
		g32 site = base + ends[i];
		if (i == 2) {
			// The packed path resumes two bytes after the second corner.
			memcpy(G2H(site), (const uint8_t[]){0xeb, 5}, 2);
			site += 7;
		}
		particle_jump(site, runner + offset(test_start, continuation));
	}

	// Put each vector immediately before an inaccessible page to check read widths.
	g32 particle_address = particle_end - 12;
	g32 origin_address = origin_end - 12;
	g32 direction_address = direction_end - 12;
	assert(!mprotect(G2H(origin_end), 4096, PROT_NONE));
	assert(!mprotect(G2H(direction_end), 4096, PROT_NONE));
	assert(!mprotect(G2H(particle_end), 4096, PROT_NONE));
	memcpy(G2H(pic + 0xa6553), &origin_address, sizeof origin_address);
	memcpy(G2H(pic + 0xa673f), &direction_address, sizeof direction_address);
	float *particle = G2H(particle_address);
	float *origin = G2H(origin_address);
	float *direction = G2H(direction_address);
	float *first = G2H(frame - 0x4c);
	float *second = G2H(frame - 0x58);
	float *scale = G2H(frame - 0xcc);
	const struct {
		uint16_t x87;
		uint32_t mxcsr;
	} modes[] = {
		{0x37f, 0x1f80}, {0x27f, 0x1fa0}, {0x47f, 0x1f80}, {0x07f, 0x1f80},
		{0x37f, 0x9fc0}, {0x37f, 0x3f80}, {0x37f, 0x0f80},
	};
	// The original writes a temporary scale at EBP - 0x68 for depths above 20.
	// Use that write to confirm which implementation actually ran.
	particle[0] = 100;
	direction[0] = 1;
	uint32_t *temporary_scale = G2H(frame - 0x68);
	int supported[sizeof modes / sizeof modes[0]];
	for (unsigned mode = 0; mode < sizeof modes / sizeof modes[0]; mode++) {
		*temporary_scale = 0;
		__asm__ volatile("fldcw %0" : : "m"(modes[mode].x87));
		_mm_setcsr(modes[mode].mxcsr);
		supported[mode] = _mm_getcsr() == modes[mode].mxcsr;
		if (supported[mode]) {
			execute(base + starts[0], particle_address, output);
			assert(_mm_getcsr() == modes[mode].mxcsr);
		}
		_mm_setcsr(0x1f80);
		if (!supported[mode]) {
			printf("Skipping unsupported MXCSR mode %#x\n", modes[mode].mxcsr);
			continue;
		}
		assert((*temporary_scale == 0) == (mode < 2));
	}
	unsigned comparisons = 0, submissions = 0;
	for (unsigned mode = 0; mode < sizeof modes / sizeof modes[0]; mode++) {
		if (!supported[mode]) continue;
		for (unsigned i = 0; i < 600000; i++) {
			for (unsigned lane = 0; lane < 3; lane++) {
				particle[lane] = random_float(i % 2 ? 10000 : 0x1p19f);
				origin[lane] = random_float(i % 2 ? 10000 : 0x1p19f);
				direction[lane] = random_float(1);
				first[lane] = random_float(i % 2 ? 1.5f : 0x1p50f);
				second[lane] = random_float(i % 2 ? 1.5f : 0x1p-100f);
			}
			if (i % 7 == 0) {
				uint32_t bits = next();
				memcpy(&particle[i % 3], &bits, sizeof bits);
				if (i % 21 == 0) {
					bits = next();
					memcpy(&first[i % 3], &bits, sizeof bits);
				}
			}
			if (i % 11 == 0) {
				particle[0] = next() % 2 ? 20 : 2;
				origin[0] = 0;
				direction[0] = 1;
				direction[1] = direction[2] = 0;
				first[0] = second[0] = 0x1p-23f;
			}
			float corners[2][3];
			for (unsigned block = 0; block < 3; block++) {
				float old[3], current[3];
				size_t length = block == 0 ? sizeof(float) : sizeof old;
				__asm__ volatile("fldcw %0" : : "m"(modes[mode].x87));
				execute(original_blocks[block], particle_address, output);
				memcpy(old, G2H(output), length);
				_mm_setcsr(modes[mode].mxcsr);
				execute(base + starts[block], particle_address, output);
				assert(_mm_getcsr() == modes[mode].mxcsr);
				_mm_setcsr(0x1f80);
				memcpy(current, G2H(output), length);
				if (memcmp(old, current, length)) {
					fprintf(stderr, "Mismatch in mode %u, block %u, sample %u\n", mode, block, i);
					for (unsigned lane = 0; lane < length / sizeof(float); lane++)
						fprintf(stderr, "  lane %u: %a vs %a\n", lane, old[lane], current[lane]);
					return 2;
				}
				if (block == 0) *scale = current[0];
				else memcpy(corners[block - 1], current, sizeof current);
				comparisons++;
			}
			if (i % 64 == 0) {
				uint32_t expected[8], packed[8];
				__asm__ volatile("fnclex; fldcw %0" : : "m"(modes[mode].x87));
				_mm_setcsr(modes[mode].mxcsr);
				execute_case(original_submit, particle_address, output, 1);
				memcpy(expected, G2H(output), sizeof expected);
				recording[3] = queue + 16;
				__asm__ volatile("fnclex; fldcw %0" : : "m"(modes[mode].x87));
				_mm_setcsr(modes[mode].mxcsr);
				execute_case(base + 0xe0113, particle_address, output, 1);
				memcpy(packed, G2H(output), sizeof packed);
				assert(!memcmp(expected, packed, 4 * sizeof *packed));
				// x87 TOP and control word must agree even when geometry uses SSE.
				assert((expected[4] & 0x3800ffff) == (packed[4] & 0x3800ffff));
				if (mode >= 2) assert(expected[4] == packed[4]);
				assert(expected[5] == packed[5]);
				assert(packed[6] == 0 && packed[7] == 0x3ff00000);
				assert(expected[6] == packed[6] && expected[7] == packed[7]);
				assert(_mm_getcsr() == modes[mode].mxcsr);
				_mm_setcsr(0x1f80);
				assert(recording[3] == queue + 76);
				assert(recording[4] == 99 && recording[5] == 0xe517729e);
				assert(!memcmp(recording + 6, particle, sizeof corners[0]));
				assert(!memcmp(recording + 10, corners[0], sizeof corners[0]));
				assert(!memcmp(recording + 15, corners[1], sizeof corners[1]));
				execute(base + 0xe0113, particle_address, output);
				assert(recording[3] == queue + 76);
				submissions++;
			}
		}
	}
	printf("%u bit-identical projection and vertex comparisons, %u packed submissions with overflow fallback\n", comparisons, submissions);
}
