// The --speed mode of test-x87-exact.c, which includes this file.
//
// A guest loop puts the inputs back and calls the function, so that no mode
// switch is timed; the same loop around an empty function is subtracted. The
// player's movement state is a made-up playermove_t whose traces come from a list.
enum { SPACE = 0x5a000000, SPACE_SIZE = 0x200000, STATE = SPACE, SETTINGS = SPACE + 0x60000, TRACES = SPACE + 0x61000,
       VEC = SPACE + 0x62000, LISTS = SPACE + 0x63000, SAVED = SPACE + 0x70000, FROM = SPACE + 0x100000, TO = SPACE + 0x101000, COMMAND = SPACE + 0x102000,
       GUNS = SPACE + 0x103000, GUN = 0x200, EDICT = SPACE + 0x110000, HOST_TIME = SPACE + 0x64000 };
enum { ORIGIN = STATE + 0x38, SPEED = STATE + 0x5c, USERCMD = STATE + 0x45458, INPUTS = 64, TOUCHED = STATE + 0x4548c };

extern const uint8_t s_drive[], s_trace[], s_trace_state[], s_trace_list[], s_minus[], s_nothing[], s_guns_in[], s_guns_pic[], s_guns_table[], s_guns_go[], s_guns_middle[], s_guns_pic2[], s_guns_pointer[],
                     s_guns_go2[], s_empty[], s_end[];
__asm__(
	".text\n.code32\n"
	// drive(saved, inputs, rounds, addresses, function, arguments, returns a float)
	"_s_drive: push %ebp; mov %esp, %ebp; push %ebx; push %esi; push %edi\n"
	"1: mov 8(%ebp), %esi; mov 12(%ebp), %ebx\n"
	"2: mov 20(%ebp), %edx\n"
	"3: mov (%edx), %ecx; test %ecx, %ecx; jz 4f\n"
	"mov (%esi), %eax; mov %eax, (%ecx); add $4, %edx; add $4, %esi; jmp 3b\n"
	"4: mov 28(%ebp), %eax; pushl 16(%eax); pushl 12(%eax); pushl 8(%eax); pushl 4(%eax); pushl (%eax)\n"
	"call *24(%ebp)\n"
	"add $20, %esp; cmpl $0, 32(%ebp); je 5f; fstp %st(0)\n"
	"5: dec %ebx; jnz 2b; decl 16(%ebp); jnz 1b\n"
	"pop %edi; pop %esi; pop %ebx; pop %ebp; ret\n"
	// pmtrace_t PM_PlayerTrace(start, end, ...): the next of 8 results in a list; one that hits nothing ends at end
	".p2align 4\n"
	"_s_trace: push %esi; push %edi\n"
	".byte 0xa1\n_s_trace_state: .long 0\n"		// mov state, %eax: the number of the last trace
	"inc %eax; and $7, %eax\n"
	".byte 0xa3\n .long 0\n"			// mov %eax, state
	"imul $0x44, %eax, %esi\n"
	".byte 0x81, 0xc6\n_s_trace_list: .long 0\n"	// add list, %esi
	"mov 12(%esp), %edi; mov $17, %ecx; rep movsl\n"
	"mov 12(%esp), %edi; cmpl $0x3f800000, 0x10(%edi); jne 6f\n"
	"mov 20(%esp), %esi; mov (%esi), %eax; mov %eax, 0x14(%edi); mov 4(%esi), %eax; mov %eax, 0x18(%edi); mov 8(%esi), %eax; mov %eax, 0x1c(%edi)\n"
	"6: mov %edi, %eax; pop %edi; pop %esi; ret $4\n"
	".p2align 4\n"
	"_s_minus: mov $-1, %eax; ret\n"
	"_s_nothing: xor %eax, %eax; ret\n"
	// into the first weapon loop as the function would, from it to the second one, which runs on to the function's end
	".p2align 4\n"
	"_s_guns_in: push %ebp; mov %esp, %ebp; push %ebx; push %edi; push %esi; sub $0xcc, %esp\n"
	".byte 0xbe\n_s_guns_pic: .long 0\n .byte 0xb9\n_s_guns_table: .long 0\n"	// mov pic, %esi; mov table, %ecx
	"mov 8(%ebp), %edi; mov 12(%ebp), %ebx; mov %esi, -0xb8(%ebp)\n"
	".byte 0xff, 0x25\n_s_guns_go: .long 0\n"					// jmp *go
	"_s_guns_middle: .byte 0xbe\n_s_guns_pic2: .long 0\n"
	".byte 0xc7, 0x85, 0x44, 0xff, 0xff, 0xff\n_s_guns_pointer: .long 0\n"		// movl pointer, -0xbc(%ebp)
	".byte 0xff, 0x25\n_s_guns_go2: .long 0\n"
	".p2align 4\n"
	"_s_empty: ret\n"
	"_s_end:\n.code64\n");

static g32 speed_code, lists_free, guns_table;
static uint32_t *addresses;
static unsigned naddresses;
static g32 in_code(const uint8_t *p) { return speed_code + (g32)(p - s_drive); }
static void put_code(const uint8_t *label, uint32_t v) { memcpy(G2H(in_code(label)), &v, 4); }
static void words(g32 at, unsigned n) { while (n--) addresses[naddresses++] = at, at += 4; }

// ---- inputs ----

static int walls;		// do the traces hit something?
static void player(void)
{
	static const float air[] = { 800, 100, 320, 900, 5, 10, 10, 4, 2, 1, 1, 1, 18, 2000 };	// as a server sets them
	memcpy(G2H(SETTINGS), air, sizeof air);
	*F(SETTINGS + 0x48) = 1;
	F(STATE)[3] = uniform(1000, 9000);
	F(STATE)[4] = (float)(1 + below(16)) / 1000;			// frametime
	for (int i = 0; i < 3; i++) F(ORIGIN)[i] = uniform(-2000, 2000), F(SPEED)[i] = uniform(-250, 250), F(STATE + 0x44)[i] = i < 2 ? angle() / (i ? 1 : 3) : 0;
	F(STATE + 0x5c)[2] = 0;
	memset(G2H(STATE + 0x74), 0, 12);				// basevelocity
	F(STATE + 0x80)[0] = F(STATE + 0x80)[1] = 0, F(STATE + 0x80)[2] = 17;
	memset(G2H(STATE + 0x8c), 0, 0x50);
	for (int i = 0; i < 3; i++) F(STATE + 0xa0)[i] = below(3) ? 0 : uniform(-2, 2);	// punchangle
	*F(STATE + 0xc0) = 1, *F(STATE + 0xc4) = 1;			// gravity, friction
	U(STATE)[0xdc / 4] = 3, U(STATE)[0xe0 / 4] = 0;			// walking, on the ground
	U(STATE)[0xe4 / 4] = U(STATE)[0xe8 / 4] = U(STATE)[0xec / 4] = 0;
	*F(STATE + 0x1f4) = 320, *F(STATE + 0x1f8) = below(2) ? 250 : 215;
	memset(G2H(STATE + 0x1fc), 0, 0x50);
	U(STATE)[0x24c / 4] = 1;
	g32 c = USERCMD;
	memset(G2H(c), 0, 0x34);
	B(c)[2] = (uint8_t)(1 + below(16));
	for (int i = 0; i < 3; i++) F(c + 4)[i] = F(STATE + 0x44)[i];
	F(c)[4] = (float)((int)below(3) - 1) * 400, F(c)[5] = (float)((int)below(3) - 1) * 400;
	if (!F(c)[4] && !F(c)[5]) F(c)[4] = 400;
	*U(TOUCHED) = 0;
	for (int k = 0; k < 3; k++) direction(STATE + 0x14 + 12 * (uint32_t)k);
	*U(SPACE + 0x64100) = below(8);					// where in the list of traces to start
}
static void traces(int hit)
{
	memset(G2H(TRACES), 0, 8 * 0x44);
	for (uint32_t i = 0; i < 8; i++) {
		g32 t = TRACES + 0x44 * i;
		F(t)[4] = 1;
		if (!hit || i % 2) continue;
		F(t)[4] = uniform(0.1f, 0.9f);
		for (int k = 0; k < 3; k++) F(t + 0x14)[k] = uniform(-2000, 2000);
		plane(t + 0x20, 1000);
		U(t + 0x30)[0] = 0;
	}
}
static void moving(void) { words(STATE + 0xc, 57), words(STATE + 0x1f4, 22), words(USERCMD, 14), words(SPACE + 0x64100, 1); }
static void i_walk(void) { player(); }
static void i_fly(void) { player(), F(SPEED)[2] = uniform(-300, 270), U(STATE)[0xe0 / 4] = ~0u; }
static void i_vector(void) { for (int i = 0; i < 3; i++) F(VEC)[i] = uniform(-300, 300), F(VEC)[4 + i] = uniform(-300, 300); }
static void o_vector(void) { words(VEC, 12); }
static void i_unit(void) { direction(VEC); }
static void i_clip(void) { i_vector(), direction(VEC + 16); if (!below(2)) F(VEC)[4] = F(VEC)[5] = 0, F(VEC)[6] = 1; }
static void i_scalar_ma(void) { i_vector(), direction(VEC + 16); }
static void i_accelerate(void) { player(), direction(VEC); }
static void o_accelerate(void) { moving(), words(VEC, 3); }
static void i_edict(void)
{
	*D(HOST_TIME) = 0.01;
	memset(G2H(EDICT), 0, 0x324);
	for (int i = 0; i < 3; i++) F(EDICT + 0x88)[i] = uniform(-2000, 2000), F(EDICT + 0xa0)[i] = uniform(-300, 300);
	*F(EDICT + 0x19c) = below(2) ? 0 : 0.5f;
}
static void o_edict(void) { words(EDICT + 0x88, 12); }
static void i_guns(void)
{
	for (int i = 0; i < 0x1000 / 4; i++) F(FROM)[i] = F(TO)[i] = below(2) ? -1 : (float)below(3000) / 1000;
	for (uint32_t i = 0; i < 32; i++) {
		U(guns_table)[i] = i == 7 || i == 16 || i == 29 || i == 4 ? GUNS + i * GUN : 0;		// a rifle, a pistol, a knife, a grenade
		for (int k = 0; k < GUN / 4; k++) F(GUNS + i * GUN)[k] = below(2) ? -1 : (float)below(3000) / 1000;
	}
	B(COMMAND)[2] = (uint8_t)(1 + below(16));
}
static void i_all_guns(void) { i_guns(); for (uint32_t i = 0; i < 32; i++) U(guns_table)[i] = GUNS + i * GUN; }
static void o_guns(void) { words(guns_table, 32), words(FROM + 0x330, 32); for (uint32_t i = 0; i < 32; i++) words(TO + 0x330 + 0x58 * i + 0x20, 1), words(TO + 0x330 + 0x58 * i + 0x2c, 1); words(TO + 0x1d0, 1), words(COMMAND, 1); }

// ---- the functions ----

static g32 next_symbol(const struct image *img, g32 fn)
{
	g32 end = ~0u;
	for (uint32_t i = 0; i < img->nsyms; i++) {
		const struct nlist *s = &img->syms[i];
		if ((s->n_type & N_STAB) || (s->n_type & N_TYPE) != N_SECT) continue;
		g32 a = img->base + (g32)s->n_value;
		if (a > fn && a < end) end = a;
	}
	return end;
}

enum { V = VEC, W = VEC + 16, ONE = 0x3f800000 };
static const struct speed_test {
	const char *name; struct image *img; const char *symbol;
	void (*input)(void), (*uses)(void);
	uint32_t arg[5]; int returns, walls;
} speed_tests[] = {
	{ "Length", &cl, "_Length", i_vector, o_vector, { V }, 1, 0 },
	{ "VectorNormalize", &cl, "_VectorNormalize", i_vector, o_vector, { V }, 1, 0 },
	{ "VectorNormalize (unit)", &cl, "_VectorNormalize", i_unit, o_vector, { V }, 1, 0 },
	{ "VectorScale", &cl, "_VectorScale", i_vector, o_vector, { V, 0x3f4ccccd, W }, 0, 0 },
	{ "VectorMA", &cl, "_VectorMA", i_scalar_ma, o_vector, { V, 0x3f4ccccd, W, V + 32 }, 0, 0 },
	{ "PM_ClipVelocity", &cl, "_PM_ClipVelocity", i_clip, o_vector, { V, W, V + 32, ONE }, 0, 0 },
	{ "PM_CheckVelocity", &cl, "_PM_CheckVelocity", i_walk, moving, { 0 }, 0, 0 },
	{ "PM_AddCorrectGravity", &cl, "_PM_AddCorrectGravity", i_fly, moving, { 0 }, 0, 0 },
	{ "PM_FixupGravityVelocity", &cl, "_PM_FixupGravityVelocity", i_fly, moving, { 0 }, 0, 0 },
	{ "PM_Accelerate", &cl, "_PM_Accelerate", i_accelerate, o_accelerate, { V, 0x437a0000, 0x40a00000 }, 0, 0 },
	{ "PM_AirAccelerate", &cl, "_PM_AirAccelerate", i_accelerate, o_accelerate, { V, 0x437a0000, 0x41200000 }, 0, 0 },
	{ "PM_Friction", &cl, "_PM_Friction", i_walk, moving, { 0 }, 0, 0 },
	{ "PM_FlyMove", &cl, "_PM_FlyMove", i_fly, moving, { 0 }, 0, 0 },
	{ "PM_FlyMove (walls)", &cl, "_PM_FlyMove", i_fly, moving, { 0 }, 0, 1 },
	{ "PM_WalkMove", &cl, "_PM_WalkMove", i_walk, moving, { 0 }, 0, 0 },
	{ "PM_WalkMove (walls)", &cl, "_PM_WalkMove", i_walk, moving, { 0 }, 0, 1 },
	{ "PM_AirMove", &cl, "_PM_AirMove", i_fly, moving, { 0 }, 0, 0 },
	{ "PM_AirMove (walls)", &cl, "_PM_AirMove", i_fly, moving, { 0 }, 0, 1 },
	{ "PM_CheckWater", &cl, "_PM_CheckWater", i_walk, moving, { 0 }, 0, 0 },
	{ "PM_CatagorizePosition", &cl, "_PM_CatagorizePosition", i_walk, moving, { 0 }, 0, 0 },
	{ "PM_ReduceTimers", &cl, "_PM_ReduceTimers", i_walk, moving, { 0 }, 0, 0 },
	{ "PM_DropPunchAngle", &cl, "_PM_DropPunchAngle", i_walk, moving, { STATE + 0xa0 }, 0, 0 },
	{ "PM_CheckParamters", &cl, "_PM_CheckParamters", i_walk, moving, { 0 }, 0, 0 },
	{ "PM_PlayerMove (ground)", &cl, "_PM_PlayerMove", i_walk, moving, { 0 }, 0, 0 },
	{ "PM_PlayerMove (air)", &cl, "_PM_PlayerMove", i_fly, moving, { 0 }, 0, 0 },
	{ "PM_PlayerMove (walls)", &cl, "_PM_PlayerMove", i_walk, moving, { 0 }, 0, 1 },
	{ "HUD_WeaponsPostThink", &cl, "__Z20HUD_WeaponsPostThinkP13local_state_sS0_P9usercmd_sdj", i_guns, o_guns, { FROM, TO, COMMAND }, 0, 0 },
	{ "HUD_WeaponsPostThink (32)", &cl, "__Z20HUD_WeaponsPostThinkP13local_state_sS0_P9usercmd_sdj", i_all_guns, o_guns, { FROM, TO, COMMAND }, 0, 0 },
	{ "ClipVelocity (engine)", &hw, "_ClipVelocity", i_clip, o_vector, { V, W, V + 32, ONE }, 0, 0 },
	{ "SV_CheckVelocity", &hw, "_SV_CheckVelocity", i_edict, o_edict, { EDICT }, 0, 0 },
	{ "SV_AddGravity", &hw, "_SV_AddGravity", i_edict, o_edict, { EDICT }, 0, 0 },
	{ "SV_AddCorrectGravity", &hw, "_SV_AddCorrectGravity", i_edict, o_edict, { EDICT }, 0, 0 },
};
enum { SPEED_TESTS = sizeof speed_tests / sizeof *speed_tests };

extern g32 x87sse_counts;		// x87exact.h: where copies made from now on count the x87 code they run
struct count { uint32_t at, why, n, weight; };

static uint64_t rounds_driven;
static double drive(const struct speed_test *s, g32 fn, unsigned rounds, int returns)	// ns per call
{
	uint64_t from = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
	memcpy(G2H(SPACE + 0x64200), s->arg, sizeof s->arg);
	run(speed_code, 7, (uint32_t[]){ SAVED, INPUTS, rounds, LISTS, fn, SPACE + 0x64200, (uint32_t)returns }, NULL);
	rounds_driven += rounds;
	return (double)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - from) / rounds / INPUTS;
}
static double best(const struct speed_test *s, g32 fn, int returns)	// of 25 times 4 ms, after a warm-up of thousands of calls
{
	double least = drive(s, fn, 50, returns);
	unsigned rounds = 4e6 / (least * INPUTS) < 2 ? 2 : (unsigned)(4e6 / (least * INPUTS));
	for (int i = 0; i < 25; i++) {
		double t = drive(s, fn, rounds, returns);
		if (t < least) least = t;
	}
	return least;
}

#include <signal.h>
#include <sys/ucontext.h>
static const char *running = "";
static void crashed(int sig, siginfo_t *info, void *context)
{
	const ucontext_t *u = context;
	printf("signal %d in %s at %#llx, address %p, esp %#llx eax %#llx ecx %#llx edx %#llx\n", sig, running, u->uc_mcontext->__ss.__rip, info->si_addr, u->uc_mcontext->__ss.__rsp, u->uc_mcontext->__ss.__rax, u->uc_mcontext->__ss.__rcx, u->uc_mcontext->__ss.__rdx);
	_exit(3);
}

static int speed_main(int argc, char **argv)
{
	const char *only = argc > 0 ? argv[0] : "";
	char folder[1024];
	snprintf(folder, sizeof folder, "%s/Library/Application Support/Steam/steamapps/common/Half-Life", getenv("HOME"));
	if (argc > 1) snprintf(folder, sizeof folder, "%s", argv[1]);
	static uint8_t signal_stack[0x10000];
	sigaltstack(&(stack_t){ .ss_sp = signal_stack, .ss_size = sizeof signal_stack }, NULL);
	struct sigaction act = { .sa_sigaction = crashed, .sa_flags = SA_SIGINFO | SA_ONSTACK };
	sigaction(SIGSEGV, &act, NULL), sigaction(SIGBUS, &act, NULL), sigaction(SIGTRAP, &act, NULL), sigaction(SIGILL, &act, NULL);
	int counting = getenv("X87_EXACT_COUNT") != NULL;
	setvbuf(stdout, NULL, _IOLBF, 0);
	start_guest();
	map(RING, RING_SIZE), map(SPACE, SPACE_SIZE);
	memcpy(G2H(IMPORTS), i_sin, (size_t)(i_end - i_sin));
	*U(IMPORTS + 0x8000) = 0x1234abcd;
	set_control_word(0x37f);
	load(&hw, folder, "hw.dylib"), load(&cl, folder, "cstrike/cl_dlls/client.dylib");
	speed_code = low_pages(4096, 0);
	memcpy(G2H(speed_code), s_drive, (size_t)(s_end - s_drive));
	addresses = G2H(LISTS);

	*U(cl.base + 0x1661a8) = STATE;
	*U(STATE + 0x4f4f0) = SETTINGS;
	for (g32 at = STATE + 0x4f554; at < STATE + 0x4f5d0; at += 4) *U(at) = in_code(s_minus);
	*U(STATE + 0x4f580) = in_code(s_trace);
	*U(STATE + 0x4f5b8) = in_code(s_nothing);			// PM_TraceTexture: no name
	put_code(s_trace_state, SPACE + 0x64100), put_code(s_trace_state + 9, SPACE + 0x64100), put_code(s_trace_list, TRACES);
	g32 gravity = sym(&hw, "_SV_AddGravity");
	*U(gravity + 6 + 0x126f9e) = HOST_TIME, *F(gravity + 6 + 0x1320e2) = 800, *F(sym(&hw, "_SV_CheckVelocity") + 0xe + 0x132ebe) = 2000;
	g32 guns = sym(&cl, "__Z20HUD_WeaponsPostThinkP13local_state_sS0_P9usercmd_sdj"), guns_pic = guns + 0x11, guns_go = SPACE + 0x64300;
	guns_table = guns_pic + 0x10c7bf;
	put_code(s_guns_pic, guns_pic), put_code(s_guns_pic2, guns_pic), put_code(s_guns_table, guns_table), put_code(s_guns_go, guns_go), put_code(s_guns_go2, guns_go + 4), put_code(s_guns_pointer, SPACE + 0x64400);
	uint32_t to_middle = in_code(s_guns_middle) - (guns + 0x125 + 5);
	*B(guns + 0x125) = 0xe9, memcpy(G2H(guns + 0x126), &to_middle, 4);

	// Every function a test calls must have its copy before the test's own, so that copies call copies.
	static const char *const inner[] = { "_Length", "_VectorScale", "_VectorMA", "_CrossProduct", "_VectorNormalize", "_AngleVectors", "_PM_CheckVelocity", "_PM_ClipVelocity", "_PM_AddCorrectGravity",
		"_PM_FixupGravityVelocity", "_PM_FlyMove", "_PM_Accelerate", "_PM_AirAccelerate", "_PM_WalkMove", "_PM_Friction", "_PM_AirMove", "_PM_CheckWater", "_PM_CatagorizePosition",
		"_PM_UpdateStepSound", "_PM_CheckStuck", "_PM_Duck", "_PM_Ladder", "_PM_Jump", "_PM_PreventMegaBunnyJumping", "_PM_CheckFalling", "_PM_PlayWaterSounds", "_PM_CalcRoll", "_PM_DropPunchAngle", "_PM_CheckParamters",
		"_PM_ReduceTimers", "_PM_PlayerMove", NULL, "_SV_CheckVelocity" };
	struct { g32 fn, entry, first[2]; uint32_t bytes; } made[128] = { 0 };
	unsigned nmade = 0;
	g32 counts = SPACE + 0x180000;
	x87sse_counts = counting ? counts : 0;
	for (unsigned i = 0; i < sizeof inner / sizeof *inner + SPEED_TESTS; i++) {
		static struct image *img = &cl;
		const struct speed_test *s = i < sizeof inner / sizeof *inner ? NULL : &speed_tests[i - sizeof inner / sizeof *inner];
		if (!s && !inner[i]) { img = &hw; continue; }
		const char *name = s ? s->symbol : inner[i];
		g32 fn = sym(s ? s->img : img, name);
		int known = 0;
		for (unsigned k = 0; k < nmade; k++) known |= made[k].fn == fn;
		if (known) continue;
		struct x87sse_result r;
		uint32_t entries[2] = { 0x5e, 0x998 }, n = fn == guns ? 2 : 0;
		uint32_t size = next_symbol(s ? s->img : img, fn) - fn;
		if (!x87sse_translate_exact(fn, size, n ? entries : NULL, (int)n, made[nmade].first, &r)) {
			printf("refused: %s (%s at +%#x)\n", name, r.fail, r.fail_at - fn);
			continue;
		}
		made[nmade].fn = fn, made[nmade].entry = r.entry, made[nmade++].bytes = r.bytes;
	}
	int failed = 0;
	printf("%-27s %8s %8s %7s %8s %7s\n", "ns per call", "original", "copy", "", "x87", "bytes");
	for (unsigned i = 0; i < SPEED_TESTS; i++) {
		const struct speed_test *s = &speed_tests[i];
		if (!strstr(s->name, only)) continue;
		g32 fn = sym(s->img, s->symbol), entry = 0, call[2] = { fn, 0 };
		uint32_t go[2][2] = { { guns + 0x5e, guns + 0x998 } }, bytes = 0;
		for (unsigned k = 0; k < nmade; k++) if (made[k].fn == fn) entry = made[k].entry, bytes = made[k].bytes, memcpy(go[1], made[k].first, 8);
		if (!entry) continue;
		call[1] = entry;
		if (fn == guns) call[0] = call[1] = in_code(s_guns_in);
		rng = 0x9e3779b97f4a7c15u * (i + 1);
		traces(s->walls);
		naddresses = 0, s->uses(), addresses[naddresses] = 0;
		uint32_t *saved = G2H(SAVED);
		assert(naddresses < 0xd000 / 4 && naddresses * 4 * INPUTS < 0x90000);
		for (unsigned k = 0; k < INPUTS; k++) {
			s->input();
			for (unsigned w = 0; w < naddresses; w++) *saved++ = *U(addresses[w]);
		}
		// the same results?
		unsigned differ = 0;
		static uint8_t want[2][SPACE_SIZE / 2 + 0x20000];
		for (unsigned k = 0; k < INPUTS; k++) {
			double st[2] = { 0 };
			uint64_t eax[2];
			for (int c = 0; c < 2; c++) {
				memset(G2H(TO), 0, 0x1000);
				for (unsigned w = 0; w < naddresses; w++) *U(addresses[w]) = U(SAVED)[k * naddresses + w];
				memcpy(G2H(guns_go), go[c], 8);
				running = c ? "the copy" : "the original";
				eax[c] = (uint32_t)run(call[c], 5, s->arg, s->returns ? &st[c] : NULL);
				memcpy(want[c], G2H(STATE), 0x61000), memcpy(want[c] + 0x61000, G2H(VEC), 0x1000), memcpy(want[c] + 0x62000, G2H(FROM), 0x20000);
			}
			differ += memcmp(want[0], want[1], 0x82000) || memcmp(&st[0], &st[1], 8) || (eax[0] != eax[1] && !s->returns && s->img == &cl && strstr(s->name, "Fly"));
		}
		struct count *list = G2H(counts);
		for (unsigned k = 0; counting && list[k].at; k++) list[k].n = 0;
		double none = best(s, in_code(s_empty), 0), ns[2];
		for (int c = 0; c < 2; c++) memcpy(G2H(guns_go), go[c], 8), rounds_driven = 0, ns[c] = best(s, call[c], s->returns) - none;
		double calls = (double)rounds_driven * INPUTS, x87 = 0;
		for (unsigned k = 0; counting && list[k].at; k++) x87 += (double)list[k].n * list[k].weight / calls;
		printf("%-27s %8.1f %8.1f %6.2fx ", s->name, ns[0], ns[1], ns[0] / ns[1]);
		if (counting) printf("%8.2f ", x87);
		else printf("%8s ", "");
		printf("%7u%s\n", bytes, differ ? "  DIFFERS" : "");
		for (unsigned k = 0; counting && list[k].at; k++) {
			static const char *const why[] = { "", "uncertain", "stored", "settled", "returned", "loaded", "(pairs)" };
			if (list[k].n * 1000.0 <= calls) continue;
			unsigned n = list[k].n, more = k + 1;
			list[k].n = 0;
			for (; list[more].at; more++) if (list[more].at == list[k].at && list[more].why == list[k].why) n += list[more].n, list[more].n = 0;
			printf("    %05x %-9s %7.3f times %u\n", list[k].at - (list[k].at >= CLIENT ? cl.base : hw.base), why[list[k].why], n / calls, list[k].weight);
		}
		failed |= differ != 0;
	}
	puts(failed ? "FAILED" : "Every result is identical.");
	return failed;
}
