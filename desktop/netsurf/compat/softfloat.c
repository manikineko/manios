/* Pure-integer IEEE-754 single & double soft-float runtime for i386 (-mno-80387 -msoft-float).
 * Uses zero x87 FPU instructions so ManiOS stays 100% FPU-free. */
#include <stdint.h>
#include <stdbool.h>

static inline uint32_t f2u(float f) { union { float f; uint32_t u; } v = { f }; return v.u; }
static inline float u2f(uint32_t u) { union { uint32_t u; float f; } v = { u }; return v.f; }
static inline uint64_t d2u(double d) { union { double d; uint64_t u; } v = { d }; return v.u; }
static inline double u2d(uint64_t u) { union { uint64_t u; double d; } v = { u }; return v.d; }

/* 64x64 -> 128-bit unsigned multiply */
static void mul64x64(uint64_t a, uint64_t b, uint64_t *hi, uint64_t *lo)
{
	uint64_t a0 = (uint32_t)a, a1 = a >> 32;
	uint64_t b0 = (uint32_t)b, b1 = b >> 32;
	uint64_t p00 = a0 * b0;
	uint64_t p01 = a0 * b1;
	uint64_t p10 = a1 * b0;
	uint64_t p11 = a1 * b1;
	uint64_t mid = (p00 >> 32) + (uint32_t)p01 + (uint32_t)p10;
	*lo = (mid << 32) | (uint32_t)p00;
	*hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
}

static int clz64(uint64_t x)
{
	if (!x) return 64;
	int n = 0;
	if ((x >> 32) == 0) { n += 32; x <<= 32; }
	if ((x >> 48) == 0) { n += 16; x <<= 16; }
	if ((x >> 56) == 0) { n += 8;  x <<= 8;  }
	if ((x >> 60) == 0) { n += 4;  x <<= 4;  }
	if ((x >> 62) == 0) { n += 2;  x <<= 2;  }
	if ((x >> 63) == 0) { n += 1; }
	return n;
}

static uint64_t pack_df(uint64_t sign, int exp, uint64_t sig)
{
	/* sig has implicit leading bit at bit 55 (3 guard bits: GRS at bits 2..0) */
	if (sig == 0) return sign;
	while (sig >= (1ULL << 56)) {
		uint64_t sticky = sig & 1ULL;
		sig = (sig >> 1) | sticky;
		exp++;
	}
	while (sig < (1ULL << 55)) {
		sig <<= 1;
		exp--;
	}
	if (exp <= 0) {
		int sh = 1 - exp;
		if (sh >= 58) return sign;
		uint64_t mask = (1ULL << sh) - 1ULL;
		uint64_t sticky = (sig & mask) ? 1ULL : 0ULL;
		sig = (sig >> sh) | sticky;
		exp = 0;
	}
	/* Round to nearest even on 3 guard bits */
	uint64_t grs = sig & 7ULL;
	sig >>= 3;
	if (grs > 4ULL || (grs == 4ULL && (sig & 1ULL))) {
		sig++;
		if (exp == 0 && sig == (1ULL << 52)) {
			exp = 1;
		} else if (sig >= (1ULL << 53)) {
			sig >>= 1;
			exp++;
		}
	}
	if (exp >= 2047) return sign | 0x7FF0000000000000ULL;
	return sign | ((uint64_t)exp << 52) | (sig & 0x000FFFFFFFFFFFFFULL);
}

static bool df_isnan(uint64_t u)
{
	return ((u & 0x7FF0000000000000ULL) == 0x7FF0000000000000ULL) &&
	       ((u & 0x000FFFFFFFFFFFFFULL) != 0);
}

static bool sf_isnan(uint32_t u)
{
	return ((u & 0x7F800000u) == 0x7F800000u) && ((u & 0x007FFFFFu) != 0);
}

static uint64_t df_add_u(uint64_t a, uint64_t b)
{
	if (df_isnan(a) || df_isnan(b)) return 0x7FF8000000000000ULL;
	uint64_t sa = a & 0x8000000000000000ULL;
	uint64_t sb = b & 0x8000000000000000ULL;
	int ea = (int)((a >> 52) & 0x7FF);
	int eb = (int)((b >> 52) & 0x7FF);
	uint64_t ma = a & 0x000FFFFFFFFFFFFFULL;
	uint64_t mb = b & 0x000FFFFFFFFFFFFFULL;

	if (ea == 2047) {
		if (eb == 2047 && sa != sb) return 0x7FF8000000000000ULL;
		return a;
	}
	if (eb == 2047) return b;
	if (ea == 0 && ma == 0) return (eb == 0 && mb == 0) ? (sa & sb) : b;
	if (eb == 0 && mb == 0) return a;

	if (ea == 0) ea = 1; else ma |= (1ULL << 52);
	if (eb == 0) eb = 1; else mb |= (1ULL << 52);

	/* Ensure |a| >= |b| */
	if (ea < eb || (ea == eb && ma < mb)) {
		uint64_t ts = sa; sa = sb; sb = ts;
		int te = ea; ea = eb; eb = te;
		uint64_t tm = ma; ma = mb; mb = tm;
	}
	ma <<= 3;
	mb <<= 3;
	int diff = ea - eb;
	if (diff > 57) {
		mb = (mb != 0) ? 1ULL : 0ULL;
	} else if (diff > 0) {
		uint64_t mask = (1ULL << diff) - 1ULL;
		uint64_t st = (mb & mask) ? 1ULL : 0ULL;
		mb = (mb >> diff) | st;
	}
	uint64_t res;
	if (sa == sb) {
		res = ma + mb;
	} else {
		res = ma - mb;
		if (res == 0) return 0;
	}
	return pack_df(sa, ea, res);
}

static uint64_t df_mul_u(uint64_t a, uint64_t b)
{
	if (df_isnan(a) || df_isnan(b)) return 0x7FF8000000000000ULL;
	uint64_t sign = (a ^ b) & 0x8000000000000000ULL;
	int ea = (int)((a >> 52) & 0x7FF);
	int eb = (int)((b >> 52) & 0x7FF);
	uint64_t ma = a & 0x000FFFFFFFFFFFFFULL;
	uint64_t mb = b & 0x000FFFFFFFFFFFFFULL;

	bool za = (ea == 0 && ma == 0);
	bool zb = (eb == 0 && mb == 0);
	if (ea == 2047 || eb == 2047) {
		if (za || zb) return 0x7FF8000000000000ULL;
		return sign | 0x7FF0000000000000ULL;
	}
	if (za || zb) return sign;

	if (ea == 0) { ea = 1; while (!(ma & (1ULL << 52))) { ma <<= 1; ea--; } }
	else ma |= (1ULL << 52);
	if (eb == 0) { eb = 1; while (!(mb & (1ULL << 52))) { mb <<= 1; eb--; } }
	else mb |= (1ULL << 52);

	uint64_t hi, lo;
	mul64x64(ma, mb, &hi, &lo);
	/* Product has bit 104 or 105 set. Shift right by 49 so bit 55 or 56 is set. */
	uint64_t sticky = (lo & ((1ULL << 49) - 1ULL)) ? 1ULL : 0ULL;
	uint64_t sig = (hi << 15) | (lo >> 49) | sticky;
	int exp = ea + eb - 1023;
	return pack_df(sign, exp, sig);
}

static uint64_t df_div_u(uint64_t a, uint64_t b)
{
	if (df_isnan(a) || df_isnan(b)) return 0x7FF8000000000000ULL;
	uint64_t sign = (a ^ b) & 0x8000000000000000ULL;
	int ea = (int)((a >> 52) & 0x7FF);
	int eb = (int)((b >> 52) & 0x7FF);
	uint64_t ma = a & 0x000FFFFFFFFFFFFFULL;
	uint64_t mb = b & 0x000FFFFFFFFFFFFFULL;

	bool za = (ea == 0 && ma == 0);
	bool zb = (eb == 0 && mb == 0);
	if (ea == 2047) {
		if (eb == 2047) return 0x7FF8000000000000ULL;
		return sign | 0x7FF0000000000000ULL;
	}
	if (eb == 2047) return sign;
	if (zb) return za ? 0x7FF8000000000000ULL : (sign | 0x7FF0000000000000ULL);
	if (za) return sign;

	if (ea == 0) { ea = 1; while (!(ma & (1ULL << 52))) { ma <<= 1; ea--; } }
	else ma |= (1ULL << 52);
	if (eb == 0) { eb = 1; while (!(mb & (1ULL << 52))) { mb <<= 1; eb--; } }
	else mb |= (1ULL << 52);

	int exp = ea - eb + 1023;
	if (ma < mb) { ma <<= 1; exp--; }

	/* Bit-by-bit restoring division for 56 quotient bits */
	uint64_t q = 0;
	for (int i = 55; i >= 0; i--) {
		if (ma >= mb) {
			ma -= mb;
			q |= (1ULL << i);
		}
		ma <<= 1;
	}
	if (ma != 0) q |= 1ULL; /* sticky */
	return pack_df(sign, exp, q);
}

static uint64_t sf_to_df_u(uint32_t a)
{
	uint64_t sign = (uint64_t)(a & 0x80000000u) << 32;
	int exp = (int)((a >> 23) & 0xFF);
	uint64_t mant = a & 0x007FFFFFu;
	if (exp == 255) {
		return sign | 0x7FF0000000000000ULL | (mant ? (mant << 29) : 0);
	}
	if (exp == 0) {
		if (mant == 0) return sign;
		exp = 1;
		while (!(mant & 0x00800000ULL)) { mant <<= 1; exp--; }
		mant &= 0x007FFFFFULL;
	}
	return sign | ((uint64_t)(exp - 127 + 1023) << 52) | (mant << 29);
}

static uint32_t df_to_sf_u(uint64_t a)
{
	uint32_t sign = (uint32_t)((a >> 32) & 0x80000000u);
	int exp = (int)((a >> 52) & 0x7FF);
	uint64_t mant = a & 0x000FFFFFFFFFFFFFULL;
	if (exp == 2047) {
		return sign | 0x7F800000u | (mant ? (0x00400000u | (uint32_t)(mant >> 29)) : 0);
	}
	if (exp == 0 && mant == 0) return sign;
	int sexp = exp - 1023 + 127;
	uint64_t sig = (exp ? (mant | (1ULL << 52)) : mant);
	/* Shift 52 -> 26 (23 + 3 guard bits) => shift right by 26 */
	uint64_t sticky = (sig & ((1ULL << 26) - 1ULL)) ? 1ULL : 0ULL;
	uint32_t m = (uint32_t)((sig >> 26) | sticky);
	if (sexp <= 0) {
		int sh = 1 - sexp;
		if (sh >= 28) return sign;
		uint32_t st = (m & ((1u << sh) - 1u)) ? 1u : 0u;
		m = (m >> sh) | st;
		sexp = 0;
	}
	uint32_t grs = m & 7u;
	m >>= 3;
	if (grs > 4u || (grs == 4u && (m & 1u))) {
		m++;
		if (sexp == 0 && m == 0x00800000u) sexp = 1;
		else if (m >= 0x01000000u) { m >>= 1; sexp++; }
	}
	if (sexp >= 255) return sign | 0x7F800000u;
	return sign | ((uint32_t)sexp << 23) | (m & 0x007FFFFFu);
}

static uint64_t u64_to_df_u(uint64_t x, uint64_t sign)
{
	if (x == 0) return 0;
	int lz = clz64(x);
	int msb = 63 - lz;
	int exp = 1023 + msb;
	uint64_t sig;
	if (msb <= 55) {
		sig = x << (55 - msb);
	} else {
		int sh = msb - 55;
		uint64_t st = (x & ((1ULL << sh) - 1ULL)) ? 1ULL : 0ULL;
		sig = (x >> sh) | st;
	}
	return pack_df(sign, exp, sig);
}

static int64_t df_to_i64(uint64_t a)
{
	bool neg = (a & 0x8000000000000000ULL) != 0;
	int exp = (int)((a >> 52) & 0x7FF) - 1023;
	if (exp < 0) return 0;
	if (exp >= 63) return neg ? (-9223372036854775807LL - 1LL) : 9223372036854775807LL;
	uint64_t m = (a & 0x000FFFFFFFFFFFFFULL) | (1ULL << 52);
	uint64_t v = (exp >= 52) ? (m << (exp - 52)) : (m >> (52 - exp));
	return neg ? -(int64_t)v : (int64_t)v;
}

static uint64_t df_to_u64(uint64_t a)
{
	if (a & 0x8000000000000000ULL) return 0;
	int exp = (int)((a >> 52) & 0x7FF) - 1023;
	if (exp < 0) return 0;
	if (exp >= 64) return 0xFFFFFFFFFFFFFFFFULL;
	uint64_t m = (a & 0x000FFFFFFFFFFFFFULL) | (1ULL << 52);
	return (exp >= 52) ? (m << (exp - 52)) : (m >> (52 - exp));
}

static int df_cmp_u(uint64_t a, uint64_t b, int nan_ret)
{
	if (df_isnan(a) || df_isnan(b)) return nan_ret;
	if (((a | b) & 0x7FFFFFFFFFFFFFFFULL) == 0) return 0; /* +0 == -0 */
	int64_t sa = (a & 0x8000000000000000ULL) ? -(int64_t)(a & 0x7FFFFFFFFFFFFFFFULL) : (int64_t)a;
	int64_t sb = (b & 0x8000000000000000ULL) ? -(int64_t)(b & 0x7FFFFFFFFFFFFFFFULL) : (int64_t)b;
	return (sa < sb) ? -1 : (sa > sb ? 1 : 0);
}

/* --- GCC Soft-Float ABI Exports --- */

double __adddf3(double a, double b) { return u2d(df_add_u(d2u(a), d2u(b))); }
double __subdf3(double a, double b) { return u2d(df_add_u(d2u(a), d2u(b) ^ 0x8000000000000000ULL)); }
double __muldf3(double a, double b) { return u2d(df_mul_u(d2u(a), d2u(b))); }
double __divdf3(double a, double b) { return u2d(df_div_u(d2u(a), d2u(b))); }
double __negdf2(double a) { return u2d(d2u(a) ^ 0x8000000000000000ULL); }

float __addsf3(float a, float b) { return u2f(df_to_sf_u(df_add_u(sf_to_df_u(f2u(a)), sf_to_df_u(f2u(b))))); }
float __subsf3(float a, float b) { return u2f(df_to_sf_u(df_add_u(sf_to_df_u(f2u(a)), sf_to_df_u(f2u(b)) ^ 0x8000000000000000ULL))); }
float __mulsf3(float a, float b) { return u2f(df_to_sf_u(df_mul_u(sf_to_df_u(f2u(a)), sf_to_df_u(f2u(b))))); }
float __divsf3(float a, float b) { return u2f(df_to_sf_u(df_div_u(sf_to_df_u(f2u(a)), sf_to_df_u(f2u(b))))); }
float __negsf2(float a) { return u2f(f2u(a) ^ 0x80000000u); }

double __extendsfdf2(float a) { return u2d(sf_to_df_u(f2u(a))); }
float  __truncdfsf2(double a) { return u2f(df_to_sf_u(d2u(a))); }

double __floatsidf(int32_t x) { return u2d(u64_to_df_u(x < 0 ? (uint64_t)(-(int64_t)x) : (uint64_t)x, x < 0 ? 0x8000000000000000ULL : 0)); }
double __floatunsidf(uint32_t x) { return u2d(u64_to_df_u((uint64_t)x, 0)); }
double __floatdidf(int64_t x) { return u2d(u64_to_df_u(x < 0 ? (uint64_t)(-(uint64_t)x) : (uint64_t)x, x < 0 ? 0x8000000000000000ULL : 0)); }
double __floatundidf(uint64_t x) { return u2d(u64_to_df_u(x, 0)); }

float __floatsisf(int32_t x) { return __truncdfsf2(__floatsidf(x)); }
float __floatunsisf(uint32_t x) { return __truncdfsf2(__floatunsidf(x)); }
float __floatdisf(int64_t x) { return __truncdfsf2(__floatdidf(x)); }
float __floatundisf(uint64_t x) { return __truncdfsf2(__floatundidf(x)); }

int32_t  __fixdfsi(double a) { return (int32_t)df_to_i64(d2u(a)); }
uint32_t __fixunsdfsi(double a) { return (uint32_t)df_to_u64(d2u(a)); }
int64_t  __fixdfdi(double a) { return df_to_i64(d2u(a)); }
uint64_t __fixunsdfdi(double a) { return df_to_u64(d2u(a)); }

int32_t  __fixsfsi(float a) { return (int32_t)df_to_i64(sf_to_df_u(f2u(a))); }
uint32_t __fixunssfsi(float a) { return (uint32_t)df_to_u64(sf_to_df_u(f2u(a))); }
int64_t  __fixsfdi(float a) { return df_to_i64(sf_to_df_u(f2u(a))); }
uint64_t __fixunssfdi(float a) { return df_to_u64(sf_to_df_u(f2u(a))); }

int __eqdf2(double a, double b) { return df_cmp_u(d2u(a), d2u(b), 1); }
int __nedf2(double a, double b) { return df_cmp_u(d2u(a), d2u(b), 1); }
int __ltdf2(double a, double b) { return df_cmp_u(d2u(a), d2u(b), 1); }
int __ledf2(double a, double b) { return df_cmp_u(d2u(a), d2u(b), 1); }
int __gtdf2(double a, double b) { return df_cmp_u(d2u(a), d2u(b), -1); }
int __gedf2(double a, double b) { return df_cmp_u(d2u(a), d2u(b), -1); }
int __unorddf2(double a, double b) { return (df_isnan(d2u(a)) || df_isnan(d2u(b))) ? 1 : 0; }

int __eqsf2(float a, float b) { return df_cmp_u(sf_to_df_u(f2u(a)), sf_to_df_u(f2u(b)), 1); }
int __nesf2(float a, float b) { return df_cmp_u(sf_to_df_u(f2u(a)), sf_to_df_u(f2u(b)), 1); }
int __ltsf2(float a, float b) { return df_cmp_u(sf_to_df_u(f2u(a)), sf_to_df_u(f2u(b)), 1); }
int __lesf2(float a, float b) { return df_cmp_u(sf_to_df_u(f2u(a)), sf_to_df_u(f2u(b)), 1); }
int __gtsf2(float a, float b) { return df_cmp_u(sf_to_df_u(f2u(a)), sf_to_df_u(f2u(b)), -1); }
int __gesf2(float a, float b) { return df_cmp_u(sf_to_df_u(f2u(a)), sf_to_df_u(f2u(b)), -1); }
int __unordsf2(float a, float b) { return (sf_isnan(f2u(a)) || sf_isnan(f2u(b))) ? 1 : 0; }
