/* Minimal freestanding PNG decoder (RFC 1950/1951 zlib+inflate + PNG filters).
 * Supports grayscale (0), RGB (2), indexed palette (3), grayscale+alpha (4),
 * and RGBA (6) at 1/2/4/8/16 bits per channel (16-bit reduced to 8 via the
 * high byte), Adam7 interlacing, and the tRNS chunk (palette alpha, gray
 * value, and RGB colour transparency).
 * Integer arithmetic only; returns a newly allocated gfx_canvas or NULL. */
#ifndef BABRAI_PNG_DEC_H
#define BABRAI_PNG_DEC_H

#include <gfx.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static uint32_t png_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

struct inf_bit {
	const uint8_t *src;
	size_t len, pos;
	uint32_t buf;
	int bits;
};

static int inf_need(struct inf_bit *b, int n)
{
	while (b->bits < n) {
		if (b->pos >= b->len) {
			return -1;
		}
		b->buf |= (uint32_t)b->src[b->pos++] << b->bits;
		b->bits += 8;
	}
	return 0;
}

static uint32_t inf_bits(struct inf_bit *b, int n)
{
	if (n == 0) return 0;
	if (inf_need(b, n) < 0) return 0;
	uint32_t v = b->buf & ((1u << n) - 1u);
	b->buf >>= n;
	b->bits -= n;
	return v;
}

struct inf_huff {
	uint16_t count[16];
	uint16_t sym[288];
};

static int inf_build(struct inf_huff *h, const uint8_t *lens, int n)
{
	memset(h->count, 0, sizeof(h->count));
	for (int i = 0; i < n; i++) {
		if (lens[i] > 15) return -1;
		h->count[lens[i]]++;
	}
	h->count[0] = 0;
	uint16_t offs[16];
	uint16_t sum = 0;
	for (int i = 1; i < 16; i++) {
		offs[i] = sum;
		sum = (uint16_t)(sum + h->count[i]);
	}
	for (int i = 0; i < n; i++) {
		if (lens[i]) {
			h->sym[offs[lens[i]]++] = (uint16_t)i;
		}
	}
	return 0;
}

static int inf_decode(struct inf_bit *b, const struct inf_huff *h)
{
	int code = 0, first = 0, idx = 0;
	for (int len = 1; len <= 15; len++) {
		if (inf_need(b, 1) < 0) return -1;
		code |= (int)(b->buf & 1u);
		b->buf >>= 1;
		b->bits--;
		int cnt = h->count[len];
		if (code - cnt < first) {
			return h->sym[idx + (code - first)];
		}
		idx += cnt;
		first = (first + cnt) << 1;
		code <<= 1;
	}
	return -1;
}

static int zlib_inflate(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap, size_t *out_len)
{
	if (src_len < 6) return -1;
	uint8_t cmf = src[0], flg = src[1];
	if ((cmf & 0x0F) != 8 || (((uint32_t)cmf * 256u + flg) % 31u) != 0) return -1;
	size_t start = 2;
	if (flg & 0x20) start += 4;
	if (start >= src_len) return -1;

	struct inf_bit b = { src + start, src_len - start, 0, 0, 0 };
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

	struct inf_huff lit, dist, cl;
	int bfinal = 0;
	while (!bfinal) {
		if (inf_need(&b, 3) < 0) return -1;
		bfinal = (int)inf_bits(&b, 1);
		int btype = (int)inf_bits(&b, 2);
		if (btype == 0) {
			b.buf = 0;
			b.bits = 0;
			if (b.pos + 4 > b.len) return -1;
			uint16_t len = (uint16_t)(b.src[b.pos] | (b.src[b.pos + 1] << 8));
			b.pos += 4;
			if (b.pos + len > b.len || out + len > dst_cap) return -1;
			memcpy(dst + out, b.src + b.pos, len);
			b.pos += len;
			out += len;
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
				nlit = (int)inf_bits(&b, 5) + 257;
				ndist = (int)inf_bits(&b, 5) + 1;
				int ncl = (int)inf_bits(&b, 4) + 4;
				if (nlit > 286 || ndist > 30) return -1;
				uint8_t clens[19];
				memset(clens, 0, sizeof(clens));
				for (int i = 0; i < ncl; i++) clens[clord[i]] = (uint8_t)inf_bits(&b, 3);
				if (inf_build(&cl, clens, 19) < 0) return -1;
				int i = 0;
				while (i < nlit + ndist) {
					int s = inf_decode(&b, &cl);
					if (s < 0) return -1;
					if (s < 16) {
						lens[i++] = (uint8_t)s;
					} else {
						uint8_t val = 0;
						int rep = 0;
						if (s == 16) {
							if (i == 0) return -1;
							val = lens[i - 1];
							rep = 3 + (int)inf_bits(&b, 2);
						} else if (s == 17) {
							rep = 3 + (int)inf_bits(&b, 3);
						} else if (s == 18) {
							rep = 11 + (int)inf_bits(&b, 7);
						} else {
							return -1;
						}
						if (i + rep > nlit + ndist) return -1;
						while (rep--) lens[i++] = val;
					}
				}
			}
			if (inf_build(&lit, lens, nlit) < 0 || inf_build(&dist, lens + nlit, ndist) < 0)
				return -1;
			for (;;) {
				int s = inf_decode(&b, &lit);
				if (s < 0) return -1;
				if (s < 256) {
					if (out >= dst_cap) return -1;
					dst[out++] = (uint8_t)s;
				} else if (s == 256) {
					break;
				} else {
					s -= 257;
					if (s >= 29) return -1;
					size_t length = lbase[s] + inf_bits(&b, lextra[s]);
					int ds = inf_decode(&b, &dist);
					if (ds < 0 || ds >= 30) return -1;
					size_t distance = dbase[ds] + inf_bits(&b, dextra[ds]);
					if (distance == 0 || distance > out || out + length > dst_cap) return -1;
					while (length--) {
						dst[out] = dst[out - distance];
						out++;
					}
				}
			}
		} else {
			return -1;
		}
	}
	if (out_len) *out_len = out;
	return 0;
}

static uint8_t png_paeth(int a, int b, int c)
{
	int p = a + b - c;
	int pa = p > a ? p - a : a - p;
	int pb = p > b ? p - b : b - p;
	int pc = p > c ? p - c : c - p;
	if (pa <= pb && pa <= pc) return (uint8_t)a;
	if (pb <= pc) return (uint8_t)b;
	return (uint8_t)c;
}

static int png_unfilter(uint8_t *base, uint32_t ph, size_t stride, int bpp)
{
	for (uint32_t y = 0; y < ph; y++) {
		uint8_t *row = base + (size_t)y * (stride + 1u);
		uint8_t filt = row[0];
		if (filt > 4) return -1;
		uint8_t *cur = row + 1;
		uint8_t *prev = y > 0 ? (base + (size_t)(y - 1) * (stride + 1u) + 1) : NULL;
		if (filt == 0) continue;
		for (size_t x = 0; x < stride; x++) {
			uint8_t a = x >= (size_t)bpp ? cur[x - bpp] : 0;
			uint8_t b = prev ? prev[x] : 0;
			uint8_t c = (prev && x >= (size_t)bpp) ? prev[x - bpp] : 0;
			if (filt == 1) cur[x] = (uint8_t)(cur[x] + a);
			else if (filt == 2) cur[x] = (uint8_t)(cur[x] + b);
			else if (filt == 3) cur[x] = (uint8_t)(cur[x] + ((int)a + (int)b) / 2);
			else cur[x] = (uint8_t)(cur[x] + png_paeth(a, b, c));
		}
	}
	return 0;
}

static uint8_t png_subbyte_sample(const uint8_t *cur, uint32_t x, uint8_t bitdepth)
{
	uint32_t bit = x * (uint32_t)bitdepth;
	uint8_t shift = (uint8_t)(8u - bitdepth - (bit & 7u));
	uint8_t mask = (uint8_t)((1u << bitdepth) - 1u);
	return (uint8_t)((cur[bit >> 3] >> shift) & mask);
}

static uint8_t png_scale_gray(uint8_t v, uint8_t bitdepth)
{
	if (bitdepth == 1) return v ? 255 : 0;
	if (bitdepth == 2) return (uint8_t)(v * 85u);
	if (bitdepth == 4) return (uint8_t)(v * 17u);
	return v;
}

static struct gfx_canvas *png_decode(const uint8_t *data, size_t len)
{
	static const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
	static const uint8_t adam_x0[7] = { 0, 4, 0, 2, 0, 1, 0 };
	static const uint8_t adam_y0[7] = { 0, 0, 4, 0, 2, 0, 1 };
	static const uint8_t adam_dx[7] = { 8, 8, 4, 4, 2, 2, 1 };
	static const uint8_t adam_dy[7] = { 8, 8, 8, 4, 4, 2, 2 };
	if (!data || len < 33 || memcmp(data, sig, 8) != 0) return NULL;

	uint32_t w = 0, h = 0;
	uint8_t bitdepth = 0, ctype = 0, interlace = 0;
	uint8_t pal[256 * 3];
	uint8_t trns[256];
	int pal_n = 0;
	size_t trns_len = 0;
	memset(pal, 0, sizeof(pal));
	memset(trns, 255, sizeof(trns));

	/* First pass: collect IDAT size and metadata */
	size_t idat_total = 0;
	size_t pos = 8;
	while (pos + 12 <= len) {
		uint32_t clen = png_be32(data + pos);
		const uint8_t *ct = data + pos + 4;
		const uint8_t *cd = data + pos + 8;
		if (clen > len - pos - 12) break;
		if (memcmp(ct, "IHDR", 4) == 0 && clen >= 13) {
			w = png_be32(cd);
			h = png_be32(cd + 4);
			bitdepth = cd[8];
			ctype = cd[9];
			interlace = cd[12];
		} else if (memcmp(ct, "PLTE", 4) == 0) {
			pal_n = (int)(clen / 3);
			if (pal_n > 256) pal_n = 256;
			memcpy(pal, cd, (size_t)pal_n * 3);
		} else if (memcmp(ct, "tRNS", 4) == 0) {
			size_t n = clen > 256 ? 256 : clen;
			memcpy(trns, cd, n);
			trns_len = n;
		} else if (memcmp(ct, "IDAT", 4) == 0) {
			idat_total += clen;
		} else if (memcmp(ct, "IEND", 4) == 0) {
			break;
		}
		pos += 12 + clen;
	}

	if (w == 0 || h == 0 || w > 2048 || h > 2048 ||
	    (uint32_t)w * (uint32_t)h > 2100000u ||
	    (interlace != 0 && interlace != 1) || idat_total == 0)
		return NULL;

	int channels = 0;
	if (ctype == 0) {
		if (bitdepth != 1 && bitdepth != 2 && bitdepth != 4 &&
		    bitdepth != 8 && bitdepth != 16)
			return NULL;
		channels = 1;
	} else if (ctype == 2) {
		if (bitdepth != 8 && bitdepth != 16) return NULL;
		channels = 3;
	} else if (ctype == 3) {
		if (bitdepth != 1 && bitdepth != 2 && bitdepth != 4 &&
		    bitdepth != 8)
			return NULL;
		channels = 1;
	} else if (ctype == 4) {
		if (bitdepth != 8 && bitdepth != 16) return NULL;
		channels = 2;
	} else if (ctype == 6) {
		if (bitdepth != 8 && bitdepth != 16) return NULL;
		channels = 4;
	} else {
		return NULL;
	}

	int bpp = (channels * (int)bitdepth + 7) / 8;
	int has_trns_key = 0;
	uint16_t trns_r = 0, trns_g = 0, trns_b = 0;
	if (ctype == 0 && trns_len >= 2) {
		trns_r = (uint16_t)(((uint16_t)trns[0] << 8) | trns[1]);
		has_trns_key = 1;
	} else if (ctype == 2 && trns_len >= 6) {
		trns_r = (uint16_t)(((uint16_t)trns[0] << 8) | trns[1]);
		trns_g = (uint16_t)(((uint16_t)trns[2] << 8) | trns[3]);
		trns_b = (uint16_t)(((uint16_t)trns[4] << 8) | trns[5]);
		has_trns_key = 1;
	}

	uint8_t *idat = malloc(idat_total);
	if (!idat) return NULL;
	size_t idat_pos = 0;
	pos = 8;
	while (pos + 12 <= len) {
		uint32_t clen = png_be32(data + pos);
		const uint8_t *ct = data + pos + 4;
		if (clen > len - pos - 12) break;
		if (memcmp(ct, "IDAT", 4) == 0) {
			memcpy(idat + idat_pos, data + pos + 8, clen);
			idat_pos += clen;
		} else if (memcmp(ct, "IEND", 4) == 0) {
			break;
		}
		pos += 12 + clen;
	}

	int npasses = interlace ? 7 : 1;
	size_t raw_cap = 0;
	for (int p = 0; p < npasses; p++) {
		uint32_t x0 = interlace ? adam_x0[p] : 0;
		uint32_t y0 = interlace ? adam_y0[p] : 0;
		uint32_t dx = interlace ? adam_dx[p] : 1;
		uint32_t dy = interlace ? adam_dy[p] : 1;
		if (w <= x0 || h <= y0) continue;
		uint32_t pw = (w - x0 + dx - 1) / dx;
		uint32_t ph = (h - y0 + dy - 1) / dy;
		size_t stride = ((size_t)pw * (size_t)channels * (size_t)bitdepth + 7u) / 8u;
		raw_cap += (size_t)ph * (stride + 1u);
	}

	uint8_t *raw = malloc(raw_cap);
	if (!raw) {
		free(idat);
		return NULL;
	}
	size_t raw_len = 0;
	int ok = zlib_inflate(idat, idat_pos, raw, raw_cap, &raw_len);
	free(idat);
	if (ok < 0 || raw_len < raw_cap) {
		free(raw);
		return NULL;
	}

	struct gfx_canvas *cv = gfx_canvas_new((int)w, (int)h);
	if (!cv) {
		free(raw);
		return NULL;
	}

	size_t pass_off = 0;
	for (int p = 0; p < npasses; p++) {
		uint32_t x0 = interlace ? adam_x0[p] : 0;
		uint32_t y0 = interlace ? adam_y0[p] : 0;
		uint32_t dx = interlace ? adam_dx[p] : 1;
		uint32_t dy = interlace ? adam_dy[p] : 1;
		if (w <= x0 || h <= y0) continue;
		uint32_t pw = (w - x0 + dx - 1) / dx;
		uint32_t ph = (h - y0 + dy - 1) / dy;
		size_t stride = ((size_t)pw * (size_t)channels * (size_t)bitdepth + 7u) / 8u;
		uint8_t *base = raw + pass_off;
		pass_off += (size_t)ph * (stride + 1u);

		if (png_unfilter(base, ph, stride, bpp) < 0) {
			gfx_canvas_free(cv);
			free(raw);
			return NULL;
		}

		for (uint32_t py = 0; py < ph; py++) {
			uint8_t *cur = base + (size_t)py * (stride + 1u) + 1;
			uint32_t *dst = cv->pixels + (size_t)(y0 + py * dy) * w;
			for (uint32_t px = 0; px < pw; px++) {
				uint8_t r = 0, g = 0, bl = 0, a = 255;
				if (ctype == 0) {
					if (bitdepth == 16) {
						uint16_t v = (uint16_t)(((uint16_t)cur[px * 2] << 8) | cur[px * 2 + 1]);
						r = g = bl = cur[px * 2];
						if (has_trns_key && v == trns_r) a = 0;
					} else if (bitdepth == 8) {
						uint8_t v = cur[px];
						r = g = bl = v;
						if (has_trns_key && v == trns_r) a = 0;
					} else {
						uint8_t v = png_subbyte_sample(cur, px, bitdepth);
						r = g = bl = png_scale_gray(v, bitdepth);
						if (has_trns_key && v == trns_r) a = 0;
					}
				} else if (ctype == 2) {
					if (bitdepth == 16) {
						const uint8_t *q = cur + (size_t)px * 6;
						uint16_t rv = (uint16_t)(((uint16_t)q[0] << 8) | q[1]);
						uint16_t gv = (uint16_t)(((uint16_t)q[2] << 8) | q[3]);
						uint16_t bv = (uint16_t)(((uint16_t)q[4] << 8) | q[5]);
						r = q[0]; g = q[2]; bl = q[4];
						if (has_trns_key && rv == trns_r && gv == trns_g && bv == trns_b)
							a = 0;
					} else {
						const uint8_t *q = cur + (size_t)px * 3;
						r = q[0]; g = q[1]; bl = q[2];
						if (has_trns_key && r == trns_r && g == trns_g && bl == trns_b)
							a = 0;
					}
				} else if (ctype == 3) {
					uint8_t idx = (bitdepth == 8) ? cur[px] : png_subbyte_sample(cur, px, bitdepth);
					r = pal[idx * 3]; g = pal[idx * 3 + 1]; bl = pal[idx * 3 + 2];
					a = trns[idx];
				} else if (ctype == 4) {
					if (bitdepth == 16) {
						const uint8_t *q = cur + (size_t)px * 4;
						r = g = bl = q[0]; a = q[2];
					} else {
						r = g = bl = cur[px * 2]; a = cur[px * 2 + 1];
					}
				} else if (ctype == 6) {
					if (bitdepth == 16) {
						const uint8_t *q = cur + (size_t)px * 8;
						r = q[0]; g = q[2]; bl = q[4]; a = q[6];
					} else {
						const uint8_t *q = cur + (size_t)px * 4;
						r = q[0]; g = q[1]; bl = q[2]; a = q[3];
					}
				}
				dst[x0 + px * dx] = GFX_RGBA(r, g, bl, a);
			}
		}
	}
	free(raw);
	return cv;
}

#endif
