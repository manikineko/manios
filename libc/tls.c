/* Minimal freestanding TLS 1.3 client (RFC 8446).
 *
 * Cipher suites: TLS_CHACHA20_POLY1305_SHA256 (0x1303)
 *                TLS_AES_128_GCM_SHA256       (0x1301, RFC 8446 mandatory)
 * Key exchange:  X25519 (RFC 7748, libc/ed25519.c)
 * Hash / HKDF:   SHA-256 / HMAC-SHA-256 (libc/sha256.c)
 * AEAD:          ChaCha20-Poly1305 (RFC 8439) & AES-128-GCM (NIST SP 800-38D)
 *
 * Designed for ManiOS's 32-bit freestanding environment (integer-only,
 * zero external libraries). */
#include <ed25519.h>
#include <manios.h>
#include <sha256.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tls.h>

#define TLS_REC_CCS        20
#define TLS_REC_ALERT      21
#define TLS_REC_HANDSHAKE  22
#define TLS_REC_APPDATA    23

#define TLS_HS_CLIENT_HELLO  1
#define TLS_HS_SERVER_HELLO  2
#define TLS_HS_NEW_TICKET    4
#define TLS_HS_ENC_EXT       8
#define TLS_HS_CERT         11
#define TLS_HS_CERT_VERIFY  15
#define TLS_HS_FINISHED     20

#define TLS_MAX_PLAIN  16384
#define TLS_MAX_REC    (16384 + 256 + 16)

/* --- Little/Big endian helpers --- */

static uint32_t load32_le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void store32_le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static uint16_t load16_be(const uint8_t *p)
{
	return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static void store16_be(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
}

static uint32_t load24_be(const uint8_t *p)
{
	return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
}

/* --- RFC 8439 ChaCha20 (96-bit nonce, 32-bit block counter) --- */

static uint32_t rotl32(uint32_t v, int n)
{
	return (v << n) | (v >> (32 - n));
}

#define QR(a, b, c, d) do { \
	a += b; d ^= a; d = rotl32(d, 16); \
	c += d; b ^= c; b = rotl32(b, 12); \
	a += b; d ^= a; d = rotl32(d, 8);  \
	c += d; b ^= c; b = rotl32(b, 7);  \
} while (0)

static void chacha20_block(const uint8_t key[32], uint32_t ctr, const uint8_t nonce[12], uint8_t out[64])
{
	uint32_t s[16], x[16];
	s[0] = 0x61707865u;
	s[1] = 0x3320646eu;
	s[2] = 0x79622d32u;
	s[3] = 0x6b206574u;
	for (int i = 0; i < 8; i++) s[4 + i] = load32_le(key + i * 4);
	s[12] = ctr;
	for (int i = 0; i < 3; i++) s[13 + i] = load32_le(nonce + i * 4);
	memcpy(x, s, sizeof(x));
	for (int i = 0; i < 10; i++) {
		QR(x[0], x[4], x[8],  x[12]);
		QR(x[1], x[5], x[9],  x[13]);
		QR(x[2], x[6], x[10], x[14]);
		QR(x[3], x[7], x[11], x[15]);
		QR(x[0], x[5], x[10], x[15]);
		QR(x[1], x[6], x[11], x[12]);
		QR(x[2], x[7], x[8],  x[13]);
		QR(x[3], x[4], x[9],  x[14]);
	}
	for (int i = 0; i < 16; i++) store32_le(out + i * 4, x[i] + s[i]);
}

static void chacha20_xor(const uint8_t key[32], uint32_t ctr, const uint8_t nonce[12],
                         const uint8_t *in, uint8_t *out, size_t len)
{
	uint8_t blk[64];
	size_t off = 0;
	while (off < len) {
		chacha20_block(key, ctr++, nonce, blk);
		size_t n = len - off < 64 ? len - off : 64;
		for (size_t i = 0; i < n; i++) out[off + i] = in[off + i] ^ blk[i];
		off += n;
	}
}

/* --- RFC 8439 Poly1305 (26-bit limbs, pure 64-bit integer) --- */

struct poly1305_ctx {
	uint32_t r[5], h[5], pad[4];
	uint8_t buf[16];
	size_t used;
};

static void poly_init(struct poly1305_ctx *p, const uint8_t key[32])
{
	uint32_t t0 = load32_le(key + 0)  & 0x0fffffffu;
	uint32_t t1 = load32_le(key + 4)  & 0x0ffffffcu;
	uint32_t t2 = load32_le(key + 8)  & 0x0ffffffcu;
	uint32_t t3 = load32_le(key + 12) & 0x0ffffffcu;
	p->r[0] = t0 & 0x3ffffffu;
	p->r[1] = ((t0 >> 26) | (t1 << 6)) & 0x3ffffffu;
	p->r[2] = ((t1 >> 20) | (t2 << 12)) & 0x3ffffffu;
	p->r[3] = ((t2 >> 14) | (t3 << 18)) & 0x3ffffffu;
	p->r[4] = (t3 >> 8) & 0x3ffffffu;
	for (int i = 0; i < 5; i++) p->h[i] = 0;
	for (int i = 0; i < 4; i++) p->pad[i] = load32_le(key + 16 + i * 4);
	p->used = 0;
}

static void poly_block(struct poly1305_ctx *p, const uint8_t m[16], uint32_t hibit)
{
	uint32_t t0 = load32_le(m + 0);
	uint32_t t1 = load32_le(m + 4);
	uint32_t t2 = load32_le(m + 8);
	uint32_t t3 = load32_le(m + 12);
	uint32_t h0 = p->h[0] + (t0 & 0x3ffffffu);
	uint32_t h1 = p->h[1] + (((t0 >> 26) | (t1 << 6)) & 0x3ffffffu);
	uint32_t h2 = p->h[2] + (((t1 >> 20) | (t2 << 12)) & 0x3ffffffu);
	uint32_t h3 = p->h[3] + (((t2 >> 14) | (t3 << 18)) & 0x3ffffffu);
	uint32_t h4 = p->h[4] + ((t3 >> 8) | hibit);

	uint32_t r0 = p->r[0], r1 = p->r[1], r2 = p->r[2], r3 = p->r[3], r4 = p->r[4];
	uint32_t s1 = r1 * 5, s2 = r2 * 5, s3 = r3 * 5, s4 = r4 * 5;

	uint64_t d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3 + (uint64_t)h3 * s2 + (uint64_t)h4 * s1;
	uint64_t d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4 + (uint64_t)h3 * s3 + (uint64_t)h4 * s2;
	uint64_t d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0 + (uint64_t)h3 * s4 + (uint64_t)h4 * s3;
	uint64_t d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1 + (uint64_t)h3 * r0 + (uint64_t)h4 * s4;
	uint64_t d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2 + (uint64_t)h3 * r1 + (uint64_t)h4 * r0;

	uint32_t c;
	c = (uint32_t)(d0 >> 26); h0 = (uint32_t)d0 & 0x3ffffffu; d1 += c;
	c = (uint32_t)(d1 >> 26); h1 = (uint32_t)d1 & 0x3ffffffu; d2 += c;
	c = (uint32_t)(d2 >> 26); h2 = (uint32_t)d2 & 0x3ffffffu; d3 += c;
	c = (uint32_t)(d3 >> 26); h3 = (uint32_t)d3 & 0x3ffffffu; d4 += c;
	c = (uint32_t)(d4 >> 26); h4 = (uint32_t)d4 & 0x3ffffffu; h0 += c * 5;
	c = h0 >> 26; h0 &= 0x3ffffffu; h1 += c;

	p->h[0] = h0; p->h[1] = h1; p->h[2] = h2; p->h[3] = h3; p->h[4] = h4;
}

static void poly_update(struct poly1305_ctx *p, const uint8_t *data, size_t len)
{
	while (len) {
		size_t take = 16 - p->used;
		if (take > len) take = len;
		memcpy(p->buf + p->used, data, take);
		p->used += take;
		data += take;
		len -= take;
		if (p->used == 16) {
			poly_block(p, p->buf, 1u << 24);
			p->used = 0;
		}
	}
}

static void poly_pad16(struct poly1305_ctx *p, size_t len)
{
	static const uint8_t zeros[16] = { 0 };
	size_t rem = len & 15u;
	if (rem) poly_update(p, zeros, 16 - rem);
}

static void poly_final(struct poly1305_ctx *p, uint8_t tag[16])
{
	if (p->used) {
		p->buf[p->used] = 1;
		for (size_t i = p->used + 1; i < 16; i++) p->buf[i] = 0;
		poly_block(p, p->buf, 0);
	}
	uint32_t h0 = p->h[0], h1 = p->h[1], h2 = p->h[2], h3 = p->h[3], h4 = p->h[4];
	uint32_t c = h1 >> 26; h1 &= 0x3ffffffu; h2 += c;
	c = h2 >> 26; h2 &= 0x3ffffffu; h3 += c;
	c = h3 >> 26; h3 &= 0x3ffffffu; h4 += c;
	c = h4 >> 26; h4 &= 0x3ffffffu; h0 += c * 5;
	c = h0 >> 26; h0 &= 0x3ffffffu; h1 += c;

	uint32_t g0 = h0 + 5; c = g0 >> 26; g0 &= 0x3ffffffu;
	uint32_t g1 = h1 + c; c = g1 >> 26; g1 &= 0x3ffffffu;
	uint32_t g2 = h2 + c; c = g2 >> 26; g2 &= 0x3ffffffu;
	uint32_t g3 = h3 + c; c = g3 >> 26; g3 &= 0x3ffffffu;
	uint32_t g4 = h4 + c - (1u << 26);

	uint32_t mask = (g4 >> 31) - 1u;
	h0 = (h0 & ~mask) | (g0 & mask);
	h1 = (h1 & ~mask) | (g1 & mask);
	h2 = (h2 & ~mask) | (g2 & mask);
	h3 = (h3 & ~mask) | (g3 & mask);
	h4 = (h4 & ~mask) | (g4 & mask);

	uint64_t f;
	f = (uint64_t)(h0 | (h1 << 26)) + p->pad[0];
	store32_le(tag + 0, (uint32_t)f);
	f = (uint64_t)((h1 >> 6) | (h2 << 20)) + p->pad[1] + (f >> 32);
	store32_le(tag + 4, (uint32_t)f);
	f = (uint64_t)((h2 >> 12) | (h3 << 14)) + p->pad[2] + (f >> 32);
	store32_le(tag + 8, (uint32_t)f);
	f = (uint64_t)((h3 >> 18) | (h4 << 8)) + p->pad[3] + (f >> 32);
	store32_le(tag + 12, (uint32_t)f);
}

static void aead_tag(const uint8_t key[32], const uint8_t nonce[12],
                     const uint8_t *aad, size_t aad_len,
                     const uint8_t *ct, size_t ct_len, uint8_t tag[16])
{
	uint8_t otk[64];
	chacha20_block(key, 0, nonce, otk);
	struct poly1305_ctx p;
	poly_init(&p, otk);
	poly_update(&p, aad, aad_len);
	poly_pad16(&p, aad_len);
	poly_update(&p, ct, ct_len);
	poly_pad16(&p, ct_len);
	uint8_t lens[16];
	store32_le(lens + 0, (uint32_t)aad_len);
	store32_le(lens + 4, 0);
	store32_le(lens + 8, (uint32_t)ct_len);
	store32_le(lens + 12, 0);
	poly_update(&p, lens, 16);
	poly_final(&p, tag);
}

/* --- FIPS 197 AES-128 & NIST SP 800-38D AES-128-GCM --- */

static const uint8_t AES_SBOX[256] = {
	0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
	0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
	0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
	0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
	0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
	0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
	0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
	0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
	0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
	0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
	0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
	0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
	0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
	0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
	0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
	0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

static uint8_t aes_xtime(uint8_t x)
{
	return (uint8_t)((x << 1) ^ ((x & 0x80u) ? 0x1Bu : 0u));
}

static void aes128_expand(const uint8_t key[16], uint8_t rk[176])
{
	static const uint8_t RCON[10] = { 0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1B,0x36 };
	memcpy(rk, key, 16);
	for (int i = 4; i < 44; i++) {
		uint8_t t[4];
		memcpy(t, rk + (i - 1) * 4, 4);
		if ((i & 3) == 0) {
			uint8_t tmp = t[0];
			t[0] = AES_SBOX[t[1]] ^ RCON[(i >> 2) - 1];
			t[1] = AES_SBOX[t[2]];
			t[2] = AES_SBOX[t[3]];
			t[3] = AES_SBOX[tmp];
		}
		for (int j = 0; j < 4; j++) rk[i * 4 + j] = rk[(i - 4) * 4 + j] ^ t[j];
	}
}

static void aes128_enc_block(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16])
{
	uint8_t s[16];
	for (int i = 0; i < 16; i++) s[i] = in[i] ^ rk[i];
	for (int r = 1; r <= 10; r++) {
		uint8_t t[16];
		for (int i = 0; i < 16; i++) t[i] = AES_SBOX[s[i]];
		/* ShiftRows (column-major state) */
		s[0]  = t[0];  s[4]  = t[4];  s[8]  = t[8];  s[12] = t[12];
		s[1]  = t[5];  s[5]  = t[9];  s[9]  = t[13]; s[13] = t[1];
		s[2]  = t[10]; s[6]  = t[14]; s[10] = t[2];  s[14] = t[6];
		s[3]  = t[15]; s[7]  = t[3];  s[11] = t[7];  s[15] = t[11];
		if (r < 10) {
			for (int c = 0; c < 16; c += 4) {
				uint8_t a0 = s[c], a1 = s[c + 1], a2 = s[c + 2], a3 = s[c + 3];
				uint8_t xr = a0 ^ a1 ^ a2 ^ a3;
				s[c + 0] ^= xr ^ aes_xtime(a0 ^ a1);
				s[c + 1] ^= xr ^ aes_xtime(a1 ^ a2);
				s[c + 2] ^= xr ^ aes_xtime(a2 ^ a3);
				s[c + 3] ^= xr ^ aes_xtime(a3 ^ a0);
			}
		}
		for (int i = 0; i < 16; i++) s[i] ^= rk[r * 16 + i];
	}
	memcpy(out, s, 16);
}

static void gf128_mul(const uint8_t x[16], const uint8_t y[16], uint8_t z[16])
{
	uint8_t v[16], res[16];
	memcpy(v, y, 16);
	memset(res, 0, 16);
	for (int i = 0; i < 128; i++) {
		if ((x[i >> 3] >> (7 - (i & 7))) & 1u) {
			for (int j = 0; j < 16; j++) res[j] ^= v[j];
		}
		uint8_t lsb = v[15] & 1u;
		for (int j = 15; j > 0; j--) v[j] = (uint8_t)((v[j] >> 1) | (v[j - 1] << 7));
		v[0] >>= 1;
		if (lsb) v[0] ^= 0xE1u;
	}
	memcpy(z, res, 16);
}

static void ghash_feed(uint8_t s[16], const uint8_t h[16], const uint8_t *data, size_t len)
{
	size_t off = 0;
	while (off + 16 <= len) {
		for (int i = 0; i < 16; i++) s[i] ^= data[off + i];
		gf128_mul(s, h, s);
		off += 16;
	}
	if (off < len) {
		for (size_t i = 0; off + i < len; i++) s[i] ^= data[off + i];
		gf128_mul(s, h, s);
	}
}

static void aes128_gcm_ctr(const uint8_t rk[176], const uint8_t nonce[12], uint32_t ctr,
                           const uint8_t *in, uint8_t *out, size_t len)
{
	uint8_t cb[16], ks[16];
	memcpy(cb, nonce, 12);
	size_t off = 0;
	while (off < len) {
		cb[12] = (uint8_t)(ctr >> 24);
		cb[13] = (uint8_t)(ctr >> 16);
		cb[14] = (uint8_t)(ctr >> 8);
		cb[15] = (uint8_t)ctr;
		ctr++;
		aes128_enc_block(rk, cb, ks);
		size_t n = (len - off < 16) ? (len - off) : 16;
		for (size_t i = 0; i < n; i++) out[off + i] = in[off + i] ^ ks[i];
		off += n;
	}
}

static void aes128_gcm_tag(const uint8_t rk[176], const uint8_t nonce[12],
                           const uint8_t *aad, size_t aad_len,
                           const uint8_t *ct, size_t ct_len, uint8_t tag[16])
{
	uint8_t zero[16] = { 0 }, h[16], s[16] = { 0 }, j0[16], ej0[16], lens[16];
	aes128_enc_block(rk, zero, h);
	ghash_feed(s, h, aad, aad_len);
	ghash_feed(s, h, ct, ct_len);
	uint64_t abits = (uint64_t)aad_len * 8u;
	uint64_t cbits = (uint64_t)ct_len * 8u;
	for (int i = 0; i < 8; i++) {
		lens[i]     = (uint8_t)(abits >> ((7 - i) * 8));
		lens[8 + i] = (uint8_t)(cbits >> ((7 - i) * 8));
	}
	ghash_feed(s, h, lens, 16);
	memcpy(j0, nonce, 12);
	j0[12] = 0; j0[13] = 0; j0[14] = 0; j0[15] = 1;
	aes128_enc_block(rk, j0, ej0);
	for (int i = 0; i < 16; i++) tag[i] = s[i] ^ ej0[i];
}

/* --- HKDF-SHA-256 & TLS 1.3 Key Schedule (RFC 8446 §7.1) --- */

static void hkdf_extract(const uint8_t *salt, size_t salt_len,
                         const uint8_t *ikm, size_t ikm_len, uint8_t prk[32])
{
	struct hmac_sha256 h;
	hmac_sha256_init(&h, salt, salt_len);
	hmac_sha256_update(&h, ikm, ikm_len);
	hmac_sha256_final(&h, prk);
}

static void hkdf_expand_label(const uint8_t secret[32], const char *label,
                              const uint8_t *ctx, size_t ctx_len,
                              uint8_t *out, size_t out_len)
{
	/* Only out_len <= 32 is needed for TLS 1.3 SHA-256 keys/IVs/secrets. */
	uint8_t info[128];
	size_t llen = strlen(label);
	size_t pos = 0;
	info[pos++] = (uint8_t)(out_len >> 8);
	info[pos++] = (uint8_t)out_len;
	info[pos++] = (uint8_t)(6 + llen);
	memcpy(info + pos, "tls13 ", 6); pos += 6;
	memcpy(info + pos, label, llen); pos += llen;
	info[pos++] = (uint8_t)ctx_len;
	if (ctx_len) {
		memcpy(info + pos, ctx, ctx_len);
		pos += ctx_len;
	}
	info[pos++] = 1; /* HKDF block counter 0x01 */

	uint8_t tmp[32];
	struct hmac_sha256 h;
	hmac_sha256_init(&h, secret, 32);
	hmac_sha256_update(&h, info, pos);
	hmac_sha256_final(&h, tmp);
	memcpy(out, tmp, out_len);
}

static void derive_secret(const uint8_t secret[32], const char *label,
                          const uint8_t transcript_hash[32], uint8_t out[32])
{
	hkdf_expand_label(secret, label, transcript_hash, 32, out, 32);
}

/* --- Connection state & record layer --- */

struct tls_conn {
	int fd;
	uint16_t cipher;
	bool rx_enc, tx_enc;
	uint8_t rx_key[32], rx_iv[12], rx_rk[176];
	uint8_t tx_key[32], tx_iv[12], tx_rk[176];
	uint64_t rx_seq, tx_seq;
	struct sha256 transcript;
	uint8_t app_buf[TLS_MAX_PLAIN];
	size_t app_pos, app_len;
	bool eof;
	bool has_babrai_root;
	bool has_leaf;
	uint8_t leaf_sha256[32];
	uint8_t rec_buf[TLS_MAX_REC];
};

/* Pinned SHA-256 of "ZygHosting Babrai Root CA" (for .babrai / .maneki only). */
static const uint8_t BABRAI_ROOT_SHA256[32] = {
	0xB7, 0x40, 0xF7, 0x8F, 0x2C, 0xBD, 0x3A, 0x7A,
	0x64, 0xBA, 0x48, 0x72, 0x77, 0x36, 0x4E, 0x56,
	0x9B, 0x0E, 0x61, 0x2A, 0x14, 0xB2, 0x96, 0xDA,
	0x33, 0xF8, 0xD8, 0x6B, 0x86, 0x57, 0xE8, 0x16
};

static void tls_inspect_cert_msg(struct tls_conn *t, const uint8_t *msg, size_t mlen)
{
	if (mlen < 4) return;
	size_t ctx_len = msg[0];
	size_t cp = 1 + ctx_len;
	if (cp + 3 > mlen) return;
	uint32_t list_len = load24_be(msg + cp);
	cp += 3;
	size_t list_end = cp + list_len;
	if (list_end > mlen) list_end = mlen;
	int idx = 0;
	while (cp + 3 <= list_end) {
		uint32_t clen = load24_be(msg + cp);
		cp += 3;
		if (cp + clen > list_end) break;
		uint8_t fp[32];
		sha256(msg + cp, clen, fp);
		if (idx == 0) {
			memcpy(t->leaf_sha256, fp, 32);
			t->has_leaf = true;
		}
		if (memcmp(fp, BABRAI_ROOT_SHA256, 32) == 0) {
			t->has_babrai_root = true;
		}
		cp += clen;
		if (cp + 2 > list_end) break;
		uint16_t exlen = load16_be(msg + cp);
		cp += 2 + exlen;
		idx++;
	}
}

static void make_nonce(const uint8_t iv[12], uint64_t seq, uint8_t out[12])
{
	memcpy(out, iv, 12);
	for (int i = 0; i < 8; i++) {
		out[11 - i] ^= (uint8_t)(seq >> (i * 8));
	}
}

static int read_exact(int fd, uint8_t *buf, size_t n)
{
	while (n) {
		struct zkt_pollfd pfd = { fd, 0 };
		if (poll(&pfd, 1, 6000) <= 0) {
			return -1;
		}
		long r = read(fd, buf, n);
		if (r <= 0) {
			return -1;
		}
		buf += r;
		n -= (size_t)r;
	}
	return 0;
}

static int write_exact(int fd, const uint8_t *buf, size_t n)
{
	while (n) {
		long w = write(fd, buf, n);
		if (w <= 0) {
			return -1;
		}
		buf += w;
		n -= (size_t)w;
	}
	return 0;
}

static int send_record(struct tls_conn *t, uint8_t type, const uint8_t *data, size_t len)
{
	uint8_t hdr[5];
	if (!t->tx_enc) {
		hdr[0] = type;
		hdr[1] = 0x03;
		hdr[2] = 0x03;
		store16_be(hdr + 3, (uint16_t)len);
		if (write_exact(t->fd, hdr, 5) < 0 || write_exact(t->fd, data, len) < 0) {
			return -1;
		}
		return 0;
	}
	if (len > TLS_MAX_PLAIN) {
		return -1;
	}
	size_t inner_len = len + 1;
	size_t ct_len = inner_len + 16;
	hdr[0] = TLS_REC_APPDATA;
	hdr[1] = 0x03;
	hdr[2] = 0x03;
	store16_be(hdr + 3, (uint16_t)ct_len);

	uint8_t *plain = t->rec_buf;
	memcpy(plain, data, len);
	plain[len] = type;

	uint8_t nonce[12];
	make_nonce(t->tx_iv, t->tx_seq++, nonce);
	if (t->cipher == 0x1301) {
		aes128_gcm_ctr(t->tx_rk, nonce, 2, plain, plain, inner_len);
		aes128_gcm_tag(t->tx_rk, nonce, hdr, 5, plain, inner_len, plain + inner_len);
	} else {
		chacha20_xor(t->tx_key, 1, nonce, plain, plain, inner_len);
		aead_tag(t->tx_key, nonce, hdr, 5, plain, inner_len, plain + inner_len);
	}

	if (write_exact(t->fd, hdr, 5) < 0 || write_exact(t->fd, plain, ct_len) < 0) {
		return -1;
	}
	return 0;
}

/* Reads one TLS record, decrypting if rx_enc is set. Returns inner type, or -1. */
static int recv_record(struct tls_conn *t, uint8_t *out, size_t *out_len)
{
	uint8_t hdr[5];
	for (;;) {
		if (read_exact(t->fd, hdr, 5) < 0) {
			return -1;
		}
		uint8_t rtype = hdr[0];
		size_t rlen = load16_be(hdr + 3);
		if (rlen > TLS_MAX_REC) {
			return -1;
		}
		if (read_exact(t->fd, out, rlen) < 0) {
			return -1;
		}
		if (rtype == TLS_REC_CCS) {
			continue; /* TLS 1.3 middlebox compatibility CCS: ignore */
		}
		if (!t->rx_enc || rtype != TLS_REC_APPDATA) {
			*out_len = rlen;
			return rtype;
		}
		if (rlen < 17) {
			return -1;
		}
		size_t ct_len = rlen - 16;
		uint8_t nonce[12], expect[16];
		make_nonce(t->rx_iv, t->rx_seq++, nonce);
		if (t->cipher == 0x1301) {
			aes128_gcm_tag(t->rx_rk, nonce, hdr, 5, out, ct_len, expect);
			if (!equal_secret(expect, out + ct_len, 16)) {
				return -1;
			}
			aes128_gcm_ctr(t->rx_rk, nonce, 2, out, out, ct_len);
		} else {
			aead_tag(t->rx_key, nonce, hdr, 5, out, ct_len, expect);
			if (!equal_secret(expect, out + ct_len, 16)) {
				return -1;
			}
			chacha20_xor(t->rx_key, 1, nonce, out, out, ct_len);
		}
		/* Strip trailing zero padding to find inner content type. */
		while (ct_len > 0 && out[ct_len - 1] == 0) {
			ct_len--;
		}
		if (ct_len == 0) {
			return -1;
		}
		uint8_t inner_type = out[ct_len - 1];
		*out_len = ct_len - 1;
		return inner_type;
	}
}

static void get_random(uint8_t *buf, size_t n)
{
	int fd = open("/dev/random", OREAD);
	size_t got = 0;
	if (fd >= 0) {
		while (got < n) {
			long r = read(fd, buf + got, n - got);
			if (r <= 0) break;
			got += (size_t)r;
		}
		close(fd);
	}
	uint32_t s = uptime_ms() ^ 0x9e3779b9u;
	while (got < n) {
		s = s * 1664525u + 1013904223u;
		buf[got++] = (uint8_t)(s >> 16);
	}
}

static void transcript_snapshot(const struct sha256 *c, uint8_t out[32])
{
	struct sha256 copy = *c;
	sha256_final(&copy, out);
}

static void set_traffic_keys(uint16_t cipher, const uint8_t secret[32],
                             uint8_t key[32], uint8_t iv[12], uint8_t rk[176])
{
	size_t klen = (cipher == 0x1301) ? 16 : 32;
	hkdf_expand_label(secret, "key", NULL, 0, key, klen);
	hkdf_expand_label(secret, "iv",  NULL, 0, iv,  12);
	if (cipher == 0x1301) {
		aes128_expand(key, rk);
	}
}

/* --- TLS 1.3 Client Handshake --- */

struct tls_conn *tls_connect_alpn(int fd, const char *sni_host, const char *alpn,
                                  char *err, size_t err_sz)
{
	struct tls_conn *t = calloc(1, sizeof(*t));
	if (!t) {
		snprintf(err, err_sz, "tls: out of memory");
		return NULL;
	}
	t->fd = fd;
	sha256_init(&t->transcript);

	uint8_t priv[32], pub[32], crand[32], sid[32];
	get_random(priv, 32);
	get_random(crand, 32);
	get_random(sid, 32);
	x25519_base(pub, priv);

	/* Build ClientHello */
	uint8_t ch[512];
	size_t p = 0;
	ch[p++] = TLS_HS_CLIENT_HELLO;
	size_t len_pos = p; p += 3;
	ch[p++] = 0x03; ch[p++] = 0x03; /* legacy_version TLS 1.2 */
	memcpy(ch + p, crand, 32); p += 32;
	ch[p++] = 32;
	memcpy(ch + p, sid, 32); p += 32;
	/* Cipher suites: TLS_CHACHA20_POLY1305_SHA256 (0x1303), TLS_AES_128_GCM_SHA256 (0x1301) */
	ch[p++] = 0x00; ch[p++] = 0x04;
	ch[p++] = 0x13; ch[p++] = 0x03;
	ch[p++] = 0x13; ch[p++] = 0x01;
	/* Compression methods: null */
	ch[p++] = 0x01; ch[p++] = 0x00;

	size_t ext_len_pos = p; p += 2;

	/* Extension: server_name (SNI, 0x0000) */
	size_t hlen = sni_host ? strlen(sni_host) : 0;
	if (hlen > 0 && hlen < 200) {
		store16_be(ch + p, 0x0000); p += 2;
		store16_be(ch + p, (uint16_t)(hlen + 5)); p += 2;
		store16_be(ch + p, (uint16_t)(hlen + 3)); p += 2;
		ch[p++] = 0x00; /* host_name */
		store16_be(ch + p, (uint16_t)hlen); p += 2;
		memcpy(ch + p, sni_host, hlen); p += hlen;
	}

	/* Extension: supported_versions (0x002b) -> TLS 1.3 (0x0304) */
	store16_be(ch + p, 0x002b); p += 2;
	store16_be(ch + p, 3); p += 2;
	ch[p++] = 2;
	ch[p++] = 0x03; ch[p++] = 0x04;

	/* Extension: supported_groups (0x000a) -> x25519 (0x001d) */
	store16_be(ch + p, 0x000a); p += 2;
	store16_be(ch + p, 4); p += 2;
	store16_be(ch + p, 2); p += 2;
	store16_be(ch + p, 0x001d); p += 2;

	/* Extension: ALPN (0x0010) */
	if (alpn && alpn[0] && strlen(alpn) < 32) {
		size_t al = strlen(alpn);
		store16_be(ch + p, 0x0010); p += 2;
		store16_be(ch + p, (uint16_t)(al + 3)); p += 2;
		store16_be(ch + p, (uint16_t)(al + 1)); p += 2;
		ch[p++] = (uint8_t)al;
		memcpy(ch + p, alpn, al); p += al;
	}

	/* Extension: signature_algorithms (0x000d) */
	static const uint16_t SIGS[] = {
		0x0403, 0x0804, 0x0401, 0x0807, 0x0503, 0x0805, 0x0806, 0x0603, 0x0501, 0x0601
	};
	store16_be(ch + p, 0x000d); p += 2;
	store16_be(ch + p, (uint16_t)(2 + sizeof(SIGS))); p += 2;
	store16_be(ch + p, (uint16_t)sizeof(SIGS)); p += 2;
	for (unsigned i = 0; i < sizeof(SIGS) / sizeof(SIGS[0]); i++) {
		store16_be(ch + p, SIGS[i]); p += 2;
	}

	/* Extension: key_share (0x0033) -> x25519 public key */
	store16_be(ch + p, 0x0033); p += 2;
	store16_be(ch + p, 38); p += 2;
	store16_be(ch + p, 36); p += 2;
	store16_be(ch + p, 0x001d); p += 2;
	store16_be(ch + p, 32); p += 2;
	memcpy(ch + p, pub, 32); p += 32;

	store16_be(ch + ext_len_pos, (uint16_t)(p - ext_len_pos - 2));
	size_t body_len = p - len_pos - 3;
	ch[len_pos + 0] = (uint8_t)(body_len >> 16);
	ch[len_pos + 1] = (uint8_t)(body_len >> 8);
	ch[len_pos + 2] = (uint8_t)body_len;

	sha256_update(&t->transcript, ch, p);
	if (send_record(t, TLS_REC_HANDSHAKE, ch, p) < 0) {
		snprintf(err, err_sz, "tls: failed to send ClientHello");
		free(t);
		return NULL;
	}

	/* Receive ServerHello */
	size_t rlen = 0;
	int rtype = recv_record(t, t->rec_buf, &rlen);
	if (rtype != TLS_REC_HANDSHAKE || rlen < 42 || t->rec_buf[0] != TLS_HS_SERVER_HELLO) {
		snprintf(err, err_sz, "tls: expected ServerHello (got type %d)", rtype);
		free(t);
		return NULL;
	}
	uint32_t sh_len = load24_be(t->rec_buf + 1);
	if (sh_len + 4 > rlen) {
		snprintf(err, err_sz, "tls: truncated ServerHello");
		free(t);
		return NULL;
	}
	sha256_update(&t->transcript, t->rec_buf, sh_len + 4);

	/* Parse ServerHello extensions for key_share (0x0033) & supported_versions */
	size_t pos = 4 + 2 + 32;
	if (pos >= sh_len + 4) goto bad_sh;
	size_t sh_sid_len = t->rec_buf[pos++];
	pos += sh_sid_len;
	if (pos + 5 > sh_len + 4) goto bad_sh;
	uint16_t cipher = load16_be(t->rec_buf + pos); pos += 2;
	pos += 1; /* compression */
	if (cipher != 0x1303 && cipher != 0x1301) {
		snprintf(err, err_sz, "tls: server chose unsupported cipher 0x%04x", cipher);
		free(t);
		return NULL;
	}
	t->cipher = cipher;
	size_t sh_ext_len = load16_be(t->rec_buf + pos); pos += 2;
	size_t sh_ext_end = pos + sh_ext_len;
	if (sh_ext_end > sh_len + 4) goto bad_sh;

	uint8_t srv_pub[32];
	bool got_key = false, got_v13 = false;
	while (pos + 4 <= sh_ext_end) {
		uint16_t etype = load16_be(t->rec_buf + pos);
		uint16_t elen  = load16_be(t->rec_buf + pos + 2);
		pos += 4;
		if (pos + elen > sh_ext_end) break;
		if (etype == 0x002b && elen == 2 && load16_be(t->rec_buf + pos) == 0x0304) {
			got_v13 = true;
		} else if (etype == 0x0033 && elen == 36
		           && load16_be(t->rec_buf + pos) == 0x001d
		           && load16_be(t->rec_buf + pos + 2) == 32) {
			memcpy(srv_pub, t->rec_buf + pos + 4, 32);
			got_key = true;
		}
		pos += elen;
	}
	if (!got_v13 || !got_key) {
bad_sh:
		snprintf(err, err_sz, "tls: server does not support TLS 1.3 X25519");
		free(t);
		return NULL;
	}

	/* Compute shared secret & derive handshake traffic keys */
	uint8_t shared[32], zeros[32] = { 0 }, empty_hash[32];
	x25519(shared, priv, srv_pub);
	sha256(NULL, 0, empty_hash);

	uint8_t early_secret[32], derived1[32], hs_secret[32];
	uint8_t c_hs_sec[32], s_hs_sec[32], sh_hash[32];
	hkdf_extract(zeros, 32, zeros, 32, early_secret);
	derive_secret(early_secret, "derived", empty_hash, derived1);
	hkdf_extract(derived1, 32, shared, 32, hs_secret);

	transcript_snapshot(&t->transcript, sh_hash);
	derive_secret(hs_secret, "c hs traffic", sh_hash, c_hs_sec);
	derive_secret(hs_secret, "s hs traffic", sh_hash, s_hs_sec);

	set_traffic_keys(cipher, s_hs_sec, t->rx_key, t->rx_iv, t->rx_rk);
	set_traffic_keys(cipher, c_hs_sec, t->tx_key, t->tx_iv, t->tx_rk);
	t->rx_enc = true;
	t->rx_seq = 0;

	/* Read encrypted server handshake messages until Server Finished */
	uint8_t *hs_buf = malloc(65536);
	if (!hs_buf) {
		snprintf(err, err_sz, "tls: out of memory");
		free(t);
		return NULL;
	}
	size_t hs_have = 0;
	bool got_sfin = false;
	while (!got_sfin) {
		rtype = recv_record(t, t->rec_buf, &rlen);
		if (rtype == TLS_REC_ALERT) {
			snprintf(err, err_sz, "tls: server alert %u/%u",
			         rlen > 0 ? t->rec_buf[0] : 0, rlen > 1 ? t->rec_buf[1] : 0);
			free(hs_buf);
			free(t);
			return NULL;
		}
		if (rtype != TLS_REC_HANDSHAKE || hs_have + rlen > 65536) {
			snprintf(err, err_sz, "tls: handshake record error");
			free(hs_buf);
			free(t);
			return NULL;
		}
		memcpy(hs_buf + hs_have, t->rec_buf, rlen);
		hs_have += rlen;

		size_t off = 0;
		while (off + 4 <= hs_have) {
			uint8_t mtype = hs_buf[off];
			uint32_t mlen = load24_be(hs_buf + off + 1);
			if (off + 4 + mlen > hs_have) {
				break;
			}
			if (mtype == TLS_HS_FINISHED) {
				if (mlen != 32) {
					snprintf(err, err_sz, "tls: bad server Finished");
					free(hs_buf);
					free(t);
					return NULL;
				}
				uint8_t pre_hash[32], fk[32], expect_fin[32];
				transcript_snapshot(&t->transcript, pre_hash);
				hkdf_expand_label(s_hs_sec, "finished", NULL, 0, fk, 32);
				struct hmac_sha256 hm;
				hmac_sha256_init(&hm, fk, 32);
				hmac_sha256_update(&hm, pre_hash, 32);
				hmac_sha256_final(&hm, expect_fin);
				if (!equal_secret(expect_fin, hs_buf + off + 4, 32)) {
					snprintf(err, err_sz, "tls: server Finished MAC mismatch");
					free(hs_buf);
					free(t);
					return NULL;
				}
				sha256_update(&t->transcript, hs_buf + off, 4 + mlen);
				got_sfin = true;
			} else {
				if (mtype == 11) { /* TLS_HS_CERTIFICATE */
					tls_inspect_cert_msg(t, hs_buf + off + 4, mlen);
				}
				sha256_update(&t->transcript, hs_buf + off, 4 + mlen);
			}
			off += 4 + mlen;
		}
		if (off) {
			memmove(hs_buf, hs_buf + off, hs_have - off);
			hs_have -= off;
		}
	}
	free(hs_buf);

	/* Derive application traffic keys from Server Finished transcript */
	uint8_t sf_hash[32], derived2[32], master_secret[32];
	uint8_t c_ap_sec[32], s_ap_sec[32];
	transcript_snapshot(&t->transcript, sf_hash);
	derive_secret(hs_secret, "derived", empty_hash, derived2);
	hkdf_extract(derived2, 32, zeros, 32, master_secret);
	derive_secret(master_secret, "c ap traffic", sf_hash, c_ap_sec);
	derive_secret(master_secret, "s ap traffic", sf_hash, s_ap_sec);

	/* Send Client Finished encrypted with handshake traffic key */
	t->tx_enc = true;
	t->tx_seq = 0;
	uint8_t cfk[32], cfin[36];
	hkdf_expand_label(c_hs_sec, "finished", NULL, 0, cfk, 32);
	cfin[0] = TLS_HS_FINISHED;
	cfin[1] = 0; cfin[2] = 0; cfin[3] = 32;
	struct hmac_sha256 hm;
	hmac_sha256_init(&hm, cfk, 32);
	hmac_sha256_update(&hm, sf_hash, 32);
	hmac_sha256_final(&hm, cfin + 4);
	if (send_record(t, TLS_REC_HANDSHAKE, cfin, 36) < 0) {
		snprintf(err, err_sz, "tls: failed to send Client Finished");
		free(t);
		return NULL;
	}

	/* Switch both directions to application traffic keys */
	set_traffic_keys(cipher, s_ap_sec, t->rx_key, t->rx_iv, t->rx_rk);
	set_traffic_keys(cipher, c_ap_sec, t->tx_key, t->tx_iv, t->tx_rk);
	t->rx_seq = 0;
	t->tx_seq = 0;
	return t;
}

struct tls_conn *tls_connect(int fd, const char *sni_host, char *err, size_t err_sz)
{
	return tls_connect_alpn(fd, sni_host, "http/1.1", err, err_sz);
}

int tls_has_babrai_root(const struct tls_conn *t)
{
	return (t && t->has_babrai_root) ? 1 : 0;
}

int tls_peer_sha256(const struct tls_conn *t, uint8_t out[32])
{
	if (!t || !t->has_leaf || !out) return 0;
	memcpy(out, t->leaf_sha256, 32);
	return 1;
}

long tls_write(struct tls_conn *t, const void *buf, size_t len)
{
	const uint8_t *p = buf;
	size_t sent = 0;
	while (sent < len) {
		size_t chunk = len - sent;
		if (chunk > TLS_MAX_PLAIN) chunk = TLS_MAX_PLAIN;
		if (send_record(t, TLS_REC_APPDATA, p + sent, chunk) < 0) {
			return -1;
		}
		sent += chunk;
	}
	return (long)sent;
}

long tls_read(struct tls_conn *t, void *buf, size_t len)
{
	if (t->app_pos < t->app_len) {
		size_t avail = t->app_len - t->app_pos;
		if (avail > len) avail = len;
		memcpy(buf, t->app_buf + t->app_pos, avail);
		t->app_pos += avail;
		return (long)avail;
	}
	if (t->eof) {
		return 0;
	}
	for (;;) {
		size_t rlen = 0;
		int rtype = recv_record(t, t->rec_buf, &rlen);
		if (rtype < 0) {
			t->eof = true;
			return 0;
		}
		if (rtype == TLS_REC_HANDSHAKE) {
			continue; /* Post-handshake NewSessionTicket: ignore */
		}
		if (rtype == TLS_REC_ALERT) {
			t->eof = true;
			return 0; /* close_notify or alert */
		}
		if (rtype == TLS_REC_APPDATA && rlen > 0) {
			if (rlen > TLS_MAX_PLAIN) rlen = TLS_MAX_PLAIN;
			memcpy(t->app_buf, t->rec_buf, rlen);
			t->app_pos = 0;
			t->app_len = rlen;
			return tls_read(t, buf, len);
		}
	}
}

void tls_close(struct tls_conn *t)
{
	if (!t) {
		return;
	}
	uint8_t alert[2] = { 1, 0 }; /* warning: close_notify */
	send_record(t, TLS_REC_ALERT, alert, 2);
	free(t);
}
