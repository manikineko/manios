/* passwd -- sets or changes the root password (see <auth.h>).
 *
 * With a root password set, the old one is asked first. With none set,
 * the new one is simply taken. `passwd -d` removes the root password
 * (asks for it first): then nothing asks. */
#include <auth.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
	int remove_it = argc == 2 && !strcmp(argv[1], "-d");
	if (argc > 2 || (argc == 2 && !remove_it)) {
		fprintf(stderr, "usage: passwd [-d]\n");
		return 2;
	}
	if (!auth_root_file()) {
		fprintf(stderr, "passwd: no system disk with a manios directory to keep it on\n");
		return 1;
	}
	if (auth_have_root()) {
		char old[AUTH_PW_MAX];
		if (auth_read_secret("current root password: ", old, sizeof old) < 0 || !auth_check_root(old)) {
			fprintf(stderr, "passwd: wrong password\n");
			return 1;
		}
		memset(old, 0, sizeof old);
	} else if (remove_it) {
		fprintf(stderr, "passwd: there is no root password\n");
		return 1;
	}
	if (remove_it) {
		remove(auth_root_file());
		auth_sudo_forget();
		printf("passwd: the root password is removed\n");
		return 0;
	}
	char a[AUTH_PW_MAX], b[AUTH_PW_MAX];
	if (auth_read_secret("new root password: ", a, sizeof a) < 0 || auth_read_secret("again: ", b, sizeof b) < 0) {
		return 1;
	}
	if (strcmp(a, b) || !a[0]) {
		fprintf(stderr, "passwd: the two differ (or are empty); nothing changed\n");
		return 1;
	}
	int rc = auth_set_root(a);
	memset(a, 0, sizeof a);
	memset(b, 0, sizeof b);
	if (rc < 0) {
		fprintf(stderr, "passwd: could not write %s\n", auth_root_file());
		return 1;
	}
	printf("passwd: the root password is set\n");
	return 0;
}
