// Native replacements for the Counter-Strike 1.6 client's skeletal animation math.
//
// The client is built with x87 floating point, which Rosetta emulates at roughly
// 20 ns per instruction, so a player model's bone setup costs about 1 ms. These
// leaf functions (Half-Life SDK mathlib and StudioModelRenderer) are pure, so
// each runs on the host with SSE for about the price of one bridge crossing.
// The rotation and blending loops run for the entire model in one crossing.
// MAC32_CLIENT_MATH=0 disables the patch; MAC32_CLIENT_MATH_VERIFY=1 runs the
// original guest code too, keeps its results and reports any native mismatch.
#include "../src/patches.h"
#include <math.h>
#include <string.h>
#include <sys/mman.h>
#include <pthread.h>

enum { MAX_BONES = 128 };

static inline float fl(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }

struct sdk_fn {
	const char *symbol;
	unsigned prologue;			// bytes copied for the original; 0 means the call/pop PIC form
	unsigned nargs;
	void (*native)(uint32_t *args);
	void (*outputs)(uint32_t *args, float **a, unsigned *na, float **b, unsigned *nb);
	g32 original;
	uint64_t calls, mismatches;
	struct hfn entry;
};

// ---- mathlib ----------------------------------------------------------------

// QuaternionSlerp's work comes in two parts: what the two poses alone decide,
struct turn { double omega, sinom; enum { SINES, STRAIGHT, OPPOSITE } kind; };
static struct turn turn_between(const float *p, float *q)	// flips q when needed
{
	double a = 0, b = 0;
	for (int i = 0; i < 4; i++) {
		double d = (double)p[i] - q[i], s = (double)p[i] + q[i];
		a += d * d;
		b += s * s;
		// The game stores this sum as a float here, which decides the
		// direction when the poses are half a turn apart.
		if (i == 2) b = (float)b;
	}
	if (a > b) for (int i = 0; i < 4; i++) q[i] = -q[i];
	double cosom = (double)p[0] * q[0] + (double)p[1] * q[1] + (double)p[2] * q[2] + (double)p[3] * q[3];
	if (!(1.0 + cosom > 0.00000001)) return (struct turn){ .kind = OPPOSITE };
	if (!(1.0 - cosom > 0.00000001)) return (struct turn){ .kind = STRAIGHT };
	double omega = acos(cosom);
	return (struct turn){ omega, sin(omega), SINES };
}
// and how far from one to the other.
static void turn_by(const struct turn *turn, const float *p, const float *q, float t, float *qt)
{
	double sclp, sclq;
	if (turn->kind != OPPOSITE) {
		if (turn->kind == SINES) {
			sclp = sin((1.0 - t) * turn->omega) / turn->sinom;
			sclq = sin(t * turn->omega) / turn->sinom;
		} else {
			sclp = 1.0 - t;
			sclq = t;
		}
		for (int i = 0; i < 4; i++) qt[i] = (float)(sclp * p[i] + sclq * q[i]);
	} else {
		float r[4] = { -q[1], q[0], -q[3], q[2] };
		sclp = sin((1.0 - t) * (0.5 * M_PI));
		sclq = sin(t * (0.5 * M_PI));
		qt[0] = r[0]; qt[1] = r[1]; qt[2] = r[2]; qt[3] = r[3];
		for (int i = 0; i < 3; i++) qt[i] = (float)(sclp * p[i] + sclq * r[i]);
	}
}
// QuaternionSlerp(float *p, float *q, float t, float *qt); flips q in place when needed
static void slerp_math(const float *p, float *q, float t, float *qt)
{
	struct turn turn = turn_between(p, q);
	turn_by(&turn, p, q, t, qt);
}
static void quaternion_slerp(uint32_t *args)
{
	slerp_math(G2H(args[0]), G2H(args[1]), fl(args[2]), G2H(args[3]));
}
static void slerp_outputs(uint32_t *args, float **a, unsigned *na, float **b, unsigned *nb)
{
	*a = G2H(args[3]); *na = 4; *b = G2H(args[1]); *nb = 4;
}

static void angle_quaternion_math(const float *angles, float *quaternion)
{
	double angle = angles[2] * 0.5, sy = sin(angle), cy = cos(angle);
	angle = angles[1] * 0.5; double sp = sin(angle), cp = cos(angle);
	angle = angles[0] * 0.5; double sr = sin(angle), cr = cos(angle);
	quaternion[0] = (float)(sr * cp * cy - cr * sp * sy);
	quaternion[1] = (float)(cr * sp * cy + sr * cp * sy);
	quaternion[2] = (float)(cr * cp * sy - sr * sp * cy);
	quaternion[3] = (float)(cr * cp * cy + sr * sp * sy);
}
static void angle_quaternion(uint32_t *args) { angle_quaternion_math(G2H(args[0]), G2H(args[1])); }
static void angle_quaternion_outputs(uint32_t *args, float **a, unsigned *na, float **b, unsigned *nb)
{
	*a = G2H(args[1]); *na = 4; *b = NULL; *nb = 0;
}

static void quaternion_matrix(uint32_t *args)
{
	const float *q = G2H(args[0]);
	float (*m)[4] = G2H(args[1]);
	double x = q[0], y = q[1], z = q[2], w = q[3];
	m[0][0] = (float)(1.0 - 2.0 * y * y - 2.0 * z * z);
	m[1][0] = (float)(2.0 * x * y + 2.0 * w * z);
	m[2][0] = (float)(2.0 * x * z - 2.0 * w * y);
	m[0][1] = (float)(2.0 * x * y - 2.0 * w * z);
	m[1][1] = (float)(1.0 - 2.0 * x * x - 2.0 * z * z);
	m[2][1] = (float)(2.0 * y * z + 2.0 * w * x);
	m[0][2] = (float)(2.0 * x * z + 2.0 * w * y);
	m[1][2] = (float)(2.0 * y * z - 2.0 * w * x);
	m[2][2] = (float)(1.0 - 2.0 * x * x - 2.0 * y * y);
}
static void matrix_outputs(uint32_t *args, float **a, unsigned *na, float **b, unsigned *nb)
{
	*a = G2H(args[1]); *na = 12; *b = NULL; *nb = 0;
}

static void angle_matrix(uint32_t *args)
{
	const float *angles = G2H(args[0]);
	float (*m)[4] = G2H(args[1]);
	const double k = M_PI * 2 / 360;
	double angle = angles[1] * k, sy = sin(angle), cy = cos(angle);
	angle = angles[0] * k; double sp = sin(angle), cp = cos(angle);
	angle = angles[2] * k; double sr = sin(angle), cr = cos(angle);
	m[0][0] = (float)(cp * cy);
	m[1][0] = (float)(cp * sy);
	m[2][0] = (float)-sp;
	m[0][1] = (float)(sr * sp * cy + cr * -sy);
	m[1][1] = (float)(sr * sp * sy + cr * cy);
	m[2][1] = (float)(sr * cp);
	m[0][2] = (float)(cr * sp * cy + -sr * -sy);
	m[1][2] = (float)(cr * sp * sy + -sr * cy);
	m[2][2] = (float)(cr * cp);
	m[0][3] = 0; m[1][3] = 0; m[2][3] = 0;
}

static void concat_transforms(uint32_t *args)
{
	const float (*a)[4] = G2H(args[0]), (*b)[4] = G2H(args[1]);
	float (*out)[4] = G2H(args[2]), t[3][4];
	for (int i = 0; i < 3; i++) {
		for (int j = 0; j < 3; j++)
			t[i][j] = (float)((double)a[i][0] * b[0][j] + (double)a[i][1] * b[1][j] + (double)a[i][2] * b[2][j]);
		t[i][3] = (float)((double)a[i][0] * b[0][3] + (double)a[i][1] * b[1][3] + (double)a[i][2] * b[2][3] + a[i][3]);
	}
	memcpy(out, t, sizeof t);
}
static void concat_outputs(uint32_t *args, float **a, unsigned *na, float **b, unsigned *nb)
{
	*a = G2H(args[2]); *na = 12; *b = NULL; *nb = 0;
}

// ---- StudioModelRenderer ----------------------------------------------------

struct bone { char name[32]; int parent, flags, controller[6]; float value[6], scale[6]; };
union animvalue { struct { uint8_t valid, total; } num; int16_t value; };

// Walk the run-length encoded track for `frame` to the span that holds it.
static const union animvalue *span_for(const union animvalue *track, int *frame)
{
	int k = *frame;
	if (track->num.total < track->num.valid) k = 0;
	while (track->num.total <= k) {
		k -= track->num.total;
		track += track->num.valid + 1;
		if (track->num.total < track->num.valid) k = 0;
	}
	*frame = k;
	return track;
}

// A bone goes from one frame of its animation to the next, and those change 10 to 30
// times a second, not with every picture. So keep what the two frames' angles come to.
// An entry counts only for the very same angles, so where it is kept does not matter.
struct pose { float from[3], to[3], q1[4], q2[4]; struct turn turn; int filled; };
enum { POSES = 16384 };
static struct pose poses[POSES];	// for the main thread, which draws

static void fill_pose(struct pose *pose, const float *from, const float *to)
{
	memcpy(pose->from, from, sizeof pose->from), memcpy(pose->to, to, sizeof pose->to);
	angle_quaternion_math(from, pose->q1);
	angle_quaternion_math(to, pose->q2);
	pose->turn = turn_between(pose->q1, pose->q2);
	pose->filled = 1;
}

// StudioCalcBoneQuaterion(this, frame, s, pbone, panim, adj, q)
static void calc_bone_quaternion(uint32_t *args)
{
	int frame = (int)args[1];
	float s = fl(args[2]);
	const struct bone *bone = G2H(args[3]);
	const uint8_t *anim = G2H(args[4]);
	const float *adj = G2H(args[5]);
	float *q = G2H(args[6]), angle1[3], angle2[3];
	const uint16_t *offset = (const uint16_t *)anim;
	for (int j = 0; j < 3; j++) {
		if (offset[j + 3] == 0) {
			angle1[j] = angle2[j] = bone->value[j + 3];
		} else {
			int k = frame;
			const union animvalue *v = span_for((const union animvalue *)(anim + offset[j + 3]), &k);
			float a1, a2;
			if (v->num.valid > k) {
				a1 = v[k + 1].value;
				if (v->num.valid > k + 1) a2 = v[k + 2].value;
				else if (v->num.total > k + 1) a2 = a1;
				else a2 = v[v->num.valid + 2].value;
			} else {
				a1 = v[v->num.valid].value;
				if (v->num.total > k + 1) a2 = a1;
				else a2 = v[v->num.valid + 2].value;
			}
			angle1[j] = (float)(bone->value[j + 3] + (double)a1 * bone->scale[j + 3]);
			angle2[j] = (float)(bone->value[j + 3] + (double)a2 * bone->scale[j + 3]);
		}
		if (bone->controller[j + 3] != -1) {
			angle1[j] += adj[bone->controller[j + 3]];
			angle2[j] += adj[bone->controller[j + 3]];
		}
	}
	if (angle1[0] != angle2[0] || angle1[1] != angle2[1] || angle1[2] != angle2[2]) {
		// neighbouring bones are 12 bytes apart
		struct pose other, *pose = pthread_main_np() ? &poses[(args[4] / 12 + (uint32_t)frame * 1237) % POSES] : &other;
		if (pose == &other || !pose->filled || memcmp(pose->from, angle1, sizeof angle1) || memcmp(pose->to, angle2, sizeof angle2))
			fill_pose(pose, angle1, angle2);
		turn_by(&pose->turn, pose->q1, pose->q2, s, q);
	} else {
		angle_quaternion_math(angle1, q);
	}
}
static void bone_quaternion_outputs(uint32_t *args, float **a, unsigned *na, float **b, unsigned *nb)
{
	*a = G2H(args[6]); *na = 4; *b = NULL; *nb = 0;
}

// StudioCalcBonePosition(this, frame, s, pbone, panim, adj, pos)
static void calc_bone_position(uint32_t *args)
{
	int frame = (int)args[1];
	double s = fl(args[2]);
	const struct bone *bone = G2H(args[3]);
	const uint8_t *anim = G2H(args[4]);
	const float *adj = args[5] ? G2H(args[5]) : NULL;
	float *pos = G2H(args[6]);
	const uint16_t *offset = (const uint16_t *)anim;
	for (int j = 0; j < 3; j++) {
		pos[j] = bone->value[j];
		if (offset[j]) {
			int k = frame;
			const union animvalue *v = span_for((const union animvalue *)(anim + offset[j]), &k);
			double add;
			if (v->num.valid > k) {
				if (v->num.valid > k + 1) add = (v[k + 1].value * (1.0 - s) + s * v[k + 2].value) * bone->scale[j];
				else add = v[k + 1].value * (double)bone->scale[j];
			} else if (v->num.total <= k + 1) {
				add = (v[v->num.valid].value * (1.0 - s) + s * v[v->num.valid + 2].value) * bone->scale[j];
			} else {
				add = v[v->num.valid].value * (double)bone->scale[j];
			}
			pos[j] = (float)(pos[j] + add);
		}
		if (bone->controller[j] != -1 && adj) pos[j] += adj[bone->controller[j]];
	}
}
static void bone_position_outputs(uint32_t *args, float **a, unsigned *na, float **b, unsigned *nb)
{
	*a = G2H(args[6]); *na = 3; *b = NULL; *nb = 0;
}

// StudioSlerpBones(this, q1, pos1, q2, pos2, s): blends the second pose into the first
static unsigned bone_count(uint32_t *args)
{
	const uint32_t *renderer = G2H(args[0]);
	const int *header = G2H(renderer[0x40 / 4]);
	return header[0x8c / 4] > 0 ? (unsigned)header[0x8c / 4] : 0;
}
static void slerp_bones(uint32_t *args)
{
	unsigned count = bone_count(args);
	float (*q1)[4] = G2H(args[1]), (*pos1)[3] = G2H(args[2]);
	float (*q2)[4] = G2H(args[3]), (*pos2)[3] = G2H(args[4]);
	float s = fl(args[5]);
	if (s < 0) s = 0;
	else if (!(s < 1)) s = 1;
	float s1 = (float)(1.0 - s);
	for (unsigned i = 0; i < count; i++) {
		float q[4];
		slerp_math(q1[i], q2[i], s, q);
		memcpy(q1[i], q, sizeof q);
		for (int j = 0; j < 3; j++) pos1[i][j] = (float)((double)s1 * pos1[i][j] + (double)s * pos2[i][j]);
	}
}
static void slerp_bones_outputs(uint32_t *args, float **a, unsigned *na, float **b, unsigned *nb)
{
	unsigned count = bone_count(args);
	if (count > MAX_BONES) count = MAX_BONES;
	*a = G2H(args[1]); *na = 4 * count; *b = G2H(args[2]); *nb = 3 * count;
}

// ---- patch machinery ------------------------------------------------------------

#define FN(sym, pro, n, nat, out) { .symbol = sym, .prologue = pro, .nargs = n, .native = nat, .outputs = out }
static const char bone_quaternion_symbol[] =
	"__ZN20CStudioModelRenderer23StudioCalcBoneQuaterionEifP13mstudiobone_tP13mstudioanim_tPfS4_";
static const char bone_position_symbol[] =
	"__ZN20CStudioModelRenderer22StudioCalcBonePositionEifP13mstudiobone_tP13mstudioanim_tPfS4_";
static struct sdk_fn fns[] = {
	FN("__Z15QuaternionSlerpPfS_fS_", 5, 4, quaternion_slerp, slerp_outputs),
	FN("__Z15AngleQuaternionPfS_", 5, 2, angle_quaternion, angle_quaternion_outputs),
	FN("__Z16QuaternionMatrixPfPA4_f", 0, 2, quaternion_matrix, matrix_outputs),
	FN("__Z11AngleMatrixPKfPA4_f", 5, 2, angle_matrix, matrix_outputs),
	FN("__Z16ConcatTransformsPA4_fS0_S0_", 8, 3, concat_transforms, concat_outputs),
	FN(bone_quaternion_symbol, 5, 7, calc_bone_quaternion, bone_quaternion_outputs),
	FN(bone_position_symbol, 7, 7, calc_bone_position, bone_position_outputs),
	FN("__ZN20CStudioModelRenderer16StudioSlerpBonesEPA4_fPA3_fS1_S3_f", 6, 6, slerp_bones, slerp_bones_outputs),
};
enum { NFNS = sizeof fns / sizeof fns[0] };
static int verify;

#if defined(__x86_64__)
_Static_assert(sizeof(struct bone) == 112, "client bone stride");

static void rotation_bones(uint32_t *args, struct hres *r)
{
	(void)r;
	uint32_t bone_args[7];
	memcpy(bone_args, args, sizeof bone_args);
	g32 position = args[7];
	unsigned count = args[8];
	for (unsigned i = 0; i < count; ++i) {
		g32 quaternion = bone_args[6];
		calc_bone_quaternion(bone_args);
		bone_args[6] = position;
		calc_bone_position(bone_args);
		bone_args[3] += sizeof(struct bone);
		bone_args[4] += 12;
		bone_args[6] = quaternion + 16;
		position += 12;
	}
}

extern const uint8_t rotation_start[], rotation_end[], rotation_q_target[],
                     rotation_p_target[], rotation_call[], rotation_tail[],
                     rotation_resume[];

__asm__(
	".text\n.code32\n"
	"_rotation_start:\n"
	"cmpl $0, -0x58(%ebp)\n"
	"jne 1f\n"
	"movl (%ecx), %esi\n"
	".byte 0x81, 0x7e, 0x40\n"
	"_rotation_q_target: .long 0\n"
	"jne 1f\n"
	".byte 0x81, 0x7e, 0x44\n"
	"_rotation_p_target: .long 0\n"
	"jne 1f\n"
	"movl 0x40(%ecx), %esi\n"
	"movl 0x8c(%esi), %esi\n"
	"testl %esi, %esi\n"
	"jle 1f\n"
	"cmpl $128, %esi\n"
	"ja 1f\n"

	// Assemble the first pair of leaf arguments and the bone count.
	"subl $48, %esp\n"
	"movl %ecx, (%esp)\n"
	"movl -0x68(%ebp), %ecx\n"
	"movl %ecx, 4(%esp)\n"
	"fldl -0x50(%ebp)\n"
	"fstl -0x50(%ebp)\n"
	"fstps 8(%esp)\n"
	"movl %edx, 12(%esp)\n"
	"movl %eax, 16(%esp)\n"
	"leal -0x30(%ebp), %edx\n"
	"movl %edx, 20(%esp)\n"
	"movl %edi, 24(%esp)\n"
	"movl -0x5c(%ebp), %edx\n"
	"movl %edx, 28(%esp)\n"
	"movl %esi, 32(%esp)\n"
	".byte 0xe8\n"
	"_rotation_call: .long 0\n"

	// Recreate the last position call's scratch and use the original loop tail.
	"movl (%esp), %edi\n"
	"movl (%edi), %eax\n"
	"movl %eax, -0x64(%ebp)\n"
	"movl 32(%esp), %ebx\n"
	"decl %ebx\n"
	"movl %ebx, -0x58(%ebp)\n"
	"imull $112, %ebx, %edx\n"
	"addl 12(%esp), %edx\n"
	"movl %edx, -0x54(%ebp)\n"
	"movl %ebx, %eax\n"
	"shll $4, %eax\n"
	"addl 24(%esp), %eax\n"
	"movl %eax, -0x60(%ebp)\n"
	"imull $12, %ebx, %eax\n"
	"movl 28(%esp), %ecx\n"
	"addl %eax, %ecx\n"
	"movl %ecx, -0x5c(%ebp)\n"
	"movl %ecx, 72(%esp)\n"
	"movl 16(%esp), %esi\n"
	"addl %eax, %esi\n"
	"movl %esi, 64(%esp)\n"
	"movl %edi, 48(%esp)\n"
	"movl 4(%esp), %eax\n"
	"movl %eax, 52(%esp)\n"
	"movl 8(%esp), %eax\n"
	"movl %eax, 56(%esp)\n"
	"movl %edx, 60(%esp)\n"
	"movl 20(%esp), %eax\n"
	"movl %eax, 68(%esp)\n"
	"addl $48, %esp\n"
	".byte 0xe9\n"
	"_rotation_tail: .long 0\n"

	"1: movl %edi, -0x60(%ebp)\n"
	"movl %edx, -0x54(%ebp)\n"
	".byte 0xe9\n"
	"_rotation_resume: .long 0\n"
	"_rotation_end:\n.code64\n");

static size_t rotation_offset(const uint8_t *label)
{
	return (uintptr_t)label - (uintptr_t)rotation_start;
}

static void rotation_word(g32 at, uint32_t word)
{
	memcpy(G2H(at), &word, sizeof word);
}

static void rotation_relative(g32 at, g32 target)
{
	rotation_word(at, target - (at + 4));
}

static const char matrix_setup_symbol[] = "__ZN24CGameStudioModelRenderer16StudioSetupBonesEv";
#if defined(MAC32_CLIENT_CHILD_MATRIX_TEST)
static g32 child_quaternion_leaf, child_concat_leaf;
#endif

static void matrix_translation(g32 position, g32 matrix)
{
	__asm__ volatile(
		"flds 0(%0)\n\tfstps 12(%1)\n\t"
		"flds 4(%0)\n\tfstps 28(%1)\n\t"
		"flds 8(%0)\n\tfstps 44(%1)"
		: : "r"(G2H(position)), "r"(G2H(matrix)) : "st", "memory");
}

static void child_matrices(uint32_t *args, struct hres *r)
{
	g32 quaternion = args[0], position = args[1], parent_slot = args[2], matrix = args[3];
	g32 bones, lights;
	memcpy(&bones, G2H(args[4] + 0x40a4), sizeof bones);
	memcpy(&lights, G2H(args[4] + 0x40a8), sizeof lights);
	unsigned first = args[5], count = args[6];
	unsigned index = first;
	for (; index < count; ++index) {
		int parent;
		memcpy(&parent, G2H(parent_slot), sizeof parent);
		if (parent < 0 || (unsigned)parent >= index) break;
		uint32_t q_args[] = {quaternion, matrix};
		uint32_t bone_args[] = {bones + 48 * parent, matrix, bones + 48 * index};
		uint32_t light_args[] = {lights + 48 * parent, matrix, lights + 48 * index};
		quaternion_matrix(q_args);
		matrix_translation(position, matrix);
		concat_transforms(bone_args);
		concat_transforms(light_args);
#if defined(MAC32_CLIENT_CHILD_MATRIX_TEST)
		{
			static _Thread_local unsigned verified, mismatches;
			uint8_t result[3][48];
			memcpy(result[0], G2H(matrix), 48);
			memcpy(result[1], G2H(bone_args[2]), 48);
			memcpy(result[2], G2H(light_args[2]), 48);
			gcallv(child_quaternion_leaf, 2, q_args, NULL);
			matrix_translation(position, matrix);
			gcallv(child_concat_leaf, 3, bone_args, NULL);
			gcallv(child_concat_leaf, 3, light_args, NULL);
			if (memcmp(result[0], G2H(matrix), 48) ||
			    memcmp(result[1], G2H(bone_args[2]), 48) ||
			    memcmp(result[2], G2H(light_args[2]), 48)) {
				if (mismatches++ < 10)
					fprintf(stderr, "[client-child-matrix] mismatch at child %u\n", index);
			}
			if (++verified == 1 || !(verified % 32768))
				fprintf(stderr, "[client-child-matrix] verified=%u mismatches=%u\n", verified, mismatches);
		}
#endif
		quaternion += 16;
		position += 12;
		parent_slot += sizeof(struct bone);
	}
	r->rax = index - first;
}

extern const uint8_t child_matrix_start[], child_matrix_end[], child_matrix_call[],
                     child_matrix_tail[], child_matrix_resume[];
__asm__(
	".text\n.code32\n"
	"_child_matrix_start:\n"
	"cmpl $0, (%edi)\n"
	"jl 2f\n"
	"movl 8(%ebp), %eax\n"
	"movl 0x40(%eax), %eax\n"
	"movl 0x8c(%eax), %eax\n"
	"cmpl $128, %eax\n"
	"ja 2f\n"
	"subl $32, %esp\n"
	"movl %eax, 24(%esp)\n"
	"movl %ecx, (%esp)\n"
	"movl %edx, 20(%esp)\n"
	"fnstcw 28(%esp)\n"
	"andw $0x3f, 28(%esp)\n"
	"cmpw $0x3f, 28(%esp)\n"
	"jne 1f\n"
	"leal -8(%esi), %eax\n"
	"movl %eax, 4(%esp)\n"
	"movl %edi, 8(%esp)\n"
	"movl %ebx, 12(%esp)\n"
	"movl 8(%ebp), %eax\n"
	"movl %eax, 16(%esp)\n"
	".byte 0xe8\n"
	"_child_matrix_call: .long 0\n"
	"testl %eax, %eax\n"
	"jz 1f\n"

	// Enter the guest tail with the last completed child's state.
	"decl %eax\n"
	"imull $112, %eax, %edx\n"
	"addl %edx, %edi\n"
	"imull $12, %eax, %edx\n"
	"addl %edx, %esi\n"
	"movl %esi, -0x70(%ebp)\n"
	"movl %eax, %ecx\n"
	"shll $4, %ecx\n"
	"addl (%esp), %ecx\n"
	"movl %ecx, -0x68(%ebp)\n"
	"addl 20(%esp), %eax\n"
	"movl %eax, -0x74(%ebp)\n"
	"imull $48, %eax, %ebx\n"
	"movl 16(%esp), %esi\n"
	"movl 0x40a8(%esi), %eax\n"
	"imull $48, (%edi), %ecx\n"
	"addl %eax, %ecx\n"
	"movl %ecx, 32(%esp)\n"
	"movl 12(%esp), %ecx\n"
	"movl %ecx, 36(%esp)\n"
	"addl %ebx, %eax\n"
	"movl %eax, 40(%esp)\n"
	"addl $32, %esp\n"
	".byte 0xe9\n"
	"_child_matrix_tail: .long 0\n"

	"1: movl (%esp), %ecx\n"
	"movl 20(%esp), %edx\n"
	"addl $32, %esp\n"
	"2: movl %edx, -0x74(%ebp)\n"
	"movl %ecx, -0x68(%ebp)\n"
	".byte 0xe9\n"
	"_child_matrix_resume: .long 0\n"
	"_child_matrix_end:\n.code64\n");

static int install_child_matrices(struct image *img)
{
	static struct hfn entry = R("mac32_client_child_matrices", child_matrices);
	static const uint8_t begin[] = {0x89,0x55,0x8c,0x89,0x4d,0x98,0x89,0x5c,0x24,0x04};
	static const uint8_t root[] = {0x83,0xf8,0xff,0x74,0x56};
	static const uint8_t tail[] = {0x8b,0x55,0x8c,0x42,0x8b,0x46,0x40,0x8b,0x4d,0x98};
	g32 setup = macho_local_sym(img, matrix_setup_symbol);
	g32 quaternion_leaf = macho_local_sym(img, "__Z16QuaternionMatrixPfPA4_f");
	g32 concat_leaf = macho_local_sym(img, "__Z16ConcatTransformsPA4_fS0_S0_");
	g32 site = setup + 0xb70;
	if (!setup || !quaternion_leaf || !concat_leaf ||
	    memcmp(G2H(site), begin, sizeof begin) ||
	    memcmp(G2H(setup + 0xb95), root, sizeof root) ||
	    memcmp(G2H(setup + 0xcaa), tail, sizeof tail))
		return 0;
	static const unsigned offset[] = {0xb7d, 0xbbd, 0xbdd};
	g32 targets[] = {quaternion_leaf, concat_leaf, concat_leaf};
	for (unsigned i = 0; i < 3; ++i) {
		const uint8_t *call = G2H(setup + offset[i]);
		uint32_t rel;
		memcpy(&rel, call + 1, sizeof rel);
		if (call[0] != 0xe8 || setup + offset[i] + 5 + rel != targets[i]) return 0;
	}
	g32 stub = hfn_stub(&entry);
	if (!stub) return 0;
#if defined(MAC32_CLIENT_CHILD_MATRIX_TEST)
	child_quaternion_leaf = quaternion_leaf;
	child_concat_leaf = concat_leaf;
#endif
	size_t size = (uintptr_t)child_matrix_end - (uintptr_t)child_matrix_start;
	g32 code = low_pages((uint32_t)size, PROT_READ | PROT_WRITE | PROT_EXEC);
	memcpy(G2H(code), child_matrix_start, size);
	rotation_relative(code + ((uintptr_t)child_matrix_call - (uintptr_t)child_matrix_start), stub);
	rotation_relative(code + ((uintptr_t)child_matrix_tail - (uintptr_t)child_matrix_start), setup + 0xcaa);
	rotation_relative(code + ((uintptr_t)child_matrix_resume - (uintptr_t)child_matrix_start), site + 6);
	uint8_t jump[] = {0xe9,0,0,0,0,0x90};
	uint32_t rel = code - (site + 5);
	memcpy(jump + 1, &rel, sizeof rel);
	memcpy(G2H(site), jump, sizeof jump);
	return 1;
}

static int install_rotations(struct image *img)
{
	static struct hfn entry = R("mac32_client_rotation_bones", rotation_bones);
	static const uint8_t enter[] = {0x89,0x7d,0xa0,0x89,0x55,0xac,0x8b,0x31};
	static const uint8_t quaternion_call[] = {0xff,0x50,0x40};
	static const uint8_t position_call[] = {0xff,0x50,0x44,0x8b,0x55,0xac,0x89,0xf9};
	static const uint8_t leave[] = {0x3b,0x9e,0x8c,0,0,0,0x0f,0x8c,0x6b,0xff,0xff,0xff,0xdd,0x45,0xb0};
	g32 quaternion = macho_local_sym(img, bone_quaternion_symbol);
	g32 position = macho_local_sym(img, bone_position_symbol);
	g32 calc = macho_local_sym(img, "__ZN20CStudioModelRenderer19StudioCalcRotationsEPA3_fPA4_fP16mstudioseqdesc_tP13mstudioanim_tf");
	g32 site = calc + 0x100;
	if (!quaternion || !position || !calc || memcmp(G2H(site), enter, sizeof enter) ||
	    memcmp(G2H(calc + 0x139), quaternion_call, sizeof quaternion_call) ||
	    memcmp(G2H(calc + 0x165), position_call, sizeof position_call) ||
	    memcmp(G2H(calc + 0x189), leave, sizeof leave))
		return 0;
	g32 stub = hfn_stub(&entry);
	if (!stub) return 0;
	size_t size = rotation_offset(rotation_end);
	g32 code = low_pages((uint32_t)size, PROT_READ | PROT_WRITE | PROT_EXEC);
	memcpy(G2H(code), rotation_start, size);
	rotation_word(code + rotation_offset(rotation_q_target), quaternion);
	rotation_word(code + rotation_offset(rotation_p_target), position);
	rotation_relative(code + rotation_offset(rotation_call), stub);
	rotation_relative(code + rotation_offset(rotation_tail), calc + 0x168);
	rotation_relative(code + rotation_offset(rotation_resume), site + 6);
	uint8_t jump[] = {0xe9,0,0,0,0,0x90};
	uint32_t relative = code - (site + 5);
	memcpy(jump + 1, &relative, sizeof relative);
	memcpy(G2H(site), jump, sizeof jump);
	return 1;
}
#endif

static int close_enough(const float *a, const float *b, unsigned n)
{
	for (unsigned i = 0; i < n; i++) {
		float d = fabsf(a[i] - b[i]);
		if (!(d <= 1e-3f + 1e-4f * fabsf(b[i]))) return 0;
	}
	return 1;
}

static void run(struct hfn *h, uint32_t *args, struct hres *r)
{
	(void)r;
	struct sdk_fn *f = (struct sdk_fn *)h->ctx;
	if (!verify) { f->native(args); return; }
	float *oa, *ob; unsigned na, nb;
	f->outputs(args, &oa, &na, &ob, &nb);
	float saved_a[4 * MAX_BONES], saved_b[4 * MAX_BONES], native_a[4 * MAX_BONES], native_b[4 * MAX_BONES];
	if (na) memcpy(saved_a, oa, na * 4);
	if (nb) memcpy(saved_b, ob, nb * 4);
	f->native(args);
	if (na) { memcpy(native_a, oa, na * 4); memcpy(oa, saved_a, na * 4); }
	if (nb) { memcpy(native_b, ob, nb * 4); memcpy(ob, saved_b, nb * 4); }
	gcallv(f->original, f->nargs, args, NULL);
	f->calls++;
	if ((na && !close_enough(native_a, oa, na)) || (nb && !close_enough(native_b, ob, nb))) {
		if (f->mismatches++ < 5) {
			fprintf(stderr, "[client-math] MISMATCH %s\n", f->symbol);
			for (unsigned i = 0; i < na; i++) fprintf(stderr, "  out0[%u] native=%g original=%g\n", i, native_a[i], oa[i]);
			for (unsigned i = 0; i < nb; i++) fprintf(stderr, "  out1[%u] native=%g original=%g\n", i, native_b[i], ob[i]);
		}
	}
	if (pthread_main_np() && !(f->calls % 200000)) {
		fprintf(stderr, "[client-math] verify:");
		for (unsigned i = 0; i < NFNS; i++) fprintf(stderr, " %llu/%llu", (unsigned long long)fns[i].mismatches, (unsigned long long)fns[i].calls);
		fprintf(stderr, " (mismatches/calls)\n");
	}
}

// The original's first bytes, relocated, then a jump to the rest of the function.
static g32 original_copy(g32 at, unsigned n)
{
	g32 copy = low_pages(4096, PROT_READ | PROT_WRITE | PROT_EXEC);
	uint8_t *p = G2H(copy);
	unsigned len = n;
	if (n == 0) {			// call next; pop edx  ->  mov edx, at+5; nop
		const uint8_t pic[] = { 0xe8, 0, 0, 0, 0, 0x5a };
		if (memcmp(G2H(at), pic, sizeof pic)) return 0;
		p[0] = 0xba;
		uint32_t value = at + 5;
		memcpy(p + 1, &value, 4);
		p[5] = 0x90;
		len = 6;
	} else {
		memcpy(p, G2H(at), n);
	}
	p[len] = 0xe9;
	int32_t rel = (int32_t)(at + len - (copy + len + 5));
	memcpy(p + len + 1, &rel, 4);
	return copy;
}

static int apply(struct image *img)
{
	const char *enabled = getenv("MAC32_CLIENT_MATH");
	if (!enabled || strcmp(enabled, "1")) return PATCH_OFF;
	const char *v = getenv("MAC32_CLIENT_MATH_VERIFY");
	verify = v && !strcmp(v, "1");
	g32 at[NFNS];
	for (unsigned i = 0; i < NFNS; i++) {
		at[i] = macho_local_sym(img, fns[i].symbol);
		if (!at[i]) { fprintf(stderr, "[client-math] missing %s\n", fns[i].symbol); return 0; }
		fns[i].original = original_copy(at[i], fns[i].prologue);
		if (!fns[i].original) return 0;
	}
	for (unsigned i = 0; i < NFNS; i++) {
		// This one is called on its own 160 times a frame, for less work than reaching the host takes.
		g32 leaf = !verify && fns[i].native == concat_transforms ? fastlibc_code_for("_concat_transforms", NULL) : 0;
		if (leaf) {
			uint8_t jump[] = { 0xe9, 0, 0, 0, 0 };
			uint32_t rel = leaf - (at[i] + 5);
			memcpy(jump + 1, &rel, 4);
			memcpy(G2H(at[i]), jump, sizeof jump);
			continue;
		}
		fns[i].entry = (struct hfn){ .name = fns[i].symbol, .kind = 'C', .fn = (void *)run, .ctx = &fns[i] };
		if (!patch_jump(img, fns[i].symbol, &fns[i].entry)) return 0;
	}
#if defined(__x86_64__)
	if (!verify) {
		if (install_rotations(img)) fprintf(stderr, "[client-rotations] enabled\n");
		else fprintf(stderr, "[client-rotations] loop guard failed\n");
		if (install_child_matrices(img)) fprintf(stderr, "[client-child-matrix] enabled\n");
	}
#endif
	return 1;
}

const struct guest_patch patch_goldsrc_client_math = {
	.library = "client.dylib", .sha256 = "f52ffe4e1058f08f3cc21e73a16ed3b9f3afb1fada4df05c260adb6e4242836b",
	.game = "Counter-Strike 1.6", .what = "native skeletal animation math (MAC32_CLIENT_MATH)", .apply = apply,
};
