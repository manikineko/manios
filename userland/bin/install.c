/* install [-y] [OPTIONS] DISK [KEY=VALUE...] -- install ManiOS on a hard
 * disk (M14, ADR-0006; profiles and a data partition: 0.30.0, ADR-0011).
 *
 * Without a DISK, install asks, step by step, as Debian's installer does:
 * keyboard, network, host name, disk, profile, where packages come from,
 * then a summary to confirm. The same choices as options:
 *
 *   --profile desktop|server|server-dos|custom
 *   --pkg NAME,NAME...      more packages (any profile)
 *   --hostname NAME         sysname=
 *   --net dhcp|A.B.C.D/N[,GATEWAY]   --dns A.B.C.D
 *   --repo cd|URL           where the packages come from (default: the
 *                           CD's REPO when there is one, else manios.nl)
 *   --wifi SSID             the Wi-Fi network the installed system joins at
 *                           each start; its passphrase is the third line of
 *                           --passwords-stdin, or --wifi-pass-file F
 *
 * With a profile, install writes the base system (BASE.BIN from the
 * install CD, or this system's boot area when there is none) and a FAT16
 * data partition after it, up to 2 GiB. Then (1.0) it reads the new
 * partition table again (/dev/disks), and installs the profile's
 * packages onto the data partition at once, from the CD or over the
 * network this system has now (Wi-Fi too): the installed system starts
 * complete, with its passwords, its Wi-Fi network and the Wi-Fi adapter's
 * firmware. Only if that fails does SETUP.CFG stay, for setup to try
 * again at the first start (userland/bin/setup.c); the installed
 * system's rc= is /boot/etc/rc.setup either way, which joins the saved
 * Wi-Fi network at each start. Without a profile, install does what it
 * always did:
 *
 * Copies the boot area this system was started from (/dev/bootarea:
 * the ManiOS boot loader and kernel) to DISK (ata0, sata0, vd0, ...) and makes
 * the disk boot it: an MBR with the ManiOS boot code, and one partition
 * of type 0xDA holding the boot area, at 1 MiB. KEY=VALUE words become
 * the installed system's kernel command line (sysname=, ip=, key=, rc=,
 * export=, ...); the boot loader lets you change it at each boot.
 *
 * Everything on DISK is lost: install asks you to type "yes" first,
 * unless -y. It reads everything back to check it. */
#include <bootarea.h>
#include <ctype.h>
#include <errno.h>
#include <manios.h>
#include <auth.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <wpapsk.h>

#define MKFAT_LIBRARY
#include "mkfat.c"

#define SECTOR 512
#define START_SECTOR 2048          /* the boot partition begins at 1 MiB */
#define ALIGN_SECTORS 2048         /* and ends on a MiB boundary */
#define CHUNK (64 * 1024)

static int fail(const char *what, const char *detail)
{
	fprintf(stderr, "install: %s%s%s\n", what, detail ? ": " : "", detail ? detail : "");
	return 1;
}

static int read_all(int fd, uint8_t *buf, uint32_t len)
{
	uint32_t done = 0;
	while (done < len) {
		long n = read(fd, buf + done, len - done > CHUNK ? CHUNK : len - done);
		if (n <= 0) {
			return -1;
		}
		done += (uint32_t)n;
	}
	return 0;
}

static int write_at(int fd, uint32_t offset, const uint8_t *buf, uint32_t len)
{
	if (lseek(fd, (long)offset, SEEK_SET) != (long)offset) {
		return -1;
	}
	uint32_t done = 0;
	while (done < len) {
		long n = write(fd, buf + done, len - done > CHUNK ? CHUNK : len - done);
		if (n <= 0) {
			return -1;
		}
		done += (uint32_t)n;
	}
	return 0;
}

/* Reads back len bytes at offset and compares them with buf. */
static int same_at(int fd, uint32_t offset, const uint8_t *buf, uint32_t len)
{
	static uint8_t back[CHUNK];
	if (lseek(fd, (long)offset, SEEK_SET) != (long)offset) {
		return 0;
	}
	for (uint32_t done = 0; done < len;) {
		uint32_t n = len - done > CHUNK ? CHUNK : len - done;
		if (read_all(fd, back, n) < 0 || memcmp(back, buf + done, n)) {
			return 0;
		}
		done += n;
	}
	return 1;
}

static int confirm(void)
{
	char line[16];
	printf("Type yes to go on: ");
	fflush(stdout);
	if (!fgets(line, sizeof(line), stdin)) {
		return 0;
	}
	line[strcspn(line, "\n")] = '\0';
	return !strcmp(line, "yes");
}

#define OTA_DISK_SECTORS (128 * 2048) /* from this size on: two system slots */
#define SLOT_SECTORS (16 * 2048)
#define DATA_MIN_SECTORS (8 * 2048)   /* 8 MiB */
#define DATA_MAX_SECTORS 4190000       /* FAT16's 2 GiB, a little under */

struct profile {
	const char *name, *title, *packages, *shell;
};

static const struct profile PROFILES[] = {
	{ "desktop", "Desktop: ManiDE and ManiDOS", "manide manidos", "manide" },
	{ "server", "Server: the shell, the network and pkg", "", "" },
	{ "server-dos", "Server + DOS: ManiDOS and the DOS tools", "manidos @dos-tools", "" },
	{ "custom", "Custom: the packages you name", "", "" },
};
#define NPROFILES (int)(sizeof(PROFILES) / sizeof(PROFILES[0]))

struct choices {
	const char *disk;
	const struct profile *profile;
	char packages[300];
	char hostname[40];
	char password[36];   /* the lock screen password (only ever stored as a hash) */
	char rootpw[AUTH_PW_MAX + 1]; /* the root password; empty: none */
	char net[48], dns[20];
	char repo[160];
	char wifi_ssid[33];  /* the Wi-Fi network to join at each start; empty: none */
	char wifi_pass[65];  /* its passphrase (only its key is saved) */
	char extra[BA_CMDLINE_MAX]; /* KEY=VALUE words given as they are */
};

/* Checks a boot area read into memory; NULL if good, else why not. */
static const char *bad_area(const uint8_t *area, uint32_t total)
{
	if (total < BOOTAREA_ALIGN || memcmp(area, BOOTAREA_MAGIC, 8)
	    || bootarea_u32(area, BA_VERSION) != BOOTAREA_VERSION
	    || bootarea_u32(area, BA_TOTAL) != total
	    || bootarea_crc32(0, area + BOOTAREA_ALIGN, total - BOOTAREA_ALIGN)
	           != bootarea_u32(area, BA_CRC32)) {
		return "damaged";
	}
	uint32_t mbr_off = bootarea_u32(area, BA_MBR_OFF);
	if (bootarea_u32(area, BA_MBR_LEN) != 446 || mbr_off > total - 446) {
		return "without MBR boot code";
	}
	return NULL;
}

static uint8_t *read_area(const char *path, uint32_t *total)
{
	int fd = open(path, OREAD);
	struct zkt_dirent st;
	if (fd < 0 || fstat(fd, &st) < 0) {
		if (fd >= 0) {
			close(fd);
		}
		return NULL;
	}
	uint8_t *area = malloc(st.size ? st.size : 1);
	if (!area || read_all(fd, area, st.size) < 0) {
		close(fd);
		free(area);
		return NULL;
	}
	close(fd);
	*total = st.size;
	return area;
}

/* The first /n/X that has NAME (BASE.BIN, REPO/INDEX.TXT): its /n/X. */
static int find_on_disks(const char *name, char *out, size_t n)
{
	DIR *d = opendir("/n");
	struct dirent *e;
	int found = 0;
	while (!found && d && (e = readdir(d))) {
		char p[96];
		snprintf(p, sizeof(p), "/n/%s/%s", e->d_name, name);
		int fd = open(p, OREAD);
		if (fd >= 0) {
			close(fd);
			snprintf(out, n, "/n/%s", e->d_name);
			found = 1;
		}
	}
	if (d) {
		closedir(d);
	}
	return found;
}

static int is_disk_name(const char *disk)
{
	if (strncmp(disk, "ata", 3) && strncmp(disk, "sata", 4) && strncmp(disk, "vd", 2)) {
		return 0;
	}
	const char *p = strrchr(disk, 'p');
	return !(p && p > disk && isdigit((unsigned char)p[-1]) && isdigit((unsigned char)p[1]));
}

static void append_word(char *line, size_t n, const char *word)
{
	if (word[0] && strlen(line) + strlen(word) + 2 <= n) {
		if (line[0]) {
			strcat(line, " ");
		}
		strcat(line, word);
	}
}

/* --- Wi-Fi (/dev/wifi) --- */

struct wnet {
	char ssid[33], sec[8];
	int signal;
};

struct wstate {
	char state[16], driver[64], ssid[33], note[320];
	int error, count;
	struct wnet nets[12];
};

static void wifi_read(struct wstate *w)
{
	memset(w, 0, sizeof(*w));
	FILE *f = fopen("/dev/wifi", "r");
	char line[400];
	while (f && fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (!strncmp(line, "state ", 6)) {
			snprintf(w->state, sizeof(w->state), "%s", line + 6);
		} else if (!strncmp(line, "driver ", 7)) {
			snprintf(w->driver, sizeof(w->driver), "%s", line + 7);
		} else if (!strncmp(line, "ssid ", 5)) {
			snprintf(w->ssid, sizeof(w->ssid), "%s", line + 5);
		} else if (!strncmp(line, "note ", 5)) {
			snprintf(w->note, sizeof(w->note), "%s", line + 5);
		} else if (!strncmp(line, "error ", 6)) {
			w->error = atoi(line + 6);
		} else if (!strncmp(line, "net ", 4) && w->count < 12) {
			struct wnet *e = &w->nets[w->count];
			const char *p = line + 4;
			size_t n = 0;
			for (; *p && *p != ' '; p++) { /* "\\ " is a space in the name */
				if (*p == '\\' && p[1]) {
					p++;
				}
				if (n + 1 < sizeof(e->ssid)) {
					e->ssid[n++] = *p;
				}
			}
			e->ssid[n] = 0;
			if (sscanf(p, " %7s %d", e->sec, &e->signal) >= 1) {
				w->count++;
			}
		}
	}
	if (f) {
		fclose(f);
	}
}

/* A real adapter's driver: the virtual networks (QEMU) are not offered
 * when asking, only taken from --wifi. */
static int wifi_real(const struct wstate *w)
{
	return w->driver[0] && strncmp(w->driver, "virtual", 7) && strncmp(w->driver, "none", 4)
	       && !strstr(w->driver, "no driver");
}

static int wifi_write(const char *cmd)
{
	int fd = open("/dev/wifi", OWRITE);
	if (fd < 0) {
		return -errno;
	}
	long n = write(fd, cmd, strlen(cmd));
	int err = errno;
	close(fd);
	return n < 0 ? -err : 0;
}

static void escape_ssid(char *out, size_t n, const char *ssid)
{
	size_t k = 0;
	for (; *ssid && k + 3 < n; ssid++) {
		if (*ssid == ' ' || *ssid == '\\') {
			out[k++] = '\\';
		}
		out[k++] = *ssid;
	}
	out[k] = 0;
}

/* Joins `ssid` (the join runs in the kernel; this waits for it, up to
 * two minutes, saying what the driver does). 0 when connected. */
static int wifi_join(const char *ssid, const char *pass)
{
	char esc[80], cmd[160];
	escape_ssid(esc, sizeof(esc), ssid);
	snprintf(cmd, sizeof(cmd), "connect %s%s%s", esc, pass[0] ? " " : "", pass);
	int rc = wifi_write(cmd);
	memset(cmd, 0, sizeof(cmd));
	if (rc < 0) {
		printf("Wi-Fi: %s cannot be joined: %s\n", ssid, strerror(-rc));
		return -1;
	}
	printf("Wi-Fi: joining %s", ssid);
	fflush(stdout);
	struct wstate w;
	char last[320] = "";
	for (int t = 0; t < 240; t++) {
		sleep_ms(500);
		wifi_read(&w);
		if (strcmp(w.state, "connecting")) {
			break;
		}
		if (strcmp(w.note, last)) {
			snprintf(last, sizeof(last), "%s", w.note);
			char shown[80];
			snprintf(shown, sizeof(shown), "%s", w.note);
			shown[strcspn(shown, ";")] = 0; /* the stage, not the counters */
			printf("\n  %s", shown);
		} else {
			printf(".");
		}
		fflush(stdout);
	}
	printf("\n");
	if (!strcmp(w.state, "connected")) {
		printf("Wi-Fi: connected to %s\n", ssid);
		return 0;
	}
	printf("Wi-Fi: could not connect to %s%s%s\n", ssid, w.note[0] ? ": " : "", w.note);
	return -1;
}

/* --- asking, step by step --- */

static void ask(const char *question, const char *def, char *out, size_t n)
{
	printf("%s [%s]: ", question, def);
	fflush(stdout);
	char line[200];
	if (!fgets(line, sizeof(line), stdin)) {
		line[0] = 0;
	}
	line[strcspn(line, "\r\n")] = 0;
	snprintf(out, n, "%s", line[0] ? line : def);
}

static void step(int n, const char *title)
{
	printf("\n-- Step %d of 7: %s --\n", n, title);
}

/* With a Wi-Fi adapter: the network to join now (packages over the
 * network) and at each start of the installed system. */
static void ask_wifi(struct choices *c)
{
	struct wstate w;
	wifi_read(&w);
	if (!wifi_real(&w)) {
		return;
	}
	printf("\nWi-Fi (%s)\n", w.driver);
	for (int tries = 0; tries < 3; tries++) {
		if (strcmp(w.state, "connected")) {
			wifi_write("scan");
			wifi_read(&w);
		}
		if (!strcmp(w.state, "connected")) {
			printf("Connected to %s now.\n", w.ssid);
		}
		for (int i = 0; i < w.count; i++) {
			printf("  %d  %-32s %-5s %d%%\n", i + 1, w.nets[i].ssid, w.nets[i].sec, w.nets[i].signal);
		}
		if (!w.count && strcmp(w.state, "connected")) {
			printf("No networks found%s%s.\n", w.note[0] ? ": " : "", w.note);
		}
		char answer[40];
		ask("Wi-Fi network for this machine (number or name, or none)",
		    !strcmp(w.state, "connected") ? w.ssid : w.count ? "1" : "none", answer, sizeof(answer));
		if (!strcmp(answer, "none")) {
			return;
		}
		const struct wnet *net = NULL;
		int k = atoi(answer);
		if (k >= 1 && k <= w.count) {
			net = &w.nets[k - 1];
		}
		for (int i = 0; !net && i < w.count; i++) {
			if (!strcmp(w.nets[i].ssid, answer)) {
				net = &w.nets[i];
			}
		}
		snprintf(c->wifi_ssid, sizeof(c->wifi_ssid), "%s", net ? net->ssid : answer);
		c->wifi_pass[0] = 0;
		if (!net || strcmp(net->sec, "Open")) {
			char prompt[80];
			snprintf(prompt, sizeof(prompt), "Passphrase for %s: ", c->wifi_ssid);
			if (auth_read_secret(prompt, c->wifi_pass, sizeof(c->wifi_pass)) < 0) {
				c->wifi_pass[0] = 0;
			}
		}
		/* joined now: the passphrase is checked, and packages can come over it */
		if (wifi_join(c->wifi_ssid, c->wifi_pass) == 0) {
			return;
		}
		wifi_read(&w);
	}
	printf("Going on without Wi-Fi.\n");
	c->wifi_ssid[0] = c->wifi_pass[0] = 0;
}

static int interactive(struct choices *c)
{
	static char disk[24];
	char answer[200], first[24] = "";
	char version[17] = "";
	uint32_t total;
	uint8_t *self = read_area("/dev/bootarea", &total);
	if (self && total > BA_OS_VERSION + 16) {
		memcpy(version, self + BA_OS_VERSION, 16);
	}
	free(self);
	printf("\nManiOS %s installer\n"
	       "Each step has a default in [brackets]: Enter takes it.\n", version);

	step(1, "keyboard");
	printf("US layout (the only one ManiOS has so far).\n");

	step(2, "network");
	ask("Address: dhcp, or A.B.C.D/N", "dhcp", c->net, sizeof(c->net));
	if (strcmp(c->net, "dhcp")) {
		ask("Gateway (A.B.C.D, or none)", "none", answer, sizeof(answer));
		if (strcmp(answer, "none")) {
			size_t l = strlen(c->net);
			snprintf(c->net + l, sizeof(c->net) - l, ",%s", answer);
		}
	}
	ask("DNS server (A.B.C.D, or auto from DHCP)", "auto", c->dns, sizeof(c->dns));
	if (!strcmp(c->dns, "auto")) {
		c->dns[0] = 0;
	}
	ask_wifi(c);

	step(3, "host name");
	ask("This machine's name", "manios", c->hostname, sizeof(c->hostname));
	ask("Lock screen password", "manios", c->password, sizeof(c->password));
	for (;;) {
		char again[AUTH_PW_MAX + 1];
		if (auth_read_secret("Root password (for pkg, sudo and servers; empty: none): ", c->rootpw,
		                     sizeof(c->rootpw)) < 0 || !c->rootpw[0]) {
			c->rootpw[0] = 0;
			break;
		}
		if (auth_read_secret("Again: ", again, sizeof(again)) >= 0 && !strcmp(again, c->rootpw)) {
			break;
		}
		printf("The two did not match.\n");
	}

	step(4, "disk");
	printf("Hard disks:\n");
	DIR *d = opendir("/dev");
	struct dirent *e;
	while (d && (e = readdir(d))) {
		if (!is_disk_name(e->d_name)) {
			continue;
		}
		char p[40];
		struct zkt_dirent st;
		snprintf(p, sizeof(p), "/dev/%s", e->d_name);
		int fd = open(p, OREAD);
		if (fd >= 0 && fstat(fd, &st) == 0 && st.type == ZKT_TYPE_DEVICE) {
			printf("  %-8s %lu MiB\n", e->d_name, (unsigned long)(st.size / (1024 * 1024)));
			if (!first[0]) {
				snprintf(first, sizeof(first), "%s", e->d_name);
			}
		}
		if (fd >= 0) {
			close(fd);
		}
	}
	if (d) {
		closedir(d);
	}
	if (!first[0]) {
		fprintf(stderr, "install: there is no hard disk to install on\n");
		return 1;
	}
	ask("Install on", first, disk, sizeof(disk));
	c->disk = disk;
	printf("The whole disk is used: the system, then a data partition for\n"
	       "packages and your files (FAT, up to 2 GiB).\n");

	step(5, "profile");
	for (int i = 0; i < NPROFILES; i++) {
		printf("  %d  %s\n", i + 1, PROFILES[i].title);
	}
	ask("Profile", "1", answer, sizeof(answer));
	int k = atoi(answer);
	for (int i = 0; i < NPROFILES; i++) {
		if (!strcmp(answer, PROFILES[i].name)) {
			k = i + 1;
		}
	}
	if (k < 1 || k > NPROFILES) {
		fprintf(stderr, "install: no profile %s\n", answer);
		return 1;
	}
	c->profile = &PROFILES[k - 1];
	ask("More packages (names, or none)", "none", answer, sizeof(answer));
	if (strcmp(answer, "none")) {
		snprintf(c->packages, sizeof(c->packages), "%s", answer);
	}

	step(6, "packages");
	char cd[64];
	int have_cd = find_on_disks("REPO/INDEX.TXT", cd, sizeof(cd));
	if (have_cd) {
		printf("The install CD has the package repository (%s/REPO).\n", cd);
	}
	ask("Get packages from: cd, or a repository URL", have_cd ? "cd" : "http://manios.nl/repo",
	    c->repo, sizeof(c->repo));
	return 0;
}

/* --- finishing the installed system from this one --- */

#define PKG_BATCH 11 /* a command takes at most 16 arguments */

/* Waits up to `seconds` for a network address (DHCP, after a Wi-Fi join
 * as well): 1 when an interface other than lo has one. */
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
		if (t == 0) {
			printf("  waiting for a network address\n");
		}
		sleep_ms(500);
	}
	return 0;
}

static int run(char **argv)
{
	int pid = spawn(argv[0], argv), status = 1;
	if (pid < 0) {
		fprintf(stderr, "install: %s: %s\n", argv[0], strerror(errno));
		return 1;
	}
	return wait(pid, &status) == pid ? status : 1;
}

static int put_file(const char *path, const char *text)
{
	int fd = open(path, OWRITE | O_CREAT | O_TRUNC);
	if (fd < 0) {
		fprintf(stderr, "install: %s: %s\n", path, strerror(errno));
		return -1;
	}
	long n = write(fd, text, strlen(text));
	close(fd);
	return n == (long)strlen(text) ? 0 : -1;
}

static int copy_file(const char *from, const char *to)
{
	static char buf[8192];
	int in = open(from, OREAD), out = in >= 0 ? open(to, OWRITE | O_CREAT | O_TRUNC) : -1, rc = 0;
	long n;
	while (out >= 0 && (n = read(in, buf, sizeof(buf))) > 0) {
		if (write(out, buf, (size_t)n) != n) {
			rc = -1;
			break;
		}
	}
	if (in >= 0) {
		close(in);
	}
	if (out >= 0) {
		close(out);
	}
	return out < 0 ? -1 : rc;
}

/* The Wi-Fi adapter's firmware, where this system found it (the CD's
 * MANIOS/FIRMWARE, a disk's manios/firmware, /boot/firmware), goes to
 * the installed system's manios/firmware. Returns how many files. */
static int copy_firmware(const char *data)
{
	static const char *const sub[] = { "manios/firmware", "MANIOS/FIRMWARE" };
	char dir[96] = "", to[128];
	DIR *n = opendir("/n");
	struct dirent *e;
	while (!dir[0] && n && (e = readdir(n))) {
		char here[64];
		snprintf(here, sizeof(here), "/n/%s", e->d_name);
		if (!strcmp(here, data)) {
			continue;
		}
		for (int i = 0; i < 2 && !dir[0]; i++) {
			snprintf(to, sizeof(to), "%s/%s", here, sub[i]);
			DIR *f = opendir(to);
			if (f) {
				closedir(f);
				snprintf(dir, sizeof(dir), "%s", to);
			}
		}
	}
	if (n) {
		closedir(n);
	}
	DIR *b = dir[0] ? NULL : opendir("/boot/firmware");
	if (b) {
		closedir(b);
		snprintf(dir, sizeof(dir), "/boot/firmware");
	}
	DIR *d = dir[0] ? opendir(dir) : NULL;
	int copied = 0;
	snprintf(to, sizeof(to), "%s/manios/firmware", data);
	while (d && (e = readdir(d))) {
		char src[160], dst[160], name[16];
		if (e->d_name[0] == '.' || strlen(e->d_name) >= sizeof(name)) {
			continue;
		}
		for (size_t i = 0; i <= strlen(e->d_name); i++) {
			name[i] = (char)tolower((unsigned char)e->d_name[i]);
		}
		if (!copied) {
			mkdir(to, 0755);
		}
		snprintf(src, sizeof(src), "%s/%s", dir, e->d_name);
		snprintf(dst, sizeof(dst), "%s/%s", to, name);
		if (copy_file(src, dst) == 0) {
			copied++;
		}
	}
	if (d) {
		closedir(d);
	}
	if (copied) {
		printf("  the Wi-Fi firmware (%s): %d file%s\n", dir, copied, copied == 1 ? "" : "s");
	}
	return copied;
}

/* After the disk is written: its data partition is opened here
 * (/dev/disks reads the new partition table) and the installed system
 * finished on it -- home/, the passwords, the Wi-Fi network and firmware,
 * the packages. Returns 0, or 1 when setup must try again at the first
 * start (SETUP.CFG stays). */
static int complete(const char *disk, const struct choices *c, const char *packages, const char *from)
{
	char data[48], p[160], cmd[48];
	snprintf(data, sizeof(data), "/n/%sp2", disk);
	snprintf(cmd, sizeof(cmd), "rescan %s", disk);
	int fd = open("/dev/disks", OWRITE);
	long w = fd >= 0 ? write(fd, cmd, strlen(cmd)) : -1;
	if (fd >= 0) {
		close(fd);
	}
	snprintf(p, sizeof(p), "%s/SETUP.CFG", data);
	fd = w >= 0 ? open(p, OREAD) : -1;
	if (fd < 0) {
		printf("install: the new data partition cannot be opened here (%s)\n", data);
		return 1;
	}
	close(fd);
	printf("finishing the installed system on %s:\n", data);
	snprintf(p, sizeof(p), "%s/home", data);
	mkdir(p, 0755);
	snprintf(p, sizeof(p), "%s/manios", data);
	mkdir(p, 0755);
	snprintf(p, sizeof(p), "%s/manios/etc", data);
	mkdir(p, 0755);
	char line[AUTH_LINE_MAX + 128], h[AUTH_LINE_MAX];
	if (c->password[0]) {
		auth_hash_password(c->password, h);
		snprintf(line, sizeof(line), "passhash=%s\n", h);
		snprintf(p, sizeof(p), "%s/manios/etc/manide.cfg", data);
		put_file(p, line);
	}
	if (c->rootpw[0]) {
		auth_hash_password(c->rootpw, h);
		snprintf(line, sizeof(line), "%s\n", h);
		snprintf(p, sizeof(p), "%s/manios/etc/root.pw", data);
		put_file(p, line);
	}
	if (c->wifi_ssid[0]) {
		/* the network's key, not the passphrase: setup joins it at each start */
		char psk[65] = "";
		if (c->wifi_pass[0]) {
			wpa_psk_hex(c->wifi_pass, c->wifi_ssid, psk);
		}
		snprintf(line, sizeof(line),
		         "# The Wi-Fi network joined at each start (setup); psk is its WPA2 key.\n"
		         "ssid=%s\npsk=%s\n", c->wifi_ssid, psk);
		snprintf(p, sizeof(p), "%s/manios/etc/wifi.cfg", data);
		if (put_file(p, line) == 0) {
			printf("  Wi-Fi: %s, joined at each start\n", c->wifi_ssid);
		}
		memset(psk, 0, sizeof(psk));
		memset(line, 0, sizeof(line));
	}
	copy_firmware(data);

	int failed = 0;
	if (packages[0]) {
		char root[96];
		snprintf(root, sizeof(root), "%s/manios/pkg", data);
		printf("  packages from %s\n", from);
		if (from[0] != '/' && !net_wait(60)) {
			printf("install: no network address; the packages cannot be fetched\n");
			failed = 1;
		}
		char *up[] = { "/bin/pkg", "-t", "-r", root, "-u", (char *)from, "update", 0 };
		failed = failed || run(up);
		char list[400];
		snprintf(list, sizeof(list), "%s", packages);
		char *argv[5 + PKG_BATCH + 1] = { "/bin/pkg", "-t", "-r", root, "install" };
		int n = 5;
		for (char *word = strtok(list, " "); word && !failed; word = strtok(0, " ")) {
			argv[n++] = word;
			if (n == 5 + PKG_BATCH) {
				argv[n] = 0;
				failed |= run(argv);
				n = 5;
			}
		}
		if (n > 5 && !failed) {
			argv[n] = 0;
			failed |= run(argv);
		}
		/* Later updates come from the network, not the CD. */
		snprintf(p, sizeof(p), "%s/repo.url", root);
		put_file(p, "http://manios.nl/repo");
	}
	if (failed) {
		printf("install: some packages did not install\n");
		return 1;
	}
	char done[64];
	snprintf(p, sizeof(p), "%s/SETUP.CFG", data);
	snprintf(done, sizeof(done), "%s/SETUP.DON", data);
	unlink(done);
	if (rename(p, done) < 0) {
		fprintf(stderr, "install: %s: %s\n", p, strerror(errno));
		return 1;
	}
	printf("  done: the installed system starts complete\n");
	return 0;
}

/* --- installing --- */

int main(int argc, char **argv)
{
	int yes = 0, a = 1;
	struct choices c;
	memset(&c, 0, sizeof(c));
	for (; a < argc && argv[a][0] == '-'; a++) {
		const char *o = argv[a], *v = a + 1 < argc ? argv[a + 1] : NULL;
		if (!strcmp(o, "-y")) {
			yes = 1;
			continue;
		}
		if (!strcmp(o, "--passwords-stdin")) {
			/* for the graphical installer: two lines on standard input, the
			 * root password and then the lock screen password (either may be empty) */
			char line[AUTH_PW_MAX + 2];
			if (fgets(line, sizeof(line), stdin)) {
				line[strcspn(line, "\r\n")] = 0;
				snprintf(c.rootpw, sizeof(c.rootpw), "%s", line);
			}
			if (fgets(line, sizeof(line), stdin)) {
				line[strcspn(line, "\r\n")] = 0;
				snprintf(c.password, sizeof(c.password), "%s", line);
			}
			if (fgets(line, sizeof(line), stdin)) { /* a third: the Wi-Fi passphrase */
				line[strcspn(line, "\r\n")] = 0;
				snprintf(c.wifi_pass, sizeof(c.wifi_pass), "%s", line);
			}
			memset(line, 0, sizeof(line));
			continue;
		}
		if (!strcmp(o, "-h") || !strcmp(o, "--help") || !v) {
			a = argc;
			break;
		}
		if (!strcmp(o, "--profile")) {
			for (int i = 0; i < NPROFILES; i++) {
				if (!strcmp(v, PROFILES[i].name)) {
					c.profile = &PROFILES[i];
				}
			}
			if (!c.profile) {
				return fail("no such profile (desktop, server, server-dos, custom)", v);
			}
		} else if (!strcmp(o, "--pkg")) {
			snprintf(c.packages, sizeof(c.packages), "%s", v);
			for (char *p = c.packages; *p; p++) {
				*p = *p == ',' ? ' ' : *p;
			}
		} else if (!strcmp(o, "--hostname")) {
			snprintf(c.hostname, sizeof(c.hostname), "%s", v);
		} else if (!strcmp(o, "--wifi")) {
			snprintf(c.wifi_ssid, sizeof(c.wifi_ssid), "%s", v);
		} else if (!strcmp(o, "--lock-password-file") || !strcmp(o, "--root-password-file")
		           || !strcmp(o, "--wifi-pass-file")) {
			/* passwords never go on the command line: they are read from a file */
			int root = o[2] == 'r', wifi = o[2] == 'w';
			char *dst = wifi ? c.wifi_pass : root ? c.rootpw : c.password;
			size_t dn = wifi ? sizeof(c.wifi_pass) : root ? sizeof(c.rootpw) : sizeof(c.password);
			FILE *pf = fopen(v, "r");
			if (!pf || !fgets(dst, (int)dn, pf)) {
				return fail("cannot read the password file", v);
			}
			fclose(pf);
			dst[strcspn(dst, "\r\n")] = 0;
		} else if (!strcmp(o, "--net")) {
			snprintf(c.net, sizeof(c.net), "%s", v);
		} else if (!strcmp(o, "--dns")) {
			snprintf(c.dns, sizeof(c.dns), "%s", v);
		} else if (!strcmp(o, "--repo")) {
			snprintf(c.repo, sizeof(c.repo), "%s", v);
		} else {
			return fail("unknown option", o);
		}
		a++;
	}
	if (argc == 1) {
		if (interactive(&c)) {
			return 1;
		}
	} else if (a >= argc) {
		fprintf(stderr,
		        "usage: install [-y] DISK [KEY=VALUE...]\n"
		        "       install [-y] --profile desktop|server|server-dos|custom [--pkg A,B]\n"
		        "               [--hostname NAME] [--net dhcp|A.B.C.D/N[,GW]] [--dns A.B.C.D]\n"
		        "               [--repo cd|URL] [--wifi SSID [--wifi-pass-file F]] [--passwords-stdin]\n"
		        "               [--lock-password-file F] [--root-password-file F] DISK [KEY=VALUE...]\n"
		        "       install            (asks step by step)\n"
		        "  DISK: a whole hard disk, such as ata0, sata0 or vd0 (see ls /dev)\n");
		return 2;
	} else {
		c.disk = argv[a++];
	}
	if ((c.packages[0] || c.hostname[0] || c.net[0] || c.dns[0] || c.repo[0] || c.wifi_ssid[0])
	    && !c.profile) {
		c.profile = &PROFILES[3]; /* options without a profile: custom */
	}
	const char *disk = c.disk;
	if (!strncmp(disk, "/dev/", 5)) {
		disk += 5;
	}
	char *cmdline = c.extra;
	for (; a < argc; a++) {
		if (!strchr(argv[a], '=')) {
			return fail("not KEY=VALUE", argv[a]);
		}
		if (strlen(cmdline) + strlen(argv[a]) + 2 > sizeof(c.extra)) {
			return fail("the command line is too long", 0);
		}
		append_word(cmdline, sizeof(c.extra), argv[a]);
	}

	/* What to install: with a profile, the base system from the install
	 * CD; otherwise (or without a CD) the boot area this system came from. */
	uint32_t total = 0;
	uint8_t *area = NULL;
	char from[96] = "/dev/bootarea", where[64];
	if (c.profile && find_on_disks("BASE.BIN", where, sizeof(where))) {
		snprintf(from, sizeof(from), "%s/BASE.BIN", where);
	}
	area = read_area(from, &total);
	if (!area && strcmp(from, "/dev/bootarea")) {
		snprintf(from, sizeof(from), "/dev/bootarea");
		area = read_area(from, &total);
	}
	if (!area) {
		return fail("there is no /dev/bootarea: this system was not started by the ManiOS "
		            "boot loader (from a ManiOS CD or disk), so there is nothing to install",
		            0);
	}
	const char *why = bad_area(area, total);
	if (why) {
		char what[120];
		snprintf(what, sizeof(what), "%s is %s", from, why);
		return fail(what, 0);
	}
	uint32_t mbr_off = bootarea_u32(area, BA_MBR_OFF);
	char version[17] = "";
	memcpy(version, area + BA_OS_VERSION, 16);

	/* Where: a whole hard disk (IDE, SATA or virtio), big enough. A
	 * partition's name is its disk's and "pN" (ata0p1, sata0p2). */
	const char *p = strrchr(disk, 'p');
	if (p && p > disk && isdigit((unsigned char)p[-1]) && isdigit((unsigned char)p[1])) {
		return fail("install on a whole disk (such as ata0), not a partition", disk);
	}
	char path[32];
	struct zkt_dirent st;
	snprintf(path, sizeof(path), "/dev/%s", disk);
	int dst = open(path, ORDWR);
	if (dst < 0 || fstat(dst, &st) < 0) {
		return fail(path, strerror(errno));
	}
	if (st.type != ZKT_TYPE_DEVICE) {
		return fail("not a disk", path);
	}
	if (!is_disk_name(disk)) {
		return fail("install on a hard disk (such as ata0, sata0 or vd0)", disk);
	}
	uint32_t disk_sectors = st.size / SECTOR;
	uint32_t area_sectors = (total + SECTOR - 1) / SECTOR;
	uint32_t part_sectors = (area_sectors + ALIGN_SECTORS - 1) / ALIGN_SECTORS * ALIGN_SECTORS;
	/* On a big disk (128 MiB and up) there are two system slots of 16 MiB
	 * each: the running one (type 0xDA) and a spare (0xDB, at the end of the
	 * disk) that osupdate writes the next version to and then swaps. */
	int two_slots = c.profile && disk_sectors >= OTA_DISK_SECTORS;
	if (two_slots && part_sectors < SLOT_SECTORS) {
		part_sectors = SLOT_SECTORS;
	}
	uint32_t spare_start = two_slots ? (disk_sectors - part_sectors) / ALIGN_SECTORS * ALIGN_SECTORS : 0;
	uint32_t data_start = START_SECTOR + part_sectors, data_sectors = 0;
	uint32_t need = START_SECTOR + part_sectors + (c.profile ? DATA_MIN_SECTORS : 0);
	if (disk_sectors < need) {
		char needs[48];
		snprintf(needs, sizeof(needs), "it needs %lu KiB", (unsigned long)need / 2);
		return fail("the disk is too small", needs);
	}
	if (c.profile) {
		data_sectors = (two_slots ? spare_start : disk_sectors) - data_start;
		data_sectors = data_sectors > DATA_MAX_SECTORS ? DATA_MAX_SECTORS : data_sectors;
	}

	/* The installed system's command line. */
	char line[BA_CMDLINE_MAX] = "";
	char packages[400] = "";
	if (c.profile) {
		char w[80];
		if (c.hostname[0]) {
			snprintf(w, sizeof(w), "sysname=%s", c.hostname);
			append_word(line, sizeof(line), w);
		}
		if (c.net[0] && strcmp(c.net, "dhcp")) {
			char ip[48], *gw;
			snprintf(ip, sizeof(ip), "%s", c.net);
			gw = strchr(ip, ',');
			if (gw) {
				*gw++ = 0;
			}
			snprintf(w, sizeof(w), "ip=%s", ip);
			append_word(line, sizeof(line), w);
			if (gw) {
				snprintf(w, sizeof(w), "gw=%s", gw);
				append_word(line, sizeof(line), w);
			}
		}
		if (c.dns[0]) {
			snprintf(w, sizeof(w), "dns=%s", c.dns);
			append_word(line, sizeof(line), w);
		}
		if (c.profile->shell[0]) {
			snprintf(w, sizeof(w), "shell=%s", c.profile->shell);
			append_word(line, sizeof(line), w);
		}
		if (!strcmp(c.profile->shell, "manide") && !strstr(c.extra, "gfx=")) {
			/* a desktop needs the display's own graphics mode on real hardware */
			append_word(line, sizeof(line), "gfx=real");
		}
		append_word(line, sizeof(line), "rc=/boot/etc/rc.setup");
		snprintf(packages, sizeof(packages), "%s", c.profile->packages);
		if (c.packages[0]) {
			append_word(packages, sizeof(packages), c.packages);
		}
		if (!c.repo[0]) {
			char cd[64];
			snprintf(c.repo, sizeof(c.repo), "%s",
			         find_on_disks("REPO/INDEX.TXT", cd, sizeof(cd)) ? "cd" : "http://manios.nl/repo");
		}
	}
	if (strlen(line) + strlen(cmdline) + 2 > sizeof(line)) {
		return fail("the command line is too long", 0);
	}
	append_word(line, sizeof(line), cmdline);

	printf("\nManiOS %s will be installed on %s (%lu MiB).\n"
	       "EVERYTHING ON %s WILL BE LOST.\n",
	       version, disk, (unsigned long)(disk_sectors / 2048), disk);
	if (c.profile) {
		printf("  profile:   %s\n"
		       "  system:    %s (%lu KiB)\n"
		       "  data:      FAT16, %lu MiB (%sp2)%s\n"
		       "  packages:  %s\n"
		       "  from:      %s\n"
		       "  Wi-Fi:     %s\n",
		       c.profile->title, from, (unsigned long)(total / 1024),
		       (unsigned long)(data_sectors / 2048), disk,
		       two_slots ? ", and a spare system slot for osupdate" : "", packages[0] ? packages : "none",
		       packages[0] ? c.repo : "-", c.wifi_ssid[0] ? c.wifi_ssid : "none");
	}
	printf("The installed system's command line: \"%s\"\n", line);
	if (!yes && !confirm()) {
		printf("Nothing was written.\n");
		return 1;
	}
	if (c.wifi_ssid[0]) { /* joined first: packages may come over it */
		struct wstate w;
		wifi_read(&w);
		if ((strcmp(w.state, "connected") || strcmp(w.ssid, c.wifi_ssid))
		    && wifi_join(c.wifi_ssid, c.wifi_pass) != 0) {
			return fail("the Wi-Fi network cannot be joined; nothing was written", c.wifi_ssid);
		}
	}

	/* The data partition first (formatted, with SETUP.CFG), then the boot
	 * area, the MBR last: a disk left half-written doesn't look bootable. */
	char repo_dir[80] = ""; /* the CD's REPO, when the packages come from it */
	if (c.profile) {
		/* SETUP.CFG says what the installed system needs: install does it
		 * below, and leaves the file only if that fails, for setup to try
		 * again at the first start. */
		static struct file_in files[1];
		int nfiles = 1;
		const char *repo = c.repo;
		char cd[64];
		if (packages[0] && !strcmp(c.repo, "cd")) {
			if (!find_on_disks("REPO/INDEX.TXT", cd, sizeof(cd))) {
				return fail("--repo cd, but there is no install CD with a REPO", 0);
			}
			snprintf(repo_dir, sizeof(repo_dir), "%s/REPO", cd);
		}
		char cfg[1024];
		int n = snprintf(cfg, sizeof(cfg),
		                 "# ManiOS setup (install, 0.30.0): setup reads this at the first start.\r\n"
		                 "profile=%s\r\npackages=%s\r\nrepo=%s\r\nfallback=http://manios.nl/repo\r\n",
		                 c.profile->name, packages, repo);
		if (c.password[0] && n > 0 && (size_t)n < sizeof(cfg)) {
			char h[AUTH_LINE_MAX];
			auth_hash_password(c.password, h);
			n += snprintf(cfg + n, sizeof(cfg) - (size_t)n, "lockhash=%s\r\n", h);
		}
		if (c.rootpw[0] && n > 0 && (size_t)n < sizeof(cfg)) {
			char h[AUTH_LINE_MAX];
			auth_hash_password(c.rootpw, h);
			n += snprintf(cfg + n, sizeof(cfg) - (size_t)n, "roothash=%s\r\n", h);
		}
		name83("SETUP.CFG", files[0].name83);
		files[0].data = (uint8_t *)cfg;
		files[0].size = (uint32_t)n;
		printf("formatting the data partition...\n");
		if (mkfat_format(dst, path, data_start, data_sectors, "MANIOS", files, nfiles, 0)) {
			return fail("formatting the data partition failed", 0);
		}
	}
	memset(area + BA_CMDLINE, 0, BA_CMDLINE_MAX);
	memcpy(area + BA_CMDLINE, line, strlen(line));
	uint8_t mbr[SECTOR];
	memset(mbr, 0, sizeof(mbr));
	memcpy(mbr, area + mbr_off, 446);
	for (int part = 0; part < (c.profile ? 2 : 1); part++) {
		uint8_t *entry = mbr + 446 + 16 * part;
		uint32_t first = part ? data_start : START_SECTOR;
		uint32_t count = part ? data_sectors : part_sectors;
		entry[0] = part ? 0x00 : 0x80; /* the boot partition is the active one */
		entry[1] = 0xFE, entry[2] = 0xFF, entry[3] = 0xFF; /* CHS: "use the LBA" */
		entry[4] = part ? 0x06 : BOOTAREA_PARTITION_TYPE; /* FAT16 */
		entry[5] = 0xFE, entry[6] = 0xFF, entry[7] = 0xFF;
		for (int i = 0; i < 4; i++) {
			entry[8 + i] = (uint8_t)(first >> (8 * i));
			entry[12 + i] = (uint8_t)(count >> (8 * i));
		}
	}
	if (two_slots) {
		uint8_t *entry = mbr + 446 + 32; /* the third entry: the spare slot */
		entry[1] = 0xFE, entry[2] = 0xFF, entry[3] = 0xFF;
		entry[4] = BOOTAREA_SPARE_TYPE;
		entry[5] = 0xFE, entry[6] = 0xFF, entry[7] = 0xFF;
		for (int i = 0; i < 4; i++) {
			entry[8 + i] = (uint8_t)(spare_start >> (8 * i));
			entry[12 + i] = (uint8_t)(part_sectors >> (8 * i));
		}
	}
	mbr[510] = 0x55;
	mbr[511] = 0xAA;

	printf("writing the boot area (%lu KiB)...\n", (unsigned long)(total / 1024));
	if (write_at(dst, START_SECTOR * SECTOR, area, total) < 0
	    || write_at(dst, 0, mbr, sizeof(mbr)) < 0) {
		return fail("writing the disk failed", strerror(errno));
	}
	printf("checking what was written...\n");
	if (!same_at(dst, START_SECTOR * SECTOR, area, total) || !same_at(dst, 0, mbr, sizeof(mbr))) {
		return fail("the disk doesn't read back what was written", 0);
	}
	close(dst);
	free(area); /* pkg needs the memory */
	int later = c.profile ? complete(disk, &c, packages, repo_dir[0] ? repo_dir : c.repo) : 0;
	printf("ManiOS %s is installed on %s. Remove the CD and restart the machine.\n", version,
	       disk);
	if (later) {
		printf("At its first start, setup tries the rest again, then restarts once.\n");
	}
	return 0;
}
