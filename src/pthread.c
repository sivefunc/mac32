// pthreads for the guest. i386 sizes: mutex 44, cond 28, mutexattr 12,
// condattr 8, attr 40 bytes; pthread_t and pthread_key_t are 4 bytes.
// A mutex is struct gmutex below, in the guest's own object, so that 32-bit code can
// take and give back one that nobody waits for (guest/fastlibc.c). Conditions and
// rwlocks hold a pointer to a host object at offset 8. All are set up on first use, so
// statically initialized ones (PTHREAD_MUTEX_INITIALIZER) work too.
#include "thunks.h"
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <pthread.h>
#include <sched.h>
#include <errno.h>
#include <signal.h>
#include <setjmp.h>
#include <stdatomic.h>
#include <dispatch/dispatch.h>
#include <mach/mach.h>
#include <immintrin.h>

#define OUR_MUTEX_SIG 0x4d334d58	// "XM3M"
#define OUR_COND_SIG  0x4d334358
#define SIG_MUTEX_INIT     0x32AAABA7
#define SIG_MUTEX_ERRCHK   0x32AAABA1
#define SIG_MUTEX_RECURSE  0x32AAABA2

static pthread_mutex_t create_lock = PTHREAD_MUTEX_INITIALIZER;

// Guest pthread_t is a pointer to this record; guest/fastlibc.c knows its layout.
struct gthread { uint64_t host; uint32_t retval; g32 fn; };	// fn: start routine, for logs
static __thread g32 self_rec;

static g32 thread_record(pthread_t t)
{
	g32 g = gcalloc(1, sizeof(struct gthread));
	((struct gthread *)G2H(g))->host = (uint64_t)(uintptr_t)t;
	return g;
}
static g32 self(void)
{
	if (!self_rec) {
		self_rec = thread_record(pthread_self());
		cpu_thread_words()[SELF_WORD] = self_rec;
	}
	return self_rec;
}

struct gmutex {
	uint32_t sig, unused[3];
	_Atomic uint32_t state;		// 0 free, 1 taken, 2 taken and maybe waited for
	_Atomic g32 owner;		// a struct gthread
	uint32_t count, type;		// how many times more its owner took it
};
int __ulock_wait(uint32_t operation, void *addr, uint64_t value, uint32_t timeout);
int __ulock_wake(uint32_t operation, void *addr, uint64_t wake_value);
#define UL_COMPARE_AND_WAIT 1
#define ULF_NO_ERRNO 0x01000000

static struct gmutex *mutex(g32 g)
{
	struct gmutex *m = G2H(g);
	if (m->sig == OUR_MUTEX_SIG) return m;
	pthread_mutex_lock(&create_lock);
	if (m->sig != OUR_MUTEX_SIG) {
		m->type = m->sig == SIG_MUTEX_RECURSE ? PTHREAD_MUTEX_RECURSIVE
			: m->sig == SIG_MUTEX_ERRCHK ? PTHREAD_MUTEX_ERRORCHECK : PTHREAD_MUTEX_NORMAL;
		m->state = m->owner = m->count = 0;
		atomic_thread_fence(memory_order_release);
		m->sig = OUR_MUTEX_SIG;
	}
	pthread_mutex_unlock(&create_lock);
	return m;
}

static int try_take(struct gmutex *m)
{
	uint32_t is_free = 0;
	return atomic_compare_exchange_strong(&m->state, &is_free, 1);
}
static void take(struct gmutex *m, g32 me)
{
	int taken = 0;
	for (int i = 0; i < 100 && !(taken = !m->state && try_take(m)); i++) _mm_pause();
	if (!taken) while (atomic_exchange(&m->state, 2)) __ulock_wait(UL_COMPARE_AND_WAIT | ULF_NO_ERRNO, &m->state, 2, 0);
	m->owner = me;
}
static void give_back(struct gmutex *m)
{
	m->owner = 0;
	if (atomic_exchange(&m->state, 0) == 2) __ulock_wake(UL_COMPARE_AND_WAIT | ULF_NO_ERRNO, &m->state, 0);
}

static void t_mutex_init(uint32_t *args, struct hres *r)
{
	struct gmutex *m = G2H(A(0));
	memset(m, 0, 44);
	m->type = A(1) ? ((uint32_t *)G2H(A(1)))[1] : PTHREAD_MUTEX_NORMAL;
	m->sig = OUR_MUTEX_SIG;
	RET(0);
}
static void t_mutex_destroy(uint32_t *args, struct hres *r) { memset(G2H(A(0)), 0, 44); RET(0); }
static void t_mutex_lock(uint32_t *args, struct hres *r)
{
	struct gmutex *m = mutex(A(0));
	g32 me = self();
	RET(0);
	if (m->owner != me || m->type == PTHREAD_MUTEX_NORMAL) take(m, me);	// a normal one taken twice hangs
	else if (m->type == PTHREAD_MUTEX_RECURSIVE) m->count++;
	else RET(EDEADLK);
}
static void t_mutex_trylock(uint32_t *args, struct hres *r)
{
	struct gmutex *m = mutex(A(0));
	g32 me = self();
	RET(0);
	if (try_take(m)) m->owner = me;
	else if (m->owner == me && m->type == PTHREAD_MUTEX_RECURSIVE) m->count++;
	else RET(EBUSY);
}
static void t_mutex_unlock(uint32_t *args, struct hres *r)
{
	struct gmutex *m = mutex(A(0));
	RET(0);
	if (m->owner != self() && m->type != PTHREAD_MUTEX_NORMAL) RET(EPERM);
	else if (m->count) m->count--;
	else give_back(m);
}

// mutexattr: [sig][type][pshared]
static void t_mutexattr_init(uint32_t *args, struct hres *r) { uint32_t *w = G2H(A(0)); w[0] = 0x4d544154; w[1] = PTHREAD_MUTEX_NORMAL; w[2] = 0; RET(0); }
static void t_mutexattr_destroy(uint32_t *args, struct hres *r) { (void)args; RET(0); }
static void t_mutexattr_settype(uint32_t *args, struct hres *r) { ((uint32_t *)G2H(A(0)))[1] = A(1); RET(0); }
static void t_mutexattr_gettype(uint32_t *args, struct hres *r) { *(uint32_t *)G2H(A(1)) = ((uint32_t *)G2H(A(0)))[1]; RET(0); }
static void t_mutexattr_setpshared(uint32_t *args, struct hres *r) { ((uint32_t *)G2H(A(0)))[2] = A(1); RET(0); }

// The host's condition has a mutex of its own, held from before the guest's is given
// back until the thread waits, so a signal in between is not lost.
struct hcond { pthread_mutex_t lock; pthread_cond_t cond; };
struct gcond { uint32_t sig, unused, host[2]; _Atomic uint32_t waiters; };	// without waiters 32-bit code need not signal

static struct hcond *host_cond(g32 g)
{
	struct gcond *w = G2H(g);
	uint64_t hp;
	if (w->sig != OUR_COND_SIG) {
		pthread_mutex_lock(&create_lock);
		if (w->sig != OUR_COND_SIG) {
			struct hcond *c = malloc(sizeof *c);
			pthread_mutex_init(&c->lock, NULL);
			pthread_cond_init(&c->cond, NULL);
			hp = (uint64_t)(uintptr_t)c;
			memcpy(w->host, &hp, 8);
			w->waiters = 0;
			atomic_thread_fence(memory_order_release);
			w->sig = OUR_COND_SIG;
		}
		pthread_mutex_unlock(&create_lock);
	}
	memcpy(&hp, w->host, 8);
	return (struct hcond *)(uintptr_t)hp;
}
static void t_cond_init(uint32_t *args, struct hres *r) { memset(G2H(A(0)), 0, 28); host_cond(A(0)); RET(0); }
static void t_cond_destroy(uint32_t *args, struct hres *r)
{
	struct gcond *w = G2H(A(0));
	if (w->sig == OUR_COND_SIG) {
		struct hcond *c = host_cond(A(0));
		// threads just woken up may not have left yet
		for (int i = 0; i < 1000 && w->waiters; i++) usleep(100);
		if (!w->waiters) {
			pthread_cond_destroy(&c->cond);
			pthread_mutex_destroy(&c->lock);
			free(c);
		}
	}
	memset(w, 0, 28);
	RET(0);
}
static void t_cond_signal(uint32_t *args, struct hres *r)
{
	struct hcond *c = host_cond(A(0));
	pthread_mutex_lock(&c->lock);
	pthread_cond_signal(&c->cond);
	pthread_mutex_unlock(&c->lock);
	RET(0);
}
static void t_cond_broadcast(uint32_t *args, struct hres *r)
{
	struct hcond *c = host_cond(A(0));
	pthread_mutex_lock(&c->lock);
	pthread_cond_broadcast(&c->cond);
	pthread_mutex_unlock(&c->lock);
	RET(0);
}
struct waiting { struct gcond *w; struct hcond *c; struct gmutex *m; g32 me; uint32_t count; };
static void end_wait(void *p)			// also when the thread is cancelled
{
	struct waiting *a = p;
	pthread_mutex_unlock(&a->c->lock);
	a->w->waiters--;
	take(a->m, a->me);
	a->m->count = a->count;
}
static int cond_wait(g32 cond, g32 m, const struct timespec *until)
{
	struct waiting a = { G2H(cond), host_cond(cond), mutex(m), self(), 0 };
	int rc;
	a.w->waiters++;
	pthread_mutex_lock(&a.c->lock);
	a.count = a.m->count;
	a.m->count = 0;
	give_back(a.m);
	pthread_cleanup_push(end_wait, &a);
	rc = until ? pthread_cond_timedwait(&a.c->cond, &a.c->lock, until) : pthread_cond_wait(&a.c->cond, &a.c->lock);
	pthread_cleanup_pop(1);
	return rc;
}
static void t_cond_wait(uint32_t *args, struct hres *r) { RET(cond_wait(A(0), A(1), NULL)); }
static void t_cond_timedwait(uint32_t *args, struct hres *r)
{
	int32_t *g = G2H(A(2));
	struct timespec ts = { g[0], g[1] };
	RET(cond_wait(A(0), A(1), &ts));
}
static void t_condattr_init(uint32_t *args, struct hres *r) { memset(G2H(A(0)), 0, 8); RET(0); }
static void t_condattr_destroy(uint32_t *args, struct hres *r) { (void)args; RET(0); }

// ---- threads ---------------------------------------------------------------
static __thread jmp_buf *exit_jb;
static __thread uint32_t exit_value;

static pthread_t rec_host(g32 g) { return (pthread_t)(uintptr_t)((struct gthread *)G2H(g))->host; }

struct start { g32 fn, arg, rec; uint32_t stack; dispatch_semaphore_t go; };

// threads made by pthread_create_suspended_np wait here until thread_resume
static pthread_mutex_t susp_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { mach_port_t port; dispatch_semaphore_t go; } suspended[64];

static void *thread_main(void *p)
{
	struct start s = *(struct start *)p;
	free(p);
	if (s.go) dispatch_semaphore_wait(s.go, DISPATCH_TIME_FOREVER);
	cpu_thread_init(s.stack);
	cpu_thread_words()[SELF_WORD] = self_rec = s.rec;
	jmp_buf jb;
	uint64_t tsd = cpu_tsd_get();
	if (_setjmp(jb)) {		// the guest called pthread_exit
		exit_jb = NULL;
		cpu_tsd_set(tsd);
		return (void *)(uintptr_t)exit_value;
	}
	exit_jb = &jb;
	uint32_t rv = (uint32_t)gcall(s.fn, 1, s.arg);
	exit_jb = NULL;
	return (void *)(uintptr_t)rv;
}

// pthread_exit from guest code: leave the guest frames by jumping back to
// thread_main (a host pthread_exit from inside a 32-bit call wedges Rosetta)
static void t_pthread_exit(uint32_t *args, struct hres *r)
{
	(void)r;
	if (exit_jb) { exit_value = A(0); _longjmp(*exit_jb, 1); }
	exit(0);	// the main thread: the program is done
}

// attr: [sig][stacksize][detach][...]
#define ATTR_SIG 0x41545452
static void t_attr_init(uint32_t *args, struct hres *r) { uint32_t *w = G2H(A(0)); memset(w, 0, 40); w[0] = ATTR_SIG; w[1] = 512 << 10; w[2] = PTHREAD_CREATE_JOINABLE; RET(0); }
static void t_attr_destroy(uint32_t *args, struct hres *r) { (void)args; RET(0); }
static void t_attr_setstacksize(uint32_t *args, struct hres *r) { ((uint32_t *)G2H(A(0)))[1] = A(1); RET(0); }
static void t_attr_getstacksize(uint32_t *args, struct hres *r) { *(uint32_t *)G2H(A(1)) = ((uint32_t *)G2H(A(0)))[1]; RET(0); }
static void t_attr_setdetachstate(uint32_t *args, struct hres *r) { ((uint32_t *)G2H(A(0)))[2] = A(1); RET(0); }
static void t_attr_noop(uint32_t *args, struct hres *r) { (void)args; RET(0); }

static void create_thread(uint32_t *args, struct hres *r, int suspended_start);
static void t_create(uint32_t *args, struct hres *r) { create_thread(args, r, 0); }
static void t_create_suspended(uint32_t *args, struct hres *r) { create_thread(args, r, 1); }
static void t_thread_resume(uint32_t *args, struct hres *r)
{
	pthread_mutex_lock(&susp_lock);
	for (int i = 0; i < 64; i++)
		if (suspended[i].go && suspended[i].port == A(0)) {
			dispatch_semaphore_signal(suspended[i].go);
			suspended[i].go = NULL;
			pthread_mutex_unlock(&susp_lock);
			RET(0);
			return;
		}
	pthread_mutex_unlock(&susp_lock);
	RET(thread_resume(A(0)));
}
static void t_thread_policy_set(uint32_t *args, struct hres *r) { (void)args; RET(0); }	// scheduling hints: ignored

static void create_thread(uint32_t *args, struct hres *r, int suspended_start)
{
	struct start *s = calloc(1, sizeof *s);
	if (suspended_start) s->go = dispatch_semaphore_create(0);
	uint32_t stack = 512 << 10;
	int detach = PTHREAD_CREATE_JOINABLE;
	if (A(1)) {
		uint32_t *a = G2H(A(1));
		if (a[0] == ATTR_SIG) { stack = a[1]; detach = (int)a[2]; }
	}
	// host code (AppKit, the ObjC runtime) runs on this stack too, and it is
	// deep: sizes chosen for 32-bit code alone overflow (VLC's interface thread)
	if (stack < (8u << 20)) stack = 8u << 20;
	s->fn = A(2);
	s->arg = A(3);
	s->stack = stack;
	s->rec = gcalloc(1, sizeof(struct gthread));
	((struct gthread *)G2H(s->rec))->fn = A(2);
	pthread_attr_t ha;
	pthread_attr_init(&ha);
	pthread_attr_setdetachstate(&ha, detach);
	pthread_t t;
	g32 rec = s->rec;
	dispatch_semaphore_t go = s->go;	// the new thread frees s as soon as it starts
	int rc = pthread_create(&t, &ha, thread_main, s);
	pthread_attr_destroy(&ha);
	if (rc) { RET(rc); return; }	// s is freed by nobody: rare
	((struct gthread *)G2H(rec))->host = (uint64_t)(uintptr_t)t;
	*(g32 *)G2H(A(0)) = rec;
	if (suspended_start) {
		pthread_mutex_lock(&susp_lock);
		for (int i = 0; i < 64; i++)
			if (!suspended[i].go) { suspended[i].port = pthread_mach_thread_np(t); suspended[i].go = go; break; }
		pthread_mutex_unlock(&susp_lock);
	}
	RET(0);
}
static void t_join(uint32_t *args, struct hres *r)
{
	void *rv;
	int rc = pthread_join(rec_host(A(0)), &rv);
	if (!rc && A(1)) *(g32 *)G2H(A(1)) = (g32)(uintptr_t)rv;
	RET(rc);
}
static void t_detach(uint32_t *args, struct hres *r) { RET(pthread_detach(rec_host(A(0)))); }
static void t_self(uint32_t *args, struct hres *r)
{
	(void)args;
	RET(self());
}
static void t_equal(uint32_t *args, struct hres *r) { RET(A(0) == A(1) || (A(0) && A(1) && rec_host(A(0)) == rec_host(A(1)))); }	// 0 = "no thread" (NSPR)
static void t_kill(uint32_t *args, struct hres *r) { RET(pthread_kill(rec_host(A(0)), (int)A(1))); }
static void t_getschedparam(uint32_t *args, struct hres *r)
{
	int pol;
	struct sched_param sp;
	int rc = pthread_getschedparam(rec_host(A(0)), &pol, &sp);
	if (!rc) { *(int32_t *)G2H(A(1)) = pol; memcpy(G2H(A(2)), &sp, 8); }
	RET(rc);
}
static void t_setschedparam(uint32_t *args, struct hres *r)
{
	struct sched_param sp;
	memcpy(&sp, G2H(A(2)), 8);
	RET(pthread_setschedparam(rec_host(A(0)), (int)A(1), &sp));
}
static void t_mach_thread_np(uint32_t *args, struct hres *r) { RET(pthread_mach_thread_np(rec_host(A(0)))); }
static void t_setname_np(uint32_t *args, struct hres *r) { RET(pthread_setname_np(G2H(A(0)))); }

// keys: src/cpu.c keeps the values, src/fastlibc.c has the guest code that reads and writes them
static pthread_mutex_t key_lock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t key_used[GUEST_KEYS];
static void t_key_create(uint32_t *args, struct hres *r)	// TODO: guest destructors
{
	pthread_mutex_lock(&key_lock);
	uint32_t k = FIRST_KEY;
	while (k < GUEST_KEYS && key_used[k]) k++;
	if (k < GUEST_KEYS) key_used[k] = 1, *(uint32_t *)G2H(A(0)) = k;
	pthread_mutex_unlock(&key_lock);
	RET(k < GUEST_KEYS ? 0 : EAGAIN);
}
static void t_key_delete(uint32_t *args, struct hres *r)
{
	uint32_t k = A(0);
	pthread_mutex_lock(&key_lock);
	int known = k < GUEST_KEYS && key_used[k];
	if (known) cpu_clear_words(k), key_used[k] = 0;
	pthread_mutex_unlock(&key_lock);
	RET(known ? 0 : EINVAL);
}
static int known_key(uint32_t k) { return k < GUEST_KEYS && key_used[k]; }
static void t_getspecific(uint32_t *args, struct hres *r) { RET(known_key(A(0)) ? cpu_thread_words()[A(0)] : 0); }
static void t_setspecific(uint32_t *args, struct hres *r)
{
	if (!known_key(A(0))) { RET(EINVAL); return; }
	cpu_thread_words()[A(0)] = A(1);
	RET(0);
}

// rwlocks: i386 pthread_rwlock_t is 128 bytes; host lock pointer at offset 8,
// made on first use (PTHREAD_RWLOCK_INITIALIZER is just a signature)
#define OUR_RW_SIG 0x4d335752
static pthread_rwlock_t *host_rw(g32 g)
{
	uint32_t *w = G2H(g);
	uint64_t hp;
	memcpy(&hp, &w[2], 8);
	if (w[0] == OUR_RW_SIG && hp) return (pthread_rwlock_t *)(uintptr_t)hp;
	pthread_mutex_lock(&create_lock);
	memcpy(&hp, &w[2], 8);
	if (!(w[0] == OUR_RW_SIG && hp)) {
		pthread_rwlock_t *l = malloc(sizeof *l);
		pthread_rwlock_init(l, NULL);
		hp = (uint64_t)(uintptr_t)l;
		memcpy(&w[2], &hp, 8);
		atomic_thread_fence(memory_order_release);
		w[0] = OUR_RW_SIG;
	}
	pthread_mutex_unlock(&create_lock);
	return (pthread_rwlock_t *)(uintptr_t)hp;
}
static void t_rw_init(uint32_t *args, struct hres *r) { memset(G2H(A(0)), 0, 16); host_rw(A(0)); RET(0); }
static void t_rw_rdlock(uint32_t *args, struct hres *r) { RET(pthread_rwlock_rdlock(host_rw(A(0)))); }
static void t_rw_wrlock(uint32_t *args, struct hres *r) { RET(pthread_rwlock_wrlock(host_rw(A(0)))); }
static void t_rw_tryrdlock(uint32_t *args, struct hres *r) { RET(pthread_rwlock_tryrdlock(host_rw(A(0)))); }
static void t_rw_trywrlock(uint32_t *args, struct hres *r) { RET(pthread_rwlock_trywrlock(host_rw(A(0)))); }
static void t_rw_unlock(uint32_t *args, struct hres *r) { RET(pthread_rwlock_unlock(host_rw(A(0)))); }
static void t_rw_destroy(uint32_t *args, struct hres *r) { (void)args; RET(0); }

// pthread_once: guest pthread_once_t is {sig, 4 bytes}
static pthread_mutex_t once_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static void t_once(uint32_t *args, struct hres *r)
{
	uint32_t *o = G2H(A(0));
	if (o[1] == 0x4f4e4345) { RET(0); return; }
	pthread_mutex_lock(&once_lock);
	if (o[1] != 0x4f4e4345) {
		gcall(A(1), 0);
		o[1] = 0x4f4e4345;
	}
	pthread_mutex_unlock(&once_lock);
	RET(0);
}

static void t_yield(uint32_t *args, struct hres *r) { (void)args; (void)r; sched_yield(); }

static void t_cancel(uint32_t *args, struct hres *r) { RET(pthread_cancel(rec_host(A(0)))); }
static void t_setcanceltype(uint32_t *args, struct hres *r)
{
	int old = 0;
	int rc = pthread_setcanceltype((int)A(0), &old);
	if (A(1)) *(uint32_t *)G2H(A(1)) = (uint32_t)old;
	RET(rc);
}

static struct hfn pth[] = {
	R("_pthread_exit", t_pthread_exit), R("_pthread_exit$UNIX2003", t_pthread_exit),
	R("_pthread_cancel", t_cancel), R("_pthread_cancel$UNIX2003", t_cancel),
	R("_pthread_setcanceltype", t_setcanceltype), R("_pthread_setcanceltype$UNIX2003", t_setcanceltype),
	R("_pthread_mutex_init", t_mutex_init), R("_pthread_mutex_destroy", t_mutex_destroy),
	R("_pthread_mutex_lock", t_mutex_lock), R("_pthread_mutex_trylock", t_mutex_trylock),
	R("_pthread_mutex_unlock", t_mutex_unlock),
	R("_pthread_mutexattr_init", t_mutexattr_init), R("_pthread_mutexattr_destroy", t_mutexattr_destroy),
	R("_pthread_mutexattr_settype", t_mutexattr_settype), R("_pthread_mutexattr_gettype", t_mutexattr_gettype),
	R("_pthread_mutexattr_setpshared", t_mutexattr_setpshared),
	R("_pthread_cond_init", t_cond_init), R("_pthread_cond_destroy", t_cond_destroy),
	R("_pthread_cond_signal", t_cond_signal), R("_pthread_cond_broadcast", t_cond_broadcast),
	R("_pthread_cond_wait", t_cond_wait), R("_pthread_cond_timedwait", t_cond_timedwait),
	R("_pthread_condattr_init", t_condattr_init), R("_pthread_condattr_destroy", t_condattr_destroy),
	R("_pthread_attr_init", t_attr_init), R("_pthread_attr_destroy", t_attr_destroy),
	R("_pthread_attr_setstacksize", t_attr_setstacksize), R("_pthread_attr_getstacksize", t_attr_getstacksize),
	R("_pthread_attr_setdetachstate", t_attr_setdetachstate),
	R("_pthread_attr_setschedparam", t_attr_noop), R("_pthread_attr_setschedpolicy", t_attr_noop),
	R("_pthread_attr_setscope", t_attr_noop), R("_pthread_attr_setinheritsched", t_attr_noop),
	R("_pthread_create", t_create), R("_pthread_create_suspended_np", t_create_suspended),
	R("_thread_resume", t_thread_resume), R("_thread_policy_set", t_thread_policy_set), R("_pthread_join", t_join), R("_pthread_detach", t_detach),
	R("_pthread_self", t_self), R("_pthread_equal", t_equal), R("_pthread_kill", t_kill),
	R("_pthread_getschedparam", t_getschedparam), R("_pthread_setschedparam", t_setschedparam),
	R("_pthread_mach_thread_np", t_mach_thread_np), R("_pthread_setname_np", t_setname_np),
	R("_pthread_key_create", t_key_create), R("_pthread_key_delete", t_key_delete),
	R("_pthread_getspecific", t_getspecific), R("_pthread_setspecific", t_setspecific),
	R("_pthread_once", t_once),
	R("_pthread_rwlock_init", t_rw_init), R("_pthread_rwlock_destroy", t_rw_destroy),
	R("_pthread_rwlock_rdlock", t_rw_rdlock), R("_pthread_rwlock_wrlock", t_rw_wrlock),
	R("_pthread_rwlock_tryrdlock", t_rw_tryrdlock), R("_pthread_rwlock_trywrlock", t_rw_trywrlock),
	R("_pthread_rwlock_unlock", t_rw_unlock),
	R("_pthread_yield_np", t_yield), R("_sched_yield", t_yield),
};

void thunks_pthread_init(void) { REGISTER(pth); }

// Threads that only meet through the guest's locks, conditions and keys.
enum { TESTERS = 6, ROUNDS = 40000 };
static g32 test_page, test_fn[13];
static _Atomic int test_failed;
static void *tester(void *p)
{
	uint32_t n = (uint32_t)(uintptr_t)p;
	g32 lock = test_page, turn = test_page + 64, key = test_page + 128, atomic = test_page + 136;
	uint32_t *shared = G2H(test_page + 256);	// a counter for the lock, whose turn it is, items, done
#define CALL(i, ...) (uint32_t)gcall(test_fn[i], __VA_ARGS__)
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "pthread: thread %u, line %d: %s\n", n, __LINE__, #x); test_failed = 1; } } while (0)
	_Atomic uint32_t *passed = G2H(test_page + 1024);	// blocks on their way from one thread to another
	uint32_t mine = CALL(0, 0), k = *(uint32_t *)G2H(key);
	CHECK(CALL(2, 1, k) == 0);
	for (uint32_t i = 0; i < ROUNDS; i++) {
		CHECK(CALL(0, 0) == mine);
		CHECK(!CALL(1, 2, k, mine + i));
		if (i % 7) CHECK(!CALL(3, 1, lock));
		else for (uint32_t rc; (rc = CALL(4, 1, lock));) { CHECK(rc == EBUSY); sched_yield(); }
		CHECK(!CALL(3, 1, lock));		// again: it is recursive
		shared[0]++;
		CHECK(!CALL(5, 1, lock));
		if (i % 200 == 0) {			// in turns, waiting with the lock taken twice
			CHECK(!CALL(3, 1, lock));
			while (shared[1] != n) CHECK(!CALL(6, 2, turn, lock));
			shared[1] = (n + 1) % TESTERS;
			CHECK(!CALL(8, 1, turn));
			CHECK(!CALL(5, 1, lock));
		}
		CHECK(!CALL(5, 1, lock));
		if (i % 50 == 0) CHECK(CALL(5, 1, lock) == EPERM);
		CHECK(!CALL(7, 1, turn));		// waits check again, so any signal is harmless
		CALL(9, 2, 1, atomic);
		CHECK(CALL(2, 1, k) == mine + i);
		uint32_t size = (i * 2654435761u >> 20) % (i % 16 ? 300 : 2100), block = CALL(11, 1, size);
		CHECK(block && !(block & 15) && gmalloc_size(block) >= size);
		if (size >= 8) {
			uint32_t *w = G2H(block);
			for (uint32_t j = 0; j < size / 4; j++) w[j] = j ? block ^ j : size;
			block = passed[i * 7 % 300] ? atomic_exchange(&passed[i * 7 % 300], block) : atomic_exchange(&passed[(i * 7 + n) % 300], block);
			if (!block) continue;
			w = G2H(block), size = w[0];
			for (uint32_t j = 1; j < size / 4; j++) if (w[j] != (block ^ j)) { CHECK(!"another's block"); break; }
		}
		CALL(12, 1, block);
	}
	return NULL;
}
int pthread_test(void)
{
	static const char *const names[13] = { "_pthread_self", "_pthread_setspecific", "_pthread_getspecific", "_pthread_mutex_lock", "_pthread_mutex_trylock",
		"_pthread_mutex_unlock", "_pthread_cond_wait", "_pthread_cond_signal", "_pthread_cond_broadcast", "_OSAtomicAdd32Barrier", "_pthread_key_create", "_malloc", "_free" };
	uint32_t n = 0;
	test_page = low_pages(4096, PROT_READ | PROT_WRITE);
	for (int i = 0; i < 13; i++) test_fn[i] = host_lookup(names[i]);
	*(uint32_t *)G2H(test_page) = SIG_MUTEX_RECURSE;
	*(uint32_t *)G2H(test_page + 64) = 0x3CB0B1BB;	// PTHREAD_COND_INITIALIZER
	CHECK(!CALL(10, 1, test_page + 128));
	pthread_t t[TESTERS];
	for (uintptr_t i = 0; i < TESTERS; i++) pthread_create(&t[i], NULL, tester, (void *)i);
	for (int i = 0; i < TESTERS; i++) pthread_join(t[i], NULL);
	CHECK(*(uint32_t *)G2H(test_page + 256) == TESTERS * ROUNDS);
	CHECK(*(uint32_t *)G2H(test_page + 136) == TESTERS * ROUNDS);
	// key deletion clears the value for the next key in its place
	uint32_t k = *(uint32_t *)G2H(test_page + 128);
	CHECK(!CALL(1, 2, k, 5));
	CHECK(!(uint32_t)gcall(host_lookup("_pthread_key_delete"), 1, k));
	CHECK(!CALL(10, 1, test_page + 128) && CALL(2, 1, k) == 0);
	low_free(test_page);
	return !test_failed;
}
