/* Composition (DESIGN.md §3, §6). Everything is drawn into the back
 * buffer, limited to the damaged rectangle, bottom layer first, and that
 * rectangle is then copied to the screen. */
#include "manide.h"
#include <manios.h>
#include <stdio.h>
#include <string.h>

#define MENU_W 178
#define ITEM_H 22
#define SEPARATOR_H 8
#define TEXT_Y ((BAR_H - 15) / 2)
/* The bar, left to right: the name, the workspaces, the layout, facts. */
#define LOGO_X 8
#define WS_X 40
#define WS_STEP 16
#define LAYOUT_X (WS_X + WORKSPACES * WS_STEP + 6)
#define FACTS_X (LAYOUT_X + 54) /* after "[grid] | " */

/* The pointer: X outline, . fill; the hot spot is the top-left. */
static const char *const CURSOR[] = {
	"X",
	"XX",
	"X.X",
	"X..X",
	"X...X",
	"X....X",
	"X.....X",
	"X......X",
	"X.......X",
	"X........X",
	"X.....XXXXX",
	"X..X..X",
	"X.X X..X",
	"XX  X..X",
	"X    X..X",
	"     X..X",
	"      XX",
};
#define CURSOR_W 11
#define CURSOR_H 17

void damage(struct gfx_rect r)
{
	r = gfx_intersect(r, (struct gfx_rect){ 0, 0, D.width, D.height });
	if (gfx_rect_empty(r)) {
		return;
	}
	if (gfx_rect_empty(D.damage)) {
		D.damage = r;
		return;
	}
	int x0 = r.x < D.damage.x ? r.x : D.damage.x;
	int y0 = r.y < D.damage.y ? r.y : D.damage.y;
	int x1 = r.x + r.w > D.damage.x + D.damage.w ? r.x + r.w : D.damage.x + D.damage.w;
	int y1 = r.y + r.h > D.damage.y + D.damage.h ? r.y + r.h : D.damage.y + D.damage.h;
	D.damage = (struct gfx_rect){ x0, y0, x1 - x0, y1 - y0 };
}

void damage_all(void)
{
	damage((struct gfx_rect){ 0, 0, D.width, D.height });
}

void damage_bar(void)
{
	damage((struct gfx_rect){ 0, 0, D.width, BAR_H });
}

/* --- geometry --- */

struct gfx_rect cursor_rect(void)
{
	return (struct gfx_rect){ D.px, D.py, CURSOR_W, CURSOR_H };
}

struct gfx_rect bar_logo_rect(void)
{
	return (struct gfx_rect){ 0, 0, LOGO_X + MD_ICON_SZ + 10, BAR_H };
}

struct gfx_rect bar_ws_rect(int ws)
{
	return (struct gfx_rect){ WS_X + ws * WS_STEP, 2, WS_STEP - 2, BAR_H - 4 };
}

struct gfx_rect menu_item_rect(int i)
{
	int y = BAR_H + 2;
	for (int k = 0; k < i; k++) {
		y += MENU[k].label ? ITEM_H : SEPARATOR_H;
	}
	return (struct gfx_rect){ 1, y, MENU_W - 2, MENU[i].label ? ITEM_H : SEPARATOR_H };
}

struct gfx_rect menu_rect(void)
{
	struct gfx_rect last = menu_item_rect(MENU_COUNT - 1);
	return (struct gfx_rect){ 0, BAR_H, MENU_W, last.y + last.h + 2 - BAR_H };
}

/* --- Aero glass primitives --- */

/* Frutiger Aero frosted glass fill: vertical translucent gradient +
 * glossy top-half white specular sheen + crisp inner top glass rim. */
void aero_glass(struct gfx_canvas *c, struct gfx_rect r, gfx_color top, gfx_color bot,
                uint8_t shine)
{
	if (gfx_rect_empty(r)) {
		return;
	}
	gfx_gradient(c, r, top, bot);
	int gloss_h = r.h * 45 / 100;
	if (gloss_h > 0 && shine > 0) {
		gfx_gradient(c, (struct gfx_rect){ r.x, r.y, r.w, gloss_h },
		             GFX_RGBA(255, 255, 255, shine),
		             GFX_RGBA(255, 255, 255, shine / 5));
	}
	gfx_hline(c, r.x, r.y, r.w, GFX_RGBA(255, 255, 255, 115));
	if (r.h > 2) {
		gfx_vline(c, r.x, r.y + 1, r.h - 2, GFX_RGBA(255, 255, 255, 42));
		gfx_vline(c, r.x + r.w - 1, r.y + 1, r.h - 2, GFX_RGBA(255, 255, 255, 42));
		gfx_hline(c, r.x, r.y + r.h - 1, r.w, GFX_RGBA(0, 12, 24, 65));
	}
}

/* Soft 2-pixel translucent drop shadow behind floating Aero glass surfaces. */
void aero_shadow(struct gfx_canvas *c, struct gfx_rect r)
{
	if (gfx_rect_empty(r)) {
		return;
	}
	gfx_hline(c, r.x + 2, r.y + r.h, r.w, GFX_RGBA(0, 10, 22, 64));
	gfx_vline(c, r.x + r.w, r.y + 2, r.h, GFX_RGBA(0, 10, 22, 64));
	gfx_hline(c, r.x + 3, r.y + r.h + 1, r.w, GFX_RGBA(0, 10, 22, 32));
	gfx_vline(c, r.x + r.w + 1, r.y + 3, r.h, GFX_RGBA(0, 10, 22, 32));
}

/* --- proportional Roboto anti-aliased text --- */

static const struct prop_glyph *find_glyph(const struct prop_font *f, unsigned char ch)
{
	if (f->count == 95 && ch >= 0x20 && ch < 0x7F) {
		return &f->glyphs[ch - 0x20];
	}
	for (int i = 0; i < f->count; i++) {
		if (f->glyphs[i].code == ch) {
			return &f->glyphs[i];
		}
	}
	return NULL;
}

int ui_text_width(const struct prop_font *f, const char *s)
{
	int w = 0, widest = 0;
	for (; *s; s++) {
		if (*s == '\n') {
			w = 0;
			continue;
		}
		const struct prop_glyph *g = find_glyph(f, (unsigned char)*s);
		if (g) {
			w += g->adv;
			if (w > widest) {
				widest = w;
			}
		}
	}
	return widest;
}

int ui_text(struct gfx_canvas *c, const struct prop_font *f, int x, int y, const char *s,
            gfx_color color)
{
	uint32_t r = GFX_R(color), gr = GFX_G(color), b = GFX_B(color), ba = GFX_A(color);
	if (ba == 0) {
		return 0;
	}
	int cx = x, widest = 0;
	for (; *s; s++) {
		if (*s == '\n') {
			cx = x;
			y += f->line_h;
			continue;
		}
		const struct prop_glyph *g = find_glyph(f, (unsigned char)*s);
		if (!g) {
			continue;
		}
		if (g->w && g->h) {
			int stride = (g->w + 1) / 2;
			const uint8_t *p = f->data + g->off;
			int gx = cx + g->xo;
			int gy = y + g->yo;
			for (int row = 0; row < g->h; row++) {
				for (int col = 0; col < g->w; col++) {
					uint8_t byte = p[row * stride + (col >> 1)];
					uint32_t nib = (col & 1) ? (byte & 0x0Fu) : (byte >> 4);
					if (nib) {
						uint32_t cov = nib * 17u;
						uint32_t a = (cov * ba + 127) / 255;
						gfx_pixel(c, gx + col, gy + row, GFX_RGBA(r, gr, b, a));
					}
				}
			}
		}
		cx += g->adv;
		if (cx - x > widest) {
			widest = cx - x;
		}
	}
	return widest;
}

/* --- drawing --- */

/* Text cut to fit `width` pixels; returns where it ended. */
static int label(struct gfx_canvas *c, int x, int y, int width, const char *s, gfx_color color)
{
	char buf[192];
	strlcpy(buf, s, sizeof(buf));
	size_t len = strlen(buf);
	while (len > 0 && ui_text_width(&ui_font_12, buf) > width) {
		buf[--len] = '\0';
	}
	if (!len) {
		return x;
	}
	return x + ui_text(c, &ui_font_12, x, y, buf, color);
}

/* The facts, their " | " separators dimmer than the rest. */
static void facts(struct gfx_canvas *c, int x, int width, const char *s)
{
	int end = x + width;
	while (*s && x < end) {
		const char *sep = strstr(s, " | ");
		char part[96];
		size_t n = sep ? (size_t)(sep - s) : strlen(s);
		if (n >= sizeof(part)) {
			n = sizeof(part) - 1;
		}
		memcpy(part, s, n);
		part[n] = '\0';
		x = label(c, x, TEXT_Y, end - x, part, C_TEXT);
		if (!sep) {
			break;
		}
		x = label(c, x, TEXT_Y, end - x, " | ", C_DIM);
		s = sep + 3;
	}
}

static void draw_icon_bitmap(struct gfx_canvas *c, int x, int y, const uint32_t *pixels, int sz)
{
	struct gfx_canvas src = {
		.width = sz,
		.height = sz,
		.pixels = (uint32_t *)pixels,
		.clip = { 0, 0, sz, sz },
	};
	gfx_blit_blend(c, x, y, &src, (struct gfx_rect){ 0, 0, sz, sz });
}

static void draw_bar(struct gfx_canvas *c)
{
	aero_glass(c, (struct gfx_rect){ 0, 0, D.width, BAR_H - 1 },
	           GFX_RGBA(0x10, 0x2C, 0x46, 218), GFX_RGBA(0x08, 0x1A, 0x2D, 232), 54);
	gfx_hline(c, 0, BAR_H - 1, D.width, GFX_RGBA(0x78, 0xD8, 0xF0, 130));
	struct gfx_rect logo = bar_logo_rect();
	if (D.menu_open) {
		aero_glass(c, (struct gfx_rect){ logo.x + 1, 1, logo.w - 2, BAR_H - 3 },
		           GFX_RGBA(0x22, 0x6A, 0x96, 235), GFX_RGBA(0x12, 0x42, 0x64, 240), 75);
	} else {
		aero_glass(c, (struct gfx_rect){ logo.x + 1, 1, logo.w - 2, BAR_H - 3 },
		           GFX_RGBA(0x18, 0x46, 0x6B, 175), GFX_RGBA(0x0D, 0x28, 0x42, 195), 60);
	}
	draw_icon_bitmap(c, LOGO_X + 2, TEXT_Y + 1, MD_ICONS_16[MD_ICON_START], MD_ICON_SZ);

	for (int i = 0; i < WORKSPACES; i++) {
		bool used = false;
		for (int k = 0; k < D.count; k++) {
			used |= D.order[k]->ws == i;
		}
		struct gfx_rect r = bar_ws_rect(i);
		char digit[2] = { (char)('1' + i), '\0' };
		if (i == D.ws) {
			gfx_fill(c, r, C_ACCENT);
			gfx_hline(c, r.x, r.y, r.w, GFX_RGBA(255, 255, 255, 110));
		} else if (used) {
			gfx_fill(c, r, GFX_RGBA(0x3F, 0xC8, 0xD8, 42));
		}
		int dw = ui_text_width(&ui_font_12, digit);
		ui_text(c, &ui_font_12, r.x + (r.w - dw) / 2, TEXT_Y, digit,
		        i == D.ws ? C_DARK : used ? C_TEXT : C_DIM);
	}
	char layout[16];
	snprintf(layout, sizeof(layout), "[%s]", layout_name(D.wss[D.ws].layout));
	ui_text(c, &ui_font_12, LAYOUT_X, TEXT_Y, layout, C_DIM);

	const char *right = bar_right();
	int rx = D.width - 8 - ui_text_width(&ui_font_12, right);
	ui_text(c, &ui_font_12, rx, TEXT_Y, right, C_TEXT);
	int fx = FACTS_X, fw = rx - 8 - FACTS_X;
	if (D.prompt_open) {
		char line[PROMPT_MAX + 8];
		snprintf(line, sizeof(line), "run: %s", D.prompt);
		int end = label(c, fx, TEXT_Y, fw, line, C_ACCENT);
		gfx_fill(c, (struct gfx_rect){ end + 1, TEXT_Y + 1, 2, 12 }, C_ACCENT);
		label(c, end + 8, TEXT_Y, fx + fw - end - 8, D.hint, C_DIM);
	} else {
		ui_text(c, &ui_font_12, fx - 12, TEXT_Y, "|", C_DIM);
		facts(c, fx, fw, bar_left());
	}
}

/* An empty workspace: what to do with it. */
static void draw_empty(struct gfx_canvas *c)
{
	struct gfx_rect a = tiling_area();
	static const char *const HINTS[] = {
		"Alt+Enter  terminal       Alt+d      run a program",
		"Alt+1..9   workspaces     Alt+Space  layout",
		"Alt+j/k    focus          Alt+f      fold / unfold",
		"Alt+q      close          Alt+L      lock screen",
		"F1         menu/settings  Alt+Q      exit ManiDE",
	};
	unsigned nhints = sizeof(HINTS) / sizeof(HINTS[0]);
	if (D.wallpaper) {
		int maxw = 0;
		for (unsigned i = 0; i < nhints; i++) {
			int w = gfx_text_width(HINTS[i], 1);
			if (w > maxw) {
				maxw = w;
			}
		}
		int pad_x = 14, pad_y = 8;
		int box_w = maxw + pad_x * 2;
		int box_h = (int)nhints * (GFX_CELL_H + 4) - 4 + pad_y * 2;
		int bx = a.x + (a.w - box_w) / 2;
		int by = a.y + a.h - box_h - 14;
		struct gfx_rect box = { bx, by, box_w, box_h };
		aero_shadow(c, box);
		aero_glass(c, box, GFX_RGBA(0x0E, 0x26, 0x3E, 185), GFX_RGBA(0x08, 0x16, 0x26, 205), 42);
		gfx_outline(c, box, GFX_RGBA(0x90, 0xE4, 0xFA, 130));
		int y = by + pad_y;
		for (unsigned i = 0; i < nhints; i++) {
			gfx_text(c, bx + pad_x, y, HINTS[i], C_TEXT, 1);
			y += GFX_CELL_H + 4;
		}
		return;
	}
	const char *name = "ManiDE";
	int scale = D.width >= 800 ? 6 : 4;
	int y = a.y + a.h / 2 - GFX_CELL_H * scale;
	gfx_text(c, a.x + (a.w - gfx_text_width(name, scale)) / 2, y, name, GFX_RGBA(255, 255, 255, 24),
	         scale);
	y += GFX_CELL_H * scale + 16;
	for (unsigned i = 0; i < nhints; i++) {
		gfx_text(c, a.x + (a.w - gfx_text_width(HINTS[i], 1)) / 2, y, HINTS[i], C_DIM, 1);
		y += GFX_CELL_H + 4;
	}
}

static void draw_pane(struct gfx_canvas *c, struct window *w)
{
	bool focused = D.focus == w;
	struct gfx_rect s = strip_rect(w), x = close_rect(w), f = fold_rect(w), in = w->content;
	aero_shadow(c, w->pane);
	gfx_outline(c, w->pane, focused ? theme_focus() : C_EDGE);
	aero_glass(c, s, theme_glass_top(focused), theme_glass_bot(focused), focused ? 68 : 42);
	label(c, s.x + 6, s.y + (s.h - ui_font_12.line_h) / 2, f.x - s.x - 10, w->title,
	      focused ? theme_focus() : C_DIM);

	/* Fold/unfold Aero glass button: downward chevron when open, upward when folded. */
	struct gfx_rect fb = { f.x + 1, f.y + 1, f.w - 2, f.h - 2 };
	aero_glass(c, fb, GFX_RGBA(0x28, 0x6C, 0x94, focused ? 210 : 130),
	           GFX_RGBA(0x14, 0x3D, 0x58, focused ? 220 : 140), 55);
	int fx = fb.x + fb.w / 2, fy = fb.y + fb.h / 2;
	gfx_color fc = focused ? C_TEXT : C_DIM;
	if (w->folded) {
		gfx_line(c, fx - 3, fy + 1, fx, fy - 2, fc);
		gfx_line(c, fx, fy - 2, fx + 3, fy + 1, fc);
	} else {
		gfx_line(c, fx - 3, fy - 1, fx, fy + 2, fc);
		gfx_line(c, fx, fy + 2, fx + 3, fy - 1, fc);
	}

	/* Close Aero glass button: ruby-red glass pill when focused. */
	struct gfx_rect cb = { x.x + 1, x.y + 1, x.w - 2, x.h - 2 };
	if (focused) {
		aero_glass(c, cb, GFX_RGBA(0xC8, 0x38, 0x38, 230), GFX_RGBA(0x88, 0x1C, 0x20, 240), 72);
	} else {
		aero_glass(c, cb, GFX_RGBA(0x30, 0x3C, 0x4C, 165), GFX_RGBA(0x1C, 0x24, 0x30, 180), 40);
	}
	int cx = x.x + 3, cy = s.y + (s.h - 7) / 2;
	gfx_line(c, cx, cy, cx + 6, cy + 6, focused ? C_TEXT : C_DIM);
	gfx_line(c, cx + 6, cy, cx, cy + 6, focused ? C_TEXT : C_DIM);

	if (w->folded) {
		return;
	}

	/* The image at the content's top-left; around it, if it is smaller
	 * (it hasn't taken the size it was offered, or can't), the pane. */
	int iw = w->image->width < in.w ? w->image->width : in.w;
	int ih = w->image->height < in.h ? w->image->height : in.h;
	gfx_blit(c, in.x, in.y, w->image, (struct gfx_rect){ 0, 0, iw, ih });
	gfx_fill(c, (struct gfx_rect){ in.x + iw, in.y, in.w - iw, in.h }, C_PANE);
	gfx_fill(c, (struct gfx_rect){ in.x, in.y + ih, iw, in.h - ih }, C_PANE);
}

/* An item's text: Restart and Power off ask "...?" once they have been picked. */
static const char *menu_label(int i)
{
	if (D.menu_power_arm && uptime_ms() < D.menu_power_until && MENU[i].command) {
		if (D.menu_power_arm == 1 && !strcmp(MENU[i].command, "!reboot")) {
			return "Restart?  (again)";
		}
		if (D.menu_power_arm == 2 && !strcmp(MENU[i].command, "!poweroff")) {
			return "Power off?  (again)";
		}
	}
	return MENU[i].label;
}

static void draw_menu(struct gfx_canvas *c)
{
	struct gfx_rect r = menu_rect();
	aero_shadow(c, r);
	aero_glass(c, r, GFX_RGBA(0x10, 0x2D, 0x48, 224), GFX_RGBA(0x09, 0x1B, 0x2E, 238), 44);
	gfx_outline(c, r, GFX_RGBA(0x78, 0xDC, 0xF5, 165));
	for (int i = 0; i < MENU_COUNT; i++) {
		struct gfx_rect it = menu_item_rect(i);
		if (!MENU[i].label) {
			gfx_hline(c, it.x + 6, it.y + it.h / 2, it.w - 12, GFX_RGBA(0x78, 0xDC, 0xF5, 90));
			continue;
		}
		bool selected = i == D.menu_sel;
		if (selected) {
			gfx_fill(c, it, theme_focus());
			gfx_hline(c, it.x, it.y, it.w, GFX_RGBA(255, 255, 255, 115));
		}
		draw_icon_bitmap(c, it.x + 6, it.y + (ITEM_H - MD_ICON_SZ) / 2,
		                 MD_ICONS_16[MENU[i].icon], MD_ICON_SZ);
		ui_text(c, &ui_font_12, it.x + 6 + MD_ICON_SZ + 8,
		        it.y + (ITEM_H - ui_font_12.line_h) / 2,
		        menu_label(i), selected ? C_DARK : C_TEXT);
	}
}

struct gfx_rect osd_rect(void)
{
	int w = 180, h = 30;
	return (struct gfx_rect){ (D.width - w) / 2, D.height - h - 36, w, h };
}

static void draw_osd(struct gfx_canvas *c)
{
	struct gfx_rect r = osd_rect();
	aero_shadow(c, r);
	aero_glass(c, r, GFX_RGBA(0x10, 0x2D, 0x48, 232), GFX_RGBA(0x09, 0x1B, 0x2E, 244), 44);
	gfx_outline(c, r, GFX_RGBA(0x78, 0xDC, 0xF5, 165));
	int tw = ui_text_width(&ui_font_12, D.osd);
	ui_text(c, &ui_font_12, r.x + (r.w - tw) / 2, r.y + (r.h - ui_font_12.line_h) / 2, D.osd, C_TEXT);
}

static void draw_cursor(struct gfx_canvas *c)
{
	for (int y = 0; y < CURSOR_H; y++) {
		for (int x = 0; CURSOR[y][x]; x++) {
			char k = CURSOR[y][x];
			if (k != ' ') {
				gfx_pixel(c, D.px + x, D.py + y, k == 'X' ? GFX_RGB(0, 0, 0) : GFX_RGB(255, 255, 255));
			}
		}
	}
}

void compose(void)
{
	struct gfx_rect r = D.damage;
	if (gfx_rect_empty(r)) {
		return;
	}
	D.damage = (struct gfx_rect){ 0, 0, 0, 0 };
	struct gfx_canvas *c = D.back;
	gfx_set_clip(c, r);
	if (D.locked) {
		draw_lock(c);
		draw_cursor(c);
		gfx_reset_clip(c);
		gfx_present(&D.screen, c, r);
		return;
	}
	if (D.wallpaper) {
		gfx_blit(c, r.x, r.y, D.wallpaper, r);
	} else {
		gfx_fill(c, r, C_DESK);
	}
	bool any = false;
	for (int i = 0; i < D.count; i++) {
		struct window *w = D.order[i];
		if (w->shown) {
			if (!w->folded) {
				any = true;
			}
			struct gfx_rect sh = { w->pane.x, w->pane.y, w->pane.w + 2, w->pane.h + 2 };
			if (!gfx_rect_empty(gfx_intersect(sh, r))) {
				draw_pane(c, w);
			}
		}
	}
	if (!any) {
		draw_empty(c);
	}
	if (r.y < BAR_H) {
		draw_bar(c);
	}
	if (D.menu_open) {
		draw_menu(c);
	}
	if (D.settings_open) {
		draw_settings(c);
	}
	if (D.osd_until) {
		draw_osd(c);
	}
	draw_cursor(c);
	gfx_reset_clip(c);
	gfx_present(&D.screen, c, r);
}
