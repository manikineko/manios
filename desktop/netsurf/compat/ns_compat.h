#ifndef MANIOS_NS_COMPAT_H
#define MANIOS_NS_COMPAT_H

#ifndef __MANIOS__
#define __MANIOS__ 1
#endif

#ifndef _ALIGNED
#define _ALIGNED __attribute__((aligned))
#endif

#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include <limits.h>
#include <time.h>
#include <errno.h>

#ifndef NETSURF_BUILTIN_LOG_FILTER
#define NETSURF_BUILTIN_LOG_FILTER "level:ERROR"
#endif
#ifndef NETSURF_BUILTIN_VERBOSE_FILTER
#define NETSURF_BUILTIN_VERBOSE_FILTER "level:VERBOSE"
#endif
#ifndef NETSURF_HOMEPAGE
#define NETSURF_HOMEPAGE "https://en.wikipedia.org/wiki/Operating_system"
#endif
#ifndef NETSURF_UA_FORMAT_STRING
#define NETSURF_UA_FORMAT_STRING "NetSurf/%d.%d (%s)"
#endif

#ifndef PATH_MAX
#define PATH_MAX 512
#endif
#ifndef NAME_MAX
#define NAME_MAX 255
#endif
#ifndef RAND_MAX
#define RAND_MAX 0x7FFFFFFF
#endif

#ifndef EAFNOSUPPORT
#define EAFNOSUPPORT 97
#endif
#ifndef EWOULDBLOCK
#define EWOULDBLOCK EAGAIN
#endif
#ifndef EOPNOTSUPP
#define EOPNOTSUPP 95
#endif
#ifndef ENOTSUP
#define ENOTSUP EOPNOTSUPP
#endif

#ifndef CLOCK_REALTIME
#define CLOCK_REALTIME  0
#define CLOCK_MONOTONIC 1
#endif

struct tm {
	int tm_sec;
	int tm_min;
	int tm_hour;
	int tm_mday;
	int tm_mon;
	int tm_year;
	int tm_wday;
	int tm_yday;
	int tm_isdst;
};

struct tm *gmtime(const time_t *t);
struct tm *gmtime_r(const time_t *t, struct tm *res);
struct tm *localtime(const time_t *t);
struct tm *localtime_r(const time_t *t, struct tm *res);
time_t mktime(struct tm *tm);
size_t strftime(char *buf, size_t max, const char *fmt, const struct tm *tm);
char *ctime(const time_t *t);
int clock_gettime(int clk_id, struct timespec *tp);

double strtod(const char *s, char **end);
float  strtof(const char *s, char **end);
double atof(const char *s);
int rand(void);
void srand(unsigned int seed);
int sscanf(const char *str, const char *fmt, ...);

/* NetSurf / POSIX helpers */
char *setlocale(int cat, const char *loc);

#endif
