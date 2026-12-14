/* Anti-aliased TrueType text rendering (font_aa.c, 7x13 4-bit alpha). */
#include "gfx.h"

#define AA_W GFX_CELL_W
#define AA_H GFX_CELL_H
#define AA_STRIDE ((AA_W + 1) / 2)

static uint32_t aa_sample(const uint8_t *g, int x, int y)
{
	if (x < 0 || y < 0 || x >= AA_W || y >= AA_H) {
		return 0;
	}
	uint8_t byte = g[y * AA_STRIDE + (x >> 1)];
	uint32_t nib = (x & 1) ? (byte & 0x0Fu) : (byte >> 4);
	return nib * 17u; /* 0..255 */
}

static void glyph(struct gfx_canvas *c, int x, int y, unsigned char ch, gfx_color color, int scale)
{
	const uint8_t *g = ch >= 0x20 && ch < 0x7F ? gfx_aa_font[ch - 0x20] : gfx_aa_font['?' - 0x20];
	uint32_t r = GFX_R(color), gr = GFX_G(color), b = GFX_B(color), ba = GFX_A(color);
	if (ba == 0) {
		return;
	}
	if (scale == 1) {
		for (int row = 0; row < AA_H; row++) {
			for (int col = 0; col < AA_W; col++) {
				uint32_t cov = aa_sample(g, col, row);
				if (cov) {
					uint32_t a = (cov * ba + 127) / 255;
					gfx_pixel(c, x + col, y + row, GFX_RGBA(r, gr, b, a));
				}
			}
		}
		return;
	}
	/* Smooth integer bilinear upsampling for scale >= 2 (no blocky squares). */
	int dw = AA_W * scale;
	int dh = AA_H * scale;
	for (int dy = 0; dy < dh; dy++) {
		int sy256 = ((dy * 2 + 1) * 128) / scale - 128;
		int sy0 = sy256 >= 0 ? (sy256 >> 8) : -1;
		uint32_t fy = (uint32_t)(sy256 - (sy0 << 8));
		uint32_t ify = 256 - fy;
		for (int dx = 0; dx < dw; dx++) {
			int sx256 = ((dx * 2 + 1) * 128) / scale - 128;
			int sx0 = sx256 >= 0 ? (sx256 >> 8) : -1;
			uint32_t fx = (uint32_t)(sx256 - (sx0 << 8));
			uint32_t ifx = 256 - fx;

			uint32_t c00 = aa_sample(g, sx0, sy0);
			uint32_t c10 = aa_sample(g, sx0 + 1, sy0);
			uint32_t c01 = aa_sample(g, sx0, sy0 + 1);
			uint32_t c11 = aa_sample(g, sx0 + 1, sy0 + 1);
			uint32_t cov = (c00 * ifx * ify + c10 * fx * ify
			              + c01 * ifx * fy  + c11 * fx * fy) >> 16;
			/* Crisp edge tightening so upscaled text stays sharp. */
			if (cov <= 48) {
				cov = 0;
			} else if (cov >= 192) {
				cov = 255;
			} else {
				cov = (cov - 48) * 255 / (192 - 48);
			}
			if (cov) {
				uint32_t a = (cov * ba + 127) / 255;
				gfx_pixel(c, x + dx, y + dy, GFX_RGBA(r, gr, b, a));
			}
		}
	}
}

int gfx_text(struct gfx_canvas *c, int x, int y, const char *s, gfx_color color, int scale)
{
	if (scale < 1) {
		scale = 1;
	}
	int cx = x, widest = 0;
	for (; *s; s++) {
		if (*s == '\n') {
			cx = x;
			y += GFX_CELL_H * scale;
			continue;
		}
		glyph(c, cx, y, (unsigned char)*s, color, scale);
		cx += GFX_CELL_W * scale;
		if (cx - x > widest) {
			widest = cx - x;
		}
	}
	return widest;
}

int gfx_text_width(const char *s, int scale)
{
	if (scale < 1) {
		scale = 1;
	}
	int line = 0, widest = 0;
	for (; *s; s++) {
		line = *s == '\n' ? 0 : line + 1;
		if (line > widest) {
			widest = line;
		}
	}
	return widest * GFX_CELL_W * scale;
}
