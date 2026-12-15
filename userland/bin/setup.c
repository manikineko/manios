/* setup -- finishes an installation at its first start (0.30.0,
 * ADR-0011), as Debian's base-config once did.
 *
 * install writes the base system and a FAT data partition holding
 * SETUP.CFG: the profile's packages and where to get them. Installed
 * systems start /boot/etc/rc.setup, which runs setup at every boot:
 *
 *   - with a SETUP.CFG on a disk: install its packages (pkg) into that
 *     disk's manios/pkg -- from the copy of the CD's packages install
 *     left beside it (repo=disk; deleted afterwards), the install CD's
 *     REPO (repo=cd) or a URL, falling back to the network; make HOME; keep the file as SETUP.DON;
 *     then restart once, so the new commands (and shell=manide) are there
 *     from the start. When it fails, SETUP.CFG stays for the next boot.
 *   - otherwise: run the disk's manios/etc/rc, if there is one.
 *
 * Before either, a disk's manios/etc/wifi.cfg (install or Settings wrote
 * it: ssid=NAME, psk=its WPA2 key) is joined, in the background: the
 * kernel does the join (/dev/wifi). Installing packages over the network
 * waits for it.
 *
 * SETUP.CFG is KEY=VALUE lines: profile=NAME, packages=NAME NAME...,
 * repo=disk|cd|URL, fallback=URL. */
#include <dirent.h>
#include <errno.h>
#include <manios.h>
#include <auth.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FALLBACK "http://manios.nl/repo"
#define BATCH 12 /* a command takes at most 16 arguments */

static char profile[32], packages[512], repo[200], fallback[200] = FALLBACK, lockhash[AUTH_LINE_MAX], roothash[AUTH_LINE_MAX];

static int is_file(const char *p)
{
	int fd = open(p, OREAD);
	if (fd < 0) {
		return 0;
	}
	close(fd);
	return 1;
}

static int run(char **argv)
{
	int pid = spawn(argv[0], argv), status = 1;
	if (pid < 0) {
		fprintf(stderr, "setup: %s: %s\n", argv[0], strerror(errno));
		return 1;
	}
	if (wait(pid, &status) != pid) {
		return 1;
	}
	return status;
}

static void read_cfg(const char *path)
{
	FILE *f = fopen(path, "r");
	char line[600];
	while (f && fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		char *eq = strchr(line, '=');
		if (!eq) {
			continue;
		}
		*eq++ = 0;
		if (!strcmp(line, "profile")) {
			snprintf(profile, sizeof(profile), "%s", eq);
		} else if (!strcmp(line, "packages")) {
			snprintf(packages, sizeof(packages), "%s", eq);
		} else if (!strcmp(line, "repo")) {
			snprintf(repo, sizeof(repo), "%s", eq);
		} else if (!strcmp(line, "fallback")) {
			snprintf(fallback, sizeof(fallback), "%s", eq);
		} else if (!strcmp(line, "lockhash")) {
			snprintf(lockhash, sizeof(lockhash), "%s", eq);
		} else if (!strcmp(line, "roothash")) {
			snprintf(roothash, sizeof(roothash), "%s", eq);
		}
	}
	if (f) {
		fclose(f);
	}
}

/* The install CD's repository: the first /n/X/REPO with an index. */
static int find_cd(char *out, size_t n)
{
	DIR *d = opendir("/n");
	struct dirent *e;
	int found = 0;
	while (!found && d && (e = readdir(d))) {
		char p[96];
		snprintf(p, sizeof(p), "/n/%s/REPO/INDEX.TXT", e->d_name);
		if (is_file(p)) {
			snprintf(out, n, "/n/%s/REPO", e->d_name);
			found = 1;
		}
	}
	if (d) {
		closedir(d);
	}
	return found;
}

/* Starts joining the saved Wi-Fi network; 1 if a join was started. */
static int wifi_start(const char *cfg)
{
	FILE *f = fopen(cfg, "r");
	char line[200], ssid[33] = "", psk[80] = "";
	while (f && fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (!strncmp(line, "ssid=", 5)) {
			snprintf(ssid, sizeof(ssid), "%s", line + 5);
		} else if (!strncmp(line, "psk=", 4)) {
			snprintf(psk, sizeof(psk), "%s", line + 4);
		}
	}
	if (f) {
		fclose(f);
	}
	if (!ssid[0]) {
		return 0;
	}
	char cmd[200];
	size_t k = snprintf(cmd, sizeof(cmd), "connect ");
	for (const char *s = ssid; *s && k + 3 < sizeof(cmd); s++) {
		if (*s == ' ' || *s == '\\') {
			cmd[k++] = '\\';
		}
		cmd[k++] = *s;
	}
	snprintf(cmd + k, sizeof(cmd) - k, "%s%s", psk[0] ? " " : "", psk);
	int fd = open("/dev/wifi", OWRITE);
	long n = fd >= 0 ? write(fd, cmd, strlen(cmd)) : -1;
	if (fd >= 0) {
		close(fd);
	}
	memset(cmd, 0, sizeof(cmd));
	memset(psk, 0, sizeof(psk));
	if (n < 0) {
		printf("setup: Wi-Fi %s: %s\n", ssid, strerror(errno));
		return 0;
	}
	printf("setup: joining the Wi-Fi network %s\n", ssid);
	return 1;
}

/* Until the Wi-Fi join that wifi_start began has ended (or 90 s). */
static void wifi_wait(void)
{
	for (int t = 0; t < 180; t++) {
		char text[64] = "";
		int fd = open("/dev/wifi", OREAD);
		if (fd < 0) {
			return;
		}
		long n = read(fd, text, sizeof(text) - 1);
		close(fd);
		text[n > 0 ? n : 0] = 0;
		if (!strstr(text, "state connecting")) {
			printf("setup: Wi-Fi %s\n", strstr(text, "state connected") ? "connected" : "did not connect");
			return;
		}
		sleep_ms(500);
	}
}

static int wifi_joining;

/* Waits up to `seconds` for a network address (DHCP): 1 when an
 * interface other than lo has one. */
static int net_wait(int seconds)
{
	for (int t = 0; t <= seconds * 2; t++) {
		char text[640];
		int fd = open("/dev/net", OREAD);
		long n = fd >= 0 ? read(fd, text, sizeof(text) - 1) : -1;
		if (fd >= 0) {
			close(fd);
		}
		text[n > 0 ? n : 0] = 0;
		for (char *l = strtok(text, "\n"); l; l = strtok(0, "\n")) {
			char *addr = strchr(l, ' ');
			if (strncmp(l, "lo ", 3) && addr && strncmp(addr + 1, "0.0.0.0", 7)) {
				return 1;
			}
		}
		sleep_ms(500);
	}
	return 0;
}

static int install_from(const char *root, const char *from)
{
	if (strncmp(from, "/", 1)) {
		if (wifi_joining) {
			wifi_wait(); /* over the network: the Wi-Fi join first */
			wifi_joining = 0;
		}
		if (!net_wait(60)) {
			printf("setup: no network address yet\n");
		}
	}
	char *up[] = { "/bin/pkg", "-r", (char *)root, "-u", (char *)from, "update", 0 };
	printf("setup: packages from %s\n", from);
	if (run(up)) {
		return 1;
	}
	char list[512];
	snprintf(list, sizeof(list), "%s", packages);
	char *argv[6 + BATCH + 1] = { "/bin/pkg", "-r", (char *)root, "install" };
	int n = 4, failed = 0;
	for (char *w = strtok(list, " "); w; w = strtok(0, " ")) {
		argv[n++] = w;
		if (n == 4 + BATCH) {
			argv[n] = 0;
			failed |= run(argv);
			n = 4;
		}
	}
	if (n > 4) {
		argv[n] = 0;
		failed |= run(argv);
	}
	return failed;
}

/* Deletes the packages install copied into the disk's root. */
static void remove_copies(const char *dir)
{
	DIR *d = opendir(dir);
	struct dirent *e;
	char names[100][13];
	int n = 0;
	while (d && (e = readdir(d)) && n < 100) {
		size_t l = strlen(e->d_name);
		if ((l > 4 && (!strcmp(e->d_name + l - 4, ".TAR") || !strcmp(e->d_name + l - 4, ".tar")))
		    || !strcmp(e->d_name, "INDEX.TXT") || !strcmp(e->d_name, "INDEX.SIG")
		    || !strcmp(e->d_name, "index.txt") || !strcmp(e->d_name, "index.sig")) {
			snprintf(names[n++], 13, "%s", e->d_name);
		}
	}
	if (d) {
		closedir(d);
	}
	for (int i = 0; i < n; i++) {
		char p[128];
		snprintf(p, sizeof(p), "%s/%s", dir, names[i]);
		unlink(p);
	}
}

static int finish(const char *disk)
{
	char cfg[96], done[96], root[96], p[128];
	snprintf(cfg, sizeof(cfg), "/n/%s/SETUP.CFG", disk);
	snprintf(done, sizeof(done), "/n/%s/SETUP.DON", disk);
	snprintf(root, sizeof(root), "/n/%s/manios/pkg", disk);
	read_cfg(cfg);
	printf("setup: finishing the installation on %s (profile %s)\n", disk,
	       profile[0] ? profile : "custom");
	int failed = 0;
	if (packages[0]) {
		char cd[96];
		const char *from = fallback;
		char here[96];
		snprintf(here, sizeof(here), "/n/%s", disk);
		if (!strcmp(repo, "disk")) {
			from = here; /* install copied the CD's packages here */
		} else if (!strcmp(repo, "cd")) {
			if (find_cd(cd, sizeof(cd))) {
				from = cd;
			} else {
				printf("setup: the install CD is not there; trying %s\n", fallback);
			}
		} else if (repo[0]) {
			from = repo;
		}
		failed = install_from(root, from);
		if (!failed && from == here) {
			remove_copies(here);
		}
		if (failed && from != fallback && strcmp(from, fallback)) {
			printf("setup: trying %s instead\n", fallback);
			failed = install_from(root, fallback);
		}
		/* Later updates come from the network, not the CD. */
		snprintf(p, sizeof(p), "%s/repo.url", root);
		int fd = open(p, OWRITE | O_CREAT | O_TRUNC);
		if (fd >= 0) {
			write(fd, fallback, strlen(fallback));
			close(fd);
		}
	}
	snprintf(p, sizeof(p), "/n/%s/home", disk);
	mkdir(p, 0755);
	if (lockhash[0] || roothash[0]) {
		snprintf(p, sizeof(p), "/n/%s/manios", disk);
		mkdir(p, 0755);
		snprintf(p, sizeof(p), "/n/%s/manios/etc", disk);
		mkdir(p, 0755);
		if (lockhash[0]) {
			snprintf(p, sizeof(p), "/n/%s/manios/etc/manide.cfg", disk);
			int pfd = open(p, OWRITE | O_CREAT | O_TRUNC);
			if (pfd >= 0) {
				char line[AUTH_LINE_MAX + 16];
				int len = snprintf(line, sizeof(line), "passhash=%s\n", lockhash);
				if (len > 0) {
					write(pfd, line, (size_t)len);
				}
				close(pfd);
			}
		}
		if (roothash[0]) {
			snprintf(p, sizeof(p), "/n/%s/manios/etc/root.pw", disk);
			int pfd = open(p, OWRITE | O_CREAT | O_TRUNC);
			if (pfd >= 0) {
				write(pfd, roothash, strlen(roothash));
				write(pfd, "\n", 1);
				close(pfd);
			}
		}
	}
	if (failed) {
		printf("setup: some packages did not install; setup runs again at the next start\n"
		       "       (or run pkg install yourself)\n");
		return 1;
	}
	unlink(done);
	if (rename(cfg, done) < 0) {
		fprintf(stderr, "setup: %s: %s\n", cfg, strerror(errno));
		return 1;
	}
	if (packages[0]) {
		printf("setup: done; restarting once to start the installed system\n");
		char *rb[] = { "/bin/reboot", 0 };
		return run(rb);
	}
	printf("setup: done\n");
	return 0;
}

int main(void)
{
	DIR *d = opendir("/n");
	struct dirent *e;
	char disk[64] = "", rc[128] = "";
	while (d && (e = readdir(d))) {
		char p[96];
		snprintf(p, sizeof(p), "/n/%s/manios/etc/wifi.cfg", e->d_name);
		if (!wifi_joining && is_file(p)) {
			wifi_joining = wifi_start(p);
		}
		snprintf(p, sizeof(p), "/n/%s/SETUP.CFG", e->d_name);
		if (!disk[0] && is_file(p)) {
			snprintf(disk, sizeof(disk), "%s", e->d_name);
		}
		snprintf(p, sizeof(p), "/n/%s/manios/etc/rc", e->d_name);
		if (!rc[0] && is_file(p)) {
			snprintf(rc, sizeof(rc), "%s", p);
		}
	}
	if (d) {
		closedir(d);
	}
	if (disk[0]) {
		return finish(disk);
	}
	if (rc[0]) {
		char *argv[] = { "/bin/sh", rc, 0 };
		return run(argv);
	}
	return 0;
}
