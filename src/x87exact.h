// The exact mode of the translator in x87sse.c, which includes this file.
//
// x87 carries 64-bit mantissas and Rosetta emulates every instruction in
// software. This computes in double, and still never lets a bit reach memory, a
// general register or a branch that x87 would not have produced. Each value on
// the x87 stack is a node: how it was made, from what. A node's double is one of
//   C_FLOAT  exactly the value, and it fits a float
//   C_EXACT  exactly the value: an integer, or the product of two floats
//   C_ONCE   one + - * / or square root of floats, rounded to 53 bits instead of
//            64. Rounded on to a float the two are the same: a precision p does no
//            harm in between when p >= 2 * 24 + 2 (Figueroa, 1995)
//   C_BOUND  within an error that is computed alongside
// Where a value leaves the stack (stored, compared, made an integer) it must be
// certain: both ends of its error give the same result. If not, it is computed
// again from the inputs, which were kept, in the original order: first in pairs of
// doubles ("a second opinion"), and if that is not certain either, by x87. So
// nothing has to be undone and the rest of the function goes on in double.
//
// Only x87 instructions that run cost anything worth mentioning: 17 to 20 ns each,
// fsqrt 200 to 500, against less than 0.5 for a check or a spill, and 0.6 for the
// look at the control word. Hence exact_sqrt, and floats returned from one copy to
// another in memory (inner_lazy), as double and error, not in st0.
//
// Bounds. One operation errs by 2^-53 of its result here and 2^-64 in x87; it is
// charged 2^-52 (EPS), and that factor of almost two covers the rounding of the
// error terms themselves and their products with other small errors. Nothing
// underflows or overflows: floats and integers are far from double's limits, and
// a double read from memory, or a value whose range could have grown too large, is
// replaced by NaN outside 2^-400..2^400. A NaN fails every check, so x87 does it.
//
// Control flow is followed path by path, each with its own stack of nodes. Paths
// meet again when their stacks are equal, always when they are empty. After COPIES
// copies of one place the stack is written to fixed slots first, so loops end.
//
// Slots, and what exact_values holds that is written, are static: like the slots a
// copy uses, for one thread at a time.

enum { N_F32, N_F64, N_F80, N_ZERO, N_ONE, N_LAZY, N_OP, N_CHS, N_ABS, N_SQRT };	// N_LAZY: what a copy just returned
enum { C_FLOAT, C_EXACT, C_ONCE, C_BOUND };
enum { MAXNODES = 6000, MAXLABELS = 4096, MAXPEND = 4096, MAXCOLD = 2048, COPIES = 4, RANGE = 400, LIMIT = 1000,
       MAXLEAVES = 16, SHAPES = 3, LAZY_HEIGHT = 4 };

struct node {
	uint8_t kind, op, cls;
	uint8_t height;		// x87 registers it takes to make
	uint8_t far;		// may be outside 2^-RANGE..2^RANGE: pairs check it
	uint8_t direct;		// N_OP: 1 if b, 2 if a was read by the operation itself. A signaling NaN shows that
	uint16_t weight;	// x87 instructions it takes
	int16_t a, b;
	int16_t lo, hi;		// 0, or 2^lo <= |value| < 2^hi
	g32 slot;		// a leaf's value: float, double or 80 bits
	g32 err;		// C_BOUND: where its error is
	g32 home;		// where its double is kept when it has no register
};
struct state { int8_t n; int16_t st[8], reg[8], homed[8]; };	// nodes, -1 for none
struct label { uint32_t o; g32 at; struct state s; };
struct pend { g32 at; uint32_t o; int absolute; struct state s; };	// a branch to instruction o
struct cold { g32 at[4]; int n; g32 back; uint32_t o; int16_t a, b; uint8_t free, live; };	// live: registers to keep. x87 does what instruction o does
struct join { uint32_t o; int i, cls; int16_t node; uint8_t shaped; };
struct recipe { g32 at; int16_t node; };

struct ex {
	struct node *node; int nnodes;
	struct label *label; int nlabels;
	struct pend *pend; int npend;
	struct cold *cold; int ncold;
	struct join *join; int njoins;
	uint8_t *live;		// are the flags needed on entry to this instruction?
	struct state s;
	unsigned pin;		// registers not to give away now
	g32 temp;		// where settle() keeps the stack in between
	uint32_t uncertain;	// stores and compares that need a check
	int free;		// may the x87 code emitted now change the flags?
	int lazy;		// emit the variant that returns its float in memory
	int16_t lazy_node;	// 1 + the one N_LAZY node: there is only one such place
	struct recipe recipe[64]; int nrecipes;	// the 4 bytes at `at` lead to code that pushes the node
};

static const struct {
	double zero[2], one[2], eps[4][2], big[2], small[2], tiny[2], lowest[2];
	uint64_t ones[2], mag[2], sign[2];
	uint32_t first[4];
	double value, err;	// where a copy leaves the float it returns: as a node's double and its error,
	uint32_t recipe[4];	// and the code that pushes all 64 bits of it. Good until the next such return
	uint32_t ecx[4];
	double split[2], eps63[2], outward[2], keep[8][2], work[4][2];
	float onef[4];
	struct { uint8_t x87[16], xmm[5][16]; double y[2]; uint32_t join[4]; double join_bias[2], scale[2]; uint64_t high[2]; double limit[2], top[2]; } root;
} exact_values = {
	.one = { 1, 1 }, .eps = { { 0 }, { 0x1p-52 }, { 0x1p-51 }, { 0x3p-52 } }, .big = { 0x1p400 }, .small = { 0x1p-400 }, .tiny = { 0x1p-540 }, .lowest = { -0x1p31 },
	.ones = { ~0ull, ~0ull }, .mag = { ~(1ull << 63), ~(1ull << 63) }, .sign = { 1ull << 63, 1ull << 63 }, .first = { ~0u },
	.split = { 0x1p27 + 1 }, .eps63 = { 0x1p-63 }, .outward = { 1 + 0x1p-40 }, .onef = { 1 },
	.root = { .join = { 0x43300000, 0x45300000 }, .join_bias = { 0x1p52, 0x1p84 }, .scale = { 0x1p63, 0x1p63 }, .high = { ~0x7ffffffull, ~0x7ffffffull }, .limit = { 0.5 - 0x1p-20 }, .top = { 0x1p64 } },
};
#define EXACT(f) (exact_constants + (g32)offsetof(__typeof__(exact_values), f))
static g32 exact_constants, slots, slots_end;

// Values are kept apart from code: Rosetta translates a page again once it is written to.
static g32 slot(struct tr *t, uint32_t n)
{
	if (slots_end - slots < n) {
		uint32_t size = n > 0x10000 ? (n + 0xffff) & ~0xffffu : 0x10000;
		slots = low_pages(size, PROT_READ | PROT_WRITE);
		if (!slots) { slots_end = 0; bad(t, "no low memory", 0); return 0; }
		slots_end = slots + size;
	}
	g32 at = slots;
	slots += n;
	return at;
}

// fsqrt, which takes Rosetta 200 to 500 ns: st0 = its square root as x87 rounds
// it. Changes the flags and nothing else. With m the 64 bits of st0, a = m * 2^63
// or 2^64 has its root between 2^63 and 2^64, where the 64-bit result is an
// integer. y, the root in double, is one too, and off by d = (a - y^2) / 2y, less
// than 2^12, which this finds to 2^-40. The result is y + d rounded: certain
// unless d is that close to halfway, and then fsqrt decides. It also takes what
// is negative, 0, not finite, not normal or outside 2^-1000..2^1000.
extern const uint8_t exact_sqrt_start[], exact_sqrt_data[], exact_sqrt_end[];
__asm__(
	".text\n.code32\n"
	"_exact_sqrt_start:\n"
	"push %eax; .byte 0xb8\n"				// mov $root, %eax
	"_exact_sqrt_data: .long 0\n"
	"fstpt (%eax)\n"
	"push %ecx; movzwl 8(%eax), %ecx; sub $0x3c17, %ecx; cmp $2000, %ecx; ja 4f; cmpl $0, 4(%eax); jns 4f\n"
	"movups %xmm0, 0x10(%eax); movups %xmm1, 0x20(%eax); movups %xmm2, 0x30(%eax); movups %xmm3, 0x40(%eax); movups %xmm4, 0x50(%eax)\n"
	"movq (%eax), %xmm0; punpckldq 0x70(%eax), %xmm0; subpd 0x80(%eax), %xmm0\n"	// { low half of m, high half }, as doubles
	"testb $1, 8(%eax); jnz 1f; addpd %xmm0, %xmm0; 1: mulpd 0x90(%eax), %xmm0\n"
	"movaps %xmm0, %xmm1; unpckhpd %xmm1, %xmm1\n"
	"movaps %xmm0, %xmm2; addpd %xmm1, %xmm2; sqrtsd %xmm2, %xmm2\n"
	"ucomisd 0xc0(%eax), %xmm2; jae 3f\n"			// rounded up to 2^64
	"movsd %xmm2, 0x60(%eax)\n"
	"movaps %xmm2, %xmm3; andpd 0xa0(%eax), %xmm3; subpd %xmm3, %xmm2\n"	// y in two parts, for exact products
	"movaps %xmm3, %xmm4; mulpd %xmm4, %xmm4; subpd %xmm4, %xmm1\n"		// a - h^2 - 2hl - l^2, large parts first
	"mulpd %xmm2, %xmm3; addpd %xmm3, %xmm3; subpd %xmm3, %xmm1; addpd %xmm0, %xmm1\n"
	"mulpd %xmm2, %xmm2; subpd %xmm2, %xmm1\n"
	"movsd 0x60(%eax), %xmm0; movaps %xmm0, %xmm2; addpd %xmm2, %xmm2; divsd %xmm2, %xmm1\n"
	"cvtsd2si %xmm1, %ecx; movd %ecx, %xmm2; cvtdq2pd %xmm2, %xmm3; subsd %xmm3, %xmm1\n"
	"xorps %xmm3, %xmm3; subsd %xmm1, %xmm3; maxsd %xmm3, %xmm1\n"		// |d - its integer|
	"movsd 0xb0(%eax), %xmm3; ucomisd %xmm1, %xmm3; jbe 3f\n"
	"psllq $11, %xmm0; pcmpeqd %xmm3, %xmm3; psllq $63, %xmm3; por %xmm3, %xmm0\n"	// y as an integer
	"movdqa %xmm2, %xmm3; psrad $31, %xmm3; punpckldq %xmm3, %xmm2; paddq %xmm2, %xmm0\n"
	"movzwl 8(%eax), %ecx; add $0x3fff, %ecx; shr %ecx; mov %cx, 8(%eax)\n"
	"movlps %xmm0, (%eax)\n"
	"movups 0x10(%eax), %xmm0; movups 0x20(%eax), %xmm1; movups 0x30(%eax), %xmm2; movups 0x40(%eax), %xmm3; movups 0x50(%eax), %xmm4\n"
	"pop %ecx; fldt (%eax); pop %eax; ret\n"
	"3: movups 0x10(%eax), %xmm0; movups 0x20(%eax), %xmm1; movups 0x30(%eax), %xmm2; movups 0x40(%eax), %xmm3; movups 0x50(%eax), %xmm4\n"
	"4: pop %ecx; fldt (%eax); fsqrt; pop %eax; ret\n"
	"_exact_sqrt_end:\n.code64\n");
_Static_assert(offsetof(__typeof__(exact_values.root), y) == 0x60 && offsetof(__typeof__(exact_values.root), high) == 0xa0 && offsetof(__typeof__(exact_values.root), top) == 0xc0, "exact_sqrt_start uses these");
static g32 exact_sqrt;

static void emit_pairs(void);
static int exact_begin(void)
{
	if (exact_constants) return 1;
	exact_constants = low_pages(4096, PROT_READ | PROT_WRITE);
	exact_sqrt = low_pages(4096, PROT_READ | PROT_WRITE | PROT_EXEC);
	if (!exact_constants || !exact_sqrt) return exact_constants = 0;
	memcpy(G2H(exact_constants), &exact_values, sizeof exact_values);
	memcpy(G2H(exact_sqrt), exact_sqrt_start, (size_t)(exact_sqrt_end - exact_sqrt_start));
	g32 root = EXACT(root);
	memcpy(G2H(exact_sqrt + (g32)(exact_sqrt_data - exact_sqrt_start)), &root, 4);
	emit_pairs();
	return 1;
}
g32 x87sse_exact_sqrt(void) { return exact_begin() ? exact_sqrt : 0; }	// for tests

// ---- which instructions need the flags ---------------------------------------------
static int flags_read(const uint8_t *s, const struct insn *in)
{
	if (in->kind == K_JCC || in->kind == K_CMOV) return 1;
	if (in->kind != K_INT) return 0;
	const uint8_t *p = s;
	while (*p == 0x66 || *p == 0xf0 || *p == 0xf2 || *p == 0xf3 || *p == 0x2e || *p == 0x3e || *p == 0x64 || *p == 0x65) p++;
	int reg = p[1] >> 3 & 7;
	if (p[0] == 0x0f) return (p[1] >= 0x40 && p[1] <= 0x4f) || (p[1] >= 0x90 && p[1] <= 0x9f);
	if (p[0] < 0x40) return (p[0] >> 3) == 2 || (p[0] >> 3) == 3;		// adc, sbb
	if (p[0] >= 0x80 && p[0] <= 0x83) return reg == 2 || reg == 3;
	if (p[0] == 0xc0 || p[0] == 0xc1 || (p[0] >= 0xd0 && p[0] <= 0xd3)) return reg == 2 || reg == 3;	// rcl, rcr
	return p[0] == 0x9c || p[0] == 0x9f || p[0] == 0xff;
}
static int flags_set(const uint8_t *s, const struct insn *in)	// all of them, whatever they were
{
	if (in->kind == K_COMI || in->kind == K_CALL || in->kind == K_ICALL || in->kind == K_RET || in->kind == K_TRAP) return 1;
	if (in->kind != K_INT) return 0;
	const uint8_t *p = s;
	while (*p == 0x66) p++;
	int reg = p[1] >> 3 & 7;
	if (p[0] < 0x40 && p[0] != 0x0f) return (p[0] & 7) < 6;
	if (p[0] >= 0x80 && p[0] <= 0x83) return 1;
	return p[0] == 0x84 || p[0] == 0x85 || p[0] == 0xa8 || p[0] == 0xa9 || ((p[0] == 0xf6 || p[0] == 0xf7) && reg != 2);
}
// Does the code at this address set the flags before it reads any?
static int flags_unused(g32 to)
{
	struct insn in[1] = { { 0 } };
	struct tr t = { .in = in, .size = 1 };
	for (int i = 0; i < 16; i++) {
		t.fn = to, t.code = G2H(to), in[0] = (struct insn){ 0 };
		if (decode(&t, 0) || flags_read(t.code, in)) return 0;
		if (flags_set(t.code, in)) return 1;
		if (in->kind == K_IJMP) return 0;
		to += in->kind == K_JMP ? in->to : in->len;
	}
	return 0;
}
static void find_flags(struct tr *t, struct ex *x)
{
	uint32_t next[MAXTARGETS + 2];
	for (int again = 1; again;) {
		again = 0;
		for (uint32_t o = t->size; o--;) {
			const struct insn *in = &t->in[o];
			if (!in->reached || x->live[o]) continue;
			int live = flags_read(t->code + o, in);
			if (!live && !flags_set(t->code + o, in)) {
				if ((in->kind == K_JMP && in->to >= t->size && !flags_unused(t->fn + in->to)) || (in->kind == K_IJMP && !in->known)) live = 1;
				for (int k = successors(t, o, next); k--;) live |= x->live[next[k]];
			}
			if (live) x->live[o] = 1, again = 1;
		}
	}
}

// ---- nodes ---------------------------------------------------------------------------
static int new_node(struct tr *t, struct ex *x, struct node n)
{
	if (x->nnodes == MAXNODES) { bad(t, "too many values", 0); return 0; }
	if (n.height > 7 || n.weight > 200) bad(t, "expression too large", 0);
	x->node[x->nnodes] = n;
	return x->nnodes++;
}
static int leaf(struct tr *t, struct ex *x, int kind, int cls, int lo, int hi, g32 at)
{
	return new_node(t, x, (struct node){ .kind = (uint8_t)kind, .cls = (uint8_t)cls, .height = 1, .weight = 1, .a = -1, .b = -1, .lo = (int16_t)lo, .hi = (int16_t)hi, .slot = at });
}

// For tests: if set, new copies count how often they run x87 code. A list of
// { address of the instruction it is for, why, count, x87 instructions }
g32 x87sse_counts;
enum { COLD = 1, STORED, SETTLED, RETURNED, LOADED, PAIRS };

static void count_x87(struct tr *t, uint32_t o, int why, int weight, int free)
{
	if (!x87sse_counts) return;
	uint32_t *c = G2H(x87sse_counts);
	c[0] = t->fn + o, c[1] = (uint32_t)why, c[3] = (uint32_t)weight;
	if (!free) b1(t, 0x9c);					// pushfl
	B(0xff, 0x05); b4(t, x87sse_counts + 8);		// incl
	if (!free) b1(t, 0x9d);					// popfl
	x87sse_counts += 16;
}

// x87 code that pushes the node's value, from its leaves
static void build(struct tr *t, struct ex *x, int i)
{
	const struct node *n = &x->node[i];
	static const uint8_t pop_op[8] = { [ADD] = 0xc1, [MUL] = 0xc9, [SUB] = 0xe9, [DIV] = 0xf9 };	// st1 = st1 op st0
	switch (n->kind) {
	case N_F32: B(0xd9, 0x05); b4(t, n->slot); break;
	case N_F64: B(0xdd, 0x05); b4(t, n->slot); break;
	case N_F80: B(0xdb, 0x2d); b4(t, n->slot); break;
	case N_ZERO: B(0xd9, 0xee); break;
	case N_ONE: B(0xd9, 0xe8); break;
	case N_LAZY:
		if (!x->free) b1(t, 0x9c);		// pushfl
		B(0xff, 0x15); b4(t, EXACT(recipe));	// call *recipe
		if (!x->free) b1(t, 0x9d);
		break;
	case N_OP:
		if (n->direct) {
			const struct node *m = &x->node[n->direct == 1 ? n->b : n->a];
			build(t, x, n->direct == 1 ? n->a : n->b);
			B(m->kind == N_F32 ? 0xd8 : 0xdc, 5 | (n->op ^ (n->direct == 2 && n->op >= SUB)) << 3);
			b4(t, m->slot);
			break;
		}
		build(t, x, n->a);
		if (n->a == n->b) { B(0xd8, 0xc0 | n->op << 3); break; }	// st0 = st0 op st0
		build(t, x, n->b); B(0xde, pop_op[n->op]);
		break;
	case N_CHS: build(t, x, n->a); B(0xd9, 0xe0); break;
	case N_ABS: build(t, x, n->a); B(0xd9, 0xe1); break;
	case N_SQRT:
		build(t, x, n->a);
		if (x->free) { b1(t, 0xe8); rel(t, exact_sqrt); }
		else B(0xd9, 0xfa);
		break;
	}
}

// ---- registers -------------------------------------------------------------------------
static int on_stack(const struct state *s, int node)
{
	for (int i = 0; i < s->n; i++) if (s->st[i] == node) return 1;
	return 0;
}
static int is_homed(const struct state *s, int node)
{
	for (int i = 0; i < 8; i++) if (s->homed[i] == node) return 1;
	return 0;
}
static void set_homed(struct state *s, int node)
{
	for (int i = 0; i < 8; i++) if (s->homed[i] < 0) { s->homed[i] = (int16_t)node; return; }
}
static void tidy(struct ex *x)		// forget what is no longer on the stack
{
	struct state *s = &x->s;
	for (int i = 0; i < 8; i++) {
		if (s->reg[i] >= 0 && !on_stack(s, s->reg[i])) s->reg[i] = -1;
		if (s->homed[i] >= 0 && !on_stack(s, s->homed[i])) s->homed[i] = -1;
	}
	x->pin = 0;
}
// A register that holds nothing; it stays reserved until the instruction is done
static int take(struct tr *t, struct ex *x)
{
	struct state *s = &x->s;
	int r = -1;
	for (int i = 0; i < 8 && r < 0; i++) if (s->reg[i] < 0 && !(x->pin >> i & 1)) r = i;
	for (int i = 0; i < 8 && r < 0; i++) {
		if (x->pin >> i & 1) continue;
		struct node *n = &x->node[s->reg[i]];
		if (n->kind >= N_OP && on_stack(s, s->reg[i]) && !is_homed(s, s->reg[i])) {
			if (!n->home) n->home = slot(t, 8);
			ra(t, 0xf2, 0x11, i, n->home);
			set_homed(s, s->reg[i]);
		}
		s->reg[i] = -1;
		r = i;
	}
	if (r < 0) { bad(t, "out of xmm registers", 0); return 0; }
	x->pin |= 1u << r;
	return r;
}
// The register with a node's double, and it stays there for this instruction
static int use(struct tr *t, struct ex *x, int i)
{
	struct state *s = &x->s;
	for (int r = 0; r < 8; r++) if (s->reg[r] == i) { x->pin |= 1u << r; return r; }
	const struct node *n = &x->node[i];
	int r = take(t, x);
	switch (n->kind) {
	case N_ZERO: rr(t, 0, 0x57, r, r); break;
	case N_ONE: ra(t, 0xf2, 0x10, r, EXACT(one)); break;
	case N_F32: ra(t, 0xf3, 0x10, r, n->slot); rr(t, 0, 0x5a, r, r); break;
	default:
		if (!n->home || (n->kind >= N_OP && !is_homed(s, i))) bad(t, "internal: a value is lost", 0);
		ra(t, 0xf2, 0x10, r, n->home);
	}
	s->reg[r] = (int16_t)i;
	return r;
}
static void drop(struct ex *x, int r) { x->pin &= ~(1u << r); }
static void hold(struct ex *x, int r, int node) { x->s.reg[r] = (int16_t)node; }

// r = |node|
static int magnitude(struct tr *t, struct ex *x, int i)
{
	int v = use(t, x, i), r = take(t, x);
	mov(t, r, v);
	ra(t, 0x66, 0x54, r, EXACT(mag));
	return r;
}
// sum += the node's error; first: there is no sum yet
static void add_error(struct tr *t, struct ex *x, int i, int sum, int *first)
{
	const struct node *n = &x->node[i];
	if (n->cls <= C_EXACT) return;
	if (n->cls == C_BOUND) {
		ra(t, 0xf2, *first ? 0x10 : 0x58, sum, n->err);
	} else {
		int m = magnitude(t, x, i);
		ra(t, 0xf2, 0x59, m, EXACT(eps[1]));
		if (*first) mov(t, sum, m);
		else rr(t, 0x66, 0x58, sum, m);
		drop(x, m);
	}
	*first = 0;
}

// Makes the value in v NaN unless it is 0 or within 2^-RANGE..2^RANGE
static void in_range(struct tr *t, struct ex *x, int v)
{
	int m = take(t, x), low = take(t, x), zero = take(t, x);
	mov(t, zero, v);
	ra(t, 0xf2, 0xc2, zero, EXACT(zero)); b1(t, 0);		// cmpeqsd
	mov(t, m, v);
	ra(t, 0x66, 0x54, m, EXACT(mag));
	ra(t, 0xf2, 0x10, low, EXACT(small));
	rr(t, 0xf2, 0xc2, low, m); b1(t, 1);			// small < |v|
	ra(t, 0xf2, 0xc2, m, EXACT(big)); b1(t, 1);		// |v| < big
	rr(t, 0x66, 0x56, low, zero);
	rr(t, 0x66, 0x54, m, low);
	ra(t, 0x66, 0x57, m, EXACT(ones));
	rr(t, 0x66, 0x56, v, m);
	drop(x, m), drop(x, low), drop(x, zero);
}

// Makes the 0 in r NaN if it is only too small for a double: a, and b if there is one, are not 0
static void lost(struct tr *t, struct ex *x, int r, int a, int b)
{
	int m = take(t, x), n = take(t, x);
	mov(t, m, r);
	ra(t, 0xf2, 0xc2, m, EXACT(zero)); b1(t, 0);		// cmpeqsd
	for (int v = a; v >= 0; v = v == a && b != a ? b : -1) {
		mov(t, n, v);
		ra(t, 0xf2, 0xc2, n, EXACT(zero)); b1(t, 4);	// cmpneqsd
		rr(t, 0x66, 0x54, m, n);
	}
	rr(t, 0x66, 0x56, r, m);
	drop(x, m), drop(x, n);
}

// sum += the error of node i if that leaves its sign open: 0 times it is a certain
// 0, of an uncertain sign. v: its register
static void add_sign_error(struct tr *t, struct ex *x, int i, int v, int sum)
{
	int m = take(t, x), e = take(t, x);
	mov(t, m, v);
	ra(t, 0x66, 0x54, m, EXACT(mag));
	ra(t, 0xf2, 0x10, e, x->node[i].err);
	rr(t, 0xf2, 0xc2, m, e); b1(t, 2);			// |v| <= e
	rr(t, 0x66, 0x54, m, e);
	rr(t, 0x66, 0x58, sum, m);
	drop(x, m), drop(x, e);
}

// a op b
static int operate(struct tr *t, struct ex *x, int op, int a, int b, int direct)
{
	if (op == SUBR || op == DIVR) { int c = a; a = b; b = c; op ^= 1; direct *= 2; }
	const struct node *na = &x->node[a], *nb = &x->node[b];
	int lo, hi, height = na->height > nb->height ? na->height : nb->height + 1;
	if (direct) height = direct == 1 ? na->height : nb->height;
	if (op == MUL) lo = na->lo + nb->lo, hi = na->hi + nb->hi;
	else if (op == DIV) lo = na->lo - nb->hi - 1, hi = na->hi - nb->lo + 1;
	else lo = (na->lo < nb->lo ? na->lo : nb->lo) - 64, hi = (na->hi > nb->hi ? na->hi : nb->hi) + 1;
	uint8_t far = lo < -RANGE || hi > RANGE;
	int cls = na->cls == C_FLOAT && nb->cls == C_FLOAT ? (op == MUL ? C_EXACT : C_ONCE) : C_BOUND;
	int wide = lo < -LIMIT || hi > LIMIT;
	if (wide) cls = C_BOUND;
	int va = use(t, x, a), vb = use(t, x, b), r = take(t, x);
	mov(t, r, va);
	rr(t, 0x66, arith_op[op], r, vb);
	g32 err = 0;
	if (cls == C_BOUND) {
		err = slot(t, 8);
		int e = take(t, x), m = take(t, x), roundings = 1;
		mov(t, e, r);
		ra(t, 0x66, 0x54, e, EXACT(mag));
		if (op == ADD || op == SUB) {
			ra(t, 0xf2, 0x59, e, EXACT(eps[1]));
			drop(x, m);
			int first = 0;
			add_error(t, x, a, e, &first);
			add_error(t, x, b, e, &first);
		} else {
			roundings += (na->cls == C_ONCE) + (nb->cls == C_ONCE);
			int bound_a = na->cls == C_BOUND, bound_b = nb->cls == C_BOUND;
			if (op == DIV && (bound_a || bound_b)) {	// (ea + |r| eb) / (|b| - eb)
				int d = take(t, x);
				if (bound_b) { mov(t, m, e); ra(t, 0xf2, 0x59, m, nb->err); }
				if (bound_a) ra(t, 0xf2, bound_b ? 0x58 : 0x10, m, na->err);
				mov(t, d, vb);
				ra(t, 0x66, 0x54, d, EXACT(mag));
				if (bound_b) ra(t, 0xf2, 0x5c, d, nb->err);
				rr(t, 0x66, 0x5e, m, d);
				if (bound_b) {				// NaN unless 0 < |b| - eb
					int z = take(t, x);
					rr(t, 0, 0x57, z, z);
					rr(t, 0xf2, 0xc2, z, d); b1(t, 5);	// not less than
					rr(t, 0x66, 0x56, m, z);
					drop(x, z);
				}
				drop(x, d);
			} else if (op == MUL && (bound_a || bound_b)) {
				if (bound_a && bound_b) {		// |a| eb + (|b| + eb) ea
					int d = take(t, x);
					mov(t, m, va); ra(t, 0x66, 0x54, m, EXACT(mag)); ra(t, 0xf2, 0x59, m, nb->err);
					mov(t, d, vb); ra(t, 0x66, 0x54, d, EXACT(mag)); ra(t, 0xf2, 0x58, d, nb->err); ra(t, 0xf2, 0x59, d, na->err);
					rr(t, 0x66, 0x58, m, d);
					drop(x, d);
				} else {
					mov(t, m, bound_a ? vb : va);
					ra(t, 0x66, 0x54, m, EXACT(mag));
					ra(t, 0xf2, 0x59, m, bound_a ? na->err : nb->err);
				}
			}
			ra(t, 0xf2, 0x59, e, EXACT(eps[0]) + 16 * (g32)roundings);
			if (bound_a || bound_b) rr(t, 0x66, 0x58, e, m);
			drop(x, m);
			if (bound_a) add_sign_error(t, x, a, va, e);
			if (bound_b && op == MUL) add_sign_error(t, x, b, vb, e);	// a divisor is never 0
		}
		ra(t, 0xf2, 0x11, e, err);
		drop(x, e);
		if (wide) {
			if (op == MUL || op == DIV) lost(t, x, r, va, op == MUL ? vb : -1);
			in_range(t, x, r), lo = -RANGE, hi = RANGE;
		}
	}
	int n = new_node(t, x, (struct node){ .kind = N_OP, .op = (uint8_t)op, .cls = (uint8_t)cls, .height = (uint8_t)height, .direct = (uint8_t)direct, .weight = (uint16_t)(na->weight + nb->weight + 1),
		.a = (int16_t)a, .b = (int16_t)b, .lo = (int16_t)lo, .hi = (int16_t)hi, .err = err, .far = far });
	hold(x, r, n);
	return n;
}

static int change(struct tr *t, struct ex *x, int kind, int a)	// CHS, ABS, SQRT
{
	const struct node *na = &x->node[a];
	int v = use(t, x, a), r = take(t, x), cls = na->cls, lo = na->lo, hi = na->hi;
	g32 err = na->err;
	mov(t, r, v);
	if (kind == N_CHS) ra(t, 0x66, 0x57, r, EXACT(sign));
	else if (kind == N_ABS) ra(t, 0x66, 0x54, r, EXACT(mag));
	else {
		rr(t, 0x66, 0x51, r, r);
		lo = lo / 2 - 1, hi = hi / 2 + 1;
		cls = cls == C_FLOAT ? C_ONCE : C_BOUND;
		if (cls == C_BOUND) {			// ea / r, and r may be 0
			int e = take(t, x);
			err = slot(t, 8);
			mov(t, e, r);
			ra(t, 0xf2, 0x59, e, na->cls == C_ONCE ? EXACT(eps[2]) : EXACT(eps[1]));
			if (na->cls == C_BOUND) {
				int q = take(t, x), d = take(t, x);
				ra(t, 0xf2, 0x10, q, na->err);		// NaN unless ea <= a: x87 may see a negative value
				rr(t, 0xf2, 0xc2, q, v); b1(t, 6);
				rr(t, 0x66, 0x56, r, q);
				mov(t, d, r);
				ra(t, 0xf2, 0x58, d, EXACT(tiny));
				ra(t, 0xf2, 0x10, q, na->err);
				rr(t, 0x66, 0x5e, q, d);
				rr(t, 0x66, 0x58, e, q);
				drop(x, q), drop(x, d);
			}
			ra(t, 0xf2, 0x11, e, err);
			drop(x, e);
		}
	}
	int n = new_node(t, x, (struct node){ .kind = (uint8_t)kind, .cls = (uint8_t)cls, .height = na->height, .weight = (uint16_t)(na->weight + 1),
		.a = (int16_t)a, .b = -1, .lo = (int16_t)lo, .hi = (int16_t)hi, .err = err });
	hold(x, r, n);
	return n;
}

// Takes st0 of the real x87 stack, a value nothing is known about. free: the flags may change
static int from_x87(struct tr *t, struct ex *x, uint32_t o, int free)
{
	count_x87(t, o, LOADED, free ? 4 : 2, free);
	g32 at = slot(t, 16), home = slot(t, 8), err = slot(t, 8);
	B(0xdd, 0x15); b4(t, home);			// fstl
	if (free) { B(0xdd, 0x05); b4(t, home); B(0xdf, 0xe9); }	// is a double all of it? fldl; fucompi
	B(0xdb, 0x3d); b4(t, at);			// fstpt
	int v = take(t, x), e = take(t, x);
	ra(t, 0xf2, 0x10, v, home);
	rr(t, 0, 0x57, e, e);
	uint8_t *skip = NULL;
	if (free) { B(0x7a, 2, 0x74, 0); skip = t->p; }		// jp +2; je done
	mov(t, e, v);
	ra(t, 0x66, 0x54, e, EXACT(mag));
	ra(t, 0xf2, 0x59, e, EXACT(eps[1]));
	ra(t, 0xf2, 0x58, e, EXACT(tiny));
	if (skip && t->p <= t->end) skip[-1] = (uint8_t)(t->p - skip);
	ra(t, 0xf2, 0x11, e, err);
	drop(x, e);
	in_range(t, x, v);
	ra(t, 0xf2, 0x11, v, home);
	int n = leaf(t, x, N_F80, C_BOUND, -RANGE, RANGE, at);
	x->node[n].home = home, x->node[n].err = err;
	hold(x, v, n);
	return n;
}

// Made of two values, which may both be NaN: x87 keeps the larger one, SSE the first
static int from_two(struct ex *x, int i)
{
	while (x->node[i].kind > N_OP) i = x->node[i].a;
	return x->node[i].kind == N_OP;
}

// Is its double all there is to say about it?
static int plain(struct ex *x, int i) { return x->node[i].cls <= C_EXACT && !from_two(x, i); }

// ---- where values leave the stack ------------------------------------------------------
static struct cold *new_cold(struct tr *t, struct ex *x, uint32_t o, int a, int b)
{
	if (x->ncold == MAXCOLD) { bad(t, "too many checks", o); x->ncold = 0; }
	struct cold *c = &x->cold[x->ncold++];
	*c = (struct cold){ .o = o, .a = (int16_t)a, .b = (int16_t)b, .free = 1 };
	x->uncertain++;
	return c;
}
static void come_back(struct tr *t, struct ex *x, struct cold *c)	// here, with the registers as they are
{
	c->back = H2G(t->p);
	for (int r = 0; r < 8; r++) if (x->s.reg[r] >= 0) c->live |= (uint8_t)(1u << r);
}
static void jump_cold(struct tr *t, struct cold *c, int cc) { B(0x0f, cc); c->at[c->n++] = H2G(t->p); b4(t, 0); }
enum { JE = 0x84, JNE = 0x85, JP = 0x8a };
static uint8_t *hop(struct tr *t, int cc) { B(cc, 0); return t->p; }		// a short jump, landed later
static void land(struct tr *t, uint8_t *from) { if (t->p <= t->end) from[-1] = (uint8_t)(t->p - from); }

static void x87_store(struct tr *t, const struct insn *in, const uint8_t *m)	// st0, popped, as the instruction stores it
{
	if (in->kind == K_ST) { b1(t, in->type == F64 ? 0xdd : 0xd9); operand(t, m, 3, 0); }
	else if (in->kind == K_STT) { b1(t, 0xdb); operand(t, m, 7, 0); }
	else if (in->trunc) { b1(t, in->type == I32 ? 0xdb : in->type == I16 ? 0xdf : 0xdd); operand(t, m, 1, 0); }	// fisttp
	else { b1(t, in->type == I32 ? 0xdb : 0xdf); operand(t, m, in->type == I64 ? 7 : 3, 0); }
}

// lo and hi: the ends of what the value could be
static void ends(struct tr *t, struct ex *x, int i, int *lo, int *hi)
{
	int v = use(t, x, i), e = take(t, x), first = 1;
	add_error(t, x, i, e, &first);
	*lo = take(t, x);
	mov(t, *lo, v);
	rr(t, 0x66, 0x5c, *lo, e);
	rr(t, 0x66, 0x58, e, v);
	*hi = e;
}

// To the cold path if the sign bit of the float in mask is set, without a change
// to the flags
static void check_mask(struct tr *t, struct cold *c, int mask)
{
	ra(t, 0, 0x54, mask, EXACT(first));
	B(0x89, 0x0d); b4(t, EXACT(ecx));		// mov %ecx, saved
	rr(t, 0, 0x50, 1, mask);			// movmskps mask, %ecx
	B(0xe3, 11);					// jecxz past the next two
	B(0x8b, 0x0d); b4(t, EXACT(ecx));
	b1(t, 0xe9); c->at[c->n++] = H2G(t->p); b4(t, 0);
	B(0x8b, 0x0d); b4(t, EXACT(ecx));
	c->free = 0;
}

static int pairable(const struct ex *x, int i);
static void emit_store(struct tr *t, struct ex *x, uint32_t o)
{
	const struct insn *in = &t->in[o];
	const uint8_t *m = t->code + o + 1;
	int i = x->s.st[0], free = !x->live[o + in->len];
	const struct node *n = &x->node[i];
	int made = from_two(x, i);
	if (in->kind == K_ST && in->trunc && ((n->cls > C_EXACT && n->kind != N_F64) || made)) { bad(t, "64-bit store at another rounding", o); return; }
	if (in->kind == K_ST && in->type == F32) {
		if (n->cls == C_FLOAT && !made) {
			int r = take(t, x);
			rr(t, 0x66, 0x5a, r, use(t, x, i));
			rm(t, 0xf3, 0x11, r, m);
			return;
		}
		if (free && n->cls <= C_ONCE) {
			int v = use(t, x, i), r = take(t, x);
			rr(t, 0x66, 0x5a, r, v);
			rr(t, 0, 0x2e, r, r);
			struct cold *c = new_cold(t, x, o, i, -1);
			jump_cold(t, c, JP);
			rm(t, 0xf3, 0x11, r, m);
			come_back(t, x, c);
			return;
		}
		if (free) {
			int lo, hi, v = use(t, x, i), z = take(t, x);
			struct cold *c = new_cold(t, x, o, i, -1);
			ends(t, x, i, &lo, &hi);
			rr(t, 0x66, 0x5a, lo, lo);
			rr(t, 0x66, 0x5a, hi, hi);
			rr(t, 0, 0x2e, lo, hi);
			jump_cold(t, c, JNE), jump_cold(t, c, JP);
			rr(t, 0, 0x57, z, z);
			rr(t, 0, 0x2e, hi, z);
			uint8_t *fine = hop(t, 0x75);			// jne
			ra(t, 0xf2, 0x10, lo, n->cls == C_BOUND ? n->err : EXACT(zero));	// a zero must be one, for its sign
			rr(t, 0x66, 0x2e, lo, z);
			jump_cold(t, c, JNE), jump_cold(t, c, JP);
			rr(t, 0x66, 0x5a, hi, v);
			land(t, fine);
			rm(t, 0xf3, 0x11, hi, m);
			come_back(t, x, c);
			return;
		}
		// the same two without the flags, which are needed later
		struct cold *c = new_cold(t, x, o, i, -1);
		if (n->cls <= C_ONCE) {
			int v = use(t, x, i), r = take(t, x), k = take(t, x);
			rr(t, 0x66, 0x5a, r, v);
			mov(t, k, r);
			rr(t, 0xf3, 0xc2, k, k); b1(t, 3);	// cmpunordss
			check_mask(t, c, k);
			rm(t, 0xf3, 0x11, r, m);
			come_back(t, x, c);
			return;
		}
		int lo, hi, z = take(t, x);
		ends(t, x, i, &lo, &hi);
		rr(t, 0x66, 0x5a, lo, lo);
		rr(t, 0x66, 0x5a, hi, hi);
		rr(t, 0, 0x57, z, z);
		rr(t, 0xf3, 0xc2, z, hi); b1(t, 0);		// a zero ...
		int d = take(t, x);
		ra(t, 0xf2, 0x10, d, n->err);
		ra(t, 0xf2, 0xc2, d, EXACT(zero)); b1(t, 4);	// ... that is not certain
		rr(t, 0, 0x54, z, d);
		rr(t, 0xf3, 0xc2, lo, hi); b1(t, 4);		// or two different ends
		rr(t, 0, 0x56, lo, z);
		check_mask(t, c, lo);
		rr(t, 0x66, 0x5a, hi, use(t, x, i));		// a certain zero has its sign here
		rm(t, 0xf3, 0x11, hi, m);
		come_back(t, x, c);
		return;
	} else if (in->kind == K_ST) {
		if (n->cls <= C_EXACT && !made) { rm(t, 0xf2, 0x11, use(t, x, i), m); return; }
		if (n->kind == N_F64) {			// the double as it was read; a signaling NaN becomes quiet
			int r = take(t, x);
			ra(t, 0xf2, 0x10, r, n->slot);
			ra(t, 0xf2, 0x59, r, EXACT(one));
			rm(t, 0xf2, 0x11, r, m);
			return;
		}
		if (free && pairable(x, i)) {		// a bound never tells
			struct cold *c = new_cold(t, x, o, i, -1);
			b1(t, 0xe9); c->at[c->n++] = H2G(t->p); b4(t, 0);
			come_back(t, x, c);
			return;
		}
	} else if (in->kind == K_STI && in->type == I32) {
		int cvt = in->trunc ? 0x66 : 0xf2;	// cvttpd2dq, cvtpd2dq
		if (n->cls <= C_EXACT) {
			int v = use(t, x, i), r = take(t, x);
			rr(t, cvt, 0xe6, r, v);
			rm(t, 0x66, 0x7e, r, m);
			return;
		}
		if (free) {
			int lo, hi;
			struct cold *c = new_cold(t, x, o, i, -1);
			ends(t, x, i, &lo, &hi);
			int a = take(t, x), b = take(t, x);
			rr(t, cvt, 0xe6, a, lo);
			rr(t, cvt, 0xe6, b, hi);
			rr(t, 0x66, 0x2e, lo, hi);		// NaN?
			jump_cold(t, c, JP);
			rr(t, 0xf3, 0xe6, lo, a);
			rr(t, 0xf3, 0xe6, hi, b);
			rr(t, 0x66, 0x2e, lo, hi);
			jump_cold(t, c, JNE);
			ra(t, 0x66, 0x2e, lo, EXACT(lowest));	// what both ends give when they are too large, even on opposite sides
			jump_cold(t, c, JE);
			rm(t, 0x66, 0x7e, a, m);
			come_back(t, x, c);
			return;
		}
	}
	count_x87(t, o, STORED, n->weight + 1, free);
	x->free = free;
	build(t, x, i);
	x87_store(t, in, m);
}

static void emit_compare(struct tr *t, struct ex *x, uint32_t o)
{
	int a = x->s.st[0], b = x->s.st[t->in[o].i];
	const struct node *na = &x->node[a], *nb = &x->node[b];
	if (na->cls <= C_EXACT && nb->cls <= C_EXACT) {
		int va = use(t, x, a);
		rr(t, 0x66, 0x2e, va, use(t, x, b));
		return;
	}
	struct cold *c = new_cold(t, x, o, a, b);
	int va = use(t, x, a), vb = use(t, x, b), d = take(t, x), e = take(t, x), first = 1;
	add_error(t, x, a, e, &first);
	add_error(t, x, b, e, &first);
	mov(t, d, va);
	rr(t, 0x66, 0x5c, d, vb);
	ra(t, 0x66, 0x54, d, EXACT(mag));
	rr(t, 0x66, 0x2e, d, e);
	jump_cold(t, c, JP);			// a NaN here may only say that the value is not known
	uint8_t *fine = hop(t, 0x77);		// ja
	ra(t, 0x66, 0x2e, e, EXACT(zero));	// or exactly known
	jump_cold(t, c, JNE), jump_cold(t, c, JP);
	land(t, fine);
	rr(t, 0x66, 0x2e, va, vb);
	come_back(t, x, c);
}

// ---- a second opinion ------------------------------------------------------------------
// Before x87 decides, the value is computed once more from its leaves, as a pair of
// doubles h + l (l at most half of h's last bit) that is within e of what x87 has.
// e stays 0 as long as nothing is rounded: h + l is exact then, and if l is 0 it also
// fits x87's 64 bits. So exact ties and equal values, which no bound can tell from
// near ones, are certain here, and nearly all doubles that are stored are. Anything
// rounded is charged 2^-63 of the result, twice what x87 rounds off, and far more than
// the pairs do. The routines take a pair in xmm0..2 and another in xmm3..5, and
// return one in xmm0..2.
enum { P_ADD, P_MUL, P_DIV, P_SQRT, P_RANGE0, P_RANGE3, P_FAR, P_FLOAT, P_DOUBLE, P_COMPARE, PAIR_ROUTINES };
static g32 pair_routine[PAIR_ROUTINES];

// s, a = a + b and what that lost. Changes b, u, v
static void two_sum(struct tr *t, int s, int a, int b, int u, int v)
{
	mov(t, s, a); rr(t, 0x66, 0x58, s, b);
	mov(t, u, s); rr(t, 0x66, 0x5c, u, a);
	mov(t, v, s); rr(t, 0x66, 0x5c, v, u);
	rr(t, 0x66, 0x5c, a, v);
	rr(t, 0x66, 0x5c, b, u);
	rr(t, 0x66, 0x58, a, b);
}
static void two_product(struct tr *t)			// xmm5, xmm6 = xmm0 * xmm3 and what that lost (Dekker). Changes 0, 3, 4, 7
{
	mov(t, 5, 0); rr(t, 0x66, 0x59, 5, 3);
	ra(t, 0xf2, 0x10, 4, EXACT(split)); rr(t, 0x66, 0x59, 4, 0); mov(t, 6, 4); rr(t, 0x66, 0x5c, 6, 0); rr(t, 0x66, 0x5c, 4, 6);
	ra(t, 0xf2, 0x10, 7, EXACT(split)); rr(t, 0x66, 0x59, 7, 3); mov(t, 6, 7); rr(t, 0x66, 0x5c, 6, 3); rr(t, 0x66, 0x5c, 7, 6);
	rr(t, 0x66, 0x5c, 0, 4); rr(t, 0x66, 0x5c, 3, 7);
	mov(t, 6, 4); rr(t, 0x66, 0x59, 6, 7); rr(t, 0x66, 0x5c, 6, 5);
	rr(t, 0x66, 0x59, 4, 3); rr(t, 0x66, 0x58, 6, 4);
	rr(t, 0x66, 0x59, 7, 0); rr(t, 0x66, 0x58, 6, 7);
	rr(t, 0x66, 0x59, 0, 3); rr(t, 0x66, 0x58, 6, 0);
}
static void charge(struct tr *t)			// e += |h| 2^-63 unless l and e are 0 and the mask in xmm3 is; return
{
	mov(t, 6, 1); ra(t, 0xf2, 0xc2, 6, EXACT(zero)); b1(t, 4); rr(t, 0x66, 0x56, 3, 6);
	mov(t, 6, 2); ra(t, 0xf2, 0xc2, 6, EXACT(zero)); b1(t, 4); rr(t, 0x66, 0x56, 3, 6);
	mov(t, 7, 0); ra(t, 0x66, 0x54, 7, EXACT(mag)); ra(t, 0xf2, 0x59, 7, EXACT(eps63)); rr(t, 0x66, 0x54, 7, 3);
	rr(t, 0x66, 0x58, 2, 7);
	b1(t, 0xc3);
}
static void finish_pair(struct tr *t)			// xmm5 + xmm6, with |xmm5| larger; inexact unless xmm1 is 0
{
	mov(t, 3, 1); ra(t, 0xf2, 0xc2, 3, EXACT(zero)); b1(t, 4);
	mov(t, 0, 5); rr(t, 0x66, 0x58, 0, 6);
	mov(t, 7, 0); rr(t, 0x66, 0x5c, 7, 5);
	rr(t, 0x66, 0x5c, 6, 7); mov(t, 1, 6);
	charge(t);
}
static void certain_if(struct tr *t, int mask)		// "above" if the mask is set; return
{
	ra(t, 0, 0x54, mask, EXACT(onef));
	ra(t, 0, 0x2e, mask, EXACT(zero));
	b1(t, 0xc3);
}
static void emit_pairs(void)
{
	struct tr tr = { 0 }, *t = &tr;
	struct ex *x = calloc(1, sizeof *x);
	if (!x) { exact_constants = 0; return; }
	memset(x->s.reg, -1, sizeof x->s.reg);
	t->p = G2H(exact_sqrt + 1024), t->end = G2H(exact_sqrt + 4096);
	const g32 y = EXACT(work), other = y + 16;
	for (int k = 0; k < PAIR_ROUTINES; k++) {
		while (H2G(t->p) & 15) b1(t, 0xcc);
		pair_routine[k] = H2G(t->p);
		switch (k) {
		case P_ADD:
			rr(t, 0x66, 0x58, 2, 5);
			two_sum(t, 5, 0, 3, 6, 7);			// 5, 0
			two_sum(t, 3, 1, 4, 6, 7);			// 3, 1
			ra(t, 0x66, 0x54, 1, EXACT(mag)); rr(t, 0x66, 0x58, 1, 1); rr(t, 0x66, 0x58, 2, 1);
			two_sum(t, 4, 0, 3, 6, 7);			// 4, 0
			ra(t, 0x66, 0x54, 0, EXACT(mag)); rr(t, 0x66, 0x58, 0, 0); rr(t, 0x66, 0x58, 2, 0);
			two_sum(t, 0, 5, 4, 6, 7);
			mov(t, 1, 5); rr(t, 0, 0x57, 3, 3);
			charge(t);
			break;
		case P_MUL:
			mov(t, 6, 0); ra(t, 0x66, 0x54, 6, EXACT(mag)); rr(t, 0x66, 0x59, 6, 5);	// |a| eb + (|b| + eb) ea
			mov(t, 7, 3); ra(t, 0x66, 0x54, 7, EXACT(mag)); rr(t, 0x66, 0x58, 7, 5); rr(t, 0x66, 0x59, 7, 2);
			rr(t, 0x66, 0x58, 6, 7); mov(t, 2, 6);
			rr(t, 0x66, 0x59, 4, 0); rr(t, 0x66, 0x59, 1, 3); rr(t, 0x66, 0x58, 1, 4);
			two_product(t);
			rr(t, 0x66, 0x58, 6, 1);
			finish_pair(t);
			break;
		case P_DIV:
			mov(t, 6, 0); rr(t, 0x66, 0x5e, 6, 3);
			mov(t, 7, 6); ra(t, 0x66, 0x54, 7, EXACT(mag)); rr(t, 0x66, 0x59, 7, 5); rr(t, 0x66, 0x58, 7, 2);	// (ea + |q| eb) / (|b| - eb)
			mov(t, 2, 3); ra(t, 0x66, 0x54, 2, EXACT(mag)); rr(t, 0x66, 0x5c, 2, 5); rr(t, 0x66, 0x5e, 7, 2);
			rr(t, 0, 0x57, 5, 5); rr(t, 0xf2, 0xc2, 5, 2); b1(t, 5); rr(t, 0x66, 0x56, 7, 5); mov(t, 2, 7);		// NaN unless 0 < that
			rr(t, 0x66, 0x59, 4, 6); rr(t, 0x66, 0x5c, 1, 4);
			ra(t, 0xf2, 0x11, 6, y); ra(t, 0xf2, 0x11, 3, other); ra(t, 0xf2, 0x11, 0, y + 32);
			mov(t, 0, 6);
			two_product(t);
			ra(t, 0xf2, 0x10, 0, y + 32); rr(t, 0x66, 0x5c, 0, 5); rr(t, 0x66, 0x5c, 0, 6); rr(t, 0x66, 0x58, 0, 1);
			ra(t, 0xf2, 0x5e, 0, other);
			mov(t, 1, 0); mov(t, 6, 0); ra(t, 0xf2, 0x10, 5, y);
			finish_pair(t);
			break;
		case P_SQRT:
			mov(t, 3, 2); rr(t, 0x66, 0x58, 3, 3); rr(t, 0xf2, 0xc2, 3, 0); b1(t, 6); rr(t, 0x66, 0x56, 2, 3);	// e = NaN unless 2e <= h: x87 may see a negative value
			mov(t, 6, 0); rr(t, 0x66, 0x51, 6, 6);
			mov(t, 7, 6); ra(t, 0xf2, 0x58, 7, EXACT(tiny)); rr(t, 0x66, 0x5e, 2, 7);
			ra(t, 0xf2, 0x11, 6, y); ra(t, 0xf2, 0x11, 0, y + 32);
			mov(t, 0, 6); mov(t, 3, 6);
			two_product(t);
			ra(t, 0xf2, 0x10, 0, y + 32); rr(t, 0x66, 0x5c, 0, 5); rr(t, 0x66, 0x5c, 0, 6); rr(t, 0x66, 0x58, 0, 1);
			ra(t, 0xf2, 0x10, 5, y); mov(t, 7, 5); rr(t, 0x66, 0x58, 7, 7); ra(t, 0xf2, 0x58, 7, EXACT(tiny)); rr(t, 0x66, 0x5e, 0, 7);
			mov(t, 1, 0); mov(t, 6, 0);
			finish_pair(t);
			break;
		case P_RANGE0: x->pin = 1; in_range(t, x, 0); b1(t, 0xc3); break;		// uses 1, 2, 3
		case P_RANGE3: x->pin = 15; in_range(t, x, 3); b1(t, 0xc3); break;		// uses 4, 5, 6
		case P_FAR:		// e = NaN unless h is 0 or in range. Then no product, nor what it lost, underflows
			mov(t, 3, 0); ra(t, 0x66, 0x54, 3, EXACT(mag));
			mov(t, 4, 3); ra(t, 0xf2, 0xc2, 4, EXACT(big)); b1(t, 5);		// not |h| < big
			ra(t, 0xf2, 0x10, 5, EXACT(small)); rr(t, 0xf2, 0xc2, 5, 3); b1(t, 5);	// not small < |h|
			ra(t, 0xf2, 0xc2, 3, EXACT(zero)); b1(t, 4); rr(t, 0x66, 0x54, 5, 3);
			rr(t, 0x66, 0x56, 2, 4); rr(t, 0x66, 0x56, 2, 5);
			b1(t, 0xc3);
			break;
		case P_FLOAT:		// xmm0 = the float, the same at both ends of |l| + e + 2^-52 |h|, or of nothing if that is exact
			ra(t, 0x66, 0x54, 1, EXACT(mag)); rr(t, 0x66, 0x58, 1, 2);
			mov(t, 3, 1); ra(t, 0xf2, 0xc2, 3, EXACT(zero)); b1(t, 4);
			mov(t, 4, 0); ra(t, 0x66, 0x54, 4, EXACT(mag)); ra(t, 0xf2, 0x59, 4, EXACT(eps[1])); rr(t, 0x66, 0x58, 4, 1); rr(t, 0x66, 0x54, 4, 3);
			mov(t, 5, 0); rr(t, 0x66, 0x5c, 5, 4); rr(t, 0x66, 0x58, 0, 4);
			rr(t, 0x66, 0x5a, 5, 5); rr(t, 0x66, 0x5a, 0, 0);
			rr(t, 0xf3, 0xc2, 5, 0); b1(t, 0);
			mov(t, 7, 0); ra(t, 0xf3, 0xc2, 7, EXACT(zero)); b1(t, 4); rr(t, 0, 0x54, 5, 7);	// a zero could have the wrong sign
			certain_if(t, 5);
			break;
		case P_DOUBLE:		// h, if adding or taking away |l| + e leaves it
			ra(t, 0x66, 0x54, 1, EXACT(mag)); rr(t, 0x66, 0x58, 1, 2); ra(t, 0xf2, 0x59, 1, EXACT(outward));
			mov(t, 7, 0); ra(t, 0xf2, 0xc2, 7, EXACT(zero)); b1(t, 4);
			mov(t, 3, 0); rr(t, 0x66, 0x58, 3, 1); rr(t, 0xf2, 0xc2, 3, 0); b1(t, 0); rr(t, 0, 0x54, 7, 3);
			mov(t, 3, 0); rr(t, 0x66, 0x5c, 3, 1); rr(t, 0xf2, 0xc2, 3, 0); b1(t, 0); rr(t, 0, 0x54, 7, 3);
			certain_if(t, 7);
			break;
		case P_COMPARE:		// a difference: exact, or larger than twice |l| + e
			ra(t, 0x66, 0x54, 1, EXACT(mag)); rr(t, 0x66, 0x58, 1, 2);
			mov(t, 3, 1); ra(t, 0xf2, 0xc2, 3, EXACT(zero)); b1(t, 0);
			mov(t, 4, 0); ra(t, 0x66, 0x54, 4, EXACT(mag));
			rr(t, 0x66, 0x58, 1, 1); rr(t, 0xf2, 0xc2, 1, 4); b1(t, 1);
			rr(t, 0, 0x56, 3, 1);
			certain_if(t, 3);
			break;
		}
	}
	if (t->p > t->end || t->fail) exact_constants = 0;
	free(x);
}

static int pairable(const struct ex *x, int i)
{
	const struct node *n = &x->node[i];
	if (n->kind == N_F80 || n->weight > 60) return 0;
	return n->kind < N_OP || (pairable(x, n->a) && (n->kind != N_OP || pairable(x, n->b)));
}
static void call_pair(struct tr *t, int k) { b1(t, 0xe8); rel(t, pair_routine[k]); }
static void pair_leaf(struct tr *t, const struct node *n, int to)	// into xmm0..2 or xmm3..5
{
	if (n->kind == N_LAZY) { ra(t, 0xf2, 0x10, to, n->home); ra(t, 0xf2, 0x10, to + 2, n->err); rr(t, 0, 0x57, to + 1, to + 1); return; }
	if (n->kind == N_ZERO) rr(t, 0, 0x57, to, to);
	else if (n->kind == N_ONE) ra(t, 0xf2, 0x10, to, EXACT(one));
	else if (n->kind == N_F32) { ra(t, 0xf3, 0x10, to, n->slot); rr(t, 0, 0x5a, to, to); }
	else {
		ra(t, 0xf2, 0x10, to, n->slot);
		if (n->cls > C_EXACT) call_pair(t, to ? P_RANGE3 : P_RANGE0);
	}
	rr(t, 0, 0x57, to + 1, to + 1); rr(t, 0, 0x57, to + 2, to + 2);
}
static void pair(struct tr *t, struct ex *x, int i, int depth);
static void pair_operation(struct tr *t, struct ex *x, int op, int a, int b, int depth)
{
	g32 at = x->temp + 32 * (g32)depth;
	pair(t, x, a, depth);
	if (x->node[b].kind < N_OP) pair_leaf(t, &x->node[b], 3);
	else {
		if (depth == 30) { bad(t, "expression too deep", 0); return; }
		for (int k = 0; k < 3; k++) ra(t, 0xf2, 0x11, k, at + 8 * (g32)k);
		pair(t, x, b, depth + 1);
		for (int k = 0; k < 3; k++) { mov(t, 3 + k, k); ra(t, 0xf2, 0x10, k, at + 8 * (g32)k); }
	}
	if (op == SUB) { ra(t, 0x66, 0x57, 3, EXACT(sign)); ra(t, 0x66, 0x57, 4, EXACT(sign)); }
	call_pair(t, op == MUL ? P_MUL : op == DIV ? P_DIV : P_ADD);
}
static void pair(struct tr *t, struct ex *x, int i, int depth)
{
	const struct node *n = &x->node[i];
	if (n->kind < N_OP) { pair_leaf(t, n, 0); return; }
	if (n->kind == N_OP) {
		pair_operation(t, x, n->op, n->a, n->b, depth);
		if (n->far) call_pair(t, P_FAR);
		return;
	}
	pair(t, x, n->a, depth);
	if (n->kind == N_SQRT) { call_pair(t, P_SQRT); return; }
	if (n->kind == N_ABS) {			// the sign of h is that of all
		mov(t, 3, 0); ra(t, 0x66, 0x54, 3, EXACT(sign));
		rr(t, 0x66, 0x57, 0, 3); rr(t, 0x66, 0x57, 1, 3);
	} else { ra(t, 0x66, 0x57, 0, EXACT(sign)); ra(t, 0x66, 0x57, 1, EXACT(sign)); }
}

static void keep(struct tr *t, unsigned live, int back)		// or put back
{
	for (int r = 0; r < 8; r++) if (live >> r & 1) ra(t, 0xf2, back ? 0x10 : 0x11, r, EXACT(keep) + 16 * (g32)r);
}
static void emit_second_opinion(struct tr *t, struct ex *x, const struct cold *c)
{
	const struct insn *in = &t->in[c->o];
	int compare = in->kind == K_COMI;
	if (!c->free || !(compare || in->kind == K_ST) || !pairable(x, c->a) || (compare && !pairable(x, c->b))) return;
	if (compare && x->node[c->a].weight + x->node[c->b].weight > 60) return;
	count_x87(t, c->o, PAIRS, 0, 1);
	keep(t, c->live, 0);
	if (compare) pair_operation(t, x, SUB, c->a, c->b, 0);
	else pair(t, x, c->a, 0);
	call_pair(t, compare ? P_COMPARE : in->type == F32 ? P_FLOAT : P_DOUBLE);
	B(0x0f, 0x86); b4(t, 0);			// jbe to x87
	uint8_t *no = t->p;
	if (compare) ra(t, 0x66, 0x2e, 0, EXACT(zero));
	else rm(t, in->type == F32 ? 0xf3 : 0xf2, 0x11, 0, t->code + c->o + 1);
	keep(t, c->live, 1);
	b1(t, 0xe9); rel(t, c->back);
	patch_rel(H2G(no) - 4, H2G(t->p));
	keep(t, c->live, 1);
}

static void emit_cold(struct tr *t, struct ex *x)
{
	for (int k = 0; k < x->ncold; k++) {
		const struct cold *c = &x->cold[k];
		const struct insn *in = &t->in[c->o];
		if (t->p + 10000 > t->end) { bad(t, "translation too large", c->o); return; }
		for (int j = 0; j < c->n; j++) patch_rel(c->at[j], H2G(t->p));
		emit_second_opinion(t, x, c);
		count_x87(t, c->o, COLD, x->node[c->a].weight + (c->b < 0 ? 0 : x->node[c->b].weight), c->free);
		x->free = c->free;
		if (in->kind == K_COMI) {
			build(t, x, c->b);
			build(t, x, c->a);
			B(0xdf, 0xe9, 0xdd, 0xd8);	// fucompi %st(1); fstp %st(0)
		} else {
			build(t, x, c->a);
			x87_store(t, in, t->code + c->o + 1);
		}
		b1(t, 0xe9); rel(t, c->back);
	}
	x->ncold = 0;
}

// ---- paths -------------------------------------------------------------------------------
// A node may also meet others of its shape, made alike from leaves of the same kinds
static int same_shape(const struct ex *x, int i, int j)
{
	const struct node *a = &x->node[i], *b = &x->node[j];
	if (i == j) return 1;
	if (a->kind != b->kind || a->cls != b->cls || a->op != b->op || a->direct != b->direct || a->kind == N_LAZY) return 0;
	if (a->kind < N_OP) return a->lo >= b->lo && a->hi <= b->hi;
	return same_shape(x, a->a, b->a) && (a->kind != N_OP || same_shape(x, a->b, b->b));
}
static int leaves(const struct ex *x, int i)		// that would have to be copied
{
	const struct node *n = &x->node[i];
	if (n->kind == N_OP) return leaves(x, n->a) + leaves(x, n->b);
	return n->kind > N_OP ? leaves(x, n->a) : n->kind <= N_F80;
}
static int clone(struct tr *t, struct ex *x, int i)
{
	struct node n = x->node[i];
	if (n.kind == N_ZERO || n.kind == N_ONE || n.kind == N_LAZY) return i;
	n.home = n.err = 0;
	if (n.kind >= N_OP) {
		n.a = (int16_t)clone(t, x, n.a);
		if (n.kind == N_OP) n.b = (int16_t)clone(t, x, n.b);
	} else n.slot = slot(t, n.kind == N_F80 ? 16 : 8);
	return new_node(t, x, n);
}
// One half of copying the leaves of i to those of j, past `at`: into it, or out of it
static g32 copy_leaves(struct tr *t, struct ex *x, int i, int j, g32 at, int out)
{
	const struct node *n = &x->node[i], *to = &x->node[j];
	if (n->kind >= N_OP) {
		at = copy_leaves(t, x, n->a, to->a, at, out);
		return n->kind == N_OP ? copy_leaves(t, x, n->b, to->b, at, out) : at;
	}
	if (n->kind > N_F80) return at;
	int prefix = n->kind == N_F32 ? 0xf3 : n->kind == N_F64 ? 0xf2 : 0;	// movss, movsd, movups
	ra(t, prefix, 0x10, 0, out ? at : n->slot);
	ra(t, prefix, 0x11, 0, out ? to->slot : at);
	return at + 16;
}

static int join_node(struct tr *t, struct ex *x, uint32_t o, int i, int cls, int from)	// from: -1, or one with leaves to keep
{
	int shapes = 0;
	for (int k = 0; k < x->njoins; k++) {
		const struct join *j = &x->join[k];
		if (j->o != o || j->i != i || j->shaped != (from >= 0)) continue;
		if (from >= 0 ? same_shape(x, from, j->node) : j->cls == cls) return j->node;
		shapes++;
	}
	if (from >= 0 && shapes == SHAPES) return -1;
	if (x->njoins == MAXLABELS) { bad(t, "too many joins", o); return 0; }
	int n;
	if (from >= 0) {
		n = clone(t, x, from);
		x->node[n].far |= x->node[from].lo < -RANGE || x->node[from].hi > RANGE;
		x->node[n].lo = -RANGE, x->node[n].hi = RANGE;
		x->node[n].home = slot(t, 8);
	} else {
		g32 at = slot(t, 16);
		n = leaf(t, x, cls <= C_EXACT ? N_F64 : N_F80, cls, -RANGE, RANGE, at);
		x->node[n].home = cls <= C_EXACT ? at : slot(t, 8);
	}
	if (cls == C_BOUND) x->node[n].err = slot(t, 8);
	x->join[x->njoins++] = (struct join){ o, i, cls, (int16_t)n, from >= 0 };
	return n;
}
// Writes the whole stack to the slots that belong to instruction o
static void settle(struct tr *t, struct ex *x, uint32_t o)
{
	enum { ENTRY = 32 + 16 * MAXLEAVES };
	struct state *s = &x->s, next = { .n = s->n };
	int to[8], shaped[8];
	x->free = !x->live[o];
	for (int i = 0; i < 8; i++) next.reg[i] = next.homed[i] = -1;
	for (int i = 0; i < s->n; i++) {		// all of it is read before any of it is written
		int k = s->st[i], cls = plain(x, k) ? x->node[k].cls : x->node[k].cls == C_ONCE ? C_ONCE : C_BOUND;
		g32 at = x->temp + ENTRY * (g32)i;
		x->pin = 0;
		to[i] = -1;
		if (x->node[k].kind == N_LAZY) { to[i] = k; continue; }	// it stays where it is
		int v = use(t, x, k);
		if (x->node[k].lo < -RANGE || x->node[k].hi > RANGE) {
			int r = take(t, x);
			mov(t, r, v), in_range(t, x, r), v = r;
			cls = C_BOUND;
		}
		ra(t, 0xf2, 0x11, v, at);
		if (cls == x->node[k].cls && cls > C_EXACT && leaves(x, k) <= MAXLEAVES) to[i] = join_node(t, x, o, i, cls, k);
		shaped[i] = to[i] >= 0;
		if (!shaped[i]) to[i] = join_node(t, x, o, i, cls = cls > C_EXACT ? C_BOUND : cls, -1);
		if (cls == C_BOUND) {
			int e = take(t, x), first = 1;
			add_error(t, x, k, e, &first);
			if (first) rr(t, 0, 0x57, e, e);
			ra(t, 0xf2, 0x11, e, at + 8);
		}
		if (shaped[i]) {
			if (s->reg[0] >= 0) x->pin = 0xfe, take(t, x);		// gives xmm0 away
			copy_leaves(t, x, k, to[i], at + 32, 0);
		} else if (cls == C_BOUND) {
			count_x87(t, o, SETTLED, x->node[k].weight + 1, x->free);
			build(t, x, k);
			B(0xdb, 0x3d); b4(t, at + 16);		// fstpt
		}
	}
	for (int i = 0; i < s->n; i++) {
		const struct node *n = &x->node[to[i]];
		g32 at = x->temp + ENTRY * (g32)i;
		next.st[i] = (int16_t)to[i];
		if (n->kind == N_LAZY) continue;
		if (n->kind >= N_OP) next.homed[i] = next.st[i];
		ra(t, 0xf2, 0x10, 0, at); ra(t, 0xf2, 0x11, 0, n->home);
		if (n->cls == C_BOUND) { ra(t, 0xf2, 0x10, 0, at + 8); ra(t, 0xf2, 0x11, 0, n->err); }
		if (shaped[i]) copy_leaves(t, x, to[i], to[i], at + 32, 1);
		else if (n->cls > C_EXACT) { ra(t, 0, 0x10, 0, at + 16); ra(t, 0, 0x11, 0, n->slot); }		// movups
	}
	for (int i = next.n; i < 8; i++) next.st[i] = -1;
	*s = next;
	x->pin = 0;
}

static int same_state(const struct state *a, const struct state *b)
{
	return a->n == b->n && !memcmp(a->st, b->st, sizeof a->st) && !memcmp(a->reg, b->reg, sizeof a->reg) && !memcmp(a->homed, b->homed, sizeof a->homed);
}
static void later(struct tr *t, struct ex *x, uint32_t o, int absolute, const struct state *s)	// the 4 bytes at p lead to o
{
	if (x->npend == MAXPEND) { bad(t, "too many branches", o); return; }
	x->pend[x->npend++] = (struct pend){ H2G(t->p), o, absolute, *s };
}
static void exact_push(struct tr *t, struct ex *x, int node)
{
	if (x->s.n == 8) { bad(t, "x87 stack overflow", 0); return; }
	memmove(x->s.st + 1, x->s.st, 7 * sizeof *x->s.st);
	x->s.st[0] = (int16_t)node;
	x->s.n++;
}
static int exact_pop(struct ex *x)
{
	int node = x->s.st[0];
	memmove(x->s.st, x->s.st + 1, 7 * sizeof *x->s.st);
	x->s.st[7] = -1;
	x->s.n--;
	return node;
}

static int emit_load(struct tr *t, struct ex *x, int type, const uint8_t *m)	// a new leaf
{
	int r = take(t, x), n;
	g32 at = slot(t, 8);
	if (type == F32) {
		rm(t, 0xf3, 0x10, r, m);
		ra(t, 0xf3, 0x11, r, at);
		rr(t, 0, 0x5a, r, r);
		n = leaf(t, x, N_F32, C_FLOAT, -149, 128, at);
	} else if (type == F64) {
		rm(t, 0xf2, 0x10, r, m);
		ra(t, 0xf2, 0x11, r, at);
		in_range(t, x, r);
		n = leaf(t, x, N_F64, C_BOUND, -RANGE, RANGE, at);
		x->node[n].err = EXACT(zero);
		x->node[n].home = slot(t, 8);		// apart from the slot: this one may be NaN
		ra(t, 0xf2, 0x11, r, x->node[n].home);
	} else {
		load(t, type, r, m);
		ra(t, 0xf2, 0x11, r, at);
		n = leaf(t, x, N_F64, type == I16 ? C_FLOAT : C_EXACT, 0, 32, at);
		x->node[n].home = at;
	}
	hold(x, r, n);
	return n;
}

static void exact_x87(struct tr *t, struct ex *x, uint32_t o)
{
	const struct insn *in = &t->in[o];
	const uint8_t *s = t->code + o, *m = s + 1;
	struct state *st = &x->s;
	int free = !x->live[o + in->len], n;
	if (in->round) { bad(t, "arithmetic at another rounding", o); return; }
	switch (in->kind) {
	case K_LD: exact_push(t, x, emit_load(t, x, in->type, m)); break;
	case K_LDI:
		if (in->type == I64) {
			bn(t, s, in->len);
			exact_push(t, x, from_x87(t, x, o, free));
		} else exact_push(t, x, emit_load(t, x, in->type, m));
		break;
	case K_LDT: bn(t, s, in->len); exact_push(t, x, from_x87(t, x, o, free)); break;
	case K_LDC: exact_push(t, x, leaf(t, x, in->op ? N_ONE : N_ZERO, C_FLOAT, 0, 1, 0)); break;
	case K_LDST: exact_push(t, x, st->st[in->i]); break;
	case K_ST: case K_STI: case K_STT:
		emit_store(t, x, o);
		if (in->pop) exact_pop(x);
		break;
	case K_STST:
		st->st[in->i] = st->st[0];
		if (in->pop) exact_pop(x);
		break;
	case K_AM:
		n = emit_load(t, x, in->type, m);
		st->st[0] = (int16_t)operate(t, x, in->op, st->st[0], n, 1);
		break;
	case K_AST0: st->st[0] = (int16_t)operate(t, x, in->op, st->st[0], st->st[in->i], 0); break;
	case K_ASTI:
		if (in->pop && !in->i) { bad(t, "arithmetic into the popped register", o); break; }
		st->st[in->i] = (int16_t)operate(t, x, in->op, st->st[in->i], st->st[0], 0);
		if (in->pop) exact_pop(x);
		break;
	case K_XCH: { int16_t v = st->st[0]; st->st[0] = st->st[in->i], st->st[in->i] = v; break; }
	case K_CHS: st->st[0] = (int16_t)change(t, x, N_CHS, st->st[0]); break;
	case K_ABS: st->st[0] = (int16_t)change(t, x, N_ABS, st->st[0]); break;
	case K_SQRT: st->st[0] = (int16_t)change(t, x, N_SQRT, st->st[0]); break;
	case K_COMI:
		emit_compare(t, x, o);
		if (in->pop) exact_pop(x);
		break;
	case K_FLDCW: break;
	case K_FNSTCW: bn(t, s, in->len); break;
	}
}

static int lazy_node(struct tr *t, struct ex *x)
{
	if (x->lazy_node) return x->lazy_node - 1;
	int n = leaf(t, x, N_LAZY, C_BOUND, -RANGE, RANGE, 0);
	x->node[n].height = LAZY_HEIGHT, x->node[n].weight = 20;
	x->node[n].home = EXACT(value), x->node[n].err = EXACT(err);
	x->lazy_node = (int16_t)(n + 1);
	return n;
}
static void return_lazily(struct tr *t, struct ex *x, int i)
{
	const struct node *n = &x->node[i];
	if (n->kind == N_LAZY) return;			// passed on
	if (n->height > LAZY_HEIGHT || x->nrecipes == 64) { bad(t, "no room to return lazily", 0); return; }
	int v = use(t, x, i), e = take(t, x), first = 1;
	add_error(t, x, i, e, &first);
	if (first) rr(t, 0, 0x57, e, e);
	if (n->lo < -RANGE || n->hi > RANGE) in_range(t, x, v);
	ra(t, 0xf2, 0x11, v, EXACT(value));
	ra(t, 0xf2, 0x11, e, EXACT(err));
	B(0xc7, 0x05); b4(t, EXACT(recipe));		// movl $code, recipe
	x->recipe[x->nrecipes++] = (struct recipe){ H2G(t->p), (int16_t)i };
	b4(t, 0);
}

static void exact_switch(struct tr *t, struct ex *x, uint32_t o)
{
	if (!t->in[o].known) { bn(t, t->code + o, t->in[o].len); return; }
	g32 table = slot(t, 4 * t->size);
	if (!table) return;
	B(0xff, 0x24, 0x85 | (t->code[o + 1] & 7) << 3);	// jmp *disp(,r,4)
	b4(t, table - 4 * t->fn);
	const g32 trap = H2G(t->p);
	if (x->s.n) b1(t, 0xcc);
	for (uint32_t k = 0; k < t->size; k++) {
		// anywhere else: the original, if its stack is empty too. The check in front rules it out
		*(uint32_t *)G2H(table + 4 * k) = x->s.n ? trap : t->fn + k;
		for (int i = 0; i < t->ntargets; i++) if (t->targets[i].at == o && t->targets[i].to == k) {
			if (x->npend == MAXPEND) { bad(t, "too many branches", o); return; }
			x->pend[x->npend++] = (struct pend){ table + 4 * k, k, 1, x->s };
			break;
		}
	}
}

// Emits the path from instruction o in the state x->s, up to where it leaves or meets another
static g32 emit_path(struct tr *t, struct ex *x, uint32_t o)
{
	g32 start = H2G(t->p);
	const int before = x->nlabels;
	for (int first = 1; !t->fail; first = 0) {
		const struct insn *in = &t->in[o];
		const uint8_t *s = t->code + o;
		if (t->p + 2048 > t->end) { bad(t, "translation too large", o); break; }
		if (first || in->target) {
			int met = 0, settled = 0;
			for (;;) {
				int copies = 0;
				for (int k = 0; k < x->nlabels && !met; k++) {
					if (x->label[k].o != o) continue;
					copies++;
					if (!same_state(&x->label[k].s, &x->s)) continue;
					if (H2G(t->p) == start && x->label[k].at != start) {	// nothing emitted: this path is that code, and so are its labels
						for (int l = before; l < x->nlabels; l++) x->label[l].at = x->label[k].at;
						return x->label[k].at;
					}
					b1(t, 0xe9); rel(t, x->label[k].at);
					met = 1;
				}
				if (met || settled || !x->s.n || copies < COPIES) break;
				settle(t, x, o);
				settled = 1;
			}
			if (met) break;
			if (x->nlabels == MAXLABELS) { bad(t, "too many labels", o); break; }
			x->label[x->nlabels++] = (struct label){ o, H2G(t->p), x->s };
		}
		if (x->s.n != in->depth) { bad(t, "internal: depth mismatch", o); break; }
		int ends_here = 0;
		uint32_t next = o + in->len;
		x->pin = 0;
		switch (in->kind) {
		case K_NOP: break;
		case K_INT: bn(t, s, in->len); break;
		case K_PIC: emit_pic(t, o); break;
		case K_THUNK: b1(t, 0xb8 | in->i); b4(t, t->fn + o + 5); break;
		case K_JCC:
			B(0x0f, 0x80 | in->op);
			if (in->to < t->size) { later(t, x, in->to, 0, &x->s); b4(t, 0); }
			else rel(t, t->fn + in->to);
			break;
		case K_JMP:
			if (in->to < t->size) next = in->to;
			else {
				const struct done *d = find_done(t->fn + in->to, 2);
				b1(t, 0xe9); rel(t, d ? d->inner : t->fn + in->to);
				ends_here = 1;
			}
			break;
		case K_CALL: case K_ICALL: {
			const struct call *call = &t->calls[in->call];
			if (in->kind == K_ICALL) bn(t, s, in->len);
			else {
				const struct done *d = in->to ? find_done(t->fn + in->to, 2) : NULL;
				int lazy = d && d->inner_lazy && call->ret == 1;
				b1(t, 0xe8); rel(t, lazy ? d->inner_lazy : d ? d->inner : t->fn + in->to);
				if (lazy) { exact_push(t, x, lazy_node(t, x)); break; }
			}
			if (call->ret == 2) { b1(t, 0xe9); rel(t, t->fn + next); ends_here = 1; }
			if (call->ret != 1) break;
			const struct insn *after = &t->in[next];
			if ((after->kind == K_ST || after->kind == K_STI) && after->pop && !after->trunc) {	// as it is
				bn(t, t->code + next, after->len);
				next += after->len;
			} else exact_push(t, x, from_x87(t, x, o, 1));
			break;
		}
		case K_IJMP: exact_switch(t, x, o); ends_here = 1; break;
		case K_TRAP: bn(t, s, in->len); ends_here = 1; break;
		case K_RET:
			if (x->s.n && x->lazy) return_lazily(t, x, x->s.st[0]);
			else if (x->s.n) {
				x->free = 1;
				count_x87(t, o, RETURNED, x->node[x->s.st[0]].weight, 1);
				build(t, x, x->s.st[0]);
			}
			bn(t, s, in->len);
			ends_here = 1;
			break;
		case K_CMOV: {		// two paths, unless one value will do for both
			int a = x->s.st[0], b = x->s.st[in->i];
			if (a == b) break;
			if (plain(x, a) && plain(x, b)) {
				int r = take(t, x), va = use(t, x, a), vb = use(t, x, b);
				g32 at = slot(t, 8);
				mov(t, r, va);
				B(in->op, 3);
				rr(t, 0, 0x28, r, vb);
				ra(t, 0xf2, 0x11, r, at);
				int cls = x->node[a].cls > x->node[b].cls ? x->node[a].cls : x->node[b].cls, n = leaf(t, x, N_F64, cls, -RANGE, RANGE, at);
				x->node[n].home = at;
				hold(x, r, n);
				x->s.st[0] = (int16_t)n;
				break;
			}
			B(0x0f, in->op + 0x10);
			later(t, x, next, 0, &x->s);
			b4(t, 0);
			x->s.st[0] = (int16_t)b;
			break;
		}
		default: exact_x87(t, x, o);
		}
		if (t->fail && !t->fail_at) t->fail_at = o;
		tidy(x);
		if (ends_here) break;
		o = next;
	}
	return start;
}

static void empty_state(struct state *s)
{
	*s = (struct state){ 0 };
	for (int i = 0; i < 8; i++) s->st[i] = s->reg[i] = s->homed[i] = -1;
}

static void exact_body(struct tr *t, struct ex *x, const uint32_t *entries, int nentries, g32 *at)
{
	empty_state(&x->s);
	g32 start = emit_path(t, x, 0);
	if (x->lazy) t->inner_lazy = start;
	else t->inner = start;
	for (int i = -1; !t->fail; i++) {
		if (i >= 0 && i < nentries) {
			empty_state(&x->s);
			at[i] = emit_path(t, x, entries[i]);
		}
		while (x->npend && !t->fail) {
			struct pend p = x->pend[--x->npend];
			x->s = p.s;
			g32 to = emit_path(t, x, p.o);
			if (p.absolute) memcpy(G2H(p.at), &to, 4);
			else patch_rel(p.at, to);
		}
		if (i >= nentries - 1) break;
	}
	if (!t->fail) emit_cold(t, x);
	for (int i = 0; i < x->nrecipes && !t->fail; i++) {
		if (t->p + 1024 > t->end) { bad(t, "translation too large", 0); break; }
		g32 code = H2G(t->p);
		memcpy(G2H(x->recipe[i].at), &code, 4);
		x->free = 1;
		build(t, x, x->recipe[i].node);
		b1(t, 0xc3);
	}
}

// Another variant for calls from other copies, if every way out returns a float
static void exact_lazy(struct tr *t, struct ex *x)
{
	int floats = 0;
	for (uint32_t o = 0; o < t->size; o++) {
		const struct insn *in = &t->in[o];
		if (!in->reached) continue;
		if (in->kind == K_RET && !in->depth) return;
		floats |= in->kind == K_RET;
		if ((in->kind == K_JMP || in->kind == K_JCC) && in->to >= t->size) return;
		if (in->kind == K_IJMP && !in->known) return;
		if (in->call >= 0 && t->calls[in->call].ret == 2) return;
	}
	if (!floats) return;
	uint8_t *end = t->p;
	x->nnodes = x->nlabels = x->njoins = x->npend = x->ncold = x->lazy_node = 0;
	x->lazy = 1;
	exact_body(t, x, NULL, 0, NULL);
	if (t->fail) t->fail = NULL, t->fail_at = 0, t->p = end, t->inner_lazy = 0;	// it does without
}

int x87sse_translate_exact(g32 fn, uint32_t size, const uint32_t *entries, int nentries, g32 *at, struct x87sse_result *r)
{
	*r = (struct x87sse_result){ 0 };
	struct tr t = { .fn = fn, .size = size, .code = G2H(fn), .extended = 1, .exact = 1 };
	struct ex x = { 0 };
	int ok = 0;
	if (size < 5 || size > MAXSIZE) { bad(&t, "too small or too large", 0); goto out; }
	if (t.code[0] == 0xe9) { bad(&t, "starts with a jump (already hooked?)", 0); goto out; }
	t.in = calloc(size + 32, sizeof *t.in);
	t.why = calloc(size + 32, sizeof *t.why);
	x.live = calloc(size + 32, 1);
	x.node = calloc(MAXNODES, sizeof *x.node);
	x.label = calloc(MAXLABELS, sizeof *x.label);
	x.pend = calloc(MAXPEND, sizeof *x.pend);
	x.cold = calloc(MAXCOLD, sizeof *x.cold);
	x.join = calloc(MAXLABELS, sizeof *x.join);
	if (!t.in || !t.why || !x.live || !x.node || !x.label || !x.pend || !x.cold || !x.join || !exact_begin()) { bad(&t, "out of memory", 0); goto out; }
	t.roots = entries, t.nroots = nentries;
	if (!decode_all(&t) || !solve_depth(&t) || !check_layout(&t) || !track_cw(&t)) goto out;
	for (uint32_t o = 0; o < size; o++) if (t.in[o].reached) r->insns++, r->x87 += t.in[o].kind >= K_X87;
	if (!r->x87) { bad(&t, "no x87 instructions", 0); goto out; }
	find_flags(&t, &x);
	x.temp = slot(&t, 8 * (32 + 16 * MAXLEAVES));
	uint32_t cap = 640 * size + 0x10000;
	g32 code = arena_reserve(cap);
	if (!code || t.fail) { bad(&t, "no low memory", 0); goto out; }
	t.base = t.p = G2H(code);
	t.end = t.p + cap;
	g32 entry = emit_guard(&t);
	exact_body(&t, &x, entries, nentries, at);
	if (t.fail) goto out;
	emit_guard_slow(&t, entry);
	uint32_t checks = x.uncertain;
	if (!t.fail) exact_lazy(&t, &x);
	if (t.fail || t.p > t.end) { bad(&t, "translation too large", 0); goto out; }
	if (!add_done(&t, entry, 2)) goto out;
	r->entry = entry;
	r->bytes = (uint32_t)(t.p - t.base);
	r->checks = checks;
	arena = (H2G(t.p) + 15) & ~15u;
	ok = 1;
out:
	if (!ok) r->fail = t.fail, r->fail_at = fn + t.fail_at;
	free(t.in); free(t.why); free(x.live); free(x.node); free(x.label); free(x.pend); free(x.cold); free(x.join);
	return ok;
}
