/* Freestanding integer-only SVG rasterizer for ManiOS BabraiBrowser.
 * Supports: viewBox, width/height, <g> inherited fill/stroke/transform,
 * <rect> (with rx/ry), <circle>, <ellipse>, <line>, <polygon>, <polyline>,
 * and <path> with M/L/H/V/C/S/Q/T/A/Z, exact integer de Casteljau Bezier
 * tessellation, compact SVG number parsing (incl. exponents & tight decimals),
 * and multi-subpath even-odd scanline filling (clean cutouts for glyphs/logos).
 * Zero floating-point arithmetic (-march=i386 -mno-80387 safe). */
#ifndef BABRAI_SVG_DEC_H
#define BABRAI_SVG_DEC_H

#include <ctype.h>
#include <gfx.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Parse a fixed-point number (x16, 28.4) handling compact SVG syntax:
 *   "12.5-3.2", ".5.3", "1.2e-3", "+4px" */
static int svg_parse_fx(const char *s, const char **end)
{
	while (*s == ' ' || *s == '\t' || *s == ',' || *s == '\r' || *s == '\n') s++;
	int neg = 0;
	if (*s == '-') { neg = 1; s++; }
	else if (*s == '+') s++;
	int64_t whole = 0, frac = 0, fdiv = 1;
	bool any = false;
	while (*s >= '0' && *s <= '9') {
		if (whole < 10000000) whole = whole * 10 + (*s - '0');
		s++;
		any = true;
	}
	if (*s == '.') {
		s++;
		while (*s >= '0' && *s <= '9') {
			if (fdiv < 10000) { frac = frac * 10 + (*s - '0'); fdiv *= 10; }
			s++;
			any = true;
		}
	}
	int exp10 = 0;
	if (any && (*s == 'e' || *s == 'E')) {
		const char *es = s + 1;
		int eneg = 0;
		if (*es == '-') { eneg = 1; es++; }
		else if (*es == '+') es++;
		if (*es >= '0' && *es <= '9') {
			s = es;
			while (*s >= '0' && *s <= '9') {
				if (exp10 < 20) exp10 = exp10 * 10 + (*s - '0');
				s++;
			}
			if (eneg) exp10 = -exp10;
		}
	}
	/* Skip unit suffix (px, pt, em, %) only when NOT starting a path command */
	if ((s[0] == 'p' && (s[1] == 'x' || s[1] == 't')) || s[0] == '%') {
		s += (s[0] == '%') ? 1 : 2;
	}
	if (end) *end = s;
	int64_t v = whole * 16 + (frac * 16 + fdiv / 2) / fdiv;
	while (exp10 > 0 && v < 100000000) { v *= 10; exp10--; }
	while (exp10 < 0 && v > 0) { v = (v + 5) / 10; exp10++; }
	if (v > 200000000) v = 200000000;
	return neg ? (int)(-v) : (int)v;
}

static int svg_parse_flag(const char *s, const char **end)
{
	while (*s == ' ' || *s == '\t' || *s == ',' || *s == '\r' || *s == '\n') s++;
	int v = (*s == '1') ? 1 : 0;
	if (*s == '0' || *s == '1') s++;
	if (end) *end = s;
	return v;
}

/* Locate attribute value span [val_start, val_len) directly inside tag without truncating */
static bool svg_attr_span(const char *tag, size_t tag_len, const char *name,
                          const char **val_out, size_t *len_out)
{
	size_t nlen = strlen(name);
	size_t p = 0;
	while (p < tag_len) {
		while (p < tag_len && tag[p] != ' ' && tag[p] != '\t' && tag[p] != '\r' && tag[p] != '\n') {
			if (tag[p] == '"' || tag[p] == '\'') {
				char q = tag[p++];
				while (p < tag_len && tag[p] != q) p++;
				if (p < tag_len) p++;
			} else {
				p++;
			}
		}
		while (p < tag_len && (tag[p] == ' ' || tag[p] == '\t' || tag[p] == '\r' || tag[p] == '\n')) p++;
		if (p + nlen >= tag_len) break;
		bool match = true;
		for (size_t i = 0; i < nlen; i++) {
			if (tolower((unsigned char)tag[p + i]) != tolower((unsigned char)name[i])) {
				match = false;
				break;
			}
		}
		if (match && (tag[p + nlen] == '=' || tag[p + nlen] == ' ')) {
			size_t q = p + nlen;
			while (q < tag_len && tag[q] == ' ') q++;
			if (q >= tag_len || tag[q] != '=') { p++; continue; }
			q++;
			while (q < tag_len && tag[q] == ' ') q++;
			char quot = 0;
			if (q < tag_len && (tag[q] == '"' || tag[q] == '\'')) quot = tag[q++];
			size_t vs = q;
			while (q < tag_len && (quot ? (tag[q] != quot) : (tag[q] != ' ' && tag[q] != '/' && tag[q] != '>')))
				q++;
			*val_out = tag + vs;
			*len_out = q - vs;
			return (q > vs);
		}
	}
	return false;
}

static bool svg_attr(const char *tag, size_t tag_len, const char *name, char *out, size_t cap)
{
	const char *v = NULL;
	size_t vl = 0;
	if (!svg_attr_span(tag, tag_len, name, &v, &vl)) return false;
	if (vl >= cap) vl = cap - 1;
	memcpy(out, v, vl);
	out[vl] = 0;
	return vl > 0;
}

static int svg_hex(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

static bool svg_color(const char *s, gfx_color *out, bool *is_none)
{
	while (*s == ' ' || *s == '\t') s++;
	if (is_none) *is_none = false;
	if (!*s) return false;
	if (strncmp(s, "none", 4) == 0 || strncmp(s, "transparent", 11) == 0) {
		if (is_none) *is_none = true;
		return true;
	}
	if (s[0] == '#') {
		size_t n = 0;
		while (svg_hex(s[1 + n]) >= 0 && n < 8) n++;
		if (n == 3) {
			int r = svg_hex(s[1]) * 17, g = svg_hex(s[2]) * 17, b = svg_hex(s[3]) * 17;
			*out = GFX_RGB(r, g, b);
			return true;
		}
		if (n >= 6) {
			int r = svg_hex(s[1]) * 16 + svg_hex(s[2]);
			int g = svg_hex(s[3]) * 16 + svg_hex(s[4]);
			int b = svg_hex(s[5]) * 16 + svg_hex(s[6]);
			*out = GFX_RGB(r, g, b);
			return true;
		}
		return false;
	}
	if ((s[0] == 'r' || s[0] == 'R') && (s[1] == 'g' || s[1] == 'G') && (s[2] == 'b' || s[2] == 'B')) {
		const char *p = strchr(s, '(');
		if (p) {
			p++;
			int r = atoi(p); while (*p && *p != ',' && *p != ' ') p++; while (*p == ',' || *p == ' ') p++;
			int g = atoi(p); while (*p && *p != ',' && *p != ' ') p++; while (*p == ',' || *p == ' ') p++;
			int b = atoi(p);
			if (r < 0) r = 0;
			if (r > 255) r = 255;
			if (g < 0) g = 0;
			if (g > 255) g = 255;
			if (b < 0) b = 0;
			if (b > 255) b = 255;
			*out = GFX_RGB(r, g, b);
			return true;
		}
	}
	static const struct { const char *n; uint32_t rgb; } tbl[] = {
		{ "white", 0xFFFFFF }, { "black", 0x000000 }, { "red", 0xEF4444 },
		{ "green", 0x22C55E }, { "blue", 0x3B82F6 }, { "orange", 0xFF6600 },
		{ "yellow", 0xFACC15 }, { "gray", 0x64748B }, { "grey", 0x64748B },
		{ "cyan", 0x06B6D4 }, { "purple", 0x8B5CF6 }, { "pink", 0xEC4899 },
		{ "currentcolor", 0x64748B }, { NULL, 0 }
	};
	for (int i = 0; tbl[i].n; i++) {
		size_t l = strlen(tbl[i].n);
		bool eq = true;
		for (size_t j = 0; j < l; j++) {
			if (tolower((unsigned char)s[j]) != tbl[i].n[j]) { eq = false; break; }
		}
		if (eq && (!s[l] || s[l] == ' ' || s[l] == ';')) {
			*out = 0xFF000000u | tbl[i].rgb;
			return true;
		}
	}
	return false;
}

/* Multi-subpath buffer for even-odd filling (supports compound paths with holes!) */
#define SVG_MAX_VERTS 4096
#define SVG_MAX_SUBS  128

struct svg_path {
	int *px;
	int *py;
	int n;
	int sub_start[SVG_MAX_SUBS];
	int sub_len[SVG_MAX_SUBS];
	bool sub_closed[SVG_MAX_SUBS];
	int nsubs;
	int cur_start;
};

static void svg_path_add(struct svg_path *pb, int x, int y)
{
	if (pb->n >= SVG_MAX_VERTS) return;
	if (pb->n > pb->cur_start && pb->px[pb->n - 1] == x && pb->py[pb->n - 1] == y) return;
	pb->px[pb->n] = x;
	pb->py[pb->n] = y;
	pb->n++;
}

static void svg_path_finish_sub(struct svg_path *pb, bool closed)
{
	int len = pb->n - pb->cur_start;
	if (len >= 2 && pb->nsubs < SVG_MAX_SUBS) {
		pb->sub_start[pb->nsubs] = pb->cur_start;
		pb->sub_len[pb->nsubs] = len;
		pb->sub_closed[pb->nsubs] = closed;
		pb->nsubs++;
	}
	pb->cur_start = pb->n;
}

static int svg_parse_unit256(const char *s)
{
	while (*s == ' ' || *s == '\t') s++;
	int v = 0, div = 1;
	while (*s >= '0' && *s <= '9') {
		if (v < 10000) v = v * 10 + (*s - '0');
		s++;
	}
	int frac = 0;
	if (*s == '.') {
		s++;
		while (*s >= '0' && *s <= '9') {
			if (div < 10000) { frac = frac * 10 + (*s - '0'); div *= 10; }
			s++;
		}
	}
	int out;
	if (*s == '%') out = ((v * 256) + (frac * 256) / div + 50) / 100;
	else out = v * 256 + (frac * 256 + div / 2) / div;
	if (out < 0) out = 0;
	if (out > 256) out = 256;
	return out;
}

static uint32_t svg_isqrt64(uint64_t x)
{
	uint64_t r = 0;
	uint64_t bit = (uint64_t)1 << 62;
	while (bit > x) bit >>= 2;
	while (bit != 0) {
		if (x >= r + bit) { x -= r + bit; r = (r >> 1) + bit; }
		else r >>= 1;
		bit >>= 2;
	}
	return (uint32_t)r;
}

static inline void svg_put_px(struct gfx_canvas *cv, int x, int y, gfx_color col)
{
	if (x < 0 || y < 0 || x >= cv->width || y >= cv->height) return;
	uint32_t sa = GFX_A(col);
	if (sa == 0) return;
	if (sa >= 255) {
		cv->pixels[y * cv->width + x] = col;
		return;
	}
	gfx_color dst = cv->pixels[y * cv->width + x];
	uint32_t da = GFX_A(dst);
	uint32_t inv = 255 - sa;
	uint32_t oa = sa + ((da * inv + 127) / 255);
	if (oa == 0) return;
	uint32_t sr = GFX_R(col), sg = GFX_G(col), sb = GFX_B(col);
	uint32_t dr = GFX_R(dst), dg = GFX_G(dst), db = GFX_B(dst);
	uint32_t d_wt = (da * inv + 127) / 255;
	uint32_t or_ = (sr * sa + dr * d_wt + oa / 2) / oa;
	uint32_t og = (sg * sa + dg * d_wt + oa / 2) / oa;
	uint32_t ob = (sb * sa + db * d_wt + oa / 2) / oa;
	if (or_ > 255) or_ = 255;
	if (og > 255) og = 255;
	if (ob > 255) ob = 255;
	if (oa > 255) oa = 255;
	cv->pixels[y * cv->width + x] = GFX_RGBA(or_, og, ob, oa);
}

#define SVG_MAX_GRADS 64
#define SVG_MAX_STOPS 8

struct svg_grad {
	char id[32];
	bool is_radial;
	bool user_space;
	int x1, y1, x2, y2, r; /* 28.4 fixed-point in user/viewBox space */
	int nstops;
	int stop_off[SVG_MAX_STOPS]; /* 0..256 */
	gfx_color stop_col[SVG_MAX_STOPS];
};

static int svg_find_grad(const struct svg_grad *grads, int ngrads, const char *s)
{
	const char *u = strstr(s, "url(");
	if (!u) return -1;
	const char *h = strchr(u + 4, '#');
	if (!h) return -1;
	h++;
	char id[32];
	size_t n = 0;
	while (h[n] && h[n] != ')' && h[n] != '\'' && h[n] != '"' && h[n] != ' ' && n + 1 < sizeof(id)) {
		id[n] = h[n];
		n++;
	}
	id[n] = 0;
	for (int i = 0; i < ngrads; i++) {
		if (strcmp(grads[i].id, id) == 0) return i;
	}
	return -1;
}

static gfx_color svg_sample_grad(const struct svg_grad *gr, int ux, int uy, int elem_alpha)
{
	if (gr->nstops <= 0) return GFX_RGBA(0, 0, 0, (uint32_t)elem_alpha);
	int t = 0;
	if (gr->is_radial) {
		int64_t dx = (int64_t)ux - gr->x1;
		int64_t dy = (int64_t)uy - gr->y1;
		uint32_t d = svg_isqrt64((uint64_t)(dx * dx + dy * dy));
		if (gr->r > 0) t = (int)(((int64_t)d * 256) / gr->r);
	} else {
		int64_t dx = (int64_t)gr->x2 - gr->x1;
		int64_t dy = (int64_t)gr->y2 - gr->y1;
		int64_t len2 = dx * dx + dy * dy;
		if (len2 > 0) {
			int64_t num = ((int64_t)ux - gr->x1) * dx + ((int64_t)uy - gr->y1) * dy;
			t = (int)((num * 256) / len2);
		}
	}
	if (t < 0) t = 0;
	if (t > 256) t = 256;

	gfx_color c0 = gr->stop_col[0], c1 = gr->stop_col[gr->nstops - 1];
	int t0 = gr->stop_off[0], t1 = gr->stop_off[gr->nstops - 1];
	if (t <= t0) {
		c1 = c0;
		t1 = t0;
	} else if (t >= t1) {
		c0 = c1;
		t0 = t1;
	} else {
		for (int i = 0; i + 1 < gr->nstops; i++) {
			if (t >= gr->stop_off[i] && t <= gr->stop_off[i + 1]) {
				c0 = gr->stop_col[i];
				c1 = gr->stop_col[i + 1];
				t0 = gr->stop_off[i];
				t1 = gr->stop_off[i + 1];
				break;
			}
		}
	}
	int span = t1 - t0;
	int w = (span > 0) ? ((t - t0) * 256) / span : 0;
	int r = (int)GFX_R(c0) + (((int)GFX_R(c1) - (int)GFX_R(c0)) * w) / 256;
	int g = (int)GFX_G(c0) + (((int)GFX_G(c1) - (int)GFX_G(c0)) * w) / 256;
	int b = (int)GFX_B(c0) + (((int)GFX_B(c1) - (int)GFX_B(c0)) * w) / 256;
	int a = (int)GFX_A(c0) + (((int)GFX_A(c1) - (int)GFX_A(c0)) * w) / 256;
	a = (a * elem_alpha + 127) / 255;
	if (a < 0) a = 0;
	if (a > 255) a = 255;
	return GFX_RGBA(r, g, b, (uint32_t)a);
}

static void svg_apply_grad_xform(const char *tr, int *x, int *y)
{
	if (!tr || !tr[0]) return;
	const char *mp = strstr(tr, "matrix(");
	if (mp) {
		const char *p = mp + 7;
		int a = svg_parse_fx(p, &p);
		int b = svg_parse_fx(p, &p);
		int c = svg_parse_fx(p, &p);
		int d = svg_parse_fx(p, &p);
		int e = svg_parse_fx(p, &p);
		int f = svg_parse_fx(p, &p);
		int ox = *x, oy = *y;
		*x = (int)(((int64_t)a * ox + (int64_t)c * oy) / 16) + e;
		*y = (int)(((int64_t)b * ox + (int64_t)d * oy) / 16) + f;
		return;
	}
	const char *tp = strstr(tr, "translate(");
	if (tp) {
		const char *p = tp + 10;
		int dx = svg_parse_fx(p, &p);
		int dy = 0;
		while (*p == ' ' || *p == ',') p++;
		if (*p && *p != ')') dy = svg_parse_fx(p, &p);
		*x += dx;
		*y += dy;
	}
}

/* Even-odd scanline fill across ALL subpaths simultaneously (renders cutouts like 'O','e','P','W'!)
 * Supports solid colors with alpha blending and linear/radial gradients in viewBox space. */
static void svg_fill_multiring(struct gfx_canvas *cv, const struct svg_path *pb,
                               gfx_color col, const struct svg_grad *gr, int elem_alpha,
                               int vx, int vy, int vw, int vh)
{
	if (pb->nsubs <= 0 || pb->n < 3) return;
	int miny = cv->height, maxy = -1;
	int minx = cv->width, maxx = -1;
	for (int s = 0; s < pb->nsubs; s++) {
		int st = pb->sub_start[s], ln = pb->sub_len[s];
		if (ln < 3) continue;
		for (int i = 0; i < ln; i++) {
			int xx = pb->px[st + i], yy = pb->py[st + i];
			if (yy < miny) miny = yy;
			if (yy > maxy) maxy = yy;
			if (xx < minx) minx = xx;
			if (xx > maxx) maxx = xx;
		}
	}
	if (miny < 0) miny = 0;
	if (maxy >= cv->height) maxy = cv->height - 1;
	if (miny > maxy) return;

	uint32_t solid_a = (GFX_A(col) * (uint32_t)elem_alpha + 127) / 255;
	if (solid_a > 255) solid_a = 255;
	gfx_color solid_col = GFX_RGBA(GFX_R(col), GFX_G(col), GFX_B(col), solid_a);
	int bw = maxx - minx;
	int bh = maxy - miny;
	if (bw < 1) bw = 1;
	if (bh < 1) bh = 1;

	int xs[256];
	for (int y = miny; y <= maxy; y++) {
		int nx = 0;
		for (int s = 0; s < pb->nsubs; s++) {
			int st = pb->sub_start[s], ln = pb->sub_len[s];
			if (ln < 3) continue;
			for (int i = 0; i < ln && nx < 256; i++) {
				int j = (i + 1) % ln;
				int y0 = pb->py[st + i], y1 = pb->py[st + j];
				if ((y0 <= y && y1 > y) || (y1 <= y && y0 > y)) {
					int x0 = pb->px[st + i], x1 = pb->px[st + j];
					xs[nx++] = x0 + (int)(((int64_t)(y - y0) * (x1 - x0)) / (y1 - y0));
				}
			}
		}
		for (int a = 1; a < nx; a++) {
			int v = xs[a], b = a - 1;
			while (b >= 0 && xs[b] > v) { xs[b + 1] = xs[b]; b--; }
			xs[b + 1] = v;
		}
		int uy = gr ? (gr->user_space
		               ? (vy + (int)(((int64_t)y * vh) / cv->height))
		               : (((y - miny) * 16) / bh))
		            : 0;
		for (int a = 0; a + 1 < nx; a += 2) {
			int x0 = xs[a], x1 = xs[a + 1];
			if (x0 < 0) x0 = 0;
			if (x1 >= cv->width) x1 = cv->width - 1;
			if (x1 < x0) continue;
			if (!gr) {
				if (solid_a >= 255) {
					gfx_hline(cv, x0, y, x1 - x0 + 1, solid_col);
				} else if (solid_a > 0) {
					for (int x = x0; x <= x1; x++) svg_put_px(cv, x, y, solid_col);
				}
			} else {
				for (int x = x0; x <= x1; x++) {
					int ux = gr->user_space
					       ? (vx + (int)(((int64_t)x * vw) / cv->width))
					       : (((x - minx) * 16) / bw);
					svg_put_px(cv, x, y, svg_sample_grad(gr, ux, uy, elem_alpha));
				}
			}
		}
	}
}

static void svg_stroke_multiring(struct gfx_canvas *cv, const struct svg_path *pb, gfx_color col)
{
	for (int s = 0; s < pb->nsubs; s++) {
		int st = pb->sub_start[s], ln = pb->sub_len[s];
		if (ln < 2) continue;
		int lim = pb->sub_closed[s] ? ln : (ln - 1);
		for (int i = 0; i < lim; i++) {
			int j = (i + 1) % ln;
			gfx_line(cv, pb->px[st + i], pb->py[st + i], pb->px[st + j], pb->py[st + j], col);
		}
	}
}

struct svg_state {
	gfx_color fill, stroke;
	bool fill_none, has_stroke;
	int grad_idx; /* -1 = solid fill, >=0 = grads[grad_idx] */
	int alpha;    /* 0..255 combined opacity */
	int tx, ty;   /* translation in 28.4 fixed-point */
	int sx, sy;   /* scale in 24.8 fixed-point (256 = 1.0) */
};

static void svg_parse_transform(const char *val, struct svg_state *st)
{
	const char *tr = strstr(val, "translate(");
	if (tr) {
		const char *p = tr + 10;
		int dx = svg_parse_fx(p, &p);
		int dy = 0;
		while (*p == ' ' || *p == ',') p++;
		if (*p && *p != ')') dy = svg_parse_fx(p, &p);
		st->tx += (int)(((int64_t)dx * st->sx) >> 8);
		st->ty += (int)(((int64_t)dy * st->sy) >> 8);
	}
	const char *sc = strstr(val, "scale(");
	if (sc) {
		const char *p = sc + 6;
		int fx = svg_parse_fx(p, &p); /* x16 -> x256 is << 4 */
		int fy = fx;
		while (*p == ' ' || *p == ',') p++;
		if (*p && *p != ')') fy = svg_parse_fx(p, &p);
		if (fx != 0) st->sx = (int)(((int64_t)st->sx * (fx << 4)) >> 8);
		if (fy != 0) st->sy = (int)(((int64_t)st->sy * (fy << 4)) >> 8);
	}
}

static struct gfx_canvas *svg_decode(const uint8_t *data, size_t len)
{
	if (!data || len < 12) return NULL;
	size_t scan_lim = len < 512 ? len : 512;
	size_t svg_pos = (size_t)-1;
	for (size_t i = 0; i + 4 <= scan_lim; i++) {
		if (data[i] == '<' &&
		    tolower(data[i + 1]) == 's' &&
		    tolower(data[i + 2]) == 'v' &&
		    tolower(data[i + 3]) == 'g') {
			svg_pos = i;
			break;
		}
	}
	if (svg_pos == (size_t)-1) return NULL;

	size_t j = svg_pos + 1;
	while (j < len && data[j] != '>') j++;
	if (j >= len) return NULL;
	const char *rtag = (const char *)(data + svg_pos + 1);
	size_t rl = j - (svg_pos + 1);

	int vx = 0, vy = 0, vw = 0, vh = 0;
	int out_w = 0, out_h = 0;
	char abuf[160];
	if (svg_attr(rtag, rl, "viewBox", abuf, sizeof(abuf))) {
		const char *p = abuf;
		vx = svg_parse_fx(p, &p);
		vy = svg_parse_fx(p, &p);
		vw = svg_parse_fx(p, &p);
		vh = svg_parse_fx(p, &p);
	}
	if (svg_attr(rtag, rl, "width", abuf, sizeof(abuf))) out_w = svg_parse_fx(abuf, NULL) / 16;
	if (svg_attr(rtag, rl, "height", abuf, sizeof(abuf))) out_h = svg_parse_fx(abuf, NULL) / 16;
	if (out_w <= 0 && vw > 0) out_w = vw / 16;
	if (out_h <= 0 && vh > 0) out_h = vh / 16;
	if (out_w <= 0) out_w = 64;
	if (out_h <= 0) out_h = 64;
	if (out_w > 512) { out_h = (out_h * 512) / out_w; out_w = 512; }
	if (out_h > 512) { out_w = (out_w * 512) / out_h; out_h = 512; }
	if (out_w < 8) out_w = 8;
	if (out_h < 8) out_h = 8;
	if (vw <= 0) vw = out_w * 16;
	if (vh <= 0) vh = out_h * 16;

	struct gfx_canvas *cv = gfx_canvas_new(out_w, out_h);
	if (!cv) return NULL;
	memset(cv->pixels, 0, (size_t)out_w * (size_t)out_h * 4);

	struct svg_path pb;
	pb.px = malloc(SVG_MAX_VERTS * sizeof(int));
	pb.py = malloc(SVG_MAX_VERTS * sizeof(int));
	struct svg_grad *grads = calloc(SVG_MAX_GRADS, sizeof(struct svg_grad));
	int ngrads = 0, cur_grad = -1;
	if (!pb.px || !pb.py || !grads) {
		free(pb.px); free(pb.py); free(grads); gfx_canvas_free(cv);
		return NULL;
	}

	struct svg_state stack[16];
	int sp = 0;
	stack[0].fill = GFX_RGB(0, 0, 0);
	stack[0].stroke = 0;
	stack[0].fill_none = false;
	stack[0].has_stroke = false;
	stack[0].grad_idx = -1;
	stack[0].alpha = 255;
	stack[0].tx = 0; stack[0].ty = 0;
	stack[0].sx = 256; stack[0].sy = 256;
	if (svg_attr(rtag, rl, "fill", abuf, sizeof(abuf)))
		svg_color(abuf, &stack[0].fill, &stack[0].fill_none);
	if (svg_attr(rtag, rl, "stroke", abuf, sizeof(abuf))) {
		bool sn = false;
		if (svg_color(abuf, &stack[0].stroke, &sn) && !sn) stack[0].has_stroke = true;
	}

	int defs_depth = 0;
	int skip_depth = 0;
	size_t pos = j + 1;
	while (pos < len) {
		while (pos < len && data[pos] != '<') pos++;
		if (pos >= len) break;
		if (pos + 3 < len && data[pos + 1] == '!' && data[pos + 2] == '-' && data[pos + 3] == '-') {
			const char *ce = strstr((const char *)(data + pos + 4), "-->");
			if (!ce) break;
			pos = (size_t)(ce - (const char *)data) + 3;
			continue;
		}
		size_t e = pos + 1;
		char q = 0;
		while (e < len) {
			char c = (char)data[e];
			if (q) { if (c == q) q = 0; }
			else if (c == '"' || c == '\'') q = c;
			else if (c == '>') break;
			e++;
		}
		if (e >= len) break;

		const char *tag = (const char *)(data + pos + 1);
		size_t tl = e - (pos + 1);
		pos = e + 1;

		size_t t0 = 0;
		while (t0 < tl && tag[t0] == ' ') t0++;
		bool closing = (t0 < tl && tag[t0] == '/');
		if (closing) t0++;
		bool self_close = (tl > 0 && tag[tl - 1] == '/');
		char tn[24];
		size_t tni = 0;
		while (t0 + tni < tl && tag[t0 + tni] != ' ' && tag[t0 + tni] != '/' &&
		       tag[t0 + tni] != '\t' && tag[t0 + tni] != '\n' && tni + 1 < sizeof(tn)) {
			tn[tni] = (char)tolower((unsigned char)tag[t0 + tni]);
			tni++;
		}
		tn[tni] = 0;

		if (strcmp(tn, "svg") == 0 && closing) break;
		if (strcmp(tn, "clippath") == 0 || strcmp(tn, "mask") == 0 || strcmp(tn, "filter") == 0) {
			if (closing && skip_depth > 0) skip_depth--;
			else if (!closing && !self_close) skip_depth++;
			continue;
		}
		if (skip_depth > 0) continue;

		if (strcmp(tn, "defs") == 0) {
			if (closing && defs_depth > 0) defs_depth--;
			else if (!closing && !self_close) defs_depth++;
			continue;
		}
		if (strcmp(tn, "lineargradient") == 0 || strcmp(tn, "radialgradient") == 0) {
			if (closing) {
				cur_grad = -1;
			} else if (ngrads < SVG_MAX_GRADS) {
				struct svg_grad *gr = &grads[ngrads];
				memset(gr, 0, sizeof(*gr));
				gr->is_radial = (tn[0] == 'r');
				svg_attr(tag, tl, "id", gr->id, sizeof(gr->id));
				if (svg_attr(tag, tl, "gradientUnits", abuf, sizeof(abuf)) &&
				    strstr(abuf, "userSpaceOnUse")) {
					gr->user_space = true;
				}
				if (gr->is_radial) {
					gr->x1 = svg_attr(tag, tl, "cx", abuf, sizeof(abuf)) ? svg_parse_fx(abuf, NULL) : 8;
					gr->y1 = svg_attr(tag, tl, "cy", abuf, sizeof(abuf)) ? svg_parse_fx(abuf, NULL) : 8;
					gr->r = svg_attr(tag, tl, "r", abuf, sizeof(abuf)) ? svg_parse_fx(abuf, NULL) : 8;
					if (svg_attr(tag, tl, "gradientTransform", abuf, sizeof(abuf)))
						svg_apply_grad_xform(abuf, &gr->x1, &gr->y1);
				} else {
					gr->x1 = svg_attr(tag, tl, "x1", abuf, sizeof(abuf)) ? svg_parse_fx(abuf, NULL) : 0;
					gr->y1 = svg_attr(tag, tl, "y1", abuf, sizeof(abuf)) ? svg_parse_fx(abuf, NULL) : 0;
					gr->x2 = svg_attr(tag, tl, "x2", abuf, sizeof(abuf)) ? svg_parse_fx(abuf, NULL) : 16;
					gr->y2 = svg_attr(tag, tl, "y2", abuf, sizeof(abuf)) ? svg_parse_fx(abuf, NULL) : 0;
					if (svg_attr(tag, tl, "gradientTransform", abuf, sizeof(abuf))) {
						svg_apply_grad_xform(abuf, &gr->x1, &gr->y1);
						svg_apply_grad_xform(abuf, &gr->x2, &gr->y2);
					}
				}
				cur_grad = self_close ? -1 : ngrads;
				ngrads++;
			}
			continue;
		}
		if (strcmp(tn, "stop") == 0 && !closing && cur_grad >= 0) {
			struct svg_grad *gr = &grads[cur_grad];
			if (gr->nstops < SVG_MAX_STOPS) {
				int off = 0;
				if (svg_attr(tag, tl, "offset", abuf, sizeof(abuf)))
					off = svg_parse_unit256(abuf);
				gfx_color sc = GFX_RGB(0, 0, 0);
				bool sn = false;
				if (svg_attr(tag, tl, "stop-color", abuf, sizeof(abuf)))
					svg_color(abuf, &sc, &sn);
				int sa = 255;
				if (svg_attr(tag, tl, "stop-opacity", abuf, sizeof(abuf))) {
					sa = (svg_parse_unit256(abuf) * 255) / 256;
				}
				if (svg_attr(tag, tl, "style", abuf, sizeof(abuf))) {
					const char *cp = strstr(abuf, "stop-color:");
					if (cp) svg_color(cp + 11, &sc, &sn);
					const char *op = strstr(abuf, "stop-opacity:");
					if (op) sa = (svg_parse_unit256(op + 13) * 255) / 256;
				}
				if (sn) sa = 0;
				gr->stop_off[gr->nstops] = off;
				gr->stop_col[gr->nstops] = GFX_RGBA(GFX_R(sc), GFX_G(sc), GFX_B(sc), (uint32_t)sa);
				gr->nstops++;
			}
			continue;
		}
		if (defs_depth > 0) continue;

		if (strcmp(tn, "g") == 0) {
			if (closing) {
				if (sp > 0) sp--;
			} else if (!self_close && sp + 1 < 16) {
				stack[sp + 1] = stack[sp];
				sp++;
				if (svg_attr(tag, tl, "fill", abuf, sizeof(abuf))) {
					int gi = svg_find_grad(grads, ngrads, abuf);
					if (gi >= 0) { stack[sp].grad_idx = gi; stack[sp].fill_none = false; }
					else if (svg_color(abuf, &stack[sp].fill, &stack[sp].fill_none)) stack[sp].grad_idx = -1;
				}
				if (svg_attr(tag, tl, "stroke", abuf, sizeof(abuf))) {
					bool sn = false;
					if (svg_color(abuf, &stack[sp].stroke, &sn)) stack[sp].has_stroke = !sn;
				}
				if (svg_attr(tag, tl, "opacity", abuf, sizeof(abuf))) {
					int op = svg_parse_unit256(abuf);
					stack[sp].alpha = (stack[sp].alpha * op) / 256;
				}
				if (svg_attr(tag, tl, "fill-opacity", abuf, sizeof(abuf))) {
					int op = svg_parse_unit256(abuf);
					stack[sp].alpha = (stack[sp].alpha * op) / 256;
				}
				if (svg_attr(tag, tl, "transform", abuf, sizeof(abuf)))
					svg_parse_transform(abuf, &stack[sp]);
			}
			continue;
		}
		if (closing) continue;

		struct svg_state st = stack[sp];
		if (svg_attr(tag, tl, "fill", abuf, sizeof(abuf))) {
			int gi = svg_find_grad(grads, ngrads, abuf);
			if (gi >= 0) { st.grad_idx = gi; st.fill_none = false; }
			else if (svg_color(abuf, &st.fill, &st.fill_none)) st.grad_idx = -1;
		}
		if (svg_attr(tag, tl, "stroke", abuf, sizeof(abuf))) {
			bool sn = false;
			if (svg_color(abuf, &st.stroke, &sn)) st.has_stroke = !sn;
		}
		if (svg_attr(tag, tl, "opacity", abuf, sizeof(abuf))) {
			int op = svg_parse_unit256(abuf);
			st.alpha = (st.alpha * op) / 256;
		}
		if (svg_attr(tag, tl, "fill-opacity", abuf, sizeof(abuf))) {
			int op = svg_parse_unit256(abuf);
			st.alpha = (st.alpha * op) / 256;
		}
		if (svg_attr(tag, tl, "style", abuf, sizeof(abuf))) {
			const char *fp = strstr(abuf, "fill:");
			if (fp) {
				int gi = svg_find_grad(grads, ngrads, fp + 5);
				if (gi >= 0) { st.grad_idx = gi; st.fill_none = false; }
				else if (svg_color(fp + 5, &st.fill, &st.fill_none)) st.grad_idx = -1;
			}
			const char *sp2 = strstr(abuf, "stroke:");
			if (sp2) {
				bool sn = false;
				if (svg_color(sp2 + 7, &st.stroke, &sn)) st.has_stroke = !sn;
			}
			const char *op = strstr(abuf, "opacity:");
			if (op) st.alpha = (st.alpha * svg_parse_unit256(op + 8)) / 256;
		}
		if (svg_attr(tag, tl, "transform", abuf, sizeof(abuf)))
			svg_parse_transform(abuf, &st);
		const struct svg_grad *active_gr = (st.grad_idx >= 0 && st.grad_idx < ngrads) ? &grads[st.grad_idx] : NULL;

		bool has_fill = !st.fill_none;
		bool has_stroke = st.has_stroke;
		if (!has_fill && !has_stroke) continue;

		#define SVG_TX(fx) (st.tx + (int)(((int64_t)(fx) * st.sx) >> 8))
		#define SVG_TY(fy) (st.ty + (int)(((int64_t)(fy) * st.sy) >> 8))
		#define SVG_X(fx) ((int)(((int64_t)(SVG_TX(fx) - vx) * out_w) / vw))
		#define SVG_Y(fy) ((int)(((int64_t)(SVG_TY(fy) - vy) * out_h) / vh))
		#define SVG_W(fw) ((int)(((int64_t)(((int64_t)(fw) * st.sx) >> 8) * out_w) / vw))
		#define SVG_H(fh) ((int)(((int64_t)(((int64_t)(fh) * st.sy) >> 8) * out_h) / vh))

		if (strcmp(tn, "rect") == 0) {
			int rx = svg_attr(tag, tl, "x", abuf, sizeof(abuf)) ? SVG_X(svg_parse_fx(abuf, NULL)) : SVG_X(0);
			int ry = svg_attr(tag, tl, "y", abuf, sizeof(abuf)) ? SVG_Y(svg_parse_fx(abuf, NULL)) : SVG_Y(0);
			int rw = svg_attr(tag, tl, "width", abuf, sizeof(abuf)) ? SVG_W(svg_parse_fx(abuf, NULL)) : 0;
			int rh = svg_attr(tag, tl, "height", abuf, sizeof(abuf)) ? SVG_H(svg_parse_fx(abuf, NULL)) : 0;
			if (rw > 0 && rh > 0) {
				if (has_fill) gfx_fill(cv, (struct gfx_rect){ rx, ry, rw, rh }, st.fill);
				if (has_stroke) gfx_outline(cv, (struct gfx_rect){ rx, ry, rw, rh }, st.stroke);
			}
		} else if (strcmp(tn, "circle") == 0) {
			int cx = svg_attr(tag, tl, "cx", abuf, sizeof(abuf)) ? SVG_X(svg_parse_fx(abuf, NULL)) : SVG_X(0);
			int cy = svg_attr(tag, tl, "cy", abuf, sizeof(abuf)) ? SVG_Y(svg_parse_fx(abuf, NULL)) : SVG_Y(0);
			int cr = svg_attr(tag, tl, "r", abuf, sizeof(abuf)) ? SVG_W(svg_parse_fx(abuf, NULL)) : 0;
			if (cr > 0) {
				if (has_fill) gfx_fill_circle(cv, cx, cy, cr, st.fill);
				if (has_stroke) {
					for (int dy = -cr; dy <= cr; dy++) {
						int r2 = cr * cr - dy * dy;
						int dx = 0;
						while ((dx + 1) * (dx + 1) <= r2) dx++;
						gfx_pixel(cv, cx - dx, cy + dy, st.stroke);
						gfx_pixel(cv, cx + dx, cy + dy, st.stroke);
					}
				}
			}
		} else if (strcmp(tn, "ellipse") == 0) {
			int cx = svg_attr(tag, tl, "cx", abuf, sizeof(abuf)) ? SVG_X(svg_parse_fx(abuf, NULL)) : SVG_X(0);
			int cy = svg_attr(tag, tl, "cy", abuf, sizeof(abuf)) ? SVG_Y(svg_parse_fx(abuf, NULL)) : SVG_Y(0);
			int rx = svg_attr(tag, tl, "rx", abuf, sizeof(abuf)) ? SVG_W(svg_parse_fx(abuf, NULL)) : 0;
			int ry = svg_attr(tag, tl, "ry", abuf, sizeof(abuf)) ? SVG_H(svg_parse_fx(abuf, NULL)) : 0;
			if (rx > 0 && ry > 0 && has_fill) {
				int64_t rx2 = (int64_t)rx * rx, ry2 = (int64_t)ry * ry, lim = rx2 * ry2;
				for (int dy = -ry; dy <= ry; dy++) {
					for (int dx = -rx; dx <= rx; dx++) {
						if ((int64_t)dx * dx * ry2 + (int64_t)dy * dy * rx2 <= lim)
							gfx_pixel(cv, cx + dx, cy + dy, st.fill);
					}
				}
			}
		} else if (strcmp(tn, "line") == 0) {
			int x1 = svg_attr(tag, tl, "x1", abuf, sizeof(abuf)) ? SVG_X(svg_parse_fx(abuf, NULL)) : 0;
			int y1 = svg_attr(tag, tl, "y1", abuf, sizeof(abuf)) ? SVG_Y(svg_parse_fx(abuf, NULL)) : 0;
			int x2 = svg_attr(tag, tl, "x2", abuf, sizeof(abuf)) ? SVG_X(svg_parse_fx(abuf, NULL)) : 0;
			int y2 = svg_attr(tag, tl, "y2", abuf, sizeof(abuf)) ? SVG_Y(svg_parse_fx(abuf, NULL)) : 0;
			if (has_stroke) gfx_line(cv, x1, y1, x2, y2, st.stroke);
		} else if (strcmp(tn, "polygon") == 0 || strcmp(tn, "polyline") == 0) {
			const char *pv = NULL;
			size_t pl = 0;
			if (svg_attr_span(tag, tl, "points", &pv, &pl)) {
				pb.n = 0; pb.nsubs = 0; pb.cur_start = 0;
				const char *p = pv, *pend = pv + pl;
				while (p < pend) {
					while (p < pend && (*p == ' ' || *p == ',' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
					if (p >= pend) break;
					const char *q0 = p;
					int x = svg_parse_fx(p, &p);
					int y = svg_parse_fx(p, &p);
					if (p == q0) break;
					svg_path_add(&pb, SVG_X(x), SVG_Y(y));
				}
				bool closed = (tn[4] == 'g');
				svg_path_finish_sub(&pb, closed);
				if (has_fill) svg_fill_multiring(cv, &pb, st.fill, active_gr, st.alpha, vx, vy, vw, vh);
				if (has_stroke) svg_stroke_multiring(cv, &pb, st.stroke);
			}
		} else if (strcmp(tn, "path") == 0) {
			const char *dv = NULL;
			size_t dl = 0;
			if (svg_attr_span(tag, tl, "d", &dv, &dl) && dl > 0 && dl < 32768) {
				char *dbuf = malloc(dl + 1);
				if (dbuf) {
					memcpy(dbuf, dv, dl);
					dbuf[dl] = 0;
					pb.n = 0; pb.nsubs = 0; pb.cur_start = 0;
					int cx = 0, cy = 0, sx = 0, sy = 0;
					int last_c2x = 0, last_c2y = 0, last_qx = 0, last_qy = 0;
					char cmd = 0, prev_cmd = 0;
					const char *p = dbuf;
					while (*p) {
						while (*p == ' ' || *p == ',' || *p == '\t' || *p == '\r' || *p == '\n') p++;
						if (!*p) break;
						if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z')) {
							cmd = *p++;
							if (cmd == 'Z' || cmd == 'z') {
								svg_path_finish_sub(&pb, true);
								cx = sx; cy = sy;
								prev_cmd = cmd;
								continue;
							}
						}
						if (!cmd) break;
						const char *prev = p;
						if (cmd == 'M' || cmd == 'm' || cmd == 'L' || cmd == 'l') {
							int x = svg_parse_fx(p, &p);
							int y = svg_parse_fx(p, &p);
							if (cmd == 'm' || cmd == 'l') { x += cx; y += cy; }
							if (cmd == 'M' || cmd == 'm') {
								svg_path_finish_sub(&pb, false);
								sx = x; sy = y;
								cmd = (cmd == 'M') ? 'L' : 'l';
							}
							cx = x; cy = y;
							svg_path_add(&pb, SVG_X(cx), SVG_Y(cy));
							prev_cmd = cmd;
						} else if (cmd == 'H' || cmd == 'h') {
							int x = svg_parse_fx(p, &p);
							cx = (cmd == 'h') ? (cx + x) : x;
							svg_path_add(&pb, SVG_X(cx), SVG_Y(cy));
							prev_cmd = cmd;
						} else if (cmd == 'V' || cmd == 'v') {
							int y = svg_parse_fx(p, &p);
							cy = (cmd == 'v') ? (cy + y) : y;
							svg_path_add(&pb, SVG_X(cx), SVG_Y(cy));
							prev_cmd = cmd;
						} else if (cmd == 'C' || cmd == 'c' || cmd == 'S' || cmd == 's') {
							int x1, y1;
							if (cmd == 'S' || cmd == 's') {
								if (prev_cmd == 'C' || prev_cmd == 'c' || prev_cmd == 'S' || prev_cmd == 's') {
									x1 = 2 * cx - last_c2x;
									y1 = 2 * cy - last_c2y;
								} else {
									x1 = cx; y1 = cy;
								}
							} else {
								x1 = svg_parse_fx(p, &p);
								y1 = svg_parse_fx(p, &p);
								if (cmd == 'c') { x1 += cx; y1 += cy; }
							}
							int x2 = svg_parse_fx(p, &p);
							int y2 = svg_parse_fx(p, &p);
							int x3 = svg_parse_fx(p, &p);
							int y3 = svg_parse_fx(p, &p);
							if (cmd == 'c' || cmd == 's') {
								x2 += cx; y2 += cy;
								x3 += cx; y3 += cy;
							}
							/* Exact integer cubic Bezier subdivision (8 segments, denom=512) */
							for (int k = 1; k <= 8; k++) {
								int64_t u = 8 - k, t = k;
								int64_t b0 = u * u * u;
								int64_t b1 = 3 * u * u * t;
								int64_t b2 = 3 * u * t * t;
								int64_t b3 = t * t * t;
								int bx = (int)((b0 * cx + b1 * x1 + b2 * x2 + b3 * x3 + 256) >> 9);
								int by = (int)((b0 * cy + b1 * y1 + b2 * y2 + b3 * y3 + 256) >> 9);
								svg_path_add(&pb, SVG_X(bx), SVG_Y(by));
							}
							last_c2x = x2; last_c2y = y2;
							cx = x3; cy = y3;
							prev_cmd = cmd;
						} else if (cmd == 'Q' || cmd == 'q' || cmd == 'T' || cmd == 't') {
							int qx, qy;
							if (cmd == 'T' || cmd == 't') {
								if (prev_cmd == 'Q' || prev_cmd == 'q' || prev_cmd == 'T' || prev_cmd == 't') {
									qx = 2 * cx - last_qx;
									qy = 2 * cy - last_qy;
								} else {
									qx = cx; qy = cy;
								}
							} else {
								qx = svg_parse_fx(p, &p);
								qy = svg_parse_fx(p, &p);
								if (cmd == 'q') { qx += cx; qy += cy; }
							}
							int x2 = svg_parse_fx(p, &p);
							int y2 = svg_parse_fx(p, &p);
							if (cmd == 'q' || cmd == 't') { x2 += cx; y2 += cy; }
							/* Exact integer quadratic Bezier subdivision (8 segments, denom=64) */
							for (int k = 1; k <= 8; k++) {
								int64_t u = 8 - k, t = k;
								int bx = (int)((u * u * cx + 2 * u * t * qx + t * t * x2 + 32) >> 6);
								int by = (int)((u * u * cy + 2 * u * t * qy + t * t * y2 + 32) >> 6);
								svg_path_add(&pb, SVG_X(bx), SVG_Y(by));
							}
							last_qx = qx; last_qy = qy;
							cx = x2; cy = y2;
							prev_cmd = cmd;
						} else if (cmd == 'A' || cmd == 'a') {
							int rx = svg_parse_fx(p, &p);
							int ry = svg_parse_fx(p, &p);
							(void)svg_parse_fx(p, &p); /* x-axis-rotation */
							int large_arc = svg_parse_flag(p, &p);
							int sweep = svg_parse_flag(p, &p);
							int x2 = svg_parse_fx(p, &p);
							int y2 = svg_parse_fx(p, &p);
							if (cmd == 'a') { x2 += cx; y2 += cy; }
							if (rx < 0) rx = -rx;
							if (ry < 0) ry = -ry;
							/* Smooth integer curved arc approximation via quadratic Bezier bulge */
							int dx = x2 - cx, dy = y2 - cy;
							int mx = (cx + x2) / 2, my = (cy + y2) / 2;
							int bulge_x = sweep ? (dy / 2) : (-dy / 2);
							int bulge_y = sweep ? (-dx / 2) : (dx / 2);
							if (large_arc) { bulge_x = (bulge_x * 3) / 2; bulge_y = (bulge_y * 3) / 2; }
							int qx = mx + bulge_x, qy = my + bulge_y;
							for (int k = 1; k <= 6; k++) {
								int64_t u = 6 - k, t = k;
								int bx = (int)((u * u * cx + 2 * u * t * qx + t * t * x2 + 18) / 36);
								int by = (int)((u * u * cy + 2 * u * t * qy + t * t * y2 + 18) / 36);
								svg_path_add(&pb, SVG_X(bx), SVG_Y(by));
							}
							(void)rx; (void)ry;
							cx = x2; cy = y2;
							prev_cmd = cmd;
						} else {
							p++;
						}
						if (p == prev) break;
					}
					svg_path_finish_sub(&pb, false);
					if (has_fill) svg_fill_multiring(cv, &pb, st.fill, active_gr, st.alpha, vx, vy, vw, vh);
					if (has_stroke) svg_stroke_multiring(cv, &pb, st.stroke);
					free(dbuf);
				}
			}
		}

		#undef SVG_TX
		#undef SVG_TY
		#undef SVG_X
		#undef SVG_Y
		#undef SVG_W
		#undef SVG_H
	}
	free(pb.px);
	free(pb.py);
	free(grads);

	{
		size_t np = (size_t)out_w * (size_t)out_h;
		bool any_vis = false;
		for (size_t pi = 0; pi < np; pi++) {
			if (GFX_A(cv->pixels[pi]) > 16) { any_vis = true; break; }
		}
		if (!any_vis) { gfx_canvas_free(cv); return NULL; }
	}
	return cv;
}

#endif
