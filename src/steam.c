// Steam bridge: the game's own 32-bit libsteam_api talks to the real 64-bit
// Steam client. Steam keeps doing every check (login, ownership of the app).
//
// - dlopen("...steamclient.dylib") from the guest returns STEAM_HANDLE; its
//   symbols (CreateInterface, Steam_BGetCallback, ...) are host thunks into
//   the x86_64 steamclient.dylib inside the running Steam app.
// - Interface objects reach the guest as proxies: a guest block whose vptr is a
//   guest vtable of host stubs, one per method, in the i386 vtable order taken
//   from libsteam_api's flat wrappers (tools/gen_steam.py).
// - Callback payloads use #pragma pack(4) on macOS, the same layout in 32 and
//   64-bit, so they are copied as bytes; only CallbackMsg_t itself is converted.
#include "steam.h"
#include <dlfcn.h>
#include <string.h>
#include <pthread.h>
#include <setjmp.h>
#include <time.h>

void call_sig(void *fn, const char *sig, const char *name, uint32_t *a, struct hres *r);
g32 hobj_wrap_block(void *h, uint32_t size, g32 first_word);
g32 hfn_stub(struct hfn *f);

static void *steamclient;
static pthread_mutex_t lk = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;

static void *sc_sym(const char *name)
{
	if (!steamclient) {
		char p[1024];
		snprintf(p, sizeof p, "%s/Library/Application Support/Steam/Steam.AppBundle/Steam/Contents/MacOS/steamclient.dylib",
			 getenv("HOME"));
		steamclient = dlopen(p, RTLD_NOW | RTLD_LOCAL);
		if (!steamclient) die("cannot load the Steam client library: %s", dlerror());
		LOG("steam: loaded host %s\n", p);
	}
	void *f = dlsym(steamclient, name);
	if (!f) die("steamclient.dylib has no %s", name);
	return f;
}

// ---- interface proxies -------------------------------------------------------
// ---- older interface versions ------------------------------------------------
// Layouts from older Steamworks SDKs, in vtable order, for interfaces whose
// order changed later (ISteamGameServer 014 moved its deprecated calls and
// dropped the heartbeat ones). Signatures come from the newest table by name.
struct legacy { const char *version, *from; const char *names[64]; };
static const struct legacy legacy_ifaces[] = {
	// Steamworks 1.42-1.47 (the last SDKs with the SteamGameServer() accessor)
	{ "SteamGameServer012", "SteamGameServer014", {
		"InitGameServer", "SetProduct", "SetGameDescription", "SetModDir", "SetDedicatedServer", "LogOn",
		"LogOnAnonymous", "LogOff", "BLoggedOn", "BSecure", "GetSteamID", "WasRestartRequested",
		"SetMaxPlayerCount", "SetBotPlayerCount", "SetServerName", "SetMapName", "SetPasswordProtected",
		"SetSpectatorPort", "SetSpectatorServerName", "ClearAllKeyValues", "SetKeyValue", "SetGameTags",
		"SetGameData", "SetRegion", "SendUserConnectAndAuthenticate", "CreateUnauthenticatedUserConnection",
		"SendUserDisconnect", "BUpdateUserData", "GetAuthSessionTicket", "BeginAuthSession", "EndAuthSession",
		"CancelAuthTicket", "UserHasLicenseForApp", "RequestUserGroupStatus", "GetGameplayStats",
		"GetServerReputation", "GetPublicIP", "HandleIncomingPacket", "GetNextOutgoingPacket",
		"EnableHeartbeats", "SetHeartbeatInterval", "ForceHeartbeat", "AssociateWithClan",
		"ComputeNewPlayerCompatibility", NULL } },
	// Steamworks 1.39-1.41 (Counter-Strike: Source's client.dylib)
	{ "SteamClient017", "SteamClient020", {
		"CreateSteamPipe", "BReleaseSteamPipe", "ConnectToGlobalUser", "CreateLocalUser", "ReleaseUser",
		"GetISteamUser", "GetISteamGameServer", "SetLocalIPBinding", "GetISteamFriends", "GetISteamUtils",
		"GetISteamMatchmaking", "GetISteamMatchmakingServers", "GetISteamGenericInterface",
		"GetISteamUserStats", "GetISteamGameServerStats", "GetISteamApps", "GetISteamNetworking",
		"GetISteamRemoteStorage", "GetISteamScreenshots", "RunFrame", "GetIPCCallCount",
		"SetWarningMessageHook", "BShutdownIfAllPipesClosed", "GetISteamHTTP",
		"DEPRECATED_GetISteamUnifiedMessages", "GetISteamController", "GetISteamUGC", "GetISteamAppList",
		"GetISteamMusic", "GetISteamMusicRemote", "GetISteamHTMLSurface",
		"DEPRECATED_Set_SteamAPI_CPostAPIResultInProcess", "DEPRECATED_Remove_SteamAPI_CPostAPIResultInProcess",
		"Set_SteamAPI_CCheckCallbackRegisteredInProcess", "GetISteamInventory", "GetISteamVideo",
		"GetISteamParentalSettings", NULL } },
	{ 0 }
};
// methods only old versions have
static const struct smethod legacy_extra[] = {
	{ "EnableHeartbeats", NULL, "v:oB", 0, -1 }, { "SetHeartbeatInterval", NULL, "v:oi", 0, -1 },
	{ "ForceHeartbeat", NULL, "v:o", 0, -1 }, { "RunFrame", NULL, "v:o", 0, -1 },
	{ "GetIPCCallCount", NULL, "u:o", 0, -1 },
	{ "DEPRECATED_GetISteamUnifiedMessages", NULL, "o:oiip", 3, -1 },
	{ NULL }
};

static const struct siface *exact_iface(const char *version)
{
	for (const struct siface *i = steam_ifaces; i->cls; i++)
		if (!strcmp(i->version, version)) return i;
	return NULL;
}

static const struct siface *legacy_iface(const char *version)
{
	static struct siface *made[16];
	for (int L = 0; legacy_ifaces[L].version; L++) {
		const struct legacy *lg = &legacy_ifaces[L];
		if (strcmp(lg->version, version)) continue;
		if (made[L]) return made[L];
		const struct siface *from = exact_iface(lg->from);
		if (!from) return NULL;
		int n = 0;
		while (lg->names[n]) n++;
		struct smethod *m = calloc((size_t)n, sizeof *m);
		for (int k = 0; k < n; k++) {
			const char *want = lg->names[k];
			const struct smethod *src = NULL;
			for (int j = 0; j < from->n && !src; j++) {
				const char *have = from->m[j].name;
				size_t wl = strlen(want);
				if (!strcmp(have, want) || (!strncmp(have, want, wl) && !strcmp(have + wl, "_DEPRECATED"))) src = &from->m[j];
			}
			for (int j = 0; legacy_extra[j].name && !src; j++) if (!strcmp(legacy_extra[j].name, want)) src = &legacy_extra[j];
			m[k] = src ? *src : (struct smethod){ want, NULL, "X:o", 0, -1 };
			m[k].name = want;
			m[k].flat = NULL;
			m[k].slot = k;		// fixed: the SDK order above
		}
		struct siface *in = calloc(1, sizeof *in);
		*in = (struct siface){ from->cls, lg->version, n, m };
		LOG("steam: %s laid out from the older SDK order (%d methods)\\n", version, n);
		return made[L] = in;
	}
	return NULL;
}

static const struct siface *find_iface(const char *version)
{
	const struct siface *exact = exact_iface(version);
	if (exact) return exact;
	const struct siface *old = legacy_iface(version);
	if (old) return old;
	// A newer version than our tables know (SteamClient021): borrow the names
	// and signatures of the newest known one. Slots still come from probing
	// the game's own wrappers, which match the version it asked for; methods
	// only the newer version has stop the game with a clear message.
	size_t pl = strlen(version);
	while (pl && version[pl - 1] >= '0' && version[pl - 1] <= '9') pl--;
	const struct siface *best = NULL;
	int want = atoi(version + pl);
	for (const struct siface *i = steam_ifaces; i->cls; i++)
		if (!strncmp(i->version, version, pl) && strlen(i->version) > pl &&
		    i->version[pl] >= '0' && i->version[pl] <= '9' && atoi(i->version + pl) < want &&
		    (!best || atoi(i->version + pl) > atoi(best->version + pl)))
			best = i;	// older interfaces had other layouts: those stay unbridged
	if (best) {
		fprintf(stderr, "[mac32] steam: %s is newer than our tables; using %s's methods\n", version, best->version);
		return best;
	}
	// Older than our tables: most interfaces only ever gained methods at the
	// end, so the nearest newer layout begins with the older one. Copy it
	// under the old name, with SDK-order slots (the game's own wrappers, if
	// any, describe a different version).
	const struct siface *next = NULL;
	for (const struct siface *i = steam_ifaces; i->cls; i++)
		if (!strncmp(i->version, version, pl) && strlen(i->version) > pl &&
		    i->version[pl] >= '0' && i->version[pl] <= '9' && atoi(i->version + pl) > want &&
		    (!next || atoi(i->version + pl) < atoi(next->version + pl)))
			next = i;
	if (!next) return NULL;
	static struct siface older[32];
	static int nolder;
	for (int i = 0; i < nolder; i++) if (!strcmp(older[i].version, version)) return &older[i];
	if (nolder == 32) return NULL;
	struct smethod *m = calloc((size_t)next->n, sizeof *m);
	for (int k = 0; k < next->n; k++) { m[k] = next->m[k]; m[k].flat = NULL; m[k].slot = k; }
	older[nolder] = (struct siface){ next->cls, strdup(version), next->n, m };
	fprintf(stderr, "[mac32] steam: %s is older than our tables; using the start of %s's methods\n", version, next->version);
	return &older[nolder++];
}

// ---- vtable layout, measured from the game's own libsteam_api ---------------
// Each SteamAPI_<Interface>_<Method> flat wrapper does `this->vtbl[k](...)`.
// Calling it once with a probe object whose vtable slots record their index
// tells us k for the SDK version this game was built with.
#define PROBE_SLOTS 256
static void steam_method(struct hfn *h, uint32_t *args, struct hres *r);
static g32 probe_obj, probe_vt, probe_args;
static __thread int probe_hit;
static __thread jmp_buf *probe_jb;
uint64_t cpu_tsd_get(void);
void cpu_tsd_set(uint64_t v);
// Record the slot and leave the wrapper at once: running the rest of it could
// go wrong (a struct-returning slot is expected to pop its hidden pointer).
static void probe_slot(struct hfn *h, uint32_t *args, struct hres *r)
{
	(void)args;
	probe_hit = (int)h->size;
	r->rax = 0;
	if (probe_jb) _longjmp(*probe_jb, 1);
}
static int probe(g32 wrapper)
{
	if (!probe_obj) {
		g32 vt = gcalloc(PROBE_SLOTS, 4);
		for (int k = 0; k < PROBE_SLOTS; k++) {
			struct hfn *f = calloc(1, sizeof *f);
			f->name = "steam:probe";
			f->kind = 'C';
			f->fn = (void *)probe_slot;
			f->size = (uint32_t)k;
			((g32 *)G2H(vt))[k] = hfn_stub(f);
		}
		probe_obj = gcalloc(1, 64);
		probe_vt = vt;
		// args: this (or a struct-return pointer) then scratch pointers
		g32 scratch = gcalloc(1, 1024);
		probe_args = gcalloc(18, 4);
		uint32_t *a = G2H(probe_args);
		a[0] = a[1] = probe_obj;
		for (int i = 2; i < 18; i++) a[i] = scratch;
	}
	memset(G2H(probe_obj), 0, 64);
	*(g32 *)G2H(probe_obj) = probe_vt;	// a struct-returning wrapper may have written over it
	probe_hit = -1;
	jmp_buf jb;
	uint64_t saved = cpu_tsd_get();
	if (!_setjmp(jb)) {
		probe_jb = &jb;
		gcallv(wrapper, 18, G2H(probe_args), NULL);
	}
	probe_jb = NULL;
	cpu_tsd_set(saved);
	return probe_hit;
}

struct layout { const struct siface *in; int n; const struct smethod **slot; g32 vtable; };
static struct layout layouts[256];
static int nlayouts;

static struct layout *layout_for(const struct siface *in)
{
	for (int i = 0; i < nlayouts; i++) if (layouts[i].in == in) return &layouts[i];
	if (nlayouts == 256) die("too many Steam interfaces");
	struct layout *L = &layouts[nlayouts++];
	L->in = in;
	const struct smethod **slot = calloc(PROBE_SLOTS, sizeof *slot);
	int n = 0, probed = 0, flat = 0;
	// the game's wrappers describe the version its libsteam_api was built for;
	// if that library has the accessor of some other version only (Timeline
	// v001 vs the engine's V004), its layout says nothing about this one
	int may_probe = 1;
	{
		const char *v = in->version + strlen(in->version);
		while (v > in->version && v[-1] >= '0' && v[-1] <= '9') v--;
		int want = atoi(v), other = 0, same = 0;
		char acc[128];
		for (int k = 1; k < 40 && *v; k++) {
			snprintf(acc, sizeof acc, "_SteamAPI_%s_v%03d", in->cls + 1, k);
			if (macho_find_any(acc)) { if (k == want) same = 1; else other = 1; }
		}
		if (other && !same) {
			may_probe = 0;
			LOG("steam: %s: the game's libsteam_api has another version; SDK order\n", in->version);
		}
	}
	for (int k = 0; k < in->n; k++) {
		const struct smethod *m = &in->m[k];
		int idx = m->slot;
		if (idx < 0 && m->flat && may_probe) {
			flat++;
			char name[256];
			snprintf(name, sizeof name, "_%s", m->flat);
			g32 w = macho_find_any(name);
			if (w && host_lookup(name) != w) {		// a guest wrapper, not one of our stubs
				idx = probe(w);
				if (idx >= 0) probed++;
			}
		}
		if (idx < 0 && probed == 0 && m->slot < 0) idx = k;	// no wrappers in this game: JSON order
		if (idx < 0 || idx >= PROBE_SLOTS) continue;
		if (getenv("MAC32_STEAMDUMP")) fprintf(stderr, "[steamdump] %s %d %s\n", in->version, idx, m->name);
		if (!slot[idx]) slot[idx] = m;
		if (idx + 1 > n) n = idx + 1;
	}
	// methods the game's library has no wrapper for (SetTimelineGameMode...):
	// JSON order is vtable order, so put one at its JSON position when that
	// slot is free and a neighbour sits at its own JSON position too
	for (int k = 0; probed && k < in->n && k < PROBE_SLOTS; k++) {
		const struct smethod *m = &in->m[k];
		int placed = 0;
		for (int j = 0; j < n && !placed; j++) placed = slot[j] == m;
		if (placed || slot[k] || m->slot >= 0) continue;
		if ((k > 0 && slot[k - 1] == &in->m[k - 1]) || (k + 1 < in->n && slot[k + 1] == &in->m[k + 1])) {
			slot[k] = m;
			if (k + 1 > n) n = k + 1;
			if (getenv("MAC32_STEAMDUMP")) fprintf(stderr, "[steamdump] %s %d %s (by order)\n", in->version, k, m->name);
		}
	}
	if (flat && !probed)
		fprintf(stderr, "[mac32] steam: %s: this libsteam_api has no flat wrappers; layout taken from "
			"the SDK description and not verified\n", in->version);
	LOG("steam: %s: %d slots, %d placed by probing\n", in->version, n, probed);
	L->n = n;
	L->slot = slot;
	return L;
}

static g32 guest_vtable(const struct siface *in)
{
	struct layout *L = layout_for(in);
	if (L->vtable) return L->vtable;
	g32 vt = gcalloc((uint32_t)(L->n ? L->n : 1), 4);
	static const struct smethod unbridged = { "private", NULL, "X:o", 0, -1 };
	for (int k = 0; k < L->n; k++) {
		const struct smethod *m = L->slot[k] ? L->slot[k] : &unbridged;
		struct hfn *f = calloc(1, sizeof *f);
		char *nm = malloc(strlen(in->version) + strlen(m->name) + 24);
		sprintf(nm, "steam:%s::%s#%d", in->version, m->name, k);
		f->name = nm;
		f->kind = 'C';
		f->fn = (void *)steam_method;
		f->sig = m->sig;
		f->size = (uint32_t)k;
		f->ctx = m;
		((g32 *)G2H(vt))[k] = hfn_stub(f);
	}
	L->vtable = vt;
	return vt;
}

static g32 wrap_iface(void *host, const char *version)
{
	if (!host) return 0;
	const struct siface *in = find_iface(version);
	if (!in) {
		fprintf(stderr, "[mac32] steam: interface %s is not bridged; calls into it will stop the game\n", version);
		struct smethod *unknown = calloc(64, sizeof *unknown);
		struct siface *u = calloc(1, sizeof *u);
		for (int k = 0; k < 64; k++) {
			char *n = malloc(32);
			snprintf(n, 32, "method_%d", k);
			unknown[k] = (struct smethod){ n, NULL, "X:o", 0, k };
		}
		*u = (struct siface){ "unknown", strdup(version), 64, unknown };
		in = u;
	}
	pthread_mutex_lock(&lk);
	g32 g = hobj_wrap_block(host, 16, guest_vtable(in));
	pthread_mutex_unlock(&lk);
	LOG("steam: %s -> proxy %#x\n", version, g);
	return g;
}

// guest stack slot of 1-based parameter n (after this), given the signature
static uint32_t slot_of(const char *sig, int n)
{
	uint32_t s = 1;			// slot 0 is this
	const char *a = strchr(sig, ':') + 2;
	for (int i = 1; i < n; i++, a++) s += (*a == 'l' || *a == 'd') ? 2 : 1;
	return s;
}

// ---- server browser (ISteamMatchmakingServers) ---------------------------------
// The game passes its own response objects (C++ objects with i386 vtables)
// that Steam calls back as servers answer. Steam gets a host stand-in per
// object whose methods call the game's vtable slots.
enum { LIST_RESP, PING_RESP, PLAYERS_RESP, RULES_RESP };
struct rproxy { void **vtbl; g32 guest; };
#define GSLOT(p, k) (*(g32 *)G2H(*(g32 *)G2H((p)->guest) + 4 * (k)))

// gameserveritem_t: the same on both sides up to m_szGameTags; m_steamID
// (uint64) is 4-aligned on i386 (offset 364) and 8-aligned here (368)
enum { GSI_HEAD = 364, GSI_SIZE32 = 372 };
static g32 gsi_to_guest(const void *host)
{
	static g32 ring[64];
	static unsigned next;
	if (!host) return 0;
	g32 *slot = &ring[next++ % 64];
	if (!*slot) *slot = gcalloc(1, GSI_SIZE32);
	memcpy(G2H(*slot), host, GSI_HEAD);
	memcpy(G2H(*slot + GSI_HEAD), (const char *)host + 368, 8);
	return *slot;
}
static g32 gstr_tmp(const char *s)
{
	static __thread g32 buf[2];
	static __thread uint32_t cap[2];
	static __thread int which;
	int w = which++ & 1;
	uint32_t n = (uint32_t)strlen(s ? s : "") + 1;
	if (n > cap[w]) { gfree(buf[w]); cap[w] = n + 64; buf[w] = gmalloc(cap[w]); }
	memcpy(G2H(buf[w]), s ? s : "", n);
	return buf[w];
}
static void lr_responded(struct rproxy *p, void *req, int i) { gcall(GSLOT(p, 0), 3, p->guest, hobj_wrap(req), (uint32_t)i); }
static void lr_failed(struct rproxy *p, void *req, int i) { gcall(GSLOT(p, 1), 3, p->guest, hobj_wrap(req), (uint32_t)i); }
static void lr_complete(struct rproxy *p, void *req, int resp) { gcall(GSLOT(p, 2), 3, p->guest, hobj_wrap(req), (uint32_t)resp); }
static void pr_responded(struct rproxy *p, const void *item) { gcall(GSLOT(p, 0), 2, p->guest, gsi_to_guest(item)); }
static void pr_failed(struct rproxy *p) { gcall(GSLOT(p, 1), 1, p->guest); }
static void pl_add(struct rproxy *p, const char *name, int score, float played)
{
	uint32_t f;
	memcpy(&f, &played, 4);
	gcall(GSLOT(p, 0), 4, p->guest, gstr_tmp(name), (uint32_t)score, f);
}
static void pl_failed(struct rproxy *p) { gcall(GSLOT(p, 1), 1, p->guest); }
static void pl_complete(struct rproxy *p) { gcall(GSLOT(p, 2), 1, p->guest); }
static void ru_responded(struct rproxy *p, const char *k, const char *v)
{
	g32 gk = gstr_tmp(k), gv = gstr_tmp(v);
	gcall(GSLOT(p, 0), 3, p->guest, gk, gv);
}
static void ru_failed(struct rproxy *p) { gcall(GSLOT(p, 1), 1, p->guest); }
static void ru_complete(struct rproxy *p) { gcall(GSLOT(p, 2), 1, p->guest); }
static void *resp_vtables[4][3] = {
	{ (void *)lr_responded, (void *)lr_failed, (void *)lr_complete },
	{ (void *)pr_responded, (void *)pr_failed, NULL },
	{ (void *)pl_add, (void *)pl_failed, (void *)pl_complete },
	{ (void *)ru_responded, (void *)ru_failed, (void *)ru_complete },
};
static void *resp_proxy(g32 guest, int kind)
{
	if (!guest) return NULL;
	static struct { g32 guest; int kind; struct rproxy *p; } made[256];
	static int n;
	pthread_mutex_lock(&lk);
	for (int i = 0; i < n; i++)
		if (made[i].guest == guest && made[i].kind == kind) { pthread_mutex_unlock(&lk); return made[i].p; }
	struct rproxy *p = calloc(1, sizeof *p);
	p->vtbl = resp_vtables[kind];
	p->guest = guest;
	if (n < 256) made[n++] = (typeof(made[0])){ guest, kind, p };
	pthread_mutex_unlock(&lk);
	return p;
}

// returns 1 when it handled the call
static int server_browser(const struct smethod *m, void *fn, void *self, uint32_t *args, struct hres *r)
{
	const char *n = m->name;
	if (!strncmp(n, "Request", 7) && strstr(n, "ServerList")) {
		void *req;
		if (!strcmp(n, "RequestLANServerList")) {
			req = ((void *(*)(void *, uint32_t, void *))fn)(self, args[1], resp_proxy(args[2], LIST_RESP));
		} else {
			// (app, MatchMakingKeyValuePair_t **filters, count, response): the
			// pairs (two char[256]) are the same on both sides, the array is not
			uint32_t cnt = args[3];
			void **filters = cnt ? calloc(cnt, sizeof *filters) : NULL;
			for (uint32_t i = 0; i < cnt; i++) filters[i] = G2H(((g32 *)G2H(args[2]))[i]);
			req = ((void *(*)(void *, uint32_t, void **, uint32_t, void *))fn)(self, args[1], filters, cnt,
										 resp_proxy(args[4], LIST_RESP));
			free(filters);
		}
		r->rax = req ? hobj_wrap(req) : 0;
		return 1;
	}
	if (!strcmp(n, "GetServerDetails")) {
		void *item = ((void *(*)(void *, void *, int))fn)(self, hobj_unwrap(args[1]), (int)args[2]);
		r->rax = gsi_to_guest(item);
		return 1;
	}
	int kind = !strcmp(n, "PingServer") ? PING_RESP : !strcmp(n, "PlayerDetails") ? PLAYERS_RESP :
		   !strcmp(n, "ServerRules") ? RULES_RESP : -1;
	if (kind >= 0) {	// (ip, port, response) -> HServerQuery
		r->rax = (uint32_t)((int (*)(void *, uint32_t, uint16_t, void *))fn)(self, args[1], (uint16_t)args[2],
										      resp_proxy(args[3], kind));
		return 1;
	}
	return 0;
}

// Counter-Strike's scoreboard asks for the relationship, avatar and avatar size of
// every player several times a second, shown or not. Each question goes to the Steam
// process and takes some 150 us, so one round is a 5 ms frame. Answers are kept
// until Steam reports a change to that player, or for a while; expired ones are
// asked again one at a time, not all in one frame. Main thread only.
struct answer { const struct smethod *method; void *self; uint64_t about; uint64_t rax; int width, height; double until; };
static struct answer answers[1024];
static double last_question;

static double seconds(void) { return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9; }

static int remembered(const struct smethod *m)
{
	return !strcmp(m->name, "GetFriendRelationship") || !strcmp(m->name, "GetSmallFriendAvatar") || !strcmp(m->name, "GetImageSize");
}

static void ask_or_remember(const struct smethod *m, void *fn, void *self, const char *name, uint32_t *args, struct hres *r)
{
	int size = m->name[3] == 'I';			// about an image, not a player
	uint64_t about = size ? args[1] : args[1] | (uint64_t)args[2] << 32;
	double now = seconds();
	struct answer *a = NULL;
	unsigned at = (unsigned)((about ^ about >> 32 ^ (uintptr_t)m >> 4) * 0x9e3779b1u) >> 22;
	for (unsigned i = 0; i < 8 && !a; i++) {
		struct answer *b = &answers[(at + i) % 1024];
		if (!b->method || (b->method == m && b->self == self && b->about == about)) a = b;
	}
	if (!a) a = &answers[at];			// full around here: replace one
	int known = a->method == m && a->self == self && a->about == about;
	if (known && a->until && (now < a->until || now < last_question + 0.1)) {
		if (size) *(int *)G2H(args[2]) = a->width, *(int *)G2H(args[3]) = a->height;
		r->rax = a->rax;
		return;
	}
	// Opening the scoreboard asks about every player at once. After a millisecond of
	// questions the other avatars are "not yet here", and the game asks again shortly.
	static double busy_from, busy;
	if (now > busy_from + 0.02) busy_from = now, busy = 0;
	if (!known && busy > 0.001 && !strcmp(m->name, "GetSmallFriendAvatar")) { r->rax = 0; return; }
	call_sig(fn, m->sig, name, args, r);
	last_question = seconds();
	busy += last_question - now;
	*a = (struct answer){ .method = m, .self = self, .about = about, .rax = r->rax };
	if (size) {
		if (!(r->rax & 0xff)) return;
		a->width = *(int *)G2H(args[2]), a->height = *(int *)G2H(args[3]);
	}
	// no avatar, or not yet: ask again soon
	int none = m->name[3] == 'S' && (int32_t)r->rax <= 0;
	a->until = now + (none ? 1 : 10);
}

static void something_changed(uint64_t player)
{
	for (int i = 0; i < 1024; i++) if (answers[i].about == player) answers[i].until = 0;
}

// Every frame a game lets Steam work, collects its news and, when it is a server,
// sends what Steam has for other machines. Each of these can go to the Steam process
// and wait there, now and then for many milliseconds. Hardly ever is there anything,
// so for 4 ms after the last time there was nothing the answer stays "nothing".
enum { REST = 4000000 };
static uint64_t nanoseconds(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

static int rests(const struct smethod *m, void *fn, void *self, const char *name, uint32_t *args, struct hres *r)
{
	static __thread struct { void *self; uint64_t at; } packets, work;
	if (m->name[0] == 'G' && !strcmp(m->name, "GetNextOutgoingPacket")) {
		if (packets.self == self && nanoseconds() - packets.at < REST) { r->rax = 0; return 1; }
		call_sig(fn, m->sig, name, args, r);
		packets.self = (uint32_t)r->rax ? NULL : self, packets.at = nanoseconds();
		return 1;
	}
	if (m->name[0] == 'R' && !strcmp(m->name, "RunFrame") && !strncmp(name, "steam:SteamUtils", 16)) {
		if (work.self == self && nanoseconds() - work.at < REST) return 1;
		call_sig(fn, m->sig, name, args, r);
		work.self = self, work.at = nanoseconds();
		return 1;
	}
	return 0;
}

static void steam_method(struct hfn *h, uint32_t *args, struct hres *r)
{
	const struct smethod *m = h->ctx;
	if (strchr(m->sig, 'X') && !strstr(h->name, "SteamMatchMakingServers"))
		die("Steam method %s is not bridged yet (signature %s)", h->name, m->sig);
	void *self = hobj_unwrap(args[0]);
	void *fn = (*(void ***)self)[h->size];
	if (strstr(h->name, "SteamMatchMakingServers") && server_browser(m, fn, self, args, r)) return;
	if (strchr(m->sig, 'X')) die("Steam method %s is not bridged yet (signature %s)", h->name, m->sig);
	if (getenv("MAC32_STEAMARGS") && strstr(m->name, getenv("MAC32_STEAMARGS")))
		fprintf(stderr, "[steamargs] %s: %08x %08x %08x %08x %08x %08x\n", m->name, args[1], args[2], args[3], args[4], args[5], args[6]);
	if (m->sig[0] == 'I') {
		char s2[64];
		snprintf(s2, sizeof s2, "h%s", m->sig + 1);	// raw host pointer back
		call_sig(fn, s2, h->name, args, r);
		const char *ver = m->ver_arg ? G2H(args[slot_of(m->sig, m->ver_arg)]) : "?";
		r->rax = wrap_iface((void *)(uintptr_t)r->rax, ver);
		return;
	}
	if (pthread_main_np() && remembered(m)) ask_or_remember(m, fn, self, h->name, args, r);
	else if (!rests(m, fn, self, h->name, args, r)) call_sig(fn, m->sig, h->name, args, r);
}

// ---- steamclient exports -------------------------------------------------------
static void t_CreateInterface(uint32_t *args, struct hres *r)
{
	void *(*f)(const char *, int *) = sc_sym("CreateInterface");
	const char *v = G2H(A(0));
	void *o = f(v, A(1) ? G2H(A(1)) : NULL);
	LOG("steam: CreateInterface(%s) -> %p\n", v, o);
	RET(wrap_iface(o, v));
}
// CallbackMsg_t: {HSteamUser user; int id; uint8 *param; int size} (pointer 8 bytes on host)
struct host_msg { int32_t user, id; uint8_t *param; int32_t size; };
static __thread g32 cb_buf;
static __thread uint32_t cb_cap;
static void t_Steam_BGetCallback(uint32_t *args, struct hres *r)
{
	int (*f)(int32_t, struct host_msg *) = sc_sym("Steam_BGetCallback");
	static __thread struct { uint32_t pipe; uint64_t at; } nothing[2];	// a player's and a server's
	unsigned which = A(0) & 1;
	if (nothing[which].at && nothing[which].pipe == A(0) && nanoseconds() - nothing[which].at < REST) { RET(0); return; }
	struct host_msg m;
	int ok = f((int32_t)A(0), &m) & 0xff;
	nothing[which].pipe = A(0), nothing[which].at = ok ? 0 : nanoseconds();
	if (ok) {
		if ((uint32_t)m.size > cb_cap) {
			gfree(cb_buf);
			cb_cap = (uint32_t)m.size + 256;
			cb_buf = gmalloc(cb_cap);
		}
		memcpy(G2H(cb_buf), m.param, (size_t)m.size);
		enum { PERSONA_STATE_CHANGE = 304, AVATAR_IMAGE_LOADED = 334 };		// both start with the player's id
		if ((m.id == PERSONA_STATE_CHANGE || m.id == AVATAR_IMAGE_LOADED) && m.size >= 8) {
			uint64_t player;
			memcpy(&player, m.param, 8);
			something_changed(player);
		}
		uint32_t *g = G2H(A(1));
		g[0] = (uint32_t)m.user; g[1] = (uint32_t)m.id; g[2] = cb_buf; g[3] = (uint32_t)m.size;
	}
	RET(ok);
}
static void t_Steam_FreeLastCallback(uint32_t *args, struct hres *r)
{
	int (*f)(int32_t) = sc_sym("Steam_FreeLastCallback");
	RET(f((int32_t)A(0)) & 0xff);
}
static void t_Steam_GetAPICallResult(uint32_t *args, struct hres *r)
{
	// pipe, SteamAPICall_t (2 words), void *buf, int size, int expected, bool *failed
	int (*f)(int32_t, uint64_t, void *, int, int, uint8_t *) = sc_sym("Steam_GetAPICallResult");
	uint64_t call = A(1) | (uint64_t)A(2) << 32;
	RET(f((int32_t)A(0), call, G2H(A(3)), (int)A(4), (int)A(5), A(6) ? G2H(A(6)) : NULL) & 0xff);
}
static void t_Steam_ReleaseThreadLocalMemory(uint32_t *args, struct hres *r)
{
	void (*f)(int) = sc_sym("Steam_ReleaseThreadLocalMemory");
	f(A(0) & 0xff);
	(void)r;
}
static void t_breakpad(uint32_t *args, struct hres *r) { (void)args; RET(0); }

// ---- the old global accessors -----------------------------------------------
// Games built with Steamworks 1.47 or older import SteamApps(), SteamUser()...
// from libsteam_api; newer libraries (Half-Life's is from 2026) export only
// the versioned SteamAPI_SteamApps_v008() style. Steam only appends methods to
// these interfaces, so the newest version serves an older caller.
static g32 call_guest(const char *const *names, int nargs, const uint32_t *args)
{
	for (; *names; names++) {
		g32 f = macho_find_any(*names);
		if (f) return (g32)gcallv(f, nargs, args, NULL);
	}
	return 0;
}
#define ACCESSOR(fn, ...) static void fn(uint32_t *args, struct hres *r) { \
	(void)args; static const char *const n[] = { __VA_ARGS__, NULL }; RET(call_guest(n, 0, NULL)); }
ACCESSOR(t_SteamApps, "_SteamAPI_SteamApps_v008")
ACCESSOR(t_SteamUser, "_SteamAPI_SteamUser_v023", "_SteamAPI_SteamUser_v022", "_SteamAPI_SteamUser_v021", "_SteamAPI_SteamUser_v020")
ACCESSOR(t_SteamFriends, "_SteamAPI_SteamFriends_v017")
ACCESSOR(t_SteamHTTP, "_SteamAPI_SteamHTTP_v003")
ACCESSOR(t_SteamUtils, "_SteamAPI_SteamUtils_v010")
// the rest of the old accessors, on this libsteam_api's versioned ones
ACCESSOR(t_SteamMatchmaking, "_SteamAPI_SteamMatchmaking_v009")
ACCESSOR(t_SteamMatchmakingServers, "_SteamAPI_SteamMatchmakingServers_v002")
ACCESSOR(t_SteamNetworking, "_SteamAPI_SteamNetworking_v006")
ACCESSOR(t_SteamRemoteStorage, "_SteamAPI_SteamRemoteStorage_v016")
ACCESSOR(t_SteamScreenshots, "_SteamAPI_SteamScreenshots_v003")
ACCESSOR(t_SteamUGC, "_SteamAPI_SteamUGC_v016")
ACCESSOR(t_SteamAppList, "_SteamAPI_SteamAppList_v001")
ACCESSOR(t_SteamController, "_SteamAPI_SteamController_v008")
ACCESSOR(t_SteamMusic, "_SteamAPI_SteamMusic_v001")
ACCESSOR(t_SteamMusicRemote, "_SteamAPI_SteamMusicRemote_v001")
ACCESSOR(t_SteamHTMLSurface, "_SteamAPI_SteamHTMLSurface_v005")
ACCESSOR(t_SteamInventory, "_SteamAPI_SteamInventory_v003")
ACCESSOR(t_SteamVideo, "_SteamAPI_SteamVideo_v002")
ACCESSOR(t_SteamParentalSettings, "_SteamAPI_SteamParentalSettings_v001")
ACCESSOR(t_SteamGameServerUtils, "_SteamAPI_SteamGameServerUtils_v010")
ACCESSOR(t_SteamGameServerNetworking, "_SteamAPI_SteamGameServerNetworking_v006")
ACCESSOR(t_SteamGameServerStats, "_SteamAPI_SteamGameServerStats_v001")
ACCESSOR(t_SteamGameServerHTTP, "_SteamAPI_SteamGameServerHTTP_v003")
ACCESSOR(t_SteamGameServerUGC, "_SteamAPI_SteamGameServerUGC_v016")
ACCESSOR(t_SteamGameServerInventory, "_SteamAPI_SteamGameServerInventory_v003")
ACCESSOR(t_SteamUserStats, "_SteamAPI_SteamUserStats_v013", "_SteamAPI_SteamUserStats_v012", "_SteamAPI_SteamUserStats_v011")
// ISteamGameServer changed order in 013/014, so a game that imports the
// old SteamGameServer() accessor gets the version its SDK had: 012
static uint32_t game_server_user;
static g32 game_server;
static void t_SteamGameServer(uint32_t *args, struct hres *r)
{
	(void)args;
	static g32 user, find, ver;
	if (!find) {
		user = macho_find_any("_SteamGameServer_GetHSteamUser");
		find = macho_find_any("_SteamInternal_FindOrCreateGameServerInterface");
		ver = gstrdup("SteamGameServer012");
		if (!user || !find) die("this libsteam_api cannot make a SteamGameServer012 interface");
	}
	uint32_t h = (uint32_t)gcall(user, 0);
	// libsteam_api keeps one per user, and GoldSrc asks for it several times a frame
	if (h != game_server_user || !game_server) game_server_user = h, game_server = h ? (g32)gcall(find, 2, h, ver) : 0;
	RET(game_server);
}
// old SteamGameServer_Init(ip, steamPort, gamePort, queryPort, mode, version)
// has the arguments of the new SteamInternal_GameServer_Init
static void t_SteamGameServer_Init(uint32_t *args, struct hres *r)
{
	static const char *const n[] = { "_SteamInternal_GameServer_Init", NULL };
	game_server = 0;
	RET(call_guest(n, 6, args) & 0xff);
}

static struct hfn sc[] = {
	R("_SteamMatchmaking", t_SteamMatchmaking),
	R("_SteamMatchmakingServers", t_SteamMatchmakingServers),
	R("_SteamNetworking", t_SteamNetworking),
	R("_SteamRemoteStorage", t_SteamRemoteStorage),
	R("_SteamScreenshots", t_SteamScreenshots),
	R("_SteamUGC", t_SteamUGC),
	R("_SteamAppList", t_SteamAppList),
	R("_SteamController", t_SteamController),
	R("_SteamMusic", t_SteamMusic),
	R("_SteamMusicRemote", t_SteamMusicRemote),
	R("_SteamHTMLSurface", t_SteamHTMLSurface),
	R("_SteamInventory", t_SteamInventory),
	R("_SteamVideo", t_SteamVideo),
	R("_SteamParentalSettings", t_SteamParentalSettings),
	R("_SteamGameServerUtils", t_SteamGameServerUtils),
	R("_SteamGameServerNetworking", t_SteamGameServerNetworking),
	R("_SteamGameServerStats", t_SteamGameServerStats),
	R("_SteamGameServerHTTP", t_SteamGameServerHTTP),
	R("_SteamGameServerUGC", t_SteamGameServerUGC),
	R("_SteamGameServerInventory", t_SteamGameServerInventory),
	R("_SteamApps", t_SteamApps), R("_SteamUser", t_SteamUser), R("_SteamFriends", t_SteamFriends),
	R("_SteamHTTP", t_SteamHTTP), R("_SteamUtils", t_SteamUtils), R("_SteamUserStats", t_SteamUserStats),
	R("_SteamGameServer", t_SteamGameServer), R("_SteamGameServer_Init", t_SteamGameServer_Init),
	R("_mac32steam_CreateInterface", t_CreateInterface),
	R("_mac32steam_Steam_BGetCallback", t_Steam_BGetCallback),
	R("_mac32steam_Steam_FreeLastCallback", t_Steam_FreeLastCallback),
	R("_mac32steam_Steam_GetAPICallResult", t_Steam_GetAPICallResult),
	R("_mac32steam_Steam_ReleaseThreadLocalMemory", t_Steam_ReleaseThreadLocalMemory),
	R("_mac32steam_Breakpad_SteamMiniDumpInit", t_breakpad),
	R("_mac32steam_Breakpad_SteamSetAppID", t_breakpad),
	R("_mac32steam_Breakpad_SteamSetSteamID", t_breakpad),
	R("_mac32steam_Breakpad_SteamWriteMiniDumpSetComment", t_breakpad),
	R("_mac32steam_Breakpad_SteamWriteMiniDumpUsingExceptionInfoWithBuildId", t_breakpad),
};

// dlsym(STEAM_HANDLE, name) lands here
g32 steamclient_sym(const char *name)
{
	char n[256];
	snprintf(n, sizeof n, "_mac32steam_%s", name);
	g32 a = host_lookup(n);
	if (!a) fprintf(stderr, "[mac32] steam: libsteam_api asked steamclient for %s, which is not bridged\n", name);
	return a;
}

void thunks_steam_init(void) { REGISTER(sc); }
