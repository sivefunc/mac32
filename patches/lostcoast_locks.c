// Half-Life 2: Lost Coast, last Mac build: the game never gets past loading.
//
// It shares libtier0.dylib with Half-Life 2, but its own server.dylib and
// client.dylib were built for an older one, whose CThreadEvent was four bytes
// shorter. That moves the counters of CThreadRWLock, which holds two events:
// libtier0 looks for "threads reading now" eight bytes too far on, outside the
// lock. There lies the DMX allocator's pointer, so the first lock for writing
// waits for a reader that does not exist (on a real Mac too).
//
// The two libraries lock for reading in their own code and call libtier0 for
// the rest. Those three calls come here instead and use the libraries' layout:
//   +0x00 mutex, +0x40 and +0x94 events, +0xe8 writers, +0xec readers
#include "../src/patches.h"
#include <string.h>
#include <unistd.h>

#define WRITERS(l) (*(volatile uint32_t *)G2H((l) + 0xe8))
#define READERS(l) (*(volatile uint32_t *)G2H((l) + 0xec))

static g32 mutex_lock, mutex_unlock;

// give the thread that is in the way a moment; the locks guard single lookups
static void step_aside(g32 l)
{
	gcall(mutex_unlock, 1, l);
	usleep(50);
	gcall(mutex_lock, 1, l);
}

static void t_LockForWrite(uint32_t *args, struct hres *r)
{
	(void)r;
	g32 l = A(0);
	gcall(mutex_lock, 1, l);
	while (WRITERS(l) || READERS(l)) step_aside(l);
	WRITERS(l) = 1;
	gcall(mutex_unlock, 1, l);
}
static void t_UnlockWrite(uint32_t *args, struct hres *r)
{
	(void)r;
	g32 l = A(0);
	gcall(mutex_lock, 1, l);
	WRITERS(l) = 0;
	gcall(mutex_unlock, 1, l);
}
// called and left with the mutex held
static void t_WaitForRead(uint32_t *args, struct hres *r)
{
	(void)r;
	while (WRITERS(A(0))) step_aside(A(0));
}
static struct hfn h_lock = R("CThreadRWLock::LockForWrite (mac32 patch)", t_LockForWrite),
		  h_unlock = R("CThreadRWLock::UnlockWrite (mac32 patch)", t_UnlockWrite),
		  h_wait = R("CThreadRWLock::WaitForRead (mac32 patch)", t_WaitForRead);

// the import stubs, by address: UnlockWrite, WaitForRead and LockForWrite follow each other
static int redirect(struct image *img, g32 element_fn, g32 stubs)
{
	g32 at = macho_local_sym(img, "__ZN11CDmxElementC2EPKc");
	if (!at) return 0;
	at += stubs - element_fn;
	uint8_t *p = G2H(at);
	struct hfn *const to[3] = { &h_unlock, &h_wait, &h_lock };
	for (int i = 0; i < 3; i++)
		if (p[6 * i] != 0xff || p[6 * i + 1] != 0x25) return 0;	// jmp *slot
	mutex_lock = host_lookup("_pthread_mutex_lock");
	mutex_unlock = host_lookup("_pthread_mutex_unlock");
	for (int i = 0; i < 3; i++) {
		int32_t rel = (int32_t)(hfn_stub(to[i]) - (at + 6 * i + 5));
		p[6 * i] = 0xe9;					// jmp rel32
		memcpy(p + 6 * i + 1, &rel, 4);
	}
	return 1;
}

static int apply_server(struct image *img) { return redirect(img, 0x6f4580, 0x702596); }
static int apply_client(struct image *img) { return redirect(img, 0x479790, 0x4890fe); }

const struct guest_patch patch_lostcoast_server_locks = {
	.library = "server.dylib",
	.sha256 = "324c40f8f7116097b9504c47d919230d9fb0fcb691d2068691f28831fe0addaf",
	.game = "Half-Life 2: Lost Coast",
	.what = "locks read their own counters; loading waited forever",
	.apply = apply_server,
};
const struct guest_patch patch_lostcoast_client_locks = {
	.library = "client.dylib",
	.sha256 = "7ef48902089012a7dd71b52ab96a452c7afa5972567acd236e7a171f57f58f90",
	.game = "Half-Life 2: Lost Coast",
	.what = "locks read their own counters; loading waited forever",
	.apply = apply_client,
};
