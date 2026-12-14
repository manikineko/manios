/* Freestanding POSIX + Math compatibility layer for NetSurf on ManiOS (i386).
 * Pure integer + soft-float (zero x87 FPU instructions). */
#include "ns_compat.h"
#include <ctype.h>
#include <errno.h>
#include <iconv.h>
#include <inttypes.h>
#include <manios.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <sys/utsname.h>

/* --- Time & Calendar --- */

static uint64_t read_uptime_ms(void)
{
	return (uint64_t)uptime_ms();
}

int gettimeofday(struct timeval *tv, void *tz)
{
	(void)tz;
	if (!tv) return -1;
	time_t sec = time(NULL);
	uint64_t up = read_uptime_ms();
	tv->tv_sec = (sec > 0) ? sec : (time_t)(up / 1000ULL);
	tv->tv_usec = (long)((up % 1000ULL) * 1000ULL);
	return 0;
}

int clock_gettime(int clk_id, struct timespec *tp)
{
	if (!tp) return -1;
	uint64_t up = read_uptime_ms();
	if (clk_id == CLOCK_MONOTONIC) {
		tp->tv_sec = (time_t)(up / 1000ULL);
		tp->tv_nsec = (long)((up % 1000ULL) * 1000000ULL);
	} else {
		time_t sec = time(NULL);
		tp->tv_sec = (sec > 0) ? sec : (time_t)(up / 1000ULL);
		tp->tv_nsec = (long)((up % 1000ULL) * 1000000ULL);
	}
	return 0;
}

int select(int nfds, fd_set *rfds, fd_set *wfds, fd_set *efds, struct timeval *tv)
{
	(void)nfds; (void)rfds; (void)wfds; (void)efds;
	if (tv) {
		int ms = (int)(tv->tv_sec * 1000 + tv->tv_usec / 1000);
		if (ms > 0) {
			struct zkt_pollfd dummy = { -1, 0 };
			poll(&dummy, 0, ms > 50 ? 50 : ms);
		}
	}
	return 0;
}

static void civil_from_days(int64_t z, int *y, int *m, int *d, int *wday, int *yday)
{
	int wd = (int)((z + 4) % 7);
	if (wd < 0) wd += 7;
	*wday = wd;
	z += 719468;
	int64_t era = (z >= 0 ? z : z - 146096) / 146097;
	unsigned doe = (unsigned)(z - era * 146097);
	unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	int64_t yr = (int64_t)yoe + era * 400;
	unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	unsigned mp = (5 * doy + 2) / 153;
	unsigned day = doy - (153 * mp + 2) / 5 + 1;
	unsigned mon = mp + (mp < 10 ? 3 : -9);
	yr += (mon <= 2);
	*y = (int)yr;
	*m = (int)mon;
	*d = (int)day;
	static const int MDAY[12] = { 0,31,59,90,120,151,181,212,243,273,304,334 };
	bool leap = ((yr % 4 == 0) && (yr % 100 != 0 || yr % 400 == 0));
	*yday = MDAY[mon - 1] + (int)day - 1 + (leap && mon > 2 ? 1 : 0);
}

static int64_t days_from_civil(int y, int m, int d)
{
	y -= (m <= 2);
	int64_t era = (y >= 0 ? y : y - 399) / 400;
	unsigned yoe = (unsigned)(y - era * 400);
	unsigned doy = (153 * (unsigned)(m + (m > 2 ? -3 : 9)) + 2) / 5 + (unsigned)d - 1;
	unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + (int64_t)doe - 719468;
}

struct tm *gmtime_r(const time_t *t, struct tm *res)
{
	if (!t || !res) return NULL;
	int64_t sec = (int64_t)*t;
	int64_t days = sec / 86400;
	int64_t rem = sec % 86400;
	if (rem < 0) { rem += 86400; days--; }
	int y, m, d, wd, yd;
	civil_from_days(days, &y, &m, &d, &wd, &yd);
	res->tm_year = y - 1900;
	res->tm_mon = m - 1;
	res->tm_mday = d;
	res->tm_hour = (int)(rem / 3600);
	res->tm_min = (int)((rem % 3600) / 60);
	res->tm_sec = (int)(rem % 60);
	res->tm_wday = wd;
	res->tm_yday = yd;
	res->tm_isdst = 0;
	return res;
}

struct tm *gmtime(const time_t *t)
{
	static struct tm st;
	return gmtime_r(t, &st);
}

struct tm *localtime_r(const time_t *t, struct tm *res)
{
	return gmtime_r(t, res);
}

struct tm *localtime(const time_t *t)
{
	return gmtime(t);
}

time_t mktime(struct tm *tm)
{
	if (!tm) return (time_t)-1;
	int y = tm->tm_year + 1900;
	int m = tm->tm_mon + 1;
	while (m > 12) { m -= 12; y++; }
	while (m < 1) { m += 12; y--; }
	int64_t days = days_from_civil(y, m, tm->tm_mday);
	return (time_t)(days * 86400LL + (int64_t)tm->tm_hour * 3600LL +
	                (int64_t)tm->tm_min * 60LL + (int64_t)tm->tm_sec);
}

size_t strftime(char *buf, size_t max, const char *fmt, const struct tm *tm)
{
	static const char *const WDAY[7] = { "Sun","Mon","Tue","Wed","Thu","Fri","Sat" };
	static const char *const MON[12] = { "Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec" };
	if (!buf || !max || !fmt || !tm) return 0;
	size_t o = 0;
	for (const char *p = fmt; *p && o + 1 < max; p++) {
		if (*p != '%' || !p[1]) { buf[o++] = *p; continue; }
		p++;
		char tmp[32];
		tmp[0] = 0;
		switch (*p) {
		case 'Y': snprintf(tmp, sizeof(tmp), "%04d", tm->tm_year + 1900); break;
		case 'm': snprintf(tmp, sizeof(tmp), "%02d", tm->tm_mon + 1); break;
		case 'd': snprintf(tmp, sizeof(tmp), "%02d", tm->tm_mday); break;
		case 'H': snprintf(tmp, sizeof(tmp), "%02d", tm->tm_hour); break;
		case 'M': snprintf(tmp, sizeof(tmp), "%02d", tm->tm_min); break;
		case 'S': snprintf(tmp, sizeof(tmp), "%02d", tm->tm_sec); break;
		case 'a': snprintf(tmp, sizeof(tmp), "%s", WDAY[tm->tm_wday >= 0 && tm->tm_wday < 7 ? tm->tm_wday : 0]); break;
		case 'b': snprintf(tmp, sizeof(tmp), "%s", MON[tm->tm_mon >= 0 && tm->tm_mon < 12 ? tm->tm_mon : 0]); break;
		case '%': tmp[0] = '%'; tmp[1] = 0; break;
		default:  tmp[0] = *p; tmp[1] = 0; break;
		}
		for (size_t k = 0; tmp[k] && o + 1 < max; k++) buf[o++] = tmp[k];
	}
	buf[o] = 0;
	return o;
}

char *ctime(const time_t *t)
{
	static char cbuf[32];
	struct tm tm;
	if (!gmtime_r(t, &tm)) return NULL;
	strftime(cbuf, sizeof(cbuf), "%a %b %d %H:%M:%S %Y\n", &tm);
	return cbuf;
}

int uname(struct utsname *buf)
{
	if (!buf) return -1;
	snprintf(buf->sysname, sizeof(buf->sysname), "ManiOS");
	snprintf(buf->nodename, sizeof(buf->nodename), "manios");
	snprintf(buf->release, sizeof(buf->release), "0.31.0");
	snprintf(buf->version, sizeof(buf->version), "ZKT");
	snprintf(buf->machine, sizeof(buf->machine), "i386");
	return 0;
}

/* --- Random, Strings, Numbers --- */

static uint32_t g_rng_state = 0x12345678u;

void srand(unsigned int seed) { g_rng_state = seed ? seed : 1u; }

int rand(void)
{
	uint32_t x = g_rng_state;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	g_rng_state = x;
	return (int)(x & 0x7FFFFFFFu);
}

intmax_t strtoimax(const char *s, char **end, int base)
{
	return (intmax_t)strtoll(s, end, base);
}

uintmax_t strtoumax(const char *s, char **end, int base)
{
	return (uintmax_t)strtoull(s, end, base);
}

double strtod(const char *s, char **end)
{
	const char *p = s;
	while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
	bool neg = false;
	if (*p == '-') { neg = true; p++; }
	else if (*p == '+') p++;

	double val = 0.0;
	bool any = false;
	while (*p >= '0' && *p <= '9') {
		val = val * 10.0 + (double)(*p - '0');
		p++;
		any = true;
	}
	if (*p == '.') {
		p++;
		double scale = 0.1;
		while (*p >= '0' && *p <= '9') {
			val += (double)(*p - '0') * scale;
			scale *= 0.1;
			p++;
			any = true;
		}
	}
	if (any && (*p == 'e' || *p == 'E')) {
		const char *ep = p + 1;
		bool eneg = false;
		if (*ep == '-') { eneg = true; ep++; }
		else if (*ep == '+') ep++;
		if (*ep >= '0' && *ep <= '9') {
			int expv = 0;
			while (*ep >= '0' && *ep <= '9') {
				if (expv < 300) expv = expv * 10 + (*ep - '0');
				ep++;
			}
			p = ep;
			double p10 = 1.0;
			for (int i = 0; i < expv; i++) p10 *= 10.0;
			if (eneg) val /= p10;
			else val *= p10;
		}
	}
	if (end) *end = (char *)(any ? p : s);
	return neg ? -val : val;
}

float strtof(const char *s, char **end)
{
	return (float)strtod(s, end);
}

double atof(const char *s)
{
	return strtod(s, NULL);
}

int sscanf(const char *str, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	int matched = 0;
	const char *s = str;
	const char *f = fmt;
	while (*f && *s) {
		if (isspace((unsigned char)*f)) {
			while (isspace((unsigned char)*s)) s++;
			f++;
			continue;
		}
		if (*f != '%') {
			if (*s != *f) break;
			s++; f++;
			continue;
		}
		f++;
		bool suppress = false;
		if (*f == '*') { suppress = true; f++; }
		int width = 0;
		while (*f >= '0' && *f <= '9') { width = width * 10 + (*f - '0'); f++; }
		int lmod = 0;
		while (*f == 'l' || *f == 'h') { if (*f == 'l') lmod++; f++; }
		if (*f == 'd' || *f == 'i' || *f == 'u' || *f == 'x' || *f == 'X') {
			while (isspace((unsigned char)*s)) s++;
			int base = (*f == 'x' || *f == 'X') ? 16 : (*f == 'i' ? 0 : 10);
			char tmp[64];
			size_t n = 0;
			int lim = (width > 0 && width < 63) ? width : 63;
			if ((*s == '-' || *s == '+') && (int)n < lim) tmp[n++] = *s++;
			while (*s && (int)n < lim) {
				char c = *s;
				bool ok = (base == 16) ? isxdigit((unsigned char)c)
				        : (base == 10) ? isdigit((unsigned char)c)
				        : (isxdigit((unsigned char)c) || c == 'x' || c == 'X');
				if (!ok) break;
				tmp[n++] = *s++;
			}
			tmp[n] = 0;
			if (n == 0) break;
			char *ep = NULL;
			if (*f == 'u' || *f == 'x' || *f == 'X') {
				unsigned long long v = strtoull(tmp, &ep, base);
				if (ep == tmp) break;
				if (!suppress) {
					if (lmod >= 2) *va_arg(ap, unsigned long long *) = v;
					else if (lmod == 1) *va_arg(ap, unsigned long *) = (unsigned long)v;
					else *va_arg(ap, unsigned int *) = (unsigned int)v;
					matched++;
				}
			} else {
				long long v = strtoll(tmp, &ep, base);
				if (ep == tmp) break;
				if (!suppress) {
					if (lmod >= 2) *va_arg(ap, long long *) = v;
					else if (lmod == 1) *va_arg(ap, long *) = (long)v;
					else *va_arg(ap, int *) = (int)v;
					matched++;
				}
			}
			f++;
		} else if (*f == 'f' || *f == 'g' || *f == 'e') {
			while (isspace((unsigned char)*s)) s++;
			char *ep = NULL;
			double v = strtod(s, &ep);
			if (ep == s) break;
			s = ep;
			if (!suppress) {
				if (lmod >= 1) *va_arg(ap, double *) = v;
				else *va_arg(ap, float *) = (float)v;
				matched++;
			}
			f++;
		} else if (*f == 's') {
			while (isspace((unsigned char)*s)) s++;
			char *dst = suppress ? NULL : va_arg(ap, char *);
			int n = 0;
			while (*s && !isspace((unsigned char)*s) && (!width || n < width)) {
				if (dst) dst[n] = *s;
				n++; s++;
			}
			if (n == 0) break;
			if (dst) { dst[n] = 0; matched++; }
			f++;
		} else if (*f == 'c') {
			int cnt = width ? width : 1;
			char *dst = suppress ? NULL : va_arg(ap, char *);
			int n = 0;
			while (*s && n < cnt) {
				if (dst) dst[n] = *s;
				n++; s++;
			}
			if (n < cnt) break;
			if (dst) matched++;
			f++;
		} else if (*f == 'n') {
			if (!suppress) *va_arg(ap, int *) = (int)(s - str);
			f++;
		} else {
			break;
		}
	}
	va_end(ap);
	return matched;
}

/* --- Math Library (Pure Soft-Float, Zero x87 FPU) --- */

static inline uint64_t dbl_bits(double x) { union { double d; uint64_t u; } v = { x }; return v.u; }
static inline double bits_dbl(uint64_t u) { union { uint64_t u; double d; } v = { u }; return v.d; }

int ns_isnan(double x)
{
	uint64_t u = dbl_bits(x);
	return ((u & 0x7FF0000000000000ULL) == 0x7FF0000000000000ULL) &&
	       ((u & 0x000FFFFFFFFFFFFFULL) != 0);
}

int ns_isinf(double x)
{
	uint64_t u = dbl_bits(x);
	return ((u & 0x7FFFFFFFFFFFFFFFULL) == 0x7FF0000000000000ULL);
}

int ns_isfinite(double x)
{
	uint64_t u = dbl_bits(x);
	return ((u & 0x7FF0000000000000ULL) != 0x7FF0000000000000ULL);
}

double fabs(double x) { return bits_dbl(dbl_bits(x) & 0x7FFFFFFFFFFFFFFFULL); }
float  fabsf(float x) { return (float)fabs((double)x); }

double trunc(double x)
{
	if (!ns_isfinite(x)) return x;
	if (fabs(x) >= 4503599627370496.0) return x; /* >= 2^52 */
	return (double)(int64_t)x;
}

double floor(double x)
{
	double t = trunc(x);
	return (x < t) ? (t - 1.0) : t;
}

float floorf(float x) { return (float)floor((double)x); }

double ceil(double x)
{
	double t = trunc(x);
	return (x > t) ? (t + 1.0) : t;
}

float ceilf(float x) { return (float)ceil((double)x); }

double round(double x)
{
	return (x >= 0.0) ? floor(x + 0.5) : ceil(x - 0.5);
}

float roundf(float x) { return (float)round((double)x); }

double fmod(double x, double y)
{
	if (y == 0.0 || !ns_isfinite(x) || ns_isnan(y)) return NAN;
	double q = trunc(x / y);
	return x - q * y;
}

double sqrt(double x)
{
	if (x <= 0.0) return (x == 0.0) ? 0.0 : NAN;
	if (!ns_isfinite(x)) return x;
	uint64_t u = dbl_bits(x);
	u = (u >> 1) + (0x3FF0000000000000ULL >> 1);
	double g = bits_dbl(u);
	for (int i = 0; i < 6; i++) g = 0.5 * (g + x / g);
	return g;
}

float sqrtf(float x) { return (float)sqrt((double)x); }

double ldexp(double x, int e)
{
	if (x == 0.0 || !ns_isfinite(x)) return x;
	while (e > 0) { x *= 2.0; e--; }
	while (e < 0) { x *= 0.5; e++; }
	return x;
}

double frexp(double x, int *e)
{
	if (x == 0.0) { if (e) *e = 0; return 0.0; }
	int ex = 0;
	double ax = fabs(x);
	while (ax >= 1.0) { ax *= 0.5; ex++; }
	while (ax < 0.5)  { ax *= 2.0; ex--; }
	if (e) *e = ex;
	return (x < 0.0) ? -ax : ax;
}

double exp(double x)
{
	if (x > 700.0) return HUGE_VAL;
	if (x < -700.0) return 0.0;
	int k = (int)round(x / M_LN2);
	double r = x - (double)k * M_LN2;
	double term = 1.0, sum = 1.0;
	for (int i = 1; i <= 14; i++) {
		term = term * r / (double)i;
		sum += term;
	}
	return ldexp(sum, k);
}

double log(double x)
{
	if (x <= 0.0) return (x == 0.0) ? -HUGE_VAL : NAN;
	int e = 0;
	double m = frexp(x, &e);
	double y = (m - 1.0) / (m + 1.0);
	double y2 = y * y;
	double sum = 0.0, p = y;
	for (int i = 1; i <= 17; i += 2) {
		sum += p / (double)i;
		p *= y2;
	}
	return 2.0 * sum + (double)e * M_LN2;
}

double pow(double x, double y)
{
	if (y == 0.0) return 1.0;
	if (x == 0.0) return (y > 0.0) ? 0.0 : HUGE_VAL;
	if (y == floor(y) && fabs(y) < 1000.0) {
		int n = (int)y;
		bool neg = (n < 0);
		if (neg) n = -n;
		double r = 1.0, b = x;
		while (n > 0) {
			if (n & 1) r *= b;
			b *= b;
			n >>= 1;
		}
		return neg ? (1.0 / r) : r;
	}
	if (x < 0.0) return NAN;
	return exp(y * log(x));
}

double sin(double x)
{
	x = fmod(x, 2.0 * M_PI);
	if (x > M_PI) x -= 2.0 * M_PI;
	if (x < -M_PI) x += 2.0 * M_PI;
	if (x > M_PI_2) x = M_PI - x;
	if (x < -M_PI_2) x = -M_PI - x;
	double x2 = x * x;
	double term = x, sum = x;
	for (int i = 1; i <= 7; i++) {
		term = -term * x2 / (double)((2 * i) * (2 * i + 1));
		sum += term;
	}
	return sum;
}

double cos(double x) { return sin(x + M_PI_2); }

double tan(double x)
{
	double c = cos(x);
	return (fabs(c) < 1e-12) ? HUGE_VAL : (sin(x) / c);
}

double atan(double x)
{
	bool neg = (x < 0.0);
	if (neg) x = -x;
	bool inv = (x > 1.0);
	if (inv) x = 1.0 / x;
	double x2 = x * x;
	double sum = 0.0, p = x;
	for (int i = 0; i < 12; i++) {
		double t = p / (double)(2 * i + 1);
		sum += (i & 1) ? -t : t;
		p *= x2;
	}
	if (inv) sum = M_PI_2 - sum;
	return neg ? -sum : sum;
}

double atan2(double y, double x)
{
	if (x > 0.0) return atan(y / x);
	if (x < 0.0) return (y >= 0.0) ? (atan(y / x) + M_PI) : (atan(y / x) - M_PI);
	return (y > 0.0) ? M_PI_2 : (y < 0.0 ? -M_PI_2 : 0.0);
}

/* --- Minimal iconv (UTF-8 <-> UTF-8 / ISO-8859-1 / ASCII / UCS-4) --- */

enum ns_iconv_mode {
	IC_COPY = 1,
	IC_LATIN1_TO_UTF8 = 2,
	IC_UTF8_TO_LATIN1 = 3,
	IC_UTF8_TO_UCS4 = 4,
	IC_UCS4_TO_UTF8 = 5
};

static bool is_utf8_name(const char *s)
{
	return s && (strcasecmp(s, "UTF-8") == 0 || strcasecmp(s, "UTF8") == 0 ||
	             strncasecmp(s, "UTF-8//", 7) == 0);
}

static bool is_ucs4_name(const char *s)
{
	return s && (strncasecmp(s, "UCS-4", 5) == 0 || strncasecmp(s, "UTF-32", 6) == 0);
}

iconv_t iconv_open(const char *tocode, const char *fromcode)
{
	if (is_utf8_name(tocode) && is_utf8_name(fromcode)) return (iconv_t)(uintptr_t)IC_COPY;
	if (is_ucs4_name(tocode) && is_utf8_name(fromcode)) return (iconv_t)(uintptr_t)IC_UTF8_TO_UCS4;
	if (is_utf8_name(tocode) && is_ucs4_name(fromcode)) return (iconv_t)(uintptr_t)IC_UCS4_TO_UTF8;
	if (is_utf8_name(tocode)) return (iconv_t)(uintptr_t)IC_LATIN1_TO_UTF8;
	if (is_utf8_name(fromcode)) return (iconv_t)(uintptr_t)IC_UTF8_TO_LATIN1;
	return (iconv_t)(uintptr_t)IC_COPY;
}

int iconv_close(iconv_t cd)
{
	(void)cd;
	return 0;
}

size_t iconv(iconv_t cd, char **inbuf, size_t *inbytesleft, char **outbuf, size_t *outbytesleft)
{
	if (!inbuf || !*inbuf || !inbytesleft || !outbuf || !*outbuf || !outbytesleft) return 0;
	int mode = (int)(uintptr_t)cd;
	const uint8_t *in = (const uint8_t *)*inbuf;
	uint8_t *out = (uint8_t *)*outbuf;
	size_t inl = *inbytesleft, outl = *outbytesleft;

	while (inl > 0) {
		if (mode == IC_COPY) {
			if (outl < 1) { errno = E2BIG; break; }
			*out++ = *in++; inl--; outl--;
		} else if (mode == IC_LATIN1_TO_UTF8) {
			uint8_t b = *in;
			if (b < 0x80) {
				if (outl < 1) { errno = E2BIG; break; }
				*out++ = b; outl--;
			} else {
				if (outl < 2) { errno = E2BIG; break; }
				*out++ = (uint8_t)(0xC0 | (b >> 6));
				*out++ = (uint8_t)(0x80 | (b & 0x3F));
				outl -= 2;
			}
			in++; inl--;
		} else if (mode == IC_UTF8_TO_LATIN1) {
			if (outl < 1) { errno = E2BIG; break; }
			uint8_t b = *in++; inl--;
			if (b < 0x80) {
				*out++ = b; outl--;
			} else if ((b & 0xE0) == 0xC0 && inl >= 1) {
				uint32_t cp = ((uint32_t)(b & 0x1F) << 6) | (in[0] & 0x3F);
				in++; inl--;
				*out++ = (cp < 256) ? (uint8_t)cp : '?';
				outl--;
			} else {
				while (inl > 0 && (*in & 0xC0) == 0x80) { in++; inl--; }
				*out++ = '?'; outl--;
			}
		} else if (mode == IC_UTF8_TO_UCS4) {
			if (outl < 4) { errno = E2BIG; break; }
			uint32_t cp = *in++; inl--;
			if ((cp & 0xE0) == 0xC0 && inl >= 1) {
				cp = ((cp & 0x1F) << 6) | (in[0] & 0x3F); in++; inl--;
			} else if ((cp & 0xF0) == 0xE0 && inl >= 2) {
				cp = ((cp & 0x0F) << 12) | ((uint32_t)(in[0] & 0x3F) << 6) | (in[1] & 0x3F); in += 2; inl -= 2;
			} else if ((cp & 0xF8) == 0xF0 && inl >= 3) {
				cp = ((cp & 0x07) << 18) | ((uint32_t)(in[0] & 0x3F) << 12) |
				     ((uint32_t)(in[1] & 0x3F) << 6) | (in[2] & 0x3F); in += 3; inl -= 3;
			}
			memcpy(out, &cp, 4); out += 4; outl -= 4;
		} else if (mode == IC_UCS4_TO_UTF8) {
			if (inl < 4) break;
			uint32_t cp;
			memcpy(&cp, in, 4);
			if (cp < 0x80) {
				if (outl < 1) { errno = E2BIG; break; }
				*out++ = (uint8_t)cp; outl--;
			} else if (cp < 0x800) {
				if (outl < 2) { errno = E2BIG; break; }
				*out++ = (uint8_t)(0xC0 | (cp >> 6));
				*out++ = (uint8_t)(0x80 | (cp & 0x3F)); outl -= 2;
			} else if (cp < 0x10000) {
				if (outl < 3) { errno = E2BIG; break; }
				*out++ = (uint8_t)(0xE0 | (cp >> 12));
				*out++ = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
				*out++ = (uint8_t)(0x80 | (cp & 0x3F)); outl -= 3;
			} else {
				if (outl < 4) { errno = E2BIG; break; }
				*out++ = (uint8_t)(0xF0 | (cp >> 18));
				*out++ = (uint8_t)(0x80 | ((cp >> 12) & 0x3F));
				*out++ = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
				*out++ = (uint8_t)(0x80 | (cp & 0x3F)); outl -= 4;
			}
			in += 4; inl -= 4;
		}
	}
	*inbuf = (char *)in;
	*inbytesleft = inl;
	*outbuf = (char *)out;
	*outbytesleft = outl;
	return (inl > 0) ? (size_t)-1 : 0;
}

/* --- Plain-file gz* wrappers for NetSurf Messages / hashtable loading --- */

#include <zlib.h>

gzFile gzopen(const char *path, const char *mode)
{
	if (!path) return NULL;
	const char *m = (mode && mode[0] == 'w') ? "wb" : "rb";
	return (gzFile)fopen(path, m);
}

char *gzgets(gzFile file, char *buf, int len)
{
	if (!file || !buf || len <= 0) return NULL;
	return fgets(buf, len, (FILE *)file);
}

int gzclose(gzFile file)
{
	if (!file) return 0;
	return fclose((FILE *)file);
}

/* --- Excluded NetSurf printing / PDF globals & stub --- */

bool html_redraw_printing = false;
int html_redraw_printing_border = 0;
bool html_redraw_printing_top_cropped = false;

int save_pdf(const char *path)
{
	(void)path;
	return 1; /* NSERROR_NOT_IMPLEMENTED / error */
}
