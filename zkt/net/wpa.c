/* WPA2-Personal: see wpa.h. */
#include "wpa.h"
#include "kstring.h"
#include "net.h"
#include "random.h"

/* --- SHA-1 (FIPS 180-4) --------------------------------------------- */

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

static void sha1_block(uint32_t h[5], const uint8_t *p)
{
	uint32_t w[80];
	for (int i = 0; i < 16; i++) {
		w[i] = get_be32(p + 4 * i);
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

void wpa_sha1(const uint8_t *data, size_t len, uint8_t out[20])
{
	struct sha1 s;
	sha1_init(&s);
	sha1_update(&s, data, len);
	sha1_final(&s, out);
}

/* HMAC with the two padded-key states kept, so PBKDF2 pays two blocks per round. */
struct hmac {
	struct sha1 in, out;
};

static void hmac_init(struct hmac *h, const uint8_t *key, size_t klen)
{
	uint8_t k[64], pad[64];
	memset(k, 0, sizeof(k));
	if (klen > 64) {
		wpa_sha1(key, klen, k);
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

void wpa_hmac_sha1(const uint8_t *key, size_t klen, const uint8_t *data, size_t len, uint8_t out[20])
{
	struct hmac h;
	hmac_init(&h, key, klen);
	hmac_run(&h, data, len, 0, 0, out);
}

void wpa_pmk(const char *pass, const uint8_t *ssid, size_t ssid_len, uint8_t pmk[32])
{
	size_t plen = strlen(pass);
	/* 64 hex digits are the key itself, not a passphrase */
	if (plen == 64) {
		bool hex = true;
		for (size_t i = 0; i < 64 && hex; i++) {
			char c = pass[i];
			hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
		}
		if (hex) {
			for (int i = 0; i < 32; i++) {
				uint8_t v[2];
				for (int j = 0; j < 2; j++) {
					char c = pass[2 * i + j];
					v[j] = (uint8_t)(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
				}
				pmk[i] = (uint8_t)(v[0] << 4 | v[1]);
			}
			return;
		}
	}
	struct hmac h;
	hmac_init(&h, (const uint8_t *)pass, plen);
	for (unsigned block = 1; block <= 2; block++) {
		uint8_t salt_tail[4], u[20], t[20];
		put_be32(salt_tail, block);
		/* U1 = HMAC(pass, ssid || INT(block)) : the salt is two pieces */
		struct sha1 s = h.in;
		sha1_update(&s, ssid, ssid_len);
		sha1_update(&s, salt_tail, 4);
		uint8_t inner[20];
		sha1_final(&s, inner);
		s = h.out;
		sha1_update(&s, inner, 20);
		sha1_final(&s, u);
		memcpy(t, u, 20);
		for (int i = 1; i < 4096; i++) {
			hmac_run(&h, u, 20, 0, 0, u);
			for (int j = 0; j < 20; j++) {
				t[j] ^= u[j];
			}
		}
		memcpy(pmk + (block - 1) * 20, t, block == 1 ? 20 : 12);
	}
}

/* 802.11i PRF: label || 0 || data || counter, HMAC-SHA1 under k. */
static void prf(const uint8_t *k, size_t klen, const char *label, const uint8_t *data, size_t dlen,
                uint8_t *out, size_t outlen)
{
	uint8_t msg[128];
	size_t ll = strlen(label);
	memcpy(msg, label, ll);
	msg[ll] = 0;
	memcpy(msg + ll + 1, data, dlen);
	size_t mlen = ll + 1 + dlen + 1;
	for (unsigned i = 0; outlen; i++) {
		uint8_t h[20];
		msg[mlen - 1] = (uint8_t)i;
		wpa_hmac_sha1(k, klen, msg, mlen, h);
		size_t n = outlen < 20 ? outlen : 20;
		memcpy(out, h, n);
		out += n;
		outlen -= n;
	}
}

/* --- AES-128 (FIPS 197) ------------------------------------------------ */

static uint8_t sbox[256], isbox[256];
static bool aes_ready;

static uint8_t xtime(uint8_t x)
{
	return (uint8_t)((x << 1) ^ ((x >> 7) * 0x1b));
}

static uint8_t gmul(uint8_t a, uint8_t b)
{
	uint8_t r = 0;
	while (b) {
		if (b & 1) {
			r ^= a;
		}
		a = xtime(a);
		b >>= 1;
	}
	return r;
}

static uint8_t rotl8(uint8_t x, int n)
{
	return (uint8_t)((x << n) | (x >> (8 - n)));
}

static void aes_tables(void)
{
	if (aes_ready) {
		return;
	}
	uint8_t p = 1, q = 1;
	do {
		p = (uint8_t)(p ^ (p << 1) ^ ((p & 0x80) ? 0x1b : 0)); /* p * 3 */
		q ^= (uint8_t)(q << 1);
		q ^= (uint8_t)(q << 2);
		q ^= (uint8_t)(q << 4);
		if (q & 0x80) {
			q ^= 0x09; /* q / 3 */
		}
		uint8_t x = (uint8_t)(q ^ rotl8(q, 1) ^ rotl8(q, 2) ^ rotl8(q, 3) ^ rotl8(q, 4));
		sbox[p] = (uint8_t)(x ^ 0x63);
	} while (p != 1);
	sbox[0] = 0x63;
	for (int i = 0; i < 256; i++) {
		isbox[sbox[i]] = (uint8_t)i;
	}
	aes_ready = true;
}

void aes_set_key(struct aes_key *k, const uint8_t key[16])
{
	aes_tables();
	memcpy(k->rk, key, 16);
	uint8_t rcon = 1;
	for (int i = 16; i < 176; i += 4) {
		uint8_t t[4];
		memcpy(t, k->rk + i - 4, 4);
		if (i % 16 == 0) {
			uint8_t t0 = t[0];
			t[0] = (uint8_t)(sbox[t[1]] ^ rcon);
			t[1] = sbox[t[2]];
			t[2] = sbox[t[3]];
			t[3] = sbox[t0];
			rcon = xtime(rcon);
		}
		for (int j = 0; j < 4; j++) {
			k->rk[i + j] = (uint8_t)(k->rk[i - 16 + j] ^ t[j]);
		}
	}
}

static void add_round(uint8_t s[16], const uint8_t *rk)
{
	for (int i = 0; i < 16; i++) {
		s[i] ^= rk[i];
	}
}

void aes_encrypt(const struct aes_key *k, const uint8_t in[16], uint8_t out[16])
{
	uint8_t s[16], t[16];
	memcpy(s, in, 16);
	add_round(s, k->rk);
	for (int r = 1; r <= 10; r++) {
		for (int i = 0; i < 16; i++) {
			s[i] = sbox[s[i]];
		}
		for (int c = 0; c < 4; c++) { /* ShiftRows */
			for (int row = 0; row < 4; row++) {
				t[row + 4 * c] = s[row + 4 * ((c + row) & 3)];
			}
		}
		if (r < 10) {
			for (int c = 0; c < 4; c++) { /* MixColumns */
				const uint8_t *a = t + 4 * c;
				uint8_t *d = s + 4 * c;
				d[0] = (uint8_t)(xtime(a[0]) ^ (xtime(a[1]) ^ a[1]) ^ a[2] ^ a[3]);
				d[1] = (uint8_t)(a[0] ^ xtime(a[1]) ^ (xtime(a[2]) ^ a[2]) ^ a[3]);
				d[2] = (uint8_t)(a[0] ^ a[1] ^ xtime(a[2]) ^ (xtime(a[3]) ^ a[3]));
				d[3] = (uint8_t)((xtime(a[0]) ^ a[0]) ^ a[1] ^ a[2] ^ xtime(a[3]));
			}
		} else {
			memcpy(s, t, 16);
		}
		add_round(s, k->rk + 16 * r);
	}
	memcpy(out, s, 16);
}

void aes_decrypt(const struct aes_key *k, const uint8_t in[16], uint8_t out[16])
{
	uint8_t s[16], t[16];
	memcpy(s, in, 16);
	add_round(s, k->rk + 160);
	for (int r = 9; r >= 0; r--) {
		for (int c = 0; c < 4; c++) { /* InvShiftRows */
			for (int row = 0; row < 4; row++) {
				t[row + 4 * ((c + row) & 3)] = s[row + 4 * c];
			}
		}
		for (int i = 0; i < 16; i++) {
			t[i] = isbox[t[i]];
		}
		add_round(t, k->rk + 16 * r);
		if (r > 0) {
			for (int c = 0; c < 4; c++) { /* InvMixColumns */
				const uint8_t *a = t + 4 * c;
				uint8_t *d = s + 4 * c;
				d[0] = (uint8_t)(gmul(a[0], 14) ^ gmul(a[1], 11) ^ gmul(a[2], 13) ^ gmul(a[3], 9));
				d[1] = (uint8_t)(gmul(a[0], 9) ^ gmul(a[1], 14) ^ gmul(a[2], 11) ^ gmul(a[3], 13));
				d[2] = (uint8_t)(gmul(a[0], 13) ^ gmul(a[1], 9) ^ gmul(a[2], 14) ^ gmul(a[3], 11));
				d[3] = (uint8_t)(gmul(a[0], 11) ^ gmul(a[1], 13) ^ gmul(a[2], 9) ^ gmul(a[3], 14));
			}
		} else {
			memcpy(s, t, 16);
		}
	}
	memcpy(out, s, 16);
}

int aes_unwrap(const uint8_t kek[16], const uint8_t *in, size_t inlen, uint8_t *out)
{
	if (inlen < 24 || inlen % 8 || inlen > 8 * 40) {
		return -1;
	}
	size_t n = inlen / 8 - 1;
	struct aes_key k;
	aes_set_key(&k, kek);
	uint8_t a[8], b[16];
	memcpy(a, in, 8);
	memcpy(out, in + 8, n * 8);
	for (int j = 5; j >= 0; j--) {
		for (size_t i = n; i >= 1; i--) {
			uint32_t t = (uint32_t)(n * (unsigned)j + i);
			uint8_t tt[4];
			put_be32(tt, t);
			memcpy(b, a, 8);
			b[4] ^= tt[0];
			b[5] ^= tt[1];
			b[6] ^= tt[2];
			b[7] ^= tt[3];
			memcpy(b + 8, out + (i - 1) * 8, 8);
			aes_decrypt(&k, b, b);
			memcpy(a, b, 8);
			memcpy(out + (i - 1) * 8, b + 8, 8);
		}
	}
	for (int i = 0; i < 8; i++) {
		if (a[i] != 0xa6) {
			return -1;
		}
	}
	return 0;
}

/* --- AES-CCM (RFC 3610), M = 8, L = 2 ------------------------------------ */

static void ccm_mac(const struct aes_key *k, const uint8_t nonce[13], const uint8_t *aad,
                    size_t aadlen, const uint8_t *msg, size_t len, uint8_t mac[16])
{
	uint8_t x[16], blk[16];
	memset(blk, 0, 16);
	blk[0] = (uint8_t)((aadlen ? 0x40 : 0) | (((8 - 2) / 2) << 3) | (2 - 1));
	memcpy(blk + 1, nonce, 13);
	blk[14] = (uint8_t)(len >> 8);
	blk[15] = (uint8_t)len;
	aes_encrypt(k, blk, x);
	if (aadlen) {
		uint8_t first = 1;
		size_t done = 0;
		while (done < aadlen || first) {
			memset(blk, 0, 16);
			size_t off = 0;
			if (first) {
				blk[0] = (uint8_t)(aadlen >> 8);
				blk[1] = (uint8_t)aadlen;
				off = 2;
				first = 0;
			}
			size_t take = aadlen - done;
			if (take > 16 - off) {
				take = 16 - off;
			}
			memcpy(blk + off, aad + done, take);
			done += take;
			for (int i = 0; i < 16; i++) {
				x[i] ^= blk[i];
			}
			aes_encrypt(k, x, x);
		}
	}
	for (size_t done = 0; done < len; done += 16) {
		size_t take = len - done < 16 ? len - done : 16;
		memset(blk, 0, 16);
		memcpy(blk, msg + done, take);
		for (int i = 0; i < 16; i++) {
			x[i] ^= blk[i];
		}
		aes_encrypt(k, x, x);
	}
	memcpy(mac, x, 16);
}

static void ccm_ctr(const struct aes_key *k, const uint8_t nonce[13], const uint8_t *in, size_t len,
                    uint8_t *out, uint8_t s0[16])
{
	uint8_t a[16], s[16];
	memset(a, 0, 16);
	a[0] = 2 - 1;
	memcpy(a + 1, nonce, 13);
	aes_encrypt(k, a, s0); /* counter 0 hides the tag */
	for (size_t done = 0, ctr = 1; done < len; done += 16, ctr++) {
		a[14] = (uint8_t)(ctr >> 8);
		a[15] = (uint8_t)ctr;
		aes_encrypt(k, a, s);
		size_t take = len - done < 16 ? len - done : 16;
		for (size_t i = 0; i < take; i++) {
			out[done + i] = (uint8_t)(in[done + i] ^ s[i]);
		}
	}
}

void ccm_seal(const struct aes_key *k, const uint8_t nonce[13], const uint8_t *aad, size_t aadlen,
              const uint8_t *in, size_t len, uint8_t *out, uint8_t tag[8])
{
	uint8_t mac[16], s0[16];
	ccm_mac(k, nonce, aad, aadlen, in, len, mac);
	ccm_ctr(k, nonce, in, len, out, s0);
	for (int i = 0; i < 8; i++) {
		tag[i] = (uint8_t)(mac[i] ^ s0[i]);
	}
}

int ccm_open(const struct aes_key *k, const uint8_t nonce[13], const uint8_t *aad, size_t aadlen,
             const uint8_t *in, size_t len, uint8_t *out, const uint8_t tag[8])
{
	uint8_t mac[16], s0[16], diff = 0;
	ccm_ctr(k, nonce, in, len, out, s0);
	ccm_mac(k, nonce, aad, aadlen, out, len, mac);
	for (int i = 0; i < 8; i++) {
		diff |= (uint8_t)(mac[i] ^ s0[i] ^ tag[i]);
	}
	return diff ? -1 : 0;
}

/* --- CCMP ---------------------------------------------------------------- */

static size_t ccmp_aad(const uint8_t *hdr, size_t hdrlen, uint8_t aad[32])
{
	size_t n = 0;
	aad[n++] = hdr[0] & 0x8f;
	aad[n++] = hdr[1] & (uint8_t)~0x38;
	memcpy(aad + n, hdr + 4, 18); /* A1 A2 A3 */
	n += 18;
	aad[n++] = hdr[22] & 0x0f; /* fragment number, no sequence number */
	aad[n++] = 0;
	if (hdrlen >= 26) { /* QoS: the TID */
		aad[n++] = hdr[24] & 0x0f;
		aad[n++] = 0;
	}
	return n;
}

static void ccmp_nonce(const uint8_t *hdr, size_t hdrlen, uint64_t pn, uint8_t nonce[13])
{
	nonce[0] = hdrlen >= 26 ? (uint8_t)(hdr[24] & 0x0f) : 0;
	memcpy(nonce + 1, hdr + 10, 6); /* A2 */
	for (int i = 0; i < 6; i++) {
		nonce[7 + i] = (uint8_t)(pn >> (8 * (5 - i)));
	}
}

size_t ccmp_encrypt(struct wpa *w, const uint8_t *hdr, size_t hdrlen, const uint8_t *body, size_t len,
                    uint8_t *out)
{
	uint64_t pn = ++w->tx_pn;
	uint8_t aad[32], nonce[13];
	size_t aadlen = ccmp_aad(hdr, hdrlen, aad);
	ccmp_nonce(hdr, hdrlen, pn, nonce);
	out[0] = (uint8_t)pn;
	out[1] = (uint8_t)(pn >> 8);
	out[2] = 0;
	out[3] = 0x20; /* ExtIV, key id 0 */
	out[4] = (uint8_t)(pn >> 16);
	out[5] = (uint8_t)(pn >> 24);
	out[6] = (uint8_t)(pn >> 32);
	out[7] = (uint8_t)(pn >> 40);
	ccm_seal(&w->tk, nonce, aad, aadlen, body, len, out + 8, out + 8 + len);
	return len + 16;
}

int ccmp_decrypt(struct wpa *w, const uint8_t *hdr, size_t hdrlen, const uint8_t *body, size_t len,
                 uint8_t *out)
{
	if (len < 8 + 8 || !(body[3] & 0x20)) {
		return -1;
	}
	uint64_t pn = (uint64_t)body[0] | (uint64_t)body[1] << 8 | (uint64_t)body[4] << 16
	              | (uint64_t)body[5] << 24 | (uint64_t)body[6] << 32 | (uint64_t)body[7] << 40;
	int keyid = (body[3] >> 6) & 3;
	bool group = hdr[4] & 1; /* A1 is a multicast address */
	const struct aes_key *key = group ? &w->gtk : &w->tk;
	uint64_t *last = group ? &w->rx_pn_gtk[keyid] : &w->rx_pn_uc;
	if (group ? (!w->have_gtk || keyid != w->gtk_id) : !w->have_ptk) {
		return -1;
	}
	if (pn <= *last) {
		return -1; /* replay */
	}
	uint8_t aad[32], nonce[13];
	size_t aadlen = ccmp_aad(hdr, hdrlen, aad);
	ccmp_nonce(hdr, hdrlen, pn, nonce);
	size_t plen = len - 16;
	if (ccm_open(key, nonce, aad, aadlen, body + 8, plen, out, body + 8 + plen) != 0) {
		return -1;
	}
	*last = pn;
	return (int)plen;
}

/* --- the handshakes -------------------------------------------------------- */

#define KI_VER_MASK  0x0007
#define KI_PAIRWISE  0x0008
#define KI_INSTALL   0x0040
#define KI_ACK       0x0080
#define KI_MIC       0x0100
#define KI_SECURE    0x0200
#define KI_ENCRYPTED 0x1000

#define EAPOL_HDR     4
#define OFF_DESC      4
#define OFF_KEYINFO   5
#define OFF_KEYLEN    7
#define OFF_REPLAY    9
#define OFF_NONCE     17
#define OFF_MIC       81
#define OFF_DATALEN   97
#define OFF_DATA      99

void wpa_start(struct wpa *w, const uint8_t pmk[32], const uint8_t aa[6], const uint8_t spa[6])
{
	memset(w, 0, sizeof(*w));
	memcpy(w->pmk, pmk, 32);
	memcpy(w->aa, aa, 6);
	memcpy(w->spa, spa, 6);
	static const uint8_t ie[WPA_RSN_IE_LEN] = { 0x30, 0x14, 0x01, 0x00, 0x00, 0x0f, 0xac, 0x04, 0x01, 0x00,
		                                        0x00, 0x0f, 0xac, 0x04, 0x01, 0x00, 0x00, 0x0f, 0xac, 0x02,
		                                        0x00, 0x00 };
	memcpy(w->rsn_ie, ie, sizeof(ie));
}

static void derive_ptk(struct wpa *w)
{
	uint8_t data[76];
	const uint8_t *lo_a = memcmp(w->aa, w->spa, 6) < 0 ? w->aa : w->spa;
	const uint8_t *hi_a = lo_a == w->aa ? w->spa : w->aa;
	const uint8_t *lo_n = memcmp(w->anonce, w->snonce, 32) < 0 ? w->anonce : w->snonce;
	const uint8_t *hi_n = lo_n == w->anonce ? w->snonce : w->anonce;
	memcpy(data, lo_a, 6);
	memcpy(data + 6, hi_a, 6);
	memcpy(data + 12, lo_n, 32);
	memcpy(data + 44, hi_n, 32);
	prf(w->pmk, 32, "Pairwise key expansion", data, 76, w->ptk, 48);
}

/* The MIC of a frame whose MIC field is zeroed. */
static void eapol_mic(const struct wpa *w, const uint8_t *frame, size_t len, uint8_t mic[16])
{
	uint8_t copy[256], h[20];
	memcpy(copy, frame, len);
	memset(copy + OFF_MIC, 0, 16);
	wpa_hmac_sha1(w->ptk, 16, copy, len, h);
	memcpy(mic, h, 16);
}

static size_t build_reply(struct wpa *w, uint8_t *r, uint16_t keyinfo, const uint8_t *replay,
                          const uint8_t *nonce, const uint8_t *data, size_t dlen)
{
	size_t len = OFF_DATA + dlen;
	memset(r, 0, len);
	r[0] = 2; /* 802.1X-2004 */
	r[1] = 3; /* EAPOL-Key */
	put_be16(r + 2, (uint16_t)(len - EAPOL_HDR));
	r[OFF_DESC] = 2; /* RSN key descriptor */
	put_be16(r + OFF_KEYINFO, keyinfo);
	memcpy(r + OFF_REPLAY, replay, 8);
	if (nonce) {
		memcpy(r + OFF_NONCE, nonce, 32);
	}
	put_be16(r + OFF_DATALEN, (uint16_t)dlen);
	if (dlen) {
		memcpy(r + OFF_DATA, data, dlen);
	}
	eapol_mic(w, r, len, r + OFF_MIC);
	return len;
}

/* Finds the GTK KDE in decrypted key data. */
static bool find_gtk(struct wpa *w, const uint8_t *d, size_t n)
{
	for (size_t p = 0; p + 2 <= n;) {
		uint8_t type = d[p], l = d[p + 1];
		if (type == 0 && l == 0) {
			break; /* padding */
		}
		if (p + 2 + l > n) {
			break;
		}
		if (type == 0xdd && l >= 6 + 16 && d[p + 2] == 0x00 && d[p + 3] == 0x0f && d[p + 4] == 0xac
		    && d[p + 5] == 1) {
			memcpy(w->gtk_raw, d + p + 8, 16);
			aes_set_key(&w->gtk, w->gtk_raw);
			w->gtk_id = d[p + 6] & 3;
			w->have_gtk = true;
			w->rx_pn_gtk[w->gtk_id] = 0;
			return true;
		}
		p += 2 + l;
	}
	return false;
}

unsigned wpa_eapol(struct wpa *w, const uint8_t *f, size_t len, uint8_t *reply, size_t *reply_len)
{
	*reply_len = 0;
	if (len < OFF_DATA || f[1] != 3 || f[OFF_DESC] != 2) {
		return WPA_EV_BAD;
	}
	uint16_t ki = get_be16(f + OFF_KEYINFO);
	size_t body = get_be16(f + 2);
	if (body + EAPOL_HDR > len || (ki & KI_VER_MASK) != 2 || !(ki & KI_ACK)) {
		return WPA_EV_BAD;
	}
	len = body + EAPOL_HDR;
	size_t dlen = get_be16(f + OFF_DATALEN);
	if (OFF_DATA + dlen > len || len > 255) {
		return WPA_EV_BAD;
	}
	uint64_t rc = (uint64_t)get_be32(f + OFF_REPLAY) << 32 | get_be32(f + OFF_REPLAY + 4);

	if ((ki & KI_PAIRWISE) && !(ki & KI_MIC)) { /* message 1 */
		memcpy(w->anonce, f + OFF_NONCE, 32);
		random_bytes(w->snonce, 32);
		derive_ptk(w);
		w->have_ptk = false;
		w->replay = rc;
		w->have_replay = true;
		*reply_len = build_reply(w, reply, 0x010a, f + OFF_REPLAY, w->snonce, w->rsn_ie, WPA_RSN_IE_LEN);
		return 0;
	}
	if (!(ki & KI_MIC)) {
		return WPA_EV_BAD;
	}
	/* message 3 and the group key message both carry a MIC */
	uint8_t mic[16];
	eapol_mic(w, f, len, mic);
	uint8_t diff = 0;
	for (int i = 0; i < 16; i++) {
		diff |= (uint8_t)(mic[i] ^ f[OFF_MIC + i]);
	}
	if (diff || (w->have_replay && rc <= w->replay && !((ki & KI_PAIRWISE) && rc == w->replay))) {
		return WPA_EV_BAD;
	}
	uint8_t plain[200];
	size_t plen = 0;
	if (dlen) {
		if (!(ki & KI_ENCRYPTED)) {
			memcpy(plain, f + OFF_DATA, dlen < sizeof(plain) ? dlen : sizeof(plain));
			plen = dlen < sizeof(plain) ? dlen : sizeof(plain);
		} else {
			if (dlen > sizeof(plain) + 8 || aes_unwrap(w->ptk + 16, f + OFF_DATA, dlen, plain) != 0) {
				return WPA_EV_BAD;
			}
			plen = dlen - 8;
		}
	}
	unsigned ev = 0;
	if (ki & KI_PAIRWISE) { /* message 3 */
		if (!(ki & KI_INSTALL) || memcmp(f + OFF_NONCE, w->anonce, 32) != 0) {
			return WPA_EV_BAD;
		}
		aes_set_key(&w->tk, w->ptk + 32);
		w->have_ptk = true;
		w->rx_pn_uc = 0;
		w->tx_pn = 0;
		w->replay = rc;
		w->have_replay = true;
		ev |= WPA_EV_PTK;
		if (find_gtk(w, plain, plen)) {
			ev |= WPA_EV_GTK;
		}
		*reply_len = build_reply(w, reply, 0x030a, f + OFF_REPLAY, 0, 0, 0);
	} else { /* group key handshake message 1 */
		if (!find_gtk(w, plain, plen)) {
			return WPA_EV_BAD;
		}
		w->replay = rc;
		ev |= WPA_EV_GTK;
		*reply_len = build_reply(w, reply, 0x0302, f + OFF_REPLAY, 0, 0, 0);
	}
	return ev;
}

/* --- self-test -------------------------------------------------------------- */

static bool hex_eq(const uint8_t *got, const char *hex, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		uint8_t v[2];
		for (int j = 0; j < 2; j++) {
			char c = hex[2 * i + j];
			v[j] = (uint8_t)(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
		}
		if (got[i] != (uint8_t)(v[0] << 4 | v[1])) {
			return false;
		}
	}
	return true;
}

bool wpa_selftest(void)
{
	uint8_t out[64], key[16], tag[8];
	bool ok = true;

	wpa_sha1((const uint8_t *)"abc", 3, out);
	ok &= hex_eq(out, "a9993e364706816aba3e25717850c26c9cd0d89d", 20);

	uint8_t k20[20];
	memset(k20, 0x0b, 20);
	wpa_hmac_sha1(k20, 20, (const uint8_t *)"Hi There", 8, out);
	ok &= hex_eq(out, "b617318655057264e28bc0b6fb378c8ef146be00", 20);

	wpa_pmk("password", (const uint8_t *)"IEEE", 4, out);
	ok &= hex_eq(out, "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e", 32);

	for (int i = 0; i < 16; i++) {
		key[i] = (uint8_t)i;
	}
	struct aes_key ak;
	uint8_t pt[16], ct[16];
	for (int i = 0; i < 16; i++) {
		pt[i] = (uint8_t)(i * 0x11);
	}
	aes_set_key(&ak, key);
	aes_encrypt(&ak, pt, ct);
	ok &= hex_eq(ct, "69c4e0d86a7b0430d8cdb78070b4c55a", 16);
	aes_decrypt(&ak, ct, out);
	ok &= memcmp(out, pt, 16) == 0;

	static const uint8_t wrapped[24] = { 0x1f, 0xa6, 0x8b, 0x0a, 0x81, 0x12, 0xb4, 0x47, 0xae, 0xf3, 0x4b, 0xd8,
		                                 0xfb, 0x5a, 0x7b, 0x82, 0x9d, 0x3e, 0x86, 0x23, 0x71, 0xd2, 0xcf, 0xe5 };
	ok &= aes_unwrap(key, wrapped, 24, out) == 0 && hex_eq(out, "00112233445566778899aabbccddeeff", 16);

	/* RFC 3610 packet vector #1 */
	uint8_t ckey[16], nonce[13], aad[8], msg[23];
	for (int i = 0; i < 16; i++) {
		ckey[i] = (uint8_t)(0xc0 + i);
	}
	static const uint8_t n1[13] = { 0, 0, 0, 3, 2, 1, 0, 0xa0, 0xa1, 0xa2, 0xa3, 0xa4, 0xa5 };
	memcpy(nonce, n1, 13);
	for (int i = 0; i < 8; i++) {
		aad[i] = (uint8_t)i;
	}
	for (int i = 0; i < 23; i++) {
		msg[i] = (uint8_t)(8 + i);
	}
	aes_set_key(&ak, ckey);
	ccm_seal(&ak, nonce, aad, 8, msg, 23, out, tag);
	ok &= hex_eq(out, "588c979a61c663d2f066d0c2c0f989806d5f6b61dac384", 23);
	ok &= hex_eq(tag, "17e8d12cfdf926e0", 8);
	uint8_t back[23];
	ok &= ccm_open(&ak, nonce, aad, 8, out, 23, back, tag) == 0 && memcmp(back, msg, 23) == 0;
	tag[0] ^= 1;
	ok &= ccm_open(&ak, nonce, aad, 8, out, 23, back, tag) != 0;
	return ok;
}
