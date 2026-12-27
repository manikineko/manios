/* sudo [-k | -n] [COMMAND [ARG...]] -- runs COMMAND once the root password
 * is given; the 5 minutes after it, commands that ask for the root
 * password (pkg install, passwd) go through without asking.
 *
 *   sudo pkg install seq      asks once, runs pkg
 *   sudo -n COMMAND           never asks: fails unless the 5 minutes run
 *   sudo -k                   ends the 5 minutes at once
 *   sudo -v                   only asks (renews the 5 minutes)
 *
 * With no root password set (passwd sets one), sudo just runs the command.
 * Advisory, see <auth.h>: the kernel does not stop a program that ignores it. */
#include <auth.h>
#include <manios.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
	int i = 1, never_ask = 0, only_ask = 0;
	for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
		if (!strcmp(argv[i], "-k")) {
			auth_sudo_forget();
			if (i + 1 == argc) {
				return 0;
			}
		} else if (!strcmp(argv[i], "-n")) {
			never_ask = 1;
		} else if (!strcmp(argv[i], "-v")) {
			only_ask = 1;
		} else {
			break;
		}
	}
	if (i >= argc && !only_ask) {
		fprintf(stderr, "usage: sudo [-k | -n | -v] COMMAND [ARG...]\n");
		return 2;
	}
	if (auth_have_root() && !auth_sudo_valid()) {
		if (never_ask || auth_require("run a command as root") < 0) {
			fprintf(stderr, "sudo: %s\n", never_ask ? "a password is needed" : "not allowed");
			return 1;
		}
	}
	auth_sudo_grant();
	if (only_ask) {
		return 0;
	}
	char path[128];
	if (strchr(argv[i], '/')) {
		snprintf(path, sizeof path, "%s", argv[i]);
	} else {
		snprintf(path, sizeof path, "/bin/%s", argv[i]);
	}
	int pid = spawn(path, &argv[i]);
	if (pid < 0) {
		fprintf(stderr, "sudo: %s: cannot run it\n", argv[i]);
		return 127;
	}
	int status = 0;
	wait(pid, &status);
	return status & 255;
}
