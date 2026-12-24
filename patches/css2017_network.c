// Counter-Strike: Source, Mac programs of June 2017 (depot 232332): brings the network
// tables up to those of today's servers (version 11345315).
//
// Client and server each hold a list of the fields sent for every kind of object. The
// server sends only a checksum of its list and refuses a client with another one. The
// client takes the list from its own server.dylib, so that is where the differences go:
// fields added since 2017, some with more bits, and one new class. The game itself knows
// nothing of the new fields and passes over them, as it does in demos of another version.
#include "../src/patches.h"
#include <string.h>

#define W(at, offset) (*(uint32_t *)G2H((at) + (offset)))
#define F(at, offset) (*(float *)G2H((at) + (offset)))
#define TEXT(at) ((const char *)G2H(at))

enum { INT, FLOAT, VECTOR, STRING = 4, TABLE = 6 };		// SendPropType
enum { UNSIGNED = 1, NOSCALE = 4, CHANGES_OFTEN = 1 << 10 };	// SPROP_
// SendProp, SendTable, ServerClass
enum { P_TYPE = 0x08, P_BITS = 0x0c, P_LOW = 0x10, P_HIGH = 0x14, P_ELEMENTS = 0x20, P_NAME = 0x30, P_SCALE = 0x34, P_FLAGS = 0x38, P_PROXY = 0x3c, P_TABLE = 0x44, P_SIZE = 0x50 };
enum { T_PROPS = 0, T_COUNT = 4, T_NAME = 8, T_SIZE = 0x14 };
enum { C_NAME = 0, C_TABLE = 4, C_NEXT = 8, C_SIZE = 0x14 };
// RecvProp, RecvTable, ClientClass
enum { RP_NAME = 0, RP_TYPE = 4, RP_PROXY = 0x20, RP_TABLE = 0x28, RP_SIZE = 0x3c };
enum { RT_PROPS = 0, RT_COUNT = 4, RT_NAME = 0x0c, RT_SIZE = 0x14 };
enum { CC_NAME = 8, CC_TABLE = 0x0c, CC_NEXT = 0x10, CC_SIZE = 0x18 };

static const struct field { const char *table, *after, *name; int type, flags, bits; } added[] = {
	{ "DT_BaseEntity", "m_CollisionGroup", "m_flGravity", FLOAT, NOSCALE, 0 },
	{ "DT_CSGameRules", "m_bBlackMarket", "m_bWinterHolidayActive", INT, UNSIGNED, 1 },
	{ "DT_CollisionProperty", "m_triggerBloat", "m_bUniformTriggerBloat", INT, UNSIGNED, 1 },
	{ "DT_FogController", "m_fog.blend", "m_fog.radial", INT, UNSIGNED, 1 },
	{ "DT_Local", "m_bPoisoned", "m_bForceLocalPlayerDraw", INT, UNSIGNED, 1 },
	{ "DT_Local", "m_skybox3d.fog.blend", "m_skybox3d.fog.radial", INT, UNSIGNED, 1 },
	{ "DT_Local", "m_audio.entIndex", "m_szScriptOverlayMaterial", STRING, 0, 0 },
	{ "DT_LocalWeaponData", "m_nViewModelIndex", "m_nCustomViewmodelModelIndex", INT, 0, 13 },
	{ "DT_PointCamera", "m_flFogMaxDensity", "m_bFogRadial", INT, UNSIGNED, 1 },
	{ "DT_TeamplayRoundBasedRules", "m_flMapResetTime", "m_nRoundsPlayed", INT, UNSIGNED, 4 },
	{ "DT_TeamplayRoundBasedRules", "m_bCheatsEnabledDuringLevel", "m_flCountdownTime", FLOAT, NOSCALE, 0 },
	{ "DT_TeamplayRoundBasedRules", "m_flCountdownTime", "m_flStateTransitionTime", FLOAT, NOSCALE, 0 },
	{ "DT_VoteController", "m_iActiveIssueIndex", "m_nVoteIdx", INT, 0, 32 },
}, world_text[] = {
	{ .name = "m_szText", .type = STRING },
	{ .name = "m_colTextColor", .type = INT, .flags = UNSIGNED, .bits = 32 },
	{ .name = "m_flTextSize", .type = FLOAT, .flags = NOSCALE },
	{ .name = "m_flTextSpacingX", .type = FLOAT, .flags = NOSCALE },
	{ .name = "m_flTextSpacingY", .type = FLOAT, .flags = NOSCALE },
	{ .name = "m_nOrientation", .type = INT, .flags = UNSIGNED, .bits = 3 },
	{ .name = "m_nFont", .type = INT, .flags = UNSIGNED, .bits = 16 },
	{ .name = "m_bRainbow", .type = INT, .flags = UNSIGNED, .bits = 1 },
};
static const struct change { const char *table, *name; int off, on, bits; } changed[] = {
	{ "DT_BaseGrenade", "m_fFlags", 0, 0, 32 },
	{ "DT_BasePlayer", "m_fFlags", 0, 0, 32 },
	{ "DT_EffectData", "m_nAttachmentIndex", UNSIGNED, 0, 5 },
	{ "DT_EffectData", "m_nHitBox", 0, 0, 13 },
	{ "DT_ParticleSystem", "m_iEffectIndex", 0, 0, 13 },
	{ "DT_Local", "m_flFallVelocity", 0, NOSCALE, 0 },
	{ "DT_Local", "m_vecPunchAngleVel", 0, CHANGES_OFTEN, 0 },
	{ "DT_LocalPlayerExclusive", "m_vecBaseVelocity", 0, NOSCALE, 0 },
};
// one value for each player: a copy of the table of another such field
static const struct per_player { const char *name, *like; int flags, bits, send; } per_player[] = {
	{ "m_iAccountID", "m_iPing", UNSIGNED, 32, 0 },
	{ "m_bValid", "m_bConnected", UNSIGNED, 1, 1 },
	{ "m_iUserID", "m_iPing", 0, 32, 0 },
};

static g32 server_classes, client_classes;		// where the libraries keep the first one
static g32 send_nothing, send_entity_index, receive_int;

static g32 find_table(g32 table, const char *name, int depth)
{
	if (!table || depth > 16) return 0;
	if (!strcmp(TEXT(W(table, T_NAME)), name)) return table;
	for (uint32_t i = 0; i < W(table, T_COUNT); i++) {
		const g32 p = W(table, T_PROPS) + i * P_SIZE;
		const g32 found = W(p, P_TYPE) == TABLE ? find_table(W(p, P_TABLE), name, depth + 1) : 0;
		if (found) return found;
	}
	return 0;
}
static g32 table_named(const char *name)
{
	for (g32 c = W(server_classes, 0); c; c = W(c, C_NEXT)) {
		const g32 t = find_table(W(c, C_TABLE), name, 0);
		if (t) return t;
	}
	return 0;
}
static g32 prop_named(g32 table, const char *name)
{
	for (uint32_t i = 0; table && i < W(table, T_COUNT); i++) {
		const g32 p = W(table, T_PROPS) + i * P_SIZE;
		if (W(p, P_NAME) && !strcmp(TEXT(W(p, P_NAME)), name)) return p;
	}
	return 0;
}
// a copy of the prop at `like`, or an empty one, placed after `after`
static g32 insert(g32 table, g32 after, g32 like, const char *name)
{
	const uint32_t n = W(table, T_COUNT), before = (after - W(table, T_PROPS)) / P_SIZE + 1;
	const g32 old = W(table, T_PROPS), props = gcalloc(n + 1, P_SIZE), p = props + before * P_SIZE;
	memcpy(G2H(props), G2H(old), before * P_SIZE);
	memcpy(G2H(p), G2H(like), P_SIZE);
	memcpy(G2H(p + P_SIZE), G2H(old + before * P_SIZE), (n - before) * P_SIZE);
	W(p, P_NAME) = gstrdup(name);
	W(table, T_PROPS) = props;			// the old ones stay: other tables may point at them
	W(table, T_COUNT) = n + 1;
	return p;
}
static void describe(g32 p, int type, int flags, int bits)
{
	W(p, P_TYPE) = type, W(p, P_FLAGS) = flags, W(p, P_BITS) = bits;
	F(p, P_LOW) = F(p, P_HIGH) = 0, F(p, P_SCALE) = 0;
	W(p, P_PROXY) = send_nothing;
}

static const char *update_tables(void)
{
	// look for everything first: all of it changes or nothing
	const g32 plain = prop_named(table_named("DT_BaseEntity"), "m_CollisionGroup"), local = table_named("DT_Local"),
		  sound = prop_named(local, "m_audio.ent"), players = table_named("DT_PlayerResource"),
		  ready = table_named("m_bPlayerReady"), door = prop_named(table_named("DT_BaseDoor"), "baseclass");
	if (!plain || !sound || !players || !ready || !door) return "a table";
	for (unsigned i = 0; i < sizeof changed / sizeof *changed; i++)
		if (!prop_named(table_named(changed[i].table), changed[i].name)) return changed[i].name;
	for (unsigned i = 0; i < sizeof per_player / sizeof *per_player; i++)
		if (!prop_named(players, per_player[i].like)) return per_player[i].like;
	for (unsigned i = 0; i < sizeof added / sizeof *added; i++) {
		if (!strcmp(added[i].after, "m_audio.entIndex") || !strcmp(added[i].after, "m_flCountdownTime")) continue;
		if (!prop_named(table_named(added[i].table), added[i].after)) return added[i].after;
	}
	g32 previous = W(server_classes, 0);
	while (previous && strcmp(TEXT(W(previous, C_NAME)), "CPointCommentaryNode")) previous = W(previous, C_NEXT);
	if (!previous) return "CPointCommentaryNode";

	uint8_t empty[P_SIZE];
	memcpy(empty, G2H(plain), P_SIZE);		// has the engine's defaults
	const g32 blank = gmalloc(P_SIZE);
	memcpy(G2H(blank), empty, P_SIZE);

	W(sound, P_NAME) = gstrdup("m_audio.entIndex");	// was a handle
	W(sound, P_FLAGS) = 0, W(sound, P_BITS) = 32, W(sound, P_PROXY) = send_entity_index;

	for (unsigned i = 0; i < sizeof changed / sizeof *changed; i++) {
		const struct change *c = &changed[i];
		const g32 p = prop_named(table_named(c->table), c->name);
		W(p, P_FLAGS) = (W(p, P_FLAGS) & ~c->off) | c->on;
		W(p, P_BITS) = c->bits;
		if (c->on == NOSCALE) {
			const int vector = W(p, P_TYPE) == VECTOR;
			F(p, P_LOW) = 0, W(p, P_HIGH) = vector ? 0xc7ec9090 : 0;	// what SendPropVector leaves there
		}
	}
	for (unsigned i = 0; i < sizeof added / sizeof *added; i++) {
		const struct field *f = &added[i];
		const g32 table = table_named(f->table);
		describe(insert(table, prop_named(table, f->after), blank, f->name), f->type, f->flags, f->bits);
	}
	for (unsigned i = 0; i < sizeof per_player / sizeof *per_player; i++) {
		const struct per_player *f = &per_player[i];
		const g32 like = prop_named(players, f->like), from = W(like, P_TABLE);
		const g32 p = insert(players, W(players, T_PROPS) + (W(players, T_COUNT) - 1) * P_SIZE, like, f->name);
		const g32 table = gcalloc(1, T_SIZE), props = gmalloc(W(from, T_COUNT) * P_SIZE);
		memcpy(G2H(props), G2H(W(from, T_PROPS)), W(from, T_COUNT) * P_SIZE);
		W(table, T_PROPS) = props, W(table, T_COUNT) = W(from, T_COUNT), W(table, T_NAME) = W(p, P_NAME);
		for (uint32_t k = 0; !f->send && k < W(from, T_COUNT); k++) describe(props + k * P_SIZE, INT, f->flags, f->bits);
		W(p, P_TABLE) = table;
	}
	const g32 last = W(ready, T_PROPS) + (W(ready, T_COUNT) - 1) * P_SIZE;	// one more player
	describe(insert(ready, last, last, "065"), INT, UNSIGNED, 1);

	const unsigned n = sizeof world_text / sizeof *world_text;
	const g32 class = gcalloc(1, C_SIZE), table = gcalloc(1, T_SIZE), props = gcalloc(n + 1, P_SIZE);
	memcpy(G2H(props), G2H(door), P_SIZE);		// "baseclass", also DT_BaseEntity
	for (unsigned i = 0; i < n; i++) {
		const g32 p = props + (i + 1) * P_SIZE;
		memcpy(G2H(p), empty, P_SIZE);
		W(p, P_NAME) = gstrdup(world_text[i].name);
		describe(p, world_text[i].type, world_text[i].flags, world_text[i].bits);
	}
	W(table, T_PROPS) = props, W(table, T_COUNT) = n + 1, W(table, T_NAME) = gstrdup("DT_PointWorldText");
	W(class, C_NAME) = gstrdup("CPointWorldText"), W(class, C_TABLE) = table;
	W(class, C_NEXT) = W(previous, C_NEXT);
	W(previous, C_NEXT) = class;
	return NULL;
}

static void t_GetAllServerClasses(uint32_t *args, struct hres *r)
{
	(void)args;
	static int done;
	if (!done++) {
		const char *missing = update_tables();
		if (missing) fprintf(stderr, "[mac32] network tables stay as in 2017, today's servers will refuse them: %s not found\n", missing);
	}
	r->rax = W(server_classes, 0);
}

static g32 receive_table(g32 table, const char *name, int depth)
{
	if (!table || depth > 16) return 0;
	if (!strcmp(TEXT(W(table, RT_NAME)), name)) return table;
	for (uint32_t i = 0; i < W(table, RT_COUNT); i++) {
		const g32 p = W(table, RT_PROPS) + i * RP_SIZE;
		const g32 found = W(p, RP_TYPE) == TABLE ? receive_table(W(p, RP_TABLE), name, depth + 1) : 0;
		if (found) return found;
	}
	return 0;
}

static void update_client(void)
{
	g32 local = 0, entity = 0, door = 0;
	for (g32 c = W(client_classes, 0); c; c = W(c, CC_NEXT)) {
		if (!local) local = receive_table(W(c, CC_TABLE), "DT_Local", 0);
		if (!strcmp(TEXT(W(c, CC_NAME)), "CBaseEntity")) entity = c;
		if (!strcmp(TEXT(W(c, CC_NAME)), "CBaseDoor")) door = W(W(c, CC_TABLE), RT_PROPS);
	}
	if (!local || !entity || !door || strcmp(TEXT(W(door, RP_NAME)), "baseclass")) {
		fprintf(stderr, "[mac32] a client class was not found, today's servers will not work\n");
		return;
	}
	// a sound area's entity comes as a number now, and may be one the client does not have
	for (uint32_t i = 0; i < W(local, RT_COUNT); i++) {
		const g32 p = W(local, RT_PROPS) + i * RP_SIZE;
		if (strcmp(TEXT(W(p, RP_NAME)), "m_audio.ent")) continue;
		W(p, RP_NAME) = gstrdup("m_audio.entIndex");
		W(p, RP_PROXY) = receive_int;
	}
	// text in the world, on some new maps: there, but not drawn
	const g32 class = gcalloc(1, CC_SIZE), table = gcalloc(1, RT_SIZE), base = gmalloc(RP_SIZE);
	memcpy(G2H(class), G2H(entity), CC_SIZE);
	memcpy(G2H(base), G2H(door), RP_SIZE);
	W(table, RT_PROPS) = base, W(table, RT_COUNT) = 1, W(table, RT_NAME) = gstrdup("DT_PointWorldText");
	W(class, CC_NAME) = gstrdup("CPointWorldText"), W(class, CC_TABLE) = table;
	W(entity, CC_NEXT) = class;
}

static void t_GetAllClasses(uint32_t *args, struct hres *r)
{
	(void)args;
	static int done;
	if (!done++) update_client();
	r->rax = W(client_classes, 0);
}

static struct hfn h_server = R("CServerGameDLL::GetAllServerClasses (mac32 patch)", t_GetAllServerClasses),
		  h_client = R("CHLClient::GetAllClasses (mac32 patch)", t_GetAllClasses);

static int apply_server(struct image *img)
{
	server_classes = macho_local_sym(img, "_g_pServerClassHead");
	send_nothing = fastlibc_code_for("_send_nothing", NULL);
	send_entity_index = fastlibc_code_for("_send_entity_index", NULL);
	return server_classes && send_nothing && send_entity_index && patch_jump(img, "__ZN14CServerGameDLL19GetAllServerClassesEv", &h_server);
}

static int apply_client(struct image *img)
{
	client_classes = macho_local_sym(img, "_g_pClientClassHead");
	receive_int = macho_local_sym(img, "__Z22RecvProxy_Int32ToInt32PK14CRecvProxyDataPvS2_");
	const g32 update = macho_local_sym(img, "__ZN18C_SoundscapeSystem17UpdateAudioParamsER13audioparams_t");
	if (!client_classes || !receive_int || !update) return 0;
	uint8_t *p = G2H(update);
	static const uint8_t old_same[] = { 0x8b, 0xb3, 0x9c, 0, 0, 0, 0x83, 0xfe, 0xff, 0xba, 0 };
	static const uint8_t old_valid[] = { 0x83, 0xf8, 0xff, 0x0f, 0x84, 0xb1, 0, 0, 0, 0x8b, 0x4d };
	static const uint8_t old_bad[] = { 0x39, 0x45, 0xe8, 0x75, 0x26 };
	if (memcmp(p + 0x2e, old_same, sizeof old_same) || memcmp(p + 0x1d0, old_valid, sizeof old_valid) || memcmp(p + 0x25f, old_bad, sizeof old_bad)) return 0;
	// compare the numbers: mov 0x9c(%ebx),%edx; mov 0x6c(%edi),%esi; jmp to the comparison
	static const uint8_t same[] = { 0x8b, 0x93, 0x9c, 0, 0, 0, 0x8b, 0x77, 0x6c, 0xeb, 0x82 - 0x39 };
	// any above 0 will do: test %eax,%eax; jle end; jmp to the choice of the sounds
	static const uint8_t valid[] = { 0x85, 0xc0, 0x0f, 0x8e, 0xb2, 0, 0, 0, 0xeb, 0x208 - 0x1da };
	static const uint8_t bad[] = { 0xeb, 0x28a - 0x261 };
	memcpy(p + 0x2e, same, sizeof same);
	memcpy(p + 0x1d0, valid, sizeof valid);
	memcpy(p + 0x25f, bad, sizeof bad);
	return patch_jump(img, "__ZN9CHLClient13GetAllClassesEv", &h_client);
}

// The engine passes over unknown fields in demos only: always, now.
static int apply_engine(struct image *img)
{
	const g32 fn = macho_local_sym(img, "__ZN12CClientState16ProcessClassInfoEP13SVC_ClassInfo");
	if (!fn) return 0;
	uint8_t *p = G2H(fn + 0x93);
	if (p[0] != 0x88 || p[1] != 0xc3 || p[2] != 0xeb || p[4] != 0x31 || p[5] != 0xdb) return 0;
	p[0] = 0xb3, p[1] = 1;				// mov $1,%bl
	return 1;
}

const struct guest_patch patch_css2017_server = {
	.library = "server.dylib",
	.sha256 = "d05b78bf1f008c089be6dbf831c32c2070fb1915ffd95f69a62553a750573d51",
	.game = "Counter-Strike: Source, 2017",
	.what = "network tables of today's servers",
	.apply = apply_server,
};
const struct guest_patch patch_css2017_client = {
	.library = "client.dylib",
	.sha256 = "5576b87a955d57294e4a76f0cb7c395af61a01e20f736d72bf596d3b38b436ff",
	.game = "Counter-Strike: Source, 2017",
	.what = "sound areas as today's servers send them",
	.apply = apply_client,
};
const struct guest_patch patch_css2017_engine = {
	.library = "engine.dylib",
	.sha256 = "e141ccff27ac884b6335daecac64f6a1bedd6a71452d60b8100598519d51391b",
	.game = "Counter-Strike: Source, 2017",
	.what = "passes over network fields it does not know",
	.apply = apply_engine,
};
