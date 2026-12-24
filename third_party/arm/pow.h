/*
 * pow, exp, log and log10 for doubles, from pow of Arm's optimized-routines at 6af9c3f
 * (math/scalar/ha/pow.c), without errno, exceptions and other rounding modes. The log
 * and exp in it serve the other functions too.
 *
 * Copyright (c) 2018-2026, Arm Limited.
 * SPDX-License-Identifier: MIT OR Apache-2.0 WITH LLVM-exception
 */
#include "pow_data.h"

typedef unsigned long long bits64;
static inline bits64 bits_of(double x) { bits64 b; __builtin_memcpy(&b, &x, 8); return b; }
static inline double of_bits(bits64 b) { double x; __builtin_memcpy(&x, &b, 8); return x; }
static inline unsigned top12(double x) { return (unsigned)(bits_of(x) >> 52); }
#define INFINITE 0x7ff0000000000000ull
#define ONE 0x3ff0000000000000ull

// log(x) as the rounded result and a tail with some 15 more bits. ix are the bits of x,
// a subnormal one normalized with the sign bit used for the exponent.
static inline double log_inline(bits64 ix, double *tail)
{
	// x = 2^k z with z in [0x3fe69555, twice that); c is near the middle of z's part
	bits64 tmp = ix - 0x3fe6955500000000ull, iz = ix - (tmp & 0xfffull << 52);
	int i = (int)(tmp >> 45) & 127, k = (int)((long long)tmp >> 52);
	double z = of_bits(iz), kd = k, invc = log_parts[i].invc, logc = log_parts[i].logc, logctail = log_parts[i].logctail;
	// split z so that rhi, rlo and rhi * rhi are exact
	double zhi = of_bits((iz + (1ull << 31)) & (~0ull << 32)), zlo = z - zhi;
	double rhi = zhi * invc - 1.0, rlo = zlo * invc, r = rhi + rlo;
	double t1 = kd * 0x1.62e42fefa3800p-1 + logc, t2 = t1 + r;		// k ln2 + log(c) + r
	double lo1 = kd * 0x1.ef35793c76730p-45 + logctail, lo2 = t1 - t2 + r;
	double ar = -0.5 * r, ar2 = r * ar, ar3 = r * ar2;
	double arhi = -0.5 * rhi, arhi2 = rhi * arhi, hi = t2 + arhi2;
	double lo3 = rlo * (ar + arhi), lo4 = t2 - hi + arhi2;
	double p = ar3 * (0x1.555555555556p-2 * -2 + r * (-0x1.0000000000006p-2 * -2)
		 + ar2 * (0x1.999999959554ep-3 * 4 + r * (-0x1.555555529a47ap-3 * 4)
		 + ar2 * (0x1.2495b9b4845e9p-3 * -8 + r * (-0x1.0002b8b263fc3p-3 * -8))));
	double lo = lo1 + lo2 + lo3 + lo4 + p, y = hi + lo;
	*tail = hi - y + lo;
	return y;
}

// scale * (1 + tmp) where the exponent of scale has run over
static inline double exp_edge(double tmp, bits64 sbits, bits64 ki)
{
	if (!(ki & 0x80000000)) {
		double scale = of_bits(sbits - (1009ull << 52));
		return (scale + scale * tmp) * 0x1p1009;
	}
	double scale = of_bits(sbits += 1022ull << 52), y = scale + scale * tmp;
	if (y < 1.0 && y > -1.0) {	// round once, to what a subnormal number holds
		double one = y < 0.0 ? -1.0 : 1.0, lo = scale - y + scale * tmp, hi = one + y;
		lo = one - hi + y + lo;
		y = (hi + lo) - one;
		if (y == 0.0) y = of_bits(sbits & 1ull << 63);
	}
	return 0x1p-1022 * y;
}

// exp(x + xtail), negative if asked; |xtail| is below 2^-15 and |x|. x is a number.
static inline double exp_inline(double x, double xtail, int negative)
{
	unsigned size = top12(x) & 0x7ff;
	int edge = 0;
	if (size - 0x3c9 >= 0x408 - 0x3c9) {		// below 2^-54, or 512 and up
		if (size < 0x3c9) return negative ? -1.0 : 1.0;
		if (size >= 0x409) return of_bits((bits_of(x) >> 63 ? 0 : INFINITE) | (bits64)negative << 63);
		edge = 1;
	}
	// exp(x) = 2^(k/128) exp(r)
	double kd = 0x1.71547652b82fep7 * x + 0x1.8p52;
	bits64 ki = bits_of(kd);
	kd -= 0x1.8p52;
	double r = x + kd * -0x1.62e42fefa0000p-8 + kd * -0x1.cf79abc9e3b3ap-47 + xtail;
	unsigned i = 2 * ((unsigned)ki & 127);
	double tail = of_bits(exp_parts[i]), r2 = r * r;
	bits64 sbits = exp_parts[i + 1] + ((ki + (negative ? 0x800 << 7 : 0)) << 45);
	double tmp = tail + r + r2 * (0x1.ffffffffffdbdp-2 + r * 0x1.555555555543cp-3) + r2 * r2 * (0x1.55555cf172b91p-5 + r * 0x1.1111167a4d017p-7);
	if (edge) return exp_edge(tmp, sbits, ki);
	double scale = of_bits(sbits);
	return scale + scale * tmp;
}

// 0: not whole, 1: odd, 2: even. iy are the bits of a number that is not zero.
static inline int whole_kind(bits64 iy)
{
	int e = (int)(iy >> 52) & 0x7ff;
	if (e < 0x3ff) return 0;
	if (e > 0x3ff + 52) return 2;
	bits64 unit = 1ull << (0x3ff + 52 - e);
	return iy & (unit - 1) ? 0 : iy & unit ? 1 : 2;
}
static inline int zero_inf_nan(bits64 i) { return 2 * i - 1 >= 2 * INFINITE - 1; }
static inline bits64 normal(double x) { return (bits_of(x * 0x1p52) & ~(1ull << 63)) - (52ull << 52); }

static double arm_pow(double x, double y)
{
	int negative = 0;
	bits64 ix = bits_of(x), iy = bits_of(y);
	unsigned topx = top12(x), topy = top12(y);
	if (topx - 1 >= 0x7ff - 1 || (topy & 0x7ff) - 0x3be >= 0x43e - 0x3be) {
		if (zero_inf_nan(iy)) {
			if (2 * iy == 0 || ix == ONE) return 1.0;
			if (2 * ix > 2 * INFINITE || 2 * iy > 2 * INFINITE) return x + y;
			if (2 * ix == 2 * ONE) return 1.0;
			return (2 * ix < 2 * ONE) == !(iy >> 63) ? 0.0 : y * y;	// |x| < 1 and inf, or > 1 and -inf
		}
		if (zero_inf_nan(ix)) {
			double x2 = x * x;
			if (ix >> 63 && whole_kind(iy) == 1) x2 = -x2;
			return iy >> 63 ? 1 / x2 : x2;
		}
		if (ix >> 63) {
			int kind = whole_kind(iy);
			if (!kind) return of_bits(INFINITE | 1ull << 51);
			negative = kind == 1;
			ix &= ~(1ull << 63), topx &= 0x7ff;
		}
		if ((topy & 0x7ff) - 0x3be >= 0x43e - 0x3be) {
			if (ix == ONE || (topy & 0x7ff) < 0x3be) return 1.0;
			return (ix > ONE) == (topy < 0x800) ? of_bits(INFINITE) : 0.0;
		}
		if (!topx) ix = normal(x);
	}
	double lo, hi = log_inline(ix, &lo);
	double yhi = of_bits(iy & ~0ull << 27), ylo = y - yhi;
	double lhi = of_bits(bits_of(hi) & ~0ull << 27), llo = hi - lhi + lo;
	return exp_inline(yhi * lhi, ylo * lhi + y * llo, negative);
}

static double arm_exp(double x) { return x != x ? x + x : exp_inline(x, 0, 0); }

// 1 when x has a logarithm that takes work; else *out is the answer
static inline int log_takes_work(double x, bits64 *ix, double *out)
{
	*ix = bits_of(x);
	if (*ix - (1ull << 52) < INFINITE - (1ull << 52)) return 1;
	if (2 * *ix == 0) { *out = -of_bits(INFINITE); return 0; }
	if (x != x || *ix == INFINITE) { *out = x + x; return 0; }
	if (*ix >> 63) { *out = of_bits(INFINITE | 1ull << 51); return 0; }
	*ix = normal(x);
	return 1;
}
static double arm_log(double x)
{
	bits64 ix;
	double out;
	return log_takes_work(x, &ix, &out) ? log_inline(ix, &out) : out;
}
static double arm_log10(double x)
{
	bits64 ix;
	double lo;
	if (!log_takes_work(x, &ix, &lo)) return lo;
	double hi = log_inline(ix, &lo), top = of_bits(bits_of(hi) & ~0ull << 27);
	const double part = 0x1.bcb7bp-2, rest = 0x1.526e50e32a6abp-26;		// 1 / ln 10
	return top * part + ((hi - top) * part + hi * rest + lo * (part + rest));
}
