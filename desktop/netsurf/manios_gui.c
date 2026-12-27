/* NetSurf 3.11 native ManiDE graphical frontend for ManiOS.
 * Pure freestanding C over libui, libgfx, libwin, and Noto Sans AA (browser_font.h).
 * Zero hardware x87 FPU instructions (compiled with -march=i386 -mno-80387 -msoft-float). */

#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <gfx.h>
#include <manios.h>
#include <ui.h>
#include <win.h>
#include "../apps/browser_font.h"

#include "utils/config.h"
#include "utils/errors.h"
#include "utils/log.h"
#include "utils/messages.h"
#include "utils/nsoption.h"
#include "utils/nsurl.h"
#include "utils/utf8.h"
#include "utils/utils.h"

#include "netsurf/bitmap.h"
#include "netsurf/browser_window.h"
#include "netsurf/content.h"
#include "netsurf/fetch.h"
#include "netsurf/keypress.h"
#include "netsurf/layout.h"
#include "netsurf/misc.h"
#include "netsurf/mouse.h"
#include "netsurf/netsurf.h"
#include "netsurf/plot_style.h"
#include "netsurf/plotters.h"
#include "netsurf/types.h"
#include "netsurf/window.h"

#include "desktop/browser_history.h"
#include "desktop/gui_internal.h"
#include "desktop/searchweb.h"

#define SCROLLBAR_W 12
#define MAX_TIMERS  64
#define MAX_POLY_EDGES 256
#define MAX_PATH_PTS   512
#define DEFAULT_HOME_URL "https://en.wikipedia.org/wiki/Operating_system"

/* -------------------------------------------------------------------------
 * Color & Geometry Helpers
 * ------------------------------------------------------------------------- */

static inline gfx_color ns_to_gfx(colour c)
{
	return GFX_RGB(c & 0xFFu, (c >> 8) & 0xFFu, (c >> 16) & 0xFFu);
}

static inline int clamp_i(int v, int lo, int hi)
{
	if (v < lo) return lo;
	if (v > hi) return hi;
	return v;
}

/* -------------------------------------------------------------------------
 * Font Selection & Glyph Measurement (exact match between layout & plot)
 * ------------------------------------------------------------------------- */

struct manios_font_spec {
	bool mono;
	int bf_id;      /* BF_SMALL..BF_H1 when !mono */
	int mono_scale; /* 1 or 2 when mono */
	int ascent;
};

static struct manios_font_spec pick_font(const plot_font_style_t *fstyle)
{
	struct manios_font_spec sp;
	int px = 15;
	if (fstyle && fstyle->size > 0) {
		/* fstyle->size is in pt * PLOT_STYLE_SCALE (1024); at 96 dpi 1pt = 4/3 px */
		px = (int)(((int64_t)fstyle->size * 4 + 1536) / 3072);
	}
	if (fstyle && fstyle->family == PLOT_FONT_FAMILY_MONOSPACE) {
		sp.mono = true;
		sp.bf_id = BF_BODY;
		sp.mono_scale = (px >= 22) ? 2 : 1;
		sp.ascent = 9 * sp.mono_scale;
		return sp;
	}
	sp.mono = false;
	sp.mono_scale = 1;
	if (px <= 13) {
		sp.bf_id = BF_SMALL;
	} else if (px <= 18) {
		sp.bf_id = (fstyle && fstyle->weight >= 600) ? BF_BODY_BOLD : BF_BODY;
	} else if (px <= 26) {
		sp.bf_id = BF_H2;
	} else {
		sp.bf_id = BF_H1;
	}
	sp.ascent = bf_faces[sp.bf_id].ascent - 2;
	return sp;
}

static int glyph_advance(const struct manios_font_spec *sp, unsigned char ch)
{
	if (ch < 32 || ch > 126)
		return 0;
	if (sp->mono)
		return GFX_CELL_W * sp->mono_scale;
	return bf_faces[sp->bf_id].glyphs[ch - 32].adv;
}

static nserror manios_layout_width(const plot_font_style_t *fstyle,
                                   const char *string,
                                   size_t length,
                                   int *width)
{
	struct manios_font_spec sp = pick_font(fstyle);
	const char *p = string;
	const char *end = string + length;
	int w = 0;

	while (p < end && *p) {
		unsigned char ch = bf_next_ascii(&p, end);
		w += glyph_advance(&sp, ch);
	}
	*width = w;
	return NSERROR_OK;
}

static nserror manios_layout_position(const plot_font_style_t *fstyle,
                                      const char *string,
                                      size_t length,
                                      int x,
                                      size_t *char_offset,
                                      int *actual_x)
{
	struct manios_font_spec sp = pick_font(fstyle);
	const char *p = string;
	const char *end = string + length;
	int cur_x = 0;

	while (p < end && *p) {
		const char *prev = p;
		unsigned char ch = bf_next_ascii(&p, end);
		int adv = glyph_advance(&sp, ch);
		if (cur_x + adv / 2 >= x) {
			*char_offset = (size_t)(prev - string);
			*actual_x = cur_x;
			return NSERROR_OK;
		}
		cur_x += adv;
	}
	*char_offset = (size_t)(p - string);
	*actual_x = cur_x;
	return NSERROR_OK;
}

static nserror manios_layout_split(const plot_font_style_t *fstyle,
                                   const char *string,
                                   size_t length,
                                   int x,
                                   size_t *char_offset,
                                   int *actual_x)
{
	struct manios_font_spec sp = pick_font(fstyle);
	const char *p = string;
	const char *end = string + length;
	int cur_x = 0;
	int last_space_x = 0;
	size_t last_space_idx = 0;

	while (p < end && *p) {
		size_t idx = (size_t)(p - string);
		if (*p == ' ') {
			last_space_x = cur_x;
			last_space_idx = idx;
		}
		unsigned char ch = bf_next_ascii(&p, end);
		cur_x += glyph_advance(&sp, ch);

		if (cur_x > x && last_space_idx != 0) {
			*actual_x = last_space_x;
			*char_offset = last_space_idx;
			return NSERROR_OK;
		}
	}

	*actual_x = cur_x;
	*char_offset = (size_t)(p - string);
	return NSERROR_OK;
}

static struct gui_layout_table manios_layout_table = {
	.width = manios_layout_width,
	.position = manios_layout_position,
	.split = manios_layout_split,
};

/* -------------------------------------------------------------------------
 * Bitmap Table (32bpp 0xAARRGGBB = BITMAP_LAYOUT_ARGB8888, non-premultiplied)
 * ------------------------------------------------------------------------- */

struct manios_bitmap {
	int width;
	int height;
	bool opaque;
	uint32_t *pixels;
};

static void *manios_bm_create(int width, int height, enum gui_bitmap_flags flags)
{
	if (width <= 0 || height <= 0 || width > 4096 || height > 4096)
		return NULL;
	size_t npix = (size_t)width * (size_t)height;
	if (npix > 4 * 1024 * 1024)
		return NULL;
	struct manios_bitmap *bm = calloc(1, sizeof(*bm));
	if (!bm)
		return NULL;
	bm->pixels = (flags & BITMAP_CLEAR) ? calloc(npix, 4u) : malloc(npix * 4u);
	if (!bm->pixels) {
		free(bm);
		return NULL;
	}
	bm->width = width;
	bm->height = height;
	bm->opaque = (flags & BITMAP_OPAQUE) != 0;
	return bm;
}

static void manios_bm_destroy(void *vbm)
{
	struct manios_bitmap *bm = (struct manios_bitmap *)vbm;
	if (!bm)
		return;
	free(bm->pixels);
	free(bm);
}

static void manios_bm_set_opaque(void *vbm, bool opaque)
{
	struct manios_bitmap *bm = (struct manios_bitmap *)vbm;
	if (bm)
		bm->opaque = opaque;
}

static bool manios_bm_get_opaque(void *vbm)
{
	struct manios_bitmap *bm = (struct manios_bitmap *)vbm;
	return bm ? bm->opaque : false;
}

static unsigned char *manios_bm_get_buffer(void *vbm)
{
	struct manios_bitmap *bm = (struct manios_bitmap *)vbm;
	return bm ? (unsigned char *)bm->pixels : NULL;
}

static size_t manios_bm_get_rowstride(void *vbm)
{
	struct manios_bitmap *bm = (struct manios_bitmap *)vbm;
	return bm ? (size_t)bm->width * 4u : 0;
}

static int manios_bm_get_width(void *vbm)
{
	struct manios_bitmap *bm = (struct manios_bitmap *)vbm;
	return bm ? bm->width : 0;
}

static int manios_bm_get_height(void *vbm)
{
	struct manios_bitmap *bm = (struct manios_bitmap *)vbm;
	return bm ? bm->height : 0;
}

static void manios_bm_modified(void *vbm)
{
	(void)vbm;
}

static nserror manios_bm_render(struct bitmap *bitmap, struct hlcache_handle *content)
{
	(void)bitmap;
	(void)content;
	return NSERROR_OK;
}

static struct gui_bitmap_table manios_bitmap_table = {
	.create = manios_bm_create,
	.destroy = manios_bm_destroy,
	.set_opaque = manios_bm_set_opaque,
	.get_opaque = manios_bm_get_opaque,
	.get_buffer = manios_bm_get_buffer,
	.get_rowstride = manios_bm_get_rowstride,
	.get_width = manios_bm_get_width,
	.get_height = manios_bm_get_height,
	.modified = manios_bm_modified,
	.render = manios_bm_render,
};

/* -------------------------------------------------------------------------
 * Plotter Table (Renders directly onto ManiDE libgfx canvas)
 * ------------------------------------------------------------------------- */

struct manios_plot_ctx {
	struct gfx_canvas *c;
	struct gfx_rect vp_clip;
	int ox;
	int oy;
};

static nserror plot_clip(const struct redraw_context *ctx, const struct rect *clip)
{
	struct manios_plot_ctx *pc = (struct manios_plot_ctx *)ctx->priv;
	struct gfx_rect r = {
		.x = pc->ox + clip->x0,
		.y = pc->oy + clip->y0,
		.w = clip->x1 - clip->x0,
		.h = clip->y1 - clip->y0,
	};
	gfx_set_clip(pc->c, gfx_intersect(pc->vp_clip, r));
	return NSERROR_OK;
}

static void draw_styled_hline(struct gfx_canvas *c, int x, int y, int len,
                              int thick, gfx_color col, plot_operation_type_t op)
{
	if (len <= 0 || thick <= 0)
		return;
	if (op == PLOT_OP_TYPE_SOLID) {
		gfx_fill(c, (struct gfx_rect){ x, y, len, thick }, col);
		return;
	}
	int step = (op == PLOT_OP_TYPE_DOT) ? (thick * 2) : (thick * 4 + 3);
	int seg = (op == PLOT_OP_TYPE_DOT) ? thick : (thick * 3);
	if (step < 2) step = 2;
	if (seg < 1) seg = 1;
	for (int dx = 0; dx < len; dx += step) {
		int w = (dx + seg <= len) ? seg : (len - dx);
		gfx_fill(c, (struct gfx_rect){ x + dx, y, w, thick }, col);
	}
}

static void draw_styled_vline(struct gfx_canvas *c, int x, int y, int len,
                              int thick, gfx_color col, plot_operation_type_t op)
{
	if (len <= 0 || thick <= 0)
		return;
	if (op == PLOT_OP_TYPE_SOLID) {
		gfx_fill(c, (struct gfx_rect){ x, y, thick, len }, col);
		return;
	}
	int step = (op == PLOT_OP_TYPE_DOT) ? (thick * 2) : (thick * 4 + 3);
	int seg = (op == PLOT_OP_TYPE_DOT) ? thick : (thick * 3);
	if (step < 2) step = 2;
	if (seg < 1) seg = 1;
	for (int dy = 0; dy < len; dy += step) {
		int h = (dy + seg <= len) ? seg : (len - dy);
		gfx_fill(c, (struct gfx_rect){ x, y + dy, thick, h }, col);
	}
}

static nserror plot_line(const struct redraw_context *ctx,
                         const plot_style_t *pstyle,
                         const struct rect *line)
{
	if (!pstyle || pstyle->stroke_type == PLOT_OP_TYPE_NONE ||
	    pstyle->stroke_colour == NS_TRANSPARENT)
		return NSERROR_OK;

	struct manios_plot_ctx *pc = (struct manios_plot_ctx *)ctx->priv;
	int x0 = pc->ox + line->x0;
	int y0 = pc->oy + line->y0;
	int x1 = pc->ox + line->x1;
	int y1 = pc->oy + line->y1;
	int sw = plot_style_fixed_to_int(pstyle->stroke_width);
	if (sw < 1) sw = 1;
	gfx_color col = ns_to_gfx(pstyle->stroke_colour);

	if (y0 == y1) {
		int lx = (x0 < x1) ? x0 : x1;
		int len = abs(x1 - x0) + 1;
		draw_styled_hline(pc->c, lx, y0 - sw / 2, len, sw, col, pstyle->stroke_type);
		return NSERROR_OK;
	}
	if (x0 == x1) {
		int ly = (y0 < y1) ? y0 : y1;
		int len = abs(y1 - y0) + 1;
		draw_styled_vline(pc->c, x0 - sw / 2, ly, len, sw, col, pstyle->stroke_type);
		return NSERROR_OK;
	}

	gfx_line(pc->c, x0, y0, x1, y1, col);
	for (int i = 1; i < sw; i++) {
		int d = (i & 1) ? ((i + 1) / 2) : -(i / 2);
		gfx_line(pc->c, x0, y0 + d, x1, y1 + d, col);
	}
	return NSERROR_OK;
}

static nserror plot_rectangle(const struct redraw_context *ctx,
                              const plot_style_t *pstyle,
                              const struct rect *rect)
{
	if (!pstyle || !rect)
		return NSERROR_OK;

	struct manios_plot_ctx *pc = (struct manios_plot_ctx *)ctx->priv;
	int x0 = pc->ox + rect->x0;
	int y0 = pc->oy + rect->y0;
	int w = rect->x1 - rect->x0;
	int h = rect->y1 - rect->y0;

	if (pstyle->fill_type != PLOT_OP_TYPE_NONE &&
	    pstyle->fill_colour != NS_TRANSPARENT && w > 0 && h > 0) {
		gfx_fill(pc->c, (struct gfx_rect){ x0, y0, w, h },
		         ns_to_gfx(pstyle->fill_colour));
	}

	if (pstyle->stroke_type != PLOT_OP_TYPE_NONE &&
	    pstyle->stroke_colour != NS_TRANSPARENT && w >= 0 && h >= 0) {
		int sw = plot_style_fixed_to_int(pstyle->stroke_width);
		if (sw < 1) sw = 1;
		gfx_color col = ns_to_gfx(pstyle->stroke_colour);
		int rw = (w > 0) ? w : 1;
		int rh = (h > 0) ? h : 1;
		draw_styled_hline(pc->c, x0, y0, rw, sw, col, pstyle->stroke_type);
		if (rh > sw)
			draw_styled_hline(pc->c, x0, y0 + rh - sw, rw, sw, col, pstyle->stroke_type);
		draw_styled_vline(pc->c, x0, y0, rh, sw, col, pstyle->stroke_type);
		if (rw > sw)
			draw_styled_vline(pc->c, x0 + rw - sw, y0, rh, sw, col, pstyle->stroke_type);
	}
	return NSERROR_OK;
}

static void draw_circle_outline(struct gfx_canvas *c, int cx, int cy, int r, gfx_color col)
{
	int x = r;
	int y = 0;
	int err = 1 - r;
	while (x >= y) {
		gfx_pixel(c, cx + x, cy + y, col);
		gfx_pixel(c, cx + y, cy + x, col);
		gfx_pixel(c, cx - y, cy + x, col);
		gfx_pixel(c, cx - x, cy + y, col);
		gfx_pixel(c, cx - x, cy - y, col);
		gfx_pixel(c, cx - y, cy - x, col);
		gfx_pixel(c, cx + y, cy - x, col);
		gfx_pixel(c, cx + x, cy - y, col);
		y++;
		if (err < 0) {
			err += 2 * y + 1;
		} else {
			x--;
			err += 2 * (y - x + 1);
		}
	}
}

static nserror plot_disc(const struct redraw_context *ctx,
                         const plot_style_t *pstyle,
                         int x, int y, int radius)
{
	if (!pstyle || radius < 0)
		return NSERROR_OK;
	struct manios_plot_ctx *pc = (struct manios_plot_ctx *)ctx->priv;
	int cx = pc->ox + x;
	int cy = pc->oy + y;

	if (pstyle->fill_type != PLOT_OP_TYPE_NONE &&
	    pstyle->fill_colour != NS_TRANSPARENT) {
		gfx_fill_circle(pc->c, cx, cy, radius, ns_to_gfx(pstyle->fill_colour));
	}
	if (pstyle->stroke_type != PLOT_OP_TYPE_NONE &&
	    pstyle->stroke_colour != NS_TRANSPARENT) {
		draw_circle_outline(pc->c, cx, cy, radius, ns_to_gfx(pstyle->stroke_colour));
	}
	return NSERROR_OK;
}

static nserror plot_arc(const struct redraw_context *ctx,
                        const plot_style_t *pstyle,
                        int x, int y, int radius,
                        int angle1, int angle2)
{
	if (!pstyle || radius <= 0 ||
	    pstyle->stroke_type == PLOT_OP_TYPE_NONE ||
	    pstyle->stroke_colour == NS_TRANSPARENT)
		return NSERROR_OK;

	struct manios_plot_ctx *pc = (struct manios_plot_ctx *)ctx->priv;
	gfx_color col = ns_to_gfx(pstyle->stroke_colour);
	int cx = pc->ox + x;
	int cy = pc->oy + y;
	while (angle2 < angle1)
		angle2 += 360;
	int steps = (angle2 - angle1) / 5;
	if (steps < 4) steps = 4;
	if (steps > 72) steps = 72;

	double a0 = (double)angle1 * (3.14159265358979 / 180.0);
	int px = cx + (int)round((double)radius * cos(a0));
	int py = cy - (int)round((double)radius * sin(a0));
	for (int i = 1; i <= steps; i++) {
		double deg = (double)angle1 + (double)(angle2 - angle1) * (double)i / (double)steps;
		double rad = deg * (3.14159265358979 / 180.0);
		int nx = cx + (int)round((double)radius * cos(rad));
		int ny = cy - (int)round((double)radius * sin(rad));
		gfx_line(pc->c, px, py, nx, ny, col);
		px = nx;
		py = ny;
	}
	return NSERROR_OK;
}

static void fill_polygon_pts(struct gfx_canvas *c, const int *pts, unsigned int n, gfx_color col)
{
	if (n < 3 || !c || !c->pixels)
		return;
	int min_y = pts[1], max_y = pts[1];
	for (unsigned int i = 1; i < n; i++) {
		int y = pts[i * 2 + 1];
		if (y < min_y) min_y = y;
		if (y > max_y) max_y = y;
	}
	int cy0 = c->clip.y;
	int cy1 = c->clip.y + c->clip.h;
	if (cy0 < 0) cy0 = 0;
	if (cy1 > c->height) cy1 = c->height;
	if (min_y < cy0) min_y = cy0;
	if (max_y >= cy1) max_y = cy1 - 1;
	if (min_y > max_y)
		return;

	int xs[MAX_POLY_EDGES];
	for (int y = min_y; y <= max_y; y++) {
		int nx = 0;
		for (unsigned int i = 0; i < n; i++) {
			unsigned int j = (i + 1) % n;
			int x0 = pts[i * 2], y0 = pts[i * 2 + 1];
			int x1 = pts[j * 2], y1 = pts[j * 2 + 1];
			if ((y0 <= y && y1 > y) || (y1 <= y && y0 > y)) {
				int ix = x0 + (int)((int64_t)(y - y0) * (x1 - x0) / (y1 - y0));
				if (nx < MAX_POLY_EDGES)
					xs[nx++] = ix;
			}
		}
		/* insertion sort intersections */
		for (int i = 1; i < nx; i++) {
			int v = xs[i], k = i - 1;
			while (k >= 0 && xs[k] > v) {
				xs[k + 1] = xs[k];
				k--;
			}
			xs[k + 1] = v;
		}
		for (int i = 0; i + 1 < nx; i += 2) {
			int x0 = xs[i];
			int x1 = xs[i + 1];
			if (x1 > x0)
				gfx_hline(c, x0, y, x1 - x0, col);
		}
	}
}

static nserror plot_polygon(const struct redraw_context *ctx,
                            const plot_style_t *pstyle,
                            const int *p,
                            unsigned int n)
{
	if (!pstyle || !p || n < 3 ||
	    pstyle->fill_type == PLOT_OP_TYPE_NONE ||
	    pstyle->fill_colour == NS_TRANSPARENT)
		return NSERROR_OK;

	struct manios_plot_ctx *pc = (struct manios_plot_ctx *)ctx->priv;
	int stack_pts[128];
	int *pts = (n <= 64) ? stack_pts : malloc((size_t)n * 2u * sizeof(int));
	if (!pts)
		return NSERROR_OK;
	for (unsigned int i = 0; i < n; i++) {
		pts[i * 2] = pc->ox + p[i * 2];
		pts[i * 2 + 1] = pc->oy + p[i * 2 + 1];
	}
	fill_polygon_pts(pc->c, pts, n, ns_to_gfx(pstyle->fill_colour));
	if (pts != stack_pts)
		free(pts);
	return NSERROR_OK;
}

static nserror plot_path(const struct redraw_context *ctx,
                         const plot_style_t *pstyle,
                         const float *p,
                         unsigned int n,
                         const float transform[6])
{
	if (!pstyle || !p || n == 0)
		return NSERROR_OK;

	struct manios_plot_ctx *pc = (struct manios_plot_ctx *)ctx->priv;
	bool do_fill = (pstyle->fill_type != PLOT_OP_TYPE_NONE &&
	                pstyle->fill_colour != NS_TRANSPARENT);
	bool do_stroke = (pstyle->stroke_type != PLOT_OP_TYPE_NONE &&
	                  pstyle->stroke_colour != NS_TRANSPARENT);
	if (!do_fill && !do_stroke)
		return NSERROR_OK;

	int pts[MAX_PATH_PTS * 2];
	unsigned int npts = 0;
	float cx = 0.0f, cy = 0.0f;
	float sx = 0.0f, sy = 0.0f;

	#define XFORM_PUSH(px_, py_) do { \
		if (npts < MAX_PATH_PTS) { \
			float tx_ = transform ? (transform[0] * (px_) + transform[2] * (py_) + transform[4]) : (px_); \
			float ty_ = transform ? (transform[1] * (px_) + transform[3] * (py_) + transform[5]) : (py_); \
			pts[npts * 2] = pc->ox + (int)roundf(tx_); \
			pts[npts * 2 + 1] = pc->oy + (int)roundf(ty_); \
			npts++; \
		} \
	} while (0)

	unsigned int i = 0;
	while (i < n) {
		int cmd = (int)p[i];
		if (cmd == PLOTTER_PATH_MOVE && i + 2 < n) {
			if (npts >= 3 && do_fill)
				fill_polygon_pts(pc->c, pts, npts, ns_to_gfx(pstyle->fill_colour));
			if (npts >= 2 && do_stroke) {
				gfx_color sc = ns_to_gfx(pstyle->stroke_colour);
				for (unsigned int k = 0; k + 1 < npts; k++)
					gfx_line(pc->c, pts[k*2], pts[k*2+1], pts[(k+1)*2], pts[(k+1)*2+1], sc);
			}
			npts = 0;
			cx = sx = p[i + 1];
			cy = sy = p[i + 2];
			XFORM_PUSH(cx, cy);
			i += 3;
		} else if (cmd == PLOTTER_PATH_LINE && i + 2 < n) {
			cx = p[i + 1];
			cy = p[i + 2];
			XFORM_PUSH(cx, cy);
			i += 3;
		} else if (cmd == PLOTTER_PATH_BEZIER && i + 6 < n) {
			float x0 = cx, y0 = cy;
			float x1 = p[i + 1], y1 = p[i + 2];
			float x2 = p[i + 3], y2 = p[i + 4];
			float x3 = p[i + 5], y3 = p[i + 6];
			const int segs = 6;
			for (int s = 1; s <= segs; s++) {
				float t = (float)s / (float)segs;
				float u = 1.0f - t;
				float bx = u*u*u*x0 + 3.0f*u*u*t*x1 + 3.0f*u*t*t*x2 + t*t*t*x3;
				float by = u*u*u*y0 + 3.0f*u*u*t*y1 + 3.0f*u*t*t*y2 + t*t*t*y3;
				XFORM_PUSH(bx, by);
			}
			cx = x3;
			cy = y3;
			i += 7;
		} else if (cmd == PLOTTER_PATH_CLOSE) {
			XFORM_PUSH(sx, sy);
			cx = sx;
			cy = sy;
			i += 1;
		} else {
			break;
		}
	}
	#undef XFORM_PUSH

	if (npts >= 3 && do_fill)
		fill_polygon_pts(pc->c, pts, npts, ns_to_gfx(pstyle->fill_colour));
	if (npts >= 2 && do_stroke) {
		gfx_color sc = ns_to_gfx(pstyle->stroke_colour);
		for (unsigned int k = 0; k + 1 < npts; k++)
			gfx_line(pc->c, pts[k*2], pts[k*2+1], pts[(k+1)*2], pts[(k+1)*2+1], sc);
	}
	return NSERROR_OK;
}

static void blit_scaled_single(struct gfx_canvas *dst,
                               const struct manios_bitmap *bm,
                               int dx, int dy, int dw, int dh)
{
	if (dw <= 0 || dh <= 0 || !bm || !bm->pixels || bm->width <= 0 || bm->height <= 0)
		return;

	int clip_x0 = dst->clip.x;
	int clip_y0 = dst->clip.y;
	int clip_x1 = dst->clip.x + dst->clip.w;
	int clip_y1 = dst->clip.y + dst->clip.h;
	if (clip_x0 < 0) clip_x0 = 0;
	if (clip_y0 < 0) clip_y0 = 0;
	if (clip_x1 > dst->width) clip_x1 = dst->width;
	if (clip_y1 > dst->height) clip_y1 = dst->height;

	int x0 = (dx > clip_x0) ? dx : clip_x0;
	int y0 = (dy > clip_y0) ? dy : clip_y0;
	int x1 = (dx + dw < clip_x1) ? (dx + dw) : clip_x1;
	int y1 = (dy + dh < clip_y1) ? (dy + dh) : clip_y1;
	if (x0 >= x1 || y0 >= y1)
		return;

	int sw = bm->width;
	int sh = bm->height;
	bool opaque = bm->opaque;

	for (int py = y0; py < y1; py++) {
		int sy = (int)(((int64_t)(py - dy) * sh) / dh);
		if (sy < 0) sy = 0;
		if (sy >= sh) sy = sh - 1;
		const uint32_t *srow = bm->pixels + (size_t)sy * (size_t)sw;
		uint32_t *drow = dst->pixels + (size_t)py * (size_t)dst->width;

		if (dw == sw && opaque) {
			memcpy(drow + x0, srow + (x0 - dx), (size_t)(x1 - x0) * 4u);
			continue;
		}
		for (int px = x0; px < x1; px++) {
			int sx = (dw == sw) ? (px - dx) : (int)(((int64_t)(px - dx) * sw) / dw);
			if (sx < 0) sx = 0;
			if (sx >= sw) sx = sw - 1;
			uint32_t sp = srow[sx];
			uint32_t a = sp >> 24;
			if (a == 0xFF || opaque) {
				drow[px] = sp | 0xFF000000u;
			} else if (a > 0) {
				drow[px] = gfx_blend(sp, drow[px]);
			}
		}
	}
}

static nserror plot_bitmap(const struct redraw_context *ctx,
                           struct bitmap *vbm,
                           int x, int y,
                           int width, int height,
                           colour bg,
                           bitmap_flags_t flags)
{
	(void)bg;
	struct manios_bitmap *bm = (struct manios_bitmap *)vbm;
	if (!bm || width <= 0 || height <= 0)
		return NSERROR_OK;

	struct manios_plot_ctx *pc = (struct manios_plot_ctx *)ctx->priv;
	int dx = pc->ox + x;
	int dy = pc->oy + y;

	bool rx = (flags & BITMAPF_REPEAT_X) != 0;
	bool ry = (flags & BITMAPF_REPEAT_Y) != 0;

	if (!rx && !ry) {
		blit_scaled_single(pc->c, bm, dx, dy, width, height);
		return NSERROR_OK;
	}

	int cx0 = pc->c->clip.x;
	int cy0 = pc->c->clip.y;
	int cx1 = pc->c->clip.x + pc->c->clip.w;
	int cy1 = pc->c->clip.y + pc->c->clip.h;
	if (cx0 >= cx1 || cy0 >= cy1)
		return NSERROR_OK;

	int start_x = dx;
	int end_x = dx + width;
	if (rx) {
		int rem = (cx0 - dx) % width;
		if (rem < 0) rem += width;
		start_x = cx0 - rem;
		end_x = cx1;
	}

	int start_y = dy;
	int end_y = dy + height;
	if (ry) {
		int rem = (cy0 - dy) % height;
		if (rem < 0) rem += height;
		start_y = cy0 - rem;
		end_y = cy1;
	}

	for (int ty = start_y; ty < end_y; ty += height) {
		for (int tx = start_x; tx < end_x; tx += width) {
			blit_scaled_single(pc->c, bm, tx, ty, width, height);
		}
	}
	return NSERROR_OK;
}

static void draw_mono_char(struct gfx_canvas *c, int x, int y,
                           unsigned char ch, gfx_color col, int scale)
{
	char tmp[2] = { (char)ch, '\0' };
	gfx_text(c, x, y, tmp, col, scale);
}

static nserror plot_text(const struct redraw_context *ctx,
                         const plot_font_style_t *fstyle,
                         int x, int y,
                         const char *text,
                         size_t length)
{
	if (!fstyle || !text || length == 0 || fstyle->foreground == NS_TRANSPARENT)
		return NSERROR_OK;

	struct manios_plot_ctx *pc = (struct manios_plot_ctx *)ctx->priv;
	struct gfx_canvas *c = pc->c;
	if (!c || !c->pixels)
		return NSERROR_OK;

	struct manios_font_spec sp = pick_font(fstyle);
	gfx_color col = ns_to_gfx(fstyle->foreground);
	int cx = pc->ox + x;
	int top_y = pc->oy + y - sp.ascent;
	const char *p = text;
	const char *end = text + length;

	if (sp.mono) {
		while (p < end && *p) {
			unsigned char ch = bf_next_ascii(&p, end);
			if (ch >= 32 && ch <= 126) {
				draw_mono_char(c, cx, top_y, ch, col, sp.mono_scale);
				cx += GFX_CELL_W * sp.mono_scale;
			}
		}
		return NSERROR_OK;
	}

	int clip_x0 = c->clip.x;
	int clip_y0 = c->clip.y;
	int clip_x1 = c->clip.x + c->clip.w;
	int clip_y1 = c->clip.y + c->clip.h;
	if (clip_x0 < 0) clip_x0 = 0;
	if (clip_y0 < 0) clip_y0 = 0;
	if (clip_x1 > c->width) clip_x1 = c->width;
	if (clip_y1 > c->height) clip_y1 = c->height;

	const struct bf_glyph *gt = bf_faces[sp.bf_id].glyphs;
	uint32_t fr = GFX_R(col), fg = GFX_G(col), fb = GFX_B(col);

	while (p < end && *p) {
		unsigned char ch = bf_next_ascii(&p, end);
		if (ch < 32 || ch > 126)
			continue;
		const struct bf_glyph *g = &gt[ch - 32];
		if (g->w > 0 && g->h > 0) {
			int gx0 = cx + g->xoff;
			int gy0 = top_y + g->yoff;
			if (gx0 < clip_x1 && gx0 + g->w > clip_x0 &&
			    gy0 < clip_y1 && gy0 + g->h > clip_y0) {
				const uint8_t *src = bf_atlas + g->off;
				int w = g->w, h = g->h;
				for (int row = 0; row < h; row++) {
					int py = gy0 + row;
					if (py < clip_y0 || py >= clip_y1)
						continue;
					uint32_t *dst = c->pixels + (size_t)py * (size_t)c->width;
					int base = row * w;
					for (int rx = 0; rx < w; rx++) {
						int px = gx0 + rx;
						if (px < clip_x0 || px >= clip_x1)
							continue;
						int idx = base + rx;
						uint8_t byte = src[idx >> 1];
						uint32_t nib = (idx & 1) ? (byte & 0x0Fu) : (byte >> 4);
						if (!nib)
							continue;
						uint32_t a = nib * 17u;
						if (a >= 250u) {
							dst[px] = 0xFF000000u | (fr << 16) | (fg << 8) | fb;
						} else {
							uint32_t bgp = dst[px];
							uint32_t ia = 255u - a;
							uint32_t r = (fr * a + GFX_R(bgp) * ia + 127u) / 255u;
							uint32_t gr = (fg * a + GFX_G(bgp) * ia + 127u) / 255u;
							uint32_t b = (fb * a + GFX_B(bgp) * ia + 127u) / 255u;
							dst[px] = 0xFF000000u | (r << 16) | (gr << 8) | b;
						}
					}
				}
			}
		}
		cx += g->adv;
	}
	return NSERROR_OK;
}

static const struct plotter_table manios_plotters = {
	.clip = plot_clip,
	.arc = plot_arc,
	.disc = plot_disc,
	.line = plot_line,
	.rectangle = plot_rectangle,
	.polygon = plot_polygon,
	.path = plot_path,
	.bitmap = plot_bitmap,
	.text = plot_text,
	.option_knockout = true,
};

/* -------------------------------------------------------------------------
 * Resource & Filetype Fetch Table
 * ------------------------------------------------------------------------- */

static const char *manios_fetch_filetype(const char *unix_path)
{
	if (!unix_path)
		return "application/octet-stream";
	size_t l = strlen(unix_path);
	if (l >= 4 && strcasecmp(unix_path + l - 4, ".css") == 0) return "text/css";
	if (l >= 5 && strcasecmp(unix_path + l - 5, ".html") == 0) return "text/html";
	if (l >= 4 && strcasecmp(unix_path + l - 4, ".htm") == 0) return "text/html";
	if (l >= 3 && strcasecmp(unix_path + l - 3, ".js") == 0) return "application/javascript";
	if (l >= 4 && strcasecmp(unix_path + l - 4, ".png") == 0) return "image/png";
	if (l >= 4 && strcasecmp(unix_path + l - 4, ".jpg") == 0) return "image/jpeg";
	if (l >= 5 && strcasecmp(unix_path + l - 5, ".jpeg") == 0) return "image/jpeg";
	if (l >= 4 && strcasecmp(unix_path + l - 4, ".gif") == 0) return "image/gif";
	if (l >= 5 && strcasecmp(unix_path + l - 5, ".webp") == 0) return "image/webp";
	if (l >= 4 && strcasecmp(unix_path + l - 4, ".bmp") == 0) return "image/bmp";
	if (l >= 4 && strcasecmp(unix_path + l - 4, ".svg") == 0) return "image/svg+xml";
	if (l >= 4 && strcasecmp(unix_path + l - 4, ".ico") == 0) return "image/x-icon";
	if (l >= 4 && strcasecmp(unix_path + l - 4, ".txt") == 0) return "text/plain";
	return "text/html";
}

static bool find_netsurf_resource(const char *path, char *out, size_t out_sz)
{
	if (!path || !out || out_sz == 0)
		return false;
	snprintf(out, out_sz, "/boot/share/netsurf/%s", path);
	FILE *f = fopen(out, "rb");
	if (f) { fclose(f); return true; }
	snprintf(out, out_sz, "/share/netsurf/%s", path);
	f = fopen(out, "rb");
	if (f) { fclose(f); return true; }
	DIR *d = opendir("/n");
	if (d) {
		struct dirent *e;
		while ((e = readdir(d)) != NULL) {
			if (e->d_name[0] == '.')
				continue;
			snprintf(out, out_sz, "/n/%s/manios/pkg/share/netsurf/%s", e->d_name, path);
			f = fopen(out, "rb");
			if (f) { fclose(f); closedir(d); return true; }
		}
		closedir(d);
	}
	return false;
}

static nsurl *manios_get_resource_url(const char *path)
{
	if (!path)
		return NULL;
	char full[256], buf[272];
	if (find_netsurf_resource(path, full, sizeof(full)))
		snprintf(buf, sizeof(buf), "file://%s", full);
	else
		snprintf(buf, sizeof(buf), "file:///boot/share/netsurf/%s", path);
	nsurl *url = NULL;
	if (nsurl_create(buf, &url) != NSERROR_OK)
		return NULL;
	return url;
}

static nserror manios_get_resource_data(const char *path,
                                        const uint8_t **data,
                                        size_t *data_len)
{
	if (!path || !data || !data_len)
		return NSERROR_BAD_PARAMETER;
	char full[256];
	if (!find_netsurf_resource(path, full, sizeof(full)))
		return NSERROR_NOT_FOUND;
	FILE *f = fopen(full, "rb");
	if (!f)
		return NSERROR_NOT_FOUND;

	if (fseek(f, 0, SEEK_END) != 0) {
		fclose(f);
		return NSERROR_NOT_FOUND;
	}
	long sz = ftell(f);
	if (sz < 0 || sz > 2 * 1024 * 1024) {
		fclose(f);
		return NSERROR_NOT_FOUND;
	}
	rewind(f);

	uint8_t *buf = malloc((size_t)sz + 1u);
	if (!buf) {
		fclose(f);
		return NSERROR_NOMEM;
	}
	size_t rd = fread(buf, 1, (size_t)sz, f);
	fclose(f);
	buf[rd] = 0;

	*data = buf;
	*data_len = rd;
	return NSERROR_OK;
}

static nserror manios_release_resource_data(const uint8_t *data)
{
	free((void *)data);
	return NSERROR_OK;
}

static struct gui_fetch_table manios_fetch_table = {
	.filetype = manios_fetch_filetype,
	.get_resource_url = manios_get_resource_url,
	.get_resource_data = manios_get_resource_data,
	.release_resource_data = manios_release_resource_data,
};

/* -------------------------------------------------------------------------
 * Timer Scheduler & Misc Table
 * ------------------------------------------------------------------------- */

struct ns_timer {
	bool active;
	uint32_t due_ms;
	void (*cb)(void *);
	void *p;
};

static struct ns_timer g_timers[MAX_TIMERS];
static bool g_quit_requested = false;

static nserror manios_schedule(int t, void (*callback)(void *p), void *p)
{
	/* Remove any existing matching timer first (per NetSurf spec) */
	for (int i = 0; i < MAX_TIMERS; i++) {
		if (g_timers[i].active && g_timers[i].cb == callback && g_timers[i].p == p) {
			g_timers[i].active = false;
		}
	}
	if (t < 0)
		return NSERROR_OK;

	for (int i = 0; i < MAX_TIMERS; i++) {
		if (!g_timers[i].active) {
			g_timers[i].active = true;
			g_timers[i].due_ms = uptime_ms() + (uint32_t)t;
			g_timers[i].cb = callback;
			g_timers[i].p = p;
			return NSERROR_OK;
		}
	}
	return NSERROR_NOMEM;
}

static void manios_quit(void)
{
	g_quit_requested = true;
}

static struct gui_misc_table manios_misc_table = {
	.schedule = manios_schedule,
	.quit = manios_quit,
};

static void (*g_slow_cb)(void *) = NULL;

static void run_due_timers(void)
{
	uint32_t start_ms = uptime_ms();
	uint32_t now = start_ms;
	bool ran_slow = false;

	for (int run = 0; run < 48; run++) {
		int pick = -1;
		/* First pass: always pick a fast (non-network) due timer so DOM->box
		 * conversion, CSS layout, and reformat never starve behind HTTP I/O. */
		for (int i = 0; i < MAX_TIMERS; i++) {
			if (!g_timers[i].active)
				continue;
			if ((int32_t)(now - g_timers[i].due_ms) >= 0) {
				if (g_slow_cb && g_timers[i].cb == g_slow_cb)
					continue;
				if (pick < 0 ||
				    (int32_t)(g_timers[i].due_ms - g_timers[pick].due_ms) < 0) {
					pick = i;
				}
			}
		}
		/* Second pass: if no fast timers are due and we haven't run a slow
		 * network poll yet this tick, run at most one slow timer. */
		if (pick < 0 && !ran_slow) {
			for (int i = 0; i < MAX_TIMERS; i++) {
				if (!g_timers[i].active)
					continue;
				if ((int32_t)(now - g_timers[i].due_ms) >= 0) {
					pick = i;
					break;
				}
			}
		}
		if (pick < 0)
			break;

		void (*cb)(void *) = g_timers[pick].cb;
		void *p = g_timers[pick].p;
		g_timers[pick].active = false;

		uint32_t t0 = uptime_ms();
		if (cb)
			cb(p);
		now = uptime_ms();
		if ((now - t0) >= 50u) {
			g_slow_cb = cb;
			ran_slow = true;
			/* Yield immediately so ManiDE repaints & processes input */
			break;
		}
		if ((now - start_ms) >= 80u)
			break;
	}
}

/* -------------------------------------------------------------------------
 * GUI Window & ManiDE App State
 * ------------------------------------------------------------------------- */

struct gui_window {
	struct browser_window *bw;
	bool is_primary;
	int scroll_x;
	int scroll_y;
	int content_w;
	int content_h;
	bool dirty;
	bool loading;
	bool caret_visible;
	int caret_x, caret_y, caret_h;
};

struct manios_app {
	struct ui *ui;
	struct ui_widget *btn_back;
	struct ui_widget *btn_fwd;
	struct ui_widget *btn_reload;
	struct ui_widget *entry_url;
	struct ui_widget *viewport;
	struct ui_widget *lbl_status;
	struct gui_window *gw;
	bool dragging_sb;
	int sb_drag_off;
	bool mouse_down_in_page;
	int press_x, press_y;
	bool dragging_page;
};

static struct manios_app g_app;

static int vp_content_w(void)
{
	int w = g_app.viewport ? (g_app.viewport->r.w - SCROLLBAR_W) : 760;
	return (w < 100) ? 100 : w;
}

static int vp_content_h(void)
{
	int h = g_app.viewport ? g_app.viewport->r.h : 460;
	return (h < 100) ? 100 : h;
}

static void clamp_scroll(struct gui_window *gw)
{
	if (!gw) return;
	int max_x = gw->content_w - vp_content_w();
	int max_y = gw->content_h - vp_content_h();
	if (max_x < 0) max_x = 0;
	if (max_y < 0) max_y = 0;
	gw->scroll_x = clamp_i(gw->scroll_x, 0, max_x);
	gw->scroll_y = clamp_i(gw->scroll_y, 0, max_y);
}

static void update_nav_buttons(void)
{
	if (!g_app.gw || !g_app.gw->bw)
		return;
	ui_set_enabled(g_app.btn_back, browser_window_history_back_available(g_app.gw->bw));
	ui_set_enabled(g_app.btn_fwd, browser_window_history_forward_available(g_app.gw->bw));
}

static struct gui_window *gw_create(struct browser_window *bw,
                                    struct gui_window *existing,
                                    gui_window_create_flags flags)
{
	(void)existing;
	(void)flags;

	struct gui_window *gw = calloc(1, sizeof(*gw));
	if (!gw)
		return NULL;
	gw->bw = bw;
	if (!g_app.gw) {
		gw->is_primary = true;
		g_app.gw = gw;
	}
	gw->dirty = true;
	return gw;
}

static void gw_destroy(struct gui_window *gw)
{
	if (!gw)
		return;
	if (g_app.gw == gw)
		g_app.gw = NULL;
	free(gw);
}

static nserror gw_invalidate(struct gui_window *gw, const struct rect *rect)
{
	(void)rect;
	if (gw)
		gw->dirty = true;
	return NSERROR_OK;
}

static bool gw_get_scroll(struct gui_window *gw, int *sx, int *sy)
{
	if (!gw) return false;
	*sx = gw->scroll_x;
	*sy = gw->scroll_y;
	return true;
}

static nserror gw_set_scroll(struct gui_window *gw, const struct rect *rect)
{
	if (!gw || !rect)
		return NSERROR_BAD_PARAMETER;
	gw->scroll_x = rect->x0;
	gw->scroll_y = rect->y0;
	clamp_scroll(gw);
	gw->dirty = true;
	return NSERROR_OK;
}

static nserror gw_get_dimensions(struct gui_window *gw, int *width, int *height)
{
	(void)gw;
	*width = vp_content_w();
	*height = vp_content_h();
	return NSERROR_OK;
}

static nserror gw_event(struct gui_window *gw, enum gui_window_event event)
{
	if (!gw)
		return NSERROR_OK;
	switch (event) {
	case GW_EVENT_UPDATE_EXTENT:
		if (gw->bw) {
			browser_window_get_extents(gw->bw, true, &gw->content_w, &gw->content_h);
			clamp_scroll(gw);
			gw->dirty = true;
		}
		break;
	case GW_EVENT_REMOVE_CARET:
		gw->caret_visible = false;
		gw->dirty = true;
		break;
	case GW_EVENT_START_THROBBER:
		gw->loading = true;
		if (gw->is_primary) {
			extern void manios_css_reset_vars(void);
			manios_css_reset_vars();
			if (g_app.btn_reload)
				ui_set_text(g_app.btn_reload, "X");
		}
		break;
	case GW_EVENT_STOP_THROBBER:
		gw->loading = false;
		if (gw->is_primary && g_app.btn_reload)
			ui_set_text(g_app.btn_reload, "R");
		if (gw->is_primary)
			update_nav_buttons();
		gw->dirty = true;
		break;
	case GW_EVENT_NEW_CONTENT:
		gw->scroll_x = 0;
		gw->scroll_y = 0;
		if (gw->is_primary)
			update_nav_buttons();
		gw->dirty = true;
		break;
	default:
		break;
	}
	return NSERROR_OK;
}

static void gw_set_title(struct gui_window *gw, const char *title)
{
	if (!gw || !gw->is_primary || !g_app.ui)
		return;
	char buf[128];
	if (title && title[0])
		snprintf(buf, sizeof(buf), "%.96s - NetSurf", title);
	else
		snprintf(buf, sizeof(buf), "NetSurf");
	ui_set_title(g_app.ui, buf);
}

static nserror gw_set_url(struct gui_window *gw, struct nsurl *url)
{
	if (gw && gw->is_primary && url && g_app.entry_url) {
		ui_set_text(g_app.entry_url, nsurl_access(url));
		update_nav_buttons();
	}
	return NSERROR_OK;
}

static void gw_set_status(struct gui_window *gw, const char *text)
{
	if (gw && gw->is_primary && g_app.lbl_status) {
		ui_set_text(g_app.lbl_status, text ? text : "");
	}
}

static void gw_place_caret(struct gui_window *gw, int x, int y, int height,
                           const struct rect *clip)
{
	(void)clip;
	if (!gw) return;
	gw->caret_visible = true;
	gw->caret_x = x;
	gw->caret_y = y;
	gw->caret_h = (height > 0) ? height : 16;
	gw->dirty = true;
}

static struct gui_window_table manios_window_table = {
	.create = gw_create,
	.destroy = gw_destroy,
	.invalidate = gw_invalidate,
	.get_scroll = gw_get_scroll,
	.set_scroll = gw_set_scroll,
	.get_dimensions = gw_get_dimensions,
	.event = gw_event,
	.set_title = gw_set_title,
	.set_url = gw_set_url,
	.set_status = gw_set_status,
	.place_caret = gw_place_caret,
};

/* -------------------------------------------------------------------------
 * Navigation Helpers & Toolbar Callbacks
 * ------------------------------------------------------------------------- */

static void navigate_input(const char *raw)
{
	if (!raw || !g_app.gw || !g_app.gw->bw)
		return;
	while (*raw && isspace((unsigned char)*raw))
		raw++;
	if (!*raw)
		return;

	char urlbuf[1024];
	if (strstr(raw, "://") != NULL ||
	    strncasecmp(raw, "about:", 6) == 0 ||
	    strncasecmp(raw, "data:", 5) == 0 ||
	    strncasecmp(raw, "file:", 5) == 0) {
		snprintf(urlbuf, sizeof(urlbuf), "%s", raw);
	} else if (strchr(raw, ' ') == NULL && strchr(raw, '.') != NULL) {
		snprintf(urlbuf, sizeof(urlbuf), "https://%s", raw);
	} else {
		/* Treat as DuckDuckGo HTML search query */
		size_t pos = (size_t)snprintf(urlbuf, sizeof(urlbuf),
		                              "https://html.duckduckgo.com/html/?q=");
		for (const char *s = raw; *s && pos + 4 < sizeof(urlbuf); s++) {
			unsigned char ch = (unsigned char)*s;
			if (isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
				urlbuf[pos++] = (char)ch;
			} else if (ch == ' ') {
				urlbuf[pos++] = '+';
			} else {
				pos += (size_t)snprintf(urlbuf + pos, sizeof(urlbuf) - pos,
				                        "%%%02X", ch);
			}
		}
		urlbuf[pos] = '\0';
	}

	nsurl *url = NULL;
	if (nsurl_create(urlbuf, &url) == NSERROR_OK && url) {
		browser_window_navigate(g_app.gw->bw, url, NULL,
		                        BW_NAVIGATE_HISTORY, NULL, NULL, NULL);
		nsurl_unref(url);
		if (g_app.viewport)
			ui_focus(g_app.viewport);
	}
}

static void on_back(struct ui_widget *w, void *arg)
{
	(void)w; (void)arg;
	if (g_app.gw && g_app.gw->bw)
		browser_window_history_back(g_app.gw->bw, false);
}

static void on_fwd(struct ui_widget *w, void *arg)
{
	(void)w; (void)arg;
	if (g_app.gw && g_app.gw->bw)
		browser_window_history_forward(g_app.gw->bw, false);
}

static void on_reload(struct ui_widget *w, void *arg)
{
	(void)w; (void)arg;
	if (!g_app.gw || !g_app.gw->bw)
		return;
	if (g_app.gw->loading)
		browser_window_stop(g_app.gw->bw);
	else
		browser_window_reload(g_app.gw->bw, false);
}

static void on_home(struct ui_widget *w, void *arg)
{
	(void)w; (void)arg;
	navigate_input(DEFAULT_HOME_URL);
}

static void on_url_submit(struct ui_widget *w, void *arg)
{
	(void)w; (void)arg;
	if (g_app.entry_url)
		navigate_input(ui_get_text(g_app.entry_url));
}

/* -------------------------------------------------------------------------
 * Viewport Custom Widget (Paint, Mouse, Keyboard, Resize)
 * ------------------------------------------------------------------------- */

static void draw_scrollbar(struct gfx_canvas *c, struct gfx_rect vr, struct gui_window *gw)
{
	int sbx = vr.x + vr.w - SCROLLBAR_W;
	struct gfx_rect track = { sbx, vr.y, SCROLLBAR_W, vr.h };
	gfx_fill(c, track, GFX_RGB(0xE8, 0xEC, 0xF0));
	gfx_vline(c, sbx, vr.y, vr.h, GFX_RGB(0xC8, 0xD0, 0xD8));

	int ch = gw ? gw->content_h : vr.h;
	if (ch <= vr.h)
		return;
	int thumb_h = (vr.h * vr.h) / ch;
	if (thumb_h < 20) thumb_h = 20;
	if (thumb_h > vr.h - 4) thumb_h = vr.h - 4;
	int max_s = ch - vr.h;
	int track_span = vr.h - thumb_h - 4;
	int thumb_y = vr.y + 2 + (max_s > 0 ? (gw->scroll_y * track_span) / max_s : 0);
	gfx_fill(c, (struct gfx_rect){ sbx + 2, thumb_y, SCROLLBAR_W - 4, thumb_h },
	         GFX_RGB(0x8A, 0x98, 0xA8));
}

static void vp_paint(struct ui_widget *w, struct gfx_canvas *c, void *arg)
{
	(void)arg;
	struct gui_window *gw = g_app.gw;
	struct gfx_rect vr = w->r;
	struct gfx_rect page_r = { vr.x, vr.y, vr.w - SCROLLBAR_W, vr.h };
	if (page_r.w < 1) page_r.w = 1;

	/* Fill background white before NetSurf redraw */
	gfx_set_clip(c, vr);
	gfx_fill(c, page_r, GFX_RGB(0xFF, 0xFF, 0xFF));

	if (gw && gw->bw && browser_window_redraw_ready(gw->bw)) {
		struct manios_plot_ctx pc = {
			.c = c,
			.vp_clip = gfx_intersect(c->clip, page_r),
			.ox = vr.x,
			.oy = vr.y,
		};
		struct redraw_context ctx = {
			.interactive = true,
			.background_images = true,
			.plot = &manios_plotters,
			.priv = &pc,
		};
		struct rect clip = {
			.x0 = 0,
			.y0 = 0,
			.x1 = page_r.w,
			.y1 = page_r.h,
		};
		browser_window_redraw(gw->bw, -gw->scroll_x, -gw->scroll_y, &clip, &ctx);

		if (gw->caret_visible) {
			gfx_set_clip(c, page_r);
			int cx = vr.x + gw->caret_x - gw->scroll_x;
			int cy = vr.y + gw->caret_y - gw->scroll_y;
			gfx_vline(c, cx, cy, gw->caret_h, GFX_RGB(0x10, 0x10, 0x10));
		}
	}

	gfx_set_clip(c, vr);
	draw_scrollbar(c, vr, gw);
	if (gw)
		gw->dirty = false;
}

static void vp_mouse(struct ui_widget *w, enum ui_mouse what,
                     int x, int y, int buttons, void *arg)
{
	(void)arg;
	struct gui_window *gw = g_app.gw;
	if (!gw || !gw->bw)
		return;

	int pw = w->r.w - SCROLLBAR_W;
	int ph = w->r.h;

	/* Scrollbar drag handling */
	if (what == UI_PRESS && x >= pw) {
		g_app.dragging_sb = true;
		int max_s = gw->content_h - ph;
		if (max_s > 0 && ph > 24) {
			gw->scroll_y = (y * max_s) / ph;
			clamp_scroll(gw);
			ui_redraw(w);
		}
		return;
	}
	if (g_app.dragging_sb) {
		if (what == UI_DRAG) {
			int max_s = gw->content_h - ph;
			if (max_s > 0 && ph > 24) {
				gw->scroll_y = (y * max_s) / ph;
				clamp_scroll(gw);
				ui_redraw(w);
			}
		} else if (what == UI_RELEASE) {
			g_app.dragging_sb = false;
		}
		return;
	}

	int cx = x + gw->scroll_x;
	int cy = y + gw->scroll_y;

	if (what == UI_PRESS) {
		ui_focus(w);
		g_app.mouse_down_in_page = true;
		g_app.dragging_page = false;
		g_app.press_x = cx;
		g_app.press_y = cy;
		browser_mouse_state st = (buttons & 2) ? BROWSER_MOUSE_PRESS_2 : BROWSER_MOUSE_PRESS_1;
		browser_window_mouse_click(gw->bw, st, cx, cy);
	} else if (what == UI_DRAG && g_app.mouse_down_in_page) {
		if (!g_app.dragging_page &&
		    (abs(cx - g_app.press_x) > 4 || abs(cy - g_app.press_y) > 4)) {
			g_app.dragging_page = true;
			browser_window_mouse_click(gw->bw, BROWSER_MOUSE_DRAG_1,
			                           g_app.press_x, g_app.press_y);
		}
		if (g_app.dragging_page) {
			browser_window_mouse_track(gw->bw,
			                           BROWSER_MOUSE_HOLDING_1 | BROWSER_MOUSE_DRAG_ON,
			                           cx, cy);
		}
	} else if (what == UI_RELEASE && g_app.mouse_down_in_page) {
		g_app.mouse_down_in_page = false;
		if (g_app.dragging_page) {
			g_app.dragging_page = false;
			browser_window_mouse_track(gw->bw, BROWSER_MOUSE_HOVER, cx, cy);
		} else {
			browser_mouse_state st = (buttons & 2) ? BROWSER_MOUSE_CLICK_2 : BROWSER_MOUSE_CLICK_1;
			browser_window_mouse_click(gw->bw, st, cx, cy);
		}
	} else if (what == UI_MOVE) {
		browser_window_mouse_track(gw->bw, BROWSER_MOUSE_HOVER, cx, cy);
	}

	if (gw->dirty)
		ui_redraw(w);
}

static bool vp_key(struct ui_widget *w, int key, void *arg)
{
	(void)arg;
	struct gui_window *gw = g_app.gw;
	if (!gw || !gw->bw)
		return false;

	/* Map special keys for NetSurf input widgets (caret / forms) */
	uint32_t nskey = 0;
	if (key >= 32 && key <= 126) nskey = (uint32_t)key;
	else if (key == '\b' || key == 127) nskey = NS_KEY_DELETE_LEFT;
	else if (key == ZKT_KEY_DELETE) nskey = NS_KEY_DELETE_RIGHT;
	else if (key == '\r' || key == '\n') nskey = NS_KEY_CR;
	else if (key == '\t') nskey = NS_KEY_TAB;
	else if (key == 27) nskey = NS_KEY_ESCAPE;
	else if (key == ZKT_KEY_LEFT) nskey = NS_KEY_LEFT;
	else if (key == ZKT_KEY_RIGHT) nskey = NS_KEY_RIGHT;
	else if (key == ZKT_KEY_UP) nskey = NS_KEY_UP;
	else if (key == ZKT_KEY_DOWN) nskey = NS_KEY_DOWN;
	else if (key == ZKT_KEY_HOME) nskey = NS_KEY_LINE_START;
	else if (key == ZKT_KEY_END) nskey = NS_KEY_LINE_END;
	else if (key == ZKT_KEY_PGUP) nskey = NS_KEY_PAGE_UP;
	else if (key == ZKT_KEY_PGDN) nskey = NS_KEY_PAGE_DOWN;

	if (nskey != 0 && browser_window_key_press(gw->bw, nskey)) {
		if (gw->dirty)
			ui_redraw(w);
		return true;
	}

	/* Fallback: viewport scrolling */
	int ph = vp_content_h();
	int old_x = gw->scroll_x, old_y = gw->scroll_y;
	if (key == ZKT_KEY_DOWN || key == 'j') gw->scroll_y += 40;
	else if (key == ZKT_KEY_UP || key == 'k') gw->scroll_y -= 40;
	else if (key == ZKT_KEY_PGDN || key == ' ') gw->scroll_y += ph - 48;
	else if (key == ZKT_KEY_PGUP) gw->scroll_y -= ph - 48;
	else if (key == ZKT_KEY_HOME) gw->scroll_y = 0;
	else if (key == ZKT_KEY_END) gw->scroll_y = gw->content_h;
	else if (key == ZKT_KEY_RIGHT) gw->scroll_x += 40;
	else if (key == ZKT_KEY_LEFT) gw->scroll_x -= 40;
	else return false;

	clamp_scroll(gw);
	if (gw->scroll_x != old_x || gw->scroll_y != old_y) {
		ui_redraw(w);
		return true;
	}
	return false;
}

static void vp_resized(struct ui_widget *w, void *arg)
{
	(void)w; (void)arg;
	if (g_app.gw && g_app.gw->bw) {
		browser_window_schedule_reformat(g_app.gw->bw);
	}
}

static const struct ui_custom VP_OPS = {
	.paint = vp_paint,
	.key = vp_key,
	.mouse = vp_mouse,
	.resized = vp_resized,
	.focusable = true,
};

static bool on_global_key(struct ui *ui, int key, void *arg)
{
	(void)ui; (void)arg;
	if (key == 12) { /* Ctrl+L: focus URL entry */
		if (g_app.entry_url)
			ui_focus(g_app.entry_url);
		return true;
	}
	if (key == 18) { /* Ctrl+R: reload */
		if (g_app.gw && g_app.gw->bw)
			browser_window_reload(g_app.gw->bw, false);
		return true;
	}
	return false;
}

static void on_ns_tick(struct ui *ui, void *arg)
{
	(void)arg;
	run_due_timers();
	if (g_quit_requested) {
		ui_quit(ui);
		return;
	}
	if (g_app.gw && g_app.gw->dirty && g_app.viewport) {
		ui_redraw(g_app.viewport);
	}
}

/* -------------------------------------------------------------------------
 * NetSurf Option Defaults & Entry Point
 * ------------------------------------------------------------------------- */

static nserror manios_set_defaults(struct nsoption_s *defaults)
{
	nsoption_setnull_charp(homepage_url, strdup(DEFAULT_HOME_URL));
	nsoption_set_int(font_size, 115);      /* ~15px default body matching BF_BODY */
	nsoption_set_int(font_min_size, 85);
	nsoption_set_int(memory_cache_size, 8 * 1024 * 1024);
	nsoption_set_uint(disc_cache_size, 0);
	nsoption_set_int(max_fetchers, 64);
	nsoption_set_int(max_fetchers_per_host, 32);
	nsoption_set_bool(core_select_menu, true);
	nsoption_set_bool(animate_images, false);
	nsoption_set_bool(enable_javascript, false);
	return NSERROR_OK;
}

int main(int argc, char **argv)
{
	nslog_init(NULL, &argc, argv);
	const char *start_url = (argc > 1 && argv[1] && argv[1][0]) ? argv[1] : DEFAULT_HOME_URL;

	/* Open ManiDE window first so viewport dimensions are known when NetSurf lays out */
	memset(&g_app, 0, sizeof(g_app));
	g_app.ui = ui_open("NetSurf", 780, 540);
	if (!g_app.ui) {
		fprintf(stderr, "netsurf: failed to open ManiDE window\n");
		return 1;
	}

	struct ui_widget *root = ui_root(g_app.ui);
	ui_set_padding(root, 2);

	/* Toolbar */
	struct ui_widget *bar = ui_hbox(root, 3);
	ui_set_padding(bar, 2);
	g_app.btn_back = ui_button(bar, "<", on_back, NULL);
	g_app.btn_fwd = ui_button(bar, ">", on_fwd, NULL);
	g_app.btn_reload = ui_button(bar, "R", on_reload, NULL);
	ui_button(bar, "Home", on_home, NULL);
	g_app.entry_url = ui_entry(bar, start_url, 1023, on_url_submit, NULL);
	ui_set_expand(g_app.entry_url, 1);
	ui_button(bar, "Go", on_url_submit, NULL);
	ui_set_enabled(g_app.btn_back, false);
	ui_set_enabled(g_app.btn_fwd, false);

	/* Main viewport */
	g_app.viewport = ui_custom(root, &VP_OPS, NULL);
	ui_set_expand(g_app.viewport, 1);
	ui_set_size(g_app.viewport, 400, 300);

	/* Status bar */
	g_app.lbl_status = ui_label(root, "Starting NetSurf 3.11...");
	ui_set_text_color(g_app.lbl_status, ui_theme.dim);

	/* Perform initial layout so g_app.viewport->r has real dimensions */
	ui_update(g_app.ui);
	ui_on_key(g_app.ui, on_global_key, NULL);

	/* Register NetSurf frontend tables */
	static struct netsurf_table manios_table = {
		.misc = &manios_misc_table,
		.window = &manios_window_table,
		.fetch = &manios_fetch_table,
		.bitmap = &manios_bitmap_table,
		.layout = &manios_layout_table,
	};

	/* Match ManiOS gfx_canvas 32bpp 0xAARRGGBB (little-endian BGRA bytes) */
	bitmap_fmt_t fmt = {
		.layout = BITMAP_LAYOUT_ARGB8888,
		.pma = false,
	};
	bitmap_set_format(&fmt);

	nserror ret = netsurf_register(&manios_table);
	if (ret != NSERROR_OK) {
		fprintf(stderr, "netsurf: netsurf_register failed (%d)\n", (int)ret);
		ui_free(g_app.ui);
		return 1;
	}

	ret = nsoption_init(manios_set_defaults, &nsoptions, &nsoptions_default);
	if (ret != NSERROR_OK) {
		fprintf(stderr, "netsurf: nsoption_init failed (%d)\n", (int)ret);
		ui_free(g_app.ui);
		return 1;
	}

	{
		char msg_path[256];
		if (find_netsurf_resource("Messages", msg_path, sizeof(msg_path)))
			messages_add_from_file(msg_path);
	}

	ret = netsurf_init(NULL);
	if (ret != NSERROR_OK) {
		fprintf(stderr, "netsurf: netsurf_init failed (%d)\n", (int)ret);
		ui_free(g_app.ui);
		return 1;
	}

	nsoption_set_bool(core_select_menu, true);

	/* Create root browser window and navigate to initial URL */
	struct browser_window *bw = NULL;
	nsurl *url = NULL;
	if (nsurl_create(start_url, &url) == NSERROR_OK && url) {
		ret = browser_window_create(BW_CREATE_HISTORY, url, NULL, NULL, &bw);
		nsurl_unref(url);
	} else {
		ret = browser_window_create(BW_CREATE_HISTORY, NULL, NULL, NULL, &bw);
	}

	if (ret != NSERROR_OK || !bw) {
		fprintf(stderr, "netsurf: browser_window_create failed (%d)\n", (int)ret);
		netsurf_exit();
		ui_free(g_app.ui);
		return 1;
	}

	ui_focus(g_app.viewport);
	ui_set_timer(g_app.ui, 20, on_ns_tick, NULL);
	ui_run(g_app.ui);

	browser_window_destroy(bw);
	netsurf_exit();
	nsoption_finalise(nsoptions, nsoptions_default);
	ui_free(g_app.ui);
	return 0;
}
