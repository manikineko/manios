/* osupdate -- over-the-air updates of the system itself (ManiOS 1.0 Preview).
 *
 *   osupdate status            the running version, the slots, the repository's
 *   osupdate check             is there a newer ManiOS?
 *   osupdate install [-f]      download it, check it, write it to the spare
 *                              slot and make that the one that starts next
 *   osupdate rollback          make the other slot (the one before) start again
 *   -u URL, before the command, names another repository.
 *
 * How it stays safe. A disk made by the 1.0 installer (128 MiB or more) has two
 * system slots: the running one (partition type 0xDA) and a spare (0xDB). The
 * boot code starts the first 0xDA partition, so swapping the two types in the
 * MBR -- one sector, written last -- is what switches versions. Before that
 * the new image is checked: its SHA-256 and size against os.txt, os.txt's
 * Ed25519 signature (the repository's key, as for pkg), the boot area's own
 * header and CRC. A power cut before the swap leaves the old system as it was;
 * after it, the new one is complete. The old version stays in the other slot,
 * so rollback is the same swap. Disks without a spare slot (older installs,
 * small disks) are not touched: osupdate says so.
 *
 * The files: OSDIR/os.txt, os.sig and the image names in it:
 *   os VERSION full|base FILE SIZE SHA256
 * "full" is a system with ManiDE, "base" one without (picked by whether
 * /boot/bin/manide is here). The new image keeps this system's command line. */
#include <auth.h>
#include <bootarea.h>
#include <ed25519.h>
#include <errno.h>
#include <http.h>
#include <manios.h>
#include <sha256.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <zkt_abi.h>

#define DEFAULT_URL "http://manios.nl/repo"
#define SECTOR 512
#define CHUNK (64 * 1024)
#define IMAGE_MAX (14 * 1024 * 1024)

/* The repository signing key: the same as pkg's. */
static const char PUBLIC_KEY_HEX[] =
	"dd9cb68b51b10deb64aa80e455a711ad88ba6a17dd84fc561c3b9091fcf06020";

static const char *repo = DEFAULT_URL;

static int die(const char *what, const char *detail)
{
	fprintf(stderr, "osupdate: %s%s%s\n", what, detail ? ": " : "", detail ? detail : "");
	return 1;
}

/* --- a download into memory --- */

struct membuf {
	uint8_t *data;
	size_t len, cap;
};

static int to_mem(void *ctx, const void *data, size_t len)
{
	struct membuf *m = ctx;
	if (m->len + len > m->cap) {
		return -1;
	}
	memcpy(m->data + m->len, data, len);
	m->len += len;
	return 0;
}

static long fetch(const char *name, uint8_t *buf, size_t cap)
{
	char url[256];
	snprintf(url, sizeof(url), "%s/%s", repo, name);
	struct membuf m = { buf, 0, cap };
	struct http_result res;
	if (http_get(url, to_mem, &m, &res)) {
		fprintf(stderr, "osupdate: %s: %s\n", url, res.error);
		return -1;
	}
	if (res.status != 200) {
		fprintf(stderr, "osupdate: %s: HTTP %d\n", url, res.status);
		return -1;
	}
	return (long)m.len;
}

static int hexval(char c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
	       : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static int unhex(const char *s, uint8_t *out, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		int a = hexval(s[2 * i]), b = a < 0 ? -1 : hexval(s[2 * i + 1]);
		if (b < 0) {
			return -1;
		}
		out[i] = (uint8_t)(a << 4 | b);
	}
	return 0;
}

static void hex_of(const uint8_t *d, size_t n, char *out)
{
	static const char x[] = "0123456789abcdef";
	for (size_t i = 0; i < n; i++) {
		out[2 * i] = x[d[i] >> 4];
		out[2 * i + 1] = x[d[i] & 15];
	}
	out[2 * n] = 0;
}

/* --- versions --- */

static void version_parts(const char *v, long p[3])
{
	p[0] = p[1] = p[2] = 0;
	for (int i = 0; i < 3 && *v; i++) {
		p[i] = strtol(v, (char **)&v, 10);
		if (*v == '.') {
			v++;
		} else {
			break;
		}
	}
}

static int version_cmp(const char *a, const char *b)
{
	long x[3], y[3];
	version_parts(a, x);
	version_parts(b, y);
	for (int i = 0; i < 3; i++) {
		if (x[i] != y[i]) {
			return x[i] < y[i] ? -1 : 1;
		}
	}
	return 0;
}

/* --- the disk --- */

struct slots {
	char disk[16];
	int fd;
	int active, spare;             /* MBR entry numbers, or -1 */
	uint32_t start[4], count[4];
	uint8_t mbr[SECTOR];
	char active_version[17], spare_version[17];
};

static int pread_at(int fd, uint32_t sector, void *buf, uint32_t len)
{
	if (lseek(fd, (long)sector * SECTOR, SEEK_SET) != (long)sector * SECTOR) {
		return -1;
	}
	uint32_t done = 0;
	while (done < len) {
		long n = read(fd, (uint8_t *)buf + done, len - done);
		if (n <= 0) {
			return -1;
		}
		done += (uint32_t)n;
	}
	return 0;
}

static int pwrite_at(int fd, uint32_t sector, const void *buf, uint32_t len)
{
	if (lseek(fd, (long)sector * SECTOR, SEEK_SET) != (long)sector * SECTOR) {
		return -1;
	}
	uint32_t done = 0;
	while (done < len) {
		long n = write(fd, (const uint8_t *)buf + done, len - done > CHUNK ? CHUNK : len - done);
		if (n <= 0) {
			return -1;
		}
		done += (uint32_t)n;
	}
	return 0;
}

static int is_disk_name(const char *n)
{
	if (strncmp(n, "ata", 3) && strncmp(n, "sata", 4) && strncmp(n, "vd", 2)) {
		return 0;
	}
	const char *p = strrchr(n, 'p');
	return !(p && p > n && p[-1] >= '0' && p[-1] <= '9' && p[1] >= '0' && p[1] <= '9');
}

static void header_version(int fd, uint32_t sector, char out[17])
{
	uint8_t h[SECTOR];
	out[0] = 0;
	if (pread_at(fd, sector, h, SECTOR) == 0 && !memcmp(h, "ZKTBOOT1", 8)) {
		memcpy(out, h + BA_OS_VERSION, 16);
		out[16] = 0;
	}
}

/* The running system's boot area header (2 KiB). */
static int running_header(uint8_t h[2048])
{
	int fd = open("/dev/bootarea", OREAD);
	if (fd < 0) {
		return -1;
	}
	long n = 0, got;
	while (n < 2048 && (got = read(fd, h + n, (size_t)(2048 - n))) > 0) {
		n += got;
	}
	close(fd);
	return n == 2048 ? 0 : -1;
}

/* Finds the disk whose 0xDA partition holds the running system, and its
 * spare. 0: found; -1: no disk (a CD boot, say). */
static int find_slots(struct slots *s)
{
	uint8_t run[2048], head[2048];
	memset(s, 0, sizeof(*s));
	s->fd = -1;
	if (running_header(run) < 0) {
		return -1;
	}
	DIR *d = opendir("/dev");
	struct dirent *e;
	while (d && (e = readdir(d))) {
		if (!is_disk_name(e->d_name)) {
			continue;
		}
		char path[32];
		snprintf(path, sizeof(path), "/dev/%s", e->d_name);
		int fd = open(path, ORDWR);
		if (fd < 0) {
			continue;
		}
		if (pread_at(fd, 0, s->mbr, SECTOR) == 0 && s->mbr[510] == 0x55 && s->mbr[511] == 0xAA) {
			int act = -1, spare = -1;
			for (int i = 0; i < 4; i++) {
				uint8_t *en = s->mbr + 446 + 16 * i;
				s->start[i] = en[8] | en[9] << 8 | en[10] << 16 | (uint32_t)en[11] << 24;
				s->count[i] = en[12] | en[13] << 8 | en[14] << 16 | (uint32_t)en[15] << 24;
				if (en[4] == BOOTAREA_PARTITION_TYPE && act < 0) {
					act = i;
				} else if (en[4] == BOOTAREA_SPARE_TYPE && spare < 0) {
					spare = i;
				}
			}
			/* The running system's header and the active slot's are the same. */
			if (act >= 0 && pread_at(fd, s->start[act], head, 2048) == 0 && !memcmp(head, run, 2048)) {
				snprintf(s->disk, sizeof(s->disk), "%s", e->d_name);
				s->fd = fd;
				s->active = act;
				s->spare = spare;
				header_version(fd, s->start[act], s->active_version);
				if (spare >= 0) {
					header_version(fd, s->start[spare], s->spare_version);
				}
				closedir(d);
				return 0;
			}
		}
		close(fd);
	}
	if (d) {
		closedir(d);
	}
	return -1;
}

/* Swaps the two slots' types: the new first 0xDA starts next time. */
static int swap_slots(struct slots *s)
{
	uint8_t m[SECTOR], back[SECTOR];
	memcpy(m, s->mbr, SECTOR);
	m[446 + 16 * s->active + 4] = BOOTAREA_SPARE_TYPE;
	m[446 + 16 * s->spare + 4] = BOOTAREA_PARTITION_TYPE;
	/* The boot flag follows too. */
	m[446 + 16 * s->active] = 0x00;
	m[446 + 16 * s->spare] = 0x80;
	if (pwrite_at(s->fd, 0, m, SECTOR) < 0 || pread_at(s->fd, 0, back, SECTOR) < 0 || memcmp(m, back, SECTOR)) {
		return -1;
	}
	return 0;
}

/* --- what the repository offers --- */

struct offer {
	char version[32], file[96], sha[65];
	long size;
};

static int running_is_full(void)
{
	int fd = open("/boot/bin/manide", OREAD);
	if (fd >= 0) {
		close(fd);
		return 1;
	}
	return 0;
}

static int get_offer(struct offer *o)
{
	static uint8_t txt[8192], sig[256];
	long n = fetch("os/os.txt", txt, sizeof(txt) - 1);
	long m = n < 0 ? -1 : fetch("os/os.sig", sig, sizeof(sig) - 1);
	if (n < 0 || m < 0) {
		return -1;
	}
	txt[n] = 0;
	sig[m] = 0;
	uint8_t pk[32], sg[64];
	unhex(PUBLIC_KEY_HEX, pk, 32);
	if (m < 128 || unhex((char *)sig, sg, 64) < 0 || ed25519_verify(sg, txt, (size_t)n, pk) != 0) {
		return die("os.txt: the signature is not valid; nothing is believed", 0) * -1;
	}
	const char *want = running_is_full() ? "full" : "base";
	memset(o, 0, sizeof(*o));
	for (char *line = (char *)txt; *line;) {
		char *end = strchr(line, '\n');
		if (end) {
			*end = 0;
		}
		char ver[32], kind[8], file[96], sha[80];
		long size;
		if (sscanf(line, "os %31s %7s %95s %ld %79s", ver, kind, file, &size, sha) == 5 && !strcmp(kind, want)
		    && (!o->version[0] || version_cmp(ver, o->version) > 0)) {
			snprintf(o->version, sizeof(o->version), "%s", ver);
			snprintf(o->file, sizeof(o->file), "%s", file);
			snprintf(o->sha, sizeof(o->sha), "%s", sha);
			o->size = size;
		}
		if (!end) {
			break;
		}
		line = end + 1;
	}
	if (!o->version[0]) {
		return die("the repository has no system image of this kind", want) * -1;
	}
	return 0;
}

static void show_status(struct slots *s)
{
	uint8_t h[2048];
	char v[17] = "";
	if (running_header(h) == 0) {
		memcpy(v, h + BA_OS_VERSION, 16);
	}
	printf("running:   ManiOS %s (%s)\n", v, running_is_full() ? "full" : "base");
	if (s->fd < 0) {
		printf("slots:     none (not started from a hard disk with a ManiOS boot partition)\n");
		return;
	}
	printf("disk:      %s\n", s->disk);
	if (s->spare < 0) {
		printf("slots:     one; this disk has no spare slot, so osupdate cannot update it\n"
		       "           (disks installed by ManiOS 1.0 with 128 MiB or more have one)\n");
		return;
	}
	printf("slot now:  p%d, version %s\n", s->active + 1, s->active_version);
	printf("other:     p%d, version %s\n", s->spare + 1, s->spare_version[0] ? s->spare_version : "(empty)");
}

static int cmd_check(struct slots *s, int quiet)
{
	struct offer o;
	uint8_t h[2048];
	char v[17] = "";
	if (running_header(h) == 0) {
		memcpy(v, h + BA_OS_VERSION, 16);
	}
	if (get_offer(&o) < 0) {
		return 1;
	}
	int newer = version_cmp(o.version, v) > 0;
	if (!quiet) {
		printf("running ManiOS %s; the repository has %s: %s\n", v, o.version,
		       newer ? "an update is available (osupdate install)" : "you are up to date");
	}
	(void)s;
	return newer ? 0 : 10;
}

static int cmd_install(struct slots *s, int force)
{
	if (s->fd < 0) {
		return die("this system did not start from a hard disk's ManiOS partition", 0);
	}
	if (s->spare < 0) {
		return die("this disk has no spare system slot (only disks installed by ManiOS 1.0 with 128 MiB "
		           "or more have one): reinstall to use osupdate", 0);
	}
	struct offer o;
	uint8_t cur[2048];
	char v[17] = "";
	if (running_header(cur) < 0) {
		return die("cannot read the running system's header", 0);
	}
	memcpy(v, cur + BA_OS_VERSION, 16);
	if (get_offer(&o) < 0) {
		return 1;
	}
	if (!force && version_cmp(o.version, v) <= 0) {
		printf("ManiOS %s is the newest (running %s). Nothing to do (-f installs it anyway).\n", o.version, v);
		return 0;
	}
	if (o.size < 4096 || o.size > IMAGE_MAX || (uint32_t)o.size > s->count[s->spare] * SECTOR) {
		return die("the image does not fit the spare slot", 0);
	}
	if (auth_require("update the system") < 0) {
		fprintf(stderr, "osupdate: not allowed without the root password\n");
		return 1;
	}
	uint8_t *img = malloc((size_t)o.size);
	if (!img) {
		return die("not enough memory for the image", 0);
	}
	printf("downloading ManiOS %s (%ld KiB)...\n", o.version, o.size / 1024);
	long got = fetch(o.file, img, (size_t)o.size);
	if (got != o.size) {
		free(img);
		return die("the download is not the size os.txt gives", 0);
	}
	struct sha256 h;
	uint8_t digest[SHA256_BYTES];
	char dhex[65];
	sha256_init(&h);
	sha256_update(&h, img, (size_t)o.size);
	sha256_final(&h, digest);
	hex_of(digest, SHA256_BYTES, dhex);
	if (strcmp(dhex, o.sha)) {
		free(img);
		return die("the download does not match the signed SHA-256; nothing was written", 0);
	}
	/* It must be a boot area, whole and sound. */
	uint32_t total = bootarea_u32(img, BA_TOTAL);
	if (memcmp(img, "ZKTBOOT1", 8) || total != (uint32_t)o.size
	    || bootarea_crc32(0, img + BOOTAREA_ALIGN, total - BOOTAREA_ALIGN) != bootarea_u32(img, BA_CRC32)) {
		free(img);
		return die("the image is not a sound ManiOS boot area; nothing was written", 0);
	}
	memcpy(img + BA_CMDLINE, cur + BA_CMDLINE, BA_CMDLINE_MAX); /* this system's command line */
	printf("writing it to the spare slot (p%d)...\n", s->spare + 1);
	uint32_t at = s->start[s->spare];
	uint8_t *back = malloc(CHUNK);
	if (!back || pwrite_at(s->fd, at, img, total) < 0) {
		free(img);
		free(back);
		return die("writing the spare slot failed; the running system is untouched", strerror(errno));
	}
	for (uint32_t off = 0; off < total; off += CHUNK) {
		uint32_t n = total - off > CHUNK ? CHUNK : total - off;
		if (pread_at(s->fd, at + off / SECTOR, back, n) < 0 || memcmp(back, img + off, n)) {
			free(img);
			free(back);
			return die("the spare slot does not read back what was written; the running system is untouched", 0);
		}
	}
	free(img);
	free(back);
	if (swap_slots(s) < 0) {
		return die("could not switch slots; the running system is untouched", 0);
	}
	auth_sudo_forget();
	printf("ManiOS %s is in place and starts next. Restart to use it (reboot);\n"
	       "osupdate rollback goes back to %s.\n", o.version, v);
	return 0;
}

static int cmd_rollback(struct slots *s)
{
	if (s->fd < 0 || s->spare < 0) {
		return die("there is no other slot", 0);
	}
	if (!s->spare_version[0]) {
		return die("the other slot holds no ManiOS", 0);
	}
	if (auth_require("switch the system version") < 0) {
		fprintf(stderr, "osupdate: not allowed without the root password\n");
		return 1;
	}
	if (swap_slots(s) < 0) {
		return die("could not switch slots", 0);
	}
	printf("the next start is ManiOS %s (reboot).\n", s->spare_version);
	return 0;
}

int main(int argc, char **argv)
{
	int a = 1;
	if (a + 1 < argc && !strcmp(argv[a], "-u")) {
		repo = argv[a + 1];
		a += 2;
	}
	if (a >= argc) {
		fprintf(stderr, "usage: osupdate [-u URL] status | check | install [-f] | rollback\n");
		return 2;
	}
	const char *cmd = argv[a++];
	struct slots s;
	find_slots(&s);
	if (!strcmp(cmd, "status")) {
		show_status(&s);
		return 0;
	}
	if (!strcmp(cmd, "check")) {
		int r = cmd_check(&s, 0);
		return r == 10 ? 0 : r;
	}
	if (!strcmp(cmd, "install")) {
		return cmd_install(&s, a < argc && !strcmp(argv[a], "-f"));
	}
	if (!strcmp(cmd, "rollback")) {
		return cmd_rollback(&s);
	}
	fprintf(stderr, "usage: osupdate [-u URL] status | check | install [-f] | rollback\n");
	return 2;
}
