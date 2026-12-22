// Runs the scoreboard avatar code of the real i386 client.dylib with a fake
// Steam and VGUI, with and without patches/goldsrc_client.c. See `make test-avatar`.
#include <architecture/i386/table.h>
#include <CommonCrypto/CommonDigest.h>
#include <fcntl.h>
#include <i386/user_ldt.h>
#include <pthread.h>
#include <stdarg.h>
#include <sys/mman.h>
#include <unistd.h>
static uint64_t test_now;
#define clock_gettime_nsec_np(clock) test_now
#include "../patches/goldsrc_client.c"
int steam_later;
g32 steam_later_return;
void (*steam_answers_came)(void);

#define SEC 1000000000ull
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
enum {
	image_end = 0x200000,	// client.dylib runs at its preferred address, 0
	low = 0x60000000, stack_top = low + 0x100000, heap = low + 0x200000, low_size = 0x1000000,
	update_avatar = 0x2a360, set_avatar = 0xe4650,
};
static const uint64_t public_id = 0x0110000100000000ull;

// ---- the parts of the loader the patch and the guest code need ----
extern char t_start[], t_end[], t_call32[], t_hostcall32[], t_cs32[], t_tsd_off[], t_dispatch[];
#define T(label) (low + (g32)((label) - t_start))
static uint64_t (*call32)(g32, g32, double *);
static struct hfn *hooks[128];
static unsigned hook_count;
static g32 heap_next = heap, code_next = low + 0x10000;

g32 gcalloc(uint32_t n, uint32_t size)
{
	g32 p = heap_next;
	heap_next += (n * size + 15) & ~15u;
	CHECK(heap_next < low + low_size);
	return p;
}

g32 hfn_stub(struct hfn *h)
{
	if (h->addr) return h->addr;
	CHECK(hook_count < 128);
	uint8_t *p = G2H(h->addr = code_next);
	code_next += 16;
	p[0] = 0x68;					// push idx
	memcpy(p + 1, &hook_count, 4);
	p[5] = 0xe9;					// jmp t_hostcall32
	int32_t rel = (int32_t)(T(t_hostcall32) - (h->addr + 10));
	memcpy(p + 6, &rel, 4);
	hooks[hook_count++] = h;
	return h->addr;
}

static void dispatch(uint32_t idx, uint32_t *args, struct hres *r)
{
	((rawfn)hooks[idx]->fn)(args, r);
}

uint64_t gcall(g32 fn, int nargs, ...)
{
	// Host calls made by guest code run on the guest stack: stay below it.
	uintptr_t sp = (uintptr_t)__builtin_frame_address(0);
	g32 esp = sp < low + low_size ? (g32)((sp - 4096) & ~15ul) : stack_top - 64;
	va_list ap;
	va_start(ap, nargs);
	for (int i = 0; i < nargs; i++) ((uint32_t *)G2H(esp))[i] = va_arg(ap, uint32_t);
	va_end(ap);
	return call32(fn, esp, NULL);
}

g32 macho_local_sym(struct image *img, const char *name)
{
	(void)img;
	if (!strcmp(name, "__ZN25CCSClientScoreBoardDialog18UpdatePlayerAvatarEiP9KeyValues")) return update_avatar;
	if (!strcmp(name, "__ZN12CAvatarImage16SetAvatarSteamIDE8CSteamID")) return set_avatar;
	return 0;
}

static void runtime_init(void)
{
	CHECK(mmap(G2H(low), low_size, PROT_READ | PROT_WRITE | PROT_EXEC,
	           MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0) == G2H(low));
	union ldt_entry e = {0};
	e.code.limit00 = 0xffff;
	e.code.limit16 = 0xf;
	e.code.type = DESC_CODE_READ;
	e.code.dpl = 3;
	e.code.present = e.code.opsz = e.code.granular = 1;
	int sel = -1;
	for (int i = 16; i < 8192 && sel < 0; i++) sel = i386_set_ldt(i, &e, 1);
	CHECK(sel >= 0);
	pthread_key_t key;
	CHECK(!pthread_key_create(&key, NULL));
	memcpy(G2H(low), t_start, (size_t)(t_end - t_start));
	*(uint16_t *)G2H(T(t_cs32)) = (uint16_t)(sel << 3 | 7);
	*(uint64_t *)G2H(T(t_tsd_off)) = key * 8;
	*(uint64_t *)G2H(T(t_dispatch)) = (uintptr_t)dispatch;
	call32 = G2H(T(t_call32));
}

// ---- fake Steam, engine and VGUI ----
static uint64_t player_id;	// what the engine reports for the scoreboard slot
static int32_t handle;		// GetSmallFriendAvatar
static int size_ok, rgba_ok, request_pending;
static unsigned requests, uploads, shown_index;
static g32 friends, utils, surface, scheme, exports;

static void h_friends(uint32_t *args, struct hres *r) { (void)args; RET(friends); }
static void h_utils(uint32_t *args, struct hres *r) { (void)args; RET(utils); }
static void h_surface(uint32_t *args, struct hres *r) { (void)args; RET(surface); }
static void h_scheme(uint32_t *args, struct hres *r) { (void)args; RET(scheme); }
static void h_exports(uint32_t *args, struct hres *r) { (void)args; RET(exports); }
static void h_zero(uint32_t *args, struct hres *r) { (void)args; RET(0); }
static void h_alloc(uint32_t *args, struct hres *r) { RET(gcalloc(1, A(0))); }
static void h_realloc(uint32_t *args, struct hres *r)	// growing copies past the old end are harmless here
{
	g32 p = gcalloc(1, A(1));
	if (A(0)) memcpy(G2H(p), G2H(A(0)), A(1));
	RET(p);
}
static void h_memmove(uint32_t *args, struct hres *r) { memmove(G2H(A(0)), G2H(A(1)), A(2)); RET(A(0)); }
static void h_avatar(uint32_t *args, struct hres *r) { (void)args; RET(handle); }
static void h_request(uint32_t *args, struct hres *r)
{
	CHECK(((uint64_t)A(2) << 32 | A(1)) == player_id && !A(3));
	requests++;
	RET(request_pending);
}
static void h_image_size(uint32_t *args, struct hres *r)
{
	int ok = size_ok && (int32_t)A(1) > 0;		// 0 and -1 are not images
	if (ok) *(uint32_t *)G2H(A(2)) = *(uint32_t *)G2H(A(3)) = 32;
	RET(ok);
}
static void h_image_rgba(uint32_t *args, struct hres *r) { CHECK(A(3) == 32 * 32 * 4); RET(rgba_ok); }
static void h_screen(uint32_t *args, struct hres *r)
{
	*(uint32_t *)G2H(A(1)) = 1024;
	*(uint32_t *)G2H(A(2)) = 768;
	RET(0);
}
static void h_upload(uint32_t *args, struct hres *r) { (void)args; uploads++; RET(0); }
static void h_ceil(uint32_t *args, struct hres *r)
{
	double d;
	memcpy(&d, args, sizeof d);
	r->st0 = __builtin_ceil(d);
	r->flags = F_ST0;
}
static void h_player(uint32_t *args, struct hres *r)	// (sret, index): SteamID at 0x2c
{
	memset(G2H(A(0)), 0, 0x34);
	memcpy((char *)G2H(A(0)) + 0x2c, &player_id, 8);
	RET(A(0));
	r->flags = F_POP4;
}
static void h_set_int(uint32_t *args, struct hres *r)
{
	CHECK(!strcmp(G2H(A(1)), "avatar"));
	shown_index = A(2);
	RET(0);
}

static g32 stub(rawfn fn)
{
	struct hfn *h = calloc(1, sizeof *h);
	h->fn = (void *)fn;
	return hfn_stub(h);
}

static void replace(g32 at, rawfn fn)		// jmp to host code
{
	int32_t rel = (int32_t)(stub(fn) - (at + 5));
	*(uint8_t *)G2H(at) = 0xe9;
	memcpy(G2H(at + 1), &rel, 4);
}

static g32 *object(g32 *obj)			// all methods return 0 until replaced
{
	g32 vt = gcalloc(128, 4), zero = stub(h_zero);
	*obj = gcalloc(1, 64);
	*(g32 *)G2H(*obj) = vt;
	for (int i = 0; i < 128; i++) ((g32 *)G2H(vt))[i] = zero;
	return G2H(vt);
}

static g32 board, keys;

static void load(const char *path)
{
	CHECK(mmap(G2H(0x1000), image_end - 0x1000, PROT_READ | PROT_WRITE | PROT_EXEC,
	           MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0) == G2H(0x1000));
	int fd = open(path, O_RDONLY);
	if (fd < 0) { perror(path); exit(1); }
	size_t n = (size_t)lseek(fd, 0, SEEK_END);
	uint8_t *file = malloc(n), d[CC_SHA256_DIGEST_LENGTH];
	CHECK(pread(fd, file, n, 0) == (ssize_t)n);
	close(fd);
	char hash[65];
	CC_SHA256(file, (CC_LONG)n, d);
	for (int i = 0; i < 32; i++) snprintf(hash + 2 * i, 3, "%02x", d[i]);
	CHECK(!strcmp(hash, patch_goldsrc_client.sha256));
	memcpy(G2H(0x1000), file + 0x1000, 0x10ca34 - 0x1000);	// file offset == address
	free(file);

	replace(0xe8518, h_friends);
	replace(0xe851e, h_utils);
	replace(0xe8572, h_alloc);			// operator new
	replace(0xe83fe, h_alloc);			// malloc
	replace(0xe8434, h_realloc);
	replace(0xe8410, h_memmove);
	replace(0xe83da, h_zero);			// free
	replace(0xe8392, h_ceil);
	replace(0x9b0d0, h_surface);
	replace(0x9b0c0, h_scheme);
	g32 *vt = object(&friends);
	vt[34] = stub(h_avatar);
	vt[37] = stub(h_request);
	vt = object(&utils);
	vt[5] = stub(h_image_size);
	vt[6] = stub(h_image_rgba);
	vt = object(&surface);
	vt[0x84 / 4] = stub(h_screen);
	vt[0x6c / 4] = stub(h_upload);
	object(&scheme);
	g32 viewport;
	object(&viewport)[0] = stub(h_exports);
	exports = gcalloc(64, 4);
	((g32 *)G2H(exports))[0x60 / 4] = stub(h_player);
	*(g32 *)G2H(0x167608) = viewport;		// gViewPortInterface
	object(&keys)[0x48 / 4] = stub(h_set_int);
}

static void new_board(void)
{
	board = gcalloc(1, 0x500);
	*(uint8_t *)G2H(board + 0x458) = 1;		// avatars on
	g32 list = gcalloc(1, 0x18);
	gcall(0xa85a0, 2, list, 0);			// vgui2::ImageList::ImageList
	*(g32 *)G2H(board + 0x22c) = list;
}

// One scoreboard refresh of slot 1; returns whether a picture would be painted.
static int refresh(void)
{
	shown_index = 0;
	gcall(update_avatar, 3, board, 1, keys);
	if (!shown_index) return 0;
	g32 *images = G2H(*(g32 *)G2H(*(g32 *)G2H(board + 0x22c)));
	return *(uint8_t *)G2H(images[shown_index] + 0x30);
}

int main(int argc, char **argv)
{
	CHECK(argc == 2);
	runtime_init();
	load(argv[1]);

	// Baseline: the shipped code with the call routed to a bare lookup.
	((g32 *)G2H(*(g32 *)G2H(friends)))[28] = stub(h_avatar);
	new_board();
	player_id = public_id + 1;
	handle = 5, size_ok = 0, rgba_ok = 1;
	CHECK(!refresh());
	size_ok = 1;
	CHECK(!refresh());
	printf("original: a handle whose image failed once stays blank (bug reproduced)\n");
	((g32 *)G2H(*(g32 *)G2H(friends)))[28] = stub(h_zero);

	uint8_t *site = G2H(update_avatar + 0x39);
	*site ^= 1;
	CHECK(!patch_goldsrc_client.apply(NULL));
	*site ^= 1;
	CHECK(patch_goldsrc_client.apply(NULL));
	CHECK(steam_utils == 0xe851e);

	new_board();
	size_ok = 0;
	CHECK(!refresh());
	size_ok = 1;
	CHECK(refresh());
	CHECK(requests == 0);
	printf("patched: the same handle appears once its image is readable\n");
	unsigned before = uploads;
	CHECK(refresh() && uploads == before);
	printf("patched: an unchanged avatar is not uploaded again\n");

	// Retry times for a player Steam never answers for.
	new_board();
	player_id = public_id + 2;
	handle = 0, request_pending = 1, requests = 0;
	const struct { uint64_t at; unsigned total; } steps[] = {
		{100, 1}, {101, 1}, {109, 1}, {110, 2}, {111, 2}, {159, 2}, {160, 3}, {161, 3}, {100000, 3},
	};
	for (unsigned i = 0; i < sizeof steps / sizeof steps[0]; i++) {
		test_now = steps[i].at * SEC;
		CHECK(!refresh());
		CHECK(requests == steps[i].total);
	}
	printf("patched: requests at 0, 10 and 60 s, then no more\n");
	handle = 184;
	CHECK(refresh());
	printf("patched: an avatar that arrives later replaces the blank one\n");

	// Slot reuse: somebody without an avatar, then somebody with one, then a bot.
	player_id = public_id + 3;
	handle = 0, request_pending = 0, requests = 0;
	CHECK(!refresh());
	test_now += 1000 * SEC;
	CHECK(!refresh() && requests == 1);
	printf("patched: no repeat request when Steam already has the data\n");
	player_id = public_id + 4;
	handle = 186;
	CHECK(refresh());
	player_id = 0;
	CHECK(!refresh() && shown_index == 0);
	printf("patched: a reused slot never keeps the previous picture\n");

	// Not public individual accounts, and an image that is still loading (-1).
	const uint64_t invalid[] = {0x0140000000000a00ull, 0x0140000000000a01ull, public_id, 0x0610000100000005ull};
	handle = 0, request_pending = 1, requests = 0;
	for (unsigned i = 0; i < sizeof invalid / sizeof invalid[0]; i++) {
		player_id = invalid[i];
		CHECK(!refresh());
	}
	player_id = public_id + 5;
	handle = -1;
	CHECK(!refresh() && requests == 0);
	printf("patched: invalid IDs and loading images show nothing and request nothing\nPASS\n");
	return 0;
}
