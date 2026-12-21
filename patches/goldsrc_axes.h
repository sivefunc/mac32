// AngleVectors as GoldSrc compiles it, exactly: the engine's copy (goldsrc_exact.c)
// and the client's (goldsrc_move_math.c) give the same bits.
#pragma once
#include "../src/mac32.h"
#include <math.h>
#include <string.h>

// x + y to float, where x is rounded from a product of three floats and y is an exact product
static int axes_sum(double x, double y, float *out)
{
	double r = x + y, error = (fabs(x) + fabs(y)) * 0x1p-51;
	float low = (float)(r - error), high = (float)(r + error);
	*out = x == 0 && y == 0 ? (float)r : low;
	return (x == 0 && y == 0) || (low == high && low != 0);
}

// 1, or 0 if a rounding could differ from the original's; then nothing is written.
// Guest addresses; 0 for a vector not wanted. per_degree is the double the original uses.
static int angle_vectors(g32 angles_at, g32 forward_at, g32 right_at, g32 up_at, double per_degree)
{
	const float *angles = G2H(angles_at);
	float s[3], c[3], right[3], up[3];
	static const int order[3] = { 1, 0, 2 };
	for (int k = 0; k < 3; k++) {
		int i = order[k];
		double exact = per_degree * angles[i], error = fabs(exact) * 0x1p-51;
		float low = (float)(exact - error), high = (float)(exact + error);
		if (!(low == high)) return 0;
		s[i] = (float)sin((double)low), c[i] = (float)cos((double)low);
	}
	double sp = s[0], cp = c[0], sy = s[1], cy = c[1], sr = s[2], cr = c[2], t = sp * -sr, q = cr * sp;
	if (right_at && !(axes_sum(t * cy, cr * sy, &right[0]) && axes_sum(t * sy, -(cr * cy), &right[1]))) return 0;
	if (up_at && !(axes_sum(q * cy, sr * sy, &up[0]) && axes_sum(q * sy, -(sr * cy), &up[1]))) return 0;
	if (forward_at) {
		float *forward = G2H(forward_at);
		forward[0] = (float)(cp * cy), forward[1] = (float)(cp * sy), forward[2] = -s[0];
	}
	if (right_at) right[2] = (float)(-sr * cp), memcpy(G2H(right_at), right, sizeof right);
	if (up_at) up[2] = (float)(cr * cp), memcpy(G2H(up_at), up, sizeof up);
	return 1;
}
