/* shutdown [-h | -p | -r] [-f] [now | +SECONDS] [MESSAGE...]
 * -h and -p power off (the default), -r restarts. With +SECONDS it counts
 * down on the console first (a message goes with it); the other processes
 * are then stopped (ManiOS has no signals: a hard stop) and /dev/power is
 * written. -f skips stopping them. */
#include <manios.h>
#include <power.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
	int how = POWER_OFF, force = 0, delay = 0, a = 1;
	for (; a < argc && argv[a][0] == '-'; a++) {
		if (!strcmp(argv[a], "-r")) {
			how = POWER_REBOOT;
		} else if (!strcmp(argv[a], "-h") || !strcmp(argv[a], "-p")) {
			how = POWER_OFF;
		} else if (!strcmp(argv[a], "-f")) {
			force = 1;
		} else {
			goto usage;
		}
	}
	if (a < argc) {
		if (!strcmp(argv[a], "now")) {
			a++;
		} else if (argv[a][0] == '+' && atoi(argv[a] + 1) >= 0 && argv[a][1]) {
			delay = atoi(argv[a] + 1);
			a++;
		} else {
			goto usage;
		}
	}
	const char *verb = how == POWER_REBOOT ? "restart" : "power off";
	if (a < argc) {
		printf("shutdown:");
		for (; a < argc; a++) {
			printf(" %s", argv[a]);
		}
		printf("\n");
	}
	for (int s = delay; s > 0; s--) {
		if (s == delay || s <= 5 || s % 10 == 0) {
			printf("shutdown: the system will %s in %d second%s\n", verb, s, s == 1 ? "" : "s");
		}
		sleep_ms(1000);
	}
	printf("shutdown: the system is going down (%s) now\n", verb);
	fflush(stdout);
	if (!force) {
		power_stop_others();
	}
	return power_now(how, "shutdown");
usage:
	fprintf(stderr, "usage: shutdown [-h | -p | -r] [-f] [now | +SECONDS] [MESSAGE...]\n");
	return 2;
}
