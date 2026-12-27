/* date -- show or set the clock (UTC).
 *
 *   date                       2026-12-15 08:30:00 UTC
 *   date +%s                   seconds since 1970
 *   date -s "2026-12-15 08:30" set date and time (seconds optional)
 *   date -s 08:30[:SS]         set the time, keep the date
 *   date -s @SECONDS           set it from seconds since 1970
 *
 * For a machine whose clock battery is flat, or whose BIOS has no clock
 * setting: the time is kept until the next boot, and written to the CMOS
 * clock too, where that keeps time. */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static long days_from_civil(long y, long m, long d)
{
	y -= m <= 2;
	long era = (y >= 0 ? y : y - 399) / 400;
	long yoe = y - era * 400;
	long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
	long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + doe - 719468;
}

static void civil_from_days(long z, long *y, long *m, long *d)
{
	z += 719468;
	long era = (z >= 0 ? z : z - 146096) / 146097;
	long doe = z - era * 146097;
	long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	long mp = (5 * doy + 2) / 153;
	*d = doy - (153 * mp + 2) / 5 + 1;
	*m = mp < 10 ? mp + 3 : mp - 9;
	*y = yoe + era * 400 + (*m <= 2);
}

static long now(void)
{
	char buf[24];
	int fd = open("/dev/time", O_RDONLY);
	long n = fd >= 0 ? read(fd, buf, sizeof(buf) - 1) : -1;
	if (fd >= 0) {
		close(fd);
	}
	if (n <= 0) {
		return -1;
	}
	buf[n] = '\0';
	return strtol(buf, NULL, 10);
}

static int valid(long y, long mo, long d, long h, long mi, long s)
{
	static const int dim[12] = { 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
	if (y < 1970 || y > 2105 || mo < 1 || mo > 12 || d < 1 || d > dim[mo - 1]) {
		return 0;
	}
	if (mo == 2 && d == 29 && !((y % 4 == 0 && y % 100) || y % 400 == 0)) {
		return 0;
	}
	return h >= 0 && h < 24 && mi >= 0 && mi < 60 && s >= 0 && s < 60;
}

int main(int argc, char **argv)
{
	long t = now();
	if (argc >= 3 && !strcmp(argv[1], "-s")) {
		char *a = argv[2];
		long y, mo, d, h = 0, mi = 0, s = 0, secs;
		if (a[0] == '@') {
			secs = strtol(a + 1, NULL, 10);
		} else {
			int n = sscanf(a, "%ld-%ld-%ld %ld:%ld:%ld", &y, &mo, &d, &h, &mi, &s);
			if (n < 5) {
				s = 0;
				n = sscanf(a, "%ld-%ld-%ld %ld:%ld", &y, &mo, &d, &h, &mi) == 5 ? 5 : 0;
			}
			if (n < 5 && sscanf(a, "%ld-%ld-%ld", &y, &mo, &d) == 3) {
				h = mi = s = 0;
				n = 5;
			}
			if (n < 5) { /* HH:MM[:SS] only: today's date */
				s = 0;
				if (sscanf(a, "%ld:%ld:%ld", &h, &mi, &s) < 2 || t < 0) {
					fprintf(stderr, "date: usage: date -s \"YYYY-MM-DD HH:MM[:SS]\" | HH:MM[:SS] | @SECONDS\n");
					return 2;
				}
				civil_from_days(t / 86400, &y, &mo, &d);
			}
			if (!valid(y, mo, d, h, mi, s)) {
				fprintf(stderr, "date: not a valid date and time (1970-2105): %s\n", a);
				return 2;
			}
			secs = days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + s;
		}
		char text[16];
		int len = snprintf(text, sizeof(text), "%ld\n", secs);
		int fd = open("/dev/time", O_WRONLY);
		if (fd < 0 || write(fd, text, (size_t)len) != len) {
			fprintf(stderr, "date: cannot set the clock\n");
			return 1;
		}
		close(fd);
		t = secs;
	} else if (argc >= 2 && strcmp(argv[1], "+%s")) {
		fprintf(stderr, "usage: date [+%%s | -s \"YYYY-MM-DD HH:MM[:SS]\" | -s HH:MM | -s @SECONDS]\n");
		return 2;
	}
	if (t < 0) {
		fprintf(stderr, "date: no clock (/dev/time)\n");
		return 1;
	}
	if (argc >= 2 && !strcmp(argv[1], "+%s")) {
		printf("%ld\n", t);
		return 0;
	}
	long y, mo, d;
	civil_from_days(t / 86400, &y, &mo, &d);
	long r = t % 86400;
	printf("%04ld-%02ld-%02ld %02ld:%02ld:%02ld UTC\n", y, mo, d, r / 3600, r / 60 % 60, r % 60);
	return 0;
}
