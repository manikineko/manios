/* power.c -- see power.h. */
#include <errno.h>
#include <manios.h>
#include <power.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAXP 128

int power_stop_others(void)
{
	int fd = open("/dev/ps", OREAD);
	if (fd < 0) {
		return 0;
	}
	static char text[16384];
	size_t got = 0;
	long n;
	while (got < sizeof(text) - 1 && (n = read(fd, text + got, sizeof(text) - 1 - got)) > 0) {
		got += (size_t)n;
	}
	close(fd);
	text[got] = '\0';

	static int pid[MAXP], ppid[MAXP];
	int np = 0;
	for (char *line = text; *line && np < MAXP;) {
		char *end = strchr(line, '\n');
		if (end) {
			*end = '\0';
		}
		char *e1, *e2;
		long a = strtol(line, &e1, 10);
		long b = strtol(e1, &e2, 10);
		if (e1 != line && e2 != e1) { /* the header line has no numbers */
			pid[np] = (int)a;
			ppid[np++] = (int)b;
		}
		if (!end) {
			break;
		}
		line = end + 1;
	}
	/* This process and everything above it stays. */
	static char keep[MAXP];
	int cur = getpid();
	for (int guard = 0; guard < MAXP; guard++) {
		int found = -1;
		for (int i = 0; i < np; i++) {
			if (pid[i] == cur) {
				keep[i] = 1;
				found = i;
			}
		}
		if (found < 0 || ppid[found] <= 0 || ppid[found] == cur) {
			break;
		}
		cur = ppid[found];
	}
	int stopped = 0;
	for (int i = 0; i < np; i++) {
		if (!keep[i] && pid[i] > 1 && proc_kill(pid[i]) == 0) {
			stopped++;
		}
	}
	return stopped;
}

int power_now(int how, const char *who)
{
	const char *w = how == POWER_REBOOT ? "reboot" : "off";
	int fd = open("/dev/power", OWRITE);
	if (fd < 0 || write(fd, w, strlen(w)) != (long)strlen(w)) {
		fprintf(stderr, "%s: %s\n", who,
		        fd >= 0 && errno == ENODEV ? "this machine can't be turned off by ManiOS (no ACPI S5)"
		                                   : strerror(errno));
		return 1;
	}
	return 0;
}
