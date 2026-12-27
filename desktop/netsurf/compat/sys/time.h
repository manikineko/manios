#ifndef MANIOS_NS_SYS_TIME_H
#define MANIOS_NS_SYS_TIME_H

#include <sys/types.h>
#include <time.h>

struct timeval {
	time_t tv_sec;
	long   tv_usec;
};

struct timezone {
	int tz_minuteswest;
	int tz_dsttime;
};

typedef struct {
	unsigned long fds_bits[4];
} fd_set;

#define FD_SETSIZE 128
#define FD_ZERO(s)     do { (s)->fds_bits[0]=(s)->fds_bits[1]=(s)->fds_bits[2]=(s)->fds_bits[3]=0; } while (0)
#define FD_SET(d, s)   do { if ((d) >= 0 && (d) < FD_SETSIZE) (s)->fds_bits[(d)/32] |= (1ul << ((d)%32)); } while (0)
#define FD_CLR(d, s)   do { if ((d) >= 0 && (d) < FD_SETSIZE) (s)->fds_bits[(d)/32] &= ~(1ul << ((d)%32)); } while (0)
#define FD_ISSET(d, s) (((d) >= 0 && (d) < FD_SETSIZE) && (((s)->fds_bits[(d)/32] & (1ul << ((d)%32))) != 0))

#define timercmp(a, b, cmp) \
	(((a)->tv_sec == (b)->tv_sec) ? ((a)->tv_usec cmp (b)->tv_usec) : ((a)->tv_sec cmp (b)->tv_sec))
#define timerisset(t) ((t)->tv_sec || (t)->tv_usec)
#define timerclear(t) ((t)->tv_sec = (t)->tv_usec = 0)
#define timeradd(a, b, res) do { \
	(res)->tv_sec = (a)->tv_sec + (b)->tv_sec; \
	(res)->tv_usec = (a)->tv_usec + (b)->tv_usec; \
	if ((res)->tv_usec >= 1000000) { (res)->tv_sec++; (res)->tv_usec -= 1000000; } \
} while (0)
#define timersub(a, b, res) do { \
	(res)->tv_sec = (a)->tv_sec - (b)->tv_sec; \
	(res)->tv_usec = (a)->tv_usec - (b)->tv_usec; \
	if ((res)->tv_usec < 0) { (res)->tv_sec--; (res)->tv_usec += 1000000; } \
} while (0)

int gettimeofday(struct timeval *tv, void *tz);
int select(int nfds, fd_set *rfds, fd_set *wfds, fd_set *efds, struct timeval *tv);

#endif
