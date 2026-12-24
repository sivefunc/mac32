// Low memory: the guest's whole world is [LOW_START, LOW_END). We reserve it
// at startup so nothing else in the process lands there, then hand out pages
// and malloc blocks from it.
#include "mac32.h"
#include <sys/mman.h>
#include <string.h>
#include <os/lock.h>
#include <pthread.h>
#include <unistd.h>
#include <stdlib.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>

// Old executables are linked at a fixed address from 0x1000 up (OpenTTD's
// text alone is 9 MB), so our own pages start at EXE_ZONE; the space between
// the program and EXE_ZONE is handed to the allocator once the program is in.
#define EXE_ZONE 0x10000000u
static g32 page_next = EXE_ZONE;
static os_unfair_lock page_lock = OS_UNFAIR_LOCK_INIT;

// Freed page ranges, sorted by address and merged, so address space is reused.
// Without this a long session (Source loads and frees textures and sounds all
// the time) walks off the end of the 4 GB space.
struct ext { g32 a; uint32_t len; };
static struct ext *fr;
static int nfr, capfr;

// live page blocks: start -> length (guard page included), open addressing;
// a freed slot keeps its address with length 0 so later probes still reach on
struct lslot { g32 a; uint32_t len; };
static struct lslot *live;
static uint32_t live_cap, live_used, live_n;
static uint64_t live_bytes;

static void live_put(g32 a, uint32_t len);
static void live_grow(void)
{
	struct lslot *old = live;
	uint32_t oc = live_cap;
	live_cap = oc ? (live_n * 4 > oc ? oc * 2 : oc) : 4096;
	live = calloc(live_cap, sizeof *live);
	live_used = live_n = 0;
	live_bytes = 0;
	for (uint32_t i = 0; i < oc; i++)
		if (old[i].len) live_put(old[i].a, old[i].len);
	free(old);
}
static void live_put(g32 a, uint32_t len)
{
	if ((live_used + 1) * 2 > live_cap) live_grow();
	uint32_t i = (a >> 12) * 2654435761u & (live_cap - 1);
	while (live[i].len) i = (i + 1) & (live_cap - 1);	// a is never live twice
	if (!live[i].a) live_used++;
	live[i] = (struct lslot){ a, len };
	live_n++;
	live_bytes += len;
}
static uint32_t live_take(g32 a)
{
	if (!live_cap) return 0;
	uint32_t i = (a >> 12) * 2654435761u & (live_cap - 1);
	for (; live[i].a; i = (i + 1) & (live_cap - 1))
		if (live[i].a == a && live[i].len) {
			uint32_t len = live[i].len;
			live[i].len = 0;	// tombstone: keeps later probes reachable
			live_n--;
			live_bytes -= len;
			return len;
		}
	return 0;
}

static void ext_insert(g32 a, uint32_t len)
{
	int lo = 0, hi = nfr;
	while (lo < hi) { int m = (lo + hi) / 2; if (fr[m].a < a) lo = m + 1; else hi = m; }
	int prev = lo > 0 && fr[lo - 1].a + fr[lo - 1].len == a;
	int next = lo < nfr && a + len == fr[lo].a;
	if (prev && next) {
		fr[lo - 1].len += len + fr[lo].len;
		memmove(&fr[lo], &fr[lo + 1], sizeof *fr * (size_t)(nfr - lo - 1));
		nfr--;
	} else if (prev) fr[lo - 1].len += len;
	else if (next) { fr[lo].a = a; fr[lo].len += len; }
	else {
		if (nfr == capfr) { capfr = capfr ? capfr * 2 : 1024; fr = realloc(fr, sizeof *fr * (size_t)capfr); }
		memmove(&fr[lo + 1], &fr[lo], sizeof *fr * (size_t)(nfr - lo));
		fr[lo] = (struct ext){ a, len };
		nfr++;
	}
	// the top range goes back to the bump pointer
	if (nfr && fr[nfr - 1].a + fr[nfr - 1].len == page_next) { page_next = fr[nfr - 1].a; nfr--; }
}

static void low_stats(const char *why)
{
	uint64_t freeb = 0, big = 0;
	for (int i = 0; i < nfr; i++) { freeb += fr[i].len; if (fr[i].len > big) big = fr[i].len; }
	fprintf(stderr, "[mac32] low memory %s: top %#x, %u blocks live (%llu MB), %d free ranges (%llu MB, largest %llu KB)\n",
		why, page_next, live_n, live_bytes >> 20, nfr, freeb >> 20, big >> 10);
}

// reserve.s puts a __RESERVE segment over [LOW_START, LOW_END); check it is there
void low_init(void)
{
	// the kernel maps it as a run of 128 MB entries; check they are contiguous
	mach_vm_address_t want = LOW_START;
	while (want < LOW_END) {
		mach_vm_address_t a = want;
		mach_vm_size_t sz = 0;
		vm_region_basic_info_data_64_t info;
		mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
		mach_port_t obj;
		if (mach_vm_region(mach_task_self(), &a, &sz, VM_REGION_BASIC_INFO_64,
				   (vm_region_info_t)&info, &cnt, &obj) != KERN_SUCCESS ||
		    a != want || info.protection != VM_PROT_NONE)
			die("low memory is not reserved at %#llx (next region %#llx+%#llx)", want, a, sz);
		want = a + sz;
	}
}

void low_commit(g32 addr, uint32_t len, int prot)
{
	g32 a = addr & ~0xfffu;
	uint32_t l = ((addr + len + 0xfff) & ~0xfffu) - a;
	void *p = mmap(G2H(a), l, prot, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
	if (p == MAP_FAILED)
		die("low_commit %#x+%#x failed", addr, len);
}

static int big_drop_all(void);
g32 low_pages(uint32_t len, int prot)
{
	uint32_t total = ((len + 0xfff) & ~0xfffu) + 0x1000;	// one guard page after each block
again:
	os_unfair_lock_lock(&page_lock);
	g32 a = 0;
	for (int i = 0; i < nfr; i++)			// first fit, lowest address
		if (fr[i].len >= total) {
			a = fr[i].a;
			fr[i].a += total;
			fr[i].len -= total;
			if (!fr[i].len) { memmove(&fr[i], &fr[i + 1], sizeof *fr * (size_t)(nfr - i - 1)); nfr--; }
			break;
		}
	if (!a) {
		if ((uint64_t)page_next + total > LOW_END) {
			os_unfair_lock_unlock(&page_lock);
			if (big_drop_all()) goto again;
			low_stats("exhausted");
			die("out of low memory (%u bytes asked)", len);
		}
		a = page_next;
		page_next += total;
	}
	live_put(a, total);
	os_unfair_lock_unlock(&page_lock);
	low_commit(a, total - 0x1000, prot);
	return a;
}

// the main program is mapped (hi: its end, 0 if it went into low_pages):
// the rest of the space below EXE_ZONE becomes free for blocks
void low_exe_placed(g32 hi)
{
	static int done;
	if (done) return;
	done = 1;
	if (hi > EXE_ZONE) die("the program ends at %#x, above %#x where mac32's own memory starts", hi, EXE_ZONE);
	g32 from = (hi + 0xfffu) & ~0xfffu;
	if (from < 0x00100000) from = 0x00100000;
	os_unfair_lock_lock(&page_lock);
	ext_insert(from, EXE_ZONE - from);
	os_unfair_lock_unlock(&page_lock);
}

// for crash reports: what the allocator knows about a guest address
// (no locks: the process is going down anyway)
void low_describe(g32 a)
{
	for (uint32_t i = 0; i < live_cap; i++)
		if (live[i].len && a >= live[i].a && a - live[i].a < live[i].len) {
			fprintf(stderr, "  %#x is in a live block %#x+%#x%s\n", a, live[i].a, live[i].len,
				a - live[i].a >= live[i].len - 0x1000 ? " (its guard page: overrun)" : "");
			return;
		}
	for (int i = 0; i < nfr; i++)
		if (a >= fr[i].a && a - fr[i].a < fr[i].len) {
			fprintf(stderr, "  %#x is in a freed range %#x+%#x (use after free)\n", a, fr[i].a, fr[i].len);
			return;
		}
	g32 below = 0, blen = 0;
	for (uint32_t i = 0; i < live_cap; i++)
		if (live[i].len && live[i].a <= a && live[i].a > below) { below = live[i].a; blen = live[i].len; }
	fprintf(stderr, "  %#x is %s (top %#x; nearest block below: %#x+%#x)\n", a,
		a >= page_next ? "above every block mac32 made" : "not a mac32 block (program image?)", page_next, below, blen);
}

// give a low_pages block back; returns 0 if a was not one
int low_free(g32 a)
{
	os_unfair_lock_lock(&page_lock);
	uint32_t total = live_take(a);
	os_unfair_lock_unlock(&page_lock);
	if (!total) return 0;
	// drop the memory but keep the range reserved, so nothing else lands there
	mmap(G2H(a), total, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED | MAP_NORESERVE, -1, 0);
	os_unfair_lock_lock(&page_lock);
	ext_insert(a, total);
	os_unfair_lock_unlock(&page_lock);
	return 1;
}

// length a low_pages block was made with (guard page excluded), 0 if unknown
uint32_t low_block_len(g32 a)
{
	os_unfair_lock_lock(&page_lock);
	uint32_t len = 0;
	if (live_cap) {
		uint32_t i = (a >> 12) * 2654435761u & (live_cap - 1);
		for (; live[i].a; i = (i + 1) & (live_cap - 1))
			if (live[i].a == a && live[i].len) { len = live[i].len - 0x1000; break; }
	}
	os_unfair_lock_unlock(&page_lock);
	return len;
}

// Guest heap. Size classes of 16 bytes up to 2 KB come from 64 KB slabs,
// classes a quarter power of two apart up to 32 KB from 512 KB slabs;
// anything bigger gets its own pages. Each block has a 16-byte header so the
// payload stays 16-byte aligned, like i386 Darwin malloc.
struct hdr {
	uint32_t size;		// usable size
	uint32_t cls;		// size class; PAGE_BLOCK or ALIGN_BLOCK otherwise
	uint32_t magic;
	uint32_t pad;		// ALIGN_BLOCK: start of its low_pages block
};
#define MAGIC 0x6d616c6c
#define PAGE_BLOCK 0xffffffffu
#define ALIGN_BLOCK 0xfffffffeu
#define NSMALL 128		// 16 .. 2048 step 16
#define NMED 16			// 2560 .. 32768
#define NCLS (NSMALL + NMED)
#define MED_MAX 32768
static const uint32_t med_size[NMED] = {
	2560, 3072, 3584, 4096, 5120, 6144, 7168, 8192,
	10240, 12288, 14336, 16384, 20480, 24576, 28672, 32768,
};
static g32 freelist[NCLS + 1];
static os_unfair_lock heap_lock = OS_UNFAIR_LOCK_INIT;
static g32 slab_cur, slab_end, mslab_cur, mslab_end;

static uint32_t class_of(uint32_t n)
{
	if (n <= 2048) return (n + 15) / 16;
	uint32_t c = 0;
	while (med_size[c] < n) c++;
	return NSMALL + 1 + c;
}
static uint32_t class_size(uint32_t c) { return c <= NSMALL ? c * 16 : med_size[c - NSMALL - 1]; }

// Big blocks the game has given back. The first use of a page from the kernel costs ten
// times as much as clearing it, so these are handed out again before new ones are made.
enum { BIG_COUNT = 128, BIG_BYTES = 64 << 20, BIG_ONE = 16 << 20 };
static struct { g32 p; uint32_t size; } big[BIG_COUNT];		// oldest first
static int nbig;
static uint32_t big_bytes;
static os_unfair_lock big_lock = OS_UNFAIR_LOCK_INIT;

static g32 big_remove(int i)
{
	const g32 p = big[i].p;
	big_bytes -= big[i].size;
	memmove(&big[i], &big[i + 1], sizeof *big * (size_t)(--nbig - i));
	return p;
}

static g32 big_take(uint32_t n)
{
	int best = -1;
	os_unfair_lock_lock(&big_lock);
	for (int i = 0; i < nbig; i++)
		if (big[i].size >= n && big[i].size - n <= n / 4 && (best < 0 || big[i].size < big[best].size)) best = i;
	const g32 p = best < 0 ? 0 : big_remove(best);
	os_unfair_lock_unlock(&big_lock);
	return p;
}

static int big_keep(g32 p, uint32_t size)
{
	if (size > BIG_ONE) return 0;
	g32 old[BIG_COUNT];
	int n = 0;
	os_unfair_lock_lock(&big_lock);
	while (nbig == BIG_COUNT || big_bytes + size > BIG_BYTES) old[n++] = big_remove(0);
	big[nbig].p = p, big[nbig++].size = size;
	big_bytes += size;
	os_unfair_lock_unlock(&big_lock);
	while (n) low_free(old[--n] - 16);
	return 1;
}

static int big_drop_all(void)
{
	g32 old[BIG_COUNT];
	int n = 0;
	os_unfair_lock_lock(&big_lock);
	while (nbig) old[n++] = big_remove(0);
	os_unfair_lock_unlock(&big_lock);
	for (int i = 0; i < n; i++) low_free(old[i] - 16);
	return n;
}

static struct hdr *H(g32 p) { return (struct hdr *)G2H(p - 16); }

g32 gmalloc(uint32_t n)
{
	if (n == 0) n = 1;
	if (n > MED_MAX) {
		if (n > 0xffffffffu - 0x2000) return 0;
		const g32 used = big_take(n);
		if (used) { H(used)->magic = MAGIC; return used; }
		g32 b = low_pages(n + 16, PROT_READ | PROT_WRITE);
		struct hdr *h = G2H(b);
		h->size = ((n + 16 + 0xfff) & ~0xfffu) - 16;
		h->cls = PAGE_BLOCK;
		h->magic = MAGIC;
		return b + 16;
	}
	uint32_t cls = class_of(n), csz = class_size(cls), bsz = csz + 16;
	os_unfair_lock_lock(&heap_lock);
	g32 p = freelist[cls];
	if (p) {
		freelist[cls] = *(g32 *)G2H(p);
	} else if (cls <= NSMALL) {
		if (slab_cur + bsz > slab_end) {
			slab_cur = low_pages(0x10000, PROT_READ | PROT_WRITE);
			slab_end = slab_cur + 0x10000;
		}
		p = slab_cur + 16;
		slab_cur += bsz;
	} else {
		if (mslab_cur + bsz > mslab_end) {
			mslab_cur = low_pages(0x80000, PROT_READ | PROT_WRITE);
			mslab_end = mslab_cur + 0x80000;
		}
		p = mslab_cur + 16;
		mslab_cur += bsz;
	}
	os_unfair_lock_unlock(&heap_lock);
	struct hdr *h = H(p);
	h->size = csz;
	h->cls = cls;
	h->magic = MAGIC;
	return p;
}

void gfree(g32 p)
{
	if (!p) return;
	struct hdr *h = H(p);
	if (h->magic != MAGIC)
		die("gfree: bad pointer %#x", p);
	h->magic = 0;
	if (h->cls == PAGE_BLOCK) { if (!big_keep(p, h->size)) low_free(p - 16); return; }
	if (h->cls == ALIGN_BLOCK) { low_free(h->pad); return; }
	os_unfair_lock_lock(&heap_lock);
	*(g32 *)G2H(p) = freelist[h->cls];
	freelist[h->cls] = p;
	os_unfair_lock_unlock(&heap_lock);
}

// A few free blocks of up to 2 KB for each thread, which 32-bit code takes and gives
// back without a mode switch (mac32_fast_malloc, _free in guest/fastlibc.c). When a
// thread has none left, or too many, it comes here.
struct bin { g32 head; uint32_t count, most, pad; };
static void give_back(struct bin *b, uint32_t cls, uint32_t keep)
{
	if (b->count <= keep) return;
	const g32 first = b->head;
	g32 last = first;
	for (b->count--; b->count > keep; b->count--) last = *(g32 *)G2H(last);
	b->head = *(g32 *)G2H(last);
	os_unfair_lock_lock(&heap_lock);
	*(g32 *)G2H(last) = freelist[cls];
	freelist[cls] = first;
	os_unfair_lock_unlock(&heap_lock);
}
void heap_thread_ends(g32 bins)
{
	if (!bins) return;
	for (uint32_t c = 1; c <= NSMALL; c++) give_back((struct bin *)G2H(bins) + c, c, 0);
	gfree(bins);
}
static struct bin *thread_bins(void)
{
	uint32_t *cache = cpu_thread_words() + HEAP_WORD;
	if (!*cache) {
		const g32 bins = gcalloc(NSMALL + 1, sizeof(struct bin));
		if (!bins) die("out of 32-bit memory for the heap of a thread");
		for (uint32_t c = 1; c <= NSMALL; c++) ((struct bin *)G2H(bins))[c].most = c <= 16 ? 64 : 1024 / c;
		*cache = bins;
	}
	return G2H(*cache);
}
g32 gmalloc_refill(uint32_t n)
{
	if (n - 1 >= 2048) return gmalloc(n);
	const uint32_t cls = class_of(n);
	struct bin *b = thread_bins() + cls;
	os_unfair_lock_lock(&heap_lock);
	while (b->count < b->most / 4 && freelist[cls]) {
		const g32 p = freelist[cls];
		freelist[cls] = *(g32 *)G2H(p);
		*(g32 *)G2H(p) = b->head;
		b->head = p;
		b->count++;
	}
	os_unfair_lock_unlock(&heap_lock);
	return gmalloc(n);
}
void gfree_spill(g32 p)
{
	if (p && H(p)->magic == MAGIC && H(p)->cls <= NSMALL) {
		struct bin *b = thread_bins() + H(p)->cls;
		give_back(b, H(p)->cls, b->most / 2);
	}
	gfree(p);
}

uint32_t gmalloc_size(g32 p)
{
	if (!p) return 0;
	struct hdr *h = H(p);
	return h->magic == MAGIC ? h->size : 0;
}

g32 gcalloc(uint32_t n, uint32_t sz)
{
	uint64_t t = (uint64_t)n * sz;
	if (t > 0xffffffffu) return 0;
	g32 p = gmalloc((uint32_t)t);
	if (p) memset(G2H(p), 0, t);
	return p;
}

g32 grealloc(g32 p, uint32_t n)
{
	if (!p) return gmalloc(n);
	uint32_t old = gmalloc_size(p);
	if (n <= old) return p;
	g32 q = gmalloc(n);
	if (!q) return 0;	// the old block stays, as with realloc
	memcpy(G2H(q), G2H(p), old);
	gfree(p);
	return q;
}

g32 gmemalign(uint32_t align, uint32_t n)
{
	if (align <= 16) return gmalloc(n);
	// page blocks are page aligned; over-allocate and remember the block start
	g32 b = low_pages(n + align + 16, PROT_READ | PROT_WRITE);
	g32 p = (b + 16 + align - 1) & ~(align - 1);
	struct hdr *h = H(p);
	h->size = n;
	h->cls = ALIGN_BLOCK;
	h->magic = MAGIC;
	h->pad = b;
	return p;
}

g32 gstrdup(const char *s)
{
	size_t n = strlen(s) + 1;
	g32 p = gmalloc((uint32_t)n);
	if (p) memcpy(G2H(p), s, n);
	return p;
}
