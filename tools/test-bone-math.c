// patches/bone_math.h against the same formulas written plainly, with the math library:
// on millions of poses, like the game's and at the edges, not one float may differ.
#include "../patches/bone_math.h"
#include <stdint.h>
#include <stdio.h>
#include <time.h>

// ---- the plain formulas -----------------------------------------------------

static void plain_angle_quaternion(const float *angles, float *quaternion)
{
	double angle = angles[2] * 0.5, sy = sin(angle), cy = cos(angle);
	angle = angles[1] * 0.5; double sp = sin(angle), cp = cos(angle);
	angle = angles[0] * 0.5; double sr = sin(angle), cr = cos(angle);
	quaternion[0] = (float)(sr * cp * cy - cr * sp * sy);
	quaternion[1] = (float)(cr * sp * cy + sr * cp * sy);
	quaternion[2] = (float)(cr * cp * sy - sr * sp * cy);
	quaternion[3] = (float)(cr * cp * cy + sr * sp * sy);
}

static void plain_slerp(const float *p, float *q, float t, float *qt)
{
	double a = 0, b = 0, sclp, sclq;
	for (int i = 0; i < 4; i++) {
		double d = (double)p[i] - q[i], s = (double)p[i] + q[i];
		a += d * d;
		b += s * s;
		if (i == 2) b = (float)b;
	}
	if (a > b) for (int i = 0; i < 4; i++) q[i] = -q[i];
	double cosom = (double)p[0] * q[0] + (double)p[1] * q[1] + (double)p[2] * q[2] + (double)p[3] * q[3];
	if (1.0 + cosom > 0.00000001) {
		if (1.0 - cosom > 0.00000001) {
			double omega = acos(cosom), sinom = sin(omega);
			sclp = sin((1.0 - t) * omega) / sinom;
			sclq = sin(t * omega) / sinom;
		} else {
			sclp = 1.0 - t;
			sclq = t;
		}
		for (int i = 0; i < 4; i++) qt[i] = (float)(sclp * p[i] + sclq * q[i]);
	} else {
		float r[4] = { -q[1], q[0], -q[3], q[2] };
		sclp = sin((1.0 - t) * (0.5 * M_PI));
		sclq = sin(t * (0.5 * M_PI));
		for (int i = 0; i < 3; i++) qt[i] = (float)(sclp * p[i] + sclq * r[i]);
		qt[3] = r[3];
	}
}

static void plain_quaternion_matrix(const float *q, float (*m)[4])
{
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

static void plain_angle_matrix(const float *angles, float (*m)[4])
{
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

static void plain_concat(const float (*a)[4], const float (*b)[4], float (*out)[4])
{
	float t[3][4];
	for (int i = 0; i < 3; i++) {
		for (int j = 0; j < 3; j++)
			t[i][j] = (float)((double)a[i][0] * b[0][j] + (double)a[i][1] * b[1][j] + (double)a[i][2] * b[2][j]);
		t[i][3] = (float)((double)a[i][0] * b[0][3] + (double)a[i][1] * b[1][3] + (double)a[i][2] * b[2][3] + a[i][3]);
	}
	memcpy(out, t, sizeof t);
}

// ---- the comparison ---------------------------------------------------------

static uint64_t seed = 88172645463325252ull;
static uint64_t bits(void) { seed ^= seed << 13; seed ^= seed >> 7; return seed ^= seed << 17; }
static float between(double low, double high) { return (float)(low + (high - low) * (double)(bits() >> 11) / 9007199254740992.); }

static int failures;
static void same(const char *what, const float *ours, const float *plain, int n, const float *from, int nfrom)
{
	if (!memcmp(ours, plain, (size_t)n * 4)) return;
	int nans = 1;
	for (int i = 0; i < n; i++) nans &= !memcmp(ours + i, plain + i, 4) || (isnan(ours[i]) && isnan(plain[i]));
	if (nans || failures++ > 5) return;
	printf("%s differs for", what);
	for (int i = 0; i < nfrom; i++) printf(" %a", from[i]);
	printf("\n");
	for (int i = 0; i < n; i++) printf("  %.9g, plain %.9g\n", ours[i], plain[i]);
}

static float angle(void)
{
	static const float special[] = { 0, -0.0f, (float)M_PI, (float)-M_PI, (float)M_PI_2, (float)-M_PI_2, 1e-20f, 1e-40f, 511.9f, 600, -1e6f, 1e30f };
	const unsigned kind = bits() % 64;
	if (kind < sizeof special / 4) return special[kind];
	return kind < 20 ? between(-500, 500) : kind < 28 ? between(-1e-3, 1e-3) : between(-3.2, 3.2);
}

int main(void)
{
	enum { ROUNDS = 3000000 };
	for (int i = 0; i < ROUNDS; i++) {
		float a[3] = { angle(), angle(), angle() }, b[3], p[4], q[4], plain[4], in[9], m[3][4], n[3][4];
		angle_quaternion_math(a, p), plain_angle_quaternion(a, plain);
		same("angle_quaternion", p, plain, 4, a, 3);

		// Another pose: close by, any, the same one, or its opposite
		const unsigned kind = bits() % 16;
		const double near = kind < 8 ? .3 : kind < 11 ? 1e-3 : 7;
		for (int k = 0; k < 3; k++) b[k] = a[k] + between(-near, near);
		plain_angle_quaternion(b, q);
		if (kind == 15) memcpy(q, p, sizeof q);
		if (kind == 14) q[0] = p[1], q[1] = -p[0], q[2] = p[3], q[3] = -p[2];	// a quarter turn away
		if (kind >= 13 && bits() % 2) for (int k = 0; k < 4; k++) q[k] = -q[k];
		float t = bits() % 16 ? between(0, 1) : (float)(bits() % 2), theirs[4], result[4];
		memcpy(in, p, 16), memcpy(in + 4, q, 16), in[8] = t;
		memcpy(theirs, q, 16);
		plain_slerp(p, theirs, t, plain);
		struct turn turn = turn_between(p, q);
		turn_by(&turn, p, q, t, result);
		same("slerp", result, plain, 4, in, 9);
		same("slerp's second pose", q, theirs, 4, in, 9);

		memset(m, 0, sizeof m), memset(n, 0, sizeof n);
		quaternion_matrix_math(p, m), plain_quaternion_matrix(p, n);
		same("quaternion_matrix", m[0], n[0], 12, p, 4);
		float degrees[3] = { a[0] * 57, a[1] * 57, a[2] * 57 }, left[3][4], ours[3][4], other[3][4];
		angle_matrix_math(degrees, left), plain_angle_matrix(degrees, other);
		same("angle_matrix", left[0], other[0], 12, degrees, 3);

		for (int k = 0; k < 3; k++) m[k][3] = between(-60, 60), left[k][3] = between(-4096, 4096);
		const struct wide_matrix wide = widen((const float (*)[4])m);
		plain_concat((const float (*)[4])left, (const float (*)[4])m, other);
		concat_math((const float (*)[4])left, &wide, ours);
		same("concat", ours[0], other[0], 12, left[0], 12);
		concat_math((const float (*)[4])left, &wide, left);
		same("concat in place", left[0], other[0], 12, left[0], 12);

		float x[12], y[12];
		const unsigned count = bits() % 13;
		for (unsigned k = 0; k < 12; k++) x[k] = y[k] = m[k / 4][k % 4];
		const float s = (float)(1.0 - t);
		blend(x, s, ours[0], t, count);
		for (unsigned k = 0; k < count; k++) y[k] = (float)((double)s * y[k] + (double)t * ours[0][k]);
		same("blend", x, y, 12, m[0], 12);
	}
	printf(failures ? "%2$d of %1$d rounds DIFFER.\n" : "%d rounds: every result is identical.\n", ROUNDS, failures);
	return failures != 0;
}
