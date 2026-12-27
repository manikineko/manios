/* auth.c -- see auth.h. */
#include <auth.h>
#include <dirent.h>
#include <manios.h>
#include <sha256.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <zkt_abi.h>

static void hex(const unsigned char *b, size_t n, char *out)
{
	static const char d[] = "0123456789abcdef";
	for (size_t i = 0; i < n; i++) {
		out[2 * i] = d[b[i] >> 4];
		out[2 * i + 1] = d[b[i] & 15];
	}
	out[2 * n] = '\0';
}

static int unhex(const char *s, unsigned char *out, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		unsigned v = 0;
		for (int k = 0; k < 2; k++) {
			char c = s[2 * i + k];
			v = v * 16 + (unsigned)(c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 99);
		}
		if (v > 255) {
			return -1;
		}
		out[i] = (unsigned char)v;
	}
	return 0;
}

static void derive(const unsigned char salt[16], const char *pw, unsigned char out[SHA256_BYTES])
{
	struct sha256 c;
	sha256_init(&c);
	sha256_update(&c, salt, 16);
	sha256_update(&c, pw, strlen(pw));
	sha256_final(&c, out);
	for (int i = 0; i < 4096; i++) {
		sha256_init(&c);
		sha256_update(&c, out, SHA256_BYTES);
		sha256_update(&c, salt, 16);
		sha256_final(&c, out);
	}
}

static void random_bytes(void *buf, size_t len)
{
	int fd = open("/dev/random", OREAD);
	size_t got = 0;
	if (fd >= 0) {
		long n;
		while (got < len && (n = read(fd, (char *)buf + got, len - got)) > 0) {
			got += (size_t)n;
		}
		close(fd);
	}
	/* no /dev/random (before 0.31): the clock, which is better than nothing but not secret */
	for (uint32_t s = uptime_ms() * 2654435761u + (uint32_t)time(NULL); got < len; got++) {
		s = s * 1103515245u + 12345u;
		((unsigned char *)buf)[got] = (unsigned char)(s >> 16);
	}
}

void auth_hash_password(const char *pw, char *out)
{
	unsigned char salt[16], h[SHA256_BYTES];
	random_bytes(salt, sizeof salt);
	derive(salt, pw, h);
	strcpy(out, "sha256:");
	hex(salt, sizeof salt, out + 7);
	out[39] = ':';
	hex(h, sizeof h, out + 40);
}

int auth_check_line(const char *line, const char *pw)
{
	const char *s = line;
	if (strncmp(s, "sha256:", 7)) {
		const char *colon = strchr(s, ':'); /* "NAME:sha256:..." */
		if (!colon) {
			return 0;
		}
		s = colon + 1;
	}
	if (strncmp(s, "sha256:", 7) || strlen(s) < 40 + 64 || s[39] != ':') {
		return 0;
	}
	unsigned char salt[16], want[SHA256_BYTES], got[SHA256_BYTES];
	if (unhex(s + 7, salt, 16) || unhex(s + 40, want, SHA256_BYTES)) {
		return 0;
	}
	derive(salt, pw, got);
	unsigned char diff = 0;
	for (int i = 0; i < SHA256_BYTES; i++) {
		diff |= (unsigned char)(got[i] ^ want[i]);
	}
	memset(got, 0, sizeof got);
	return diff == 0;
}

int auth_check_file(const char *file, const char *name, const char *pw)
{
	FILE *f = fopen(file, "r");
	if (!f) {
		return 0;
	}
	char line[256];
	int ok = 0;
	while (fgets(line, sizeof line, f)) {
		char *s = line;
		if (name) {
			size_t n = strlen(name);
			if (strncmp(s, name, n) || s[n] != ':') {
				continue;
			}
		} else if (strncmp(s, "sha256:", 7)) {
			continue;
		}
		ok = auth_check_line(s, pw);
		break;
	}
	fclose(f);
	return ok;
}

int auth_read_secret(const char *prompt, char *buf, size_t size)
{
	fprintf(stderr, "%s", prompt);
	fflush(stderr);
	struct zkt_dirent in;
	int console = fstat(0, &in) == 0 && in.type == ZKT_TYPE_DEVICE && !strcmp(in.name, "cons");
	int ctl = console ? open("/dev/consctl", OWRITE) : -1;
	if (ctl < 0 || write(ctl, "rawon", 5) != 5) {
		if (ctl >= 0) {
			close(ctl);
		}
		if (!fgets(buf, (int)size, stdin)) {
			return -1;
		}
		buf[strcspn(buf, "\r\n")] = '\0';
		return 0;
	}
	size_t n = 0;
	int rc = 0;
	for (;;) {
		char c;
		if (read(0, &c, 1) != 1 || c == 3) {
			rc = -1;
			break;
		}
		if (c == '\r' || c == '\n') {
			break;
		}
		if ((c == 8 || c == 127) && n) {
			n--;
		} else if ((unsigned char)c >= 32 && n < size - 1) {
			buf[n++] = c;
		}
	}
	buf[n] = '\0';
	write(ctl, "rawoff", 6);
	close(ctl);
	fprintf(stderr, "\n");
	return rc;
}

/* --- the root account --- */

static int is_dir(const char *p)
{
	int fd = open(p, OREAD);
	struct zkt_dirent d;
	int r = fd >= 0 && fstat(fd, &d) == 0 && d.type == ZKT_TYPE_DIR;
	if (fd >= 0) {
		close(fd);
	}
	return r;
}

/* manios/etc under the first disk that has a manios directory. */
static const char *etc_dir(void)
{
	static char path[96];
	if (path[0]) {
		return path;
	}
	DIR *d = opendir("/n");
	if (!d) {
		return NULL;
	}
	struct dirent *e;
	while ((e = readdir(d))) {
		char p[96];
		if (e->d_name[0] == '.') {
			continue;
		}
		snprintf(p, sizeof p, "/n/%s/manios", e->d_name);
		if (is_dir(p)) {
			snprintf(path, sizeof path, "%s/etc", p);
			break;
		}
	}
	closedir(d);
	return path[0] ? path : NULL;
}

const char *auth_root_file(void)
{
	static char path[128];
	const char *etc = etc_dir();
	if (!etc) {
		return NULL;
	}
	snprintf(path, sizeof path, "%s/root.pw", etc);
	return path;
}

int auth_have_root(void)
{
	const char *f = auth_root_file();
	if (!f) {
		return 0;
	}
	int fd = open(f, OREAD);
	if (fd < 0) {
		return 0;
	}
	char line[8];
	long n = read(fd, line, sizeof line);
	close(fd);
	return n >= 7 && !strncmp(line, "sha256:", 7);
}

int auth_check_root(const char *pw)
{
	const char *f = auth_root_file();
	return f && auth_check_file(f, NULL, pw);
}

int auth_set_root(const char *pw)
{
	const char *f = auth_root_file();
	const char *etc = etc_dir();
	if (!f || !etc) {
		return -1;
	}
	mkdir(etc, 0755);
	char line[AUTH_LINE_MAX], tmp[140];
	auth_hash_password(pw, line);
	snprintf(tmp, sizeof tmp, "%s.new", f);
	FILE *o = fopen(tmp, "w");
	if (!o) {
		return -1;
	}
	fprintf(o, "%s\n", line);
	if (fclose(o) != 0) {
		return -1;
	}
	remove(f);
	if (rename(tmp, f) < 0) {
		return -1;
	}
	auth_sudo_forget();
	return 0;
}

/* sudo's token: the wall-clock second it was granted, in manios/etc/sudo.ts.
 * Without a set clock there is no token (the 5 minutes can't be told). */
static const char *token_file(void)
{
	static char path[128];
	const char *etc = etc_dir();
	if (!etc) {
		return NULL;
	}
	snprintf(path, sizeof path, "%s/sudo.ts", etc);
	return path;
}

static int clock_set(void)
{
	return time(NULL) > 1000000000L;
}

int auth_sudo_valid(void)
{
	const char *f = token_file();
	if (!f || !clock_set()) {
		return 0;
	}
	FILE *t = fopen(f, "r");
	if (!t) {
		return 0;
	}
	char line[24];
	long then = fgets(line, sizeof line, t) ? atol(line) : 0;
	fclose(t);
	long now = (long)time(NULL);
	return then > 0 && now >= then && now - then < AUTH_SUDO_SECONDS;
}

void auth_sudo_grant(void)
{
	const char *f = token_file();
	if (!f || !clock_set()) {
		return;
	}
	FILE *t = fopen(f, "w");
	if (t) {
		fprintf(t, "%ld\n", (long)time(NULL));
		fclose(t);
	}
}

void auth_sudo_forget(void)
{
	const char *f = token_file();
	if (f) {
		remove(f);
	}
}

int auth_require(const char *what)
{
	if (!auth_have_root() || auth_sudo_valid()) {
		return 0;
	}
	for (int tries = 0; tries < 3; tries++) {
		char pw[AUTH_PW_MAX], prompt[96];
		snprintf(prompt, sizeof prompt, "root password (to %s): ", what);
		if (auth_read_secret(prompt, pw, sizeof pw) < 0) {
			return -1;
		}
		int ok = auth_check_root(pw);
		memset(pw, 0, sizeof pw);
		if (ok) {
			return 0;
		}
		fprintf(stderr, "wrong password\n");
	}
	return -1;
}
