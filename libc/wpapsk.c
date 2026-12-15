/* The WPA2-Personal key: SHA-1 (FIPS 180-4), HMAC (RFC 2104) and PBKDF2
 * (RFC 8018), a copy of zkt/net/wpa.c's for userspace. */
#include <wpapsk.h>
#include <stdint.h>
#include <string.h>

struct sha1 {
	uint32_t h[5];
	uint8_t buf[64];
	uint32_t nbytes; /* total, assumed < 2^29 */
	unsigned fill;
};

static uint32_t rol(uint32_t x, unsigned n)
{
	return x << n | x >> (32 - n);
}

static void put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static void sha1_block(uint32_t h[5], const uint8_t *p)
{
	uint32_t w[80];
	for (int i = 0; i < 16; i++) {
		w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8
		       | p[4 * i + 3];
	}
	for (int i = 16; i < 80; i++) {
		w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
	}
	uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
	for (int i = 0; i < 80; i++) {
		uint32_t f, k;
		if (i < 20) {
			f = (b & c) | (~b & d);
			k = 0x5a827999u;
		} else if (i < 40) {
			f = b ^ c ^ d;
			k = 0x6ed9eba1u;
		} else if (i < 60) {
			f = (b & c) | (b & d) | (c & d);
			k = 0x8f1bbcdcu;
		} else {
			f = b ^ c ^ d;
			k = 0xca62c1d6u;
		}
		uint32_t t = rol(a, 5) + f + e + k + w[i];
		e = d;
		d = c;
		c = rol(b, 30);
		b = a;
		a = t;
	}
	h[0] += a;
	h[1] += b;
	h[2] += c;
	h[3] += d;
	h[4] += e;
}

static void sha1_init(struct sha1 *s)
{
	s->h[0] = 0x67452301u;
	s->h[1] = 0xefcdab89u;
	s->h[2] = 0x98badcfeu;
	s->h[3] = 0x10325476u;
	s->h[4] = 0xc3d2e1f0u;
	s->nbytes = 0;
	s->fill = 0;
}

static void sha1_update(struct sha1 *s, const uint8_t *d, size_t n)
{
	s->nbytes += (uint32_t)n;
	while (n) {
		size_t take = 64 - s->fill;
		if (take > n) {
			take = n;
		}
		memcpy(s->buf + s->fill, d, take);
		s->fill += (unsigned)take;
		d += take;
		n -= take;
		if (s->fill == 64) {
			sha1_block(s->h, s->buf);
			s->fill = 0;
		}
	}
}

static void sha1_final(struct sha1 *s, uint8_t out[20])
{
	uint32_t bits_hi = s->nbytes >> 29, bits_lo = s->nbytes << 3;
	s->buf[s->fill++] = 0x80;
	if (s->fill > 56) {
		memset(s->buf + s->fill, 0, 64 - s->fill);
		sha1_block(s->h, s->buf);
		s->fill = 0;
	}
	memset(s->buf + s->fill, 0, 56 - s->fill);
	put_be32(s->buf + 56, bits_hi);
	put_be32(s->buf + 60, bits_lo);
	sha1_block(s->h, s->buf);
	for (int i = 0; i < 5; i++) {
		put_be32(out + 4 * i, s->h[i]);
	}
}

/* HMAC with the two padded-key states kept: two blocks per PBKDF2 round. */
struct hmac {
	struct sha1 in, out;
};

static void hmac_init(struct hmac *h, const uint8_t *key, size_t klen)
{
	uint8_t k[64], pad[64];
	memset(k, 0, sizeof(k));
	if (klen > 64) {
		struct sha1 s;
		sha1_init(&s);
		sha1_update(&s, key, klen);
		sha1_final(&s, k);
	} else {
		memcpy(k, key, klen);
	}
	for (int i = 0; i < 64; i++) {
		pad[i] = k[i] ^ 0x36;
	}
	sha1_init(&h->in);
	sha1_update(&h->in, pad, 64);
	for (int i = 0; i < 64; i++) {
		pad[i] = k[i] ^ 0x5c;
	}
	sha1_init(&h->out);
	sha1_update(&h->out, pad, 64);
	memset(k, 0, sizeof(k));
}

static void hmac_run(const struct hmac *h, const uint8_t *d1, size_t n1, const uint8_t *d2, size_t n2,
                     uint8_t out[20])
{
	struct sha1 s = h->in;
	uint8_t inner[20];
	sha1_update(&s, d1, n1);
	if (n2) {
		sha1_update(&s, d2, n2);
	}
	sha1_final(&s, inner);
	s = h->out;
	sha1_update(&s, inner, 20);
	sha1_final(&s, out);
}

void wpa_psk_hex(const char *passphrase, const char *ssid, char out[65])
{
	static const char HEX[] = "0123456789abcdef";
	size_t len = strlen(passphrase), hex = 0;
	while (hex < len && strchr("0123456789abcdefABCDEF", passphrase[hex])) {
		hex++;
	}
	if (len == 64 && hex == 64) { /* already the key (as /dev/wifi takes it) */
		for (int i = 0; i < 64; i++) {
			out[i] = (char)(passphrase[i] | 0x20);
		}
		out[64] = '\0';
		return;
	}
	uint8_t pmk[40];
	struct hmac h;
	hmac_init(&h, (const uint8_t *)passphrase, strlen(passphrase));
	for (unsigned block = 1; block <= 2; block++) {
		uint8_t tail[4], u[20], t[20];
		put_be32(tail, block);
		hmac_run(&h, (const uint8_t *)ssid, strlen(ssid), tail, 4, u); /* U1 = HMAC(P, S || INT(i)) */
		memcpy(t, u, 20);
		for (int r = 1; r < 4096; r++) {
			hmac_run(&h, u, 20, 0, 0, u);
			for (int i = 0; i < 20; i++) {
				t[i] ^= u[i];
			}
		}
		memcpy(pmk + 20 * (block - 1), t, 20);
	}
	for (int i = 0; i < 32; i++) {
		out[2 * i] = HEX[pmk[i] >> 4];
		out[2 * i + 1] = HEX[pmk[i] & 15];
	}
	out[64] = '\0';
	memset(pmk, 0, sizeof(pmk));
	memset(&h, 0, sizeof(h));
}
