/* Freestanding integer-only WebP decoder for ManiOS BabraiBrowser.
 * Supports RIFF/WEBP containers, VP8L (lossless), VP8 (lossy RFC 6386 keyframes),
 * VP8X extended headers, ALPH alpha planes, and ANMF first-frame extraction.
 * Zero floating-point arithmetic (-march=i386 -mno-80387 safe). */
#ifndef BABRAI_WEBP_DEC_H
#define BABRAI_WEBP_DEC_H

#include "vp8_tables.h"
#include <gfx.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static uint32_t webp_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t webp_le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint8_t webp_clamp8(int v)
{
	return (v < 0) ? 0 : (v > 255 ? 255 : (uint8_t)v);
}

/* =========================================================================
 * PART 1: VP8L (Lossless WebP) Decoder
 * ========================================================================= */

struct vp8l_br {
	const uint8_t *src;
	size_t len, pos;
	uint64_t buf;
	int bits;
	bool eof;
};

static void vp8l_fill(struct vp8l_br *b, int need)
{
	while (b->bits < need && b->pos < b->len) {
		b->buf |= (uint64_t)b->src[b->pos++] << b->bits;
		b->bits += 8;
	}
}

static uint32_t vp8l_bits(struct vp8l_br *b, int n)
{
	if (n == 0) return 0;
	vp8l_fill(b, n);
	if (b->bits < n) {
		b->eof = true;
		uint32_t v = (uint32_t)b->buf;
		b->buf = 0;
		b->bits = 0;
		return v;
	}
	uint32_t v = (uint32_t)(b->buf & ((1ULL << n) - 1ULL));
	b->buf >>= n;
	b->bits -= n;
	return v;
}

#define VP8L_MAX_BITS 15

struct vp8l_huff {
	int count[VP8L_MAX_BITS + 1];
	uint16_t *sym;
	int nsym;
	uint16_t single_sym;
	bool is_single;
};

static void vp8l_huff_free(struct vp8l_huff *h)
{
	free(h->sym);
	h->sym = NULL;
}

static bool vp8l_huff_build(struct vp8l_huff *h, const uint8_t *lens, int n)
{
	memset(h, 0, sizeof(*h));
	int nonzero = 0, last_sym = 0;
	for (int i = 0; i < n; i++) {
		if (lens[i] > VP8L_MAX_BITS) return false;
		if (lens[i] > 0) {
			h->count[lens[i]]++;
			nonzero++;
			last_sym = i;
		}
	}
	if (nonzero == 0) {
		h->is_single = true;
		h->single_sym = 0;
		return true;
	}
	if (nonzero == 1) {
		h->is_single = true;
		h->single_sym = (uint16_t)last_sym;
		return true;
	}
	int offs[VP8L_MAX_BITS + 1];
	int total = 0;
	for (int l = 1; l <= VP8L_MAX_BITS; l++) {
		offs[l] = total;
		total += h->count[l];
	}
	h->sym = malloc((size_t)total * sizeof(uint16_t));
	if (!h->sym) return false;
	h->nsym = total;
	for (int i = 0; i < n; i++) {
		int l = lens[i];
		if (l > 0) h->sym[offs[l]++] = (uint16_t)i;
	}
	return true;
}

static int vp8l_huff_read(struct vp8l_br *b, const struct vp8l_huff *h)
{
	if (h->is_single) return h->single_sym;
	int code = 0, first = 0, idx = 0;
	for (int len = 1; len <= VP8L_MAX_BITS; len++) {
		vp8l_fill(b, 1);
		if (b->bits < 1) { b->eof = true; return -1; }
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

static bool vp8l_read_huff(struct vp8l_br *b, int alpha_size, struct vp8l_huff *h)
{
	memset(h, 0, sizeof(*h));
	uint32_t is_simple = vp8l_bits(b, 1);
	if (b->eof) return false;
	if (is_simple) {
		uint32_t nsym = vp8l_bits(b, 1) + 1;
		uint32_t is_first_8 = vp8l_bits(b, 1);
		uint32_t s0 = vp8l_bits(b, is_first_8 ? 8 : 1);
		if (nsym == 1) {
			if ((int)s0 >= alpha_size) return false;
			h->is_single = true;
			h->single_sym = (uint16_t)s0;
			return true;
		}
		uint32_t s1 = vp8l_bits(b, 8);
		if ((int)s0 >= alpha_size || (int)s1 >= alpha_size) return false;
		uint8_t *lens = calloc((size_t)alpha_size, 1);
		if (!lens) return false;
		lens[s0] = 1;
		lens[s1] = 1;
		bool ok = vp8l_huff_build(h, lens, alpha_size);
		free(lens);
		return ok;
	}

	static const uint8_t CL_ORD[19] = {
		17, 18, 0, 1, 2, 3, 4, 5, 16, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
	};
	int ncl = (int)vp8l_bits(b, 4) + 4;
	if (ncl > 19) return false;
	uint8_t cl_lens[19];
	memset(cl_lens, 0, sizeof(cl_lens));
	for (int i = 0; i < ncl; i++) cl_lens[CL_ORD[i]] = (uint8_t)vp8l_bits(b, 3);

	struct vp8l_huff cl_h;
	if (!vp8l_huff_build(&cl_h, cl_lens, 19)) return false;

	int max_sym = alpha_size;
	if (vp8l_bits(b, 1)) {
		int lb = 2 + 2 * (int)vp8l_bits(b, 3);
		max_sym = 2 + (int)vp8l_bits(b, lb);
		if (max_sym > alpha_size) { vp8l_huff_free(&cl_h); return false; }
	}

	uint8_t *lens = calloc((size_t)alpha_size, 1);
	if (!lens) { vp8l_huff_free(&cl_h); return false; }

	int sym = 0, prev_len = 8;
	while (sym < alpha_size) {
		if (max_sym-- == 0) break;
		int code = vp8l_huff_read(b, &cl_h);
		if (code < 0) { free(lens); vp8l_huff_free(&cl_h); return false; }
		if (code < 16) {
			lens[sym++] = (uint8_t)code;
			if (code != 0) prev_len = code;
		} else if (code == 16) {
			int rep = 3 + (int)vp8l_bits(b, 2);
			while (rep-- > 0 && sym < alpha_size) lens[sym++] = (uint8_t)prev_len;
		} else if (code == 17) {
			int rep = 3 + (int)vp8l_bits(b, 3);
			while (rep-- > 0 && sym < alpha_size) lens[sym++] = 0;
		} else if (code == 18) {
			int rep = 11 + (int)vp8l_bits(b, 7);
			while (rep-- > 0 && sym < alpha_size) lens[sym++] = 0;
		} else {
			free(lens); vp8l_huff_free(&cl_h); return false;
		}
	}
	vp8l_huff_free(&cl_h);
	bool ok = vp8l_huff_build(h, lens, alpha_size);
	free(lens);
	return ok;
}

static int vp8l_prefix_val(struct vp8l_br *b, int code)
{
	if (code < 4) return code + 1;
	int extra = (code - 2) >> 1;
	int off = (2 + (code & 1)) << extra;
	return off + (int)vp8l_bits(b, extra) + 1;
}

static int vp8l_plane_to_dist(int width, int plane_code)
{
	static const int8_t DMAP[120][2] = {
		{0,1},{1,0},{1,1},{-1,1},{0,2},{2,0},{1,2},{-1,2},{2,1},{-2,1},{2,2},{-2,2},
		{0,3},{3,0},{1,3},{-1,3},{3,1},{-3,1},{2,3},{-2,3},{3,2},{-3,2},{0,4},{4,0},
		{1,4},{-1,4},{4,1},{-4,1},{3,3},{-3,3},{2,4},{-2,4},{4,2},{-4,2},{0,5},{3,4},
		{-3,4},{4,3},{-4,3},{5,0},{1,5},{-1,5},{5,1},{-5,1},{2,5},{-2,5},{5,2},{-5,2},
		{4,4},{-4,4},{3,5},{-3,5},{5,3},{-5,3},{0,6},{6,0},{1,6},{-1,6},{6,1},{-6,1},
		{2,6},{-2,6},{6,2},{-6,2},{4,5},{-4,5},{5,4},{-5,4},{3,6},{-3,6},{6,3},{-6,3},
		{0,7},{7,0},{1,7},{-1,7},{5,5},{-5,5},{7,1},{-7,1},{4,6},{-4,6},{6,4},{-6,4},
		{2,7},{-2,7},{7,2},{-7,2},{3,7},{-3,7},{7,3},{-7,3},{5,6},{-5,6},{6,5},{-6,5},
		{8,0},{4,7},{-4,7},{7,4},{-7,4},{8,1},{8,2},{6,6},{-6,6},{8,3},{5,7},{-5,7},
		{7,5},{-7,5},{8,4},{6,7},{-6,7},{7,6},{-7,6},{8,5},{7,7},{-7,7},{8,6},{8,7}
	};
	if (plane_code > 120) return plane_code - 120;
	int dx = DMAP[plane_code - 1][0];
	int dy = DMAP[plane_code - 1][1];
	int d = dy * width + dx;
	return d < 1 ? 1 : d;
}

static uint32_t vp8l_add_px(uint32_t a, uint32_t b)
{
	uint32_t al = ((a >> 24) + (b >> 24)) & 0xFFu;
	uint32_t r  = ((a >> 16) + (b >> 16)) & 0xFFu;
	uint32_t g  = ((a >> 8)  + (b >> 8))  & 0xFFu;
	uint32_t bl = (a + b) & 0xFFu;
	return (al << 24) | (r << 16) | (g << 8) | bl;
}

static uint32_t vp8l_avg2(uint32_t a, uint32_t b)
{
	return (a & b) + (((a ^ b) & 0xFEFEFEFEu) >> 1);
}

static uint32_t vp8l_select_pred(uint32_t l, uint32_t t, uint32_t tl)
{
	int p_a = (int)((l >> 24) & 0xFF) + (int)((t >> 24) & 0xFF) - (int)((tl >> 24) & 0xFF);
	int p_r = (int)((l >> 16) & 0xFF) + (int)((t >> 16) & 0xFF) - (int)((tl >> 16) & 0xFF);
	int p_g = (int)((l >> 8)  & 0xFF) + (int)((t >> 8)  & 0xFF) - (int)((tl >> 8)  & 0xFF);
	int p_b = (int)(l & 0xFF)         + (int)(t & 0xFF)         - (int)(tl & 0xFF);
	int pl = abs(p_a - (int)((l >> 24) & 0xFF)) + abs(p_r - (int)((l >> 16) & 0xFF)) +
	         abs(p_g - (int)((l >> 8)  & 0xFF)) + abs(p_b - (int)(l & 0xFF));
	int pt = abs(p_a - (int)((t >> 24) & 0xFF)) + abs(p_r - (int)((t >> 16) & 0xFF)) +
	         abs(p_g - (int)((t >> 8)  & 0xFF)) + abs(p_b - (int)(t & 0xFF));
	return (pl < pt) ? l : t;
}

static uint32_t vp8l_clamp_full(uint32_t a, uint32_t b, uint32_t c)
{
	uint32_t out = 0;
	for (int sh = 0; sh < 32; sh += 8) {
		int v = (int)((a >> sh) & 0xFF) + (int)((b >> sh) & 0xFF) - (int)((c >> sh) & 0xFF);
		out |= (uint32_t)webp_clamp8(v) << sh;
	}
	return out;
}

static uint32_t vp8l_clamp_half(uint32_t a, uint32_t b)
{
	uint32_t out = 0;
	for (int sh = 0; sh < 32; sh += 8) {
		int av = (int)((a >> sh) & 0xFF);
		int bv = (int)((b >> sh) & 0xFF);
		int v = av + (av - bv) / 2;
		out |= (uint32_t)webp_clamp8(v) << sh;
	}
	return out;
}

static uint32_t vp8l_predict(int mode, uint32_t l, uint32_t t, uint32_t tl, uint32_t tr)
{
	switch (mode) {
	case 0:  return 0xFF000000u;
	case 1:  return l;
	case 2:  return t;
	case 3:  return tr;
	case 4:  return tl;
	case 5:  return vp8l_avg2(vp8l_avg2(l, tr), t);
	case 6:  return vp8l_avg2(l, tl);
	case 7:  return vp8l_avg2(l, t);
	case 8:  return vp8l_avg2(tl, t);
	case 9:  return vp8l_avg2(t, tr);
	case 10: return vp8l_avg2(vp8l_avg2(l, tl), vp8l_avg2(t, tr));
	case 11: return vp8l_select_pred(l, t, tl);
	case 12: return vp8l_clamp_full(l, t, tl);
	case 13: return vp8l_clamp_half(vp8l_avg2(l, t), tl);
	default: return 0xFF000000u;
	}
}

struct vp8l_group {
	struct vp8l_huff h[5]; /* 0:green+len+cc, 1:red, 2:blue, 3:alpha, 4:dist */
};

static bool vp8l_decode_image_data(struct vp8l_br *b, int w, int h, bool allow_meta, uint32_t *out)
{
	int cc_bits = 0;
	if (vp8l_bits(b, 1)) {
		cc_bits = (int)vp8l_bits(b, 4);
		if (cc_bits < 1 || cc_bits > 11) return false;
	}
	int cc_size = cc_bits ? (1 << cc_bits) : 0;

	int hbits = 0, hw = 0, hh = 0;
	uint32_t *meta = NULL;
	int ngroups = 1;
	if (allow_meta && vp8l_bits(b, 1)) {
		hbits = (int)vp8l_bits(b, 3) + 2;
		hw = (w + (1 << hbits) - 1) >> hbits;
		hh = (h + (1 << hbits) - 1) >> hbits;
		meta = calloc((size_t)hw * (size_t)hh, sizeof(uint32_t));
		if (!meta) return false;
		if (!vp8l_decode_image_data(b, hw, hh, false, meta)) {
			free(meta);
			return false;
		}
		int mx = 0;
		for (int i = 0; i < hw * hh; i++) {
			int g = (int)((meta[i] >> 8) & 0xFFFFu);
			if (g > mx) mx = g;
		}
		ngroups = mx + 1;
		if (ngroups > 4096) { free(meta); return false; }
	}

	struct vp8l_group *grps = calloc((size_t)ngroups, sizeof(*grps));
	uint32_t *cc = cc_size ? calloc((size_t)cc_size, sizeof(uint32_t)) : NULL;
	if (!grps || (cc_size && !cc)) {
		free(meta); free(grps); free(cc);
		return false;
	}

	static const int ALPHA_SZ[5] = { 256 + 24, 256, 256, 256, 40 };
	for (int g = 0; g < ngroups; g++) {
		for (int k = 0; k < 5; k++) {
			int asz = ALPHA_SZ[k] + (k == 0 ? cc_size : 0);
			if (!vp8l_read_huff(b, asz, &grps[g].h[k])) {
				for (int j = 0; j <= g; j++)
					for (int m = 0; m < 5; m++) vp8l_huff_free(&grps[j].h[m]);
				free(meta); free(grps); free(cc);
				return false;
			}
		}
	}

	int total = w * h;
	int idx = 0;
	bool ok = true;
	while (idx < total) {
		int gid = 0;
		if (meta) {
			int x = idx % w, y = idx / w;
			gid = (int)((meta[(y >> hbits) * hw + (x >> hbits)] >> 8) & 0xFFFFu);
			if (gid >= ngroups) { ok = false; break; }
		}
		const struct vp8l_group *gr = &grps[gid];
		int sym = vp8l_huff_read(b, &gr->h[0]);
		if (sym < 0) { ok = false; break; }
		if (sym < 256) {
			int r = vp8l_huff_read(b, &gr->h[1]);
			int bl = vp8l_huff_read(b, &gr->h[2]);
			int al = vp8l_huff_read(b, &gr->h[3]);
			if (r < 0 || bl < 0 || al < 0) { ok = false; break; }
			uint32_t px = ((uint32_t)al << 24) | ((uint32_t)r << 16) |
			              ((uint32_t)sym << 8) | (uint32_t)bl;
			out[idx++] = px;
			if (cc) cc[(uint32_t)(0x1e35a7bdu * px) >> (32 - cc_bits)] = px;
		} else if (sym < 256 + 24) {
			int len = vp8l_prefix_val(b, sym - 256);
			int dcode = vp8l_huff_read(b, &gr->h[4]);
			if (dcode < 0) { ok = false; break; }
			int pcode = vp8l_prefix_val(b, dcode);
			int dist = vp8l_plane_to_dist(w, pcode);
			if (dist > idx || idx + len > total) { ok = false; break; }
			for (int k = 0; k < len; k++) {
				uint32_t px = out[idx - dist];
				out[idx++] = px;
				if (cc) cc[(uint32_t)(0x1e35a7bdu * px) >> (32 - cc_bits)] = px;
			}
		} else {
			int ci = sym - (256 + 24);
			if (!cc || ci >= cc_size) { ok = false; break; }
			uint32_t px = cc[ci];
			out[idx++] = px;
			cc[(uint32_t)(0x1e35a7bdu * px) >> (32 - cc_bits)] = px;
		}
	}

	for (int g = 0; g < ngroups; g++)
		for (int k = 0; k < 5; k++) vp8l_huff_free(&grps[g].h[k]);
	free(meta);
	free(grps);
	free(cc);
	return ok;
}

struct vp8l_xform {
	int type;
	int bits;
	int w, h;
	uint32_t *data;
};

static bool vp8l_decode_raw(const uint8_t *src, size_t len, int expect_w, int expect_h,
                            bool has_header, int *out_w, int *out_h, uint32_t **out_px)
{
	struct vp8l_br b = { src, len, 0, 0, 0, false };
	int w = expect_w, h = expect_h;
	if (has_header) {
		if (len < 5 || src[0] != 0x2F) return false;
		b.pos = 1;
		w = (int)vp8l_bits(&b, 14) + 1;
		h = (int)vp8l_bits(&b, 14) + 1;
		(void)vp8l_bits(&b, 1); /* alpha_is_used */
		if (vp8l_bits(&b, 3) != 0) return false;
	}
	if (w <= 0 || h <= 0 || w > 2048 || h > 2048 || (int64_t)w * (int64_t)h > 2100000)
		return false;

	struct vp8l_xform xf[4];
	int nxf = 0;
	int cur_w = w;
	while (vp8l_bits(&b, 1)) {
		if (nxf >= 4 || b.eof) goto fail;
		struct vp8l_xform *x = &xf[nxf];
		memset(x, 0, sizeof(*x));
		x->type = (int)vp8l_bits(&b, 2);
		if (x->type == 0 || x->type == 1) {
			x->bits = (int)vp8l_bits(&b, 3) + 2;
			x->w = (cur_w + (1 << x->bits) - 1) >> x->bits;
			x->h = (h + (1 << x->bits) - 1) >> x->bits;
			x->data = calloc((size_t)x->w * (size_t)x->h, sizeof(uint32_t));
			if (!x->data || !vp8l_decode_image_data(&b, x->w, x->h, false, x->data)) {
				free(x->data);
				goto fail;
			}
		} else if (x->type == 3) {
			int csz = (int)vp8l_bits(&b, 8) + 1;
			x->w = csz;
			x->h = 1;
			x->data = calloc((size_t)csz, sizeof(uint32_t));
			if (!x->data || !vp8l_decode_image_data(&b, csz, 1, false, x->data)) {
				free(x->data);
				goto fail;
			}
			for (int i = 1; i < csz; i++) x->data[i] = vp8l_add_px(x->data[i], x->data[i - 1]);
			if (csz <= 2) x->bits = 3;
			else if (csz <= 4) x->bits = 2;
			else if (csz <= 16) x->bits = 1;
			else x->bits = 0;
			cur_w = (cur_w + (1 << x->bits) - 1) >> x->bits;
		}
		nxf++;
	}

	uint32_t *pix = calloc((size_t)w * (size_t)h, sizeof(uint32_t));
	if (!pix) goto fail;
	if (!vp8l_decode_image_data(&b, cur_w, h, true, pix)) {
		free(pix);
		goto fail;
	}

	/* Apply inverse transforms in reverse order */
	int rw = cur_w;
	for (int ti = nxf - 1; ti >= 0; ti--) {
		struct vp8l_xform *x = &xf[ti];
		if (x->type == 0) { /* Predictor */
			pix[0] = vp8l_add_px(pix[0], 0xFF000000u);
			for (int px = 1; px < rw; px++) pix[px] = vp8l_add_px(pix[px], pix[px - 1]);
			for (int py = 1; py < h; py++) {
				pix[py * rw] = vp8l_add_px(pix[py * rw], pix[(py - 1) * rw]);
				for (int px = 1; px < rw; px++) {
					int mode = (int)((x->data[(py >> x->bits) * x->w + (px >> x->bits)] >> 8) & 0x0Fu);
					uint32_t l  = pix[py * rw + px - 1];
					uint32_t t  = pix[(py - 1) * rw + px];
					uint32_t tl = pix[(py - 1) * rw + px - 1];
					uint32_t tr = (px + 1 < rw) ? pix[(py - 1) * rw + px + 1] : pix[py * rw];
					pix[py * rw + px] = vp8l_add_px(pix[py * rw + px], vp8l_predict(mode, l, t, tl, tr));
				}
			}
		} else if (x->type == 1) { /* Cross-color */
			for (int py = 0; py < h; py++) {
				for (int px = 0; px < rw; px++) {
					uint32_t m = x->data[(py >> x->bits) * x->w + (px >> x->bits)];
					int8_t g2r = (int8_t)(m & 0xFFu);
					int8_t g2b = (int8_t)((m >> 8) & 0xFFu);
					int8_t r2b = (int8_t)((m >> 16) & 0xFFu);
					uint32_t c = pix[py * rw + px];
					int8_t g = (int8_t)((c >> 8) & 0xFFu);
					uint8_t r = (uint8_t)(((c >> 16) + ((g2r * g) >> 5)) & 0xFF);
					int8_t rs = (int8_t)r;
					uint8_t bl = (uint8_t)((c + ((g2b * g) >> 5) + ((r2b * rs) >> 5)) & 0xFF);
					pix[py * rw + px] = (c & 0xFF00FF00u) | ((uint32_t)r << 16) | bl;
				}
			}
		} else if (x->type == 2) { /* Subtract-green */
			for (int i = 0; i < rw * h; i++) {
				uint32_t c = pix[i];
				uint32_t g = (c >> 8) & 0xFFu;
				uint32_t r = ((c >> 16) + g) & 0xFFu;
				uint32_t bl = (c + g) & 0xFFu;
				pix[i] = (c & 0xFF00FF00u) | (r << 16) | bl;
			}
		} else if (x->type == 3) { /* Color-indexing */
			int new_w = w;
			for (int k = 0; k < ti; k++) {
				if (xf[k].type == 3) new_w = (new_w + (1 << xf[k].bits) - 1) >> xf[k].bits;
			}
			int bits = x->bits;
			int ppb = 1 << bits;
			int mask = (1 << (8 >> bits)) - 1;
			int shift_step = 8 >> bits;
			for (int py = h - 1; py >= 0; py--) {
				for (int px = new_w - 1; px >= 0; px--) {
					uint32_t packed = pix[py * rw + (px >> bits)];
					int ci = (int)(((packed >> 8) >> ((px & (ppb - 1)) * shift_step)) & (uint32_t)mask);
					pix[py * new_w + px] = (ci < x->w) ? x->data[ci] : 0;
				}
			}
			rw = new_w;
		}
	}

	for (int i = 0; i < nxf; i++) free(xf[i].data);
	*out_w = w;
	*out_h = h;
	*out_px = pix;
	return true;

fail:
	for (int i = 0; i < nxf; i++) free(xf[i].data);
	return false;
}

static struct gfx_canvas *webp_decode_vp8l(const uint8_t *src, size_t len)
{
	int w = 0, h = 0;
	uint32_t *pix = NULL;
	if (!vp8l_decode_raw(src, len, 0, 0, true, &w, &h, &pix)) return NULL;
	struct gfx_canvas *cv = gfx_canvas_new(w, h);
	if (!cv) { free(pix); return NULL; }
	memcpy(cv->pixels, pix, (size_t)w * (size_t)h * 4);
	free(pix);
	return cv;
}

/* =========================================================================
 * PART 2: VP8 (Lossy RFC 6386 Keyframe) Decoder
 * ========================================================================= */

struct vp8_bd {
	const uint8_t *buf;
	size_t len, pos;
	uint32_t range;
	uint32_t value;
	int bit_count;
};

static void vp8_bd_init(struct vp8_bd *d, const uint8_t *buf, size_t len)
{
	d->buf = buf;
	d->len = len;
	d->pos = 0;
	d->range = 255;
	d->value = 0;
	d->bit_count = 0;
	if (len >= 2) {
		d->value = ((uint32_t)buf[0] << 8) | buf[1];
		d->pos = 2;
	} else if (len == 1) {
		d->value = (uint32_t)buf[0] << 8;
		d->pos = 1;
	}
}

static int vp8_bd_bool(struct vp8_bd *d, uint8_t prob)
{
	uint32_t split = 1u + (((d->range - 1u) * prob) >> 8);
	uint32_t big_split = split << 8;
	int bit = 0;
	if (d->value >= big_split) {
		d->range -= split;
		d->value -= big_split;
		bit = 1;
	} else {
		d->range = split;
	}
	while (d->range < 128u) {
		d->value <<= 1;
		d->range <<= 1;
		if (++d->bit_count == 8) {
			d->bit_count = 0;
			if (d->pos < d->len) d->value |= d->buf[d->pos++];
		}
	}
	return bit;
}

static int vp8_bd_lit(struct vp8_bd *d, int n)
{
	int v = 0;
	while (n--) v = (v << 1) | vp8_bd_bool(d, 128);
	return v;
}

static int vp8_bd_signed(struct vp8_bd *d, int n)
{
	int v = vp8_bd_lit(d, n);
	return vp8_bd_bool(d, 128) ? -v : v;
}

static int vp8_bd_tree(struct vp8_bd *d, const int8_t *tree, const uint8_t *probs)
{
	int i = 0;
	while ((i = tree[i + vp8_bd_bool(d, probs[i >> 1])]) > 0) {}
	return -i;
}

/* RFC 6386 §14.3 Inverse Walsh-Hadamard Transform (Y2 DC block) */
static void vp8_iwht4x4(const int16_t *in, int16_t *out)
{
	int tmp[16];
	for (int i = 0; i < 4; i++) {
		int a1 = in[i] + in[12 + i];
		int b1 = in[4 + i] + in[8 + i];
		int c1 = in[4 + i] - in[8 + i];
		int d1 = in[i] - in[12 + i];
		tmp[i]      = a1 + b1;
		tmp[4 + i]  = c1 + d1;
		tmp[8 + i]  = a1 - b1;
		tmp[12 + i] = d1 - c1;
	}
	for (int i = 0; i < 4; i++) {
		int r = i * 4;
		int a1 = tmp[r] + tmp[r + 3];
		int b1 = tmp[r + 1] + tmp[r + 2];
		int c1 = tmp[r + 1] - tmp[r + 2];
		int d1 = tmp[r] - tmp[r + 3];
		out[r]     = (int16_t)((a1 + b1 + 3) >> 3);
		out[r + 1] = (int16_t)((c1 + d1 + 3) >> 3);
		out[r + 2] = (int16_t)((a1 - b1 + 3) >> 3);
		out[r + 3] = (int16_t)((d1 - c1 + 3) >> 3);
	}
}

/* RFC 6386 §14.3 Exact Integer 4x4 Inverse DCT added onto dst[stride] */
static void vp8_idct4x4_add(const int16_t *in, uint8_t *dst, int stride)
{
	const int c1 = 20091, c2 = 35468;
	int tmp[16];
	for (int i = 0; i < 4; i++) {
		int i0 = in[i], i1 = in[4 + i], i2 = in[8 + i], i3 = in[12 + i];
		int a1 = i0 + i2;
		int b1 = i0 - i2;
		int t1 = (i1 * c2) >> 16;
		int t2 = i3 + ((i3 * c1) >> 16);
		int c  = t1 - t2;
		t1 = i1 + ((i1 * c1) >> 16);
		t2 = (i3 * c2) >> 16;
		int d  = t1 + t2;
		tmp[i]      = a1 + d;
		tmp[12 + i] = a1 - d;
		tmp[4 + i]  = b1 + c;
		tmp[8 + i]  = b1 - c;
	}
	for (int i = 0; i < 4; i++) {
		int r = i * 4;
		int a1 = tmp[r] + tmp[r + 2];
		int b1 = tmp[r] - tmp[r + 2];
		int t1 = (tmp[r + 1] * c2) >> 16;
		int t2 = tmp[r + 3] + ((tmp[r + 3] * c1) >> 16);
		int c  = t1 - t2;
		t1 = tmp[r + 1] + ((tmp[r + 1] * c1) >> 16);
		t2 = (tmp[r + 3] * c2) >> 16;
		int d  = t1 + t2;
		uint8_t *row = dst + i * stride;
		row[0] = webp_clamp8((int)row[0] + ((a1 + d + 4) >> 3));
		row[3] = webp_clamp8((int)row[3] + ((a1 - d + 4) >> 3));
		row[1] = webp_clamp8((int)row[1] + ((b1 + c + 4) >> 3));
		row[2] = webp_clamp8((int)row[2] + ((b1 - c + 4) >> 3));
	}
}

/* Intra prediction helpers (16x16 Y and 8x8 UV) */
static void vp8_pred_nxn(uint8_t *dst, int stride, int n, int mode, bool has_top, bool has_left)
{
	if (mode == 0) { /* DC_PRED */
		int sum = 0, cnt = 0;
		if (has_top) { for (int x = 0; x < n; x++) sum += dst[-stride + x]; cnt += n; }
		if (has_left) { for (int y = 0; y < n; y++) sum += dst[y * stride - 1]; cnt += n; }
		uint8_t dc = cnt ? (uint8_t)((sum + (cnt >> 1)) / cnt) : 128;
		for (int y = 0; y < n; y++) memset(dst + y * stride, dc, (size_t)n);
	} else if (mode == 1) { /* V_PRED */
		for (int y = 0; y < n; y++) {
			for (int x = 0; x < n; x++) dst[y * stride + x] = has_top ? dst[-stride + x] : 127;
		}
	} else if (mode == 2) { /* H_PRED */
		for (int y = 0; y < n; y++) {
			uint8_t lv = has_left ? dst[y * stride - 1] : 129;
			memset(dst + y * stride, lv, (size_t)n);
		}
	} else { /* TM_PRED */
		int tl = (has_top && has_left) ? dst[-stride - 1] : (has_top ? 129 : 127);
		for (int y = 0; y < n; y++) {
			int lv = has_left ? dst[y * stride - 1] : 129;
			for (int x = 0; x < n; x++) {
				int tv = has_top ? dst[-stride + x] : 127;
				dst[y * stride + x] = webp_clamp8(lv + tv - tl);
			}
		}
	}
}

static uint8_t vp8_avg3(int a, int b, int c) { return (uint8_t)((a + 2 * b + c + 2) >> 2); }
static uint8_t vp8_avg2(int a, int b) { return (uint8_t)((a + b + 1) >> 1); }

/* All 10 RFC 6386 4x4 B_PRED intra predictors */
static void vp8_pred_4x4(uint8_t *dst, int stride, int mode, const uint8_t top8[8],
                         const uint8_t left4[4], uint8_t tl)
{
	int A[9];
	A[0] = tl;
	for (int i = 0; i < 8; i++) A[1 + i] = top8[i];
	int L[4] = { left4[0], left4[1], left4[2], left4[3] };
	uint8_t e[9];

	switch (mode) {
	case 0: { /* B_DC_PRED */
		int s = A[1] + A[2] + A[3] + A[4] + L[0] + L[1] + L[2] + L[3];
		uint8_t dc = (uint8_t)((s + 4) >> 3);
		for (int y = 0; y < 4; y++) memset(dst + y * stride, dc, 4);
		break;
	}
	case 1: /* B_TM_PRED */
		for (int y = 0; y < 4; y++)
			for (int x = 0; x < 4; x++)
				dst[y * stride + x] = webp_clamp8(L[y] + A[1 + x] - A[0]);
		break;
	case 2: /* B_VE_PRED */
		for (int x = 0; x < 4; x++) e[x] = vp8_avg3(A[x], A[x + 1], A[x + 2]);
		for (int y = 0; y < 4; y++) memcpy(dst + y * stride, e, 4);
		break;
	case 3: /* B_HE_PRED */
		e[0] = vp8_avg3(A[0], L[0], L[1]);
		e[1] = vp8_avg3(L[0], L[1], L[2]);
		e[2] = vp8_avg3(L[1], L[2], L[3]);
		e[3] = vp8_avg3(L[2], L[3], L[3]);
		for (int y = 0; y < 4; y++) memset(dst + y * stride, e[y], 4);
		break;
	case 4: /* B_LD_PRED */
		for (int i = 0; i < 6; i++) e[i] = vp8_avg3(A[1 + i], A[2 + i], A[3 + i]);
		e[6] = vp8_avg3(A[7], A[8], A[8]);
		for (int y = 0; y < 4; y++)
			for (int x = 0; x < 4; x++) dst[y * stride + x] = e[x + y];
		break;
	case 5: /* B_RD_PRED */
		e[0] = vp8_avg3(L[3], L[2], L[1]);
		e[1] = vp8_avg3(L[2], L[1], L[0]);
		e[2] = vp8_avg3(L[1], L[0], A[0]);
		e[3] = vp8_avg3(L[0], A[0], A[1]);
		e[4] = vp8_avg3(A[0], A[1], A[2]);
		e[5] = vp8_avg3(A[1], A[2], A[3]);
		e[6] = vp8_avg3(A[2], A[3], A[4]);
		for (int y = 0; y < 4; y++)
			for (int x = 0; x < 4; x++) dst[y * stride + x] = e[3 + x - y];
		break;
	case 6: { /* B_VR_PRED */
		uint8_t v[10];
		v[0] = vp8_avg3(L[2], L[1], L[0]);
		v[1] = vp8_avg3(L[1], L[0], A[0]);
		v[2] = vp8_avg3(L[0], A[0], A[1]);
		v[3] = vp8_avg2(A[0], A[1]);
		v[4] = vp8_avg2(A[1], A[2]);
		v[5] = vp8_avg2(A[2], A[3]);
		v[6] = vp8_avg2(A[3], A[4]);
		v[7] = vp8_avg3(A[0], A[1], A[2]);
		v[8] = vp8_avg3(A[1], A[2], A[3]);
		v[9] = vp8_avg3(A[2], A[3], A[4]);
		dst[0] = v[3]; dst[1] = v[4]; dst[2] = v[5]; dst[3] = v[6];
		dst[stride + 0] = v[2]; dst[stride + 1] = v[7]; dst[stride + 2] = v[8]; dst[stride + 3] = v[9];
		dst[2 * stride + 0] = v[1]; dst[2 * stride + 1] = v[3]; dst[2 * stride + 2] = v[4]; dst[2 * stride + 3] = v[5];
		dst[3 * stride + 0] = v[0]; dst[3 * stride + 1] = v[2]; dst[3 * stride + 2] = v[7]; dst[3 * stride + 3] = v[8];
		break;
	}
	case 7: { /* B_VL_PRED */
		uint8_t t2[5], t3[5];
		for (int i = 0; i < 5; i++) {
			t2[i] = vp8_avg2(A[1 + i], A[2 + i]);
			t3[i] = vp8_avg3(A[1 + i], A[2 + i], A[3 + i]);
		}
		dst[0] = t2[0]; dst[1] = t2[1]; dst[2] = t2[2]; dst[3] = t2[3];
		dst[stride + 0] = t3[0]; dst[stride + 1] = t3[1]; dst[stride + 2] = t3[2]; dst[stride + 3] = t3[3];
		dst[2 * stride + 0] = t2[1]; dst[2 * stride + 1] = t2[2]; dst[2 * stride + 2] = t2[3]; dst[2 * stride + 3] = t2[4];
		dst[3 * stride + 0] = t3[1]; dst[3 * stride + 1] = t3[2]; dst[3 * stride + 2] = t3[3]; dst[3 * stride + 3] = t3[4];
		break;
	}
	case 8: { /* B_HD_PRED */
		uint8_t h2[4], h3[6];
		h2[0] = vp8_avg2(L[0], A[0]);
		h2[1] = vp8_avg2(L[1], L[0]);
		h2[2] = vp8_avg2(L[2], L[1]);
		h2[3] = vp8_avg2(L[3], L[2]);
		h3[0] = vp8_avg3(L[0], A[0], A[1]);
		h3[1] = vp8_avg3(A[0], A[1], A[2]);
		h3[2] = vp8_avg3(A[1], A[2], A[3]);
		h3[3] = vp8_avg3(L[1], L[0], A[0]);
		h3[4] = vp8_avg3(L[2], L[1], L[0]);
		h3[5] = vp8_avg3(L[3], L[2], L[1]);
		dst[0] = h2[0]; dst[1] = h3[0]; dst[2] = h3[1]; dst[3] = h3[2];
		dst[stride + 0] = h2[1]; dst[stride + 1] = h3[3]; dst[stride + 2] = h2[0]; dst[stride + 3] = h3[0];
		dst[2 * stride + 0] = h2[2]; dst[2 * stride + 1] = h3[4]; dst[2 * stride + 2] = h2[1]; dst[2 * stride + 3] = h3[3];
		dst[3 * stride + 0] = h2[3]; dst[3 * stride + 1] = h3[5]; dst[3 * stride + 2] = h2[2]; dst[3 * stride + 3] = h3[4];
		break;
	}
	default: { /* B_HU_PRED */
		uint8_t u0 = vp8_avg2(L[0], L[1]), u1 = vp8_avg3(L[0], L[1], L[2]);
		uint8_t u2 = vp8_avg2(L[1], L[2]), u3 = vp8_avg3(L[1], L[2], L[3]);
		uint8_t u4 = vp8_avg2(L[2], L[3]), u5 = vp8_avg3(L[2], L[3], L[3]);
		uint8_t u6 = (uint8_t)L[3];
		dst[0] = u0; dst[1] = u1; dst[2] = u2; dst[3] = u3;
		dst[stride + 0] = u2; dst[stride + 1] = u3; dst[stride + 2] = u4; dst[stride + 3] = u5;
		dst[2 * stride + 0] = u4; dst[2 * stride + 1] = u5; dst[2 * stride + 2] = u6; dst[2 * stride + 3] = u6;
		dst[3 * stride + 0] = u6; dst[3 * stride + 1] = u6; dst[3 * stride + 2] = u6; dst[3 * stride + 3] = u6;
		break;
	}
	}
}

static int vp8_decode_block(struct vp8_bd *d, const uint8_t probs[4 * 8 * 3 * 11],
                            int plane, int first, int ctx, int dq_dc, int dq_ac, int16_t out[16])
{
	static const uint8_t BANDS[17] = { 0, 1, 2, 3, 6, 4, 5, 6, 6, 6, 6, 6, 6, 6, 6, 7, 7 };
	static const uint8_t ZIGZAG[16] = { 0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15 };
	static const uint8_t CAT1[] = { 159, 0 };
	static const uint8_t CAT2[] = { 165, 145, 0 };
	static const uint8_t CAT3[] = { 173, 148, 140, 0 };
	static const uint8_t CAT4[] = { 176, 155, 140, 135, 0 };
	static const uint8_t CAT5[] = { 180, 157, 141, 134, 130, 0 };
	static const uint8_t CAT6[] = { 254, 254, 243, 230, 196, 177, 153, 140, 133, 130, 129, 0 };
	static const uint8_t *const CATS[6] = { CAT1, CAT2, CAT3, CAT4, CAT5, CAT6 };
	static const int CAT_BASE[6] = { 5, 7, 11, 19, 35, 67 };

	memset(out, 0, 16 * sizeof(int16_t));
	int has_nz = 0;
	int i = first;
	int skip_eob = 0;
	while (i < 16) {
		const uint8_t *pr = probs + ((plane * 8 + BANDS[i]) * 3 + ctx) * 11;
		if (!skip_eob && !vp8_bd_bool(d, pr[0])) break; /* EOB */
		if (!vp8_bd_bool(d, pr[1])) { /* ZERO */
			ctx = 0;
			skip_eob = 1;
			i++;
			continue;
		}
		skip_eob = 0;
		int val;
		if (!vp8_bd_bool(d, pr[2])) {
			val = 1;
			ctx = 1;
		} else {
			ctx = 2;
			if (!vp8_bd_bool(d, pr[3])) {
				if (!vp8_bd_bool(d, pr[4])) {
					val = 2;
				} else {
					val = 3 + vp8_bd_bool(d, pr[5]);
				}
			} else {
				int cat;
				if (!vp8_bd_bool(d, pr[6])) {
					cat = vp8_bd_bool(d, pr[7]) ? 1 : 0;
				} else {
					if (!vp8_bd_bool(d, pr[8])) cat = 2 + vp8_bd_bool(d, pr[9]);
					else cat = 4 + vp8_bd_bool(d, pr[10]);
				}
				int extra = 0;
				for (const uint8_t *cp = CATS[cat]; *cp; cp++)
					extra = (extra << 1) | vp8_bd_bool(d, *cp);
				val = CAT_BASE[cat] + extra;
			}
		}
		if (vp8_bd_bool(d, 128)) val = -val;
		int zz = ZIGZAG[i];
		out[zz] = (int16_t)(val * (zz == 0 ? dq_dc : dq_ac));
		has_nz = 1;
		i++;
	}
	return has_nz;
}

static struct gfx_canvas *webp_decode_vp8(const uint8_t *src, size_t len, const uint8_t *alpha_plane)
{
	if (!src || len < 10) return NULL;
	uint32_t tag = (uint32_t)src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16);
	if (tag & 1u) return NULL; /* must be keyframe */
	uint32_t part0_sz = tag >> 5;
	if (src[3] != 0x9D || src[4] != 0x01 || src[5] != 0x2A) return NULL;
	int w = (int)(webp_le16(src + 6) & 0x3FFFu);
	int h = (int)(webp_le16(src + 8) & 0x3FFFu);
	if (w <= 0 || h <= 0 || w > 2048 || h > 2048 || (int64_t)w * (int64_t)h > 2100000)
		return NULL;
	if (10u + part0_sz > len) return NULL;

	struct vp8_bd bd0;
	vp8_bd_init(&bd0, src + 10, part0_sz);

	/* Frame header: colorspace & clamping */
	(void)vp8_bd_bool(&bd0, 128);
	(void)vp8_bd_bool(&bd0, 128);

	/* Segmentation */
	int seg_enabled = vp8_bd_bool(&bd0, 128);
	int seg_upd_map = 0;
	int seg_abs = 0;
	int seg_q[4] = { 0, 0, 0, 0 };
	uint8_t seg_probs[3] = { 255, 255, 255 };
	if (seg_enabled) {
		seg_upd_map = vp8_bd_bool(&bd0, 128);
		int upd_data = vp8_bd_bool(&bd0, 128);
		if (upd_data) {
			seg_abs = vp8_bd_bool(&bd0, 128);
			for (int i = 0; i < 4; i++)
				if (vp8_bd_bool(&bd0, 128)) seg_q[i] = vp8_bd_signed(&bd0, 7);
			for (int i = 0; i < 4; i++)
				if (vp8_bd_bool(&bd0, 128)) (void)vp8_bd_signed(&bd0, 6);
		}
		if (seg_upd_map) {
			for (int i = 0; i < 3; i++)
				seg_probs[i] = vp8_bd_bool(&bd0, 128) ? (uint8_t)vp8_bd_lit(&bd0, 8) : 255;
		}
	}

	/* Loop filter header (skip values) */
	(void)vp8_bd_bool(&bd0, 128);
	(void)vp8_bd_lit(&bd0, 6);
	(void)vp8_bd_lit(&bd0, 3);
	if (vp8_bd_bool(&bd0, 128)) {
		if (vp8_bd_bool(&bd0, 128)) {
			for (int i = 0; i < 4; i++)
				if (vp8_bd_bool(&bd0, 128)) (void)vp8_bd_signed(&bd0, 6);
			for (int i = 0; i < 4; i++)
				if (vp8_bd_bool(&bd0, 128)) (void)vp8_bd_signed(&bd0, 6);
		}
	}

	/* Token partitions */
	int nparts = 1 << vp8_bd_lit(&bd0, 2);
	struct vp8_bd parts[8];
	size_t p_off = 10u + part0_sz;
	size_t p_sizes[8];
	if (nparts > 1) {
		if (p_off + (size_t)(nparts - 1) * 3u > len) return NULL;
		for (int i = 0; i < nparts - 1; i++) {
			p_sizes[i] = (size_t)src[p_off] | ((size_t)src[p_off + 1] << 8) | ((size_t)src[p_off + 2] << 16);
			p_off += 3;
		}
	}
	for (int i = 0; i < nparts; i++) {
		size_t sz = (i < nparts - 1) ? p_sizes[i] : (p_off <= len ? len - p_off : 0);
		if (p_off + sz > len) return NULL;
		vp8_bd_init(&parts[i], src + p_off, sz);
		p_off += sz;
	}

	/* Dequantization indices */
	int base_qi = vp8_bd_lit(&bd0, 7);
	int d_y1_dc = vp8_bd_bool(&bd0, 128) ? vp8_bd_signed(&bd0, 4) : 0;
	int d_y2_dc = vp8_bd_bool(&bd0, 128) ? vp8_bd_signed(&bd0, 4) : 0;
	int d_y2_ac = vp8_bd_bool(&bd0, 128) ? vp8_bd_signed(&bd0, 4) : 0;
	int d_uv_dc = vp8_bd_bool(&bd0, 128) ? vp8_bd_signed(&bd0, 4) : 0;
	int d_uv_ac = vp8_bd_bool(&bd0, 128) ? vp8_bd_signed(&bd0, 4) : 0;

	/* Refresh entropy probs */
	(void)vp8_bd_bool(&bd0, 128);

	/* Coefficient probability updates */
	uint8_t *cprobs = malloc(4 * 8 * 3 * 11);
	if (!cprobs) return NULL;
	memcpy(cprobs, vp8_default_coeff_probs, 4 * 8 * 3 * 11);
	for (int i = 0; i < 4 * 8 * 3 * 11; i++) {
		if (vp8_bd_bool(&bd0, vp8_coeff_update_probs[i]))
			cprobs[i] = (uint8_t)vp8_bd_lit(&bd0, 8);
	}

	int mb_no_skip = vp8_bd_bool(&bd0, 128);
	uint8_t skip_prob = mb_no_skip ? (uint8_t)vp8_bd_lit(&bd0, 8) : 0;

	int mb_w = (w + 15) >> 4;
	int mb_h = (h + 15) >> 4;
	int y_stride = mb_w * 16 + 8; /* +8 extra right/left guard */
	int uv_stride = mb_w * 8 + 8;

	uint8_t *y_buf = malloc((size_t)(mb_h * 16 + 2) * (size_t)y_stride);
	uint8_t *u_buf = malloc((size_t)(mb_h * 8 + 2) * (size_t)uv_stride);
	uint8_t *v_buf = malloc((size_t)(mb_h * 8 + 2) * (size_t)uv_stride);
	uint8_t *above_bmode = malloc((size_t)mb_w * 4);
	uint8_t *above_nz = calloc((size_t)mb_w, 9); /* 0:Y2, 1..4:Y, 5..6:U, 7..8:V */
	if (!y_buf || !u_buf || !v_buf || !above_bmode || !above_nz) {
		free(cprobs); free(y_buf); free(u_buf); free(v_buf); free(above_bmode); free(above_nz);
		return NULL;
	}
	memset(y_buf, 127, (size_t)(mb_h * 16 + 2) * (size_t)y_stride);
	memset(u_buf, 127, (size_t)(mb_h * 8 + 2) * (size_t)uv_stride);
	memset(v_buf, 127, (size_t)(mb_h * 8 + 2) * (size_t)uv_stride);
	memset(above_bmode, 0, (size_t)mb_w * 4);

	static const int8_t KF_YMODE_TREE[8] = { -4, 2, 4, 6, -0, -1, -2, -3 };
	static const uint8_t KF_YMODE_PROB[4] = { 145, 156, 163, 128 };
	static const int8_t UV_MODE_TREE[6] = { -0, 2, -1, 4, -2, -3 };
	static const uint8_t KF_UV_PROB[3] = { 142, 114, 183 };
	static const int8_t BMODE_TREE[18] = { -0, 2, -1, 4, -2, 6, 8, 12, -3, 10, -5, -6, -4, 14, -7, 16, -8, -9 };
	static const int8_t SEG_TREE[6] = { 2, 4, -0, -1, -2, -3 };

	for (int my = 0; my < mb_h; my++) {
		struct vp8_bd *td = &parts[my & (nparts - 1)];
		uint8_t left_bmode[4] = { 0, 0, 0, 0 };
		uint8_t left_nz[9] = { 0, 0, 0, 0, 0, 0, 0, 0, 0 };
		for (int mx = 0; mx < mb_w; mx++) {
			int seg = 0;
			if (seg_enabled && seg_upd_map) seg = vp8_bd_tree(&bd0, SEG_TREE, seg_probs);
			int qi = seg_enabled ? (seg_abs ? seg_q[seg] : base_qi + seg_q[seg]) : base_qi;
			#define VP8_CLQ(x) ((x) < 0 ? 0 : ((x) > 127 ? 127 : (x)))
			int y1_dc = vp8_dc_qlookup[VP8_CLQ(qi + d_y1_dc)];
			int y1_ac = vp8_ac_qlookup[VP8_CLQ(qi)];
			int y2_dc = vp8_dc_qlookup[VP8_CLQ(qi + d_y2_dc)] * 2;
			int y2_ac = (vp8_ac_qlookup[VP8_CLQ(qi + d_y2_ac)] * 155) / 100;
			if (y2_ac < 8) y2_ac = 8;
			int uv_dc = vp8_dc_qlookup[VP8_CLQ(qi + d_uv_dc)];
			if (uv_dc > 132) uv_dc = 132;
			int uv_ac = vp8_ac_qlookup[VP8_CLQ(qi + d_uv_ac)];
			#undef VP8_CLQ

			int skip = mb_no_skip ? vp8_bd_bool(&bd0, skip_prob) : 0;
			int ymode = vp8_bd_tree(&bd0, KF_YMODE_TREE, KF_YMODE_PROB);
			uint8_t bmodes[16];
			if (ymode == 4) { /* B_PRED */
				for (int by = 0; by < 4; by++) {
					for (int bx = 0; bx < 4; bx++) {
						int ab = (by == 0) ? above_bmode[mx * 4 + bx] : bmodes[(by - 1) * 4 + bx];
						int lf = (bx == 0) ? left_bmode[by] : bmodes[by * 4 + bx - 1];
						bmodes[by * 4 + bx] = (uint8_t)vp8_bd_tree(&bd0, BMODE_TREE,
						                                           vp8_kf_bmode_prob + (ab * 10 + lf) * 9);
					}
				}
				for (int i = 0; i < 4; i++) {
					above_bmode[mx * 4 + i] = bmodes[12 + i];
					left_bmode[i] = bmodes[i * 4 + 3];
				}
			} else {
				static const uint8_t Y2B[4] = { 0, 2, 3, 1 };
				uint8_t bm = Y2B[ymode];
				for (int i = 0; i < 4; i++) {
					above_bmode[mx * 4 + i] = bm;
					left_bmode[i] = bm;
				}
			}
			int uvmode = vp8_bd_tree(&bd0, UV_MODE_TREE, KF_UV_PROB);

			uint8_t *ym = y_buf + (my * 16 + 1) * y_stride + mx * 16 + 1;
			uint8_t *um = u_buf + (my * 8 + 1) * uv_stride + mx * 8 + 1;
			uint8_t *vm = v_buf + (my * 8 + 1) * uv_stride + mx * 8 + 1;
			uint8_t *anz = above_nz + mx * 9;

			if (ymode != 4) {
				vp8_pred_nxn(ym, y_stride, 16, ymode, my > 0, mx > 0);
				int16_t y2_in[16], y2_dc_blk[16];
				memset(y2_dc_blk, 0, sizeof(y2_dc_blk));
				if (!skip) {
					int nz2 = vp8_decode_block(td, cprobs, 1, 0, anz[0] + left_nz[0], y2_dc, y2_ac, y2_in);
					anz[0] = left_nz[0] = (uint8_t)nz2;
					if (nz2) vp8_iwht4x4(y2_in, y2_dc_blk);
					for (int by = 0; by < 4; by++) {
						for (int bx = 0; bx < 4; bx++) {
							int16_t blk[16];
							int nz = vp8_decode_block(td, cprobs, 0, 1, anz[1 + bx] + left_nz[1 + by],
							                          y1_dc, y1_ac, blk);
							anz[1 + bx] = left_nz[1 + by] = (uint8_t)nz;
							blk[0] = y2_dc_blk[by * 4 + bx];
							if (nz || blk[0])
								vp8_idct4x4_add(blk, ym + by * 4 * y_stride + bx * 4, y_stride);
						}
					}
				} else {
					anz[0] = left_nz[0] = 0;
					for (int i = 0; i < 4; i++) anz[1 + i] = left_nz[1 + i] = 0;
				}
			} else {
				/* B_PRED: predict + reconstruct each 4x4 block sequentially */
				for (int by = 0; by < 4; by++) {
					for (int bx = 0; bx < 4; bx++) {
						uint8_t *bdst = ym + by * 4 * y_stride + bx * 4;
						uint8_t top8[8], left4[4];
						bool has_t = (my > 0 || by > 0);
						bool has_l = (mx > 0 || bx > 0);
						uint8_t tl = (has_t && has_l) ? bdst[-y_stride - 1]
						           : (has_t ? 129 : 127);
						for (int k = 0; k < 4; k++) {
							top8[k] = has_t ? bdst[-y_stride + k] : 127;
							left4[k] = has_l ? bdst[k * y_stride - 1] : 129;
						}
						if (by == 0 && bx == 3 && my > 0 && mx + 1 < mb_w) {
							for (int k = 0; k < 4; k++) top8[4 + k] = bdst[-y_stride + 4 + k];
						} else if (bx < 3 && has_t) {
							for (int k = 0; k < 4; k++) top8[4 + k] = bdst[-y_stride + 4 + k];
						} else {
							uint8_t tr = (by > 0 && bx == 3 && my > 0)
							           ? ((mx + 1 < mb_w) ? ym[-y_stride + 16] : ym[-y_stride + 15])
							           : top8[3];
							for (int k = 0; k < 4; k++) top8[4 + k] = tr;
						}
						vp8_pred_4x4(bdst, y_stride, bmodes[by * 4 + bx], top8, left4, tl);
						if (!skip) {
							int16_t blk[16];
							int nz = vp8_decode_block(td, cprobs, 3, 0, anz[1 + bx] + left_nz[1 + by],
							                          y1_dc, y1_ac, blk);
							anz[1 + bx] = left_nz[1 + by] = (uint8_t)nz;
							if (nz) vp8_idct4x4_add(blk, bdst, y_stride);
						} else {
							anz[1 + bx] = left_nz[1 + by] = 0;
						}
					}
				}
			}

			/* Chroma U & V (8x8 each) */
			vp8_pred_nxn(um, uv_stride, 8, uvmode, my > 0, mx > 0);
			vp8_pred_nxn(vm, uv_stride, 8, uvmode, my > 0, mx > 0);
			if (!skip) {
				for (int by = 0; by < 2; by++) {
					for (int bx = 0; bx < 2; bx++) {
						int16_t blk[16];
						int nz = vp8_decode_block(td, cprobs, 2, 0, anz[5 + bx] + left_nz[5 + by],
						                          uv_dc, uv_ac, blk);
						anz[5 + bx] = left_nz[5 + by] = (uint8_t)nz;
						if (nz) vp8_idct4x4_add(blk, um + by * 4 * uv_stride + bx * 4, uv_stride);
					}
				}
				for (int by = 0; by < 2; by++) {
					for (int bx = 0; bx < 2; bx++) {
						int16_t blk[16];
						int nz = vp8_decode_block(td, cprobs, 2, 0, anz[7 + bx] + left_nz[7 + by],
						                          uv_dc, uv_ac, blk);
						anz[7 + bx] = left_nz[7 + by] = (uint8_t)nz;
						if (nz) vp8_idct4x4_add(blk, vm + by * 4 * uv_stride + bx * 4, uv_stride);
					}
				}
			} else {
				anz[5] = anz[6] = anz[7] = anz[8] = 0;
				left_nz[5] = left_nz[6] = left_nz[7] = left_nz[8] = 0;
			}
		}
	}

	struct gfx_canvas *cv = gfx_canvas_new(w, h);
	if (cv) {
		int uv_w = (w + 1) >> 1;
		int uv_h = (h + 1) >> 1;
		for (int py = 0; py < h; py++) {
			const uint8_t *yr = y_buf + (py + 1) * y_stride + 1;
			int uy0 = py >> 1;
			int uy1 = (py & 1) ? ((uy0 + 1 < uv_h) ? uy0 + 1 : uy0) : ((uy0 > 0) ? uy0 - 1 : 0);
			const uint8_t *ur0 = u_buf + (uy0 + 1) * uv_stride + 1;
			const uint8_t *ur1 = u_buf + (uy1 + 1) * uv_stride + 1;
			const uint8_t *vr0 = v_buf + (uy0 + 1) * uv_stride + 1;
			const uint8_t *vr1 = v_buf + (uy1 + 1) * uv_stride + 1;
			uint32_t *dst = cv->pixels + (size_t)py * (size_t)w;
			for (int px = 0; px < w; px++) {
				int ux0 = px >> 1;
				int ux1 = (px & 1) ? ((ux0 + 1 < uv_w) ? ux0 + 1 : ux0) : ((ux0 > 0) ? ux0 - 1 : 0);
				int u_val = (9 * ur0[ux0] + 3 * ur0[ux1] + 3 * ur1[ux0] + ur1[ux1] + 8) >> 4;
				int v_val = (9 * vr0[ux0] + 3 * vr0[ux1] + 3 * vr1[ux0] + vr1[ux1] + 8) >> 4;
				int Y = (int)yr[px] - 16;
				int U = u_val - 128;
				int V = v_val - 128;
				int c = 298 * Y + 128;
				uint8_t R = webp_clamp8((c + 409 * V) >> 8);
				uint8_t G = webp_clamp8((c - 100 * U - 208 * V) >> 8);
				uint8_t B = webp_clamp8((c + 516 * U) >> 8);
				uint8_t A = alpha_plane ? alpha_plane[(size_t)py * (size_t)w + (size_t)px] : 255;
				dst[px] = GFX_RGBA(R, G, B, A);
			}
		}
	}

	free(cprobs);
	free(y_buf);
	free(u_buf);
	free(v_buf);
	free(above_bmode);
	free(above_nz);
	return cv;
}

/* =========================================================================
 * PART 3: RIFF / WEBP / VP8X / ALPH / ANMF Container
 * ========================================================================= */

static uint8_t *webp_decode_alph(const uint8_t *data, size_t len, int w, int h)
{
	if (!data || len < 1 || w <= 0 || h <= 0) return NULL;
	uint8_t hdr = data[0];
	int comp = hdr & 3;
	int filt = (hdr >> 2) & 3;
	size_t n = (size_t)w * (size_t)h;
	uint8_t *alpha = NULL;

	if (comp == 0) {
		if (len - 1 < n) return NULL;
		alpha = malloc(n);
		if (!alpha) return NULL;
		memcpy(alpha, data + 1, n);
	} else if (comp == 1) {
		int dw = 0, dh = 0;
		uint32_t *px = NULL;
		if (!vp8l_decode_raw(data + 1, len - 1, w, h, false, &dw, &dh, &px)) return NULL;
		alpha = malloc(n);
		if (!alpha) { free(px); return NULL; }
		for (size_t i = 0; i < n; i++) alpha[i] = (uint8_t)((px[i] >> 8) & 0xFFu);
		free(px);
	} else {
		return NULL;
	}

	if (filt == 1) { /* Horizontal */
		for (int y = 0; y < h; y++) {
			if (y > 0) alpha[y * w] = (uint8_t)(alpha[y * w] + alpha[(y - 1) * w]);
			for (int x = 1; x < w; x++)
				alpha[y * w + x] = (uint8_t)(alpha[y * w + x] + alpha[y * w + x - 1]);
		}
	} else if (filt == 2) { /* Vertical */
		for (int x = 1; x < w; x++) alpha[x] = (uint8_t)(alpha[x] + alpha[x - 1]);
		for (int y = 1; y < h; y++)
			for (int x = 0; x < w; x++)
				alpha[y * w + x] = (uint8_t)(alpha[y * w + x] + alpha[(y - 1) * w + x]);
	} else if (filt == 3) { /* Gradient */
		for (int x = 1; x < w; x++) alpha[x] = (uint8_t)(alpha[x] + alpha[x - 1]);
		for (int y = 1; y < h; y++) {
			alpha[y * w] = (uint8_t)(alpha[y * w] + alpha[(y - 1) * w]);
			for (int x = 1; x < w; x++) {
				int p = (int)alpha[y * w + x - 1] + (int)alpha[(y - 1) * w + x] - (int)alpha[(y - 1) * w + x - 1];
				alpha[y * w + x] = (uint8_t)(alpha[y * w + x] + webp_clamp8(p));
			}
		}
	}
	return alpha;
}

static struct gfx_canvas *webp_decode_chunks(const uint8_t *data, size_t len, int vp8x_w, int vp8x_h)
{
	const uint8_t *alph_ptr = NULL;
	size_t alph_len = 0;
	size_t pos = 0;
	while (pos + 8 <= len) {
		const uint8_t *cc = data + pos;
		uint32_t csz = webp_le32(data + pos + 4);
		pos += 8;
		if (pos + csz > len) break;
		if (memcmp(cc, "VP8X", 4) == 0 && csz >= 10) {
			vp8x_w = 1 + ((int)data[pos + 4] | ((int)data[pos + 5] << 8) | ((int)data[pos + 6] << 16));
			vp8x_h = 1 + ((int)data[pos + 7] | ((int)data[pos + 8] << 8) | ((int)data[pos + 9] << 16));
		} else if (memcmp(cc, "ALPH", 4) == 0) {
			alph_ptr = data + pos;
			alph_len = csz;
		} else if (memcmp(cc, "VP8L", 4) == 0) {
			return webp_decode_vp8l(data + pos, csz);
		} else if (memcmp(cc, "VP8 ", 4) == 0) {
			uint8_t *ap = NULL;
			if (alph_ptr && vp8x_w > 0 && vp8x_h > 0)
				ap = webp_decode_alph(alph_ptr, alph_len, vp8x_w, vp8x_h);
			struct gfx_canvas *cv = webp_decode_vp8(data + pos, csz, ap);
			free(ap);
			return cv;
		} else if (memcmp(cc, "ANMF", 4) == 0 && csz > 16) {
			int fw = 1 + ((int)data[pos + 6] | ((int)data[pos + 7] << 8) | ((int)data[pos + 8] << 16));
			int fh = 1 + ((int)data[pos + 9] | ((int)data[pos + 10] << 8) | ((int)data[pos + 11] << 16));
			return webp_decode_chunks(data + pos + 16, csz - 16, fw, fh);
		}
		pos += csz + (csz & 1u);
	}
	return NULL;
}

static struct gfx_canvas *webp_decode(const uint8_t *data, size_t len)
{
	if (!data || len < 20) return NULL;
	if (memcmp(data, "RIFF", 4) != 0 || memcmp(data + 8, "WEBP", 4) != 0) return NULL;
	return webp_decode_chunks(data + 12, len - 12, 0, 0);
}

#endif
