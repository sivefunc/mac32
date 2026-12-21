// When a file is missing, filesystem_stdio reads its whole folder in search of a
// name in other capitals. Counter-Strike asks for the map's description at every
// spawn, in 14 places, so a round start with 24 players read 336 folders in one
// frame (15 ms). Where the volume ignores case, a missing file has no such twin.
// Files found missing are also remembered for a moment, until the game creates one.
#include "../src/patches.h"
#include "../src/thunks.h"
#include <errno.h>
#include <pthread.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum { NAME_MAX_ = 0x400, SLOTS = 256 };
static g32 find_original, stat_original;

static struct { uint32_t created; uint64_t until; char path[512]; } missing[SLOTS];

static unsigned slot_of(const char *path)
{
	uint32_t h = 2166136261u;
	for (; *path; path++) h = (h ^ (uint8_t)*path) * 16777619u;
	return (h ^ h >> 16) % SLOTS;
}

// no name in other capitals stands in for this missing path
static int no_twin(const char *path)
{
	char dir[NAME_MAX_];
	const char *slash = strrchr(path, '/');
	if (!slash || slash == path || strlen(path) >= sizeof dir) return 0;
	memcpy(dir, path, (size_t)(slash - path));
	dir[slash - path] = 0;
	struct stat s;
	errno = 0;
	long sensitive = pathconf(dir, _PC_CASE_SENSITIVE);
	if (sensitive < 0) return errno == ENOENT;		// no such folder either
	return !sensitive && lstat(path, &s) < 0 && errno == ENOENT;
}

// char *findFileInDirCaseInsensitive(const char *path): without a twin, the path in small letters
static void find(uint32_t *a, struct hres *r)
{
	static __thread g32 small;
	const char *path = G2H(a[0]);
	if (!no_twin(path)) { r->rax = gcall(find_original, 1, a[0]); return; }
	if (!small) small = gmalloc(NAME_MAX_);
	char *out = G2H(small);
	do *out++ = (char)(*path >= 'A' && *path <= 'Z' ? *path + 32 : *path); while (*path++);
	r->rax = small;
}

// int CFileSystem_Stdio::FS_stat(const char *path, struct stat *)
static void fs_stat(uint32_t *a, struct hres *r)
{
	const char *path = G2H(a[1]);
	size_t len = strlen(path);
	if (!pthread_main_np() || len >= sizeof missing[0].path) { r->rax = gcall(stat_original, 3, a[0], a[1], a[2]); return; }
	unsigned i = slot_of(path);
	uint32_t created = files_created;
	uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
	if (missing[i].created == created && now < missing[i].until && !strcmp(missing[i].path, path)) {
		errno = ENOENT;
		r->rax = (uint32_t)-1;
		return;
	}
	r->rax = gcall(stat_original, 3, a[0], a[1], a[2]);
	if ((int32_t)r->rax != -1 || errno != ENOENT) return;
	memcpy(missing[i].path, path, len + 1);
	missing[i].created = created, missing[i].until = now + 50000000;
}

// moves the first n bytes of the function at fn, whole instructions that work anywhere, and jumps to the rest
static g32 keep(g32 fn, const uint8_t *begins, unsigned n)
{
	if (!fn || memcmp(G2H(fn), begins, n)) return 0;
	g32 code = low_pages(4096, PROT_READ | PROT_WRITE | PROT_EXEC);
	uint8_t *p = G2H(code);
	uint32_t rel = fn + n - (code + n + 5);
	memcpy(p, begins, n), p[n] = 0xe9, memcpy(p + n + 1, &rel, 4);
	return code;
}

static int apply(struct image *img)
{
	if (getenv("MAC32_NO_FILES_PATCH")) return PATCH_OFF;
	static const char find_name[] = "__Z28findFileInDirCaseInsensitivePKc", stat_name[] = "__ZN17CFileSystem_Stdio7FS_statEPKcP4stat";
	static const uint8_t find_begins[] = { 0x55, 0x89, 0xe5, 0x53, 0x57, 0x56 };			// push ebp; mov ebp,esp; push ebx, edi, esi
	static const uint8_t stat_begins[] = { 0x55, 0x89, 0xe5, 0x57, 0x56, 0x83, 0xec, 0x10 };	// ...; sub esp,16
	static struct hfn native_find = R("mac32_goldsrc_find_file", find), native_stat = R("mac32_goldsrc_file_stat", fs_stat);
	find_original = keep(macho_local_sym(img, find_name), find_begins, sizeof find_begins);
	stat_original = keep(macho_local_sym(img, stat_name), stat_begins, sizeof stat_begins);
	return find_original && stat_original && patch_jump(img, find_name, &native_find) && patch_jump(img, stat_name, &native_stat);
}

const struct guest_patch patch_goldsrc_files = {
	.library = "filesystem_stdio.dylib",
	.sha256 = "7c70000c98aa84e2f0d1bb48068278095e3fd6cdd729101740acbf5f5e66f4b8",
	.game = "GoldSrc",
	.what = "looks for missing files without reading whole folders",
	.apply = apply,
};
