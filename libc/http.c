/* HTTP/1.1 + HTTPS (TLS 1.3) client (RFC 9110/9112):
 *   - Plain HTTP and TLS 1.3 HTTPS
 *   - Content-Length, chunked transfer coding, and EOF-delimited bodies
 *   - Transparent gzip (RFC 1952) and zlib/deflate (RFC 1950/1951) decompression
 *   - Up to 8 HTTP/HTTPS redirects (absolute, protocol-relative, root, relative) */
#include <errno.h>
#include <http.h>
#include <manios.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tls.h>

#define HEAD_MAX  8192
#define BUF       4096
#define MAX_COMP  (1536 * 1024)
#define MAX_UNCOMP (3072 * 1024)

struct conn {
	int fd;
	struct tls_conn *tls;
	unsigned char buf[BUF];
	char line[HEAD_MAX];
	size_t pos, len;
	int eof;
};

static int fill(struct conn *c)
{
	if (c->pos < c->len) return 1;
	if (c->eof) return 0;
	if (!c->tls) {
		struct zkt_pollfd pfd = { c->fd, 0 };
		if (poll(&pfd, 1, 6000) <= 0) {
			c->eof = 1;
			return -1;
		}
	}
	long n = c->tls ? tls_read(c->tls, c->buf, sizeof(c->buf))
	                : read(c->fd, c->buf, sizeof(c->buf));
	if (n <= 0) {
		c->eof = 1;
		return n < 0 ? -1 : 0;
	}
	c->pos = 0;
	c->len = (size_t)n;
	return 1;
}

/* Reads one CRLF line. If longer than max-1, truncates the excess rather than
 * failing the whole response (real sites often send >8 KB CSP/Link headers). */
static long getline_crlf(struct conn *c, char *line, size_t max)
{
	size_t n = 0;
	for (;;) {
		int r = fill(c);
		if (r <= 0) {
			if (n > 0) {
				line[n] = 0;
				return (long)n;
			}
			return -1;
		}
		char ch = (char)c->buf[c->pos++];
		if (ch == '\n') {
			if (n && line[n - 1] == '\r') n--;
			line[n] = 0;
			return (long)n;
		}
		if (n + 1 < max) {
			line[n++] = ch;
		}
	}
}

static int write_all(struct conn *c, const char *s, size_t len)
{
	while (len) {
		long n = c->tls ? tls_write(c->tls, s, len) : write(c->fd, s, len);
		if (n <= 0) return -1;
		s += n;
		len -= (size_t)n;
	}
	return 0;
}

/* --- RFC 1951 Raw Deflate + Gzip/Zlib Wrapper --- */

struct h_bit {
	const uint8_t *src;
	size_t len, pos;
	uint32_t buf;
	int bits;
};

static int h_need(struct h_bit *b, int n)
{
	while (b->bits < n) {
		if (b->pos >= b->len) return -1;
		b->buf |= (uint32_t)b->src[b->pos++] << b->bits;
		b->bits += 8;
	}
	return 0;
}

static uint32_t h_bits(struct h_bit *b, int n)
{
	if (n == 0) return 0;
	if (h_need(b, n) < 0) return 0;
	uint32_t v = b->buf & ((1u << n) - 1u);
	b->buf >>= n;
	b->bits -= n;
	return v;
}

struct h_huff {
	uint16_t count[16];
	uint16_t sym[288];
};

static int h_build(struct h_huff *h, const uint8_t *lens, int n)
{
	memset(h->count, 0, sizeof(h->count));
	for (int i = 0; i < n; i++) {
		if (lens[i] > 15) return -1;
		h->count[lens[i]]++;
	}
	h->count[0] = 0;
	uint16_t offs[16], sum = 0;
	for (int i = 1; i < 16; i++) {
		offs[i] = sum;
		sum = (uint16_t)(sum + h->count[i]);
	}
	for (int i = 0; i < n; i++) {
		if (lens[i]) h->sym[offs[lens[i]]++] = (uint16_t)i;
	}
	return 0;
}

static int h_decode(struct h_bit *b, const struct h_huff *h)
{
	int code = 0, first = 0, idx = 0;
	for (int len = 1; len <= 15; len++) {
		if (h_need(b, 1) < 0) return -1;
		code |= (int)(b->buf & 1u);
		b->buf >>= 1;
		b->bits--;
		int cnt = h->count[len];
		if (code - cnt < first) return h->sym[idx + (code - first)];
		idx += cnt;
		first = (first + cnt) << 1;
		code <<= 1;
	}
	return -1;
}

static int raw_inflate_dyn(const uint8_t *src, size_t src_len, uint8_t **out_buf, size_t *out_len)
{
	size_t cap = src_len * 4;
	if (cap < 16384) cap = 16384;
	if (cap > MAX_UNCOMP) cap = MAX_UNCOMP;
	uint8_t *dst = malloc(cap);
	if (!dst) return -1;

	struct h_bit b = { src, src_len, 0, 0, 0 };
	size_t out = 0;

	static const uint16_t lbase[29] = {
		3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258
	};
	static const uint8_t lextra[29] = {
		0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0
	};
	static const uint16_t dbase[30] = {
		1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,
		1025,1537,2049,3073,4097,6145,8193,12289,16385,24577
	};
	static const uint8_t dextra[30] = {
		0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13
	};
	static const uint8_t clord[19] = {
		16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15
	};

	struct h_huff *lit = malloc(sizeof(*lit));
	struct h_huff *dist = malloc(sizeof(*dist));
	struct h_huff *cl = malloc(sizeof(*cl));
	if (!lit || !dist || !cl) {
		free(dst); free(lit); free(dist); free(cl);
		return -1;
	}

	int rc = -1;
	int bfinal = 0;
	while (!bfinal) {
		if (h_need(&b, 3) < 0) goto done;
		bfinal = (int)h_bits(&b, 1);
		int btype = (int)h_bits(&b, 2);
		if (btype == 0) {
			b.buf = 0; b.bits = 0;
			if (b.pos + 4 > b.len) goto done;
			uint16_t len = (uint16_t)(b.src[b.pos] | (b.src[b.pos + 1] << 8));
			b.pos += 4;
			if (b.pos + len > b.len) goto done;
			while (out + len > cap) {
				if (cap >= MAX_UNCOMP) { len = (uint16_t)(MAX_UNCOMP - out); break; }
				size_t ncap = cap * 2;
				if (ncap > MAX_UNCOMP) ncap = MAX_UNCOMP;
				uint8_t *nd = realloc(dst, ncap);
				if (!nd) goto done;
				dst = nd; cap = ncap;
			}
			memcpy(dst + out, b.src + b.pos, len);
			b.pos += len;
			out += len;
			if (out >= MAX_UNCOMP) { rc = 0; goto done; }
		} else if (btype == 1 || btype == 2) {
			uint8_t lens[288 + 32];
			int nlit = 288, ndist = 32;
			if (btype == 1) {
				for (int i = 0; i <= 143; i++) lens[i] = 8;
				for (int i = 144; i <= 255; i++) lens[i] = 9;
				for (int i = 256; i <= 279; i++) lens[i] = 7;
				for (int i = 280; i <= 287; i++) lens[i] = 8;
				for (int i = 0; i < 32; i++) lens[288 + i] = 5;
			} else {
				nlit = (int)h_bits(&b, 5) + 257;
				ndist = (int)h_bits(&b, 5) + 1;
				int ncl = (int)h_bits(&b, 4) + 4;
				if (nlit > 286 || ndist > 30) goto done;
				uint8_t clens[19];
				memset(clens, 0, sizeof(clens));
				for (int i = 0; i < ncl; i++) clens[clord[i]] = (uint8_t)h_bits(&b, 3);
				if (h_build(cl, clens, 19) < 0) goto done;
				int i = 0;
				while (i < nlit + ndist) {
					int s = h_decode(&b, cl);
					if (s < 0) goto done;
					if (s < 16) {
						lens[i++] = (uint8_t)s;
					} else {
						uint8_t val = 0; int rep = 0;
						if (s == 16) {
							if (i == 0) goto done;
							val = lens[i - 1]; rep = 3 + (int)h_bits(&b, 2);
						} else if (s == 17) rep = 3 + (int)h_bits(&b, 3);
						else if (s == 18) rep = 11 + (int)h_bits(&b, 7);
						else goto done;
						if (i + rep > nlit + ndist) goto done;
						while (rep--) lens[i++] = val;
					}
				}
			}
			if (h_build(lit, lens, nlit) < 0 || h_build(dist, lens + nlit, ndist) < 0)
				goto done;
			for (;;) {
				int s = h_decode(&b, lit);
				if (s < 0) goto done;
				if (s < 256) {
					if (out >= cap) {
						if (cap >= MAX_UNCOMP) { rc = 0; goto done; }
						size_t ncap = cap * 2;
						if (ncap > MAX_UNCOMP) ncap = MAX_UNCOMP;
						uint8_t *nd = realloc(dst, ncap);
						if (!nd) goto done;
						dst = nd; cap = ncap;
					}
					dst[out++] = (uint8_t)s;
				} else if (s == 256) {
					break;
				} else {
					s -= 257;
					if (s >= 29) goto done;
					size_t length = lbase[s] + h_bits(&b, lextra[s]);
					int ds = h_decode(&b, dist);
					if (ds < 0 || ds >= 30) goto done;
					size_t distance = dbase[ds] + h_bits(&b, dextra[ds]);
					if (distance == 0 || distance > out) goto done;
					while (out + length > cap) {
						if (cap >= MAX_UNCOMP) { length = MAX_UNCOMP - out; break; }
						size_t ncap = cap * 2;
						if (ncap > MAX_UNCOMP) ncap = MAX_UNCOMP;
						uint8_t *nd = realloc(dst, ncap);
						if (!nd) goto done;
						dst = nd; cap = ncap;
					}
					while (length--) {
						dst[out] = dst[out - distance];
						out++;
					}
					if (out >= MAX_UNCOMP) { rc = 0; goto done; }
				}
			}
		} else {
			goto done;
		}
	}
	rc = 0;

done:
	free(lit); free(dist); free(cl);
	if (rc == 0 || out > 0) {
		*out_buf = dst;
		*out_len = out;
		return 0;
	}
	free(dst);
	return -1;
}

static int decompress_http_body(int enc, const uint8_t *in, size_t in_len,
                                uint8_t **out_buf, size_t *out_len)
{
	if (enc == 1) { /* gzip (RFC 1952) */
		if (in_len < 10 || in[0] != 0x1f || in[1] != 0x8b || in[2] != 8) return -1;
		uint8_t flg = in[3];
		size_t p = 10;
		if (flg & 0x04) { /* FEXTRA */
			if (p + 2 > in_len) return -1;
			size_t xl = (size_t)(in[p] | (in[p + 1] << 8));
			p += 2 + xl;
		}
		if (flg & 0x08) { while (p < in_len && in[p]) p++; p++; } /* FNAME */
		if (flg & 0x10) { while (p < in_len && in[p]) p++; p++; } /* FCOMMENT */
		if (flg & 0x02) p += 2; /* FHCRC */
		if (p >= in_len) return -1;
		return raw_inflate_dyn(in + p, in_len - p, out_buf, out_len);
	}
	if (enc == 2) { /* deflate (RFC 1950 zlib or raw RFC 1951) */
		if (in_len >= 2 && (in[0] & 0x0F) == 8 && (((uint32_t)in[0] * 256u + in[1]) % 31u) == 0) {
			size_t p = (in[1] & 0x20) ? 6 : 2;
			if (p < in_len && raw_inflate_dyn(in + p, in_len - p, out_buf, out_len) == 0)
				return 0;
		}
		return raw_inflate_dyn(in, in_len, out_buf, out_len);
	}
	return -1;
}

/* --- Body Streaming / Buffering --- */

struct comp_acc {
	uint8_t *buf;
	size_t len, cap;
};

static int comp_sink(void *ctx, const void *data, size_t n)
{
	struct comp_acc *a = ctx;
	if (a->len >= MAX_COMP) return 0;
	if (a->len + n > MAX_COMP) n = MAX_COMP - a->len;
	if (a->len + n > a->cap) {
		size_t ncap = a->cap ? a->cap * 2 : 16384;
		while (ncap < a->len + n) ncap *= 2;
		if (ncap > MAX_COMP) ncap = MAX_COMP;
		uint8_t *nb = realloc(a->buf, ncap);
		if (!nb) return -1;
		a->buf = nb;
		a->cap = ncap;
	}
	memcpy(a->buf + a->len, data, n);
	a->len += n;
	return 0;
}

/* Hands the sink up to `want` bytes (want < 0: until the end). */
static int body(struct conn *c, long want, http_sink sink, void *ctx, struct http_result *res)
{
	while (want != 0) {
		int r = fill(c);
		if (r < 0) {
			snprintf(res->error, sizeof(res->error), "connection failed while reading");
			return -1;
		}
		if (r == 0) {
			if (want > 0) {
				snprintf(res->error, sizeof(res->error), "connection closed early");
				return -1;
			}
			return 0;
		}
		size_t n = c->len - c->pos;
		if (want > 0 && (long)n > want) n = (size_t)want;
		if (sink && sink(ctx, c->buf + c->pos, n)) {
			snprintf(res->error, sizeof(res->error), "stopped");
			return -1;
		}
		c->pos += n;
		if (want > 0) want -= (long)n;
	}
	return 0;
}

static int ieq_prefix(const char *s, const char *prefix)
{
	for (; *prefix; s++, prefix++) {
		char a = *s, b = *prefix;
		if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
		if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
		if (a != b) return 0;
	}
	return 1;
}

static int has_token_ci(const char *s, const char *tok)
{
	size_t tl = strlen(tok);
	for (; *s; s++) {
		if (ieq_prefix(s, tok)) {
			char nxt = s[tl];
			if (!nxt || nxt == ' ' || nxt == ',' || nxt == ';' || nxt == '\r')
				return 1;
		}
	}
	return 0;
}

/* --- Private TLD (.babrai / .maneki) RFC 8484 HTTP/2 DoH Resolver --- */

struct doh_server {
	const char *name;
	const char *sni;
	const char *authority;
	const char *bootstrap_ip;
	unsigned port;
};

static const struct doh_server DOH_ZYGDNS = {
	"ZygDNS", "dns.zyghosting.online", "dns.zyghosting.online", "64.247.176.250", 443
};
static const struct doh_server DOH_MANIKINEKO = {
	"Manikineko", "doh.babrai.com", "doh.babrai.com:8443", "81.169.237.72", 8443
};

#define DOH_CACHE_MAX 16
struct doh_cache_ent {
	char host[128];
	char ip[32];
};

static struct doh_cache_ent doh_cache[DOH_CACHE_MAX];
static int doh_cache_n = 0;
static int stat_dns_public = 0;
static int stat_dns_babrai = 0;
static int stat_dns_maneki = 0;
static int stat_dns_cache  = 0;

void http_clear_dns_cache(void)
{
	doh_cache_n = 0;
}

void http_dns_stats(int *public_q, int *babrai_q, int *maneki_q, int *cache_hits)
{
	if (public_q) *public_q = stat_dns_public;
	if (babrai_q) *babrai_q = stat_dns_babrai;
	if (maneki_q) *maneki_q = stat_dns_maneki;
	if (cache_hits) *cache_hits = stat_dns_cache;
}

/* Match final DNS label only (whole-label, case-insensitive, stripping trailing '.'). */
static int private_tld_for_host(const char *host)
{
	if (!host || !host[0]) return 0;
	size_t len = strlen(host);
	while (len > 0 && host[len - 1] == '.') len--;
	if (len == 0) return 0;
	size_t start = len;
	while (start > 0 && host[start - 1] != '.') start--;
	size_t l = len - start;
	const char *lbl = host + start;
	if (l == 6 && ieq_prefix(lbl, "babrai")) return 1;
	if (l == 6 && ieq_prefix(lbl, "maneki")) return 2;
	return 0;
}

static size_t build_dns_a_query(const char *host, uint8_t *out, size_t cap)
{
	if (cap < 32) return 0;
	memset(out, 0, 12);
	out[2] = 0x01; /* RD = 1 */
	out[5] = 0x01; /* QDCOUNT = 1 */
	size_t p = 12;
	const char *s = host;
	while (*s) {
		const char *dot = strchr(s, '.');
		size_t ll = dot ? (size_t)(dot - s) : strlen(s);
		if (ll == 0) { if (!dot) break; s = dot + 1; continue; }
		if (ll > 63 || p + 1 + ll + 5 >= cap) return 0;
		out[p++] = (uint8_t)ll;
		memcpy(out + p, s, ll);
		p += ll;
		if (!dot) break;
		s = dot + 1;
	}
	out[p++] = 0;    /* root label */
	out[p++] = 0x00; out[p++] = 0x01; /* QTYPE = A */
	out[p++] = 0x00; out[p++] = 0x01; /* QCLASS = IN */
	return p;
}

static size_t dns_skip_name(const uint8_t *buf, size_t len, size_t p)
{
	int guard = 0;
	while (p < len && guard++ < 64) {
		uint8_t c = buf[p];
		if (c == 0) return p + 1;
		if ((c & 0xC0) == 0xC0) return (p + 2 <= len) ? (p + 2) : len;
		p += 1 + c;
	}
	return len;
}

/* Returns 0 on A record found (writes ip_out), 1 on NXDOMAIN (final), -1 on retryable error. */
static int parse_dns_a_resp(const uint8_t *buf, size_t len, char *ip_out, size_t ip_cap)
{
	if (len < 12) return -1;
	uint8_t rcode = buf[3] & 0x0Fu;
	if (rcode == 3) return 1; /* NXDOMAIN */
	if (rcode != 0) return -1; /* SERVFAIL / FORMERR / REFUSED */
	uint16_t qd = (uint16_t)((buf[4] << 8) | buf[5]);
	uint16_t an = (uint16_t)((buf[6] << 8) | buf[7]);
	size_t p = 12;
	for (uint16_t i = 0; i < qd; i++) {
		p = dns_skip_name(buf, len, p);
		if (p + 4 > len) return -1;
		p += 4;
	}
	for (uint16_t i = 0; i < an; i++) {
		p = dns_skip_name(buf, len, p);
		if (p + 10 > len) return -1;
		uint16_t rtype = (uint16_t)((buf[p] << 8) | buf[p + 1]);
		uint16_t rcls  = (uint16_t)((buf[p + 2] << 8) | buf[p + 3]);
		uint16_t rdlen = (uint16_t)((buf[p + 8] << 8) | buf[p + 9]);
		p += 10;
		if (p + rdlen > len) return -1;
		if (rtype == 1 && rcls == 1 && rdlen == 4) {
			snprintf(ip_out, ip_cap, "%u.%u.%u.%u", buf[p], buf[p + 1], buf[p + 2], buf[p + 3]);
			return 0;
		}
		p += rdlen;
	}
	return 1; /* NOERROR with no A record (NODATA) */
}

static int tls_read_exact(struct tls_conn *tls, uint8_t *dst, size_t n)
{
	while (n) {
		long r = tls_read(tls, dst, n);
		if (r <= 0) return -1;
		dst += r;
		n -= (size_t)r;
	}
	return 0;
}

static int tls_write_exact(struct tls_conn *tls, const void *src, size_t n)
{
	const uint8_t *p = src;
	while (n) {
		long w = tls_write(tls, p, n);
		if (w <= 0) return -1;
		p += w;
		n -= (size_t)w;
	}
	return 0;
}

static size_t hpack_lit_idx(uint8_t *dst, uint8_t idx, const char *val)
{
	size_t p = 0;
	if (idx < 15) {
		dst[p++] = idx;
	} else {
		dst[p++] = 0x0F;
		dst[p++] = (uint8_t)(idx - 15);
	}
	size_t vl = strlen(val);
	if (vl > 126) vl = 126;
	dst[p++] = (uint8_t)vl;
	memcpy(dst + p, val, vl);
	return p + vl;
}

/* Perform one RFC 8484 POST /dns-query over HTTP/2 + TLS 1.3 via bootstrap IP. */
static int doh_query_server(const struct doh_server *srv, const char *host,
                            char *ip_out, size_t ip_cap, char *err, size_t err_sz)
{
	uint8_t qbuf[256];
	size_t qlen = build_dns_a_query(host, qbuf, sizeof(qbuf));
	if (qlen == 0) {
		snprintf(err, err_sz, "doh: bad hostname");
		return -1;
	}

	char dialstr[96];
	snprintf(dialstr, sizeof(dialstr), "tcp!%s!%u", srv->bootstrap_ip, srv->port);
	int fd = dial(dialstr);
	if (fd < 0) {
		snprintf(err, err_sz, "doh: cannot reach %s (%s)", srv->name, srv->bootstrap_ip);
		return -1;
	}
	struct tls_conn *tls = tls_connect_alpn(fd, srv->sni, "h2", err, err_sz);
	if (!tls) {
		close(fd);
		return -1;
	}

	/* Build HTTP/2 preface + client SETTINGS + Stream 1 HEADERS + DATA */
	static const char H2_PREFACE[24] = "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n";
	static const uint8_t H2_SETTINGS[9] = { 0, 0, 0, 0x04, 0x00, 0, 0, 0, 0 };
	static const uint8_t H2_SETTINGS_ACK[9] = { 0, 0, 0, 0x04, 0x01, 0, 0, 0, 0 };

	uint8_t hblk[256];
	size_t hp = 0;
	hblk[hp++] = 0x83; /* :method: POST */
	hblk[hp++] = 0x87; /* :scheme: https */
	hp += hpack_lit_idx(hblk + hp, 4, "/dns-query");
	hp += hpack_lit_idx(hblk + hp, 1, srv->authority);
	hp += hpack_lit_idx(hblk + hp, 31, "application/dns-message");
	hp += hpack_lit_idx(hblk + hp, 19, "application/dns-message");
	char cl_s[16];
	snprintf(cl_s, sizeof(cl_s), "%u", (unsigned)qlen);
	hp += hpack_lit_idx(hblk + hp, 28, cl_s);

	uint8_t hdr_f[9] = {
		(uint8_t)(hp >> 16), (uint8_t)(hp >> 8), (uint8_t)hp,
		0x01, 0x04, /* HEADERS, END_HEADERS */
		0x00, 0x00, 0x00, 0x01 /* stream 1 */
	};
	uint8_t data_f[9] = {
		(uint8_t)(qlen >> 16), (uint8_t)(qlen >> 8), (uint8_t)qlen,
		0x00, 0x01, /* DATA, END_STREAM */
		0x00, 0x00, 0x00, 0x01 /* stream 1 */
	};

	int rc = -1;
	uint8_t *resp = malloc(2048);
	uint8_t *fbuf = malloc(4096);
	size_t rlen = 0;
	if (!resp || !fbuf) {
		snprintf(err, err_sz, "doh: out of memory");
		goto done;
	}

	if (tls_write_exact(tls, H2_PREFACE, 24) < 0 ||
	    tls_write_exact(tls, H2_SETTINGS, 9) < 0 ||
	    tls_write_exact(tls, hdr_f, 9) < 0 ||
	    tls_write_exact(tls, hblk, hp) < 0 ||
	    tls_write_exact(tls, data_f, 9) < 0 ||
	    tls_write_exact(tls, qbuf, qlen) < 0) {
		snprintf(err, err_sz, "doh: write failed to %s", srv->name);
		goto done;
	}

	int http_ok = 0;
	for (int frames = 0; frames < 32; frames++) {
		uint8_t fh[9];
		if (tls_read_exact(tls, fh, 9) < 0) break;
		uint32_t flen = ((uint32_t)fh[0] << 16) | ((uint32_t)fh[1] << 8) | fh[2];
		uint8_t ftype = fh[3];
		uint8_t fflags = fh[4];
		uint32_t sid = (((uint32_t)(fh[5] & 0x7F) << 24) | ((uint32_t)fh[6] << 16) |
		                ((uint32_t)fh[7] << 8) | fh[8]);
		if (flen > 4096) {
			/* Drain oversized frame */
			uint32_t rem = flen;
			while (rem) {
				size_t st = rem > 4096 ? 4096 : rem;
				if (tls_read_exact(tls, fbuf, st) < 0) goto parse_resp;
				rem -= (uint32_t)st;
			}
			continue;
		}
		if (flen > 0 && tls_read_exact(tls, fbuf, flen) < 0) break;

		if (ftype == 0x04 && !(fflags & 0x01)) { /* SETTINGS */
			tls_write_exact(tls, H2_SETTINGS_ACK, 9);
		} else if (ftype == 0x06 && !(fflags & 0x01) && flen == 8) { /* PING */
			uint8_t pack[17] = { 0, 0, 8, 0x06, 0x01, 0, 0, 0, 0 };
			memcpy(pack + 9, fbuf, 8);
			tls_write_exact(tls, pack, 17);
		} else if (ftype == 0x01 && sid == 1) { /* HEADERS */
			size_t off = 0;
			if (fflags & 0x08) off += 1;
			if (fflags & 0x20) off += 5;
			if (off < flen && fbuf[off] == 0x88) http_ok = 1; /* :status: 200 */
			if (fflags & 0x01) break; /* END_STREAM */
		} else if (ftype == 0x00 && sid == 1) { /* DATA */
			size_t off = 0, plen = flen;
			if ((fflags & 0x08) && flen > 0) {
				uint8_t pad = fbuf[0];
				off = 1;
				if (1u + pad < plen) plen -= (1u + pad);
				else plen = 0;
			}
			if (plen > 0 && rlen < 2048) {
				size_t cp = (rlen + plen <= 2048) ? plen : (2048 - rlen);
				memcpy(resp + rlen, fbuf + off, cp);
				rlen += cp;
			}
			if (fflags & 0x01) break; /* END_STREAM */
		} else if (ftype == 0x03 || ftype == 0x07) { /* RST_STREAM / GOAWAY */
			break;
		}
	}

parse_resp:
	if (rlen >= 12 && (http_ok || (resp[2] & 0x80))) {
		rc = parse_dns_a_resp(resp, rlen, ip_out, ip_cap);
		if (rc == 1) snprintf(err, err_sz, "%s: NXDOMAIN (via %s DoH)", host, srv->name);
		else if (rc < 0) snprintf(err, err_sz, "doh: invalid DNS response from %s", srv->name);
	} else {
		snprintf(err, err_sz, "doh: %s returned no DNS answer", srv->name);
	}

done:
	free(resp);
	free(fbuf);
	tls_close(tls);
	close(fd);
	return rc;
}

static int doh_resolve_private(const char *host, int tld_kind, char *ip_out, size_t ip_cap,
                               char *err, size_t err_sz)
{
	/* Check in-memory cache first */
	for (int i = 0; i < doh_cache_n; i++) {
		if (ieq_prefix(doh_cache[i].host, host) && strlen(doh_cache[i].host) == strlen(host)) {
			stat_dns_cache++;
			snprintf(ip_out, ip_cap, "%s", doh_cache[i].ip);
			return 0;
		}
	}
	if (tld_kind == 1) stat_dns_babrai++;
	else if (tld_kind == 2) stat_dns_maneki++;

	const struct doh_server *chain[2];
	if (tld_kind == 1) { chain[0] = &DOH_ZYGDNS; chain[1] = &DOH_MANIKINEKO; }
	else { chain[0] = &DOH_MANIKINEKO; chain[1] = &DOH_ZYGDNS; }

	for (int i = 0; i < 2; i++) {
		int rc = doh_query_server(chain[i], host, ip_out, ip_cap, err, err_sz);
		if (rc == 0) {
			if (doh_cache_n >= DOH_CACHE_MAX) {
				for (int j = 0; j + 1 < DOH_CACHE_MAX; j++) doh_cache[j] = doh_cache[j + 1];
				doh_cache_n = DOH_CACHE_MAX - 1;
			}
			snprintf(doh_cache[doh_cache_n].host, sizeof(doh_cache[0].host), "%s", host);
			snprintf(doh_cache[doh_cache_n].ip, sizeof(doh_cache[0].ip), "%s", ip_out);
			doh_cache_n++;
			return 0;
		}
		if (rc == 1) return -1; /* NXDOMAIN / NODATA is final, do not retry */
	}
	return -1;
}

/* --- In-memory Cookie Jar --- */

#define MAX_COOKIES 32
struct http_cookie {
	char host[96];
	char path[64];
	char name[48];
	char value[128];
};

static struct http_cookie cookie_jar[MAX_COOKIES];
static int cookie_count = 0;

void http_clear_cookies(void)
{
	cookie_count = 0;
}

static int host_matches_domain(const char *host, const char *dom)
{
	if (!host || !dom || !dom[0]) return 0;
	if (dom[0] == '.') dom++;
	size_t hl = strlen(host), dl = strlen(dom);
	if (hl < dl) return 0;
	if (hl == dl) return ieq_prefix(host, dom);
	return host[hl - dl - 1] == '.' && ieq_prefix(host + hl - dl, dom);
}

static void cookie_store(const char *req_host, const char *hdr_val)
{
	while (*hdr_val == ' ' || *hdr_val == '\t') hdr_val++;
	const char *eq = strchr(hdr_val, '=');
	const char *semi = strchr(hdr_val, ';');
	if (!eq || (semi && eq > semi)) return;
	size_t nlen = (size_t)(eq - hdr_val);
	while (nlen > 0 && hdr_val[nlen - 1] == ' ') nlen--;
	if (nlen == 0 || nlen >= sizeof(cookie_jar[0].name)) return;

	const char *vstart = eq + 1;
	size_t vlen = semi ? (size_t)(semi - vstart) : strlen(vstart);
	while (vlen > 0 && (vstart[vlen - 1] == ' ' || vstart[vlen - 1] == '\r')) vlen--;
	if (vlen >= sizeof(cookie_jar[0].value)) vlen = sizeof(cookie_jar[0].value) - 1;

	char dom[96];
	char cpath[64];
	snprintf(dom, sizeof(dom), "%s", req_host);
	snprintf(cpath, sizeof(cpath), "/");
	int delete_it = 0;

	const char *p = semi;
	while (p && *p == ';') {
		p++;
		while (*p == ' ' || *p == '\t') p++;
		const char *next = strchr(p, ';');
		size_t alen = next ? (size_t)(next - p) : strlen(p);
		if (ieq_prefix(p, "domain=")) {
			const char *d = p + 7;
			size_t dl = alen - 7;
			if (dl > 0 && d[0] == '.') { d++; dl--; }
			if (dl > 0 && dl < sizeof(dom)) {
				char cand[96];
				memcpy(cand, d, dl);
				cand[dl] = 0;
				if (host_matches_domain(req_host, cand))
					snprintf(dom, sizeof(dom), "%s", cand);
			}
		} else if (ieq_prefix(p, "path=")) {
			size_t pl = alen - 5;
			if (pl > 0 && pl < sizeof(cpath)) {
				memcpy(cpath, p + 5, pl);
				cpath[pl] = 0;
			}
		} else if (ieq_prefix(p, "max-age=0")) {
			delete_it = 1;
		}
		p = next;
	}

	char name[48];
	memcpy(name, hdr_val, nlen);
	name[nlen] = 0;

	for (int i = 0; i < cookie_count; i++) {
		if (strcmp(cookie_jar[i].name, name) == 0 &&
		    ieq_prefix(cookie_jar[i].host, dom) && strlen(cookie_jar[i].host) == strlen(dom)) {
			if (delete_it) {
				for (int j = i; j + 1 < cookie_count; j++) cookie_jar[j] = cookie_jar[j + 1];
				cookie_count--;
				return;
			}
			memcpy(cookie_jar[i].value, vstart, vlen);
			cookie_jar[i].value[vlen] = 0;
			snprintf(cookie_jar[i].path, sizeof(cookie_jar[i].path), "%s", cpath);
			return;
		}
	}
	if (delete_it) return;
	if (cookie_count >= MAX_COOKIES) {
		for (int j = 0; j + 1 < MAX_COOKIES; j++) cookie_jar[j] = cookie_jar[j + 1];
		cookie_count = MAX_COOKIES - 1;
	}
	struct http_cookie *ck = &cookie_jar[cookie_count++];
	snprintf(ck->host, sizeof(ck->host), "%s", dom);
	snprintf(ck->path, sizeof(ck->path), "%s", cpath);
	snprintf(ck->name, sizeof(ck->name), "%s", name);
	memcpy(ck->value, vstart, vlen);
	ck->value[vlen] = 0;
}

static void cookie_build_header(const char *host, const char *path, char *out, size_t cap)
{
	out[0] = 0;
	size_t off = 0;
	for (int i = 0; i < cookie_count; i++) {
		const struct http_cookie *ck = &cookie_jar[i];
		if (!host_matches_domain(host, ck->host)) continue;
		size_t pl = strlen(ck->path);
		if (pl > 0 && strncmp(path, ck->path, pl) != 0) continue;
		int n = snprintf(out + off, cap - off, "%s%s=%s",
		                 off == 0 ? "Cookie: " : "; ", ck->name, ck->value);
		if (n <= 0 || off + (size_t)n + 3 >= cap) break;
		off += (size_t)n;
	}
	if (off > 0 && off + 2 < cap) {
		out[off++] = '\r';
		out[off++] = '\n';
		out[off] = 0;
	}
}

static int once(const char *url, const char *method, const char *content_type,
                const void *post_body, size_t post_len,
                http_sink sink, void *ctx, struct http_result *res)
{
	char *host = malloc(256);
	char *path = malloc(1024);
	char *dialstr = malloc(300);
	char *req = malloc(2560);
	char *ck_hdr = malloc(1024);
	struct conn *c = calloc(1, sizeof(*c));
	if (!host || !path || !dialstr || !req || !ck_hdr || !c) {
		free(host); free(path); free(dialstr); free(req); free(ck_hdr); free(c);
		snprintf(res->error, sizeof(res->error), "out of memory");
		return -1;
	}
	c->fd = -1;

	unsigned port = 80;
	int use_tls = 0;
	const char *h;
	if (strncmp(url, "http://", 7) == 0) {
		h = url + 7;
	} else if (strncmp(url, "https://", 8) == 0) {
		h = url + 8;
		port = 443;
		use_tls = 1;
	} else {
		snprintf(res->error, sizeof(res->error), "only http:// and https:// URLs are supported");
		goto fail_early;
	}
	const char *slash = strchr(h, '/');
	size_t hl = slash ? (size_t)(slash - h) : strlen(h);
	if (!hl || hl >= 256) {
		snprintf(res->error, sizeof(res->error), "bad host in URL");
		goto fail_early;
	}
	memcpy(host, h, hl);
	host[hl] = 0;
	char *colon = strchr(host, ':');
	if (colon) {
		*colon = 0;
		port = (unsigned)atoi(colon + 1);
		if (!port || port > 65535) {
			snprintf(res->error, sizeof(res->error), "bad port in URL");
			goto fail_early;
		}
	}
	snprintf(path, 1024, "%s", slash ? slash : "/");

	int ptld = private_tld_for_host(host);
	const char *dial_host = host;
	char doh_ip[32];
	doh_ip[0] = 0;
	if (ptld != 0) {
		if (doh_resolve_private(host, ptld, doh_ip, sizeof(doh_ip), res->error, sizeof(res->error)) < 0) {
			goto fail_early;
		}
		snprintf(res->resolved_ip, sizeof(res->resolved_ip), "%s", doh_ip);
		dial_host = doh_ip;
	} else {
		stat_dns_public++;
	}
	snprintf(dialstr, 300, "tcp!%s!%u", dial_host, port);

	c->fd = dial(dialstr);
	if (c->fd < 0) {
		snprintf(res->error, sizeof(res->error), "cannot connect to %s:%u: %s", host, port,
		         strerror(errno));
		goto fail_early;
	}
	if (use_tls) {
		c->tls = tls_connect(c->fd, host, res->error, sizeof(res->error));
		if (!c->tls) {
			close(c->fd);
			goto fail_early;
		}
		int has_root = tls_has_babrai_root(c->tls);
		if (!ptld && has_root) {
			snprintf(res->error, sizeof(res->error), "cert: private Babrai CA rejected for public host");
			tls_close(c->tls);
			c->tls = NULL;
			close(c->fd);
			goto fail_early;
		}
		res->babrai_ca = has_root;
	}

	cookie_build_header(host, path, ck_hdr, 1024);
	int n;
	if (post_body && post_len > 0) {
		n = snprintf(req, 2560,
		             "%s %s HTTP/1.1\r\n"
		             "Host: %s\r\n"
		             "User-Agent: Mozilla/5.0 (compatible; BabraiBrowser/0.4; ManiOS)\r\n"
		             "Accept: text/html,application/xhtml+xml,application/xml;q=0.9,image/webp,image/png,image/jpeg,image/gif,*/*;q=0.8\r\n"
		             "Accept-Language: en-US,en;q=0.9\r\n"
		             "Accept-Encoding: gzip, deflate\r\n"
		             "Content-Type: %s\r\n"
		             "Content-Length: %u\r\n"
		             "%s"
		             "Connection: close\r\n\r\n",
		             method, path, host,
		             content_type ? content_type : "application/x-www-form-urlencoded",
		             (unsigned)post_len, ck_hdr);
	} else {
		n = snprintf(req, 2560,
		             "%s %s HTTP/1.1\r\n"
		             "Host: %s\r\n"
		             "User-Agent: Mozilla/5.0 (compatible; BabraiBrowser/0.4; ManiOS)\r\n"
		             "Accept: text/html,application/xhtml+xml,application/xml;q=0.9,image/webp,image/png,image/jpeg,image/gif,*/*;q=0.8\r\n"
		             "Accept-Language: en-US,en;q=0.9\r\n"
		             "Accept-Encoding: gzip, deflate\r\n"
		             "%s"
		             "Connection: close\r\n\r\n",
		             method, path, host, ck_hdr);
	}
	int rc = -1;
	char *line = c->line;
	if (n <= 0 || (size_t)n >= 2560 || write_all(c, req, (size_t)n) ||
	    (post_body && post_len > 0 && write_all(c, post_body, post_len))) {
		snprintf(res->error, sizeof(res->error), "cannot send the request");
		goto out;
	}
	if (getline_crlf(c, line, HEAD_MAX) < 0 || strncmp(line, "HTTP/1.", 7) != 0
	    || strlen(line) < 12) {
		snprintf(res->error, sizeof(res->error), "not an HTTP response");
		goto out;
	}
	res->status = atoi(line + 9);
	res->length = -1;
	res->location[0] = 0;
	int chunked = 0;
	int encoding = 0; /* 0=identity, 1=gzip, 2=deflate */
	for (;;) {
		long ln = getline_crlf(c, line, HEAD_MAX);
		if (ln < 0) {
			snprintf(res->error, sizeof(res->error), "bad response headers");
			goto out;
		}
		if (ln == 0) break;
		if (ieq_prefix(line, "content-length:")) {
			res->length = atol(line + 15);
		} else if (ieq_prefix(line, "transfer-encoding:") && has_token_ci(line + 18, "chunked")) {
			chunked = 1;
		} else if (ieq_prefix(line, "content-encoding:")) {
			if (has_token_ci(line + 17, "gzip") || has_token_ci(line + 17, "x-gzip"))
				encoding = 1;
			else if (has_token_ci(line + 17, "deflate"))
				encoding = 2;
		} else if (ieq_prefix(line, "content-type:")) {
			const char *v = line + 13;
			while (*v == ' ') v++;
			snprintf(res->content_type, sizeof(res->content_type), "%s", v);
		} else if (ieq_prefix(line, "location:")) {
			const char *v = line + 9;
			while (*v == ' ') v++;
			snprintf(res->location, sizeof(res->location), "%s", v);
		} else if (ieq_prefix(line, "set-cookie:")) {
			cookie_store(host, line + 11);
		}
	}
	if (res->status < 200 || res->status >= 300) {
		rc = 0; /* caller decides; redirects & errors don't feed sink */
		goto out;
	}

	http_sink target_sink = sink;
	void *target_ctx = ctx;
	struct comp_acc acc = { NULL, 0, 0 };
	if (encoding != 0) {
		target_sink = comp_sink;
		target_ctx = &acc;
	}

	if (chunked) {
		for (;;) {
			if (getline_crlf(c, line, HEAD_MAX) < 0) {
				snprintf(res->error, sizeof(res->error), "bad chunk");
				free(acc.buf);
				goto out;
			}
			long size = strtol(line, 0, 16);
			if (size < 0) {
				snprintf(res->error, sizeof(res->error), "bad chunk size");
				free(acc.buf);
				goto out;
			}
			if (size == 0) break;
			if (body(c, size, target_sink, target_ctx, res) || getline_crlf(c, line, HEAD_MAX) != 0) {
				if (!res->error[0]) snprintf(res->error, sizeof(res->error), "bad chunk end");
				free(acc.buf);
				goto out;
			}
		}
		rc = 0;
	} else {
		rc = body(c, res->length, target_sink, target_ctx, res);
	}

	if (rc == 0 && encoding != 0) {
		if (acc.len > 0 && sink) {
			uint8_t *ubuf = NULL;
			size_t ulen = 0;
			if (decompress_http_body(encoding, acc.buf, acc.len, &ubuf, &ulen) == 0 && ubuf) {
				size_t off = 0;
				while (off < ulen) {
					size_t step = (ulen - off > 4096) ? 4096 : (ulen - off);
					if (sink(ctx, ubuf + off, step)) {
						snprintf(res->error, sizeof(res->error), "stopped");
						rc = -1;
						break;
					}
					off += step;
				}
				free(ubuf);
			} else {
				snprintf(res->error, sizeof(res->error), "bad compressed body");
				rc = -1;
			}
		}
		free(acc.buf);
	}

out:
	if (c->tls) tls_close(c->tls);
	if (c->fd >= 0) close(c->fd);
	free(host); free(path); free(dialstr); free(req); free(ck_hdr); free(c);
	return rc;

fail_early:
	free(host); free(path); free(dialstr); free(req); free(ck_hdr); free(c);
	return -1;
}

static int http_request(const char *url, const char *method, const char *content_type,
                        const void *post_body, size_t post_len,
                        http_sink sink, void *ctx, struct http_result *res)
{
	char *next = malloc(512);
	char *base = malloc(320);
	if (!next || !base) {
		free(next); free(base);
		snprintf(res->error, sizeof(res->error), "out of memory");
		return -1;
	}
	snprintf(next, 512, "%s", url);
	for (int hop = 0; hop < 8; hop++) {
		memset(res, 0, sizeof(*res));
		snprintf(res->final_url, sizeof(res->final_url), "%s", next);
		if (once(next, method, content_type, post_body, post_len, sink, ctx, res)) {
			free(next); free(base);
			return -1;
		}
		int s = res->status;
		if ((s == 301 || s == 302 || s == 303 || s == 307 || s == 308) && res->location[0]) {
			if (s == 301 || s == 302 || s == 303) {
				method = "GET";
				post_body = NULL;
				post_len = 0;
			}
			if (strncmp(res->location, "http://", 7) == 0
			    || strncmp(res->location, "https://", 8) == 0) {
				snprintf(next, 512, "%s", res->location);
			} else if (strncmp(res->location, "//", 2) == 0) {
				const char *scheme = (strncmp(next, "http://", 7) == 0) ? "http:" : "https:";
				snprintf(next, 512, "%s%s", scheme, res->location);
			} else if (res->location[0] == '/') {
				const char *sep = strstr(next, "://");
				const char *slash = sep ? strchr(sep + 3, '/') : NULL;
				size_t base_len = slash ? (size_t)(slash - next) : strlen(next);
				if (base_len >= 320) base_len = 319;
				memcpy(base, next, base_len);
				base[base_len] = '\0';
				snprintf(next, 512, "%s%s", base, res->location);
			} else {
				const char *sep = strstr(next, "://");
				const char *last_sl = sep ? strrchr(sep + 3, '/') : NULL;
				size_t dir_len = last_sl ? (size_t)(last_sl - next + 1) : strlen(next);
				if (dir_len >= 318) dir_len = 318;
				memcpy(base, next, dir_len);
				if (!last_sl) base[dir_len++] = '/';
				base[dir_len] = '\0';
				snprintf(next, 512, "%s%s", base, res->location);
			}
			continue;
		}
		free(next); free(base);
		return 0;
	}
	free(next); free(base);
	snprintf(res->error, sizeof(res->error), "too many redirects");
	return -1;
}

int http_get(const char *url, http_sink sink, void *ctx, struct http_result *res)
{
	return http_request(url, "GET", NULL, NULL, 0, sink, ctx, res);
}

int http_post(const char *url, const char *content_type,
              const void *body_data, size_t body_len,
              http_sink sink, void *ctx, struct http_result *res)
{
	return http_request(url, "POST", content_type, body_data, body_len, sink, ctx, res);
}
