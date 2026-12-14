/* Freestanding JPEG decoder for BabraiBrowser: baseline (SOF0) and progressive
 * (SOF2) 8-bit, 1 or 3 components, 4:4:4 / 4:2:2 / 4:2:0 sampling (hs,vs in
 * 1..2), integer IDCT, DRI/RST support, spectral selection + successive
 * approximation (DC/AC first and refinement).
 * Zero floating-point; returns a newly allocated gfx_canvas or NULL.
 *
 * Quality notes vs. the old per-MCU baseline decoder:
 *   - Progressive files (most large web photos) decode fully instead of
 *     being rejected outright.
 *   - Chroma is upsampled with a triangle (bilinear) filter aligned to the
 *     JPEG chroma sample centres, instead of nearest-neighbour.
 *   - Components decode into full planes of dequantized DCT coefficients,
 *     so subsampled chroma is filtered with both neighbours on both sides.
 * Images over 2048 px on a side, or 2.1 Mpx, are rejected before allocating
 * the coefficient planes (which would need ~30 MB at that size). */
#ifndef BABRAI_JPG_DEC_H
#define BABRAI_JPG_DEC_H

#include <gfx.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct jpg_huff {
	uint8_t bits[16];
	uint8_t hval[256];
	int32_t maxcode[17];
	int32_t valoffset[17];
	uint8_t fast_sym[256];
	uint8_t fast_len[256];
	int valid;
};

struct jpg_comp {
	int id, hs, vs, tq, td, ta;
	int dc_pred;
	int cw, ch;		/* component plane size in samples */
	int bw, bh;		/* plane size in blocks */
	int16_t *coef;		/* bw*bh blocks of 64 dequantized coefficients */
	uint8_t *samples;	/* cw*ch post-IDCT samples (finish pass only) */
};

struct jpg_dec {
	const uint8_t *src;
	size_t len, pos;
	uint32_t bbuf;
	int bcnt;
	int width, height, ncomp;
	int max_hs, max_vs;
	int restart_interval;
	int progressive;
	uint16_t qtab[4][64];
	struct jpg_huff huff_dc[4];
	struct jpg_huff huff_ac[4];
	struct jpg_comp comp[4];
};

static const uint8_t JPG_ZZ[64] = {
	 0,  1,  8, 16,  9,  2,  3, 10,
	17, 24, 32, 25, 18, 11,  4,  5,
	12, 19, 26, 33, 40, 48, 41, 34,
	27, 20, 13,  6,  7, 14, 21, 28,
	35, 42, 49, 56, 57, 50, 43, 36,
	29, 22, 15, 23, 30, 37, 44, 51,
	58, 59, 52, 45, 38, 31, 39, 46,
	53, 60, 61, 54, 47, 55, 62, 63
};

static inline uint8_t jpg_clamp(int v)
{
	if (v < 0) return 0;
	if (v > 255) return 255;
	return (uint8_t)v;
}

static void jpg_build_huff(struct jpg_huff *h)
{
	memset(h->fast_len, 0, sizeof(h->fast_len));
	int code = 0, k = 0;
	for (int len = 1; len <= 16; len++) {
		int cnt = h->bits[len - 1];
		h->valoffset[len] = k - code;
		for (int i = 0; i < cnt; i++) {
			if (len <= 8) {
				int shift = 8 - len;
				int base = code << shift;
				int n = 1 << shift;
				for (int j = 0; j < n; j++) {
					h->fast_sym[base + j] = h->hval[k];
					h->fast_len[base + j] = (uint8_t)len;
				}
			}
			code++;
			k++;
		}
		h->maxcode[len] = cnt ? (code - 1) : -1;
		code <<= 1;
	}
	h->valid = 1;
}

static void jpg_fill_bits(struct jpg_dec *d)
{
	while (d->bcnt <= 24) {
		if (d->pos >= d->len) {
			d->bbuf <<= 8;
			d->bcnt += 8;
			continue;
		}
		uint8_t b = d->src[d->pos++];
		if (b == 0xFF) {
			if (d->pos < d->len && d->src[d->pos] == 0x00) {
				d->pos++;
			} else {
				/* Marker encountered; rewind and pad zeros */
				d->pos--;
				d->bbuf <<= 8;
				d->bcnt += 8;
				continue;
			}
		}
		d->bbuf = (d->bbuf << 8) | b;
		d->bcnt += 8;
	}
}

static inline int jpg_get_bits(struct jpg_dec *d, int n)
{
	if (n == 0) return 0;
	if (d->bcnt < n) jpg_fill_bits(d);
	d->bcnt -= n;
	return (int)((d->bbuf >> d->bcnt) & ((1u << n) - 1u));
}

static inline int jpg_extend(int v, int n)
{
	int vt = 1 << (n - 1);
	if (v < vt) v += (int)(~0u << n) + 1;
	return v;
}

static int jpg_huff_decode(struct jpg_dec *d, const struct jpg_huff *h)
{
	if (d->bcnt < 16) jpg_fill_bits(d);
	int top8 = (int)((d->bbuf >> (d->bcnt - 8)) & 0xFFu);
	int fl = h->fast_len[top8];
	if (fl) {
		d->bcnt -= fl;
		return h->fast_sym[top8];
	}
	int code = 0;
	for (int len = 1; len <= 16; len++) {
		if (d->bcnt < 1) jpg_fill_bits(d);
		d->bcnt--;
		code = (code << 1) | (int)((d->bbuf >> d->bcnt) & 1u);
		if (h->maxcode[len] >= 0 && code <= h->maxcode[len]) {
			return h->hval[code + h->valoffset[len]];
		}
	}
	return -1;
}

/* Fixed-point integer 1D/2D IDCT (12-bit precision) */
static void jpg_idct_block(const int16_t coef[64], uint8_t out[64])
{
	int32_t tmp[64];
	/* Fixed-point cos((2x+1)*u*pi/16) * 2048 * (u==0 ? 1/sqrt(2) : 1) */
	static const int16_t C[8][8] = {
		{ 1448,  2009,  1892,  1703,  1448,  1138,   784,   400 },
		{ 1448,  1703,   784,  -400, -1448, -2009, -1892, -1138 },
		{ 1448,  1138,  -784, -2009, -1448,   400,  1892,  1703 },
		{ 1448,   400, -1892, -1138,  1448,  1703,  -784, -2009 },
		{ 1448,  -400, -1892,  1138,  1448, -1703,  -784,  2009 },
		{ 1448, -1138,  -784,  2009, -1448,  -400,  1892, -1703 },
		{ 1448, -1703,   784,   400, -1448,  2009, -1892,  1138 },
		{ 1448, -2009,  1892, -1703,  1448, -1138,   784,  -400 }
	};
	for (int y = 0; y < 8; y++) {
		const int16_t *r = coef + y * 8;
		/* Fast path if AC coefficients are all zero */
		if ((r[1] | r[2] | r[3] | r[4] | r[5] | r[6] | r[7]) == 0) {
			int32_t dc = (int32_t)r[0] * 1448;
			for (int x = 0; x < 8; x++) tmp[y * 8 + x] = dc;
			continue;
		}
		for (int x = 0; x < 8; x++) {
			int32_t sum = 0;
			for (int u = 0; u < 8; u++) sum += (int32_t)r[u] * C[x][u];
			tmp[y * 8 + x] = sum;
		}
	}
	for (int x = 0; x < 8; x++) {
		for (int y = 0; y < 8; y++) {
			int32_t sum = 0;
			for (int v = 0; v < 8; v++) sum += (tmp[v * 8 + x] >> 8) * C[y][v];
			int val = ((sum + (1 << 15)) >> 16) + 128;
			out[y * 8 + x] = jpg_clamp(val);
		}
	}
}
static void jpg_restart(struct jpg_dec *d)
{
	d->bbuf = 0;
	d->bcnt = 0;
	for (int i = 0; i < d->ncomp; i++) d->comp[i].dc_pred = 0;
	while (d->pos + 1 < d->len && d->src[d->pos] == 0xFF &&
	       d->src[d->pos + 1] >= 0xD0 && d->src[d->pos + 1] <= 0xD7) {
		d->pos += 2;
	}
}

/* One baseline block: DC prediction + AC run/size, dequantized in place. */
static int jpg_decode_block(struct jpg_dec *d, struct jpg_comp *c, int16_t *coef)
{
	const struct jpg_huff *hdc = &d->huff_dc[c->td];
	const struct jpg_huff *hac = &d->huff_ac[c->ta];
	const uint16_t *qt = d->qtab[c->tq];
	if (!hdc->valid || !hac->valid) return -1;
	memset(coef, 0, 64 * sizeof(int16_t));

	int s = jpg_huff_decode(d, hdc);
	if (s < 0 || s > 15) return -1;
	int diff = s ? jpg_extend(jpg_get_bits(d, s), s) : 0;
	c->dc_pred += diff;
	coef[0] = (int16_t)(c->dc_pred * (int)qt[0]);

	for (int k = 1; k < 64; ) {
		int rs = jpg_huff_decode(d, hac);
		if (rs < 0) return -1;
		int r = (rs >> 4) & 0xF;
		int sz = rs & 0xF;
		if (sz == 0) {
			if (r == 15) { k += 16; continue; }
			break; /* EOB */
		}
		k += r;
		if (k >= 64) break;
		int v = jpg_extend(jpg_get_bits(d, sz), sz);
		coef[JPG_ZZ[k]] = (int16_t)(v * (int)qt[JPG_ZZ[k]]);
		k++;
	}
	return 0;
}

/* Decode one full baseline scan (all components, MCU order). Padding
 * blocks past a component plane's edge are still entropy-coded: decode
 * (into scratch) and drop. */
static int jpg_decode_baseline_scan(struct jpg_dec *d)
{
	int mcu_w = d->max_hs * 8;
	int mcu_h = d->max_vs * 8;
	int mcus_x = (d->width + mcu_w - 1) / mcu_w;
	int mcus_y = (d->height + mcu_h - 1) / mcu_h;
	int mcu_count = 0;
	for (int my = 0; my < mcus_y; my++) {
		for (int mx = 0; mx < mcus_x; mx++) {
			if (d->restart_interval > 0 && mcu_count > 0 &&
			    (mcu_count % d->restart_interval) == 0)
				jpg_restart(d);
			for (int ci = 0; ci < d->ncomp; ci++) {
				struct jpg_comp *c = &d->comp[ci];
				for (int b = 0; b < c->hs * c->vs; b++) {
					int bx = mx * c->hs + (b % c->hs);
					int by = my * c->vs + (b / c->hs);
					int16_t scratch[64];
					int16_t *dst = (bx < c->bw && by < c->bh)
					    ? c->coef + ((size_t)by * c->bw + bx) * 64 : scratch;
					if (jpg_decode_block(d, c, dst) < 0)
						return -1;
				}
			}
			mcu_count++;
		}
	}
	return 0;
}

/* --- Progressive scans (Annex F) --- */

/* DC first scan over an interleaved set of components (MCU order).
 * Values are magnitudes shifted left by Al; each component keeps its own
 * DC predictor. Padding blocks are coded too: prediction still updates. */
static int jpg_prog_dc_interleaved(struct jpg_dec *d, const int *scan_comp, int ns, int al)
{
	for (int i = 0; i < ns; i++)
		if (!d->huff_dc[d->comp[scan_comp[i]].td].valid) return -1;
	int mcu_w = d->max_hs * 8;
	int mcu_h = d->max_vs * 8;
	int mcus_x = (d->width + mcu_w - 1) / mcu_w;
	int mcus_y = (d->height + mcu_h - 1) / mcu_h;
	int count = 0;
	for (int my = 0; my < mcus_y; my++) {
		for (int mx = 0; mx < mcus_x; mx++) {
			if (d->restart_interval > 0 && count > 0 &&
			    (count % d->restart_interval) == 0)
				jpg_restart(d);
			for (int i = 0; i < ns; i++) {
				struct jpg_comp *c = &d->comp[scan_comp[i]];
				const struct jpg_huff *hdc = &d->huff_dc[c->td];
				int q0 = (int)d->qtab[c->tq][0];
				for (int b = 0; b < c->hs * c->vs; b++) {
					int bx = mx * c->hs + (b % c->hs);
					int by = my * c->vs + (b / c->hs);
					int s = jpg_huff_decode(d, hdc);
					if (s < 0 || s > 15) return -1;
					int diff = s ? jpg_extend(jpg_get_bits(d, s), s) : 0;
					c->dc_pred += diff;
					if (bx < c->bw && by < c->bh)
						c->coef[((size_t)by * c->bw + bx) * 64] =
						    (int16_t)(c->dc_pred * q0 * (1 << al));
				}
			}
			count++;
		}
	}
	return 0;
}

/* Single-component DC scans walk blocks in raster order. */
static int jpg_prog_dc_first(struct jpg_dec *d, struct jpg_comp *c, int al)
{
	const struct jpg_huff *hdc = &d->huff_dc[c->td];
	if (!hdc->valid) return -1;
	int q0 = (int)d->qtab[c->tq][0];
	int count = 0;
	for (int by = 0; by < c->bh; by++) {
		for (int bx = 0; bx < c->bw; bx++) {
			if (d->restart_interval > 0 && count > 0 &&
			    (count % d->restart_interval) == 0)
				jpg_restart(d);
			int s = jpg_huff_decode(d, hdc);
			if (s < 0 || s > 15) return -1;
			int diff = s ? jpg_extend(jpg_get_bits(d, s), s) : 0;
			c->dc_pred += diff;
			c->coef[((size_t)by * c->bw + bx) * 64] =
			    (int16_t)(c->dc_pred * q0 * (1 << al));
			count++;
		}
	}
	return 0;
}

/* DC refinement: one bit per block, in MCU order over the scan's
 * components. The new bit lands at bit Al of |coef / q| (magnitude bits). */
static int jpg_prog_dc_refine_scan(struct jpg_dec *d, const int *scan_comp, int ns, int al)
{
	int mcu_w = d->max_hs * 8;
	int mcu_h = d->max_vs * 8;
	int mcus_x = (d->width + mcu_w - 1) / mcu_w;
	int mcus_y = (d->height + mcu_h - 1) / mcu_h;
	int count = 0;
	int bitmask = 1 << al;
	for (int my = 0; my < mcus_y; my++) {
		for (int mx = 0; mx < mcus_x; mx++) {
			if (d->restart_interval > 0 && count > 0 &&
			    (count % d->restart_interval) == 0)
				jpg_restart(d);
			for (int i = 0; i < ns; i++) {
				struct jpg_comp *c = &d->comp[scan_comp[i]];
				int q0 = (int)d->qtab[c->tq][0];
				for (int b = 0; b < c->hs * c->vs; b++) {
					int bx = mx * c->hs + (b % c->hs);
					int by = my * c->vs + (b / c->hs);
					int bit = jpg_get_bits(d, 1);
					if (bit && bx < c->bw && by < c->bh) {
						int16_t *coef = c->coef + ((size_t)by * c->bw + bx) * 64;
						int v = coef[0] / q0;
						int mag = v > 0 ? v : -v;
						mag = (mag & bitmask) ? mag - bitmask : mag + bitmask;
						coef[0] = (int16_t)((v > 0 ? mag : -mag) * q0);
					}
				}
			}
			count++;
		}
	}
	return 0;
}

static int jpg_prog_dc_refine(struct jpg_dec *d, struct jpg_comp *c, int al)
{
	int q0 = (int)d->qtab[c->tq][0];
	int bitmask = 1 << al;
	int count = 0;
	for (int by = 0; by < c->bh; by++) {
		for (int bx = 0; bx < c->bw; bx++) {
			if (d->restart_interval > 0 && count > 0 &&
			    (count % d->restart_interval) == 0)
				jpg_restart(d);
			int16_t *coef = c->coef + ((size_t)by * c->bw + bx) * 64;
			if (jpg_get_bits(d, 1)) {
				int v = coef[0] / q0;
				int mag = v > 0 ? v : -v;
				mag = (mag & bitmask) ? mag - bitmask : mag + bitmask;
				coef[0] = (int16_t)((v > 0 ? mag : -mag) * q0);
			}
			count++;
		}
	}
	return 0;
}

/* Progressive AC first scan for band [Ss..Se] at Al. An EOBRUN (run of
 * whole blocks with no new nonzero in the band) is tracked across blocks
 * and reset by restart markers. New coefficients carry their full
 * magnitude category (EXTEND), shifted left by Al. */
static int jpg_prog_ac_first(struct jpg_dec *d, struct jpg_comp *c,
			     int ss, int se, int al)
{
	const struct jpg_huff *hac = &d->huff_ac[c->ta];
	if (!hac->valid) return -1;
	int16_t eobrun = 0;
	int count = 0;
	for (int by = 0; by < c->bh; by++) {
		for (int bx = 0; bx < c->bw; bx++) {
			if (d->restart_interval > 0 && count > 0 &&
			    (count % d->restart_interval) == 0) {
				jpg_restart(d);
				eobrun = 0;
			}
			count++;
			int16_t *coef = c->coef + ((size_t)by * c->bw + bx) * 64;
			if (eobrun > 0) { eobrun--; continue; }
			for (int k = ss; k <= se; ) {
				int rs = jpg_huff_decode(d, hac);
				if (rs < 0) return -1;
				int r = (rs >> 4) & 0xF;
				int sz = rs & 0xF;
				if (sz == 0) {
					if (r < 15) {
						eobrun = (int16_t)((1 << r) + jpg_get_bits(d, r) - 1);
						break;
					}
					k += 16;
					continue;
				}
				if (sz > 15) return -1;
				int v = sz ? jpg_extend(jpg_get_bits(d, sz), sz) : 0;
				k += r;
				if (k > se) break;
				int idx = JPG_ZZ[k];
				coef[idx] = (int16_t)((v << al) * (int)d->qtab[c->tq][idx]);
				k++;
			}
		}
	}
	return 0;
}

/* Refine one already-nonzero coefficient with refinement bit b (Annex F,
 * DECODE_REFINE, on magnitude bits): bit Al of |v| is set when b == 1 and
 * was clear, cleared when b == 0 and was set. coef[] holds dequantized
 * values, so work in the quantized domain. */
static inline void jpg_refine_one(int16_t *cell, uint16_t q, int al, int b)
{
	int v = *cell / (int)q;
	if (v == 0) return;
	int bit = 1 << al;
	int mag = v > 0 ? v : -v;
	if (b) {
		if (!(mag & bit)) mag += bit;
	} else {
		if (mag & bit) mag -= bit;
	}
	*cell = (int16_t)((v > 0 ? mag : -mag) * (int)q);
}

/* Progressive AC refinement scan for band [Ss..Se] at Al (Annex F):
 * EOBRUN blocks still refine every nonzero in the band; a mid-block EOBRUN
 * refines the rest of that block from the current position; ZRL skips 16
 * ZERO coefficients (nonzeros passed are refined, not counted); a new
 * coefficient's APPEND sign bit (1 = +, 0 = -) is read before the run-skip
 * refinement bits, and a nonzero at the current position is refined even
 * when the run is 0. */
static int jpg_prog_ac_refine(struct jpg_dec *d, struct jpg_comp *c,
			      int ss, int se, int al)
{
	const struct jpg_huff *hac = &d->huff_ac[c->ta];
	if (!hac->valid) return -1;
	int16_t eobrun = 0;
	int count = 0;
	for (int by = 0; by < c->bh; by++) {
		for (int bx = 0; bx < c->bw; bx++) {
			if (d->restart_interval > 0 && count > 0 &&
			    (count % d->restart_interval) == 0) {
				jpg_restart(d);
				eobrun = 0;
			}
			count++;
			int16_t *coef = c->coef + ((size_t)by * c->bw + bx) * 64;
			uint16_t *qt = d->qtab[c->tq];

			if (eobrun > 0) {
				eobrun--;
				for (int k = ss; k <= se; k++) {
					int idx = JPG_ZZ[k];
					if (coef[idx] != 0)
						jpg_refine_one(&coef[idx], qt[idx], al, jpg_get_bits(d, 1));
				}
				continue;
			}
			for (int k = ss; k <= se; ) {
				int rs = jpg_huff_decode(d, hac);
				if (rs < 0) return -1;
				int r = (rs >> 4) & 0xF;
				int sz = rs & 0xF;
				if (sz == 0) {
					if (r < 15) {
						eobrun = (int16_t)((1 << r) + jpg_get_bits(d, r));
						for (int kk = k; kk <= se; kk++) {
							int idx = JPG_ZZ[kk];
							if (coef[idx] != 0)
								jpg_refine_one(&coef[idx], qt[idx], al, jpg_get_bits(d, 1));
						}
						eobrun--;
						break;
					}
					int zeros = 16;
					while (zeros > 0 && k <= se) {
						int idx = JPG_ZZ[k];
						if (coef[idx] == 0) {
							zeros--;
						} else {
							jpg_refine_one(&coef[idx], qt[idx], al, jpg_get_bits(d, 1));
						}
						k++;
					}
					continue;
				}
				if (sz != 1) return -1;
				int new_sign = jpg_get_bits(d, 1);
				int run = r;
				while (k <= se) {
					int idx = JPG_ZZ[k];
					if (coef[idx] != 0) {
						jpg_refine_one(&coef[idx], qt[idx], al, jpg_get_bits(d, 1));
						k++;
					} else if (run == 0) {
						break;
					} else {
						run--;
						k++;
					}
				}
				if (k > se) break;
				{
					int idx = JPG_ZZ[k];
					coef[idx] = (int16_t)(((new_sign ? 1 : -1) << al) * (int)qt[idx]);
				}
				k++;
			}
		}
	}
	return 0;
}

/* --- Finish: IDCT the planes and composite with triangle chroma upsampling --- */

/* Sample component ci at full-resolution pixel (gx, gy) of the image.
 * Chroma sample centres sit at the centre of their 2x2 (or 4x2, ...) block:
 * c = (g + 0.5) * hs/max_hs - 0.5, i.e. in 1/256ths below. Clamped edges. */
static inline int jpg_sample(const struct jpg_dec *d, int ci, int gx, int gy)
{
	const struct jpg_comp *c = &d->comp[ci];
	int fx = ((2 * gx + 1) * c->hs * 128) / d->max_hs - 128;
	int fy = ((2 * gy + 1) * c->vs * 128) / d->max_vs - 128;
	int maxfx = (c->cw - 1) << 8;
	int maxfy = (c->ch - 1) << 8;
	if (fx < 0) fx = 0; else if (fx > maxfx) fx = maxfx;
	if (fy < 0) fy = 0; else if (fy > maxfy) fy = maxfy;
	int x0 = fx >> 8;
	int y0 = fy >> 8;
	int tx = fx & 255;
	int ty = fy & 255;
	int x1 = x0 + 1 < c->cw ? x0 + 1 : x0;
	int y1 = y0 + 1 < c->ch ? y0 + 1 : y0;
	const uint8_t *pl = c->samples;
	int v00 = pl[y0 * c->cw + x0];
	int v10 = pl[y0 * c->cw + x1];
	int v01 = pl[y1 * c->cw + x0];
	int v11 = pl[y1 * c->cw + x1];
	int top = v00 + ((v10 - v00) * tx + 128) / 256;
	int bot = v01 + ((v11 - v01) * tx + 128) / 256;
	return top + ((bot - top) * ty + 128) / 256;
}

static struct gfx_canvas *jpg_finish(struct jpg_dec *d)
{
	int color = (d->ncomp == 3);
	struct gfx_canvas *cv = gfx_canvas_new(d->width, d->height);
	if (!cv) return NULL;

	for (int ci = 0; ci < d->ncomp; ci++) {
		struct jpg_comp *c = &d->comp[ci];
		c->samples = malloc((size_t)c->cw * (size_t)c->ch);
		if (!c->samples) { gfx_canvas_free(cv); return NULL; }
		uint8_t blk[64];
		for (int by = 0; by < c->bh; by++) {
			for (int bx = 0; bx < c->bw; bx++) {
				jpg_idct_block(c->coef + ((size_t)by * c->bw + bx) * 64, blk);
				for (int y = 0; y < 8; y++) {
					int sy = by * 8 + y;
					if (sy >= c->ch) break;
					uint8_t *dst = c->samples + sy * c->cw;
					for (int x = 0; x < 8; x++) {
						int sx = bx * 8 + x;
						if (sx >= c->cw) break;
						dst[sx] = blk[y * 8 + x];
					}
				}
			}
		}
		free(c->coef);
		c->coef = NULL;
	}

	for (int gy = 0; gy < d->height; gy++) {
		uint32_t *dst = cv->pixels + (size_t)gy * d->width;
		for (int gx = 0; gx < d->width; gx++) {
			if (!color) {
				int Y = jpg_sample(d, 0, gx, gy);
				dst[gx] = GFX_RGB(Y, Y, Y);
			} else {
				int Y = jpg_sample(d, 0, gx, gy);
				int Cb = jpg_sample(d, 1, gx, gy) - 128;
				int Cr = jpg_sample(d, 2, gx, gy) - 128;
				int R = Y + ((359 * Cr + 128) >> 8);
				int G = Y - ((88 * Cb + 183 * Cr + 128) >> 8);
				int B = Y + ((454 * Cb + 128) >> 8);
				dst[gx] = GFX_RGB(jpg_clamp(R), jpg_clamp(G), jpg_clamp(B));
			}
		}
	}
	for (int ci = 0; ci < d->ncomp; ci++) {
		free(d->comp[ci].samples);
		d->comp[ci].samples = NULL;
	}
	return cv;
}

/* --- Marker / scan driver --- */

static void jpg_free_planes(struct jpg_dec *d)
{
	for (int i = 0; i < d->ncomp; i++) {
		free(d->comp[i].coef);
		d->comp[i].coef = NULL;
	}
}

static int jpg_alloc_planes(struct jpg_dec *d)
{
	for (int i = 0; i < d->ncomp; i++) {
		struct jpg_comp *c = &d->comp[i];
		c->cw = (d->width * c->hs + d->max_hs - 1) / d->max_hs;
		c->ch = (d->height * c->vs + d->max_vs - 1) / d->max_vs;
		c->bw = (c->cw + 7) / 8;
		c->bh = (c->ch + 7) / 8;
		size_t n = (size_t)c->bw * (size_t)c->bh * 64;
		c->coef = calloc(n, sizeof(int16_t));
		if (!c->coef) { jpg_free_planes(d); return -1; }
	}
	return 0;
}

static struct gfx_canvas *jpg_decode(const uint8_t *data, size_t len)
{
	if (!data || len < 32 || data[0] != 0xFF || data[1] != 0xD8) return NULL;
	struct jpg_dec *d = calloc(1, sizeof(*d));
	if (!d) return NULL;
	d->src = data;
	d->len = len;
	d->pos = 2;

	struct gfx_canvas *result = NULL;
	int scans_done = 0;

	while (d->pos + 4 <= d->len) {
		if (d->src[d->pos] != 0xFF) { d->pos++; continue; }
		while (d->pos < d->len && d->src[d->pos] == 0xFF) d->pos++;
		if (d->pos >= d->len) break;
		uint8_t m = d->src[d->pos++];
		if (m == 0xD9) break; /* EOI */
		if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) continue;
		if (d->pos + 2 > d->len) break;
		int seg_len = (d->src[d->pos] << 8) | d->src[d->pos + 1];
		if (seg_len < 2 || d->pos + (size_t)seg_len > d->len) break;
		const uint8_t *seg = d->src + d->pos + 2;
		size_t slen = (size_t)seg_len - 2;
		d->pos += (size_t)seg_len;

		if (m == 0xDB) { /* DQT */
			size_t p = 0;
			while (p < slen) {
				uint8_t pq = seg[p] >> 4;
				uint8_t tq = seg[p] & 0xF;
				p++;
				if (tq >= 4) break;
				if (pq == 0 && p + 64 <= slen) {
					for (int i = 0; i < 64; i++) d->qtab[tq][JPG_ZZ[i]] = seg[p + i];
					p += 64;
				} else if (pq == 1 && p + 128 <= slen) {
					for (int i = 0; i < 64; i++)
						d->qtab[tq][JPG_ZZ[i]] = (uint16_t)((seg[p + i * 2] << 8) | seg[p + i * 2 + 1]);
					p += 128;
				} else break;
			}
		} else if (m == 0xC4) { /* DHT */
			size_t p = 0;
			while (p + 17 <= slen) {
				uint8_t tc = seg[p] >> 4;
				uint8_t th = seg[p] & 0xF;
				p++;
				if (th >= 4 || tc > 1) break;
				struct jpg_huff *h = tc ? &d->huff_ac[th] : &d->huff_dc[th];
				int total = 0;
				for (int i = 0; i < 16; i++) { h->bits[i] = seg[p + i]; total += h->bits[i]; }
				p += 16;
				if (total > 256 || p + (size_t)total > slen) break;
				memcpy(h->hval, seg + p, (size_t)total);
				p += (size_t)total;
				jpg_build_huff(h);
			}
		} else if (m == 0xDD && slen >= 2) { /* DRI */
			d->restart_interval = (seg[0] << 8) | seg[1];
		} else if (m == 0xC0 || m == 0xC2) { /* SOF0 baseline / SOF2 progressive */
			if (slen < 6) break;
			if (seg[0] != 8) { jpg_free_planes(d); free(d); return NULL; }
			d->progressive = (m == 0xC2);
			d->height = (seg[1] << 8) | seg[2];
			d->width = (seg[3] << 8) | seg[4];
			d->ncomp = seg[5];
			if (d->width <= 0 || d->height <= 0 ||
			    d->width > 2048 || d->height > 2048 ||
			    (uint32_t)d->width * (uint32_t)d->height > 2100000u ||
			    (d->ncomp != 1 && d->ncomp != 3) ||
			    slen < (size_t)(6 + d->ncomp * 3)) {
				free(d); return NULL;
			}
			for (int i = 0; i < d->ncomp; i++) {
				d->comp[i].id = seg[6 + i * 3];
				d->comp[i].hs = seg[7 + i * 3] >> 4;
				d->comp[i].vs = seg[7 + i * 3] & 0xF;
				d->comp[i].tq = seg[8 + i * 3] & 3;
				if (d->comp[i].hs < 1 || d->comp[i].hs > 2 ||
				    d->comp[i].vs < 1 || d->comp[i].vs > 2) {
					free(d); return NULL;
				}
				if (d->comp[i].hs > d->max_hs) d->max_hs = d->comp[i].hs;
				if (d->comp[i].vs > d->max_vs) d->max_vs = d->comp[i].vs;
			}
			if (jpg_alloc_planes(d) < 0) { free(d); return NULL; }
		} else if (m == 0xDA && slen >= 1) { /* SOS */
			int ns = seg[0];
			if (d->ncomp == 0 || ns < 1 || ns > d->ncomp ||
			    slen < (size_t)(1 + ns * 2 + 3)) { jpg_free_planes(d); free(d); return NULL; }
			int scan_comp[3];
			for (int i = 0; i < ns; i++) {
				int cid = seg[1 + i * 2];
				int td = seg[2 + i * 2] >> 4;
				int ta = seg[2 + i * 2] & 0xF;
				scan_comp[i] = -1;
				for (int j = 0; j < d->ncomp; j++) {
					if (d->comp[j].id == cid) {
						d->comp[j].td = td & 3;
						d->comp[j].ta = ta & 3;
						scan_comp[i] = j;
					}
				}
				if (scan_comp[i] < 0) { jpg_free_planes(d); free(d); return NULL; }
			}
			int ss = seg[1 + ns * 2];
			int se = seg[2 + ns * 2];
			int sah = seg[3 + ns * 2] >> 4;
			int sal = seg[3 + ns * 2] & 0xF;
			d->bbuf = 0;
			d->bcnt = 0;

			int rc;
			if (!d->progressive) {
				if (ns != d->ncomp) { jpg_free_planes(d); free(d); return NULL; }
				rc = jpg_decode_baseline_scan(d);
			} else if (ss == 0) {
				/* Single-component DC scans walk blocks in raster order;
				 * multi-component DC scans walk blocks in MCU order. */
				if (ns == 1) {
					struct jpg_comp *c = &d->comp[scan_comp[0]];
					rc = (sah == 0) ? jpg_prog_dc_first(d, c, sal)
							: jpg_prog_dc_refine(d, c, sal);
				} else {
					rc = (sah == 0) ? jpg_prog_dc_interleaved(d, scan_comp, ns, sal)
							: jpg_prog_dc_refine_scan(d, scan_comp, ns, sal);
				}
			} else {
				if (ns != 1) { jpg_free_planes(d); free(d); return NULL; }
				struct jpg_comp *c = &d->comp[scan_comp[0]];
				if (se < ss || se > 63) { jpg_free_planes(d); free(d); return NULL; }
				rc = (sah == 0) ? jpg_prog_ac_first(d, c, ss, se, sal)
						: jpg_prog_ac_refine(d, c, ss, se, sal);
			}
			if (rc < 0) { jpg_free_planes(d); free(d); return NULL; }
			scans_done++;

			if (!d->progressive) {
				result = jpg_finish(d);
				break;
			}
			/* Progressive scans end at the next marker. The bit reader
			 * stops with d->pos at the 0xFF of that marker (it rewinds
			 * any 0xFF that is not byte-stuffing), possibly leaving
			 * padding bits buffered. Discard them now so the next
			 * scan starts byte-aligned, exactly like the restart
			 * handling in jpg_restart(). */
			d->bbuf = 0;
			d->bcnt = 0;
			while (d->pos < d->len && d->src[d->pos] != 0xFF) d->pos++;
		}
	}

	if (!result && scans_done > 0 && d->ncomp > 0)
		result = jpg_finish(d);
	jpg_free_planes(d);
	free(d);
	return result;
}

#endif
