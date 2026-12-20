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
	origin_end = base + 0x610000, direction_end = base + 0x612000, particle_end = base + 0x614000,
	frame = base + 0x605000, output = base + 0x606000,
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

extern const uint8_t test_start[], test_end[], test_project[], test_corner[];
extern const uint8_t test_ramp_result[], test_loop_result[];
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
	"fldl (%esi)\n\t"
	"2: jmp *%eax\n\t"
	"_test_loop_result:\n\t"
	"mov %esi, 16(%ebx)\n\t"
	"pushfd\n\t"
	"popl 20(%ebx)\n\t"
	"fstpl 8(%ebx)\n\t"
	"_test_ramp_result:\n\t"
	"fnstcw 4(%ebx)\n\t"
	"fnstsw 6(%ebx)\n\t"
	"jmp 1f\n\t"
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

static void execute(g32 fn, g32 particle, g32 result)
{
	const uint32_t args[] = {fn, frame, particle, pic, result, 0};
	memcpy(G2H(guest_stack), args, sizeof args);
	call32(runner, guest_stack, NULL);
}

static void check_loop_cleanup(void)
{
	const g32 site = base + 0xe05a7;
	const g32 original = base + 0x410000;
	const g32 resume = runner + offset(test_start, test_loop_result);
	const g32 particle = particle_end - 32;
	const unsigned length = 43;
	memcpy(G2H(original), G2H(site), length);
	particle_jump(original + length, resume);
	assert(install_particle_loop_cleanup(base + 0xdfc90));
	particle_jump(site + length, resume);
	const g32 entries[] = {original, site};
	for (unsigned i = 0; i < 2; i++) {
		const g32 next_particle = i ? particle : 0;
		memcpy(G2H(particle + 16), &next_particle, sizeof next_particle);
		uint32_t expected[5];
		for (unsigned variant = 0; variant < 2; variant++) {
			/* Initialize the x87 unit for each path. */
			__asm__ volatile("fninit");
			execute(entries[variant], particle, output);
			uint32_t observed[5];
			memcpy(observed, G2H(output + 4), sizeof observed);
			observed[4] &= 0x8c5; /* Flags defined by TEST. */
			if (variant == 0) memcpy(expected, observed, sizeof expected);
			else assert(!memcmp(expected, observed, sizeof expected));
		}
	}
}

static void check_ramp_conversion(void)
{
	const g32 starts[] = {0xe03c6, 0xe0436, 0xe04b8};
	const unsigned result_offsets[] = {0x94, 0x90, 0x8c};
	const uint16_t modes[] = {0x037f, 0x027f, 0x0b7f, 0x007f, 0x036f};
	const double inputs[] = {0, -0.0, 0.99, -0.99, 1, -3, 5.75, -5.75,
		0x1.fffffffffffffp+30, 0x1p31, -0x1p31, -0x1.00000002p31,
		0x1p-1074, __builtin_nan(""), __builtin_inf(), -__builtin_inf()};
	const g32 input = particle_end - sizeof(double);
	for (unsigned i = 0; i < sizeof starts / sizeof starts[0]; i++) {
		g32 original = base + 0x410000 + i * 0x1000;
		memcpy(G2H(original), G2H(base + starts[i]), 47);
		particle_jump(original + 47, runner + offset(test_start, test_ramp_result));
	}
	assert(install_ramp_conversion(base + 0xdfc90));
	for (unsigned i = 0; i < sizeof starts / sizeof starts[0]; i++) {
		particle_jump(base + starts[i] + 47, runner + offset(test_start, test_ramp_result));
		for (unsigned mode = 0; mode < sizeof modes / sizeof modes[0]; mode++) {
			for (unsigned sample = 0; sample < sizeof inputs / sizeof inputs[0]; sample++) {
				if ((modes[mode] & 0x3f) != 0x3f && sample != 4) continue;
				memcpy(G2H(input), &inputs[sample], sizeof inputs[sample]);
				const g32 entries[] = {base + 0x410000 + i * 0x1000, base + starts[i]};
				uint32_t expected = 0, expected_status = 0;
				for (unsigned variant = 0; variant < 2; variant++) {
					const uint32_t args[] = {entries[variant], frame, input, pic, output, 1};
					memcpy(G2H(guest_stack), args, sizeof args);
					__asm__ volatile("fldcw %0" : : "m"(modes[mode]));
					call32(runner, guest_stack, NULL);
					uint32_t value, status;
					memcpy(&value, G2H(frame - result_offsets[i]), sizeof value);
					memcpy(&status, G2H(output + 4), sizeof status);
					status &= 0x003fffff;
					if (variant == 0) {
						expected = value;
						expected_status = status;
					} else {
						assert(value == expected);
						assert(status == expected_status);
					}
				}
			}
		}
	}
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
	check_ramp_conversion();
	check_loop_cleanup();
	g32 original_blocks[] = {base + 0x410000, base + 0x411000, base + 0x412000};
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
	assert(install_geometry(base + 0xdfc90));
	for (unsigned i = 0; i < 3; i++) {
		const uint8_t *continuation = i == 0 ? test_project : test_corner;
		particle_jump(base + ends[i], runner + offset(test_start, continuation));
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
	unsigned comparisons = 0;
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
				comparisons++;
			}
		}
	}
	printf("%u bit-identical projection and vertex comparisons\n", comparisons);
}
