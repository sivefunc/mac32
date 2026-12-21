// The client runs the player's movement again in every frame for every command
// the server has not confirmed: about ten at 60 ms. From one frame to the next
// nearly all of them start from the same state and end in the same one, so the
// result of a command is kept and used again while everything it read is the
// same to the bit. What it reads: the playermove_t, the server's movement
// settings, the list of things to bump into, and two small tables of its own.
// Other players move in that list all the time; one that has moved does not
// matter if, before and after, it was nowhere near what the command looked at.
// Commands that did anything besides moving (a sound, a random number, being
// stuck) are always run.
// MAC32_NO_EXACT=1 turns this off. MAC32_CHECK_MOVES=1 runs the commands
// anyway and compares all of the client's memory with what was kept.
#include "../src/patches.h"
#include "../src/thunks.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

// playermove_t
enum {
	TIME = 0x0c, AXES = 0x14, AXES_END = 0x38, SPECTATOR = 0xd8, ONGROUND = 0xe0, SPECTATING = 0x1fc,
	THINGS = 0x24c, THING = 0xe0, HEAD = THINGS + 4,		// all before the list of things, and their number
	LADDERS = 0x20f50, CMD = 0x45458, TOUCHES = 0x4548c, TOUCH = 0x44, CMD_SIZE = TOUCHES + 4 - CMD,
	INFO = 0x4f3f0, SETTINGS_AT = 0x4f4f0, FUNCTIONS = 0x4f554, FUNCTIONS_END = 0x4f5cc, RUNFUNCS = 0x4f5b0, PLAY_SOUND = 0x4f5b4,
	PMOVE_SIZE = 0x4f5cc, INFO_SIZE = PMOVE_SIZE - INFO, SETTINGS = 0x84,
};
// physent_t
enum { ORIGIN = 0x24, MODEL = 0x30, STUDIO = 0x34, MINS = 0x38, MAXS = 0x44, SOLID = 0x60, SOLID_SLIDEBOX = 3 };
// client.dylib: its step counter with the table of stuck players behind it, and whether the player is on a ladder
enum { OWN = 0x135054, OWN_SIZE = 4 + 32 * 8, ON_LADDER = 0x1661ac, DATA_START = 0x107b70, DATA_END = 0x16761c };
enum { FUNCTION_COUNT = (FUNCTIONS_END - FUNCTIONS) / 4, MOVES = 256, MOST_THINGS = 100, MOST_TOUCHES = 16 };

struct box { g32 pmove; float low[3], high[3]; int32_t unsafe; };
struct move {
	int kept, ladder;
	uint8_t head[2][HEAD], cmd[2][CMD_SIZE], own[2][OWN_SIZE];	// before and after
	uint8_t info[INFO_SIZE], settings[SETTINGS], touches[MOST_TOUCHES * TOUCH];
	struct box box;
	uint8_t things[MOST_THINGS * THING];	// then the ladders
};
static struct move *moves, *running;
static g32 base, spies[FUNCTION_COUNT];
static struct box *box;
static uint32_t *originals;
static int checking, stats;
static struct { unsigned runs, same, unsafe, unlike[6], wrong; } count;

static uint32_t word(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

static int same_info(const uint8_t *a, const uint8_t *b)
{
	enum { UP_TO = RUNFUNCS - INFO, FROM = UP_TO + 4 };
	return !memcmp(a, b, UP_TO) && !memcmp(a + FROM, b + FROM, INFO_SIZE - FROM);
}
static int far_away(const uint8_t *thing, const struct box *b, const uint8_t *pmove)
{
	if (word(thing + MODEL) || word(thing + SOLID) != SOLID_SLIDEBOX) return 0;
	g32 studio = word(thing + STUDIO);
	if (!studio || ((const uint8_t *)G2H(studio))[0x51] & 2) return 0;	// tests limbs
	float at[3], mins[3], maxs[3], sizes[2][4][3];
	memcpy(at, thing + ORIGIN, 12), memcpy(mins, thing + MINS, 12), memcpy(maxs, thing + MAXS, 12);
	memcpy(sizes, pmove + SETTINGS_AT + 4, sizeof sizes);
	for (int k = 0; k < 3; k++) {
		float low = at[k] + mins[k] - 2, high = at[k] + maxs[k] + 2, before = 0, behind = 0;
		for (int h = 0; h < 4; h++) before = fmaxf(before, sizes[1][h][k]), behind = fminf(behind, sizes[0][h][k]);
		if (low - before > b->high[k] || high - behind < b->low[k]) return 1;
	}
	return 0;
}
static int same_things(const struct move *m, const uint8_t *pmove)
{
	uint32_t things = word(pmove + THINGS), ladders = word(pmove + LADDERS), ground = word(pmove + ONGROUND);
	if (word(m->things + things * THING) != ladders || memcmp(m->things + things * THING + 4, pmove + LADDERS + 4, ladders * THING)) return 0;
	if (!memcmp(m->things, pmove + HEAD, things * THING)) return 1;
	for (uint32_t i = 0; i < things; i++) {
		const uint8_t *old = m->things + i * THING, *new = pmove + HEAD + i * THING;
		if (memcmp(old, new, THING) && (i == ground || !far_away(old, &m->box, pmove) || !far_away(new, &m->box, pmove))) return 0;
	}
	return 1;
}
static void axes_and_time(uint8_t *to, const uint8_t *from)	// written before they are read, or never read
{
	memcpy(to + TIME, from + TIME, 4);
	memcpy(to + AXES, from + AXES, AXES_END - AXES);
}

static struct move *place(const uint8_t *head, const uint8_t *cmd)
{
	uint64_t sum = 0, v;
	for (size_t i = 0; i + 8 <= HEAD; i += 8) memcpy(&v, head + i, 8), sum = (sum ^ v) * 0x9e3779b97f4a7c15u, sum ^= sum >> 29;
	for (size_t i = 0; i + 8 <= CMD_SIZE - 4; i += 8) memcpy(&v, cmd + i, 8), sum = (sum ^ v) * 0x9e3779b97f4a7c15u, sum ^= sum >> 29;
	return &moves[(sum >> 32) % MOVES];
}

// checking: the whole playermove_t and all of client.dylib's data as they should be after the command
static uint8_t *expected_move, *expected_data;
static const struct move *expected;
static void apply(const struct move *m, uint8_t *pmove, uint8_t *data)
{
	uint8_t time[4];
	memcpy(time, pmove + TIME, 4);
	memcpy(pmove, m->head[1], HEAD);
	memcpy(pmove + TIME, time, 4);
	memcpy(pmove + CMD, m->cmd[1], CMD_SIZE);
	memcpy(pmove + TOUCHES + 4, m->touches, word(m->cmd[1] + TOUCHES - CMD) * TOUCH);
	memcpy(data + OWN - DATA_START, m->own[1], OWN_SIZE);
	memcpy(data + ON_LADDER - DATA_START, &m->ladder, 4);
}

// int before(playermove_t *): 1 if the command is done
static void before(uint32_t *a, struct hres *r)
{
	uint8_t *pmove = G2H(a[0]), *data = G2H(base + DATA_START), head[HEAD];
	r->rax = 0, running = NULL, expected = NULL;
	count.runs++;
	uint32_t things = word(pmove + THINGS), ladders = word(pmove + LADDERS);
	if (things > MOST_THINGS || ladders > MOST_THINGS || (things + ladders) * THING + 4 > sizeof moves->things
	    || word(pmove + SPECTATOR) || word(pmove + SPECTATING)) return;
	memcpy(head, pmove, HEAD);
	memset(head + TIME, 0, 4), memset(head + AXES, 0, AXES_END - AXES);
	struct move *m = place(head, pmove + CMD);
	const uint8_t *settings = G2H(word(pmove + SETTINGS_AT));
	if (m->kept) {
		int unlike = memcmp(m->head[0], head, HEAD) ? 0 : memcmp(m->cmd[0], pmove + CMD, CMD_SIZE - 4) ? 1 : memcmp(m->own[0], data + OWN - DATA_START, OWN_SIZE) ? 2
			   : !same_info(m->info, pmove + INFO) ? 3 : memcmp(m->settings, settings, SETTINGS) ? 4 : !same_things(m, pmove) ? 5 : -1;
		if (unlike < 0 && !word(pmove + RUNFUNCS)) {
			count.same++;
			if (!checking) { apply(m, pmove, data); r->rax = 1; return; }
			memcpy(expected_move, pmove, PMOVE_SIZE), memcpy(expected_data, data, DATA_END - DATA_START);
			apply(m, expected_move, expected_data);
			expected = m;
			return;
		}
		if (unlike >= 0) count.unlike[unlike]++;
	}
	m->kept = 0, running = m;
	memcpy(m->head[0], head, HEAD);
	memcpy(m->cmd[0], pmove + CMD, CMD_SIZE);
	memcpy(m->own[0], data + OWN - DATA_START, OWN_SIZE);
	memcpy(m->info, pmove + INFO, INFO_SIZE);
	memcpy(m->settings, settings, SETTINGS);
	memcpy(m->things, pmove + HEAD, things * THING);
	memcpy(m->things + things * THING, pmove + LADDERS, 4 + ladders * THING);
	for (int k = 0; k < 3; k++) box->low[k] = INFINITY, box->high[k] = -INFINITY;
	box->unsafe = 0;
	memcpy(originals, pmove + FUNCTIONS, FUNCTIONS_END - FUNCTIONS);
	for (int i = 0; i < FUNCTION_COUNT; i++)
		if (spies[i] && (FUNCTIONS + 4 * i != PLAY_SOUND || word(pmove + RUNFUNCS))) memcpy(pmove + FUNCTIONS + 4 * i, &spies[i], 4);
}

static void compare(const char *what, const uint8_t *want, const uint8_t *got, uint32_t size)
{
	for (uint32_t i = 0; i < size; i += 4)
		if (word(want + i) != word(got + i)) fprintf(stderr, "[mac32] moves: %s+%#x is %#x, kept %#x\n", what, i, word(got + i), word(want + i));
}
static void after(uint32_t *a, struct hres *r)
{
	uint8_t *pmove = G2H(a[0]), *data = G2H(base + DATA_START);
	r->rax = 0;
	if (expected) {
		axes_and_time(expected_move, pmove);
		if (memcmp(expected_move, pmove, PMOVE_SIZE) || memcmp(expected_data, data, DATA_END - DATA_START)) {
			if (count.wrong++ < 20) compare("playermove", expected_move, pmove, PMOVE_SIZE), compare("client data", expected_data, data, DATA_END - DATA_START);
		}
	}
	struct move *m = running;
	if (m) {
		memcpy(pmove + FUNCTIONS, originals, FUNCTIONS_END - FUNCTIONS);
		uint32_t touches = word(pmove + TOUCHES);
		if (box->unsafe || touches > MOST_TOUCHES) count.unsafe++;
		else {
			memcpy(m->head[1], pmove, HEAD);
			memcpy(m->cmd[1], pmove + CMD, CMD_SIZE);
			memcpy(m->own[1], data + OWN - DATA_START, OWN_SIZE);
			memcpy(m->touches, pmove + TOUCHES + 4, touches * TOUCH);
			memcpy(&m->ladder, data + ON_LADDER - DATA_START, 4);
			m->box = *box, m->kept = 1;
		}
	}
	if ((checking || stats) && count.runs % 20000 == 0)
		fprintf(stderr, "[mac32] moves: %u commands, %u kept before (%u of them wrong), %u did more than move; changed: state %u, command %u, own %u, info %u, settings %u, things %u\n",
			count.runs, count.same, count.wrong, count.unsafe, count.unlike[0], count.unlike[1], count.unlike[2], count.unlike[3], count.unlike[4], count.unlike[5]);
}

// a new map: models may have been replaced in place
static void forget(uint32_t *a, struct hres *r)
{
	(void)a;
	for (int i = 0; i < MOVES; i++) moves[i].kept = 0;
	r->rax = 0;
}

static uint8_t *branch(uint8_t *p, uint8_t op, g32 to)
{
	uint32_t rel = to - (H2G(p) + 5);
	p[0] = op, memcpy(p + 1, &rel, 4);
	return p + 5;
}
static uint8_t *bytes(uint8_t *p, const void *from, size_t n) { memcpy(p, from, n); return p + n; }

static int install(struct image *img)
{
	if (getenv("MAC32_NO_EXACT")) return PATCH_OFF;
	g32 player_move = macho_local_sym(img, "_HUD_PlayerMove"), move = macho_local_sym(img, "_PM_Move"), start = macho_local_sym(img, "_HUD_VidInit");
	g32 grow = fastlibc_code_for("_moves_box", NULL);
	if (!player_move || !move || !start || !grow) return 0;
	static const uint8_t start_begins[] = { 0x55, 0x89, 0xe5, 0x83, 0xec, 0x08, 0xe8, 0, 0, 0, 0, 0x58 };
	const uint8_t *at = G2H(player_move);
	if (at[0] != 0xe9 || player_move + 5 + word(at + 1) != move || memcmp(G2H(start), start_begins, sizeof start_begins)) return 0;
	enum { MOVE_AT = 0x8fa20, SET_PMOVE = 0x0e, SET_LADDER = 0x8ef3b };	// movl %eax, pmove; movl $0, on ladder
	base = move - MOVE_AT;
	const uint8_t *ladder = G2H(base + SET_LADDER);
	if (word(G2H(move + SET_PMOVE + 2)) != 0xd677e || memcmp(ladder, (uint8_t[]){ 0xc7, 0x80, 0x6e, 0x73, 0x0d, 0, 0, 0, 0, 0 }, 10)) return 0;

	static struct hfn native_before = R("mac32_client_move_before", before), native_after = R("mac32_client_move_after", after), native_forget = R("mac32_client_moves_forget", forget);
	moves = mmap(NULL, MOVES * sizeof *moves, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
	if (moves == MAP_FAILED) return 0;
	stats = getenv("MAC32_FRAMESTATS") != NULL;
	if ((checking = getenv("MAC32_CHECK_MOVES") != NULL)) expected_move = malloc(PMOVE_SIZE), expected_data = malloc(DATA_END - DATA_START);
	g32 state = low_pages(4096, PROT_READ | PROT_WRITE), code = low_pages(4096, PROT_READ | PROT_WRITE | PROT_EXEC);
	box = G2H(state), box->pmove = base + 0x1661a8;
	originals = G2H(state + 256);

	uint8_t *p = G2H(code);
	g32 stub = H2G(p);				// HUD_PlayerMove(pmove, server)
	p = bytes(p, (uint8_t[]){ 0xff, 0x74, 0x24, 0x04 }, 4);			// pushl 4(%esp)
	p = branch(p, 0xe8, hfn_stub(&native_before));
	p = bytes(p, (uint8_t[]){ 0x83, 0xc4, 0x04, 0x85, 0xc0, 0x74, 0x01, 0xc3 }, 8);	// addl $4, %esp; testl; jz +1; ret
	p = bytes(p, (uint8_t[]){ 0xff, 0x74, 0x24, 0x08, 0xff, 0x74, 0x24, 0x08 }, 8);	// both arguments
	p = branch(p, 0xe8, move);
	p = branch(p, 0xe8, hfn_stub(&native_after));		// the first argument is still there
	p = bytes(p, (uint8_t[]){ 0x83, 0xc4, 0x08, 0xc3 }, 4);
	g32 fresh = H2G(p);				// HUD_VidInit
	p = branch(p, 0xe8, hfn_stub(&native_forget));
	p = bytes(p, start_begins, 6);
	p = branch(p, 0xe9, start + 6);
	// The engine's functions a command may call while it is recorded
	enum { TEST_POSITION = 0x4f55c, PLAYER_TRACE = 0x4f580, UNSAFE = 28 };
	static const uint32_t harmless[] = { 0x4f554, 0x4f574, 0x4f578, 0x4f57c, 0x4f590, 0x4f594, 0x4f598, 0x4f59c, 0x4f5b0, 0x4f5b8 };	// Info_ForKey, point contents, model type, bounds and hull, one model's trace, (runfuncs), texture
	for (int i = 0; i < FUNCTION_COUNT; i++) {
		uint32_t field = FUNCTIONS + 4 * (uint32_t)i;
		int skip = 0;
		for (size_t k = 0; k < sizeof harmless / 4; k++) skip |= harmless[k] == field;
		if (skip) continue;
		spies[i] = H2G(p);
		if (field == TEST_POSITION) p = bytes(p, (uint8_t[]){ 0xff, 0x74, 0x24, 0x04, 0xff, 0x74, 0x24, 0x08 }, 8);		// position twice
		else if (field == PLAYER_TRACE) p = bytes(p, (uint8_t[]){ 0xff, 0x74, 0x24, 0x0c, 0xff, 0x74, 0x24, 0x0c }, 8);	// end, start
		if (field == TEST_POSITION || field == PLAYER_TRACE) {
			*p++ = 0x68, p = bytes(p, &state, 4);
			p = branch(p, 0xe8, grow);
			p = bytes(p, (uint8_t[]){ 0x83, 0xc4, 0x0c }, 3);
		} else {
			p = bytes(p, (uint8_t[]){ 0xc7, 0x05 }, 2);
			p = bytes(p, (uint32_t[]){ state + UNSAFE, 1 }, 8);
		}
		p = bytes(p, (uint8_t[]){ 0xff, 0x25 }, 2);
		p = bytes(p, (uint32_t[]){ state + 256 + 4 * (uint32_t)i }, 4);
	}
	branch(G2H(player_move), 0xe9, stub);
	uint8_t *begin = branch(G2H(start), 0xe9, fresh);
	*begin = 0x90;
	return 1;
}

const struct guest_patch patch_goldsrc_moves = {
	.library = "client.dylib",
	.sha256 = "f52ffe4e1058f08f3cc21e73a16ed3b9f3afb1fada4df05c260adb6e4242836b",
	.game = "Counter-Strike 1.6",
	.what = "unchanged movement commands are not run again",
	.apply = install,
};
