// Optional sampling profile of the main thread's guest code. `sample` cannot
// name 32-bit frames under Rosetta, so MAC32_GUEST_PROFILE=<file> interrupts the
// main thread (with MAC32_GUEST_PROFILE_DRAWING=1: the thread that shows the
// frames) and writes "time ip function+offset bytes" lines, one per sample.
#include "mac32.h"
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum { RING = 1 << 16 };
static struct { double t; uint64_t ip; const char *call; g32 from; } ring[RING];
static volatile uint32_t head;
static pthread_t target;
static FILE *out;
static const char *volatile current;	// host work in progress on the main thread
int guestprof_on;
static volatile g32 caller;		// guest code that made that call

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

const char *guestprof_note(const char *call)
{
	if (!pthread_equal(pthread_self(), target)) return NULL;
	const char *was = current;
	current = call;
	return was;
}

// a frame was shown: is this the thread to follow?
void guestprof_frame(void)
{
	static int drawing = -1;
	if (drawing < 0) drawing = getenv("MAC32_GUEST_PROFILE_DRAWING") != NULL;
	if (drawing && !pthread_equal(pthread_self(), target)) target = pthread_self();
}

void guestprof_from(g32 ret)
{
	if (pthread_equal(pthread_self(), target)) caller = ret;
}

static void hit(int sig, siginfo_t *si, void *ucv)
{
	(void)sig; (void)si;
	uint32_t i = head;
	ring[i % RING].t = now();
	ring[i % RING].ip = ((ucontext_t *)ucv)->uc_mcontext->__ss.__rip;
	ring[i % RING].call = current;
	ring[i % RING].from = caller;
	__sync_synchronize();
	head = i + 1;
}

static void *drive(void *arg)
{
	(void)arg;
	uint32_t tail = 0;
	sleep(10);	// signals during startup can interrupt the Steam connection
	for (unsigned tick = 1;; tick++) {
		usleep(1000);
		pthread_kill(target, SIGPROF);
		if (tick % 256) continue;
		for (uint32_t end = head; tail != end; tail++) {
			uint64_t ip = ring[tail % RING].ip;
			g32 off = 0;
			const char *name = ip < 0x100000000ull ? macho_addr_name((g32)ip, &off) : "host";
			fprintf(out, "%.6f %llx %s+%x ", ring[tail % RING].t, (unsigned long long)ip, name ? name : "stub", off);
			if (ip >= 0x100000000ull) {
				fprintf(out, "%s", ring[tail % RING].call ? ring[tail % RING].call : "-");
				name = macho_addr_name(ring[tail % RING].from, &off);
				fprintf(out, " <%s+%x", name ? name : "?", off);
			}
			if (name && ip < 0x100000000ull)
				for (int i = 0; i < 8; i++) fprintf(out, "%02x", ((uint8_t *)G2H((g32)ip))[i]);
			fputc('\n', out);
		}
		fflush(out);
	}
	return NULL;
}

// call on the main thread, after its alternate signal stack exists
void guestprof_start(void)
{
	const char *path = getenv("MAC32_GUEST_PROFILE");
	if (!path || !(out = fopen(path, "w"))) return;
	target = pthread_self();
	struct sigaction sa = { .sa_sigaction = hit, .sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART };
	sigaction(SIGPROF, &sa, NULL);
	guestprof_on = 1;
	pthread_t t;
	pthread_create(&t, NULL, drive, NULL);
	pthread_detach(t);
}
