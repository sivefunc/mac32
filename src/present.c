// Showing a frame without asking the window server questions.
//
// After every OpenGL frame macOS asks the window server two things and waits
// for the answer: whether the window is on screen (inside
// SLSFlushSurfaceWithOptionsAndIndex) and whether the surface is opaque
// (SLSGetSurfaceOpacity). That is about a third of the OpenGL thread's time,
// and while the window server is busy, for example fading the display's
// brightness, each question takes 10 ms and the game stands still.
//
// Neither is needed for a surface that AppKit shows itself (NSCGLSurface): it
// puts the finished frame into its layer's image queue right after the flush.
// It asks for the opacity on the way, which is how such a surface is known
// here. Everything else gets the original calls.
//
// dyld only honours __interpose in a library loaded at launch, so this is a
// library of its own. MAC32_FAST_PRESENT=1 turns it on.
#include <os/lock.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef int32_t CGError;
extern CGError SLSFlushSurfaceWithOptionsAndIndex(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) __attribute__((weak_import));
extern CGError SLSGetSurfaceOpacity(uint32_t connection, uint32_t window, uint32_t surface, uint32_t *opaque) __attribute__((weak_import));
extern CGError SLSSetSurfaceOpacity(uint32_t connection, uint32_t window, uint32_t surface, uint32_t opaque) __attribute__((weak_import));

struct surface { uint32_t connection, window, id, opaque; };
static struct surface known[8];		// surfaces AppKit shows
static unsigned next;
static os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;

static int on(void)
{
	static _Atomic int state;	// 0: not looked up yet
	int s = atomic_load(&state);
	if (!s) {
		const char *e = getenv("MAC32_FAST_PRESENT");
		atomic_store(&state, s = e && !strcmp(e, "1") ? 1 : 2);
	}
	return s == 1;
}

// with the lock held
static struct surface *find(uint32_t connection, uint32_t window, uint32_t id)
{
	for (unsigned i = 0; i < sizeof known / sizeof *known; i++)
		if (known[i].id && known[i].id == id && known[i].window == window && known[i].connection == connection) return &known[i];
	return NULL;
}

static CGError flush(uint64_t connection, uint64_t window, uint64_t surface, uint64_t d, uint64_t e, uint64_t index)
{
	if (on()) {
		os_unfair_lock_lock(&lock);
		struct surface *s = find((uint32_t)connection, (uint32_t)window, (uint32_t)surface);
		os_unfair_lock_unlock(&lock);
		if (s) return 0;
	}
	return SLSFlushSurfaceWithOptionsAndIndex(connection, window, surface, d, e, index);
}

static CGError get_opacity(uint32_t connection, uint32_t window, uint32_t surface, uint32_t *opaque)
{
	if (!on()) return SLSGetSurfaceOpacity(connection, window, surface, opaque);
	os_unfair_lock_lock(&lock);
	struct surface *s = find(connection, window, surface);
	if (s) *opaque = s->opaque;
	os_unfair_lock_unlock(&lock);
	if (s) return 0;
	CGError error = SLSGetSurfaceOpacity(connection, window, surface, opaque);
	if (!error) {
		os_unfair_lock_lock(&lock);
		known[next++ % (sizeof known / sizeof *known)] = (struct surface){ connection, window, surface, *opaque };
		os_unfair_lock_unlock(&lock);
	}
	return error;
}

static CGError set_opacity(uint32_t connection, uint32_t window, uint32_t surface, uint32_t opaque)
{
	CGError error = SLSSetSurfaceOpacity(connection, window, surface, opaque);
	os_unfair_lock_lock(&lock);
	struct surface *s = find(connection, window, surface);
	if (s) memset(s, 0, sizeof *s);		// asked again at the next frame
	os_unfair_lock_unlock(&lock);
	return error;
}

__attribute__((used, section("__DATA,__interpose"))) static const struct { const void *mine, *theirs; } interpose[] = {
	{ (const void *)flush, (const void *)SLSFlushSurfaceWithOptionsAndIndex },
	{ (const void *)get_opacity, (const void *)SLSGetSurfaceOpacity },
	{ (const void *)set_opacity, (const void *)SLSSetSurfaceOpacity },
};
