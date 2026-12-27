/* Unified freestanding image decoder for BabraiBrowser: PNG, GIF87a/89a, BMP.
 * Integer arithmetic only; returns a newly allocated gfx_canvas or NULL. */
#ifndef BABRAI_IMG_DEC_H
#define BABRAI_IMG_DEC_H

#include "png_dec.h"
#include "jpg_dec.h"
#include "webp_dec.h"
#include "svg_dec.h"

static uint16_t img_le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t img_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* --- BMP decoder (24-bit and 32-bit uncompressed BI_RGB) --- */
static struct gfx_canvas *bmp_decode(const uint8_t *data, size_t len)
{
	if (!data || len < 54 || data[0] != 'B' || data[1] != 'M') return NULL;
	uint32_t off = img_le32(data + 10);
	int32_t w = (int32_t)img_le32(data + 18);
	int32_t h = (int32_t)img_le32(data + 22);
	uint16_t bpp = img_le16(data + 28);
	uint32_t comp = img_le32(data + 30);
	bool top_down = false;
	if (h < 0) { top_down = true; h = -h; }
	if (w <= 0 || h <= 0 || w > 2048 || h > 2048 ||
	    (int64_t)w * (int64_t)h > 2100000 || comp != 0 || (bpp != 24 && bpp != 32))
		return NULL;
	size_t stride = (((size_t)w * (bpp / 8) + 3u) & ~3u);
	if (off + stride * (size_t)h > len) return NULL;
	struct gfx_canvas *cv = gfx_canvas_new(w, h);
	if (!cv) return NULL;
	for (int y = 0; y < h; y++) {
		int sy = top_down ? y : (h - 1 - y);
		const uint8_t *row = data + off + (size_t)sy * stride;
		uint32_t *dst = cv->pixels + (size_t)y * (size_t)w;
		for (int x = 0; x < w; x++) {
			uint8_t b = row[x * (bpp / 8) + 0];
			uint8_t g = row[x * (bpp / 8) + 1];
			uint8_t r = row[x * (bpp / 8) + 2];
			uint8_t a = (bpp == 32) ? row[x * 4 + 3] : 255;
			dst[x] = GFX_RGBA(r, g, b, a ? a : 255);
		}
	}
	return cv;
}

/* --- GIF87a / GIF89a first-frame decoder (LZW + transparency) --- */
static struct gfx_canvas *gif_decode(const uint8_t *data, size_t len)
{
	if (!data || len < 14) return NULL;
	if (memcmp(data, "GIF87a", 6) != 0 && memcmp(data, "GIF89a", 6) != 0) return NULL;

	int sw = img_le16(data + 6);
	int sh = img_le16(data + 8);
	if (sw <= 0 || sh <= 0 || sw > 2048 || sh > 2048 ||
	    (int)sw * (int)sh > 2100000) return NULL;
	uint8_t packed = data[10];
	size_t pos = 13;

	uint8_t gct[256 * 3];
	int gct_n = 0;
	memset(gct, 0, sizeof(gct));
	if (packed & 0x80) {
		gct_n = 1 << ((packed & 7) + 1);
		if (pos + (size_t)gct_n * 3 > len) return NULL;
		memcpy(gct, data + pos, (size_t)gct_n * 3);
		pos += (size_t)gct_n * 3;
	}

	int transp = -1;
	while (pos < len) {
		uint8_t blk = data[pos++];
		if (blk == 0x3B) return NULL; /* trailer */
		if (blk == 0x21) { /* extension */
			if (pos >= len) return NULL;
			uint8_t label = data[pos++];
			if (label == 0xF9 && pos + 5 <= len && data[pos] == 4) {
				if (data[pos + 1] & 1) transp = data[pos + 4];
			}
			while (pos < len) {
				uint8_t sz = data[pos++];
				if (sz == 0) break;
				pos += sz;
			}
		} else if (blk == 0x2C) { /* image descriptor */
			if (pos + 9 > len) return NULL;
			int iw = img_le16(data + pos + 4);
			int ih = img_le16(data + pos + 6);
			uint8_t ipk = data[pos + 8];
			pos += 9;
			if (iw <= 0 || ih <= 0 || iw > 2048 || ih > 2048 ||
			    (int)iw * (int)ih > 2100000) return NULL;
			const uint8_t *pal = gct;
			if (ipk & 0x80) {
				int lct_n = 1 << ((ipk & 7) + 1);
				if (pos + (size_t)lct_n * 3 > len) return NULL;
				pal = data + pos;
				pos += (size_t)lct_n * 3;
			}
			if (pos >= len) return NULL;
			int min_code = data[pos++];
			if (min_code < 2 || min_code > 11) return NULL;

			/* Gather sub-blocks */
			size_t bcap = len - pos;
			uint8_t *lzw = malloc(bcap + 1);
			if (!lzw) return NULL;
			size_t llen = 0;
			while (pos < len) {
				uint8_t sz = data[pos++];
				if (sz == 0) break;
				if (pos + sz > len) { free(lzw); return NULL; }
				memcpy(lzw + llen, data + pos, sz);
				llen += sz;
				pos += sz;
			}

			/* LZW decode */
			uint16_t *prefix = malloc(4096 * sizeof(uint16_t));
			uint8_t *suffix = malloc(4096);
			uint8_t *stack = malloc(4096);
			uint8_t *idxbuf = calloc(1, (size_t)iw * (size_t)ih);
			if (!prefix || !suffix || !stack || !idxbuf) {
				free(lzw); free(prefix); free(suffix); free(stack); free(idxbuf);
				return NULL;
			}

			int clear_code = 1 << min_code;
			int eoi_code = clear_code + 1;
			int code_size = min_code + 1;
			int next_code = eoi_code + 1;
			int prev_code = -1;
			uint8_t first_char = 0;
			size_t bit_pos = 0, out_pos = 0, total = (size_t)iw * (size_t)ih;

			while (out_pos < total && (bit_pos + (size_t)code_size) <= llen * 8) {
				uint32_t code = 0;
				for (int b = 0; b < code_size; b++) {
					size_t bp = bit_pos + (size_t)b;
					code |= (uint32_t)((lzw[bp >> 3] >> (bp & 7)) & 1u) << b;
				}
				bit_pos += (size_t)code_size;
				if ((int)code == clear_code) {
					code_size = min_code + 1;
					next_code = eoi_code + 1;
					prev_code = -1;
					continue;
				}
				if ((int)code == eoi_code) break;
				int cur = (int)code;
				int sp = 0;
				if (cur >= next_code) {
					if (prev_code < 0) break;
					stack[sp++] = first_char;
					cur = prev_code;
				}
				while (cur >= clear_code && sp < 4095) {
					stack[sp++] = suffix[cur];
					cur = prefix[cur];
				}
				first_char = (uint8_t)cur;
				stack[sp++] = first_char;
				while (sp > 0 && out_pos < total) {
					idxbuf[out_pos++] = stack[--sp];
				}
				if (prev_code >= 0 && next_code < 4096) {
					prefix[next_code] = (uint16_t)prev_code;
					suffix[next_code] = first_char;
					next_code++;
					if (next_code == (1 << code_size) && code_size < 12) code_size++;
				}
				prev_code = (int)code;
			}

			struct gfx_canvas *cv = gfx_canvas_new(iw, ih);
			if (cv) {
				bool interlaced = (ipk & 0x40) != 0;
				static const int istart[4] = { 0, 4, 2, 1 };
				static const int istep[4] = { 8, 8, 4, 2 };
				int src_row = 0;
				if (interlaced) {
					for (int pass = 0; pass < 4; pass++) {
						for (int y = istart[pass]; y < ih; y += istep[pass]) {
							for (int x = 0; x < iw; x++) {
								uint8_t c = idxbuf[src_row * iw + x];
								uint8_t a = ((int)c == transp) ? 0 : 255;
								cv->pixels[y * iw + x] = GFX_RGBA(pal[c * 3], pal[c * 3 + 1], pal[c * 3 + 2], a);
							}
							src_row++;
						}
					}
				} else {
					for (int y = 0; y < ih; y++) {
						for (int x = 0; x < iw; x++) {
							uint8_t c = idxbuf[y * iw + x];
							uint8_t a = ((int)c == transp) ? 0 : 255;
							cv->pixels[y * iw + x] = GFX_RGBA(pal[c * 3], pal[c * 3 + 1], pal[c * 3 + 2], a);
						}
					}
				}
			}
			free(lzw); free(prefix); free(suffix); free(stack); free(idxbuf);
			return cv;
		} else {
			break;
		}
	}
	return NULL;
}

static struct gfx_canvas *img_decode(const uint8_t *data, size_t len)
{
	if (!data || len < 16) return NULL;
	if (data[0] == 137 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G')
		return png_decode(data, len);
	if (data[0] == 0xFF && data[1] == 0xD8)
		return jpg_decode(data, len);
	if (data[0] == 'G' && data[1] == 'I' && data[2] == 'F')
		return gif_decode(data, len);
	if (data[0] == 'B' && data[1] == 'M')
		return bmp_decode(data, len);
	if (data[0] == 'R' && data[1] == 'I' && data[2] == 'F' && data[3] == 'F' &&
	    len >= 20 && data[8] == 'W' && data[9] == 'E' && data[10] == 'B' && data[11] == 'P')
		return webp_decode(data, len);
	if (data[0] == '<' || data[0] == ' ' || data[0] == '\t' || data[0] == '\n' || data[0] == '\r')
		return svg_decode(data, len);
	return NULL;
}

#endif
