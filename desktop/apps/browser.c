/* BabraiBrowser 0.3.0 for ManiOS (ManiDE graphical HTML5 web browser).
 * Full graphical HTML layout engine over libui/libgfx:
 *   - Inline rich-text flow (b, strong, i, em, u, s, del, code, mark, span, a)
 *   - Headings (h1-h6), paragraphs, lists (ul/ol/dl), blockquote, pre, hr
 *   - Multi-column bordered tables (table/tr/th/td)
 *   - Inline CSS (color, background-color, text-align, font-weight, display:none)
 *     + <style> body theming + HTML bgcolor/align/hidden attributes
 *   - Interactive HTML <form> inputs (text, search, password, checkbox, radio,
 *     submit) with live typing, caret, and GET form submission
 *   - Native PNG, GIF87a/89a, and BMP image decoding over HTTP/HTTPS (TLS 1.3)
 *   - Multi-tab browsing, DuckDuckGo search, tracker shield, Aero internal pages. */
#include "browser_font.h"
#include "img_dec.h"
#include "js_dom.h"
#include <ctype.h>
#include <errno.h>
#include <gfx.h>
#include <http.h>
#include <manios.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ui.h>

#define MAX_TABS        6
#define MAX_HIST        16
#define MAX_MARKS       16
#define MAX_LINKS       512
#define MAX_IMAGES      32
#define MAX_FORMS       12
#define MAX_INPUTS      48
#define MAX_NODES       8192
#define MAX_HITBOXES    1024
#define MAX_COLS        8
#define MAX_BOXES       1024
#define MAX_CSS_RULES   3072
#define MAX_CSS_VARS    128
#define MAX_STYLESHEETS 6
#define MAX_CONSOLE     32
#define MAX_LS          32
#define URL_MAX         1024
#define TITLE_MAX       48
#define HTML_CAP        (1024 * 1024)
#define CSS_CAP         (256 * 1024)
#define IMG_CAP         (2 * 1024 * 1024)
#define SCROLLBAR_W     12

/* Inline text style flags */
#define ST_BOLD         (1u << 0)
#define ST_ITALIC       (1u << 1)
#define ST_UNDERLINE    (1u << 2)
#define ST_STRIKE       (1u << 3)
#define ST_CODE         (1u << 4)
#define ST_MARK         (1u << 5)
#define ST_DIM          (1u << 6)
#define ST_HAS_FG       (1u << 7)
#define ST_HAS_BG       (1u << 8)
#define ST_NO_UNDERLINE (1u << 9)
#define ST_PILL         (1u << 10)
#define ST_HAS_BORDER   (1u << 11)
#define ST_SUP          (1u << 12)

/* Auditable built-in tracker blocklist matching babraibrowser_src/src/main/tracking.js */
static const char *const TRACKER_DOMAINS[] = {
	"doubleclick.net",
	"googlesyndication.com",
	"google-analytics.com",
	"googletagmanager.com",
	"googleadservices.com",
	"analytics.google.com",
	"facebook.net",
	"connect.facebook.net",
	"bat.bing.com",
	"ads-twitter.com",
	"analytics.twitter.com",
	"scorecardresearch.com",
	"hotjar.com",
	"static.hotjar.com",
	"fullstory.com",
	"segment.io",
	"api.segment.io",
	"mixpanel.com",
	"cdn.mxpnl.com",
	"amplitude.com",
	NULL
};

static const struct { const char *label; const char *tmpl; } SEARCH_PRESETS[4] = {
	{ "DuckDuckGo",   "https://html.duckduckgo.com/html/?q=%s" },
	{ "Startpage",    "https://www.startpage.com/sp/search?query=%s" },
	{ "Brave Search", "https://search.brave.com/search?q=%s" },
	{ "Wikipedia",    "https://en.wikipedia.org/w/index.php?search=%s" },
};

enum page_mode {
	PAGE_START = 0,
	PAGE_SETTINGS,
	PAGE_WEB,
	PAGE_YT_HOME,
	PAGE_YT_SEARCH,
	PAGE_YT_CHANNEL,
	PAGE_YT_WATCH,
	PAGE_ERROR
};

#define MAX_YT_VIDS 8
#define MAX_YT_SB_CACHE 4

static const struct { const char *label; const char *query; } YT_CATS[6] = {
	{ "Tech & OS", "operating system programming" },
	{ "Music",     "official music video" },
	{ "Gaming",    "retro gaming documentary" },
	{ "Science",   "science physics documentary" },
	{ "Retro PC",  "retro computer 486 dos" },
	{ "News",      "world technology news" },
};

struct yt_video {
	char id[16];
	char title[96];
	char author[64];
	char channel_id[32];
	char date[24];
	char views[32];
	char duration[16];
	char desc[512];
	int img_idx;
};

enum node_kind {
	NODE_RUN = 0,     /* inline styled text run (flows horizontally!) */
	NODE_BREAK,       /* paragraph/block break (y += extra) */
	NODE_HR,          /* horizontal rule */
	NODE_IMG,         /* inline/block decoded image */
	NODE_PRE,         /* preformatted code block */
	NODE_QUOTE,       /* blockquote card */
	NODE_LI_MARKER,   /* bullet or numbered list marker */
	NODE_INPUT,       /* interactive form control (input/checkbox/radio/submit) */
	NODE_TABLE_ROW,   /* one table row of up to MAX_COLS cells */
	NODE_BOX_OPEN,    /* CSS block box open (width/margin/padding/bg/border) */
	NODE_BOX_CLOSE    /* CSS block box close */
};

enum input_kind {
	INP_TEXT = 0,
	INP_PASSWORD,
	INP_CHECKBOX,
	INP_RADIO,
	INP_SUBMIT,
	INP_HIDDEN
};

struct html_form {
	char action[URL_MAX];
	bool is_post;
};

struct html_input {
	int form_idx;
	enum input_kind kind;
	char id[32];
	char name[48];
	char value[128];
	char placeholder[64];
	char onclick[96];
	bool checked;
	bool flat_style;
	bool has_fg, has_bg;
	gfx_color fg, bg;
};

struct table_cell {
	char *text;
	bool is_header;
	bool has_bg;
	bool has_fg;
	gfx_color bg, fg;
	int link_idx;
	int img_idx;
	int16_t img_w, img_h;
};

struct doc_node {
	enum node_kind kind;
	char *text;
	uint32_t style;
	gfx_color fg, bg, border_col;
	uint8_t scale;     /* legacy 1..2; 0/1=body, 2=h1; refined by font_tier */
	uint8_t font_tier; /* 0=auto, 1=small(12), 2=body(15), 3=h2(22), 4=h1(32) */
	uint8_t align;     /* 0=left, 1=center, 2=right */
	uint8_t indent;    /* list/quote nesting level */
	uint8_t pad_x, pad_y, radius_px;
	int link_idx;      /* -1 if none */
	int img_idx;       /* for NODE_IMG */
	int16_t img_w, img_h; /* CSS/HTML target image size (0 = intrinsic) */
	bool img_inline;   /* flow image inline in flex/header/anchor */
	bool space_before; /* exact HTML collapsed space before run */
	bool space_after;  /* exact HTML collapsed space after run */
	bool float_right;  /* right-floated table/sidebar */
	int input_idx;     /* for NODE_INPUT */
	int box_idx;       /* for NODE_BOX_OPEN */
	int extra;         /* break height or list number */
	int ncols;         /* for NODE_TABLE_ROW */
	struct table_cell *cells;
	char id[32];
	bool hidden;
};

enum hit_kind {
	HIT_URL = 0,
	HIT_FOCUS_URL,
	HIT_TOGGLE_SHIELD,
	HIT_INPUT,
	HIT_SUBMIT,
	HIT_CHECK,
	HIT_JS,
	HIT_SET_SEARCH,
	HIT_CLEAR_DATA,
	HIT_YT_SEARCH_BOX,
	HIT_YT_SEARCH_GO,
	HIT_YT_CAT,
	HIT_YT_PLAY,
	HIT_YT_SEEK,
	HIT_YT_SKIP,
	HIT_YT_SPEED
};

struct hitbox {
	struct gfx_rect r;
	enum hit_kind kind;
	int ref;           /* input_idx or form_idx */
	char url[URL_MAX];
};

struct css_props {
	bool has_fg, has_bg, has_grad, no_bg, has_align, bold, italic, underline, no_underline, strike;
	bool has_display, hidden, has_vis, vis_hidden, pos_abs, no_pointer, scale2, bg_clip_text;
	bool has_width, has_max_w, has_height, has_max_h, has_pad, has_margin_auto;
	bool has_border, no_border, has_border_bot, has_radius, has_shadow, float_right;
	bool is_flex, is_grid, is_inline_box;
	gfx_color fg, bg, bg2, border_col;
	uint8_t align, font_tier, grid_cols;
	uint8_t width_unit, max_w_unit, height_unit, max_h_unit; /* 0 = px, 1 = %/vw */
	uint8_t flex_dir; /* 0 = row, 1 = column */
	uint8_t justify;  /* 0 = flex-start, 1 = center, 2 = flex-end, 3 = space-between */
	int width_val, max_w_val, height_val, max_h_val, z_index;
	int pad_px, pad_x, pad_y, margin_top, margin_bot, radius_px, gap_px;
};

struct css_box {
	bool has_bg, has_grad, has_border, has_border_bot, has_width, has_max_w, has_margin_auto;
	bool is_flex, is_grid, hidden, has_shadow, has_content, float_right, has_flex_children;
	char id[32];
	gfx_color bg, bg2, border_col;
	uint8_t width_unit, max_w_unit, flex_dir, justify, grid_cols;
	int width_val, max_w_val;
	int pad_px, pad_x, pad_y, margin_top, margin_bot, radius_px, gap_px;
	int measured_w, measured_h;
};

struct css_var {
	char name[40];
	char val[64];
};

struct css_rule {
	char tag[20];
	char cls[40];
	char cls2[40];
	char id[32];
	char anc_tag[20];
	char anc_cls[40];
	char anc_cls2[40];
	char anc_id[32];
	char root_cls[40];
	bool has_anc;
	bool has_root;
	uint16_t spec;
	struct css_props props;
};

struct tab {
	char url[URL_MAX];
	char base_url[URL_MAX];
	char title[TITLE_MAX];
	char status[160];
	enum page_mode mode;
	char err_title[96];
	char err_detail[256];

	gfx_color page_bg;
	gfx_color page_fg;

	char history[MAX_HIST][URL_MAX];
	int hist_len;
	int hist_pos;

	char (*links)[URL_MAX]; /* heap-allocated [MAX_LINKS][URL_MAX] */
	int nlinks;

	struct gfx_canvas *imgs[MAX_IMAGES];
	int nimgs;

	struct html_form forms[MAX_FORMS];
	int nforms;

	struct html_input inputs[MAX_INPUTS];
	int ninputs;
	int active_input; /* -1 if none focused */

	struct css_rule *css_rules; /* heap-allocated [MAX_CSS_RULES] */
	int ncss;
	int nstylesheets;
	struct css_var css_vars[MAX_CSS_VARS];
	int ncss_vars;

	struct doc_node *nodes; /* heap-allocated array of MAX_NODES */
	int nnodes;

	struct css_box *boxes;  /* heap-allocated array of MAX_BOXES */
	int nboxes;

	struct js_vm *js;
	char *js_src;
	size_t js_len;
	int nscripts_ext;
	int dyn_seq;

	char *raw_html;
	size_t raw_html_len;
	char console_lines[MAX_CONSOLE][128];
	uint8_t console_kind[MAX_CONSOLE]; /* 0=log, 1=repl_in, 2=repl_out */
	int nconsole;

	char yt_channel[64];
	char yt_handle[64];
	char yt_channel_id[32];
	char yt_query[96];
	int yt_cat_idx;
	struct yt_video yt_vids[MAX_YT_VIDS];
	int yt_nvids;
	struct yt_video yt_cur;

	/* YouTube storyboard video player state */
	char yt_sb_base[512];
	char yt_sb_rs[128];
	char yt_sb_name[24];
	int yt_sb_lvl;
	int yt_sb_fw, yt_sb_fh;
	int yt_sb_cols, yt_sb_rows;
	int yt_sb_cnt;
	int yt_sb_iv_ms;
	struct {
		int sheet;
		struct gfx_canvas *cv;
	} yt_sb_cache[MAX_YT_SB_CACHE];
	int yt_sb_next_evict;
	int yt_sb_fail_sheet;
	int yt_dur_sec;
	int yt_cur_ms;
	int yt_speed;
	bool yt_playing;

	struct hitbox *hits; /* heap-allocated [MAX_HITBOXES] */
	int nhits;

	int scroll_y;
	int content_h;
	bool babrai_ca;
};

struct bookmark {
	char title[32];
	char url[URL_MAX];
	gfx_color color;
	char glyph;
};

#define MAX_RECENT    12
#define MAX_DOWNLOADS 12

struct recent_item {
	char title[48];
	char url[URL_MAX];
};

struct dl_item {
	char name[48];
	char url[URL_MAX];
	char saved_path[96];
	size_t bytes;
};

struct app {
	struct ui *ui;
	struct ui_widget *tab_btns[MAX_TABS];
	struct ui_widget *btn_new, *btn_close;
	struct ui_widget *btn_back, *btn_fwd, *btn_reload, *btn_home;
	struct ui_widget *btn_sec, *url_entry, *btn_go, *btn_mark, *btn_shield, *btn_devtools, *btn_menu;
	struct ui_widget *viewport;
	struct ui_widget *status_lbl;

	bool devtools_open;
	int devtools_tab; /* 0=Console, 1=Elements, 2=Source */
	bool repl_focused;
	char repl_buf[160];

	bool find_open;
	char find_buf[64];
	int find_matches;

	bool yt_search_focused;
	char yt_search_buf[96];

	bool menu_open;
	int search_idx; /* index into SEARCH_PRESETS */
	int zoom_step;  /* 0 = 100%, 1 = 200% */
	char clear_msg[64];

	struct recent_item recent[MAX_RECENT];
	int nrecent;
	struct dl_item downloads[MAX_DOWNLOADS];
	int ndownloads;

	struct tab tabs[MAX_TABS];
	int ntabs;
	int cur;

	struct bookmark marks[MAX_MARKS];
	int nmarks;

	bool shield_on;
	int blocked_count;

	int hover_hit;
	bool dragging_sb;
};

static void open_new_tab(struct app *a, const char *url);
static void navigate_req(struct app *a, const char *url, bool record_hist, const char *post_body);
static void navigate(struct app *a, const char *url, bool record_hist)
{
	navigate_req(a, url, record_hist, NULL);
}
static void refresh_ui(struct app *a);
static void submit_form(struct app *a, struct tab *t, int form_idx);
static void record_recent(struct app *a, const char *url, const char *title);
static void yt_sync_timer(struct app *a);
static void yt_open_search(struct app *a, const char *query);
static void yt_select_cat(struct app *a, int cat_idx);
static struct gfx_canvas *yt_find_sb_sheet(const struct tab *t, int sheet);
static struct gfx_canvas *yt_ensure_sb_sheet(struct app *a, struct tab *t, int sheet);
static void yt_seek_ms(struct app *a, struct tab *t, int new_ms);
static void yt_toggle_play(struct app *a, struct tab *t);

/* --- String, CSS Color & URL helpers --- */

static int strncasecmp_local(const char *a, const char *b, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		unsigned char ca = (unsigned char)a[i];
		unsigned char cb = (unsigned char)b[i];
		if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
		if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
		if (ca != cb || ca == 0) return (int)ca - (int)cb;
	}
	return 0;
}

static bool strcasestr_local(const char *hay, const char *needle)
{
	size_t nlen = strlen(needle);
	if (!nlen) return true;
	for (const char *p = hay; *p; p++) {
		if (strncasecmp_local(p, needle, nlen) == 0) return true;
	}
	return false;
}

static int hex_val(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

static uint8_t parse_css_alpha(const char *s)
{
	while (*s == ' ' || *s == '\t' || *s == ',' || *s == '/') s++;
	if (strncasecmp_local(s, "var(", 4) == 0) return 255;
	if (!((*s >= '0' && *s <= '9') || *s == '.')) return 255;
	int whole = 0, frac = 0, fdiv = 1;
	while (*s >= '0' && *s <= '9') { whole = whole * 10 + (*s - '0'); s++; }
	if (*s == '.') {
		s++;
		while (*s >= '0' && *s <= '9' && fdiv < 1000) {
			frac = frac * 10 + (*s - '0');
			fdiv *= 10;
			s++;
		}
		while (*s >= '0' && *s <= '9') s++;
	}
	int a;
	if (*s == '%') {
		a = (whole * 255 + (frac * 255) / fdiv) / 100;
	} else {
		a = whole * 255 + (frac * 255) / fdiv;
	}
	if (a < 0) a = 0;
	if (a > 255) a = 255;
	return (uint8_t)a;
}

static const char *skip_css_num(const char *p, int *out)
{
	while (*p == ' ' || *p == '\t' || *p == ',') p++;
	int neg = 0;
	if (*p == '-') { neg = 1; p++; }
	else if (*p == '+') p++;
	if (!(*p >= '0' && *p <= '9') && *p != '.') return NULL;
	int v = 0;
	while (*p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); p++; }
	if (*p == '.') { p++; while (*p >= '0' && *p <= '9') p++; }
	if (*p == '%') { v = (v * 255) / 100; p++; }
	*out = neg ? -v : v;
	return p;
}

static bool parse_css_color(const char *s, gfx_color *out)
{
	if (!s) return false;
	while (*s == ' ' || *s == '\t') s++;
	if (strncasecmp_local(s, "transparent", 11) == 0 &&
	    (s[11] == 0 || s[11] == ';' || s[11] == ' ' || s[11] == ')' || s[11] == ',')) {
		*out = GFX_RGBA(0, 0, 0, 0);
		return true;
	}
	if (*s == '#') {
		s++;
		size_t n = 0;
		while (hex_val(s[n]) >= 0) n++;
		if (n == 3 || n == 4) {
			int r = hex_val(s[0]) * 17;
			int g = hex_val(s[1]) * 17;
			int b = hex_val(s[2]) * 17;
			int a = (n == 4) ? hex_val(s[3]) * 17 : 255;
			*out = GFX_RGBA(r, g, b, a);
			return true;
		}
		if (n == 6 || n == 8) {
			int r = hex_val(s[0]) * 16 + hex_val(s[1]);
			int g = hex_val(s[2]) * 16 + hex_val(s[3]);
			int b = hex_val(s[4]) * 16 + hex_val(s[5]);
			int a = (n == 8) ? (hex_val(s[6]) * 16 + hex_val(s[7])) : 255;
			*out = GFX_RGBA(r, g, b, a);
			return true;
		}
		return false;
	}
	if (strncasecmp_local(s, "rgb(", 4) == 0 || strncasecmp_local(s, "rgba(", 5) == 0) {
		const char *p = (s[3] == '(') ? (s + 4) : (s + 5);
		int r = 0, g = 0, b = 0;
		p = skip_css_num(p, &r); if (!p) return false;
		p = skip_css_num(p, &g); if (!p) return false;
		p = skip_css_num(p, &b); if (!p) return false;
		uint8_t a = 255;
		while (*p == ' ' || *p == '\t') p++;
		if (*p == ',' || *p == '/') a = parse_css_alpha(p + 1);
		if (r < 0) r = 0;
		if (r > 255) r = 255;
		if (g < 0) g = 0;
		if (g > 255) g = 255;
		if (b < 0) b = 0;
		if (b > 255) b = 255;
		*out = GFX_RGBA(r, g, b, a);
		return true;
	}
	if (strncasecmp_local(s, "hsl(", 4) == 0 || strncasecmp_local(s, "hsla(", 5) == 0) {
		const char *p = (s[3] == '(') ? (s + 4) : (s + 5);
		int h = atoi(p);
		while (*p && *p != ',' && *p != ' ' && *p != ')') p++;
		while (*p == ' ' || *p == ',') p++;
		int sat = atoi(p);
		while (*p && *p != ',' && *p != ' ' && *p != ')') p++;
		while (*p == ' ' || *p == ',') p++;
		int lig = atoi(p);
		while (*p && *p != ',' && *p != '/' && *p != ')') p++;
		uint8_t a = (*p == ',' || *p == '/') ? parse_css_alpha(p + 1) : 255;
		h = ((h % 360) + 360) % 360;
		if (sat < 0) sat = 0;
		if (sat > 100) sat = 100;
		if (lig < 0) lig = 0;
		if (lig > 100) lig = 100;
		int t2 = 2 * lig - 100;
		if (t2 < 0) t2 = -t2;
		int c = ((100 - t2) * sat) / 100;
		int hm = (h % 120) - 60;
		if (hm < 0) hm = -hm;
		int x = (c * (60 - hm)) / 60;
		int m = lig - c / 2;
		int rr = 0, gg = 0, bb = 0;
		if (h < 60) { rr = c; gg = x; }
		else if (h < 120) { rr = x; gg = c; }
		else if (h < 180) { gg = c; bb = x; }
		else if (h < 240) { gg = x; bb = c; }
		else if (h < 300) { rr = x; bb = c; }
		else { rr = c; bb = x; }
		int R = ((rr + m) * 255) / 100;
		int G = ((gg + m) * 255) / 100;
		int B = ((bb + m) * 255) / 100;
		if (R < 0) R = 0;
		if (R > 255) R = 255;
		if (G < 0) G = 0;
		if (G > 255) G = 255;
		if (B < 0) B = 0;
		if (B > 255) B = 255;
		*out = GFX_RGBA(R, G, B, a);
		return true;
	}
	static const struct { const char *name; gfx_color c; } NAMED[] = {
		{ "black",     GFX_RGB(0, 0, 0) },
		{ "white",     GFX_RGB(255, 255, 255) },
		{ "red",       GFX_RGB(220, 38, 38) },
		{ "green",     GFX_RGB(22, 163, 74) },
		{ "blue",      GFX_RGB(37, 99, 235) },
		{ "navy",      GFX_RGB(30, 58, 138) },
		{ "teal",      GFX_RGB(13, 148, 136) },
		{ "cyan",      GFX_RGB(6, 182, 212) },
		{ "aqua",      GFX_RGB(6, 182, 212) },
		{ "yellow",    GFX_RGB(234, 179, 8) },
		{ "orange",    GFX_RGB(249, 115, 22) },
		{ "purple",    GFX_RGB(147, 51, 234) },
		{ "magenta",   GFX_RGB(219, 39, 119) },
		{ "pink",      GFX_RGB(236, 72, 153) },
		{ "violet",    GFX_RGB(139, 92, 246) },
		{ "gray",      GFX_RGB(100, 116, 139) },
		{ "grey",      GFX_RGB(100, 116, 139) },
		{ "lightgray", GFX_RGB(211, 211, 211) },
		{ "darkgray",  GFX_RGB(105, 105, 105) },
		{ "silver",    GFX_RGB(203, 213, 225) },
		{ "whitesmoke",GFX_RGB(245, 245, 245) },
		{ "maroon",    GFX_RGB(127, 29, 29) },
		{ "olive",     GFX_RGB(101, 163, 13) },
		{ "lime",      GFX_RGB(132, 204, 22) },
		{ "indigo",    GFX_RGB(79, 70, 229) },
		{ "gold",      GFX_RGB(217, 119, 6) },
		{ "crimson",   GFX_RGB(190, 18, 60) },
		{ "darkblue",  GFX_RGB(30, 64, 175) },
		{ "darkgreen", GFX_RGB(21, 128, 61) },
		{ "coral",     GFX_RGB(255, 127, 80) },
		{ "tomato",    GFX_RGB(255, 99, 71) },
		{ "steelblue", GFX_RGB(70, 130, 180) },
		{ "royalblue", GFX_RGB(65, 105, 225) },
		{ "midnightblue", GFX_RGB(25, 25, 112) },
	};
	for (size_t i = 0; i < sizeof(NAMED) / sizeof(NAMED[0]); i++) {
		size_t nl = strlen(NAMED[i].name);
		if (strncasecmp_local(s, NAMED[i].name, nl) == 0 &&
		    (s[nl] == 0 || s[nl] == ';' || s[nl] == ' ' || s[nl] == '}' || s[nl] == ',' || s[nl] == ')')) {
			*out = NAMED[i].c;
			return true;
		}
	}
	return false;
}

static bool parse_css_gradient(const char *s, gfx_color *c1, gfx_color *c2)
{
	const char *g = strstr(s, "gradient(");
	if (!g) return false;
	const char *p = g + 9;
	bool got1 = false, got2 = false;
	gfx_color a = 0, b = 0;
	while (*p) {
		while (*p == ' ' || *p == '\t' || *p == ',') p++;
		if (!*p || *p == ')') break;
		gfx_color col;
		if (parse_css_color(p, &col)) {
			if (GFX_A(col) > 0) {
				if (!got1) { a = col; got1 = true; }
				b = col; got2 = true;
			}
			/* Skip past this color token */
			int par = 0;
			while (*p && (par > 0 || (*p != ',' && *p != ')'))) {
				if (*p == '(') par++;
				else if (*p == ')') par--;
				p++;
			}
		} else {
			while (*p && *p != ',' && *p != ')') p++;
		}
	}
	if (!got1) return false;
	*c1 = a;
	*c2 = got2 ? b : a;
	return true;
}

static bool parse_css_len(const char *s, int *val, uint8_t *unit)
{
	while (*s == ' ' || *s == '\t') s++;
	if (!*s || !((*s >= '0' && *s <= '9') || *s == '.' || *s == '-')) return false;
	int neg = 0;
	if (*s == '-') { neg = 1; s++; }
	int whole = 0, frac = 0, fdiv = 1;
	while (*s >= '0' && *s <= '9') {
		if (whole < 100000) whole = whole * 10 + (*s - '0');
		s++;
	}
	if (*s == '.') {
		s++;
		while (*s >= '0' && *s <= '9') {
			if (fdiv < 1000) { frac = frac * 10 + (*s - '0'); fdiv *= 10; }
			s++;
		}
	}
	int v = whole;
	if (*s == '%' || (tolower((unsigned char)s[0]) == 'v' && tolower((unsigned char)s[1]) == 'w')) {
		*val = neg ? -v : v;
		if (unit) *unit = 1;
		return true;
	}
	if (tolower((unsigned char)s[0]) == 'v' && tolower((unsigned char)s[1]) == 'h') {
		v = whole * 6 + (frac * 6 + fdiv / 2) / fdiv; /* ~600px viewport height */
	} else if (tolower((unsigned char)s[0]) == 'e' && tolower((unsigned char)s[1]) == 'm') {
		v = whole * 16 + (frac * 16 + fdiv / 2) / fdiv;
	} else if (tolower((unsigned char)s[0]) == 'r' && tolower((unsigned char)s[1]) == 'e' &&
	           tolower((unsigned char)s[2]) == 'm') {
		v = whole * 16 + (frac * 16 + fdiv / 2) / fdiv;
	} else if (tolower((unsigned char)s[0]) == 'p' && tolower((unsigned char)s[1]) == 't') {
		v = (whole * 4 + (frac * 4 + fdiv / 2) / fdiv) / 3;
	} else if (frac > 0 && fdiv > 0) {
		v = whole + (frac * 2 >= fdiv ? 1 : 0);
	}
	*val = neg ? -v : v;
	if (unit) *unit = 0;
	return true;
}

static void css_var_set(struct tab *t, const char *name, const char *val)
{
	if (!t || !name || !name[0] || !val) return;
	for (int i = 0; i < t->ncss_vars; i++) {
		if (strcmp(t->css_vars[i].name, name) == 0) {
			snprintf(t->css_vars[i].val, sizeof(t->css_vars[i].val), "%s", val);
			return;
		}
	}
	if (t->ncss_vars < MAX_CSS_VARS) {
		snprintf(t->css_vars[t->ncss_vars].name, sizeof(t->css_vars[0].name), "%s", name);
		snprintf(t->css_vars[t->ncss_vars].val, sizeof(t->css_vars[0].val), "%s", val);
		t->ncss_vars++;
	}
}

static const char *css_var_get(const struct tab *t, const char *name)
{
	if (!t || !name) return NULL;
	for (int i = 0; i < t->ncss_vars; i++) {
		if (strcmp(t->css_vars[i].name, name) == 0) return t->css_vars[i].val;
	}
	return NULL;
}

static void parse_inline_css_ctx(struct tab *t, const char *style, struct css_props *p)
{
	if (!style || !style[0]) return;
	const char *cur = style;
	while (*cur) {
		while (*cur == ' ' || *cur == '\t' || *cur == '\r' || *cur == '\n' || *cur == ';') cur++;
		if (!*cur) break;
		const char *colon = strchr(cur, ':');
		if (!colon) break;
		const char *semi = strchr(colon + 1, ';');
		size_t klen = (size_t)(colon - cur);
		while (klen > 0 && (cur[klen - 1] == ' ' || cur[klen - 1] == '\t')) klen--;
		const char *val = colon + 1;
		while (*val == ' ' || *val == '\t') val++;
		size_t vlen = semi ? (size_t)(semi - val) : strlen(val);
		char vbuf[160];
		if (vlen >= sizeof(vbuf)) vlen = sizeof(vbuf) - 1;
		memcpy(vbuf, val, vlen);
		vbuf[vlen] = 0;
		/* Strip !important */
		char *imp = strchr(vbuf, '!');
		if (imp) *imp = 0;
		vlen = strlen(vbuf);
		while (vlen > 0 && (vbuf[vlen - 1] == ' ' || vbuf[vlen - 1] == '\t')) vbuf[--vlen] = 0;

		/* CSS custom property definition: --name: value */
		if (klen > 2 && cur[0] == '-' && cur[1] == '-') {
			char kname[40];
			size_t kn = klen < sizeof(kname) - 1 ? klen : sizeof(kname) - 1;
			memcpy(kname, cur, kn);
			kname[kn] = 0;
			css_var_set(t, kname, vbuf);
			if (!semi) break;
			cur = semi + 1;
			continue;
		}
		/* Resolve var(--name[, fallback]) */
		if (t && strncasecmp_local(vbuf, "var(", 4) == 0) {
			char vn[40], fb[64];
			fb[0] = 0;
			const char *vp = vbuf + 4;
			while (*vp == ' ') vp++;
			size_t vi = 0;
			while (*vp && *vp != ')' && *vp != ',' && *vp != ' ' && vi + 1 < sizeof(vn))
				vn[vi++] = *vp++;
			vn[vi] = 0;
			while (*vp == ' ') vp++;
			if (*vp == ',') {
				vp++;
				while (*vp == ' ') vp++;
				size_t fi = 0;
				while (*vp && *vp != ')' && fi + 1 < sizeof(fb)) fb[fi++] = *vp++;
				fb[fi] = 0;
			}
			const char *rv = css_var_get(t, vn);
			if (rv) snprintf(vbuf, sizeof(vbuf), "%s", rv);
			else if (fb[0]) snprintf(vbuf, sizeof(vbuf), "%s", fb);
		}

		if (klen == 5 && strncasecmp_local(cur, "color", 5) == 0) {
			gfx_color c = 0;
			if (parse_css_color(vbuf, &c) && GFX_A(c) > 0) { p->fg = c; p->has_fg = true; }
		} else if ((klen == 16 && strncasecmp_local(cur, "background-color", 16) == 0) ||
		           (klen == 10 && strncasecmp_local(cur, "background", 10) == 0) ||
		           (klen == 16 && strncasecmp_local(cur, "background-image", 16) == 0)) {
			if (strncasecmp_local(vbuf, "none", 4) == 0 ||
			    strncasecmp_local(vbuf, "transparent", 11) == 0) {
				p->no_bg = true;
				p->has_bg = false;
				p->has_grad = false;
			} else {
				gfx_color g1 = 0, g2 = 0;
				if (parse_css_gradient(vbuf, &g1, &g2)) {
					p->bg = g1; p->bg2 = g2; p->has_bg = true; p->has_grad = true; p->no_bg = false;
				} else {
					const char *hash = strchr(vbuf, '#');
					gfx_color c = 0;
					bool ok = (hash && parse_css_color(hash, &c)) || parse_css_color(vbuf, &c);
					if (ok && GFX_A(c) > 0) { p->bg = c; p->has_bg = true; p->no_bg = false; }
				}
			}
		} else if ((klen == 15 && strncasecmp_local(cur, "background-clip", 15) == 0) ||
		           (klen == 23 && strncasecmp_local(cur, "-webkit-background-clip", 23) == 0)) {
			if (strcasestr_local(vbuf, "text")) p->bg_clip_text = true;
		} else if (klen == 10 && strncasecmp_local(cur, "text-align", 10) == 0) {
			if (strncasecmp_local(vbuf, "center", 6) == 0) { p->align = 1; p->has_align = true; }
			else if (strncasecmp_local(vbuf, "right", 5) == 0) { p->align = 2; p->has_align = true; }
			else if (strncasecmp_local(vbuf, "left", 4) == 0) { p->align = 0; p->has_align = true; }
		} else if (klen == 11 && strncasecmp_local(cur, "font-weight", 11) == 0) {
			if (strncasecmp_local(vbuf, "bold", 4) == 0 || atoi(vbuf) >= 600) p->bold = true;
		} else if (klen == 10 && strncasecmp_local(cur, "font-style", 10) == 0) {
			if (strncasecmp_local(vbuf, "italic", 6) == 0) p->italic = true;
		} else if (klen == 15 && strncasecmp_local(cur, "text-decoration", 15) == 0) {
			if (strcasestr_local(vbuf, "underline")) p->underline = true;
			else if (strcasestr_local(vbuf, "line-through")) p->strike = true;
			else if (strcasestr_local(vbuf, "none")) p->no_underline = true;
		} else if (klen == 9 && strncasecmp_local(cur, "font-size", 9) == 0) {
			int sz = 0;
			uint8_t u = 0;
			if (parse_css_len(vbuf, &sz, &u) && u == 0) {
				if (sz == 0 && vbuf[0] == '0') p->hidden = true;
				else if (sz <= 13) p->font_tier = 1;
				else if (sz <= 18) p->font_tier = 2;
				else if (sz <= 27) { p->font_tier = 3; p->scale2 = true; }
				else { p->font_tier = 4; p->scale2 = true; }
			}
		} else if (klen == 5 && strncasecmp_local(cur, "width", 5) == 0) {
			int wv = 0; uint8_t wu = 0;
			if (parse_css_len(vbuf, &wv, &wu) && wv > 0) {
				p->has_width = true; p->width_val = wv; p->width_unit = wu;
			}
		} else if (klen == 9 && strncasecmp_local(cur, "max-width", 9) == 0) {
			int wv = 0; uint8_t wu = 0;
			if (parse_css_len(vbuf, &wv, &wu) && wv > 0) {
				p->has_max_w = true; p->max_w_val = wv; p->max_w_unit = wu;
			}
		} else if (klen == 6 && strncasecmp_local(cur, "height", 6) == 0) {
			int hv = 0; uint8_t hu = 0;
			if (parse_css_len(vbuf, &hv, &hu) && hv > 0) {
				p->has_height = true; p->height_val = hv; p->height_unit = hu;
			}
		} else if (klen == 7 && strncasecmp_local(cur, "padding", 7) == 0) {
			int pv = 0; uint8_t pu = 0;
			if (parse_css_len(vbuf, &pv, &pu) && pu == 0 && pv >= 0) {
				if (pv > 48) pv = 48;
				p->has_pad = true; p->pad_px = pv; p->pad_y = pv; p->pad_x = pv;
				const char *sp = strchr(vbuf, ' ');
				if (sp) {
					int px2 = 0; uint8_t pu2 = 0;
					if (parse_css_len(sp + 1, &px2, &pu2) && pu2 == 0 && px2 >= 0) {
						if (px2 > 48) px2 = 48;
						p->pad_x = px2;
					}
				}
			}
		} else if ((klen == 12 && strncasecmp_local(cur, "padding-left", 12) == 0) ||
		           (klen == 13 && strncasecmp_local(cur, "padding-right", 13) == 0)) {
			int pv = 0; uint8_t pu = 0;
			if (parse_css_len(vbuf, &pv, &pu) && pu == 0 && pv >= 0) {
				if (pv > 48) pv = 48;
				p->has_pad = true; p->pad_x = pv;
				if (!p->pad_px) p->pad_px = pv;
			}
		} else if ((klen == 11 && strncasecmp_local(cur, "padding-top", 11) == 0) ||
		           (klen == 14 && strncasecmp_local(cur, "padding-bottom", 14) == 0)) {
			int pv = 0; uint8_t pu = 0;
			if (parse_css_len(vbuf, &pv, &pu) && pu == 0 && pv >= 0) {
				if (pv > 48) pv = 48;
				p->has_pad = true; p->pad_y = pv;
				if (!p->pad_px) p->pad_px = pv;
			}
		} else if (klen == 6 && strncasecmp_local(cur, "margin", 6) == 0) {
			if (strcasestr_local(vbuf, "auto")) p->has_margin_auto = true;
			int mv = 0; uint8_t mu = 0;
			if (parse_css_len(vbuf, &mv, &mu) && mu == 0 && mv > 0) {
				if (mv > 48) mv = 48;
				p->margin_top = mv;
				p->margin_bot = mv;
			}
		} else if ((klen == 11 && strncasecmp_local(cur, "margin-left", 11) == 0) ||
		           (klen == 12 && strncasecmp_local(cur, "margin-right", 12) == 0)) {
			if (strcasestr_local(vbuf, "auto")) p->has_margin_auto = true;
		} else if (klen == 10 && strncasecmp_local(cur, "margin-top", 10) == 0) {
			int mv = 0; uint8_t mu = 0;
			if (parse_css_len(vbuf, &mv, &mu) && mu == 0 && mv > 0) {
				if (mv > 48) mv = 48;
				p->margin_top = mv;
			}
		} else if (klen == 13 && strncasecmp_local(cur, "margin-bottom", 13) == 0) {
			int mv = 0; uint8_t mu = 0;
			if (parse_css_len(vbuf, &mv, &mu) && mu == 0 && mv > 0) {
				if (mv > 48) mv = 48;
				p->margin_bot = mv;
			}
		} else if ((klen == 6 && strncasecmp_local(cur, "border", 6) == 0) ||
		           (klen == 12 && strncasecmp_local(cur, "border-color", 12) == 0)) {
			if (strcasestr_local(vbuf, "none") || strcasestr_local(vbuf, "transparent") ||
			    strcmp(vbuf, "0") == 0 || strncmp(vbuf, "0px", 3) == 0) {
				p->no_border = true;
				p->has_border = false;
			} else {
				p->has_border = true;
				p->no_border = false;
				p->border_col = GFX_RGB(203, 213, 225);
				const char *hash = strchr(vbuf, '#');
				const char *rgbp = strstr(vbuf, "rgb");
				if (hash) parse_css_color(hash, &p->border_col);
				else if (rgbp) parse_css_color(rgbp, &p->border_col);
				else {
					const char *sp = strrchr(vbuf, ' ');
					if (sp) parse_css_color(sp + 1, &p->border_col);
					else parse_css_color(vbuf, &p->border_col);
				}
			}
		} else if (klen == 13 && strncasecmp_local(cur, "border-bottom", 13) == 0) {
			if (!strcasestr_local(vbuf, "none") && vbuf[0] != '0') {
				p->has_border_bot = true;
				p->border_col = GFX_RGB(162, 169, 177);
				const char *hash = strchr(vbuf, '#');
				const char *rgbp = strstr(vbuf, "rgb");
				if (hash) parse_css_color(hash, &p->border_col);
				else if (rgbp) parse_css_color(rgbp, &p->border_col);
			}
		} else if (klen == 5 && strncasecmp_local(cur, "float", 5) == 0) {
			if (strncasecmp_local(vbuf, "right", 5) == 0) p->float_right = true;
			else p->float_right = false;
		} else if (klen == 13 && strncasecmp_local(cur, "border-radius", 13) == 0) {
			int rv = 0; uint8_t ru = 0;
			if (parse_css_len(vbuf, &rv, &ru) && ru == 0 && rv > 0) {
				if (rv > 24) rv = 24;
				p->has_radius = true; p->radius_px = rv;
			}
		} else if (klen == 10 && strncasecmp_local(cur, "box-shadow", 10) == 0) {
			if (!strcasestr_local(vbuf, "none")) p->has_shadow = true;
		} else if (klen == 7 && strncasecmp_local(cur, "display", 7) == 0) {
			p->has_display = true;
			if (strncasecmp_local(vbuf, "none", 4) == 0) {
				p->hidden = true;
			} else {
				p->hidden = false;
				if (strncasecmp_local(vbuf, "inline-block", 12) == 0 ||
				    strncasecmp_local(vbuf, "inline-flex", 11) == 0) {
					p->is_inline_box = true;
				} else if (strcasestr_local(vbuf, "flex")) {
					p->is_flex = true;
				} else if (strcasestr_local(vbuf, "grid")) {
					p->is_grid = true;
					if (p->grid_cols == 0) p->grid_cols = 2;
				}
			}
		} else if (klen == 21 && strncasecmp_local(cur, "grid-template-columns", 21) == 0) {
			const char *rep = strstr(vbuf, "repeat(");
			int cols = 0;
			if (rep) {
				cols = atoi(rep + 7);
			} else {
				const char *gp = vbuf;
				while (*gp) {
					while (*gp == ' ' || *gp == '\t') gp++;
					if (!*gp) break;
					cols++;
					int par = 0;
					while (*gp && (par > 0 || (*gp != ' ' && *gp != '\t'))) {
						if (*gp == '(') par++;
						else if (*gp == ')') par--;
						gp++;
					}
				}
			}
			if (cols >= 1) {
				if (cols > 4) cols = 4;
				p->is_grid = true;
				p->grid_cols = (uint8_t)cols;
			}
		} else if (klen == 14 && strncasecmp_local(cur, "flex-direction", 14) == 0) {
			if (strcasestr_local(vbuf, "column")) p->flex_dir = 1;
			else p->flex_dir = 0;
		} else if (klen == 15 && strncasecmp_local(cur, "justify-content", 15) == 0) {
			if (strcasestr_local(vbuf, "space-between")) p->justify = 3;
			else if (strcasestr_local(vbuf, "center")) p->justify = 1;
			else if (strcasestr_local(vbuf, "end")) p->justify = 2;
			else p->justify = 0;
		} else if ((klen == 3 && strncasecmp_local(cur, "gap", 3) == 0) ||
		           (klen == 10 && strncasecmp_local(cur, "column-gap", 10) == 0)) {
			int gv = 0; uint8_t gu = 0;
			if (parse_css_len(vbuf, &gv, &gu) && gu == 0 && gv >= 0) {
				if (gv > 48) gv = 48;
				p->gap_px = gv;
			}
		} else if (klen == 10 && strncasecmp_local(cur, "visibility", 10) == 0) {
			p->has_vis = true;
			if (strncasecmp_local(vbuf, "hidden", 6) == 0 || strncasecmp_local(vbuf, "collapse", 8) == 0)
				p->vis_hidden = true;
			else if (strncasecmp_local(vbuf, "visible", 7) == 0)
				p->vis_hidden = false;
		} else if (klen == 7 && strncasecmp_local(cur, "opacity", 7) == 0) {
			if (strcmp(vbuf, "0") == 0 || strcmp(vbuf, "0.0") == 0 ||
			    strcmp(vbuf, ".0") == 0 || strcmp(vbuf, "0%") == 0) {
				p->has_vis = true;
				p->vis_hidden = true;
			} else {
				p->has_vis = true;
				p->vis_hidden = false;
			}
		} else if (klen == 8 && strncasecmp_local(cur, "position", 8) == 0) {
			if (strncasecmp_local(vbuf, "absolute", 8) == 0 || strncasecmp_local(vbuf, "fixed", 5) == 0)
				p->pos_abs = true;
			else
				p->pos_abs = false;
		} else if (klen == 14 && strncasecmp_local(cur, "pointer-events", 14) == 0) {
			if (strncasecmp_local(vbuf, "none", 4) == 0) p->no_pointer = true;
		} else if (klen == 7 && strncasecmp_local(cur, "z-index", 7) == 0) {
			p->z_index = atoi(vbuf);
		} else if (klen == 10 && strncasecmp_local(cur, "max-height", 10) == 0) {
			if (strcmp(vbuf, "0") == 0 || strcmp(vbuf, "0px") == 0) {
				p->has_vis = true;
				p->vis_hidden = true;
			} else {
				int hv = 0; uint8_t hu = 0;
				if (parse_css_len(vbuf, &hv, &hu) && hv > 0) {
					p->has_max_h = true; p->max_h_val = hv; p->max_h_unit = hu;
				}
			}
		} else if (klen == 4 && strncasecmp_local(cur, "clip", 4) == 0) {
			if (strcasestr_local(vbuf, "rect(0") || strcasestr_local(vbuf, "rect(1px")) {
				p->has_vis = true;
				p->vis_hidden = true;
			}
		}
		if (!semi) break;
		cur = semi + 1;
	}
}

static bool extract_host(const char *url, char *out, size_t cap)
{
	const char *p = strstr(url, "://");
	p = p ? p + 3 : url;
	size_t n = 0;
	while (p[n] && p[n] != '/' && p[n] != ':' && p[n] != '?' && n + 1 < cap) {
		out[n] = (char)tolower((unsigned char)p[n]);
		n++;
	}
	out[n] = 0;
	return n > 0;
}

static bool host_has_tld(const char *host, const char *tld)
{
	if (!host || !host[0] || !tld || !tld[0]) return false;
	size_t hl = strlen(host), tl = strlen(tld);
	if (hl == tl && strcmp(host, tld) == 0) return true;
	return hl > tl && host[hl - tl - 1] == '.' && strcmp(host + hl - tl, tld) == 0;
}

static int private_tld_kind(const char *host)
{
	if (host_has_tld(host, "babrai")) return 1;
	if (host_has_tld(host, "maneki")) return 2;
	return 0;
}

static bool is_tracker_url(const char *url)
{
	char host[128];
	if (!extract_host(url, host, sizeof(host))) return false;
	size_t hl = strlen(host);
	for (int i = 0; TRACKER_DOMAINS[i]; i++) {
		size_t dl = strlen(TRACKER_DOMAINS[i]);
		if (hl == dl && strcmp(host, TRACKER_DOMAINS[i]) == 0) return true;
		if (hl > dl && host[hl - dl - 1] == '.' && strcmp(host + hl - dl, TRACKER_DOMAINS[i]) == 0)
			return true;
	}
	return false;
}

static void resolve_url(const char *base, const char *rel, char *out, size_t cap)
{
	if (!rel || !rel[0]) { out[0] = 0; return; }
	if (strncmp(rel, "http://", 7) == 0 || strncmp(rel, "https://", 8) == 0 ||
	    strncmp(rel, "babrai://", 9) == 0 || strncmp(rel, "chrome://", 9) == 0) {
		snprintf(out, cap, "%s", rel);
		return;
	}
	if (strncmp(rel, "//", 2) == 0) {
		const char *scheme = (strncmp(base, "http://", 7) == 0) ? "http:" : "https:";
		snprintf(out, cap, "%s%s", scheme, rel);
		return;
	}
	const char *p = strstr(base, "://");
	if (!p) { snprintf(out, cap, "%s", rel); return; }
	const char *h = p + 3;
	const char *slash = strchr(h, '/');
	size_t origin_len = slash ? (size_t)(slash - base) : strlen(base);
	char origin[160];
	if (origin_len >= sizeof(origin)) origin_len = sizeof(origin) - 1;
	memcpy(origin, base, origin_len);
	origin[origin_len] = 0;
	if (rel[0] == '/') {
		snprintf(out, cap, "%s%s", origin, rel);
	} else if (rel[0] == '?') {
		const char *q = strchr(base, '?');
		size_t bl = q ? (size_t)(q - base) : strlen(base);
		if (bl + strlen(rel) + 1 < cap) {
			memcpy(out, base, bl);
			snprintf(out + bl, cap - bl, "%s", rel);
		} else {
			snprintf(out, cap, "%s/%s", origin, rel);
		}
	} else {
		/* Resolve relative path against base's current directory */
		const char *q = strchr(base, '?');
		size_t path_end = q ? (size_t)(q - base) : strlen(base);
		size_t last_sl = 0;
		for (size_t k = (size_t)(h - base); k < path_end; k++) {
			if (base[k] == '/') last_sl = k;
		}
		if (last_sl > 0 && last_sl + 1 < sizeof(origin)) {
			memcpy(origin, base, last_sl + 1);
			origin[last_sl + 1] = 0;
			snprintf(out, cap, "%s%s", origin, rel);
		} else {
			snprintf(out, cap, "%s/%s", origin, rel);
		}
	}
}

static void url_encode(const char *in, char *out, size_t cap)
{
	static const char HEX[] = "0123456789ABCDEF";
	size_t o = 0;
	for (size_t i = 0; in[i] && o + 4 < cap; i++) {
		unsigned char c = (unsigned char)in[i];
		if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
			out[o++] = (char)c;
		} else if (c == ' ') {
			out[o++] = '+';
		} else {
			out[o++] = '%';
			out[o++] = HEX[(c >> 4) & 0xF];
			out[o++] = HEX[c & 0xF];
		}
	}
	out[o] = 0;
}

static void url_decode(const char *in, char *out, size_t cap)
{
	size_t o = 0;
	for (size_t i = 0; in[i] && o + 1 < cap; ) {
		if (in[i] == '+') {
			out[o++] = ' ';
			i++;
		} else if (in[i] == '%' && hex_val(in[i + 1]) >= 0 && hex_val(in[i + 2]) >= 0) {
			out[o++] = (char)((hex_val(in[i + 1]) << 4) | hex_val(in[i + 2]));
			i += 3;
		} else {
			out[o++] = in[i++];
		}
	}
	out[o] = 0;
}

static void decode_entities(const char *in, char *out, size_t cap)
{
	size_t o = 0;
	for (size_t i = 0; in[i] && o + 4 < cap; ) {
		if (in[i] == '&') {
			const char *semi = strchr(in + i, ';');
			if (semi && (size_t)(semi - (in + i)) <= 10) {
				size_t elen = (size_t)(semi - (in + i) - 1);
				const char *e = in + i + 1;
				if (elen == 3 && strncasecmp_local(e, "amp", 3) == 0) out[o++] = '&';
				else if (elen == 2 && strncasecmp_local(e, "lt", 2) == 0) out[o++] = '<';
				else if (elen == 2 && strncasecmp_local(e, "gt", 2) == 0) out[o++] = '>';
				else if (elen == 4 && strncasecmp_local(e, "quot", 4) == 0) out[o++] = '"';
				else if (elen == 4 && strncasecmp_local(e, "apos", 4) == 0) out[o++] = '\'';
				else if (elen == 4 && strncasecmp_local(e, "nbsp", 4) == 0) out[o++] = ' ';
				else if (elen == 4 && strncasecmp_local(e, "copy", 4) == 0) { out[o++] = '('; out[o++] = 'c'; out[o++] = ')'; }
				else if (elen == 3 && strncasecmp_local(e, "reg", 3) == 0) { out[o++] = '('; out[o++] = 'R'; out[o++] = ')'; }
				else if (elen == 5 && (strncasecmp_local(e, "mdash", 5) == 0 || strncasecmp_local(e, "ndash", 5) == 0)) out[o++] = '-';
				else if (elen == 4 && strncasecmp_local(e, "bull", 4) == 0) out[o++] = '*';
				else if (elen == 6 && strncasecmp_local(e, "middot", 6) == 0) out[o++] = '.';
				else if (elen == 6 && strncasecmp_local(e, "hellip", 6) == 0) { out[o++] = '.'; out[o++] = '.'; out[o++] = '.'; }
				else if (elen == 5 && strncasecmp_local(e, "laquo", 5) == 0) { out[o++] = '<'; out[o++] = '<'; }
				else if (elen == 5 && strncasecmp_local(e, "raquo", 5) == 0) { out[o++] = '>'; out[o++] = '>'; }
				else if (elen == 4 && strncasecmp_local(e, "rarr", 4) == 0) { out[o++] = '-'; out[o++] = '>'; }
				else if (elen >= 2 && e[0] == '#') {
					unsigned long cp = (e[1] == 'x' || e[1] == 'X')
						? strtoul(e + 2, NULL, 16) : strtoul(e + 1, NULL, 10);
					if (cp >= 32 && cp < 127) out[o++] = (char)cp;
					else if (cp == 160) out[o++] = ' ';
					else if (cp == 169) { out[o++] = '('; out[o++] = 'c'; out[o++] = ')'; }
					else if (cp == 260) out[o++] = 'A'; else if (cp == 261) out[o++] = 'a';
					else if (cp == 268) out[o++] = 'C'; else if (cp == 269) out[o++] = 'c';
					else if (cp == 278 || cp == 280) out[o++] = 'E';
					else if (cp == 279 || cp == 281) out[o++] = 'e';
					else if (cp == 302) out[o++] = 'I'; else if (cp == 303) out[o++] = 'i';
					else if (cp == 352) out[o++] = 'S'; else if (cp == 353) out[o++] = 's';
					else if (cp == 362 || cp == 370) out[o++] = 'U';
					else if (cp == 363 || cp == 371) out[o++] = 'u';
					else if (cp == 381) out[o++] = 'Z'; else if (cp == 382) out[o++] = 'z';
					else if (cp == 8220 || cp == 8221 || cp == 8222) out[o++] = '"';
					else if (cp == 8216 || cp == 8217) out[o++] = '\'';
					else if (cp == 8211 || cp == 8212) out[o++] = '-';
					else out[o++] = ' ';
				} else {
					out[o++] = ' ';
				}
				i = (size_t)(semi - in) + 1;
				continue;
			}
		}
		unsigned char b0 = (unsigned char)in[i];
		if (b0 >= 0xC0 && in[i + 1]) {
			unsigned char b1 = (unsigned char)in[i + 1];
			unsigned cp = 0;
			size_t adv = 2;
			if ((b0 & 0xE0) == 0xC0) cp = ((unsigned)(b0 & 0x1F) << 6) | (unsigned)(b1 & 0x3F);
			else if ((b0 & 0xF0) == 0xE0 && in[i + 2]) {
				unsigned char b2 = (unsigned char)in[i + 2];
				cp = ((unsigned)(b0 & 0x0F) << 12) | ((unsigned)(b1 & 0x3F) << 6) | (unsigned)(b2 & 0x3F);
				adv = 3;
			} else if ((b0 & 0xF8) == 0xF0 && in[i + 2] && in[i + 3]) adv = 4;
			if (cp == 0xA0) out[o++] = ' ';
			else if (cp == 0xA9) { out[o++] = '('; out[o++] = 'c'; out[o++] = ')'; }
			else if (cp == 260) out[o++] = 'A'; else if (cp == 261) out[o++] = 'a';
			else if (cp == 268) out[o++] = 'C'; else if (cp == 269) out[o++] = 'c';
			else if (cp == 278 || cp == 280) out[o++] = 'E';
			else if (cp == 279 || cp == 281) out[o++] = 'e';
			else if (cp == 302) out[o++] = 'I'; else if (cp == 303) out[o++] = 'i';
			else if (cp == 352) out[o++] = 'S'; else if (cp == 353) out[o++] = 's';
			else if (cp == 362 || cp == 370) out[o++] = 'U';
			else if (cp == 363 || cp == 371) out[o++] = 'u';
			else if (cp == 381) out[o++] = 'Z'; else if (cp == 382) out[o++] = 'z';
			else if (cp == 8220 || cp == 8221 || cp == 8222) out[o++] = '"';
			else if (cp == 8216 || cp == 8217) out[o++] = '\'';
			else if (cp == 8211 || cp == 8212) out[o++] = '-';
			i += adv;
			continue;
		}
		if (b0 == '\n') out[o++] = '\n';
		else out[o++] = (b0 >= 32 && b0 < 127) ? (char)b0 : ' ';
		i++;
	}
	out[o] = 0;
}

static bool extract_attr(const char *tag, const char *attr, char *out, size_t cap)
{
	size_t alen = strlen(attr);
	for (const char *p = tag; *p; p++) {
		if (strncasecmp_local(p, attr, alen) == 0 && p[alen] == '=' &&
		    (p == tag || p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\n')) {
			const char *v = p + alen + 1;
			char q = 0;
			if (*v == '"' || *v == '\'') q = *v++;
			size_t n = 0;
			while (v[n] && (q ? v[n] != q : (v[n] != ' ' && v[n] != '>' && v[n] != '\t')) && n + 1 < cap) {
				out[n] = v[n];
				n++;
			}
			out[n] = 0;
			return n > 0;
		}
	}
	return false;
}

static bool has_bool_attr(const char *tag, const char *attr)
{
	size_t alen = strlen(attr);
	for (const char *p = tag; *p; p++) {
		if (strncasecmp_local(p, attr, alen) == 0 &&
		    (p == tag || p[-1] == ' ' || p[-1] == '\t') &&
		    (p[alen] == 0 || p[alen] == ' ' || p[alen] == '/' || p[alen] == '='))
			return true;
	}
	return false;
}

/* --- Document Management --- */

static void tab_clear_doc(struct tab *t)
{
	if (t->nodes) {
		for (int i = 0; i < t->nnodes; i++) {
			free(t->nodes[i].text);
			if (t->nodes[i].cells) {
				for (int c = 0; c < t->nodes[i].ncols; c++)
					free(t->nodes[i].cells[c].text);
				free(t->nodes[i].cells);
			}
		}
		free(t->nodes);
		t->nodes = NULL;
	}
	t->nnodes = 0;
	free(t->boxes);
	t->boxes = NULL;
	t->nboxes = 0;
	free(t->js);
	t->js = NULL;
	free(t->js_src);
	t->js_src = NULL;
	t->js_len = 0;
	t->nscripts_ext = 0;
	t->dyn_seq = 0;
	free(t->raw_html);
	t->raw_html = NULL;
	t->raw_html_len = 0;
	t->nconsole = 0;
	t->yt_nvids = 0;
	memset(&t->yt_cur, 0, sizeof(t->yt_cur));
	t->yt_cur.img_idx = -1;
	t->yt_sb_base[0] = 0;
	t->yt_sb_rs[0] = 0;
	t->yt_sb_name[0] = 0;
	t->yt_sb_lvl = 0;
	t->yt_sb_fw = 0;
	t->yt_sb_fh = 0;
	t->yt_sb_cols = 0;
	t->yt_sb_rows = 0;
	t->yt_sb_cnt = 0;
	t->yt_sb_iv_ms = 2000;
	for (int i = 0; i < MAX_YT_SB_CACHE; i++) {
		if (t->yt_sb_cache[i].cv) {
			gfx_canvas_free(t->yt_sb_cache[i].cv);
			t->yt_sb_cache[i].cv = NULL;
		}
		t->yt_sb_cache[i].sheet = -1;
	}
	t->yt_sb_next_evict = 0;
	t->yt_sb_fail_sheet = -1;
	t->yt_dur_sec = 0;
	t->yt_cur_ms = 0;
	t->yt_speed = 1;
	t->yt_playing = false;
	for (int i = 0; i < t->nimgs; i++) {
		gfx_canvas_free(t->imgs[i]);
		t->imgs[i] = NULL;
	}
	t->nimgs = 0;
	free(t->links);
	t->links = NULL;
	t->nlinks = 0;
	free(t->css_rules);
	t->css_rules = NULL;
	t->ncss = 0;
	t->nstylesheets = 0;
	t->ncss_vars = 0;
	free(t->hits);
	t->hits = NULL;
	t->nforms = 0;
	t->ninputs = 0;
	t->active_input = -1;
	t->nhits = 0;
	t->scroll_y = 0;
	t->content_h = 0;
	t->babrai_ca = false;
	t->page_bg = GFX_RGB(255, 255, 255);
	t->page_fg = GFX_RGB(30, 41, 59);
}

static struct doc_node *tab_push_node(struct tab *t, enum node_kind kind)
{
	if (!t->nodes) {
		t->nodes = calloc(MAX_NODES, sizeof(struct doc_node));
		if (!t->nodes) return NULL;
	}
	if (t->nnodes >= MAX_NODES) return NULL;
	struct doc_node *nd = &t->nodes[t->nnodes++];
	memset(nd, 0, sizeof(*nd));
	nd->kind = kind;
	nd->link_idx = -1;
	nd->img_idx = -1;
	nd->input_idx = -1;
	nd->box_idx = -1;
	nd->scale = 1;
	return nd;
}

static void tab_add_break(struct tab *t, int extra)
{
	if (t->nnodes > 0 && t->nodes[t->nnodes - 1].kind == NODE_BREAK) {
		if (extra > t->nodes[t->nnodes - 1].extra)
			t->nodes[t->nnodes - 1].extra = extra;
		return;
	}
	struct doc_node *nd = tab_push_node(t, NODE_BREAK);
	if (nd) nd->extra = extra;
}

/* --- HTTP Download Sink --- */

struct dl_buf {
	uint8_t *data;
	size_t len;
	size_t cap;
};

static int dl_sink(void *ctx, const void *buf, size_t n)
{
	struct dl_buf *d = ctx;
	if (d->len >= d->cap) return 0;
	size_t avail = d->cap - d->len;
	if (n > avail) n = avail;
	memcpy(d->data + d->len, buf, n);
	d->len += n;
	return 0;
}


/* --- Photo access helpers: data: URIs, srcset candidates, direct images --- */

static int b64_val(char c)
{
	if (c >= 'A' && c <= 'Z') return c - 'A';
	if (c >= 'a' && c <= 'z') return c - 'a' + 26;
	if (c >= '0' && c <= '9') return c - '0' + 52;
	if (c == '+') return 62;
	if (c == '/') return 63;
	return -1;
}

/* Decode a data: URI ("data:[<mediatype>][;base64],<data>") into a fresh
 * IMG_CAP-bounded buffer. Handles base64 (with whitespace/newlines) and
 * percent-escaped plain data. Returns NULL on overflow/invalid input. */
static uint8_t *data_uri_decode(const char *uri, size_t *out_len)
{
	const char *comma = strchr(uri, ',');
	if (!comma) return NULL;
	int is_b64 = 0;
	for (const char *p = uri + 5; p < comma; p++) {
		if (p[0] == ';' && strncasecmp_local(p + 1, "base64", 6) == 0) is_b64 = 1;
	}
	const char *dat = comma + 1;
	size_t dlen = strlen(dat);
	uint8_t *buf = malloc(IMG_CAP);
	if (!buf) return NULL;
	size_t o = 0;
	if (is_b64) {
		int acc = 0, nbits = 0;
		for (size_t i = 0; i < dlen; i++) {
			char c = dat[i];
			if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
			if (c == '=') break;
			int v = b64_val(c);
			if (v < 0) { free(buf); return NULL; }
			acc = (acc << 6) | v;
			nbits += 6;
			if (nbits >= 8) {
				nbits -= 8;
				if (o >= IMG_CAP) { free(buf); return NULL; }
				buf[o++] = (uint8_t)((acc >> nbits) & 0xFF);
			}
		}
	} else {
		for (size_t i = 0; i < dlen; i++) {
			char c = dat[i];
			if (c == '%' && i + 2 < dlen &&
			    hex_val(dat[i + 1]) >= 0 && hex_val(dat[i + 2]) >= 0) {
				if (o >= IMG_CAP) { free(buf); return NULL; }
				buf[o++] = (uint8_t)((hex_val(dat[i + 1]) << 4) | hex_val(dat[i + 2]));
				i += 2;
			} else if (c == '+') {
				if (o >= IMG_CAP) { free(buf); return NULL; }
				buf[o++] = ' ';
			} else {
				if (o >= IMG_CAP) { free(buf); return NULL; }
				buf[o++] = (uint8_t)c;
			}
		}
	}
	*out_len = o;
	return buf;
}

/* True if the URL path (before ?#) ends with a known raster image suffix. */
static bool url_looks_like_image(const char *url)
{
	static const char *const SUF[] = {
		".jpg", ".jpeg", ".png", ".gif", ".bmp", ".webp", NULL
	};
	const char *end = url + strlen(url);
	while (end > url && (end[-1] == '?' || end[-1] == '#')) end--;
	const char *q = end;
	while (q > url && q[-1] != '?' && q[-1] != '#') q--;
	size_t plen = (size_t)(end - q);
	for (int i = 0; SUF[i]; i++) {
		size_t sl = strlen(SUF[i]);
		if (plen >= sl && strncasecmp_local(end - sl, SUF[i], sl) == 0)
			return true;
	}
	return false;
}

/* First candidate URL from a srcset value: entries are comma-separated
 * "url [descriptor]"; pick the first entry whose URL doesn't end in .svg. */
static bool srcset_first_url(const char *srcset, char *out, size_t cap)
{
	const char *p = srcset;
	while (*p) {
		while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == ',') p++;
		if (!*p) break;
		const char *s = p;
		while (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r' && *p != ',') p++;
		size_t n = (size_t)(p - s);
		if (n > 0 && n + 1 < cap) {
			memcpy(out, s, n);
			out[n] = 0;
			if (!strcasestr_local(out, ".svg")) return true;
		}
		while (*p && *p != ',') p++;
	}
	return false;
}

/* <picture> selection: prefer the first <source> with a usable type attr
 * (image/png, image/jpeg, image/gif, image/bmp or no type), then its
 * srcset/src; fall back to the <img> inside the picture. */
static bool picture_candidate(const char *html, size_t len, size_t pos,
                              char *out, size_t cap)
{
	(void)len;
	/* pos points just past "<picture"; scan the picture element. */
	for (const char *p = html + pos; *p && *p != '<'; p++) { /* not used */ }
	const char *p = html + pos;
	int depth = 1;
	char cand_srcset[URL_MAX];
	cand_srcset[0] = 0;
	const char *img_tag = NULL;
	size_t img_tag_len = 0;
	while (*p) {
		if (*p != '<') { p++; continue; }
		const char *gt = strchr(p, '>');
		if (!gt) break;
		size_t tl = (size_t)(gt - p) + 1;
		const char *tp = p + 1;
		bool closing = (*tp == '/');
		if (closing) tp++;
		char tn[24];
		size_t tn_n = 0;
		while (tp[tn_n] && tp[tn_n] != ' ' && tp[tn_n] != '>' && tp[tn_n] != '/' &&
		       tn_n + 1 < sizeof(tn)) {
			tn[tn_n] = (char)tolower((unsigned char)tp[tn_n]);
			tn_n++;
		}
		tn[tn_n] = 0;
		if (strcmp(tn, "picture") == 0) {
			if (closing && --depth == 0) break;
			if (!closing) depth++;
		} else if (!closing && strcmp(tn, "source") == 0 && !cand_srcset[0]) {
			char typ[48], ss[URL_MAX];
			typ[0] = 0; ss[0] = 0;
			char tagbuf[640];
			size_t cplen = tl < sizeof(tagbuf) - 1 ? tl : sizeof(tagbuf) - 1;
			memcpy(tagbuf, p, cplen);
			tagbuf[cplen] = 0;
			extract_attr(tagbuf, "type", typ, sizeof(typ));
			bool type_ok = !typ[0] ||
			    strcasestr_local(typ, "image/webp") ||
			    strcasestr_local(typ, "image/png") ||
			    strcasestr_local(typ, "image/jpeg") ||
			    strcasestr_local(typ, "image/gif") ||
			    strcasestr_local(typ, "image/bmp");
			if (type_ok && extract_attr(tagbuf, "srcset", ss, sizeof(ss)))
				snprintf(cand_srcset, sizeof(cand_srcset), "%s", ss);
			else if (type_ok && extract_attr(tagbuf, "src", ss, sizeof(ss)))
				snprintf(cand_srcset, sizeof(cand_srcset), "%s", ss);
		} else if (!closing && strcmp(tn, "img") == 0 && !img_tag) {
			img_tag = p;
			img_tag_len = tl;
		}
		p = gt + 1;
	}
	if (cand_srcset[0]) {
		char first[URL_MAX];
		if (srcset_first_url(cand_srcset, first, sizeof(first)))
			snprintf(out, cap, "%s", first);
		else
			snprintf(out, cap, "%s", cand_srcset);
		return out[0] != 0;
	}
	if (img_tag) {
		char tagbuf[640];
		size_t cplen = img_tag_len < sizeof(tagbuf) - 1 ? img_tag_len : sizeof(tagbuf) - 1;
		memcpy(tagbuf, img_tag, cplen);
		tagbuf[cplen] = 0;
		char ss[URL_MAX];
		if (extract_attr(tagbuf, "srcset", ss, sizeof(ss)) &&
		    srcset_first_url(ss, out, cap))
			return true;
		return extract_attr(tagbuf, "src", out, cap);
	}
	return false;
}

static struct gfx_canvas *fetch_image(struct app *a, const char *url)
{
	if (!url || !url[0]) return NULL;
	if (strncasecmp_local(url, "data:", 5) == 0) {
		size_t dlen = 0;
		uint8_t *dbuf = data_uri_decode(url, &dlen);
		if (!dbuf) return NULL;
		struct gfx_canvas *cv = dlen >= 16 ? img_decode(dbuf, dlen) : NULL;
		free(dbuf);
		return cv;
	}
	if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) return NULL;
	if (a->shield_on && is_tracker_url(url)) {
		a->blocked_count++;
		return NULL;
	}
	uint8_t *buf = malloc(IMG_CAP);
	if (!buf) return NULL;
	struct dl_buf d = { buf, 0, IMG_CAP };
	struct http_result res;
	memset(&res, 0, sizeof(res));
	int rc = http_get(url, dl_sink, &d, &res);
	struct gfx_canvas *cv = NULL;
	if (rc == 0 && res.status == 200 && d.len >= 16) {
		cv = img_decode(d.data, d.len);
	}
	free(buf);
	return cv;
}

/* --- Full HTML5 + CSS + Tables + Forms Parser --- */

struct parse_state {
	uint32_t style;
	gfx_color fg, bg, border_col;
	uint8_t scale;
	uint8_t font_tier;
	uint8_t align;
	uint8_t indent;
	uint8_t pad_x, pad_y, radius_px;
	int cur_link;
	int cur_form;
	int hide_depth;
	bool in_script, in_style, in_title, in_pre, in_quote, in_picture;
	bool in_table, in_cell, cell_header;
	int list_depth;
	int list_ol[8]; /* 0 = ul, >=1 = ol counter */
	struct doc_node *cur_row;
	char cur_id[32];
	bool capture_js;
	bool pending_sp;
	bool table_float_right;
};

static void flush_text_run(struct tab *t, struct parse_state *ps, char *acc, size_t *alen, bool *last_sp)
{
	static char clean[4096];
	if (*alen == 0) return;
	acc[*alen] = 0;
	bool ended_sp = (*alen > 0 && acc[*alen - 1] == ' ');
	decode_entities(acc, clean, sizeof(clean));
	*alen = 0;
	*last_sp = ended_sp;

	if (ps->in_cell && ps->cur_row) {
		const char *s = clean;
		while (*s == ' ') s++;
		size_t sl = strlen(s);
		while (sl > 0 && s[sl - 1] == ' ') sl--;
		if (sl > 0 && ps->cur_row->ncols > 0) {
			struct table_cell *cell = &ps->cur_row->cells[ps->cur_row->ncols - 1];
			size_t old = cell->text ? strlen(cell->text) : 0;
			char *nb = realloc(cell->text, old + sl + 2);
			if (nb) {
				if (old > 0) { nb[old] = ' '; old++; }
				memcpy(nb + old, s, sl);
				nb[old + sl] = 0;
				cell->text = nb;
			}
			if (ps->cur_link >= 0 && cell->link_idx < 0) cell->link_idx = ps->cur_link;
		}
		return;
	}

	if (ps->in_pre) {
		struct doc_node *nd = tab_push_node(t, NODE_PRE);
		if (nd) {
			nd->text = strdup(clean);
			nd->indent = ps->indent;
		}
		ps->pending_sp = false;
		return;
	}

	const char *s = clean;
	size_t sl = strlen(s);
	/* Pure whitespace run between inline elements: record a single pending space */
	bool only_sp = true;
	for (size_t i = 0; i < sl; i++) if (s[i] != ' ') { only_sp = false; break; }
	if (only_sp) {
		if (sl > 0) ps->pending_sp = true;
		return;
	}

	if (ps->in_quote) {
		while (*s == ' ') { s++; sl--; }
		while (sl > 0 && s[sl - 1] == ' ') sl--;
		struct doc_node *nd = tab_push_node(t, NODE_QUOTE);
		if (nd) {
			nd->text = malloc(sl + 1);
			if (nd->text) { memcpy(nd->text, s, sl); nd->text[sl] = 0; }
			nd->indent = ps->indent;
		}
		ps->pending_sp = false;
		return;
	}

	bool lead_sp = ps->pending_sp || (sl > 0 && s[0] == ' ');
	bool trail_sp = (sl > 0 && s[sl - 1] == ' ');
	while (sl > 0 && *s == ' ') { s++; sl--; }
	while (sl > 0 && s[sl - 1] == ' ') sl--;
	ps->pending_sp = false;
	if (sl == 0) {
		if (lead_sp || trail_sp) ps->pending_sp = true;
		return;
	}

	struct doc_node *nd = tab_push_node(t, NODE_RUN);
	if (!nd) return;
	nd->text = malloc(sl + 1);
	if (nd->text) { memcpy(nd->text, s, sl); nd->text[sl] = 0; }
	nd->space_before = lead_sp;
	nd->space_after = trail_sp;
	nd->style = ps->style;
	nd->fg = ps->fg;
	nd->bg = ps->bg;
	nd->border_col = ps->border_col;
	nd->scale = ps->scale;
	nd->font_tier = ps->font_tier;
	nd->align = ps->align;
	nd->indent = ps->indent;
	nd->pad_x = ps->pad_x;
	nd->pad_y = ps->pad_y;
	nd->radius_px = ps->radius_px;
	nd->link_idx = ps->cur_link;
	if (ps->cur_id[0]) snprintf(nd->id, sizeof(nd->id), "%s", ps->cur_id);
	if (ps->cur_link >= 0 && !(nd->style & (ST_NO_UNDERLINE | ST_PILL | ST_HAS_BG)))
		nd->style |= ST_UNDERLINE;
}

static bool media_query_matches(const char *hdr)
{
	if (strcasestr_local(hdr, "prefers-color-scheme: dark") ||
	    strcasestr_local(hdr, "prefers-color-scheme:dark"))
		return false;
	if (strcasestr_local(hdr, "print") && !strcasestr_local(hdr, "screen"))
		return false;
	const int vw = 780;
	const char *p = hdr;
	while ((p = strstr(p, "width")) != NULL) {
		bool is_min = (p >= hdr + 4 && strncasecmp_local(p - 4, "min-", 4) == 0);
		bool is_max = (p >= hdr + 4 && strncasecmp_local(p - 4, "max-", 4) == 0);
		p += 5;
		if (!is_min && !is_max) continue;
		const char *c = p;
		while (*c == ' ' || *c == ':') c++;
		if (strncasecmp_local(c, "calc(", 5) == 0) {
			c += 5;
			while (*c == ' ') c++;
		}
		int v = 0; uint8_t u = 0;
		if (parse_css_len(c, &v, &u) && u == 0) {
			if (is_min && vw < v) return false;
			if (is_max && vw > v) return false;
		}
	}
	return true;
}

static size_t css_copy_ident(const char *src, size_t max_in, char *dst, size_t dst_cap, bool lower)
{
	size_t i = 0, o = 0;
	while (i < max_in && src[i]) {
		char ch = src[i];
		if (ch == '\\' && i + 1 < max_in && src[i + 1]) {
			i++;
			ch = src[i++];
		} else if (ch == '.' || ch == '#' || ch == ' ' || ch == '\t' || ch == '>' ||
		           ch == '+' || ch == '~' || ch == ':') {
			break;
		} else {
			i++;
		}
		if (o + 1 < dst_cap) dst[o++] = lower ? (char)tolower((unsigned char)ch) : ch;
	}
	dst[o] = 0;
	return i;
}

static void parse_stylesheet(struct tab *t, const char *css, size_t len)
{
	if (!css || !len) return;
	if (!t->css_rules) {
		t->css_rules = calloc(MAX_CSS_RULES, sizeof(struct css_rule));
		if (!t->css_rules) return;
	}
	/* Strip comments into a clean buffer */
	char *buf = malloc(len + 1);
	if (!buf) return;
	size_t bl = 0;
	for (size_t i = 0; i < len; ) {
		if (i + 1 < len && css[i] == '/' && css[i + 1] == '*') {
			i += 2;
			while (i + 1 < len && !(css[i] == '*' && css[i + 1] == '/')) i++;
			i += 2;
			buf[bl++] = ' ';
		} else {
			buf[bl++] = css[i++];
		}
	}
	buf[bl] = 0;

	size_t p = 0;
	while (p < bl && t->ncss < MAX_CSS_RULES) {
		while (p < bl && (buf[p] == ' ' || buf[p] == '\t' || buf[p] == '\r' ||
		                  buf[p] == '\n' || buf[p] == '}')) p++;
		if (p >= bl) break;

		/* Handle @-rules */
		if (buf[p] == '@') {
			size_t h_end = p;
			while (h_end < bl && buf[h_end] != '{' && buf[h_end] != ';') h_end++;
			char at_hdr[160];
			size_t hl = (h_end - p < sizeof(at_hdr) - 1) ? (h_end - p) : (sizeof(at_hdr) - 1);
			memcpy(at_hdr, buf + p, hl);
			at_hdr[hl] = 0;
			bool skip_block = (strncasecmp_local(at_hdr, "@keyframes", 10) == 0 ||
			                   strncasecmp_local(at_hdr, "@-webkit-keyframes", 18) == 0 ||
			                   strncasecmp_local(at_hdr, "@font-face", 10) == 0 ||
			                   (strncasecmp_local(at_hdr, "@media", 6) == 0 && !media_query_matches(at_hdr)));
			p = h_end;
			if (p < bl && buf[p] == ';') { p++; continue; }
			if (p < bl && buf[p] == '{') {
				p++;
				if (skip_block) {
					int depth = 1;
					while (p < bl && depth > 0) {
						if (buf[p] == '{') depth++;
						else if (buf[p] == '}') depth--;
						p++;
					}
				}
				continue;
			}
		}

		size_t sel_start = p;
		while (p < bl && buf[p] != '{' && buf[p] != '}') p++;
		if (p >= bl || buf[p] != '{') { p++; continue; }
		size_t sel_end = p;
		p++; /* skip '{' */
		size_t decl_start = p;
		int depth = 1;
		while (p < bl && depth > 0) {
			if (buf[p] == '{') depth++;
			else if (buf[p] == '}') depth--;
			if (depth > 0) p++;
		}
		size_t decl_end = p;
		if (p < bl) p++; /* skip '}' */

		if (decl_end <= decl_start || sel_end <= sel_start) continue;
		char decl[1024];
		size_t dl = decl_end - decl_start;
		if (dl >= sizeof(decl)) dl = sizeof(decl) - 1;
		memcpy(decl, buf + decl_start, dl);
		decl[dl] = 0;

		struct css_props cp;
		memset(&cp, 0, sizeof(cp));
		parse_inline_css_ctx(t, decl, &cp);
		if (!cp.has_fg && !cp.has_bg && !cp.no_bg && !cp.has_align && !cp.bold && !cp.italic &&
		    !cp.underline && !cp.no_underline && !cp.strike && !cp.has_display && !cp.hidden &&
		    !cp.has_vis && !cp.pos_abs && !cp.no_pointer && !cp.z_index &&
		    !cp.scale2 && !cp.font_tier && !cp.bg_clip_text &&
		    !cp.has_width && !cp.has_max_w && !cp.has_height && !cp.has_max_h &&
		    !cp.has_pad && !cp.has_margin_auto && !cp.margin_top && !cp.margin_bot &&
		    !cp.has_border && !cp.no_border && !cp.has_border_bot && !cp.has_radius &&
		    !cp.has_shadow && !cp.float_right && !cp.is_flex && !cp.is_grid &&
		    !cp.is_inline_box && !cp.gap_px)
			continue;

		/* Split comma-separated selectors */
		size_t cs = sel_start;
		while (cs < sel_end && t->ncss < MAX_CSS_RULES) {
			size_t ce = cs;
			while (ce < sel_end && buf[ce] != ',') ce++;
			/* Trim whitespace */
			size_t a0 = cs, a1 = ce;
			while (a0 < a1 && (buf[a0] == ' ' || buf[a0] == '\t' || buf[a0] == '\r' || buf[a0] == '\n')) a0++;
			while (a1 > a0 && (buf[a1 - 1] == ' ' || buf[a1 - 1] == '\t' || buf[a1 - 1] == '\r' || buf[a1 - 1] == '\n')) a1--;
			cs = ce + 1;
			if (a1 <= a0 || a1 - a0 > 120) continue;

			char sel[128];
			memcpy(sel, buf + a0, a1 - a0);
			sel[a1 - a0] = 0;
			/* Skip unescaped attribute selectors [attr=...], sibling combinators (+ / ~),
			 * and pseudo-classes/elements other than :link */
			bool bad_sel = false;
			char *col = NULL;
			for (size_t k = 0; sel[k]; k++) {
				if (sel[k] == '\\' && sel[k + 1]) { k++; continue; }
				if (sel[k] == '[' || sel[k] == '+' || sel[k] == '~') { bad_sel = true; break; }
				if (sel[k] == ':' && !col) col = sel + k;
			}
			if (bad_sel) continue;

			/* Allow :link pseudo-class by stripping it; skip :visited / :hover / pseudo-elements */
			if (col) {
				if (strncasecmp_local(col, ":link", 5) == 0 && col[5] == 0) *col = 0;
				else continue;
			}
			if (!sel[0]) continue;

			/* Split into optional root class + immediate ancestor + subject simple selector */
			const char *tok = sel;
			const char *comb = NULL;
			for (const char *q = sel; *q; q++) {
				if (*q == '\\' && q[1]) { q++; continue; }
				if (*q == ' ' || *q == '\t' || *q == '>') {
					comb = q;
					tok = q + 1;
				}
			}
			while (*tok == ' ' || *tok == '\t') tok++;
			if (!*tok || *tok == '*') continue;

			struct css_rule r;
			memset(&r, 0, sizeof(r));
			r.props = cp;
			/* Parse subject with up to 2 compound classes (e.g. .cdx-button.cdx-button--icon-only) */
			size_t tlen_s = strlen(tok);
			size_t ti = css_copy_ident(tok, tlen_s, r.tag, sizeof(r.tag), true);
			while (ti < tlen_s && (tok[ti] == '.' || tok[ti] == '#')) {
				char kind = tok[ti++];
				if (kind == '.') {
					if (!r.cls[0]) ti += css_copy_ident(tok + ti, tlen_s - ti, r.cls, sizeof(r.cls), false);
					else ti += css_copy_ident(tok + ti, tlen_s - ti, r.cls2, sizeof(r.cls2), false);
				} else {
					ti += css_copy_ident(tok + ti, tlen_s - ti, r.id, sizeof(r.id), false);
				}
			}

			/* Parse immediate ancestor token AND outermost root class if 3+ tokens */
			if (comb) {
				const char *ae = comb;
				while (ae > sel && (ae[-1] == ' ' || ae[-1] == '\t' || ae[-1] == '>'))
					ae--;
				const char *as = ae;
				while (as > sel && as[-1] != ' ' && as[-1] != '\t' && as[-1] != '>')
					as--;
				if (ae > as) {
					r.has_anc = true;
					size_t alen_s = (size_t)(ae - as);
					size_t ai = css_copy_ident(as, alen_s, r.anc_tag, sizeof(r.anc_tag), true);
					while (ai < alen_s && (as[ai] == '.' || as[ai] == '#')) {
						char kind = as[ai++];
						if (kind == '.') {
							if (!r.anc_cls[0]) ai += css_copy_ident(as + ai, alen_s - ai, r.anc_cls, sizeof(r.anc_cls), false);
							else ai += css_copy_ident(as + ai, alen_s - ai, r.anc_cls2, sizeof(r.anc_cls2), false);
						} else {
							ai += css_copy_ident(as + ai, alen_s - ai, r.anc_id, sizeof(r.anc_id), false);
						}
					}
					/* If there are earlier ancestor tokens before `as`, capture outermost class
					 * (e.g. .client-js / body.skin-minerva) so mode-gated rules never leak! */
					const char *re = as;
					while (re > sel && (re[-1] == ' ' || re[-1] == '\t' || re[-1] == '>')) re--;
					if (re > sel) {
						const char *rp = sel;
						while (rp < re && *rp != '.') rp++;
						if (rp < re && *rp == '.') {
							rp++;
							css_copy_ident(rp, (size_t)(re - rp), r.root_cls, sizeof(r.root_cls), false);
							if (r.root_cls[0]) r.has_root = true;
						}
					}
				}
			}

			/* Compute CSS specificity: id*100 + class*10 + tag */
			uint16_t sp = 0;
			if (r.id[0]) sp += 100;
			if (r.cls[0]) sp += 10;
			if (r.cls2[0]) sp += 10;
			if (r.tag[0]) sp += 1;
			if (r.has_anc) {
				if (r.anc_id[0]) sp += 100;
				if (r.anc_cls[0]) sp += 10;
				if (r.anc_cls2[0]) sp += 10;
				if (r.anc_tag[0]) sp += 1;
			}
			if (r.has_root) sp += 10;
			r.spec = sp;

			if (!r.has_anc && (strcmp(r.tag, "body") == 0 || strcmp(r.tag, "html") == 0) && !r.cls[0] && !r.id[0]) {
				if (cp.has_bg) t->page_bg = cp.bg;
				if (cp.has_fg) t->page_fg = cp.fg;
			}
			t->css_rules[t->ncss++] = r;
		}
	}
	free(buf);
}

static bool class_list_has(const char *list, const char *want)
{
	if (!list || !list[0] || !want || !want[0]) return false;
	size_t wl = strlen(want);
	const char *p = list;
	while (*p) {
		while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
		if (!*p) break;
		const char *e = p;
		while (*e && *e != ' ' && *e != '\t' && *e != '\r' && *e != '\n') e++;
		if ((size_t)(e - p) == wl && strncmp(p, want, wl) == 0) return true;
		p = e;
	}
	return false;
}

static bool is_a11y_hidden_class(const char *cls_attr, const char *id_attr)
{
	static const char *const HIDDEN_CLS[] = {
		"sr-only", "visually-hidden", "screen-reader-text", "mw-jump-link",
		"mw-editsection", "noprint", "printfooter", "catlinks",
		"mw-indicators", "vector-menu-content", "navbox",
		"vector-pinnable-header", "vector-toc-toggle", "vector-dropdown",
		"vector-toc-landmark", "vector-page-toolbar", "mw-AuthorityControl",
		/* Primer / GitHub / Tailwind / Bootstrap / Alpine hidden helpers & closed dropdowns */
		"show-on-focus", "js-skip-to-content", "d-none",
		"HeaderMenu-dropdown", "js-header-menu-dropdown",
		"opacity-0", "invisible", "dropdown-menu", "dropdown-content",
		"submenu", "sub-menu", "popover", "tooltip", "modal", "mobile-menu",
		"lang-dropdown", "language-dropdown", "currency-dropdown", NULL
	};
	for (int i = 0; HIDDEN_CLS[i]; i++) {
		if (class_list_has(cls_attr, HIDDEN_CLS[i])) return true;
	}
	/* CSS Modules hashed accessibility/dropdown/backdrop class prefixes (e.g. GitHub/Next.js) */
	if (cls_attr && cls_attr[0]) {
		static const char *const SUB_HIDDEN[] = {
			"visuallyhidden", "visually-hidden", "skip-to-content",
			"backdrop__", "dropdown__", NULL
		};
		for (int i = 0; SUB_HIDDEN[i]; i++) {
			if (strcasestr_local(cls_attr, SUB_HIDDEN[i])) return true;
		}
	}
	if (id_attr && (strcmp(id_attr, "mw-navigation") == 0 || strcmp(id_attr, "siteNotice") == 0))
		return true;
	return false;
}

struct style_frame {
	char tag[20];
	char cls[256];
	char id[36];
	uint32_t style;
	gfx_color fg, bg, border_col;
	uint8_t scale, font_tier, align;
	uint8_t pad_x, pad_y, radius_px;
	bool hidden;
	bool pushed_box;
	bool has_border_bot;
	int box_idx;
};

static void merge_css_props(struct css_props *dst, const struct css_props *src)
{
	if (src->has_fg) { dst->fg = src->fg; dst->has_fg = true; }
	if (src->no_bg) { dst->has_bg = false; dst->has_grad = false; dst->no_bg = true; }
	if (src->has_bg) { dst->bg = src->bg; dst->has_bg = true; dst->no_bg = false; }
	if (src->has_grad) { dst->bg2 = src->bg2; dst->has_grad = true; }
	if (src->bg_clip_text) dst->bg_clip_text = true;
	if (src->has_align) { dst->align = src->align; dst->has_align = true; }
	if (src->bold) dst->bold = true;
	if (src->italic) dst->italic = true;
	if (src->underline) { dst->underline = true; dst->no_underline = false; }
	if (src->no_underline) { dst->no_underline = true; dst->underline = false; }
	if (src->strike) dst->strike = true;
	if (src->has_display) {
		dst->has_display = true;
		dst->hidden = src->hidden;
		if (!src->hidden) {
			if (src->is_flex) dst->is_flex = true;
			if (src->is_grid) dst->is_grid = true;
			if (src->is_inline_box) dst->is_inline_box = true;
		}
	} else if (src->hidden) {
		dst->hidden = true;
	}
	if (src->has_vis) {
		dst->has_vis = true;
		dst->vis_hidden = src->vis_hidden;
	}
	if (src->pos_abs) dst->pos_abs = true;
	if (src->no_pointer) dst->no_pointer = true;
	if (src->z_index) dst->z_index = src->z_index;
	if (src->scale2) dst->scale2 = true;
	if (src->font_tier) dst->font_tier = src->font_tier;
	if (src->has_width) { dst->has_width = true; dst->width_val = src->width_val; dst->width_unit = src->width_unit; }
	if (src->has_max_w) { dst->has_max_w = true; dst->max_w_val = src->max_w_val; dst->max_w_unit = src->max_w_unit; }
	if (src->has_height) { dst->has_height = true; dst->height_val = src->height_val; dst->height_unit = src->height_unit; }
	if (src->has_max_h) { dst->has_max_h = true; dst->max_h_val = src->max_h_val; dst->max_h_unit = src->max_h_unit; }
	if (src->has_pad) {
		dst->has_pad = true;
		if (src->pad_px) dst->pad_px = src->pad_px;
		if (src->pad_x) dst->pad_x = src->pad_x;
		if (src->pad_y) dst->pad_y = src->pad_y;
	}
	if (src->has_margin_auto) dst->has_margin_auto = true;
	if (src->margin_top) dst->margin_top = src->margin_top;
	if (src->margin_bot) dst->margin_bot = src->margin_bot;
	if (src->no_border) { dst->has_border = false; dst->no_border = true; }
	if (src->has_border) { dst->has_border = true; dst->no_border = false; dst->border_col = src->border_col; }
	if (src->has_border_bot) { dst->has_border_bot = true; dst->border_col = src->border_col; }
	if (src->has_radius) { dst->has_radius = true; dst->radius_px = src->radius_px; }
	if (src->has_shadow) dst->has_shadow = true;
	if (src->float_right) dst->float_right = true;
	if (src->is_flex) dst->is_flex = true;
	if (src->is_grid) dst->is_grid = true;
	if (src->grid_cols) dst->grid_cols = src->grid_cols;
	if (src->is_inline_box) dst->is_inline_box = true;
	if (src->flex_dir) dst->flex_dir = src->flex_dir;
	if (src->justify) dst->justify = src->justify;
	if (src->gap_px) dst->gap_px = src->gap_px;
}

static bool rule_matches_ancestor(const struct css_rule *r, const struct style_frame *sstack, int sdepth)
{
	if (!r->has_anc) return true;
	int anc_k = -1;
	for (int k = sdepth - 1; k >= 0; k--) {
		if (r->anc_tag[0] && strcmp(r->anc_tag, sstack[k].tag) != 0) continue;
		if (r->anc_id[0] && (!sstack[k].id[0] || strcmp(r->anc_id, sstack[k].id) != 0)) continue;
		if (r->anc_cls[0] && !class_list_has(sstack[k].cls, r->anc_cls)) continue;
		if (r->anc_cls2[0] && !class_list_has(sstack[k].cls, r->anc_cls2)) continue;
		anc_k = k;
		break;
	}
	if (anc_k < 0) return false;
	if (r->has_root && r->root_cls[0]) {
		for (int k = anc_k - 1; k >= 0; k--) {
			if (class_list_has(sstack[k].cls, r->root_cls)) return true;
		}
		return false;
	}
	return true;
}

static void match_css_rules(const struct tab *t, const char *tname, const char *cls_attr,
                            const char *id_attr, const struct style_frame *sstack, int sdepth,
                            struct css_props *out)
{
	if (!t->css_rules) return;
	int matches[64];
	int nm = 0;
	for (int i = 0; i < t->ncss && nm < 64; i++) {
		const struct css_rule *r = &t->css_rules[i];
		if (r->tag[0] && strcmp(r->tag, tname) != 0) continue;
		if (r->id[0] && (!id_attr[0] || strcmp(r->id, id_attr) != 0)) continue;
		if (r->cls[0] && !class_list_has(cls_attr, r->cls)) continue;
		if (r->cls2[0] && !class_list_has(cls_attr, r->cls2)) continue;
		if (!rule_matches_ancestor(r, sstack, sdepth)) continue;
		matches[nm++] = i;
	}
	/* Stable insertion sort by specificity ascending (later declaration wins ties) */
	for (int i = 1; i < nm; i++) {
		int idx = matches[i];
		uint16_t sp = t->css_rules[idx].spec;
		int j = i - 1;
		while (j >= 0 && t->css_rules[matches[j]].spec > sp) {
			matches[j + 1] = matches[j];
			j--;
		}
		matches[j + 1] = idx;
	}
	for (int i = 0; i < nm; i++) {
		merge_css_props(out, &t->css_rules[matches[i]].props);
	}
}

static void fetch_and_parse_stylesheet(struct app *a, struct tab *t, const char *href)
{
	if (!href || !href[0] || t->nstylesheets >= MAX_STYLESHEETS) return;
	char resolved[URL_MAX];
	resolve_url(t->base_url, href, resolved, sizeof(resolved));
	if (strncmp(resolved, "http://", 7) != 0 && strncmp(resolved, "https://", 8) != 0) return;
	if (a->shield_on && is_tracker_url(resolved)) { a->blocked_count++; return; }

	t->nstylesheets++;
	uint8_t *cbuf = malloc(CSS_CAP + 1);
	if (!cbuf) return;
	struct dl_buf d = { cbuf, 0, CSS_CAP };
	struct http_result res;
	memset(&res, 0, sizeof(res));
	if (http_get(resolved, dl_sink, &d, &res) == 0 && res.status >= 200 && res.status < 300 && d.len > 0) {
		cbuf[d.len] = 0;
		parse_stylesheet(t, (const char *)cbuf, d.len);
	}
	free(cbuf);
}

static bool is_void_tag(const char *t)
{
	return strcmp(t, "br") == 0 || strcmp(t, "hr") == 0 || strcmp(t, "img") == 0 ||
	       strcmp(t, "input") == 0 || strcmp(t, "meta") == 0 || strcmp(t, "link") == 0 ||
	       strcmp(t, "base") == 0 || strcmp(t, "area") == 0 || strcmp(t, "col") == 0 ||
	       strcmp(t, "embed") == 0 || strcmp(t, "param") == 0 || strcmp(t, "source") == 0 ||
	       strcmp(t, "track") == 0 || strcmp(t, "wbr") == 0 || t[0] == '!';
}

static bool is_box_tag(const char *t)
{
	return strcmp(t, "div") == 0 || strcmp(t, "section") == 0 ||
	       strcmp(t, "article") == 0 || strcmp(t, "main") == 0 ||
	       strcmp(t, "header") == 0 || strcmp(t, "footer") == 0 ||
	       strcmp(t, "nav") == 0 || strcmp(t, "aside") == 0 ||
	       strcmp(t, "form") == 0 || strcmp(t, "details") == 0;
}

static bool js_host_get_text(void *ctx, const char *id, char *out, size_t cap)
{
	struct tab *t = ctx;
	if (!t || !id || !id[0]) return false;
	for (int i = 0; i < t->nnodes; i++) {
		if (t->nodes[i].id[0] && strcmp(t->nodes[i].id, id) == 0 && t->nodes[i].text) {
			snprintf(out, cap, "%s", t->nodes[i].text);
			return true;
		}
	}
	for (int i = 0; i < t->ninputs; i++) {
		if (t->inputs[i].id[0] && strcmp(t->inputs[i].id, id) == 0) {
			snprintf(out, cap, "%s", t->inputs[i].value);
			return true;
		}
	}
	return false;
}

static void sanitize_utf8_text(const char *in, char *out, size_t cap)
{
	if (!in || !out || cap == 0) return;
	size_t o = 0;
	const char *p = in;
	while (*p && o + 1 < cap) {
		unsigned char ch = bf_next_ascii(&p, NULL);
		if (ch >= 32 && ch <= 126) out[o++] = (char)ch;
	}
	while (o > 0 && out[o - 1] == ' ') o--;
	out[o] = 0;
}

static void js_host_set_text(void *ctx, const char *id, const char *text)
{
	struct tab *t = ctx;
	if (!t || !id || !id[0] || !text) return;
	char clean[192];
	sanitize_utf8_text(text, clean, sizeof(clean));
	for (int i = 0; i < t->nnodes; i++) {
		if (t->nodes[i].id[0] && strcmp(t->nodes[i].id, id) == 0 && t->nodes[i].kind == NODE_RUN) {
			free(t->nodes[i].text);
			t->nodes[i].text = strdup(clean);
			return;
		}
	}
	for (int i = 0; i < t->ninputs; i++) {
		if (t->inputs[i].id[0] && strcmp(t->inputs[i].id, id) == 0) {
			snprintf(t->inputs[i].value, sizeof(t->inputs[i].value), "%s", clean);
			return;
		}
	}
}

static bool js_host_get_value(void *ctx, const char *id, char *out, size_t cap)
{
	struct tab *t = ctx;
	if (!t || !id || !id[0]) return false;
	for (int i = 0; i < t->ninputs; i++) {
		if (t->inputs[i].id[0] && strcmp(t->inputs[i].id, id) == 0) {
			snprintf(out, cap, "%s", t->inputs[i].value);
			return true;
		}
	}
	return false;
}

static void js_host_set_value(void *ctx, const char *id, const char *val)
{
	struct tab *t = ctx;
	if (!t || !id || !id[0] || !val) return;
	char clean[192];
	sanitize_utf8_text(val, clean, sizeof(clean));
	for (int i = 0; i < t->ninputs; i++) {
		if (t->inputs[i].id[0] && strcmp(t->inputs[i].id, id) == 0) {
			snprintf(t->inputs[i].value, sizeof(t->inputs[i].value), "%s", clean);
			return;
		}
	}
}

static void js_host_set_style(void *ctx, const char *id, const char *prop, const char *val)
{
	struct tab *t = ctx;
	if (!t || !id || !id[0] || !prop || !val) return;
	gfx_color col = 0;
	bool is_col = parse_css_color(val, &col);
	for (int i = 0; i < t->nboxes && t->boxes; i++) {
		if (t->boxes[i].id[0] && strcmp(t->boxes[i].id, id) == 0) {
			if (strcmp(prop, "backgroundColor") == 0 && is_col) {
				t->boxes[i].has_bg = true;
				t->boxes[i].bg = col;
			} else if (strcmp(prop, "borderColor") == 0 && is_col) {
				t->boxes[i].has_border = true;
				t->boxes[i].border_col = col;
			} else if (strcmp(prop, "display") == 0) {
				t->boxes[i].hidden = (strncasecmp_local(val, "none", 4) == 0);
			}
		}
	}
	for (int i = 0; i < t->nnodes; i++) {
		if (t->nodes[i].id[0] && strcmp(t->nodes[i].id, id) == 0) {
			if (strcmp(prop, "color") == 0 && is_col) {
				t->nodes[i].fg = col;
				t->nodes[i].style |= ST_HAS_FG;
			} else if (strcmp(prop, "backgroundColor") == 0 && is_col) {
				t->nodes[i].bg = col;
				t->nodes[i].style |= ST_HAS_BG;
			} else if (strcmp(prop, "display") == 0) {
				t->nodes[i].hidden = (strncasecmp_local(val, "none", 4) == 0);
			}
		}
	}
}

static void js_host_add_click(void *ctx, const char *id, const char *fn_name)
{
	struct tab *t = ctx;
	if (!t || !id || !id[0] || !fn_name || !fn_name[0]) return;
	for (int i = 0; i < t->ninputs; i++) {
		if (t->inputs[i].id[0] && strcmp(t->inputs[i].id, id) == 0) {
			snprintf(t->inputs[i].onclick, sizeof(t->inputs[i].onclick), "%s()", fn_name);
			return;
		}
	}
}

static void js_host_set_title(void *ctx, const char *title)
{
	struct tab *t = ctx;
	if (t && title) snprintf(t->title, TITLE_MAX, "%s", title);
}

struct ls_entry {
	char k[48];
	char v[160];
};
static struct ls_entry g_ls[MAX_LS];
static int g_ls_count = 0;

static void tab_console_push(struct tab *t, uint8_t kind, const char *msg)
{
	if (!t || !msg) return;
	if (t->nconsole >= MAX_CONSOLE) {
		for (int i = 0; i + 1 < MAX_CONSOLE; i++) {
			memcpy(t->console_lines[i], t->console_lines[i + 1], sizeof(t->console_lines[0]));
			t->console_kind[i] = t->console_kind[i + 1];
		}
		t->nconsole = MAX_CONSOLE - 1;
	}
	snprintf(t->console_lines[t->nconsole], sizeof(t->console_lines[0]), "%s", msg);
	t->console_kind[t->nconsole] = kind;
	t->nconsole++;
}

static void js_host_on_log(void *ctx, const char *msg)
{
	struct tab *t = ctx;
	if (t && msg) {
		tab_console_push(t, 0, msg);
		snprintf(t->status, sizeof(t->status), "JS: %s", msg);
	}
}

static bool js_host_create_elem(void *ctx, const char *tag, char *id_out, size_t cap)
{
	struct tab *t = ctx;
	if (!t || t->nnodes >= MAX_NODES) return false;
	struct doc_node *nd = tab_push_node(t, NODE_RUN);
	if (!nd) return false;
	snprintf(id_out, cap, "_dyn%d", t->dyn_seq++);
	snprintf(nd->id, sizeof(nd->id), "%s", id_out);
	nd->text = strdup("");
	nd->hidden = true;
	if (tag && (strcmp(tag, "h1") == 0 || strcmp(tag, "h2") == 0)) nd->scale = 2;
	if (tag && (strcmp(tag, "h1") == 0 || strcmp(tag, "h2") == 0 || strcmp(tag, "h3") == 0 || strcmp(tag, "b") == 0))
		nd->style |= ST_BOLD;
	return true;
}

static void js_host_append_child(void *ctx, const char *parent_id, const char *child_id)
{
	struct tab *t = ctx;
	if (!t || !child_id || !child_id[0]) return;
	int ci = -1;
	for (int i = 0; i < t->nnodes; i++) {
		if (t->nodes[i].id[0] && strcmp(t->nodes[i].id, child_id) == 0) { ci = i; break; }
	}
	if (ci < 0) return;
	t->nodes[ci].hidden = false;

	/* Find parent box's matching NODE_BOX_CLOSE so the child appears inside the parent container! */
	int insert_at = -1;
	if (parent_id && parent_id[0] && t->boxes) {
		for (int i = 0; i < t->nnodes; i++) {
			if (t->nodes[i].kind == NODE_BOX_OPEN && t->nodes[i].box_idx >= 0 &&
			    t->nodes[i].box_idx < t->nboxes &&
			    strcmp(t->boxes[t->nodes[i].box_idx].id, parent_id) == 0) {
				int d = 1;
				for (int j = i + 1; j < t->nnodes; j++) {
					if (t->nodes[j].kind == NODE_BOX_OPEN) d++;
					else if (t->nodes[j].kind == NODE_BOX_CLOSE) {
						d--;
						if (d == 0) { insert_at = j; break; }
					}
				}
				break;
			}
		}
	}
	if (insert_at < 0 || insert_at >= ci || t->nnodes + 1 >= MAX_NODES) return;

	/* Move child node right before parent's NODE_BOX_CLOSE and prepend a line break */
	struct doc_node child = t->nodes[ci];
	for (int k = ci; k > insert_at; k--) t->nodes[k] = t->nodes[k - 1];
	t->nodes[insert_at] = child;
	/* Shift everything from insert_at right by 1 to insert NODE_BREAK before child */
	for (int k = t->nnodes; k > insert_at; k--) t->nodes[k] = t->nodes[k - 1];
	memset(&t->nodes[insert_at], 0, sizeof(struct doc_node));
	t->nodes[insert_at].kind = NODE_BREAK;
	t->nodes[insert_at].extra = 4;
	t->nodes[insert_at].link_idx = -1;
	t->nodes[insert_at].img_idx = -1;
	t->nodes[insert_at].input_idx = -1;
	t->nodes[insert_at].box_idx = -1;
	t->nnodes++;
}

static bool js_host_storage_get(void *ctx, const char *k, char *out, size_t cap)
{
	(void)ctx;
	for (int i = 0; i < g_ls_count; i++) {
		if (strcmp(g_ls[i].k, k) == 0) { snprintf(out, cap, "%s", g_ls[i].v); return true; }
	}
	return false;
}

static void js_host_storage_set(void *ctx, const char *k, const char *v)
{
	(void)ctx;
	for (int i = 0; i < g_ls_count; i++) {
		if (strcmp(g_ls[i].k, k) == 0) { snprintf(g_ls[i].v, sizeof(g_ls[i].v), "%s", v); return; }
	}
	if (g_ls_count < MAX_LS) {
		snprintf(g_ls[g_ls_count].k, sizeof(g_ls[0].k), "%s", k);
		snprintf(g_ls[g_ls_count].v, sizeof(g_ls[0].v), "%s", v);
		g_ls_count++;
	}
}

static void js_host_storage_del(void *ctx, const char *k)
{
	(void)ctx;
	for (int i = 0; i < g_ls_count; i++) {
		if (strcmp(g_ls[i].k, k) == 0) {
			for (int j = i; j + 1 < g_ls_count; j++) g_ls[j] = g_ls[j + 1];
			g_ls_count--;
			return;
		}
	}
}

static void js_host_storage_clr(void *ctx)
{
	(void)ctx;
	g_ls_count = 0;
}

static bool js_host_http_fetch(void *ctx, const char *url, char *out, size_t cap)
{
	struct tab *t = ctx;
	if (!t || !url || !url[0] || cap < 2) return false;
	char resolved[URL_MAX];
	resolve_url(t->base_url, url, resolved, sizeof(resolved));
	if (strncmp(resolved, "http://", 7) != 0 && strncmp(resolved, "https://", 8) != 0) return false;
	uint8_t *buf = malloc(4096);
	if (!buf) return false;
	struct dl_buf d = { buf, 0, 4095 };
	struct http_result res;
	memset(&res, 0, sizeof(res));
	bool ok = false;
	if (http_get(resolved, dl_sink, &d, &res) == 0 && res.status >= 200 && res.status < 300) {
		buf[d.len] = 0;
		size_t cp = d.len < cap - 1 ? d.len : cap - 1;
		memcpy(out, buf, cp);
		out[cp] = 0;
		ok = true;
	}
	free(buf);
	return ok;
}

static void tab_init_js(struct tab *t)
{
	if (!t->js) {
		t->js = calloc(1, sizeof(struct js_vm));
		if (!t->js) return;
		t->js->host.ctx = t;
		t->js->host.get_text = js_host_get_text;
		t->js->host.set_text = js_host_set_text;
		t->js->host.get_value = js_host_get_value;
		t->js->host.set_value = js_host_set_value;
		t->js->host.set_style = js_host_set_style;
		t->js->host.add_click = js_host_add_click;
		t->js->host.set_title = js_host_set_title;
		t->js->host.on_log = js_host_on_log;
		t->js->host.create_elem = js_host_create_elem;
		t->js->host.append_child = js_host_append_child;
		t->js->host.storage_get = js_host_storage_get;
		t->js->host.storage_set = js_host_storage_set;
		t->js->host.storage_del = js_host_storage_del;
		t->js->host.storage_clr = js_host_storage_clr;
		t->js->host.http_fetch = js_host_http_fetch;
	}
}

static int tab_push_box(struct tab *t, const struct css_props *cp, bool allow_bg, const char *id_attr)
{
	if (!t->boxes) {
		t->boxes = calloc(MAX_BOXES, sizeof(struct css_box));
		if (!t->boxes) return -1;
	}
	if (t->nboxes >= MAX_BOXES) return -1;
	int bi = t->nboxes++;
	struct css_box *bx = &t->boxes[bi];
	memset(bx, 0, sizeof(*bx));
	if (id_attr && id_attr[0]) snprintf(bx->id, sizeof(bx->id), "%s", id_attr);
	bx->has_bg = allow_bg && cp->has_bg && !cp->bg_clip_text;
	bx->has_grad = allow_bg && cp->has_grad && !cp->bg_clip_text;
	bx->bg = cp->bg;
	bx->bg2 = cp->bg2;
	bx->has_border = cp->has_border;
	bx->has_border_bot = cp->has_border_bot;
	bx->border_col = cp->border_col;
	bx->float_right = cp->float_right;
	bx->has_width = cp->has_width;
	bx->width_val = cp->width_val;
	bx->width_unit = cp->width_unit;
	bx->has_max_w = cp->has_max_w;
	bx->max_w_val = cp->max_w_val;
	bx->max_w_unit = cp->max_w_unit;
	bx->has_margin_auto = cp->has_margin_auto;
	bx->pad_px = cp->has_pad ? cp->pad_px : ((bx->has_bg || bx->has_border) ? 10 : 0);
	bx->pad_x = cp->pad_x ? cp->pad_x : bx->pad_px;
	bx->pad_y = cp->pad_y ? cp->pad_y : bx->pad_px;
	bx->margin_top = cp->margin_top;
	bx->margin_bot = cp->margin_bot;
	bx->radius_px = cp->has_radius ? cp->radius_px : 0;
	bx->has_shadow = cp->has_shadow;
	bx->is_flex = cp->is_flex;
	bx->is_grid = cp->is_grid;
	bx->grid_cols = cp->grid_cols ? cp->grid_cols : 2;
	bx->flex_dir = cp->flex_dir;
	bx->justify = cp->justify;
	bx->gap_px = cp->gap_px;
	struct doc_node *nd = tab_push_node(t, NODE_BOX_OPEN);
	if (!nd) return -1;
	nd->box_idx = bi;
	return bi;
}

static void parse_html(struct app *a, struct tab *t, const char *html, size_t len)
{
	static char acc[4096];
	char *style_acc = malloc(CSS_CAP);
	size_t alen = 0, slen = 0;
	bool last_sp = true;
	char title_raw[TITLE_MAX * 2];
	size_t tlen = 0;

	if (!t->links) t->links = calloc(MAX_LINKS, URL_MAX);

	struct parse_state ps;
	memset(&ps, 0, sizeof(ps));
	ps.scale = 1;
	ps.cur_link = -1;
	ps.cur_form = -1;

	static struct style_frame sstack[64];
	int sdepth = 0;
	int active_btn_input = -1;
	int active_btn_node = -1;
	bool active_btn_submit = false;
	char btn_acc[128];
	size_t btn_alen = 0;
	char closed_ctrl_ids[16][32];
	int nclosed_ctrl = 0;
	bool in_select = false, in_selected_opt = false;
	time_t sub_start = time(NULL);
	bool table_has_bg = false, row_has_bg = false, cell_has_bg = false;
	gfx_color table_bg = 0, row_bg = 0, cell_bg = 0;

	snprintf(t->base_url, sizeof(t->base_url), "%s", t->url);
	/* Keep a copy of raw HTML (up to 16 KiB) for DevTools Source view */
	if (len > 0) {
		size_t sl = len < 16384 ? len : 16384;
		t->raw_html = malloc(sl + 1);
		if (t->raw_html) {
			memcpy(t->raw_html, html, sl);
			t->raw_html[sl] = 0;
			t->raw_html_len = sl;
		}
	}

	for (size_t i = 0; i < len; i++) {
		char ch = html[i];
		if (ps.in_script) {
			if (ch == '<' && i + 8 < len && html[i + 1] == '/' &&
			    (strncasecmp_local(html + i + 2, "script", 6) == 0 ||
			     strncasecmp_local(html + i + 2, "noscript", 8) == 0 ||
			     strncasecmp_local(html + i + 2, "template", 8) == 0)) {
				size_t j = i + 2;
				while (j < len && html[j] != '>') j++;
				ps.in_script = false;
				ps.capture_js = false;
				i = j;
				continue;
			}
			if (ps.capture_js && t->js_src && t->js_len + 1 < 32768) t->js_src[t->js_len++] = ch;
			continue;
		}
		if (ch == '<') {
			if (i + 3 < len && html[i + 1] == '!' && html[i + 2] == '-' && html[i + 3] == '-') {
				const char *end = strstr(html + i + 4, "-->");
				if (end) { i = (size_t)(end - html) + 2; continue; }
			}
			size_t j = i + 1;
			char tq = 0;
			while (j < len) {
				char tc = html[j];
				if (tq) {
					if (tc == tq) tq = 0;
				} else if (tc == '"' || tc == '\'') {
					tq = tc;
				} else if (tc == '>') {
					break;
				}
				j++;
			}
			if (j >= len) break;

			char tag[1024];
			size_t tl = j - (i + 1);
			if (tl >= sizeof(tag)) tl = sizeof(tag) - 1;
			memcpy(tag, html + i + 1, tl);
			tag[tl] = 0;

			const char *tp = tag;
			while (*tp == ' ') tp++;
			bool closing = (*tp == '/');
			if (closing) tp++;
			bool self_close = (tl > 0 && tag[tl - 1] == '/');
			char tname[24];
			size_t tn = 0;
			while (tp[tn] && tp[tn] != ' ' && tp[tn] != '/' && tp[tn] != '\t' &&
			       tp[tn] != '\n' && tp[tn] != '\r' && tn + 1 < sizeof(tname)) {
				tname[tn] = (char)tolower((unsigned char)tp[tn]);
				tn++;
			}
			tname[tn] = 0;

			if (strcmp(tname, "script") == 0) {
				if (!closing) {
					flush_text_run(t, &ps, acc, &alen, &last_sp);
					char ssrc[URL_MAX];
					ssrc[0] = 0;
					extract_attr(tag, "src", ssrc, sizeof(ssrc));
					if (ssrc[0]) {
						ps.capture_js = false;
						if (t->nscripts_ext < 2 && (time(NULL) - sub_start) < 8) {
							char sc[URL_MAX], resolved[URL_MAX];
							decode_entities(ssrc, sc, sizeof(sc));
							resolve_url(t->base_url, sc, resolved, sizeof(resolved));
							if ((strncmp(resolved, "http://", 7) == 0 || strncmp(resolved, "https://", 8) == 0) &&
							    !(a->shield_on && is_tracker_url(resolved))) {
								t->nscripts_ext++;
								uint8_t *eb = malloc(16384);
								if (eb) {
									struct dl_buf ed = { eb, 0, 16383 };
									struct http_result eres;
									memset(&eres, 0, sizeof(eres));
									if (http_get(resolved, dl_sink, &ed, &eres) == 0 &&
									    eres.status >= 200 && eres.status < 300 && ed.len > 0) {
										if (!t->js_src) t->js_src = malloc(32768);
										if (t->js_src && t->js_len + ed.len + 2 < 32768) {
											t->js_src[t->js_len++] = '\n';
											memcpy(t->js_src + t->js_len, eb, ed.len);
											t->js_len += ed.len;
										}
									}
									free(eb);
								}
							} else if (a->shield_on && is_tracker_url(resolved)) {
								a->blocked_count++;
							}
						}
					} else {
						ps.capture_js = true;
						if (!t->js_src) t->js_src = malloc(32768);
						if (t->js_src && t->js_len + 2 < 32768) {
							t->js_src[t->js_len++] = '\n';
						}
					}
				} else {
					ps.capture_js = false;
				}
				ps.in_script = !closing;
				i = j; continue;
			}
			if (strcmp(tname, "style") == 0) {
				if (!closing) { flush_text_run(t, &ps, acc, &alen, &last_sp); slen = 0; }
				else if (style_acc) { style_acc[slen] = 0; parse_stylesheet(t, style_acc, slen); }
				ps.in_style = !closing;
				i = j; continue;
			}
			if (strcmp(tname, "svg") == 0 && !closing) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				const char *end = strstr(html + j, "</svg");
				if (!end) end = strstr(html + j, "</SVG");
				if (end) {
					const char *egt = strchr(end, '>');
					size_t svg_len = egt ? (size_t)(egt - (html + i) + 1) : (size_t)(end - (html + i));
					if (ps.hide_depth == 0 && t->nimgs < MAX_IMAGES && svg_len >= 16 && svg_len < 32768) {
						struct gfx_canvas *cv = svg_decode((const uint8_t *)(html + i), svg_len);
						bool has_vis = false;
						if (cv && (cv->width > 2 || cv->height > 2)) {
							size_t np = (size_t)cv->width * (size_t)cv->height;
							for (size_t pi = 0; pi < np; pi++) {
								if (GFX_A(cv->pixels[pi]) > 16) { has_vis = true; break; }
							}
						}
						if (has_vis) {
							int idx = t->nimgs++;
							t->imgs[idx] = cv;
							struct doc_node *nd = tab_push_node(t, NODE_IMG);
							if (nd) {
								nd->img_idx = idx;
								nd->link_idx = ps.cur_link;
								nd->align = ps.align;
							}
						} else if (cv) {
							gfx_canvas_free(cv);
						}
					}
					i = egt ? (size_t)(egt - html) : (size_t)(end - html);
					continue;
				}
				ps.in_script = true;
				i = j; continue;
			}
			if (strcmp(tname, "svg") == 0 && closing) {
				ps.in_script = false;
				i = j; continue;
			}
			if (strcmp(tname, "noscript") == 0 || strcmp(tname, "template") == 0) {
				if (!closing) flush_text_run(t, &ps, acc, &alen, &last_sp);
				ps.in_script = !closing;
				i = j; continue;
			}
			if (strcmp(tname, "title") == 0) {
				ps.in_title = !closing;
				i = j; continue;
			}
			if (ps.in_script || ps.in_style) { i = j; continue; }

			/* External stylesheet <link rel="stylesheet" href="..."> */
			if (strcmp(tname, "link") == 0 && !closing) {
				char rel[48], href[URL_MAX], media[48];
				rel[0] = 0; href[0] = 0; media[0] = 0;
				extract_attr(tag, "rel", rel, sizeof(rel));
				extract_attr(tag, "href", href, sizeof(href));
				extract_attr(tag, "media", media, sizeof(media));
				if (strcasestr_local(rel, "stylesheet") && href[0] &&
				    (time(NULL) - sub_start) < 8 &&
				    (!media[0] || !strcasestr_local(media, "print") || strcasestr_local(media, "screen"))) {
					char hc[URL_MAX];
					decode_entities(href, hc, sizeof(hc));
					fetch_and_parse_stylesheet(a, t, hc);
				}
				i = j; continue;
			}

			/* Close button inner text capture */
			if (closing && strcmp(tname, "button") == 0 && active_btn_input >= 0) {
				btn_acc[btn_alen] = 0;
				char btxt[64];
				decode_entities(btn_acc, btxt, sizeof(btxt));
				btn_alen = 0;
				const char *bp = btxt;
				while (*bp == ' ') bp++;
				char trimmed[64];
				snprintf(trimmed, sizeof(trimmed), "%s", bp);
				size_t tl2 = strlen(trimmed);
				while (tl2 > 0 && trimmed[tl2 - 1] == ' ') trimmed[--tl2] = 0;
				if (trimmed[0]) {
					snprintf(t->inputs[active_btn_input].value,
					         sizeof(t->inputs[active_btn_input].value), "%s", trimmed);
				} else if (!active_btn_submit && active_btn_node >= 0 && active_btn_node < t->nnodes) {
					/* Empty / icon-only <button><svg>...</svg></button>: hide placeholder Submit box */
					t->nodes[active_btn_node].hidden = true;
				}
				active_btn_input = -1;
				active_btn_node = -1;
				active_btn_submit = false;
			}

			/* Select / Option handling */
			if (strcmp(tname, "select") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				in_select = !closing;
				in_selected_opt = false;
				i = j; continue;
			}
			if (in_select && strcmp(tname, "option") == 0) {
				if (!closing && has_bool_attr(tag, "selected")) in_selected_opt = true;
				else { flush_text_run(t, &ps, acc, &alen, &last_sp); in_selected_opt = false; }
				i = j; continue;
			}

			/* Pop matching CSS style frame on closing tag */
			bool closed_border_bot = false;
			if (closing && !is_void_tag(tname)) {
				int match = -1;
				for (int k = sdepth - 1; k >= 0; k--) {
					if (strcmp(sstack[k].tag, tname) == 0) { match = k; break; }
				}
				if (match >= 0) {
					flush_text_run(t, &ps, acc, &alen, &last_sp);
					closed_border_bot = sstack[match].has_border_bot;
					while (sdepth > match) {
						sdepth--;
						if (sstack[sdepth].pushed_box) {
							tab_push_node(t, NODE_BOX_CLOSE);
							last_sp = true;
							ps.pending_sp = (ps.cur_link >= 0);
						}
						if (sstack[sdepth].hidden && ps.hide_depth > 0) ps.hide_depth--;
					}
					ps.style = sstack[match].style;
					ps.fg = sstack[match].fg;
					ps.bg = sstack[match].bg;
					ps.border_col = sstack[match].border_col;
					ps.scale = sstack[match].scale;
					ps.font_tier = sstack[match].font_tier;
					ps.align = sstack[match].align;
					ps.pad_x = sstack[match].pad_x;
					ps.pad_y = sstack[match].pad_y;
					ps.radius_px = sstack[match].radius_px;
					ps.cur_id[0] = 0;
					for (int k = sdepth - 1; k >= 0; k--) {
						if (sstack[k].id[0]) { snprintf(ps.cur_id, sizeof(ps.cur_id), "%s", sstack[k].id); break; }
					}
				}
			}

			/* Evaluate CSS rules + inline style + HTML attributes on opening tag */
			struct css_props cur_cp;
			memset(&cur_cp, 0, sizeof(cur_cp));
			if (!closing && !self_close && !is_void_tag(tname)) {
				char cls_attr[384], id_attr[64], st_attr[256], al_attr[24], bg_attr[32], fg_attr[32];
				cls_attr[0] = 0; id_attr[0] = 0;
				extract_attr(tag, "class", cls_attr, sizeof(cls_attr));
				extract_attr(tag, "id", id_attr, sizeof(id_attr));
				match_css_rules(t, tname, cls_attr, id_attr, sstack, sdepth, &cur_cp);
				if (is_a11y_hidden_class(cls_attr, id_attr)) cur_cp.hidden = true;
				if (extract_attr(tag, "bgcolor", bg_attr, sizeof(bg_attr))) {
					if (parse_css_color(bg_attr, &cur_cp.bg)) cur_cp.has_bg = true;
				}
				if ((strcmp(tname, "body") == 0 || strcmp(tname, "font") == 0) &&
				    extract_attr(tag, strcmp(tname, "body") == 0 ? "text" : "color", fg_attr, sizeof(fg_attr))) {
					if (parse_css_color(fg_attr, &cur_cp.fg)) cur_cp.has_fg = true;
				}
				if (extract_attr(tag, "align", al_attr, sizeof(al_attr))) {
					if (strncasecmp_local(al_attr, "center", 6) == 0) { cur_cp.align = 1; cur_cp.has_align = true; }
					else if (strncasecmp_local(al_attr, "right", 5) == 0) { cur_cp.align = 2; cur_cp.has_align = true; }
					else if (strncasecmp_local(al_attr, "left", 4) == 0) { cur_cp.align = 0; cur_cp.has_align = true; }
				}
				if (extract_attr(tag, "style", st_attr, sizeof(st_attr)))
					parse_inline_css_ctx(t, st_attr, &cur_cp);
				if (has_bool_attr(tag, "hidden") || has_bool_attr(tag, "x-cloak")) cur_cp.hidden = true;
				{
					char xsh[64], actrl[32];
					if (extract_attr(tag, "x-show", xsh, sizeof(xsh))) cur_cp.hidden = true;
					if (extract_attr(tag, "aria-hidden", xsh, sizeof(xsh)) &&
					    strncasecmp_local(xsh, "true", 4) == 0)
						cur_cp.hidden = true;
					if (extract_attr(tag, "aria-expanded", xsh, sizeof(xsh)) &&
					    strncasecmp_local(xsh, "false", 5) == 0 &&
					    extract_attr(tag, "aria-controls", actrl, sizeof(actrl)) &&
					    actrl[0] && nclosed_ctrl < 16) {
						snprintf(closed_ctrl_ids[nclosed_ctrl++], 32, "%s", actrl);
					}
					if (id_attr[0]) {
						for (int ci = 0; ci < nclosed_ctrl; ci++) {
							if (strcmp(closed_ctrl_ids[ci], id_attr) == 0) {
								cur_cp.hidden = true;
								break;
							}
						}
					}
					if (extract_attr(tag, "role", xsh, sizeof(xsh)) &&
					    (strncasecmp_local(xsh, "menu", 4) == 0 ||
					     strncasecmp_local(xsh, "dialog", 6) == 0 ||
					     strncasecmp_local(xsh, "tooltip", 7) == 0))
						cur_cp.hidden = true;
					if (strcmp(tname, "a") == 0 && extract_attr(tag, "href", xsh, sizeof(xsh)) &&
					    (strcmp(xsh, "#main-content") == 0 || strcmp(xsh, "#start-of-content") == 0))
						cur_cp.hidden = true;
				}
				/* Hide closed absolute/fixed popovers & visibility/opacity-0 overlays */
				if (cur_cp.vis_hidden) cur_cp.hidden = true;
				if (cur_cp.pos_abs && strcmp(tname, "header") != 0 && strcmp(tname, "nav") != 0 &&
				    (cur_cp.no_pointer || cur_cp.z_index >= 20 ||
				     strcasestr_local(cls_attr, "dropdown") || strcasestr_local(cls_attr, "menu") ||
				     strcasestr_local(cls_attr, "popover") || strcasestr_local(cls_attr, "modal") ||
				     strcasestr_local(cls_attr, "tooltip"))) {
					cur_cp.hidden = true;
				}

				if (strcmp(tname, "body") == 0) {
					if (cur_cp.has_bg && GFX_A(cur_cp.bg) > 0) t->page_bg = cur_cp.bg;
					if (cur_cp.has_fg) t->page_fg = cur_cp.fg;
					if (sdepth < 64) {
						snprintf(sstack[sdepth].tag, sizeof(sstack[sdepth].tag), "body");
						snprintf(sstack[sdepth].cls, sizeof(sstack[sdepth].cls), "%s", cls_attr);
						snprintf(sstack[sdepth].id, sizeof(sstack[sdepth].id), "%s", id_attr);
						sstack[sdepth].style = ps.style;
						sstack[sdepth].fg = ps.fg;
						sstack[sdepth].bg = ps.bg;
						sstack[sdepth].border_col = ps.border_col;
						sstack[sdepth].scale = ps.scale;
						sstack[sdepth].font_tier = ps.font_tier;
						sstack[sdepth].align = ps.align;
						sstack[sdepth].pad_x = ps.pad_x;
						sstack[sdepth].pad_y = ps.pad_y;
						sstack[sdepth].radius_px = ps.radius_px;
						sstack[sdepth].hidden = false;
						sstack[sdepth].pushed_box = false;
						sstack[sdepth].has_border_bot = false;
						sstack[sdepth].box_idx = -1;
						if (cur_cp.has_width || cur_cp.has_max_w || cur_cp.has_margin_auto || cur_cp.has_pad) {
							int bi = tab_push_box(t, &cur_cp, false, id_attr);
							if (bi >= 0) { sstack[sdepth].pushed_box = true; sstack[sdepth].box_idx = bi; }
						}
						sdepth++;
					}
				} else if (sdepth < 64) {
					flush_text_run(t, &ps, acc, &alen, &last_sp);
					snprintf(sstack[sdepth].tag, sizeof(sstack[sdepth].tag), "%s", tname);
					snprintf(sstack[sdepth].cls, sizeof(sstack[sdepth].cls), "%s", cls_attr);
					snprintf(sstack[sdepth].id, sizeof(sstack[sdepth].id), "%s", id_attr);
					if (id_attr[0]) snprintf(ps.cur_id, sizeof(ps.cur_id), "%s", id_attr);
					sstack[sdepth].style = ps.style;
					sstack[sdepth].fg = ps.fg;
					sstack[sdepth].bg = ps.bg;
					sstack[sdepth].border_col = ps.border_col;
					sstack[sdepth].scale = ps.scale;
					sstack[sdepth].font_tier = ps.font_tier;
					sstack[sdepth].align = ps.align;
					sstack[sdepth].pad_x = ps.pad_x;
					sstack[sdepth].pad_y = ps.pad_y;
					sstack[sdepth].radius_px = ps.radius_px;
					sstack[sdepth].hidden = cur_cp.hidden;
					sstack[sdepth].pushed_box = false;
					sstack[sdepth].has_border_bot = cur_cp.has_border_bot;
					sstack[sdepth].box_idx = -1;

					bool parent_layout = false;
					if (sdepth > 0 && sstack[sdepth - 1].box_idx >= 0 && t->boxes &&
					    sstack[sdepth - 1].box_idx < t->nboxes) {
						int pbi = sstack[sdepth - 1].box_idx;
						if (t->boxes[pbi].is_flex || t->boxes[pbi].is_grid) parent_layout = true;
					}
					bool inline_flex_box = (strcmp(tname, "a") == 0 && cur_cp.is_flex) ||
					                       (strcmp(tname, "span") == 0 && parent_layout &&
					                        (cur_cp.is_flex || cur_cp.has_max_w || cur_cp.has_width));
					bool wants_box = !ps.in_table && !cur_cp.hidden && ps.hide_depth == 0 &&
					                 ((is_box_tag(tname) &&
					                   (cur_cp.has_bg || cur_cp.has_border || cur_cp.has_border_bot ||
					                    cur_cp.has_width || cur_cp.has_max_w || cur_cp.has_margin_auto ||
					                    cur_cp.has_pad || cur_cp.is_flex || cur_cp.is_grid ||
					                    parent_layout || id_attr[0])) ||
					                  inline_flex_box);
					if (wants_box) {
						struct css_props box_cp = cur_cp;
						if (!is_box_tag(tname) && box_cp.pad_y > 6) box_cp.pad_y = 6;
						if (!is_box_tag(tname) && box_cp.pad_x > 10) box_cp.pad_x = 10;
						int bi = tab_push_box(t, &box_cp, is_box_tag(tname), id_attr);
						if (bi >= 0) {
							sstack[sdepth].pushed_box = true;
							sstack[sdepth].box_idx = bi;
							last_sp = true;
							ps.pending_sp = false;
						}
					}
					sdepth++;

					if (cur_cp.bg_clip_text && cur_cp.has_bg) {
						ps.fg = cur_cp.bg;
						ps.style |= ST_HAS_FG;
					} else if (cur_cp.has_fg) {
						ps.fg = cur_cp.fg;
						ps.style |= ST_HAS_FG;
					}
					if (!is_box_tag(tname) && strcmp(tname, "table") != 0 &&
					    strcmp(tname, "tr") != 0 && strcmp(tname, "td") != 0 && strcmp(tname, "th") != 0) {
						if (cur_cp.has_bg && !cur_cp.bg_clip_text) {
							ps.bg = cur_cp.bg;
							ps.style |= ST_HAS_BG | ST_PILL | ST_NO_UNDERLINE;
						}
						if (cur_cp.has_border && (cur_cp.is_inline_box || cur_cp.has_radius || cur_cp.has_pad || strcmp(tname, "a") == 0)) {
							ps.border_col = cur_cp.border_col;
							ps.style |= ST_HAS_BORDER | ST_PILL | ST_NO_UNDERLINE;
						}
						if (cur_cp.has_pad) {
							ps.pad_x = (uint8_t)(cur_cp.pad_x > 24 ? 24 : cur_cp.pad_x);
							ps.pad_y = (uint8_t)(cur_cp.pad_y > 14 ? 14 : cur_cp.pad_y);
						}
						if (cur_cp.has_radius) {
							ps.radius_px = (uint8_t)(cur_cp.radius_px > 16 ? 16 : cur_cp.radius_px);
						}
					}
					if (cur_cp.has_align) ps.align = cur_cp.align;
					if (cur_cp.bold) ps.style |= ST_BOLD;
					if (cur_cp.italic) ps.style |= ST_ITALIC;
					if (cur_cp.underline) { ps.style |= ST_UNDERLINE; ps.style &= ~ST_NO_UNDERLINE; }
					if (cur_cp.no_underline) { ps.style |= ST_NO_UNDERLINE; ps.style &= ~ST_UNDERLINE; }
					if (cur_cp.strike) ps.style |= ST_STRIKE;
					if (cur_cp.font_tier) ps.font_tier = cur_cp.font_tier;
					if (cur_cp.scale2) ps.scale = 2;
					if (cur_cp.hidden) ps.hide_depth++;
				}
			}

			if (ps.hide_depth > 0) { i = j; continue; }

			/* Check if current enclosing parent box is a horizontal flex row */
			bool in_flex_row = false;
			for (int fk = sdepth - 1; fk >= 0; fk--) {
				if (sstack[fk].box_idx >= 0 && t->boxes && sstack[fk].box_idx < t->nboxes) {
					struct css_box *pbx = &t->boxes[sstack[fk].box_idx];
					if (pbx->is_flex && pbx->flex_dir == 0 && !pbx->is_grid) in_flex_row = true;
					break;
				}
			}

			if (strcmp(tname, "base") == 0 && !closing) {
				char bh[URL_MAX];
				if (extract_attr(tag, "href", bh, sizeof(bh)))
					resolve_url(t->url, bh, t->base_url, sizeof(t->base_url));
			} else if (strcmp(tname, "center") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				if (!closing) ps.align = 1;
			} else if (strcmp(tname, "h1") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				if (closing && closed_border_bot) tab_push_node(t, NODE_HR);
				tab_add_break(t, closing ? 8 : 12);
				last_sp = true; ps.pending_sp = false;
				if (!closing) { ps.scale = 2; if (!ps.font_tier) ps.font_tier = 4; ps.style |= ST_BOLD; }
			} else if (strcmp(tname, "h2") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				if (closing && closed_border_bot) tab_push_node(t, NODE_HR);
				tab_add_break(t, closing ? 6 : 12);
				last_sp = true; ps.pending_sp = false;
				if (!closing) { if (!ps.font_tier) ps.font_tier = 3; ps.style |= ST_BOLD; }
			} else if (strcmp(tname, "h3") == 0 || strcmp(tname, "h4") == 0 ||
			           strcmp(tname, "h5") == 0 || strcmp(tname, "h6") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				tab_add_break(t, closing ? 6 : 10);
				last_sp = true; ps.pending_sp = false;
				if (!closing) {
					ps.style |= ST_BOLD;
					if (!ps.font_tier) ps.font_tier = (tname[1] == '3') ? 3 : 2;
				}
			} else if (strcmp(tname, "b") == 0 || strcmp(tname, "strong") == 0 ||
			           strcmp(tname, "dt") == 0 || strcmp(tname, "summary") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				if (strcmp(tname, "dt") == 0 && !closing) { tab_add_break(t, 6); last_sp = true; ps.pending_sp = false; }
				if (!closing) ps.style |= ST_BOLD;
			} else if (strcmp(tname, "sup") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				if (!closing) { ps.style |= ST_SUP; ps.font_tier = 1; }
			} else if (strcmp(tname, "sub") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				if (!closing) { ps.font_tier = 1; }
			} else if (strcmp(tname, "i") == 0 || strcmp(tname, "em") == 0 ||
			           strcmp(tname, "cite") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				if (!closing) ps.style |= ST_ITALIC;
			} else if (strcmp(tname, "u") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				if (!closing) ps.style |= ST_UNDERLINE;
			} else if (strcmp(tname, "s") == 0 || strcmp(tname, "del") == 0 ||
			           strcmp(tname, "strike") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				if (!closing) ps.style |= ST_STRIKE;
			} else if (strcmp(tname, "code") == 0 || strcmp(tname, "kbd") == 0 ||
			           strcmp(tname, "tt") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				if (!closing) ps.style |= ST_CODE;
			} else if (strcmp(tname, "mark") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				if (!closing) ps.style |= ST_MARK;
			} else if (strcmp(tname, "small") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				if (!closing) { ps.style |= ST_DIM; ps.font_tier = 1; }
			} else if (strcmp(tname, "pre") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				tab_add_break(t, 6);
				last_sp = true; ps.pending_sp = false;
				ps.in_pre = !closing;
			} else if (strcmp(tname, "blockquote") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				tab_add_break(t, 6);
				last_sp = true; ps.pending_sp = false;
				ps.in_quote = !closing;
			} else if (strcmp(tname, "ul") == 0 || strcmp(tname, "ol") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				if (!ps.in_cell && !in_flex_row) tab_add_break(t, 4);
				last_sp = true; ps.pending_sp = false;
				if (!closing) {
					if (ps.list_depth < 8) {
						bool is_nav_row = (cur_cp.is_flex && cur_cp.flex_dir == 0);
						ps.list_ol[ps.list_depth] = is_nav_row ? -1 : ((tname[0] == 'o') ? 1 : 0);
						ps.list_depth++;
						ps.indent = is_nav_row ? 0 : (uint8_t)ps.list_depth;
					}
				} else if (ps.list_depth > 0) {
					ps.list_depth--;
					ps.indent = (ps.list_depth > 0 && ps.list_ol[ps.list_depth - 1] < 0)
					          ? 0 : (uint8_t)ps.list_depth;
				}
			} else if (strcmp(tname, "li") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				if (!closing) {
					if (ps.in_cell && ps.cur_row && ps.cur_row->ncols > 0) {
						struct table_cell *cell = &ps.cur_row->cells[ps.cur_row->ncols - 1];
						if (cell->text && cell->text[0]) {
							size_t old = strlen(cell->text);
							char *nb = realloc(cell->text, old + 4);
							if (nb) { memcpy(nb + old, " - ", 4); cell->text = nb; }
						}
					} else {
						bool in_nav_row = (ps.list_depth > 0 && ps.list_ol[ps.list_depth - 1] < 0);
						if (in_nav_row) {
							/* Horizontal flex nav list: keep items flowing side-by-side */
							ps.pending_sp = true;
						} else {
							tab_add_break(t, 2);
							last_sp = true; ps.pending_sp = false;
							struct doc_node *mk = tab_push_node(t, NODE_LI_MARKER);
							if (mk) {
								mk->indent = ps.indent ? ps.indent : 1;
								if (ps.list_depth > 0 && ps.list_ol[ps.list_depth - 1] > 0) {
									mk->extra = ps.list_ol[ps.list_depth - 1]++;
								} else {
									mk->extra = 0;
								}
							}
						}
					}
				}
			} else if (strcmp(tname, "dd") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				if (!closing) { tab_add_break(t, 2); last_sp = true; ps.pending_sp = false; ps.indent++; }
				else if (ps.indent > 0) ps.indent--;
			} else if (strcmp(tname, "hr") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				tab_push_node(t, NODE_HR);
				last_sp = true; ps.pending_sp = false;
			} else if (strcmp(tname, "br") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				tab_add_break(t, 2);
				last_sp = true; ps.pending_sp = false;
			} else if (strcmp(tname, "p") == 0 || strcmp(tname, "div") == 0 ||
			           strcmp(tname, "section") == 0 || strcmp(tname, "article") == 0 ||
			           strcmp(tname, "header") == 0 || strcmp(tname, "footer") == 0 ||
			           strcmp(tname, "nav") == 0 || strcmp(tname, "main") == 0 ||
			           strcmp(tname, "aside") == 0 || strcmp(tname, "figure") == 0 ||
			           strcmp(tname, "figcaption") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				if (!ps.in_cell && (!in_flex_row || strcmp(tname, "p") == 0)) {
					tab_add_break(t, (strcmp(tname, "p") == 0) ? 8 : 3);
					last_sp = true; ps.pending_sp = false;
				}
			} else if (strcmp(tname, "table") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				tab_add_break(t, 4);
				last_sp = true; ps.pending_sp = false;
				ps.in_table = !closing;
				if (!closing) {
					ps.table_float_right = cur_cp.float_right;
					if (cur_cp.has_bg) { table_has_bg = true; table_bg = cur_cp.bg; }
					else if (cell_has_bg) { table_has_bg = true; table_bg = cell_bg; }
					else table_has_bg = false;
				} else {
					ps.cur_row = NULL; ps.in_cell = false; ps.table_float_right = false;
					table_has_bg = false; row_has_bg = false; cell_has_bg = false;
				}
			} else if (strcmp(tname, "tr") == 0 && ps.in_table) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				if (!closing) {
					row_has_bg = cur_cp.has_bg;
					row_bg = cur_cp.bg;
					ps.cur_row = tab_push_node(t, NODE_TABLE_ROW);
					if (ps.cur_row) {
						ps.cur_row->float_right = ps.table_float_right;
						ps.cur_row->cells = calloc(MAX_COLS, sizeof(struct table_cell));
						for (int c = 0; c < MAX_COLS; c++) {
							ps.cur_row->cells[c].link_idx = -1;
							ps.cur_row->cells[c].img_idx = -1;
						}
					}
				} else {
					ps.cur_row = NULL;
					ps.in_cell = false;
					row_has_bg = false;
				}
			} else if ((strcmp(tname, "td") == 0 || strcmp(tname, "th") == 0) && ps.in_table) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				if (!closing && ps.cur_row && ps.cur_row->cells && ps.cur_row->ncols < MAX_COLS) {
					struct table_cell *tc = &ps.cur_row->cells[ps.cur_row->ncols];
					tc->is_header = (tname[1] == 'h');
					if (cur_cp.has_bg) { tc->has_bg = true; tc->bg = cur_cp.bg; cell_has_bg = true; cell_bg = cur_cp.bg; }
					else if (row_has_bg) { tc->has_bg = true; tc->bg = row_bg; }
					else if (table_has_bg) { tc->has_bg = true; tc->bg = table_bg; }
					if (cur_cp.has_fg) { tc->has_fg = true; tc->fg = cur_cp.fg; }
					ps.cur_row->ncols++;
					ps.in_cell = true;
					last_sp = true; ps.pending_sp = false;
				} else if (closing) {
					ps.in_cell = false;
				}
			} else if (strcmp(tname, "a") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				if (!closing) {
					char href[URL_MAX], resolved[URL_MAX];
					ps.cur_link = -1;
					if (extract_attr(tag, "href", href, sizeof(href)) &&
					    href[0] != '#' && strncasecmp_local(href, "javascript:", 11) != 0 &&
					    strncasecmp_local(href, "mailto:", 7) != 0) {
						char hc[URL_MAX];
						decode_entities(href, hc, sizeof(hc));
						resolve_url(t->base_url, hc, resolved, sizeof(resolved));
						if (resolved[0] && t->links && t->nlinks < MAX_LINKS) {
							ps.cur_link = t->nlinks++;
							snprintf(t->links[ps.cur_link], URL_MAX, "%s", resolved);
						}
					}
				} else {
					ps.cur_link = -1;
				}
			} else if (strcmp(tname, "form") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				if (!closing && t->nforms < MAX_FORMS) {
					int fi = t->nforms++;
					char act[URL_MAX], meth[16];
					act[0] = 0; meth[0] = 0;
					extract_attr(tag, "action", act, sizeof(act));
					extract_attr(tag, "method", meth, sizeof(meth));
					if (act[0]) resolve_url(t->base_url, act, t->forms[fi].action, URL_MAX);
					else snprintf(t->forms[fi].action, URL_MAX, "%s", t->url);
					t->forms[fi].is_post = (strncasecmp_local(meth, "post", 4) == 0);
					ps.cur_form = fi;
				} else if (closing) {
					ps.cur_form = -1;
				}
			} else if ((strcmp(tname, "input") == 0 || strcmp(tname, "textarea") == 0) &&
			           !closing && t->ninputs < MAX_INPUTS) {
				char type[24], name[48], val[128], ph[64], iid[32], oc[96], icls[256], ist[256];
				type[0] = 0; name[0] = 0; val[0] = 0; ph[0] = 0; iid[0] = 0; oc[0] = 0; icls[0] = 0; ist[0] = 0;
				extract_attr(tag, "type", type, sizeof(type));
				extract_attr(tag, "name", name, sizeof(name));
				extract_attr(tag, "value", val, sizeof(val));
				extract_attr(tag, "placeholder", ph, sizeof(ph));
				extract_attr(tag, "id", iid, sizeof(iid));
				extract_attr(tag, "class", icls, sizeof(icls));
				extract_attr(tag, "style", ist, sizeof(ist));
				extract_attr(tag, "onclick", oc, sizeof(oc));

				/* Void-tag CSS visibility check for <input> (just like <img>) */
				struct css_props inp_cp;
				memset(&inp_cp, 0, sizeof(inp_cp));
				match_css_rules(t, tname, icls, iid, sstack, sdepth, &inp_cp);
				if (ist[0]) parse_inline_css_ctx(t, ist, &inp_cp);
				bool inp_hidden = has_bool_attr(tag, "hidden") || inp_cp.hidden || inp_cp.vis_hidden ||
				                  is_a11y_hidden_class(icls, iid);

				int ii = t->ninputs++;
				struct html_input *inp = &t->inputs[ii];
				memset(inp, 0, sizeof(*inp));
				inp->form_idx = ps.cur_form;
				snprintf(inp->id, sizeof(inp->id), "%s", iid);
				snprintf(inp->name, sizeof(inp->name), "%s", name);
				decode_entities(oc, inp->onclick, sizeof(inp->onclick));
				decode_entities(val, inp->value, sizeof(inp->value));
				decode_entities(ph, inp->placeholder, sizeof(inp->placeholder));
				inp->checked = has_bool_attr(tag, "checked");

				if (strncasecmp_local(type, "hidden", 6) == 0 || inp_hidden) {
					inp->kind = INP_HIDDEN;
				} else if (strncasecmp_local(type, "submit", 6) == 0 ||
				           strncasecmp_local(type, "button", 6) == 0 ||
				           strncasecmp_local(type, "image", 5) == 0) {
					inp->kind = INP_SUBMIT;
					if (!inp->value[0]) snprintf(inp->value, sizeof(inp->value), "Submit");
				} else if (strncasecmp_local(type, "checkbox", 8) == 0) {
					inp->kind = INP_CHECKBOX;
				} else if (strncasecmp_local(type, "radio", 5) == 0) {
					inp->kind = INP_RADIO;
				} else if (strncasecmp_local(type, "password", 8) == 0) {
					inp->kind = INP_PASSWORD;
					if (!inp->placeholder[0]) snprintf(inp->placeholder, sizeof(inp->placeholder), "Password...");
				} else {
					inp->kind = INP_TEXT;
					if (!inp->placeholder[0]) snprintf(inp->placeholder, sizeof(inp->placeholder), "Search or enter text...");
				}

				if (inp->kind != INP_HIDDEN) {
					flush_text_run(t, &ps, acc, &alen, &last_sp);
					struct doc_node *nd = tab_push_node(t, NODE_INPUT);
					if (nd) {
						nd->input_idx = ii;
						nd->align = ps.align;
					}
				}
			} else if (strcmp(tname, "button") == 0 && !closing && t->ninputs < MAX_INPUTS) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				char btype[24], bid[32], boc[96], bval[64];
				btype[0] = 0; bid[0] = 0; boc[0] = 0; bval[0] = 0;
				extract_attr(tag, "type", btype, sizeof(btype));
				extract_attr(tag, "id", bid, sizeof(bid));
				extract_attr(tag, "onclick", boc, sizeof(boc));
				extract_attr(tag, "value", bval, sizeof(bval));

				int ii = t->ninputs++;
				struct html_input *inp = &t->inputs[ii];
				memset(inp, 0, sizeof(*inp));
				inp->form_idx = ps.cur_form;
				inp->kind = INP_SUBMIT;
				inp->flat_style = cur_cp.no_bg || cur_cp.no_border;
				if (cur_cp.has_fg) { inp->has_fg = true; inp->fg = cur_cp.fg; }
				else if (ps.style & ST_HAS_FG) { inp->has_fg = true; inp->fg = ps.fg; }
				if (cur_cp.has_bg && !cur_cp.no_bg) { inp->has_bg = true; inp->bg = cur_cp.bg; }
				if (bval[0]) decode_entities(bval, inp->value, sizeof(inp->value));
				else snprintf(inp->value, sizeof(inp->value), "Submit");
				snprintf(inp->id, sizeof(inp->id), "%s", bid);
				decode_entities(boc, inp->onclick, sizeof(inp->onclick));
				active_btn_input = ii;
				active_btn_submit = (ps.cur_form >= 0 && (!btype[0] || strncasecmp_local(btype, "submit", 6) == 0));
				btn_alen = 0;
				struct doc_node *nd = tab_push_node(t, NODE_INPUT);
				active_btn_node = nd ? (t->nnodes - 1) : -1;
				if (nd) {
					nd->input_idx = ii;
					nd->align = ps.align;
				}
			} else if (strcmp(tname, "picture") == 0) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				ps.in_picture = !closing;
				if (!closing) {
					/* A <picture> is one image: resolve it from its
					 * <source> candidates (or the inner <img>) in one go. */
					char pcand[URL_MAX];
					pcand[0] = 0;
					if (picture_candidate(html, len, j + 1, pcand, sizeof(pcand)) &&
					    pcand[0] && t->nimgs < MAX_IMAGES) {
						char sc[URL_MAX], resolved[URL_MAX];
						decode_entities(pcand, sc, sizeof(sc));
						if (strncasecmp_local(sc, "data:", 5) == 0)
							snprintf(resolved, sizeof(resolved), "%s", sc);
						else
							resolve_url(t->base_url, sc, resolved, sizeof(resolved));
						struct gfx_canvas *cv = (strncasecmp_local(resolved, "data:", 5) == 0 ||
						                         (time(NULL) - sub_start) < 8)
						                      ? fetch_image(a, resolved) : NULL;
						if (cv && (cv->width > 2 || cv->height > 2)) {
							int idx = t->nimgs++;
							t->imgs[idx] = cv;
							struct doc_node *nd = tab_push_node(t, NODE_IMG);
							if (nd) {
								nd->img_idx = idx;
								nd->link_idx = ps.cur_link;
								nd->align = (ps.align || cv->width >= 140) ? 1 : 0;
							}
						} else if (cv) {
							gfx_canvas_free(cv);
						}
					}
					/* Skip the whole element: its <img> is the fallback
					 * already considered above; never render it twice. */
					const char *close = strstr(html + j, "</picture");
					if (close) {
						const char *cgt = strchr(close, '>');
						i = cgt ? (size_t)(cgt - html) : j;
						ps.in_picture = false;
						continue;
					}
				}
			} else if (strcmp(tname, "source") == 0 && !closing) {
				/* <source> outside <picture> (video/audio): nothing to show. */
				i = j; continue;
			} else if (strcmp(tname, "img") == 0 && !closing) {
				flush_text_run(t, &ps, acc, &alen, &last_sp);
				char src[URL_MAX], alt[96], w_attr[16], h_attr[16];
				char icls[256], iid[64], ist[256];
				alt[0] = 0; w_attr[0] = 0; h_attr[0] = 0;
				icls[0] = 0; iid[0] = 0; ist[0] = 0;
				extract_attr(tag, "alt", alt, sizeof(alt));
				extract_attr(tag, "width", w_attr, sizeof(w_attr));
				extract_attr(tag, "height", h_attr, sizeof(h_attr));
				extract_attr(tag, "class", icls, sizeof(icls));
				extract_attr(tag, "id", iid, sizeof(iid));
				extract_attr(tag, "style", ist, sizeof(ist));

				/* Evaluate CSS rules & inline styles on <img> (void tag!) */
				struct css_props img_cp;
				memset(&img_cp, 0, sizeof(img_cp));
				match_css_rules(t, "img", icls, iid, sstack, sdepth, &img_cp);
				if (ist[0]) parse_inline_css_ctx(t, ist, &img_cp);
				if (img_cp.hidden || img_cp.vis_hidden || has_bool_attr(tag, "hidden")) {
					i = j; continue;
				}

				/* Skip 1x1 tracking/spacer GIFs */
				if ((strcmp(w_attr, "1") == 0 && strcmp(h_attr, "1") == 0) ||
				    (strcmp(w_attr, "0") == 0 || strcmp(h_attr, "0") == 0)) {
					i = j; continue;
				}
				/* Candidate priority: src, srcset, lazy data-src. */
				char cand[URL_MAX];
				cand[0] = 0;
				if (extract_attr(tag, "src", src, sizeof(src)) && src[0])
					snprintf(cand, sizeof(cand), "%s", src);
				if (!cand[0]) {
					char ss[URL_MAX];
					if (extract_attr(tag, "srcset", ss, sizeof(ss)) &&
					    srcset_first_url(ss, cand, sizeof(cand))) { }
				}
				if (!cand[0] &&
				    extract_attr(tag, "data-src", src, sizeof(src)) && src[0])
					snprintf(cand, sizeof(cand), "%s", src);
				if (!cand[0] &&
				    extract_attr(tag, "data-original", src, sizeof(src)) && src[0])
					snprintf(cand, sizeof(cand), "%s", src);
				if (cand[0] && t->nimgs < MAX_IMAGES) {
					char sc[URL_MAX], resolved[URL_MAX];
					decode_entities(cand, sc, sizeof(sc));
					if (strncasecmp_local(sc, "data:", 5) == 0)
						snprintf(resolved, sizeof(resolved), "%s", sc);
					else
						resolve_url(t->base_url, sc, resolved, sizeof(resolved));
					struct gfx_canvas *cv = (strncasecmp_local(resolved, "data:", 5) == 0 ||
					                         (time(NULL) - sub_start) < 8)
					                      ? fetch_image(a, resolved) : NULL;
					if (cv && (cv->width > 2 || cv->height > 2)) {
						/* Compute CSS / HTML target dimensions preserving aspect ratio */
						int tw = 0, th = 0;
						if (w_attr[0]) { int v = atoi(w_attr); if (v > 0 && v <= 2000) tw = v; }
						if (h_attr[0]) { int v = atoi(h_attr); if (v > 0 && v <= 2000) th = v; }
						if (img_cp.has_width && img_cp.width_unit == 0 && img_cp.width_val > 0) {
							tw = img_cp.width_val;
							if (!img_cp.has_height) th = 0;
						}
						if (img_cp.has_height && img_cp.height_unit == 0 && img_cp.height_val > 0) {
							th = img_cp.height_val;
							if (!img_cp.has_width) tw = 0;
						}
						if (tw > 0 && th == 0) th = (cv->height * tw + cv->width / 2) / cv->width;
						else if (th > 0 && tw == 0) tw = (cv->width * th + cv->height / 2) / cv->height;
						else if (tw == 0 && th == 0) { tw = cv->width; th = cv->height; }
						if (img_cp.has_max_w && img_cp.max_w_unit == 0 && img_cp.max_w_val > 0 && tw > img_cp.max_w_val) {
							th = (th * img_cp.max_w_val) / tw;
							tw = img_cp.max_w_val;
						}
						if (img_cp.has_max_h && img_cp.max_h_unit == 0 && img_cp.max_h_val > 0 && th > img_cp.max_h_val) {
							tw = (tw * img_cp.max_h_val) / th;
							th = img_cp.max_h_val;
						}
						if (tw < 4) tw = 4;
						if (th < 4) th = 4;

						int idx = t->nimgs++;
						t->imgs[idx] = cv;
						if (ps.in_cell && ps.cur_row && ps.cur_row->ncols > 0) {
							struct table_cell *cell = &ps.cur_row->cells[ps.cur_row->ncols - 1];
							if (cell->img_idx < 0) {
								cell->img_idx = idx;
								cell->img_w = (int16_t)tw;
								cell->img_h = (int16_t)th;
							}
						} else {
							struct doc_node *nd = tab_push_node(t, NODE_IMG);
							if (nd) {
								nd->img_idx = idx;
								nd->img_w = (int16_t)tw;
								nd->img_h = (int16_t)th;
								nd->link_idx = ps.cur_link;
								bool force_block = img_cp.has_display && !img_cp.is_inline_box && !img_cp.is_flex;
								nd->img_inline = in_flex_row || (!force_block && th <= 44 && tw <= 180);
								nd->align = nd->img_inline ? 0 : ((ps.align || tw >= 180) ? 1 : 0);
							}
						}
					} else {
						if (cv) gfx_canvas_free(cv);
						if (alt[0]) {
							char ac[96];
							decode_entities(alt, ac, sizeof(ac));
							struct doc_node *nd = tab_push_node(t, NODE_RUN);
							if (nd) {
								char ph[128];
								snprintf(ph, sizeof(ph), "[image: %s]", ac);
								nd->text = strdup(ph);
								nd->style = ST_BOLD | ST_UNDERLINE;
								nd->scale = 1;
								nd->align = ps.align;
								nd->link_idx = ps.cur_link;
							}
						}
					}
				}
			}
			i = j;
			continue;
		}

		if (ps.in_title) {
			if (ch >= 32 && ch < 127 && tlen + 1 < sizeof(title_raw)) title_raw[tlen++] = ch;
			continue;
		}
		if (ps.in_style) {
			if (style_acc && slen + 1 < CSS_CAP) style_acc[slen++] = ch;
			continue;
		}
		if (ps.in_script) {
			if (ps.capture_js && t->js_src && t->js_len + 1 < 32768) t->js_src[t->js_len++] = ch;
			continue;
		}
		if (ps.hide_depth > 0) continue;
		if (in_select && !in_selected_opt) continue;
		if (active_btn_input >= 0) {
			if (ch == '\r' || ch == '\n' || ch == '\t' || ch == ' ') {
				if (btn_alen > 0 && btn_acc[btn_alen - 1] != ' ' && btn_alen + 1 < sizeof(btn_acc))
					btn_acc[btn_alen++] = ' ';
			} else if (btn_alen + 1 < sizeof(btn_acc)) {
				btn_acc[btn_alen++] = ch;
			}
			continue;
		}

		if (ps.in_pre) {
			if (ch != '\r' && alen + 1 < sizeof(acc)) acc[alen++] = ch;
		} else if (ch == '\r' || ch == '\n' || ch == '\t' || ch == ' ') {
			if (!last_sp && alen + 1 < sizeof(acc)) {
				acc[alen++] = ' ';
				last_sp = true;
			}
		} else {
			if (alen + 1 < sizeof(acc)) {
				acc[alen++] = ch;
				last_sp = false;
			}
		}
		if (alen >= sizeof(acc) - 32) {
			flush_text_run(t, &ps, acc, &alen, &last_sp);
		}
	}
	flush_text_run(t, &ps, acc, &alen, &last_sp);
	while (sdepth > 0) {
		sdepth--;
		if (sstack[sdepth].pushed_box) tab_push_node(t, NODE_BOX_CLOSE);
	}

	if (tlen > 0) {
		title_raw[tlen] = 0;
		char tc[TITLE_MAX * 2];
		decode_entities(title_raw, tc, sizeof(tc));
		snprintf(t->title, TITLE_MAX, "%s", tc);
	}
	free(style_acc);

	if (t->js_src && t->js_len > 0) {
		t->js_src[t->js_len] = 0;
		tab_init_js(t);
		if (t->js) js_eval(t->js, t->js_src, t->js_len);
	}
}

/* --- Drawing Primitives --- */

static void draw_rounded_box_ex(struct gfx_canvas *c, struct gfx_rect r,
                                gfx_color fill, gfx_color fill2, bool has_bg, bool has_grad,
                                gfx_color border, bool has_border, int radius)
{
	if (r.w < 4 || r.h < 4) return;
	if (radius < 0) radius = 0;
	if (radius > r.h / 2) radius = r.h / 2;
	if (radius > r.w / 2) radius = r.w / 2;
	if (radius > 12) radius = 12;

	if (has_bg) {
		if (has_grad && GFX_A(fill) == 255 && GFX_A(fill2) == 255) {
			/* Smooth horizontal-ish/vertical gradient clipped inside rounded corners */
			int r0 = GFX_R(fill), g0 = GFX_G(fill), b0 = GFX_B(fill);
			int r1 = GFX_R(fill2), g1 = GFX_G(fill2), b1 = GFX_B(fill2);
			int denom = r.h > 1 ? (r.h - 1) : 1;
			for (int row = 0; row < r.h; row++) {
				int inset = 0;
				if (radius >= 2) {
					int dy = 0;
					if (row < radius) dy = radius - row;
					else if (row >= r.h - radius) dy = row - (r.h - 1 - radius);
					if (dy > 0) {
						/* integer circle inset: radius - floor(sqrt(r^2 - dy^2)) */
						int r2 = radius * radius - dy * dy;
						int dx = 0;
						while ((dx + 1) * (dx + 1) <= r2) dx++;
						inset = radius - dx;
					}
				}
				int rr = r0 + ((r1 - r0) * row) / denom;
				int gg = g0 + ((g1 - g0) * row) / denom;
				int bb = b0 + ((b1 - b0) * row) / denom;
				if (r.w - inset * 2 > 0)
					gfx_hline(c, r.x + inset, r.y + row, r.w - inset * 2, GFX_RGB(rr, gg, bb));
			}
		} else if (radius >= 2) {
			for (int row = 0; row < r.h; row++) {
				int inset = 0;
				int dy = 0;
				if (row < radius) dy = radius - row;
				else if (row >= r.h - radius) dy = row - (r.h - 1 - radius);
				if (dy > 0) {
					int r2 = radius * radius - dy * dy;
					int dx = 0;
					while ((dx + 1) * (dx + 1) <= r2) dx++;
					inset = radius - dx;
				}
				if (r.w - inset * 2 > 0)
					gfx_hline(c, r.x + inset, r.y + row, r.w - inset * 2, fill);
			}
		} else {
			gfx_fill(c, r, fill);
		}
	}
	if (has_border) {
		if (radius >= 2) {
			gfx_hline(c, r.x + radius, r.y, r.w - radius * 2, border);
			gfx_hline(c, r.x + radius, r.y + r.h - 1, r.w - radius * 2, border);
			gfx_vline(c, r.x, r.y + radius, r.h - radius * 2, border);
			gfx_vline(c, r.x + r.w - 1, r.y + radius, r.h - radius * 2, border);
			for (int dy = 1; dy <= radius; dy++) {
				int r2 = radius * radius - dy * dy;
				int dx = 0;
				while ((dx + 1) * (dx + 1) <= r2) dx++;
				int inset = radius - dx;
				gfx_pixel(c, r.x + inset, r.y + radius - dy, border);
				gfx_pixel(c, r.x + r.w - 1 - inset, r.y + radius - dy, border);
				gfx_pixel(c, r.x + inset, r.y + r.h - 1 - (radius - dy), border);
				gfx_pixel(c, r.x + r.w - 1 - inset, r.y + r.h - 1 - (radius - dy), border);
			}
		} else {
			gfx_outline(c, r, border);
		}
	}
}

static void draw_rounded_box(struct gfx_canvas *c, struct gfx_rect r, gfx_color fill, gfx_color border)
{
	draw_rounded_box_ex(c, r, fill, fill, true, false, border, true, 6);
}

static void draw_bold_text(struct gfx_canvas *c, int x, int y, const char *s, gfx_color col, int scale)
{
	if (scale >= 2) bf_draw(c, BF_H2, x, y, s, col);
	else bf_draw(c, BF_BODY_BOLD, x, y, s, col);
}

static void blit_scaled_canvas(struct gfx_canvas *dst, int dx, int dy, int dw, int dh,
                               const struct gfx_canvas *src)
{
	if (!src || dw <= 0 || dh <= 0 || src->width <= 0 || src->height <= 0) return;
	if (dw == src->width && dh == src->height) {
		gfx_blit_blend(dst, dx, dy, src, (struct gfx_rect){ 0, 0, src->width, src->height });
		return;
	}
	struct gfx_rect vis = gfx_intersect((struct gfx_rect){ dx, dy, dw, dh }, dst->clip);
	if (gfx_rect_empty(vis)) return;
	int sw = src->width, sh = src->height;
	for (int yy = vis.y; yy < vis.y + vis.h; yy++) {
		int dyi = yy - dy;
		int64_t y0n = (int64_t)dyi * sh * 256 / dh;
		int64_t y1n = (int64_t)(dyi + 1) * sh * 256 / dh;
		int sy0 = (int)(y0n / 256);
		int sy1 = (int)((y1n + 255) / 256);
		if (sy0 < 0) sy0 = 0;
		if (sy1 > sh) sy1 = sh;
		if (sy1 <= sy0) continue;
		for (int xx = vis.x; xx < vis.x + vis.w; xx++) {
			int dxi = xx - dx;
			int64_t x0n = (int64_t)dxi * sw * 256 / dw;
			int64_t x1n = (int64_t)(dxi + 1) * sw * 256 / dw;
			int sx0 = (int)(x0n / 256);
			int sx1 = (int)((x1n + 255) / 256);
			if (sx0 < 0) sx0 = 0;
			if (sx1 > sw) sx1 = sw;
			if (sx1 <= sx0) continue;
			int64_t sum_r = 0, sum_g = 0, sum_b = 0, sum_a = 0;
			for (int sy = sy0; sy < sy1; sy++) {
				int64_t yn0 = (int64_t)sy << 8;
				int64_t yn1 = yn0 + 256;
				int64_t wy = (y1n < yn1 ? y1n : yn1) - (y0n > yn0 ? y0n : yn0);
				if (wy <= 0) continue;
				const uint32_t *srow = src->pixels + (size_t)sy * sw;
				for (int sx = sx0; sx < sx1; sx++) {
					int64_t xn0 = (int64_t)sx << 8;
					int64_t xn1 = xn0 + 256;
					int64_t wx = (x1n < xn1 ? x1n : xn1) - (x0n > xn0 ? x0n : xn0);
					if (wx <= 0) continue;
					gfx_color px = srow[sx];
					uint32_t a = GFX_A(px);
					if (!a) continue;
					int64_t w = wy * wx;
					sum_a += w * a;
					sum_r += w * a * GFX_R(px);
					sum_g += w * a * GFX_G(px);
					sum_b += w * a * GFX_B(px);
				}
			}
			int64_t tot = (x1n - x0n) * (y1n - y0n);
			if (tot <= 0 || !sum_a) continue;
			int out_a = (int)((sum_a + tot / 2) / tot);
			if (out_a <= 0) continue;
			if (out_a > 255) out_a = 255;
			int64_t denom = tot * 255;
			int out_r = (int)((sum_r + denom / 2) / denom);
			int out_g = (int)((sum_g + denom / 2) / denom);
			int out_b = (int)((sum_b + denom / 2) / denom);
			gfx_pixel(dst, xx, yy,
			          GFX_RGBA(out_r > 255 ? 255 : out_r,
			                   out_g > 255 ? 255 : out_g,
			                   out_b > 255 ? 255 : out_b, (uint32_t)out_a));
		}
	}
}

/* Fast integer-only bilinear blitter for upscaling a sub-rectangle
 * (e.g. a 160x90 storyboard video frame inside an 800x450 JPEG sheet). */
static void blit_scaled_subrect(struct gfx_canvas *dst, int dx, int dy, int dw, int dh,
                                const struct gfx_canvas *src, int sx0, int sy0, int sw, int sh)
{
	if (!dst || !src || dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) return;
	if (sx0 < 0) sx0 = 0;
	if (sy0 < 0) sy0 = 0;
	if (sx0 + sw > src->width) sw = src->width - sx0;
	if (sy0 + sh > src->height) sh = src->height - sy0;
	if (sw <= 0 || sh <= 0) return;

	struct gfx_rect bounds = { 0, 0, dst->width, dst->height };
	struct gfx_rect clip = gfx_intersect(dst->clip, bounds);
	struct gfx_rect vis = gfx_intersect((struct gfx_rect){ dx, dy, dw, dh }, clip);
	if (gfx_rect_empty(vis)) return;

	int x_den = (dw > 1) ? (dw - 1) : 1;
	int y_den = (dh > 1) ? (dh - 1) : 1;
	int sw1 = (sw > 1) ? (sw - 1) : 0;
	int sh1 = (sh > 1) ? (sh - 1) : 0;

	int x0_lut[1024];
	int x1_lut[1024];
	uint8_t fx_lut[1024];
	int vw = vis.w;
	if (vw > 1024) vw = 1024;
	for (int i = 0; i < vw; i++) {
		int dxi = (vis.x + i) - dx;
		int sxfp = (dxi * sw1 * 256) / x_den;
		int xi = sx0 + (sxfp >> 8);
		int xj = (xi + 1 < sx0 + sw) ? (xi + 1) : xi;
		x0_lut[i] = xi;
		x1_lut[i] = xj;
		fx_lut[i] = (uint8_t)(sxfp & 255);
	}

	for (int yy = vis.y; yy < vis.y + vis.h; yy++) {
		int dyi = yy - dy;
		int syfp = (dyi * sh1 * 256) / y_den;
		int y0 = sy0 + (syfp >> 8);
		int y1 = (y0 + 1 < sy0 + sh) ? (y0 + 1) : y0;
		int fy = syfp & 255;
		const uint32_t *r0 = src->pixels + (size_t)y0 * src->width;
		const uint32_t *r1 = src->pixels + (size_t)y1 * src->width;
		uint32_t *drow = dst->pixels + (size_t)yy * dst->width + vis.x;
		for (int i = 0; i < vw; i++) {
			int xi = x0_lut[i], xj = x1_lut[i];
			int fx = fx_lut[i];
			uint32_t p00 = r0[xi], p10 = r0[xj];
			uint32_t p01 = r1[xi], p11 = r1[xj];

			int r00 = (int)GFX_R(p00), r10 = (int)GFX_R(p10);
			int r01 = (int)GFX_R(p01), r11 = (int)GFX_R(p11);
			int rt = r00 + (((r10 - r00) * fx) >> 8);
			int rb = r01 + (((r11 - r01) * fx) >> 8);
			int rr = rt + (((rb - rt) * fy) >> 8);

			int g00 = (int)GFX_G(p00), g10 = (int)GFX_G(p10);
			int g01 = (int)GFX_G(p01), g11 = (int)GFX_G(p11);
			int gt = g00 + (((g10 - g00) * fx) >> 8);
			int gb = g01 + (((g11 - g01) * fx) >> 8);
			int gg = gt + (((gb - gt) * fy) >> 8);

			int b00 = (int)GFX_B(p00), b10 = (int)GFX_B(p10);
			int b01 = (int)GFX_B(p01), b11 = (int)GFX_B(p11);
			int bt = b00 + (((b10 - b00) * fx) >> 8);
			int bb = b01 + (((b11 - b01) * fx) >> 8);
			int bl = bt + (((bb - bt) * fy) >> 8);

			drow[i] = GFX_RGB((uint32_t)rr, (uint32_t)gg, (uint32_t)bl);
		}
	}
}

static int add_hitbox(struct tab *t, struct gfx_rect r, enum hit_kind kind, int ref, const char *url)
{
	if (!t->hits) {
		t->hits = calloc(MAX_HITBOXES, sizeof(struct hitbox));
		if (!t->hits) return -1;
	}
	if (t->nhits >= MAX_HITBOXES) return -1;
	int idx = t->nhits++;
	struct hitbox *h = &t->hits[idx];
	h->r = r;
	h->kind = kind;
	h->ref = ref;
	if (url) snprintf(h->url, URL_MAX, "%s", url);
	else h->url[0] = 0;
	return idx;
}

static int pick_font_face(const struct doc_node *nd, int zoom_step)
{
	int fid = BF_BODY;
	uint8_t tier = nd->font_tier;
	if (tier == 0) {
		if (nd->scale >= 2) tier = 4;
		else if (nd->style & ST_DIM) tier = 1;
		else tier = 2;
	}
	if (zoom_step > 0 && tier < 4) tier++;
	if (tier <= 1) fid = BF_SMALL;
	else if (tier == 2) fid = (nd->style & ST_BOLD) ? BF_BODY_BOLD : BF_BODY;
	else if (tier == 3) fid = BF_H2;
	else fid = BF_H1;
	return fid;
}

static int draw_wrapped_simple(struct gfx_canvas *c, int x0, int y0, int max_w,
                               const char *s, gfx_color col, bool bold, int scroll_y, int ox, int oy)
{
	if (!s || !s[0] || max_w < 16) return y0;
	int fid = bold ? BF_BODY_BOLD : BF_BODY;
	int lh = bf_line_h(fid);
	int y = y0;
	const char *p = s;
	while (*p) {
		while (*p == ' ') p++;
		if (!*p) break;
		int take = 0, last_sp = -1, cur_w = 0;
		while (p[take] && p[take] != '\n' && take < 240) {
			int cw = bf_char_adv(fid, (unsigned char)p[take]);
			if (cur_w + cw > max_w && take > 0) break;
			if (p[take] == ' ') last_sp = take;
			cur_w += cw;
			take++;
		}
		if (p[take] && p[take] != '\n' && last_sp > 0) take = last_sp;
		if (take == 0) take = 1;
		char line[256];
		int cl = take < 255 ? take : 255;
		memcpy(line, p, (size_t)cl);
		line[cl] = 0;
		if (c) {
			int sy = oy + y - scroll_y;
			if (sy + lh >= oy && sy < oy + 1200)
				bf_draw(c, fid, ox + x0, sy, line, col);
		}
		y += lh;
		p += take;
		if (*p == '\n') p++;
	}
	return y;
}

static int draw_wrapped_lines(struct gfx_canvas *c, int x0, int y0, int max_w, int max_lines,
                              const char *s, int fid, gfx_color col, int scroll_y, int ox, int oy)
{
	if (!s || !s[0] || max_w < 16 || max_lines <= 0) return y0;
	int lh = bf_line_h(fid);
	int y = y0;
	int drawn = 0;
	const char *p = s;
	while (*p && drawn < max_lines) {
		while (*p == ' ') p++;
		if (!*p) break;
		if (*p == '\n') {
			p++;
			y += lh / 2;
			continue;
		}
		int take = 0, last_sp = -1, cur_w = 0;
		while (p[take] && p[take] != '\n' && take < 240) {
			int cw = bf_char_adv(fid, (unsigned char)p[take]);
			if (cur_w + cw > max_w && take > 0) break;
			if (p[take] == ' ') last_sp = take;
			cur_w += cw;
			take++;
		}
		bool more_after = (p[take] != 0 && p[take] != '\n');
		if (more_after && last_sp > 0 && drawn + 1 < max_lines) take = last_sp;
		if (take == 0) take = 1;
		char line[256];
		int cl = take < 252 ? take : 252;
		memcpy(line, p, (size_t)cl);
		line[cl] = 0;
		if (drawn + 1 == max_lines && (p[take] != 0)) {
			while (cl > 3 && bf_text_w(fid, line) + bf_text_w(fid, "...") > max_w) {
				line[--cl] = 0;
			}
			memcpy(line + cl, "...", 4);
		}
		if (c) {
			int sy = oy + y - scroll_y;
			if (sy + lh >= oy && sy < oy + 1200)
				bf_draw(c, fid, ox + x0, sy, line, col);
		}
		y += lh;
		drawn++;
		p += take;
		if (*p == '\n') p++;
	}
	return y;
}

static int draw_wrapped_mono(struct gfx_canvas *c, int x0, int y0, int max_w,
                             const char *s, gfx_color col, int scroll_y, int ox, int oy)
{
	if (!s || !s[0] || max_w < 14) return y0;
	int cw = GFX_CELL_W;
	int ch = GFX_CELL_H + 4;
	int max_chars = max_w / cw;
	if (max_chars < 4) max_chars = 4;
	int y = y0;
	const char *p = s;
	while (*p) {
		int take = 0;
		while (p[take] && p[take] != '\n' && take < max_chars) take++;
		char line[256];
		int cl = take < 255 ? take : 255;
		memcpy(line, p, (size_t)cl);
		line[cl] = 0;
		if (c) {
			int sy = oy + y - scroll_y;
			if (sy + ch >= oy && sy < oy + 1200) gfx_text(c, ox + x0, sy, line, col, 1);
		}
		y += ch;
		p += take;
		if (*p == '\n') p++;
	}
	return y;
}

/* --- BabraiBrowser Start Page (matching babraibrowser_src/src/main/start-page.js) --- */

static void paint_start_page(struct app *a, struct tab *t, struct gfx_canvas *c, struct gfx_rect vr)
{
	int vw = vr.w - SCROLLBAR_W;
	int ox = vr.x, oy = vr.y;
	int sy = t->scroll_y;
	t->nhits = 0;

	/* --bg: #f6f7fb, --card: #fff, --ink: #1e293b, --sub: #65748b, --line: #e4e8f0, --accent: #6155d8 */
	gfx_fill(c, (struct gfx_rect){ ox, oy, vw, vr.h }, GFX_RGB(246, 247, 251));

	int mx = 36;
	int cw = vw - mx * 2;
	if (cw > 660) { cw = 660; mx = (vw - cw) / 2; }
	int y = 26;

	/* Header: Babrai purple mark + "Welcome to Babrai" */
	gfx_fill_circle(c, ox + mx + 16, oy + y + 16 - sy, 15, GFX_RGB(97, 85, 216));
	gfx_fill_circle(c, ox + mx + 16, oy + y + 16 - sy, 8, GFX_RGB(139, 92, 246));
	bf_draw(c, BF_BODY_BOLD, ox + mx + 11, oy + y + 6 - sy, "B", GFX_RGB(255, 255, 255));
	bf_draw(c, BF_H1, ox + mx + 40, oy + y - 4 - sy, "Welcome to Babrai", GFX_RGB(30, 41, 59));
	y += 40;
	bf_draw(c, BF_BODY, ox + mx, oy + y - sy,
	        "Your browser, your choices. No browser analytics, no account needed.",
	        GFX_RGB(101, 116, 139));
	y += 28;

	/* Search card (.search) */
	struct gfx_rect sbox = { mx, y, cw, 44 };
	int shit = add_hitbox(t, sbox, HIT_FOCUS_URL, 0, NULL);
	gfx_fill(c, (struct gfx_rect){ ox + sbox.x + 2, oy + sbox.y + 3 - sy, sbox.w, sbox.h },
	         GFX_RGBA(15, 23, 42, 18));
	draw_rounded_box(c, (struct gfx_rect){ ox + sbox.x, oy + sbox.y - sy, sbox.w, sbox.h },
	                 GFX_RGB(255, 255, 255),
	                 (shit == a->hover_hit) ? GFX_RGB(97, 85, 216) : GFX_RGB(228, 232, 240));
	char ph[80];
	snprintf(ph, sizeof(ph), "Search with %s or enter a website (e.g. zyg.babrai)",
	         SEARCH_PRESETS[a->search_idx].label);
	bf_draw(c, BF_BODY, ox + sbox.x + 14, oy + sbox.y + 12 - sy, ph, GFX_RGB(101, 116, 139));

	struct gfx_rect sbtn = { mx + cw - 78, y + 6, 70, 32 };
	draw_rounded_box(c, (struct gfx_rect){ ox + sbtn.x, oy + sbtn.y - sy, sbtn.w, sbtn.h },
	                 (shit == a->hover_hit) ? GFX_RGB(124, 58, 237) : GFX_RGB(97, 85, 216),
	                 GFX_RGB(97, 85, 216));
	bf_draw(c, BF_BODY_BOLD, ox + sbtn.x + 16, oy + sbtn.y + 6 - sy, "Go ->", GFX_RGB(255, 255, 255));
	y += 62;

	/* Section 1: Your bookmarks */
	bf_draw(c, BF_BODY_BOLD, ox + mx, oy + y - sy, "Your bookmarks", GFX_RGB(30, 41, 59));
	y += 26;
	int cols = (cw >= 520) ? 3 : 2;
	int gap = 12;
	int card_w = (cw - gap * (cols - 1)) / cols;
	int card_h = 58;
	for (int i = 0; i < a->nmarks && i < 6; i++) {
		int col = i % cols;
		int row = i / cols;
		struct gfx_rect cr = { mx + col * (card_w + gap), y + row * (card_h + gap), card_w, card_h };
		int ch = add_hitbox(t, cr, HIT_URL, 0, a->marks[i].url);
		bool hot = (ch == a->hover_hit);
		draw_rounded_box(c, (struct gfx_rect){ ox + cr.x, oy + cr.y - sy, cr.w, cr.h },
		                 GFX_RGB(255, 255, 255),
		                 hot ? GFX_RGB(97, 85, 216) : GFX_RGB(228, 232, 240));
		gfx_fill_circle(c, ox + cr.x + 22, oy + cr.y + 29 - sy, 13, a->marks[i].color);
		char gl[2] = { a->marks[i].glyph, 0 };
		int gw = bf_text_w(BF_BODY_BOLD, gl);
		bf_draw(c, BF_BODY_BOLD, ox + cr.x + 22 - gw / 2, oy + cr.y + 19 - sy, gl, GFX_RGB(255, 255, 255));
		char tt[22];
		snprintf(tt, sizeof(tt), "%.20s", a->marks[i].title);
		bf_draw(c, BF_BODY_BOLD, ox + cr.x + 44, oy + cr.y + 9 - sy, tt, GFX_RGB(30, 41, 59));
		char host[24];
		if (!extract_host(a->marks[i].url, host, sizeof(host))) snprintf(host, sizeof(host), "%s", a->marks[i].url);
		if (strlen(host) > 22) host[22] = 0;
		bf_draw(c, BF_SMALL, ox + cr.x + 44, oy + cr.y + 31 - sy, host, GFX_RGB(101, 116, 139));
	}
	int b_rows = (a->nmarks > 6 ? 6 : a->nmarks);
	b_rows = (b_rows + cols - 1) / cols;
	y += b_rows * (card_h + gap) + 12;

	/* Section 2: Recent pages (this session only, RAM-only) */
	bf_draw(c, BF_BODY_BOLD, ox + mx, oy + y - sy, "Recent pages (this session only)", GFX_RGB(30, 41, 59));
	y += 26;
	if (a->nrecent == 0) {
		bf_draw(c, BF_BODY, ox + mx, oy + y - sy,
		        "Your recently visited pages show here until the browser closes.",
		        GFX_RGB(101, 116, 139));
		y += 28;
	} else {
		int show = a->nrecent > 3 ? 3 : a->nrecent;
		for (int i = 0; i < show; i++) {
			struct gfx_rect cr = { mx + i * (card_w + gap), y, card_w, 52 };
			int ch = add_hitbox(t, cr, HIT_URL, 0, a->recent[i].url);
			bool hot = (ch == a->hover_hit);
			draw_rounded_box(c, (struct gfx_rect){ ox + cr.x, oy + cr.y - sy, cr.w, cr.h },
			                 GFX_RGB(255, 255, 255),
			                 hot ? GFX_RGB(97, 85, 216) : GFX_RGB(228, 232, 240));
			char tt[26];
			snprintf(tt, sizeof(tt), "%.22s", a->recent[i].title[0] ? a->recent[i].title : a->recent[i].url);
			bf_draw(c, BF_BODY_BOLD, ox + cr.x + 12, oy + cr.y + 7 - sy, tt, GFX_RGB(30, 41, 59));
			char host[26];
			if (!extract_host(a->recent[i].url, host, sizeof(host))) snprintf(host, sizeof(host), "%s", a->recent[i].url);
			if (strlen(host) > 24) host[24] = 0;
			bf_draw(c, BF_SMALL, ox + cr.x + 12, oy + cr.y + 29 - sy, host, GFX_RGB(101, 116, 139));
		}
		y += 64;
	}

	/* Footer quick links matching start-page.js (.links) */
	y += 4;
	static const struct { const char *lbl; const char *url; } LINKS[4] = {
		{ "Settings", "babrai://settings" },
		{ "Privacy & diagnostics", "babrai://about" },
		{ "Downloads", "babrai://downloads" },
		{ "DuckDuckGo", "https://html.duckduckgo.com/html/" },
	};
	int lx = mx;
	for (int i = 0; i < 4; i++) {
		int lw = bf_text_w(BF_BODY, LINKS[i].lbl) + 24;
		struct gfx_rect lr = { lx, y, lw, 32 };
		int lhit = add_hitbox(t, lr, HIT_URL, 0, LINKS[i].url);
		draw_rounded_box(c, (struct gfx_rect){ ox + lr.x, oy + lr.y - sy, lr.w, lr.h },
		                 GFX_RGB(255, 255, 255),
		                 (lhit == a->hover_hit) ? GFX_RGB(97, 85, 216) : GFX_RGB(228, 232, 240));
		bf_draw(c, BF_BODY, ox + lr.x + 12, oy + lr.y + 6 - sy, LINKS[i].lbl, GFX_RGB(30, 41, 59));
		lx += lw + 10;
	}
	y += 46;
	bf_draw(c, BF_SMALL, ox + mx, oy + y - sy,
	        "Ctrl+T tab  |  Ctrl+W close  |  Ctrl+L URL  |  Ctrl+F find  |  Ctrl+D bookmark  |  Ctrl+K DevTools",
	        GFX_RGB(148, 163, 184));
	t->content_h = y + 32;
}

/* --- BabraiBrowser Settings Page (matching babraibrowser_src/src/main/internal-pages.js) --- */

static void paint_settings_page(struct app *a, struct tab *t, struct gfx_canvas *c, struct gfx_rect vr)
{
	int vw = vr.w - SCROLLBAR_W;
	int ox = vr.x, oy = vr.y;
	int sy = t->scroll_y;
	t->nhits = 0;

	/* --surface: #dee1e6, --surface-3: #ffffff, --border: #cdd0d4 */
	gfx_fill(c, (struct gfx_rect){ ox, oy, vw, vr.h }, GFX_RGB(222, 225, 230));

	int mx = 32;
	int cw = vw - mx * 2;
	if (cw > 660) { cw = 660; mx = (vw - cw) / 2; }
	int y = 20;

	bf_draw(c, BF_H2, ox + mx, oy + y - sy, "BabraiBrowser Settings", GFX_RGB(32, 33, 36));
	y += 32;
	bf_draw(c, BF_BODY, ox + mx, oy + y - sy,
	        "No telemetry, analytics, accounts, sync, or background calls to Google.",
	        GFX_RGB(95, 99, 104));
	y += 26;

	/* Card 1: Search Engine Presets */
	draw_rounded_box(c, (struct gfx_rect){ ox + mx, oy + y - sy, cw, 82 },
	                 GFX_RGB(255, 255, 255), GFX_RGB(205, 208, 212));
	bf_draw(c, BF_BODY_BOLD, ox + mx + 16, oy + y + 10 - sy, "Search engine", GFX_RGB(32, 33, 36));
	int bx = mx + 16;
	for (int i = 0; i < 4; i++) {
		int bw = bf_text_w(BF_BODY_BOLD, SEARCH_PRESETS[i].label) + 24;
		struct gfx_rect pr = { bx, y + 38, bw, 30 };
		int phit = add_hitbox(t, pr, HIT_SET_SEARCH, i, NULL);
		bool act = (a->search_idx == i);
		draw_rounded_box(c, (struct gfx_rect){ ox + pr.x, oy + pr.y - sy, pr.w, pr.h },
		                 act ? GFX_RGB(97, 85, 216) : GFX_RGB(241, 243, 244),
		                 (phit == a->hover_hit || act) ? GFX_RGB(97, 85, 216) : GFX_RGB(205, 208, 212));
		bf_draw(c, BF_BODY_BOLD, ox + pr.x + 12, oy + pr.y + 5 - sy, SEARCH_PRESETS[i].label,
		        act ? GFX_RGB(255, 255, 255) : GFX_RGB(32, 33, 36));
		bx += bw + 10;
	}
	y += 94;

	/* Card 2: Private DNS Routing (.babrai / .maneki) */
	draw_rounded_box(c, (struct gfx_rect){ ox + mx, oy + y - sy, cw, 86 },
	                 GFX_RGB(255, 255, 255), GFX_RGB(205, 208, 212));
	bf_draw(c, BF_BODY_BOLD, ox + mx + 16, oy + y + 10 - sy, "Private DNS Routing (.babrai / .maneki DoH)", GFX_RGB(32, 33, 36));
	bf_draw(c, BF_BODY, ox + mx + 16, oy + y + 34 - sy,
	        ".babrai -> ZygDNS (dns.zyghosting.online / 64.247.176.250)", GFX_RGB(124, 79, 224));
	bf_draw(c, BF_BODY, ox + mx + 16, oy + y + 56 - sy,
	        ".maneki -> Manikineko (doh.babrai.com:8443 / 81.169.237.72)", GFX_RGB(124, 79, 224));
	y += 98;

	/* Card 3: Tracker Protection + Browsing Data */
	draw_rounded_box(c, (struct gfx_rect){ ox + mx, oy + y - sy, cw, 114 },
	                 GFX_RGB(255, 255, 255), GFX_RGB(205, 208, 212));
	bf_draw(c, BF_BODY_BOLD, ox + mx + 16, oy + y + 10 - sy, "Privacy & Security", GFX_RGB(32, 33, 36));
	char sdesc[96];
	snprintf(sdesc, sizeof(sdesc), "Common tracker protection (20 domains) -- blocked: %d", a->blocked_count);
	bf_draw(c, BF_BODY, ox + mx + 16, oy + y + 34 - sy, sdesc, GFX_RGB(95, 99, 104));
	struct gfx_rect tbtn = { mx + cw - 112, y + 14, 96, 30 };
	int thit = add_hitbox(t, tbtn, HIT_TOGGLE_SHIELD, 0, NULL);
	draw_rounded_box(c, (struct gfx_rect){ ox + tbtn.x, oy + tbtn.y - sy, tbtn.w, tbtn.h },
	                 a->shield_on ? GFX_RGB(30, 142, 62) : GFX_RGB(217, 48, 37),
	                 (thit == a->hover_hit) ? GFX_RGB(32, 33, 36) : GFX_RGB(205, 208, 212));
	const char *tlbl = a->shield_on ? "ENABLED" : "OFF";
	int tlw = bf_text_w(BF_BODY_BOLD, tlbl);
	bf_draw(c, BF_BODY_BOLD, ox + tbtn.x + (tbtn.w - tlw) / 2, oy + tbtn.y + 5 - sy,
	        tlbl, GFX_RGB(255, 255, 255));

	struct gfx_rect cbtn = { mx + 16, y + 68, 174, 30 };
	int chit = add_hitbox(t, cbtn, HIT_CLEAR_DATA, 0, NULL);
	draw_rounded_box(c, (struct gfx_rect){ ox + cbtn.x, oy + cbtn.y - sy, cbtn.w, cbtn.h },
	                 GFX_RGB(241, 243, 244),
	                 (chit == a->hover_hit) ? GFX_RGB(217, 48, 37) : GFX_RGB(205, 208, 212));
	bf_draw(c, BF_BODY_BOLD, ox + cbtn.x + 14, oy + cbtn.y + 5 - sy, "Clear browsing data", GFX_RGB(32, 33, 36));
	if (a->clear_msg[0]) {
		bf_draw(c, BF_BODY, ox + mx + 202, oy + y + 73 - sy, a->clear_msg, GFX_RGB(30, 142, 62));
	}
	y += 128;

	/* Footer buttons */
	struct gfx_rect hbtn = { mx, y, 134, 32 };
	int hhit = add_hitbox(t, hbtn, HIT_URL, 0, "babrai://start");
	draw_rounded_box(c, (struct gfx_rect){ ox + hbtn.x, oy + hbtn.y - sy, hbtn.w, hbtn.h },
	                 (hhit == a->hover_hit) ? GFX_RGB(124, 58, 237) : GFX_RGB(97, 85, 216),
	                 GFX_RGB(97, 85, 216));
	bf_draw(c, BF_BODY_BOLD, ox + hbtn.x + 16, oy + hbtn.y + 6 - sy, "New Tab Page", GFX_RGB(255, 255, 255));

	struct gfx_rect abtn = { mx + 146, y, 178, 32 };
	int ahit = add_hitbox(t, abtn, HIT_URL, 0, "babrai://about");
	draw_rounded_box(c, (struct gfx_rect){ ox + abtn.x, oy + abtn.y - sy, abtn.w, abtn.h },
	                 GFX_RGB(255, 255, 255),
	                 (ahit == a->hover_hit) ? GFX_RGB(97, 85, 216) : GFX_RGB(205, 208, 212));
	bf_draw(c, BF_BODY_BOLD, ox + abtn.x + 14, oy + abtn.y + 6 - sy, "About BabraiBrowser", GFX_RGB(32, 33, 36));

	t->content_h = y + 56;
}

/* --- Error Page --- */

static void paint_error_page(struct app *a, struct tab *t, struct gfx_canvas *c, struct gfx_rect vr)
{
	int vw = vr.w - SCROLLBAR_W;
	int ox = vr.x, oy = vr.y;
	int sy = t->scroll_y;
	t->nhits = 0;

	gfx_fill(c, (struct gfx_rect){ ox, oy, vw, vr.h }, GFX_RGB(248, 250, 252));
	int cw = vw - 80;
	if (cw > 540) cw = 540;
	int mx = (vw - cw) / 2;
	int y = 48;

	draw_rounded_box(c, (struct gfx_rect){ ox + mx, oy + y - sy, cw, 180 },
	                 GFX_RGB(255, 255, 255), GFX_RGB(203, 213, 225));
	gfx_fill_circle(c, ox + mx + 34, oy + y + 36 - sy, 18, GFX_RGB(239, 68, 68));
	draw_bold_text(c, ox + mx + 30, oy + y + 29 - sy, "!", GFX_RGB(255, 255, 255), 1);
	draw_bold_text(c, ox + mx + 64, oy + y + 28 - sy, t->err_title, GFX_RGB(15, 23, 42), 1);
	draw_wrapped_simple(c, mx + 24, y + 72, cw - 48, t->err_detail, GFX_RGB(71, 85, 105), false, sy, ox, oy);

	struct gfx_rect hbtn = { mx + 24, y + 132, 130, 30 };
	int hhit = add_hitbox(t, hbtn, HIT_URL, 0, "babrai://start");
	draw_rounded_box(c, (struct gfx_rect){ ox + hbtn.x, oy + hbtn.y - sy, hbtn.w, hbtn.h },
	                 (hhit == a->hover_hit) ? GFX_RGB(37, 99, 235) : GFX_RGB(2, 132, 199),
	                 GFX_RGB(56, 189, 248));
	draw_bold_text(c, ox + hbtn.x + 22, oy + hbtn.y + 8 - sy, "Start Page", GFX_RGB(255, 255, 255), 1);
	t->content_h = y + 220;
}

/* --- Full HTML5 Inline Flow + Block + Table + Form Renderer --- */

static void paint_web_page_pass(struct app *a, struct tab *t, struct gfx_canvas *c, struct gfx_rect vr, int pass)
{
	int vw = vr.w - SCROLLBAR_W;
	int ox = vr.x, oy = vr.y;
	int sy = t->scroll_y;
	if (c) {
		t->nhits = 0;
		a->find_matches = 0;
		gfx_fill(c, (struct gfx_rect){ ox, oy, vw, vr.h }, t->page_bg);
		gfx_hline(c, ox, oy, vw, GFX_RGB(203, 213, 225));
		gfx_hline(c, ox, oy + 1, vw, GFX_RGBA(148, 163, 184, 80));
	}

	int base_pad = 12;
	int base_w = vw - base_pad * 2;
	if (base_w < 140) base_w = 140;

	struct box_frame {
		int old_pad, old_max_w;
		int bx, by, bw, pad_x, pad_y, margin_bot;
		int box_idx;
		gfx_color old_bg;
		bool is_flex_row;
		bool flex_shrink;
		bool in_parent_flex;
		bool has_visible;
		int max_content_x;
		int flex_y0, flex_x0, flex_x, flex_max_h, flex_gap, flex_slot_w;
		int flex_cols, flex_col;
	};
	struct box_frame bstack[24];
	int bdepth = 0;
	int pad = base_pad;
	int max_w = base_w;
	gfx_color cur_bg = t->page_bg;

	int cur_x = pad;
	int cur_y = 10;
	int line_h = 0;
	int blank_run = 0;
	bool line_sp = false;
	int rfloat_w = 0, rfloat_end_y = 0;

	for (int i = 0; i < t->nnodes; i++) {
		struct doc_node *nd = &t->nodes[i];
		if (nd->hidden) continue;
		if (rfloat_w > 0 && cur_y >= rfloat_end_y) rfloat_w = 0;
		int ind_px = nd->indent * 20;
		int left = pad + ind_px;
		int eff_max_w = max_w;
		if (rfloat_w > 0 && cur_y < rfloat_end_y && eff_max_w - rfloat_w >= 240 &&
		    (nd->kind == NODE_RUN || nd->kind == NODE_HR || nd->kind == NODE_QUOTE ||
		     nd->kind == NODE_PRE || nd->kind == NODE_LI_MARKER)) {
			eff_max_w -= rfloat_w;
		}
		int avail_w = eff_max_w - ind_px;
		if (avail_w < 80) avail_w = 80;

		if (nd->kind == NODE_BOX_OPEN && nd->box_idx >= 0 && nd->box_idx < t->nboxes && t->boxes) {
			struct css_box *bx = &t->boxes[nd->box_idx];
			if (bx->hidden || ((c || pass > 0) && !bx->has_content && bx->measured_h == 0)) {
				int d = 1;
				while (i + 1 < t->nnodes && d > 0) {
					i++;
					if (t->nodes[i].kind == NODE_BOX_OPEN) d++;
					else if (t->nodes[i].kind == NODE_BOX_CLOSE) d--;
				}
				continue;
			}
			bool in_flex = (bdepth > 0 && bstack[bdepth - 1].is_flex_row);
			int bw, x0, by;
			if (in_flex) {
				struct box_frame *pf = &bstack[bdepth - 1];
				if (cur_x > pf->flex_x) {
					pf->flex_x = cur_x + (pf->flex_gap ? pf->flex_gap : 8);
					if (line_h > pf->flex_max_h) pf->flex_max_h = line_h;
				}
				line_h = 0;
				line_sp = false;
				bw = pf->flex_slot_w;
				if (!c && (pass == 0 || (pass == 1 && bx->has_flex_children)) &&
				    pf->flex_cols == 0 && !bx->has_width) {
					/* Pass 0 (leaves) and Pass 1 (nested flex containers): measure natural unwrapped width */
					bw = max_w;
				} else if (pf->flex_cols == 0 && bx->measured_w > 0 && !bx->has_width) {
					if (pf->flex_shrink || bx->measured_w < pf->flex_slot_w) {
						bw = bx->measured_w;
						if (bw < 16) bw = 16;
						if (bw > max_w) bw = max_w;
					}
				}
				if (bx->has_width && pf->flex_cols == 0) {
					int wv = bx->width_unit ? (max_w * bx->width_val) / 100 : bx->width_val;
					if (wv > 24 && wv <= max_w) bw = wv;
				}
				if (bx->has_max_w && pf->flex_cols == 0) {
					int mw = bx->max_w_unit ? (max_w * bx->max_w_val) / 100 : bx->max_w_val;
					if (mw > 24 && mw < bw) bw = mw;
				}
				/* Wrap onto next row for CSS Grid or overflowing Flex rows */
				if ((pf->flex_cols > 0 && pf->flex_col >= pf->flex_cols) ||
				    (pf->flex_x > pf->flex_x0 && pf->flex_x + bw > pf->flex_x0 + max_w + 6)) {
					pf->flex_y0 += (pf->flex_max_h > 0 ? pf->flex_max_h : 0) + pf->flex_gap;
					pf->flex_x = pf->flex_x0;
					pf->flex_max_h = 0;
					pf->flex_col = 0;
				}
				x0 = pf->flex_x;
				by = pf->flex_y0;
				cur_y = by;
			} else {
				if (line_h > 0) { cur_y += line_h + 4; line_h = 0; }
				line_sp = false;
				cur_y += bx->margin_top;
				bw = max_w;
				if (bx->has_width) {
					int wv = bx->width_unit ? (vw * bx->width_val) / 100 : bx->width_val;
					if (wv > 80 && wv < bw) bw = wv;
				}
				if (bx->has_max_w) {
					int mw = bx->max_w_unit ? (vw * bx->max_w_val) / 100 : bx->max_w_val;
					if (mw > 80 && mw < bw) bw = mw;
				}
				x0 = bx->has_margin_auto ? (pad + (max_w - bw) / 2) : pad;
				by = cur_y;
			}
			if (c && bx->measured_h > 0 && (bx->has_bg || bx->has_border || bx->has_border_bot || bx->has_shadow)) {
				struct gfx_rect br = { ox + x0, oy + by - sy, bw, bx->measured_h };
				if (br.y + br.h >= oy && br.y < oy + vr.h) {
					if (bx->has_shadow) {
						gfx_fill(c, (struct gfx_rect){ br.x + 2, br.y + 3, br.w, br.h },
						         GFX_RGBA(15, 23, 42, 24));
					}
					if (bx->has_bg || bx->has_border) {
						draw_rounded_box_ex(c, br, bx->bg, bx->bg2, bx->has_bg, bx->has_grad,
						                    bx->border_col, bx->has_border, bx->radius_px);
					}
					if (bx->has_border_bot) {
						gfx_hline(c, br.x, br.y + br.h - 1, br.w, bx->border_col);
					}
				}
			}
			if (bdepth < 24) {
				struct box_frame *bf = &bstack[bdepth];
				memset(bf, 0, sizeof(*bf));
				bf->old_pad = pad;
				bf->old_max_w = max_w;
				bf->bx = x0;
				bf->by = by;
				bf->bw = bw;
				bf->pad_x = bx->pad_x ? bx->pad_x : bx->pad_px;
				bf->pad_y = bx->pad_y ? bx->pad_y : bx->pad_px;
				bf->margin_bot = bx->margin_bot;
				bf->box_idx = nd->box_idx;
				bf->old_bg = cur_bg;
				bf->in_parent_flex = in_flex;
				bf->max_content_x = x0 + bf->pad_x;

				pad = x0 + bf->pad_x;
				max_w = bw - bf->pad_x * 2;
				if (max_w < 40) max_w = 40;
				if (bx->has_bg) {
					cur_bg = (GFX_A(bx->bg) < 250) ? gfx_blend(bx->bg, cur_bg) : bx->bg;
				}

				if (bx->is_grid || (bx->is_flex && bx->flex_dir == 0)) {
					int nch = 0, depth = 0, explicit_sum = 0, explicit_n = 0;
					int nat_sum = 0, nat_n = 0, max_nat = 0;
					bool has_bare_inline = false;
					for (int k = i + 1; k < t->nnodes; k++) {
						if (t->nodes[k].kind == NODE_BOX_OPEN) {
							if (depth == 0) {
								int cbi = t->nodes[k].box_idx;
								bool skip_ch = (cbi >= 0 && cbi < t->nboxes &&
								                (t->boxes[cbi].hidden ||
								                 ((c || pass > 0) && !t->boxes[cbi].has_content && t->boxes[cbi].measured_h == 0)));
								if (!skip_ch) {
									nch++;
									if (cbi >= 0 && cbi < t->nboxes) {
										if (t->boxes[cbi].has_width) {
											int wv = t->boxes[cbi].width_unit
											       ? (max_w * t->boxes[cbi].width_val) / 100
											       : t->boxes[cbi].width_val;
											if (wv > 24 && wv <= max_w) {
												explicit_sum += wv; explicit_n++;
												nat_sum += wv; nat_n++;
												if (wv > max_nat) max_nat = wv;
											}
										} else if (t->boxes[cbi].measured_w > 0) {
											int mw = t->boxes[cbi].measured_w;
											if (mw > max_w) mw = max_w;
											nat_sum += mw; nat_n++;
											if (mw > max_nat) max_nat = mw;
										}
									}
								}
							}
							depth++;
						} else if (t->nodes[k].kind == NODE_BOX_CLOSE) {
							if (depth == 0) break;
							depth--;
						} else if (depth == 0 && (t->nodes[k].kind == NODE_RUN || t->nodes[k].kind == NODE_IMG ||
						                          t->nodes[k].kind == NODE_INPUT)) {
							has_bare_inline = true;
						}
					}
					if ((bx->is_grid && nch >= 2 && !has_bare_inline) ||
					    (!bx->is_grid && (nch >= 2 || (nch >= 1 && has_bare_inline)))) {
						int gap = bx->gap_px ? bx->gap_px : 10;
						int cols = 0;
						int slot_w = max_w;
						int start_x = pad;
						bool shrink = false;
						if (bx->is_grid) {
							cols = bx->grid_cols ? bx->grid_cols : 2;
							if (cols > nch) cols = nch;
							if (cols > 3 && max_w < 540) cols = 2;
							if (cols < 1) cols = 1;
							slot_w = (max_w - gap * (cols - 1)) / cols;
							if (slot_w < 100) { cols = 1; slot_w = max_w; }
						} else if (has_bare_inline) {
							/* Mixed inline + box flex row (e.g. logo img + stacked wordmark box) */
							shrink = true;
							slot_w = max_w;
						} else if (pass > 0 && nat_n == nch && nat_sum > 0 &&
						           (nat_sum + gap * (nch - 1) <= max_w ||
						            nat_sum + 6 * (nch - 1) <= max_w ||
						            max_nat < (max_w * 55) / 100)) {
							/* Shrink-to-fit flex row: fits on one line (tightening gap if needed) or wraps cleanly */
							shrink = true;
							if (nch > 1 && nat_sum + gap * (nch - 1) > max_w && nat_sum + 6 * (nch - 1) <= max_w) {
								gap = (max_w - nat_sum) / (nch - 1);
								if (gap < 6) gap = 6;
							}
							int total_w = nat_sum + gap * (nch - 1);
							if (total_w < max_w) {
								if (bx->justify == 1) start_x = pad + (max_w - total_w) / 2;
								else if (bx->justify == 2) start_x = pad + (max_w - total_w);
								else if (bx->justify == 3 && nch > 1)
									gap += (max_w - total_w) / (nch - 1);
							}
						} else {
							int use_n = nch;
							if (use_n > 4) use_n = 4;
							int total_gap = gap * (use_n - 1);
							/* Keep small flex items (e.g. brand logo, login button) at their natural width
							 * and give reclaimed horizontal space to wider siblings (e.g. nav menu). */
							int small_sum = explicit_sum, small_n = explicit_n;
							int eq_w = (max_w - total_gap) / use_n;
							if (pass > 0 && nch <= 4 && nat_n == nch) {
								int d2 = 0;
								for (int k = i + 1; k < t->nnodes; k++) {
									if (t->nodes[k].kind == NODE_BOX_OPEN) {
										if (d2 == 0) {
											int cbi = t->nodes[k].box_idx;
											if (cbi >= 0 && cbi < t->nboxes &&
											    !t->boxes[cbi].hidden && !t->boxes[cbi].has_width &&
											    (t->boxes[cbi].has_content || t->boxes[cbi].measured_h > 0) &&
											    t->boxes[cbi].measured_w > 0 && t->boxes[cbi].measured_w < eq_w) {
												small_sum += t->boxes[cbi].measured_w;
												small_n++;
											}
										}
										d2++;
									} else if (t->nodes[k].kind == NODE_BOX_CLOSE) {
										if (d2 == 0) break;
										d2--;
									}
								}
							}
							int rem_w = max_w - total_gap - small_sum;
							int auto_n = use_n - small_n;
							slot_w = (auto_n > 0 && rem_w > 0) ? (rem_w / auto_n) : (max_w / use_n);
							if (slot_w < 80) slot_w = 80;
							if (nch <= 4) {
								int total_w = small_sum + auto_n * slot_w + total_gap;
								if (total_w < max_w) {
									if (bx->justify == 1) start_x = pad + (max_w - total_w) / 2;
									else if (bx->justify == 2) start_x = pad + (max_w - total_w);
									else if (bx->justify == 3 && nch > 1)
										gap += (max_w - total_w) / (nch - 1);
								}
							} else {
								cols = 4;
							}
						}
						bf->is_flex_row = true;
						if (!c && !bx->is_grid) bx->has_flex_children = true;
						bf->flex_shrink = shrink;
						bf->flex_y0 = by + bf->pad_y;
						bf->flex_x0 = start_x;
						bf->flex_x = start_x;
						bf->flex_gap = gap;
						bf->flex_slot_w = slot_w;
						bf->flex_cols = cols;
						bf->flex_col = 0;
					}
				}
				bdepth++;
			}
			cur_y += bx->pad_y ? bx->pad_y : bx->pad_px;
			cur_x = pad;
			line_sp = false;
			continue;
		}

		if (nd->kind == NODE_BOX_CLOSE) {
			if (line_h > 0) { cur_y += line_h + 2; line_h = 0; }
			line_sp = false;
			if (bdepth > 0) {
				bdepth--;
				struct box_frame *bf = &bstack[bdepth];
				if (bf->is_flex_row && bf->flex_y0 + bf->flex_max_h > cur_y) {
					cur_y = bf->flex_y0 + bf->flex_max_h;
				}
				int bh = 0;
				if (!bf->has_visible) {
					/* Collapse empty decorative/hidden/spacer boxes completely */
					cur_y = bf->by;
					bh = 0;
				} else {
					cur_y += bf->pad_y;
					bh = cur_y - bf->by;
					if (bh < 0) bh = 0;
				}
				if (!c && bf->box_idx >= 0 && bf->box_idx < t->nboxes && t->boxes) {
					struct css_box *cbx = &t->boxes[bf->box_idx];
					cbx->measured_h = bh;
					cbx->has_content = bf->has_visible;
					if (bf->has_visible) {
						int nat_x = bf->max_content_x;
						if (bf->is_flex_row && bf->flex_x > bf->flex_x0) {
							int fx_end = bf->flex_x - bf->flex_gap;
							if (fx_end > nat_x) nat_x = fx_end;
						}
						int nat_w = (nat_x - bf->bx) + bf->pad_x;
						if (nat_w < 16) nat_w = 16;
						if (nat_w > bf->bw) nat_w = bf->bw;
						/* Freeze leaf intrinsic width after pass 0; update flex containers each pass */
						if (pass == 0 || cbx->is_flex || cbx->measured_w == 0) {
							cbx->measured_w = nat_w;
						}
					} else {
						cbx->measured_w = 0;
					}
				}
				pad = bf->old_pad;
				max_w = bf->old_max_w;
				cur_bg = bf->old_bg;
				if (bf->has_visible) {
					int right_edge = bf->bx + bf->bw;
					for (int bk = 0; bk < bdepth; bk++) {
						bstack[bk].has_visible = true;
						if (right_edge > bstack[bk].max_content_x) bstack[bk].max_content_x = right_edge;
					}
				}
				if (bf->in_parent_flex && bdepth > 0) {
					struct box_frame *pf = &bstack[bdepth - 1];
					if (bf->has_visible) {
						if (bh > pf->flex_max_h) pf->flex_max_h = bh;
						pf->flex_x += bf->bw + pf->flex_gap;
						pf->flex_col++;
					}
					cur_y = pf->flex_y0;
					cur_x = pf->flex_x;
					continue;
				} else if (bf->has_visible) {
					cur_y += bf->margin_bot;
				}
			}
			cur_x = pad;
			continue;
		}

		if (nd->kind == NODE_BREAK) {
			if (line_h > 0) {
				cur_y += line_h + 3;
				line_h = 0;
				blank_run = 0;
			} else if (blank_run >= 10) {
				continue; /* Clamp excessive empty breaks */
			}
			cur_x = left;
			line_sp = false;
			int add = nd->extra;
			if (blank_run + add > 12) add = 12 - blank_run;
			if (add > 0) { cur_y += add; blank_run += add; }
			continue;
		}

		blank_run = 0;
		for (int bk = 0; bk < bdepth; bk++) bstack[bk].has_visible = true;

		if (nd->kind == NODE_HR) {
			if (line_h > 0) { cur_y += line_h + 4; line_h = 0; }
			cur_x = pad;
			line_sp = false;
			if (c) gfx_hline(c, ox + pad, oy + cur_y + 2 - sy, eff_max_w, GFX_RGBA(148, 163, 184, 150));
			cur_y += 10;
			continue;
		}

		if (nd->kind == NODE_LI_MARKER) {
			if (line_h > 0) { cur_y += line_h + 4; line_h = 0; }
			cur_x = left;
			line_sp = false;
			int dy = oy + cur_y - sy;
			if (c) {
				if (nd->extra == 0) {
					if (dy >= oy - 16 && dy < oy + vr.h)
						gfx_fill_circle(c, ox + left - 10, dy + 9, 2, GFX_RGB(97, 85, 216));
				} else {
					char num[16];
					snprintf(num, sizeof(num), "%d.", nd->extra);
					if (dy >= oy - 16 && dy < oy + vr.h)
						bf_draw(c, BF_BODY_BOLD, ox + left - 22, dy, num, GFX_RGB(97, 85, 216));
				}
			}
			continue;
		}

		if (nd->kind == NODE_PRE) {
			if (line_h > 0) { cur_y += line_h + 6; line_h = 0; }
			cur_x = left;
			line_sp = false;
			int end_y = draw_wrapped_mono(NULL, left + 12, cur_y + 8, avail_w - 24,
			                              nd->text, t->page_fg, sy, ox, oy);
			int bh = (end_y - cur_y) + 8;
			if (c) {
				draw_rounded_box(c, (struct gfx_rect){ ox + left, oy + cur_y - sy, avail_w, bh },
				                 GFX_RGB(241, 245, 249), GFX_RGB(203, 213, 225));
				draw_wrapped_mono(c, left + 12, cur_y + 8, avail_w - 24,
				                  nd->text, GFX_RGB(30, 41, 59), sy, ox, oy);
			}
			cur_y += bh + 8;
			continue;
		}

		if (nd->kind == NODE_QUOTE) {
			if (line_h > 0) { cur_y += line_h + 6; line_h = 0; }
			cur_x = left;
			line_sp = false;
			int end_y = draw_wrapped_simple(NULL, left + 16, cur_y + 8, avail_w - 28,
			                                nd->text, GFX_RGB(71, 85, 105), false, sy, ox, oy);
			int bh = (end_y - cur_y) + 8;
			if (c) {
				draw_rounded_box(c, (struct gfx_rect){ ox + left, oy + cur_y - sy, avail_w, bh },
				                 GFX_RGB(248, 250, 252), GFX_RGB(226, 232, 240));
				gfx_fill(c, (struct gfx_rect){ ox + left, oy + cur_y + 1 - sy, 4, bh - 2 },
				         GFX_RGB(14, 165, 233));
				draw_wrapped_simple(c, left + 16, cur_y + 8, avail_w - 28,
				                    nd->text, GFX_RGB(51, 65, 85), false, sy, ox, oy);
			}
			cur_y += bh + 8;
			continue;
		}

		if (nd->kind == NODE_TABLE_ROW && nd->ncols > 0 && nd->cells) {
			bool is_rfloat = nd->float_right && max_w >= 460;
			int r_end = i;
			int max_cols = nd->ncols;
			int col_want[MAX_COLS];
			memset(col_want, 0, sizeof(col_want));
			bool table_has_th = false;
			while (r_end < t->nnodes && t->nodes[r_end].kind == NODE_TABLE_ROW &&
			       (is_rfloat ? t->nodes[r_end].float_right : (t->nodes[r_end].ncols == max_cols && !t->nodes[r_end].float_right))) {
				struct doc_node *rn = &t->nodes[r_end];
				if (rn->ncols > max_cols) max_cols = rn->ncols;
				for (int ci = 0; ci < rn->ncols && rn->cells; ci++) {
					if (rn->cells[ci].is_header) table_has_th = true;
					int w = rn->cells[ci].text ? bf_text_w(BF_BODY, rn->cells[ci].text) + 16 : 0;
					if (rn->cells[ci].img_idx >= 0) {
						int iw = rn->cells[ci].img_w ? rn->cells[ci].img_w : 120;
						if (iw + 16 > w) w = iw + 16;
					}
					if (w > col_want[ci]) col_want[ci] = w;
				}
				r_end++;
			}
			if (max_cols <= 0) { i = r_end - 1; continue; }

			int tbl_w = max_w;
			int tbl_x = pad;
			if (is_rfloat) {
				tbl_w = (max_w * 33) / 100;
				if (tbl_w < 190) tbl_w = 190;
				if (tbl_w > 240) tbl_w = 240;
				tbl_x = pad + max_w - tbl_w;
			}

			int col_px[MAX_COLS];
			int total_want = 0;
			for (int ci = 0; ci < max_cols; ci++) {
				int w = col_want[ci];
				if (w < 26) w = 26;
				if (w > 460) w = 460;
				col_px[ci] = w;
				total_want += w;
			}
			if (total_want > 0) {
				int used = 0;
				for (int ci = 0; ci < max_cols; ci++) {
					if (ci == max_cols - 1) col_px[ci] = tbl_w - used;
					else {
						col_px[ci] = (col_px[ci] * tbl_w) / total_want;
						if (col_px[ci] < 24) col_px[ci] = 24;
						used += col_px[ci];
					}
				}
				if (col_px[max_cols - 1] < 36) col_px[max_cols - 1] = 36;
			}

			if (line_h > 0) { cur_y += line_h + 4; line_h = 0; }
			line_sp = false;
			int tbl_y0 = cur_y;
			cur_x = pad;

			for (int ri = i; ri < r_end; ri++) {
				struct doc_node *rn = &t->nodes[ri];
				if (!rn->cells || rn->ncols <= 0) continue;
				int non_empty = 0;
				bool row_colored = false;
				for (int ci = 0; ci < rn->ncols; ci++) {
					if ((rn->cells[ci].text && rn->cells[ci].text[0]) || rn->cells[ci].img_idx >= 0) non_empty++;
					if (rn->cells[ci].has_bg) row_colored = true;
				}
				if (non_empty == 0 && !row_colored) continue;

				int row_h = non_empty ? 24 : 8;
				int cx = tbl_x;
				for (int ci = 0; ci < rn->ncols; ci++) {
					int cw = (ci == rn->ncols - 1) ? (tbl_x + tbl_w - cx) : col_px[ci];
					if (cw < 20) cw = 20;
					int cy_off = 4;
					if (rn->cells[ci].img_idx >= 0 && rn->cells[ci].img_idx < t->nimgs && t->imgs[rn->cells[ci].img_idx]) {
						struct gfx_canvas *cim = t->imgs[rn->cells[ci].img_idx];
						int iw = rn->cells[ci].img_w ? rn->cells[ci].img_w : cim->width;
						int ih = rn->cells[ci].img_h ? rn->cells[ci].img_h : cim->height;
						if (iw > cw - 12) { ih = (ih * (cw - 12)) / iw; iw = cw - 12; }
						cy_off += ih + 6;
					}
					if (rn->cells[ci].text && rn->cells[ci].text[0]) {
						int ey = draw_wrapped_simple(NULL, cx + 6, cur_y + cy_off, cw - 12,
						                             rn->cells[ci].text, t->page_fg, rn->cells[ci].is_header, sy, ox, oy);
						int ch = (ey - cur_y) + 5;
						if (ch > row_h) row_h = ch;
					} else if (cy_off + 4 > row_h) {
						row_h = cy_off + 4;
					}
					cx += cw;
				}

				if (c) {
					cx = tbl_x;
					for (int ci = 0; ci < rn->ncols; ci++) {
						int cw = (ci == rn->ncols - 1) ? (tbl_x + tbl_w - cx) : col_px[ci];
						if (cw < 20) cw = 20;
						if (rn->cells[ci].has_bg) {
							gfx_fill(c, (struct gfx_rect){ ox + cx, oy + cur_y - sy, cw, row_h }, rn->cells[ci].bg);
						} else if (table_has_th || is_rfloat) {
							gfx_color cbg = rn->cells[ci].is_header ? GFX_RGB(234, 236, 240) : GFX_RGB(248, 249, 250);
							gfx_fill(c, (struct gfx_rect){ ox + cx, oy + cur_y - sy, cw, row_h }, cbg);
						}
						if (table_has_th || is_rfloat) {
							gfx_outline(c, (struct gfx_rect){ ox + cx, oy + cur_y - sy, cw, row_h }, GFX_RGB(200, 204, 209));
						}
						int cy_off = 4;
						if (rn->cells[ci].img_idx >= 0 && rn->cells[ci].img_idx < t->nimgs && t->imgs[rn->cells[ci].img_idx]) {
							struct gfx_canvas *cim = t->imgs[rn->cells[ci].img_idx];
							int iw = rn->cells[ci].img_w ? rn->cells[ci].img_w : cim->width;
							int ih = rn->cells[ci].img_h ? rn->cells[ci].img_h : cim->height;
							if (iw > cw - 12) { ih = (ih * (cw - 12)) / iw; iw = cw - 12; }
							int ix = cx + (cw - iw) / 2;
							if (oy + cur_y + cy_off + ih - sy >= oy && oy + cur_y + cy_off - sy < oy + vr.h) {
								blit_scaled_canvas(c, ox + ix, oy + cur_y + cy_off - sy, iw, ih, cim);
							}
							cy_off += ih + 6;
						}
						if (rn->cells[ci].text && rn->cells[ci].text[0]) {
							gfx_color cfg = rn->cells[ci].has_fg ? rn->cells[ci].fg
							              : (rn->cells[ci].link_idx >= 0 ? GFX_RGB(29, 78, 216) : t->page_fg);
							if (rn->cells[ci].has_bg) {
								int bg_lum = (GFX_R(rn->cells[ci].bg) * 3 + GFX_G(rn->cells[ci].bg) * 6 + GFX_B(rn->cells[ci].bg)) / 10;
								int fg_lum = (GFX_R(cfg) * 3 + GFX_G(cfg) * 6 + GFX_B(cfg)) / 10;
								int diff = bg_lum > fg_lum ? (bg_lum - fg_lum) : (fg_lum - bg_lum);
								if (!rn->cells[ci].has_fg || diff < 60)
									cfg = (bg_lum < 95) ? GFX_RGB(255, 255, 255) : GFX_RGB(0, 0, 0);
							}
							draw_wrapped_simple(c, cx + 6, cur_y + cy_off, cw - 12,
							                    rn->cells[ci].text, cfg, rn->cells[ci].is_header, sy, ox, oy);
							if (rn->cells[ci].link_idx >= 0 && rn->cells[ci].link_idx < t->nlinks && t->links) {
								add_hitbox(t, (struct gfx_rect){ cx, cur_y, cw, row_h }, HIT_URL, 0,
								           t->links[rn->cells[ci].link_idx]);
							}
						}
						cx += cw;
					}
				}
				cur_y += row_h;
			}
			if (is_rfloat) {
				rfloat_w = tbl_w + 16;
				rfloat_end_y = cur_y + 8;
				cur_y = tbl_y0;
			}
			i = r_end - 1;
			continue;
		}

		if (nd->kind == NODE_IMG && nd->img_idx >= 0 && nd->img_idx < t->nimgs && t->imgs[nd->img_idx]) {
			struct gfx_canvas *im = t->imgs[nd->img_idx];
			int dw = nd->img_w > 0 ? nd->img_w : im->width;
			int dh = nd->img_h > 0 ? nd->img_h : im->height;
			if (dw > max_w) { dh = (dh * max_w) / dw; dw = max_w; }
			if (dw < 2) dw = 2;
			if (dh < 2) dh = 2;
			/* Inline images (flex items, logos, small icons) flow horizontally */
			if (nd->img_inline || (dw <= 32 && dh <= 32)) {
				if (cur_x < left) cur_x = left;
				if (cur_x > left && cur_x + dw > left + avail_w) {
					cur_y += (line_h ? line_h : dh) + 4;
					cur_x = left;
					line_h = 0;
				}
				if (c && oy + cur_y + dh - sy >= oy && oy + cur_y - sy < oy + vr.h) {
					blit_scaled_canvas(c, ox + cur_x, oy + cur_y - sy, dw, dh, im);
				}
				if (c && nd->link_idx >= 0 && nd->link_idx < t->nlinks) {
					add_hitbox(t, (struct gfx_rect){ cur_x, cur_y, dw, dh }, HIT_URL, 0, t->links[nd->link_idx]);
				}
				cur_x += dw + 6;
				if (bdepth > 0 && cur_x > bstack[bdepth - 1].max_content_x)
					bstack[bdepth - 1].max_content_x = cur_x;
				if (dh + 2 > line_h) line_h = dh + 2;
				line_sp = false;
				continue;
			}
			if (line_h > 0) { cur_y += line_h + 4; line_h = 0; }
			cur_x = pad;
			line_sp = false;
			int ix = (nd->align == 1) ? (pad + (max_w - dw) / 2) : pad;
			cur_y += 2;
			if (c && oy + cur_y + dh - sy >= oy && oy + cur_y - sy < oy + vr.h) {
				blit_scaled_canvas(c, ox + ix, oy + cur_y - sy, dw, dh, im);
			}
			if (c && nd->link_idx >= 0 && nd->link_idx < t->nlinks) {
				add_hitbox(t, (struct gfx_rect){ ix, cur_y, dw, dh }, HIT_URL, 0, t->links[nd->link_idx]);
			}
			if (bdepth > 0 && ix + dw > bstack[bdepth - 1].max_content_x)
				bstack[bdepth - 1].max_content_x = ix + dw;
			cur_y += dh + 4;
			continue;
		}

		if (nd->kind == NODE_INPUT && nd->input_idx >= 0 && nd->input_idx < t->ninputs) {
			struct html_input *inp = &t->inputs[nd->input_idx];
			if (inp->kind == INP_CHECKBOX || inp->kind == INP_RADIO) {
				if (cur_x < left) cur_x = left;
				if (cur_x > left && cur_x + 22 > left + avail_w) { cur_y += (line_h ? line_h : 20) + 4; cur_x = left; line_h = 0; }
				if (c) {
					struct gfx_rect cr = { cur_x, cur_y + 2, 16, 16 };
					int hh = add_hitbox(t, cr, HIT_CHECK, nd->input_idx, NULL);
					draw_rounded_box(c, (struct gfx_rect){ ox + cr.x, oy + cr.y - sy, cr.w, cr.h },
					                 inp->checked ? GFX_RGB(37, 99, 235) : GFX_RGB(255, 255, 255),
					                 (hh == a->hover_hit) ? GFX_RGB(2, 132, 199) : GFX_RGB(100, 116, 139));
					if (inp->checked) {
						bf_draw(c, BF_SMALL, ox + cr.x + 4, oy + cr.y - sy,
						        inp->kind == INP_RADIO ? "o" : "x", GFX_RGB(255, 255, 255));
					}
				}
				cur_x += 22;
				if (bdepth > 0 && cur_x > bstack[bdepth - 1].max_content_x) bstack[bdepth - 1].max_content_x = cur_x;
				if (18 > line_h) line_h = 18;
				line_sp = false;
				continue;
			}
			if (inp->kind == INP_SUBMIT) {
				const char *lbl = inp->value[0] ? inp->value : "Submit";
				if (cur_x < left) cur_x = left;
				if (inp->flat_style) {
					/* Transparent/borderless CSS button (e.g. USD / EUR currency switcher) */
					int fid = BF_SMALL;
					int tw = bf_text_w(fid, lbl);
					int bw = tw + 10;
					int bh = bf_line_h(fid) + 4;
					if (cur_x > left && cur_x + bw > left + avail_w) {
						cur_y += (line_h ? line_h : bh) + 4;
						cur_x = left;
						line_h = 0;
					}
					int bhit = -1;
					if (c) {
						struct gfx_rect br = { cur_x, cur_y, bw, bh };
						bhit = inp->onclick[0]
						     ? add_hitbox(t, br, HIT_JS, nd->input_idx, inp->onclick)
						     : add_hitbox(t, br, HIT_SUBMIT, inp->form_idx, NULL);
						int bg_lum = (GFX_R(cur_bg) * 3 + GFX_G(cur_bg) * 6 + GFX_B(cur_bg)) / 10;
						gfx_color bfg = inp->has_fg ? inp->fg : (bg_lum < 100 ? GFX_RGB(203, 213, 225) : GFX_RGB(30, 41, 59));
						int fg_lum = (GFX_R(bfg) * 3 + GFX_G(bfg) * 6 + GFX_B(bfg)) / 10;
						if ((bg_lum > fg_lum ? bg_lum - fg_lum : fg_lum - bg_lum) < 45)
							bfg = (bg_lum < 100) ? GFX_RGB(226, 232, 240) : GFX_RGB(30, 41, 59);
						if (bhit == a->hover_hit) {
							draw_rounded_box(c, (struct gfx_rect){ ox + br.x, oy + br.y - sy, br.w, br.h },
							                 GFX_RGBA(148, 163, 184, 50), GFX_RGBA(148, 163, 184, 120));
						}
						bf_draw(c, fid, ox + br.x + 5, oy + br.y + 2 - sy, lbl, bfg);
					}
					cur_x += bw + 4;
					if (bdepth > 0 && cur_x > bstack[bdepth - 1].max_content_x) bstack[bdepth - 1].max_content_x = cur_x;
					if (bh + 2 > line_h) line_h = bh + 2;
					line_sp = false;
					continue;
				}
				int bw = bf_text_w(BF_BODY_BOLD, lbl) + 24;
				if (bw < 64) bw = 64;
				if (bw > avail_w) bw = avail_w;
				int bh = 30;
				if (nd->align == 1) {
					if (cur_x > left) { cur_y += (line_h ? line_h : bh) + 6; line_h = 0; }
					cur_x = left + (avail_w - bw) / 2;
				} else if (cur_x > left && cur_x + bw > left + avail_w) {
					cur_y += (line_h ? line_h : bh) + 6;
					cur_x = left;
					line_h = 0;
				}
				if (c) {
					struct gfx_rect br = { cur_x, cur_y + 2, bw, bh };
					int bhit = inp->onclick[0]
					         ? add_hitbox(t, br, HIT_JS, nd->input_idx, inp->onclick)
					         : add_hitbox(t, br, HIT_SUBMIT, inp->form_idx, NULL);
					gfx_color bbg = inp->has_bg ? inp->bg : GFX_RGB(241, 245, 249);
					gfx_color bfg = inp->has_fg ? inp->fg : GFX_RGB(30, 41, 59);
					if (bhit == a->hover_hit) { bbg = GFX_RGB(37, 99, 235); bfg = GFX_RGB(255, 255, 255); }
					draw_rounded_box(c, (struct gfx_rect){ ox + br.x, oy + br.y - sy, br.w, br.h },
					                 bbg, (bhit == a->hover_hit) ? GFX_RGB(29, 78, 216) : GFX_RGB(148, 163, 184));
					bf_draw(c, BF_BODY_BOLD, ox + br.x + 12, oy + br.y + 5 - sy, lbl, bfg);
				}
				cur_x += bw + 8;
				if (bdepth > 0 && cur_x > bstack[bdepth - 1].max_content_x) bstack[bdepth - 1].max_content_x = cur_x;
				if (bh + 4 > line_h) line_h = bh + 4;
				if (nd->align == 1) { cur_y += line_h + 4; line_h = 0; cur_x = left; }
				line_sp = false;
			} else {
				int iw = avail_w > 300 ? 300 : avail_w;
				if (cur_x < left) cur_x = left;
				if (nd->align == 1) {
					if (cur_x > left) { cur_y += (line_h ? line_h : 34) + 6; line_h = 0; }
					cur_x = left + (avail_w - iw) / 2;
				} else if (cur_x > left && cur_x + iw > left + avail_w) {
					cur_y += (line_h ? line_h : 34) + 6;
					cur_x = left;
					line_h = 0;
				}
				if (c) {
					struct gfx_rect ir = { cur_x, cur_y + 2, iw, 30 };
					int ihit = add_hitbox(t, ir, HIT_INPUT, nd->input_idx, NULL);
					bool focused = (t->active_input == nd->input_idx);
					draw_rounded_box(c, (struct gfx_rect){ ox + ir.x, oy + ir.y - sy, ir.w, ir.h },
					                 GFX_RGB(255, 255, 255),
					                 focused ? GFX_RGB(14, 165, 233)
					                         : (ihit == a->hover_hit ? GFX_RGB(37, 99, 235) : GFX_RGB(148, 163, 184)));
					char disp[132];
					if (inp->value[0]) {
						if (inp->kind == INP_PASSWORD) {
							size_t n = strlen(inp->value);
							if (n > 40) n = 40;
							memset(disp, '*', n);
							disp[n] = 0;
						} else {
							snprintf(disp, sizeof(disp), "%s", inp->value);
						}
						bf_draw(c, BF_BODY, ox + ir.x + 10, oy + ir.y + 5 - sy, disp, GFX_RGB(15, 23, 42));
					} else {
						bf_draw(c, BF_BODY, ox + ir.x + 10, oy + ir.y + 5 - sy, inp->placeholder, GFX_RGB(148, 163, 184));
					}
					if (focused) {
						int caret_x = ox + ir.x + 10 + bf_text_w(BF_BODY, inp->value);
						if (caret_x < ox + ir.x + ir.w - 6)
							gfx_vline(c, caret_x, oy + ir.y + 5 - sy, 19, GFX_RGB(234, 88, 12));
					}
				}
				cur_x += iw + 6;
				if (bdepth > 0 && cur_x > bstack[bdepth - 1].max_content_x) bstack[bdepth - 1].max_content_x = cur_x;
				if (34 > line_h) line_h = 34;
				if (nd->align == 1) { cur_y += line_h + 4; line_h = 0; cur_x = left; }
				line_sp = false;
			}
			continue;
		}

		/* NODE_RUN: proportional Noto Sans inline flow + unified rounded pill buttons! */
		if (nd->kind == NODE_RUN && nd->text && nd->text[0]) {
			bool is_mono = (nd->style & ST_CODE) != 0;
			int fid = pick_font_face(nd, a->zoom_step);
			int lh = is_mono ? (GFX_CELL_H + 4) : bf_line_h(fid);
			int sp_adv = is_mono ? GFX_CELL_W : bf_char_adv(fid, ' ');
			if (cur_x < left) cur_x = left;

			int bg_lum = (GFX_R(cur_bg) * 3 + GFX_G(cur_bg) * 6 + GFX_B(cur_bg)) / 10;
			gfx_color fg = (nd->style & ST_HAS_FG) ? nd->fg
			             : (nd->link_idx >= 0 ? (bg_lum < 100 ? GFX_RGB(96, 165, 250) : GFX_RGB(29, 78, 216))
			             : ((nd->style & ST_DIM) ? GFX_RGB(148, 163, 184) : t->page_fg));

			/* Contrast guard for non-pill text against cur_bg */
			if (!(nd->style & (ST_HAS_BG | ST_MARK | ST_CODE))) {
				int fg_lum = (GFX_R(fg) * 3 + GFX_G(fg) * 6 + GFX_B(fg)) / 10;
				int diff = bg_lum > fg_lum ? (bg_lum - fg_lum) : (fg_lum - bg_lum);
				if (diff < 45) {
					fg = (bg_lum > 128)
					   ? (nd->link_idx >= 0 ? GFX_RGB(29, 78, 216) : GFX_RGB(15, 23, 42))
					   : (nd->link_idx >= 0 ? GFX_RGB(96, 165, 250) : GFX_RGB(241, 245, 249));
				}
			}

			/* Unified inline pill / CTA button (e.g. <a class="bg-orange-500 px-6 py-3 rounded-xl">) */
			if ((nd->style & ST_PILL) && !is_mono) {
				const char *ts = nd->text;
				while (*ts == ' ') ts++;
				size_t tl = strlen(ts);
				while (tl > 0 && ts[tl - 1] == ' ') tl--;
				if (tl > 0 && tl < 120) {
					char ptxt[128];
					memcpy(ptxt, ts, tl);
					ptxt[tl] = 0;
					int tw = bf_text_w(fid, ptxt);
					int px = nd->pad_x ? nd->pad_x : 10;
					int py = nd->pad_y ? nd->pad_y : 4;
					if (px > 18) px = 18;
					if (py > 10) py = 10;
					int pw = tw + px * 2;
					int ph = lh + py * 2;
					if (pw <= avail_w) {
						if (nd->align == 1) {
							if (cur_x > left) { cur_y += (line_h ? line_h : ph) + 6; line_h = 0; }
							cur_x = left + (avail_w - pw) / 2;
						} else if (cur_x > left && cur_x + pw > left + avail_w) {
							cur_y += (line_h ? line_h : ph) + 6;
							cur_x = left;
							line_h = 0;
						}
						int hit = -1;
						if (c && nd->link_idx >= 0 && nd->link_idx < t->nlinks) {
							hit = add_hitbox(t, (struct gfx_rect){ cur_x, cur_y, pw, ph },
							                 HIT_URL, 0, t->links[nd->link_idx]);
						}
						int dy = oy + cur_y - sy;
						if (c && dy + ph >= oy && dy < oy + vr.h) {
							bool has_pbg = (nd->style & ST_HAS_BG) != 0;
							bool has_pbd = (nd->style & ST_HAS_BORDER) != 0;
							gfx_color pbg = nd->bg;
							gfx_color eff_bg = has_pbg ? ((GFX_A(pbg) < 250) ? gfx_blend(pbg, cur_bg) : pbg) : cur_bg;
							gfx_color pfg = fg;
							int p_lum = (GFX_R(eff_bg) * 3 + GFX_G(eff_bg) * 6 + GFX_B(eff_bg)) / 10;
							int f_lum = (GFX_R(pfg) * 3 + GFX_G(pfg) * 6 + GFX_B(pfg)) / 10;
							int df = p_lum > f_lum ? (p_lum - f_lum) : (f_lum - p_lum);
							if (df < 55) pfg = (p_lum > 128) ? GFX_RGB(15, 23, 42) : GFX_RGB(255, 255, 255);
							int rad = nd->radius_px ? nd->radius_px : 8;
							if (hit >= 0 && hit == a->hover_hit) {
								has_pbd = true;
								draw_rounded_box_ex(c, (struct gfx_rect){ ox + cur_x, dy, pw, ph },
								                    pbg, pbg, has_pbg, false, GFX_RGB(255, 255, 255), true, rad);
							} else {
								draw_rounded_box_ex(c, (struct gfx_rect){ ox + cur_x, dy, pw, ph },
								                    pbg, pbg, has_pbg, false, nd->border_col, has_pbd, rad);
							}
							bf_draw(c, fid, ox + cur_x + px, dy + py, ptxt, pfg);
						}
						cur_x += pw + 8;
						if (bdepth > 0 && cur_x > bstack[bdepth - 1].max_content_x)
							bstack[bdepth - 1].max_content_x = cur_x;
						if (ph + 2 > line_h) line_h = ph + 2;
						if (nd->align == 1) { cur_y += line_h + 4; line_h = 0; cur_x = left; }
						line_sp = false;
						continue;
					}
				}
			}

			/* Centered / right-aligned runs wrapped by true proportional pixel width */
			if (nd->align != 0) {
				if (line_h > 0) { cur_y += line_h + 4; line_h = 0; }
				const char *p = nd->text;
				while (*p) {
					while (*p == ' ') p++;
					if (!*p) break;
					int take = 0, last_sp = -1, cur_w = 0;
					while (p[take] && take < 240) {
						int cw = is_mono ? GFX_CELL_W : bf_char_adv(fid, (unsigned char)p[take]);
						if (cur_w + cw > avail_w && take > 0) break;
						if (p[take] == ' ') last_sp = take;
						cur_w += cw;
						take++;
					}
					if (p[take] && last_sp > 0) take = last_sp;
					if (take == 0) take = 1;
					char seg[256];
					int sl = take < 255 ? take : 255;
					memcpy(seg, p, (size_t)sl);
					seg[sl] = 0;
					while (sl > 0 && seg[sl - 1] == ' ') seg[--sl] = 0;
					int lw = is_mono ? (sl * GFX_CELL_W) : bf_text_w(fid, seg);
					int lx = (nd->align == 1) ? (left + (avail_w - lw) / 2) : (left + avail_w - lw);
					int hit = -1;
					if (c && nd->link_idx >= 0 && nd->link_idx < t->nlinks)
						hit = add_hitbox(t, (struct gfx_rect){ lx - 2, cur_y - 1, lw + 4, lh + 2 },
						                 HIT_URL, 0, t->links[nd->link_idx]);
					int dy = oy + cur_y - sy;
					if (c && dy + lh >= oy && dy < oy + vr.h) {
						if (hit >= 0 && hit == a->hover_hit)
							gfx_fill(c, (struct gfx_rect){ ox + lx - 2, dy - 1, lw + 4, lh }, GFX_RGBA(56, 189, 248, 50));
						if (is_mono) gfx_text(c, ox + lx, dy + 2, seg, fg, 1);
						else bf_draw(c, fid, ox + lx, dy, seg, fg);
						if (nd->style & ST_UNDERLINE) gfx_hline(c, ox + lx, dy + lh - 3, lw, fg);
						if (nd->style & ST_STRIKE) gfx_hline(c, ox + lx, dy + lh / 2, lw, fg);
					}
					if (bdepth > 0 && left + lw > bstack[bdepth - 1].max_content_x)
						bstack[bdepth - 1].max_content_x = left + lw;
					cur_y += lh + 2;
					p += take;
				}
				cur_x = left;
				line_sp = false;
				continue;
			}

			/* Left-aligned proportional inline flow word-by-word with exact HTML whitespace */
			const char *p = nd->text;
			bool first_w = true;
			while (*p) {
				bool had_inner_sp = (*p == ' ');
				while (*p == ' ') p++;
				if (!*p) break;
				int sp_w = 0;
				if (cur_x > left) {
					if (first_w) {
						if (line_sp || nd->space_before) sp_w = sp_adv;
					} else if (had_inner_sp) {
						sp_w = sp_adv;
					}
				}
				first_w = false;

				int wlen = 0;
				while (p[wlen] && p[wlen] != ' ' && wlen < 120) wlen++;
				char word[128];
				memcpy(word, p, (size_t)wlen);
				word[wlen] = 0;
				int wpx = is_mono ? (wlen * GFX_CELL_W) : bf_text_w(fid, word);
				if (cur_x > left && cur_x + sp_w + wpx > left + avail_w) {
					cur_y += (line_h ? line_h : lh) + 2;
					cur_x = left;
					line_h = 0;
					sp_w = 0;
				}
				cur_x += sp_w;

				int hit = -1;
				if (c && nd->link_idx >= 0 && nd->link_idx < t->nlinks) {
					hit = add_hitbox(t, (struct gfx_rect){ cur_x - 1, cur_y - 1, wpx + 2, lh + 2 },
					                 HIT_URL, 0, t->links[nd->link_idx]);
				}

				int y_off = (nd->style & ST_SUP) ? -3 : 0;
				int dy = oy + cur_y + y_off - sy;
				if (c && dy + lh >= oy && dy < oy + vr.h) {
					bool find_match = (a->find_open && a->find_buf[0] && strcasestr_local(word, a->find_buf));
					gfx_color draw_fg = fg;
					if (find_match) {
						a->find_matches++;
						gfx_fill(c, (struct gfx_rect){ ox + cur_x - 1, dy, wpx + 2, lh }, GFX_RGB(250, 204, 21));
						draw_fg = GFX_RGB(15, 23, 42);
					} else if (hit >= 0 && hit == a->hover_hit) {
						gfx_fill(c, (struct gfx_rect){ ox + cur_x - 1, dy, wpx + 2, lh }, GFX_RGBA(56, 189, 248, 55));
					} else if (nd->style & ST_MARK) {
						gfx_fill(c, (struct gfx_rect){ ox + cur_x - 1, dy, wpx + 2, lh }, GFX_RGB(254, 240, 138));
						draw_fg = GFX_RGB(15, 23, 42);
					} else if (is_mono) {
						gfx_fill(c, (struct gfx_rect){ ox + cur_x - 2, dy, wpx + 4, lh },
						         bg_lum < 100 ? GFX_RGB(30, 41, 59) : GFX_RGB(241, 245, 249));
						draw_fg = bg_lum < 100 ? GFX_RGB(226, 232, 240) : GFX_RGB(30, 41, 59);
					} else if (nd->style & ST_HAS_BG) {
						gfx_fill(c, (struct gfx_rect){ ox + cur_x - 1, dy, wpx + 2, lh }, nd->bg);
					}
					if (is_mono) gfx_text(c, ox + cur_x, dy + 2, word, draw_fg, 1);
					else bf_draw(c, fid, ox + cur_x, dy, word, draw_fg);
					if ((nd->style & ST_UNDERLINE) && !(nd->style & ST_SUP))
						gfx_hline(c, ox + cur_x, dy + lh - 3, wpx, draw_fg);
					if (nd->style & ST_STRIKE) gfx_hline(c, ox + cur_x, dy + lh / 2, wpx, draw_fg);
					if (nd->style & ST_ITALIC) gfx_hline(c, ox + cur_x, dy + lh - 2, wpx, GFX_RGBA(148, 163, 184, 70));
				}

				cur_x += wpx;
				if (bdepth > 0 && cur_x > bstack[bdepth - 1].max_content_x)
					bstack[bdepth - 1].max_content_x = cur_x;
				if (lh + 2 > line_h) line_h = lh + 2;
				p += wlen;
			}
			line_sp = nd->space_after;
		}
	}

	if (line_h > 0) cur_y += line_h;
	/* Unwind any still-open boxes (e.g. if a very large page hit MAX_NODES before closing divs)
	 * so pass 0 always marks them has_content=true instead of hiding the whole article on paint! */
	while (bdepth > 0) {
		bdepth--;
		struct box_frame *bf = &bstack[bdepth];
		if (bf->is_flex_row && bf->flex_y0 + bf->flex_max_h > cur_y) {
			cur_y = bf->flex_y0 + bf->flex_max_h;
		}
		int bh = bf->has_visible ? ((cur_y + bf->pad_y) - bf->by) : 0;
		if (bh < 0) bh = 0;
		if (!c && bf->box_idx >= 0 && bf->box_idx < t->nboxes && t->boxes) {
			struct css_box *cbx = &t->boxes[bf->box_idx];
			cbx->measured_h = bh;
			cbx->has_content = bf->has_visible;
			if (bf->has_visible && cbx->measured_w == 0) {
				cbx->measured_w = bf->bw;
			}
		}
		if (bf->has_visible) {
			for (int bk = 0; bk < bdepth; bk++) bstack[bk].has_visible = true;
		}
	}
	if (rfloat_end_y > cur_y) cur_y = rfloat_end_y;
	t->content_h = cur_y + 36;
}

static void paint_web_page(struct app *a, struct tab *t, struct gfx_canvas *c, struct gfx_rect vr)
{
	if (t->nboxes > 0 && t->boxes) {
		for (int i = 0; i < t->nboxes; i++) {
			t->boxes[i].measured_w = 0;
			t->boxes[i].measured_h = 0;
			t->boxes[i].has_content = false;
			t->boxes[i].has_flex_children = false;
		}
		paint_web_page_pass(a, t, NULL, vr, 0);
		paint_web_page_pass(a, t, NULL, vr, 1);
		paint_web_page_pass(a, t, NULL, vr, 2);
	}
	paint_web_page_pass(a, t, c, vr, 3);
}

/* --- Form Submission --- */

static void submit_form(struct app *a, struct tab *t, int form_idx)
{
	char dest[URL_MAX * 2];
	char body[URL_MAX * 2];
	body[0] = 0;
	const char *act = (form_idx >= 0 && form_idx < t->nforms && t->forms[form_idx].action[0])
	                ? t->forms[form_idx].action : t->url;
	bool is_post = (form_idx >= 0 && form_idx < t->nforms && t->forms[form_idx].is_post);
	snprintf(dest, sizeof(dest), "%s", act);
	bool has_q = (strchr(dest, '?') != NULL);
	for (int i = 0; i < t->ninputs; i++) {
		struct html_input *inp = &t->inputs[i];
		if (inp->form_idx != form_idx) continue;
		if (!inp->name[0]) continue;
		if ((inp->kind == INP_CHECKBOX || inp->kind == INP_RADIO) && !inp->checked) continue;
		if (inp->kind == INP_SUBMIT) continue;
		char enc[192];
		url_encode(inp->value, enc, sizeof(enc));
		if (is_post) {
			size_t bl = strlen(body);
			snprintf(body + bl, sizeof(body) - bl, "%s%s=%s", bl ? "&" : "", inp->name, enc);
		} else {
			size_t dl = strlen(dest);
			snprintf(dest + dl, sizeof(dest) - dl, "%c%s=%s", has_q ? '&' : '?', inp->name, enc);
			has_q = true;
		}
	}
	navigate_req(a, dest, true, is_post ? body : NULL);
}

/* --- Viewport Event Handlers --- */

static void clamp_scroll(struct tab *t, int vh)
{
	int max_s = t->content_h - vh;
	if (max_s < 0) max_s = 0;
	if (t->scroll_y < 0) t->scroll_y = 0;
	if (t->scroll_y > max_s) t->scroll_y = max_s;
}

/* --- Native YouTube Home, Search, Channel & Playable Watch Renderers --- */

static void format_yt_time(int sec, char *out, size_t cap)
{
	if (sec < 0) sec = 0;
	int h = sec / 3600;
	int m = (sec % 3600) / 60;
	int s = sec % 60;
	if (h > 0) snprintf(out, cap, "%d:%02d:%02d", h, m, s);
	else snprintf(out, cap, "%d:%02d", m, s);
}

static void format_yt_views(const char *raw, char *out, size_t cap)
{
	if (!raw || !raw[0]) { out[0] = 0; return; }
	bool all_digits = true;
	for (const char *p = raw; *p; p++) {
		if (!isdigit((unsigned char)*p)) { all_digits = false; break; }
	}
	if (!all_digits) {
		snprintf(out, cap, "%s", raw);
		return;
	}
	size_t len = strlen(raw);
	char num[24];
	size_t o = 0;
	for (size_t i = 0; i < len && o + 2 < sizeof(num); i++) {
		if (i > 0 && ((len - i) % 3) == 0) num[o++] = ',';
		num[o++] = raw[i];
	}
	num[o] = 0;
	snprintf(out, cap, "%s views", num);
}

static void draw_yt_topbar(struct app *a, struct tab *t, struct gfx_canvas *c,
                           int ox, int oy, int vw, int sy, const char *sub)
{
	gfx_fill(c, (struct gfx_rect){ ox, oy - sy, vw, 54 }, GFX_RGB(18, 18, 22));
	gfx_hline(c, ox, oy + 53 - sy, vw, GFX_RGB(48, 48, 56));

	/* Clickable YouTube Home logo */
	struct gfx_rect logo_r = { 16, 11, 126, 32 };
	int lhit = add_hitbox(t, logo_r, HIT_URL, 0, "https://www.youtube.com/");
	draw_rounded_box(c, (struct gfx_rect){ ox + 18, oy + 14 - sy, 34, 24 },
	                 (lhit == a->hover_hit) ? GFX_RGB(239, 68, 68) : GFX_RGB(220, 38, 38),
	                 GFX_RGB(248, 113, 113));
	bf_draw(c, BF_BODY_BOLD, ox + 30, oy + 16 - sy, ">", GFX_RGB(255, 255, 255));
	bf_draw(c, BF_BODY_BOLD, ox + 59, oy + 17 - sy, "YouTube", GFX_RGB(248, 250, 252));

	/* Interactive in-page YouTube Search Bar */
	int sb_x = 154;
	int right_reserve = 96;
	int btn_w = 68;
	int sb_w = vw - sb_x - right_reserve - btn_w - 8;
	if (sb_w > 340) sb_w = 340;
	if (sb_w < 130) sb_w = 130;

	struct gfx_rect sr = { sb_x, 12, sb_w, 30 };
	int shit = add_hitbox(t, sr, HIT_YT_SEARCH_BOX, 0, NULL);
	gfx_color sborder = a->yt_search_focused ? GFX_RGB(239, 68, 68)
	                  : (shit == a->hover_hit) ? GFX_RGB(100, 116, 139)
	                  : GFX_RGB(56, 56, 68);
	draw_rounded_box(c, (struct gfx_rect){ ox + sr.x, oy + sr.y - sy, sr.w, sr.h },
	                 GFX_RGB(10, 10, 14), sborder);

	if (a->yt_search_buf[0]) {
		char disp[96];
		snprintf(disp, sizeof(disp), "%.44s", a->yt_search_buf);
		bf_draw(c, BF_BODY, ox + sr.x + 10, oy + sr.y + 5 - sy, disp, GFX_RGB(248, 250, 252));
		if (a->yt_search_focused) {
			int cx = ox + sr.x + 10 + bf_text_w(BF_BODY, disp);
			if (cx < ox + sr.x + sr.w - 8)
				gfx_vline(c, cx + 1, oy + sr.y + 6 - sy, 18, GFX_RGB(248, 113, 113));
		}
	} else {
		bf_draw(c, BF_BODY, ox + sr.x + 10, oy + sr.y + 5 - sy,
		        a->yt_search_focused ? "|" : "Search YouTube...",
		        a->yt_search_focused ? GFX_RGB(248, 113, 113) : GFX_RGB(100, 116, 139));
	}

	struct gfx_rect br = { sb_x + sb_w + 6, 12, btn_w, 30 };
	int bhit = add_hitbox(t, br, HIT_YT_SEARCH_GO, 0, NULL);
	draw_rounded_box(c, (struct gfx_rect){ ox + br.x, oy + br.y - sy, br.w, br.h },
	                 (bhit == a->hover_hit) ? GFX_RGB(52, 52, 64) : GFX_RGB(36, 36, 46),
	                 (bhit == a->hover_hit) ? GFX_RGB(239, 68, 68) : GFX_RGB(64, 64, 78));
	int lw = bf_text_w(BF_BODY_BOLD, "Search");
	bf_draw(c, BF_BODY_BOLD, ox + br.x + (br.w - lw) / 2, oy + br.y + 5 - sy,
	        "Search", GFX_RGB(241, 245, 249));

	if (sub && sub[0]) {
		int sw = bf_text_w(BF_SMALL, sub);
		int sx = ox + vw - sw - 16;
		if (sx > ox + br.x + br.w + 10)
			bf_draw(c, BF_SMALL, sx, oy + 19 - sy, sub, GFX_RGB(148, 163, 184));
	}
}

static int draw_yt_video_grid(struct app *a, struct tab *t, struct gfx_canvas *c,
                              int ox, int oy, int vw, int vh, int sy, int y, bool show_author)
{
	int mx = 22;
	int cw = vw - mx * 2;
	if (t->yt_nvids == 0) {
		draw_rounded_box(c, (struct gfx_rect){ ox + mx, oy + y - sy, cw, 64 },
		                 GFX_RGB(24, 24, 30), GFX_RGB(48, 48, 58));
		bf_draw(c, BF_BODY, ox + mx + 18, oy + y + 22 - sy,
		        "No videos loaded yet. Try typing a search above or picking a category.",
		        GFX_RGB(148, 163, 184));
		return y + 84;
	}

	int cols = (cw >= 500) ? 2 : 1;
	int gap = 16;
	int card_w = (cw - gap * (cols - 1)) / cols;
	int thumb_w = card_w - 16;
	int thumb_h = (thumb_w * 9) / 16;
	if (thumb_h > 176) thumb_h = 176;
	int card_h = thumb_h + (show_author ? 88 : 74);

	for (int i = 0; i < t->yt_nvids; i++) {
		struct yt_video *v = &t->yt_vids[i];
		int col = i % cols;
		int row = i / cols;
		struct gfx_rect cr = { mx + col * (card_w + gap), y + row * (card_h + gap), card_w, card_h };
		char vurl[URL_MAX];
		snprintf(vurl, sizeof(vurl), "https://www.youtube.com/watch?v=%s", v->id);
		int hh = add_hitbox(t, cr, HIT_URL, 0, vurl);
		bool hot = (hh == a->hover_hit);

		if (oy + cr.y + cr.h - sy >= oy && oy + cr.y - sy < oy + vh) {
			draw_rounded_box(c, (struct gfx_rect){ ox + cr.x, oy + cr.y - sy, cr.w, cr.h },
			                 hot ? GFX_RGB(34, 34, 44) : GFX_RGB(24, 24, 30),
			                 hot ? GFX_RGB(239, 68, 68) : GFX_RGB(48, 48, 58));
			int tx = ox + cr.x + 8;
			int ty = oy + cr.y + 8 - sy;
			if (v->img_idx >= 0 && v->img_idx < t->nimgs && t->imgs[v->img_idx]) {
				blit_scaled_canvas(c, tx, ty, thumb_w, thumb_h, t->imgs[v->img_idx]);
			} else {
				gfx_fill(c, (struct gfx_rect){ tx, ty, thumb_w, thumb_h }, GFX_RGB(30, 30, 38));
			}

			/* Bottom-right duration badge (or red play icon if no duration) */
			if (v->duration[0]) {
				int dw = bf_text_w(BF_SMALL, v->duration) + 12;
				draw_rounded_box(c, (struct gfx_rect){ tx + thumb_w - dw - 6, ty + thumb_h - 22, dw, 18 },
				                 GFX_RGBA(10, 10, 14, 225), GFX_RGB(60, 60, 72));
				bf_draw(c, BF_SMALL, tx + thumb_w - dw, ty + thumb_h - 20,
				        v->duration, GFX_RGB(248, 250, 252));
			} else {
				draw_rounded_box(c, (struct gfx_rect){ tx + thumb_w - 30, ty + thumb_h - 22, 24, 18 },
				                 GFX_RGBA(220, 38, 38, 220), GFX_RGB(255, 255, 255));
				bf_draw(c, BF_SMALL, tx + thumb_w - 21, ty + thumb_h - 20, ">", GFX_RGB(255, 255, 255));
			}

			/* 2-line clamped bold title */
			draw_wrapped_lines(c, cr.x + 10, cr.y + thumb_h + 12, card_w - 20, 2,
			                   v->title[0] ? v->title : v->id, BF_BODY_BOLD,
			                   GFX_RGB(248, 250, 252), sy, ox, oy);

			if (show_author && v->author[0]) {
				char auth[48];
				snprintf(auth, sizeof(auth), "%.44s", v->author);
				bf_draw(c, BF_SMALL, ox + cr.x + 10, oy + cr.y + card_h - 34 - sy,
				        auth, GFX_RGB(203, 213, 225));
			}

			char meta[96];
			snprintf(meta, sizeof(meta), "%s%s%s",
			         v->views[0] ? v->views : "",
			         (v->views[0] && v->date[0]) ? "  |  " : "",
			         v->date);
			bf_draw(c, BF_SMALL, ox + cr.x + 10, oy + cr.y + card_h - 18 - sy,
			        meta, GFX_RGB(148, 163, 184));
		}
	}

	int rows = (t->yt_nvids + cols - 1) / cols;
	return y + rows * (card_h + gap) + 24;
}

static void paint_yt_home(struct app *a, struct tab *t, struct gfx_canvas *c, struct gfx_rect vr)
{
	int vw = vr.w - SCROLLBAR_W;
	int ox = vr.x, oy = vr.y;
	int sy = t->scroll_y;
	t->nhits = 0;

	gfx_fill(c, (struct gfx_rect){ ox, oy, vw, vr.h }, GFX_RGB(15, 15, 18));
	draw_yt_topbar(a, t, c, ox, oy, vw, sy, "Home");

	/* Category chips bar */
	int mx = 22;
	int y = 66;
	int cx = mx;
	for (int i = 0; i < 6; i++) {
		int cw = bf_text_w(BF_BODY_BOLD, YT_CATS[i].label) + 22;
		if (cx + cw > vw - mx) { cx = mx; y += 34; }
		struct gfx_rect pr = { cx, y, cw, 28 };
		int phit = add_hitbox(t, pr, HIT_YT_CAT, i, NULL);
		bool act = (t->yt_cat_idx == i);
		gfx_color bg = act ? GFX_RGB(248, 250, 252)
		             : (phit == a->hover_hit) ? GFX_RGB(50, 50, 62)
		             : GFX_RGB(32, 32, 40);
		gfx_color bd = act ? GFX_RGB(248, 250, 252)
		             : (phit == a->hover_hit) ? GFX_RGB(239, 68, 68)
		             : GFX_RGB(52, 52, 64);
		gfx_color fg = act ? GFX_RGB(15, 15, 20) : GFX_RGB(241, 245, 249);
		draw_rounded_box(c, (struct gfx_rect){ ox + pr.x, oy + pr.y - sy, pr.w, pr.h }, bg, bd);
		bf_draw(c, BF_BODY_BOLD, ox + pr.x + 11, oy + pr.y + 4 - sy, YT_CATS[i].label, fg);
		cx += cw + 8;
	}
	y += 40;

	t->content_h = draw_yt_video_grid(a, t, c, ox, oy, vw, vr.h, sy, y, true);
}

static void paint_yt_search(struct app *a, struct tab *t, struct gfx_canvas *c, struct gfx_rect vr)
{
	int vw = vr.w - SCROLLBAR_W;
	int ox = vr.x, oy = vr.y;
	int sy = t->scroll_y;
	t->nhits = 0;

	gfx_fill(c, (struct gfx_rect){ ox, oy, vw, vr.h }, GFX_RGB(15, 15, 18));
	draw_yt_topbar(a, t, c, ox, oy, vw, sy, "Search");

	int mx = 22;
	int cw = vw - mx * 2;
	int y = 66;
	draw_rounded_box(c, (struct gfx_rect){ ox + mx, oy + y - sy, cw, 40 },
	                 GFX_RGB(24, 24, 30), GFX_RGB(48, 48, 58));
	char hdr[144];
	snprintf(hdr, sizeof(hdr), "Results for \"%s\"  --  %d videos", t->yt_query, t->yt_nvids);
	bf_draw(c, BF_BODY_BOLD, ox + mx + 14, oy + y + 10 - sy, hdr, GFX_RGB(248, 250, 252));
	y += 52;

	t->content_h = draw_yt_video_grid(a, t, c, ox, oy, vw, vr.h, sy, y, true);
}

static void paint_yt_channel(struct app *a, struct tab *t, struct gfx_canvas *c, struct gfx_rect vr)
{
	int vw = vr.w - SCROLLBAR_W;
	int ox = vr.x, oy = vr.y;
	int sy = t->scroll_y;
	t->nhits = 0;

	gfx_fill(c, (struct gfx_rect){ ox, oy, vw, vr.h }, GFX_RGB(15, 15, 18));
	draw_yt_topbar(a, t, c, ox, oy, vw, sy, t->yt_handle[0] ? t->yt_handle : "Channel");

	int mx = 22;
	int cw = vw - mx * 2;
	int y = 66;
	draw_rounded_box(c, (struct gfx_rect){ ox + mx, oy + y - sy, cw, 64 },
	                 GFX_RGB(24, 24, 30), GFX_RGB(48, 48, 58));
	gfx_fill_circle(c, ox + mx + 34, oy + y + 32 - sy, 22, GFX_RGB(220, 38, 38));
	char init[2] = { (char)toupper((unsigned char)(t->yt_channel[0] ? t->yt_channel[0] : 'Y')), 0 };
	bf_draw(c, BF_H2, ox + mx + 26, oy + y + 18 - sy, init, GFX_RGB(255, 255, 255));
	bf_draw(c, BF_H2, ox + mx + 68, oy + y + 8 - sy, t->yt_channel, GFX_RGB(255, 255, 255));
	char info[96];
	snprintf(info, sizeof(info), "%s  |  %d latest videos loaded via HTTPS",
	         t->yt_handle[0] ? t->yt_handle : t->yt_channel_id, t->yt_nvids);
	bf_draw(c, BF_SMALL, ox + mx + 68, oy + y + 38 - sy, info, GFX_RGB(148, 163, 184));
	y += 78;

	t->content_h = draw_yt_video_grid(a, t, c, ox, oy, vw, vr.h, sy, y, false);
}

static void paint_yt_watch(struct app *a, struct tab *t, struct gfx_canvas *c, struct gfx_rect vr)
{
	int vw = vr.w - SCROLLBAR_W;
	int ox = vr.x, oy = vr.y;
	int sy = t->scroll_y;
	t->nhits = 0;

	gfx_fill(c, (struct gfx_rect){ ox, oy, vw, vr.h }, GFX_RGB(15, 15, 18));
	draw_yt_topbar(a, t, c, ox, oy, vw, sy, "Watch");

	int mx = 28;
	int pw = vw - mx * 2;
	if (pw > 640) { pw = 640; mx = (vw - pw) / 2; }
	int ph = (pw * 9) / 16;
	if (ph > 320) ph = 320;
	int y = 66;

	/* Cinema Video Player Frame (click anywhere on video to Play/Pause) */
	struct gfx_rect vid_r = { mx, y, pw, ph };
	add_hitbox(t, vid_r, HIT_YT_PLAY, 0, NULL);
	gfx_fill(c, (struct gfx_rect){ ox + mx, oy + y - sy, pw, ph + 48 }, GFX_RGB(0, 0, 0));

	bool drew_sb = false;
	int cur_frame = 0;
	int total_frames = t->yt_sb_cnt;
	int iv_ms = (t->yt_sb_iv_ms > 0) ? t->yt_sb_iv_ms : 2000;
	if (t->yt_sb_cnt > 0 && t->yt_sb_cols > 0 && t->yt_sb_rows > 0 &&
	    t->yt_sb_fw > 0 && t->yt_sb_fh > 0 && (t->yt_playing || t->yt_cur_ms > 0)) {
		cur_frame = t->yt_cur_ms / iv_ms;
		if (cur_frame >= t->yt_sb_cnt) cur_frame = t->yt_sb_cnt - 1;
		if (cur_frame < 0) cur_frame = 0;
		int per_sheet = t->yt_sb_cols * t->yt_sb_rows;
		int sheet_idx = cur_frame / per_sheet;
		int in_sheet = cur_frame % per_sheet;
		struct gfx_canvas *sb = yt_find_sb_sheet(t, sheet_idx);
		if (sb) {
			int fc = in_sheet % t->yt_sb_cols;
			int fr = in_sheet / t->yt_sb_cols;
			int sx0 = fc * t->yt_sb_fw;
			int sy0 = fr * t->yt_sb_fh;
			if (sx0 + t->yt_sb_fw <= sb->width && sy0 + t->yt_sb_fh <= sb->height) {
				blit_scaled_subrect(c, ox + mx, oy + y - sy, pw, ph,
				                    sb, sx0, sy0, t->yt_sb_fw, t->yt_sb_fh);
				drew_sb = true;
			}
		}
	}
	if (!drew_sb && t->yt_cur.img_idx >= 0 && t->yt_cur.img_idx < t->nimgs && t->imgs[t->yt_cur.img_idx]) {
		blit_scaled_canvas(c, ox + mx, oy + y - sy, pw, ph, t->imgs[t->yt_cur.img_idx]);
	}

	/* Status pill in top-right corner of video */
	if (t->yt_sb_cnt > 0) {
		char badge[40];
		if (t->yt_playing) snprintf(badge, sizeof(badge), "PLAYING %dx  |  F%d/%d", t->yt_speed, cur_frame + 1, total_frames);
		else if (t->yt_cur_ms > 0) snprintf(badge, sizeof(badge), "PAUSED  |  F%d/%d", cur_frame + 1, total_frames);
		else snprintf(badge, sizeof(badge), "STORYBOARD READY (%d F)", total_frames);
		int bw = bf_text_w(BF_SMALL, badge) + 14;
		draw_rounded_box(c, (struct gfx_rect){ ox + mx + pw - bw - 8, oy + y + 8 - sy, bw, 20 },
		                 t->yt_playing ? GFX_RGBA(220, 38, 38, 210) : GFX_RGBA(15, 15, 22, 210),
		                 t->yt_playing ? GFX_RGB(252, 165, 165) : GFX_RGB(72, 72, 88));
		bf_draw(c, BF_SMALL, ox + mx + pw - bw - 1, oy + y + 10 - sy, badge, GFX_RGB(255, 255, 255));
	}

	/* Center Play overlay button when paused */
	if (!t->yt_playing) {
		int pcx = ox + mx + pw / 2;
		int pcy = oy + y + ph / 2 - sy;
		draw_rounded_box(c, (struct gfx_rect){ pcx - 34, pcy - 22, 68, 44 },
		                 GFX_RGBA(220, 38, 38, 225), GFX_RGB(255, 255, 255));
		bf_draw(c, BF_H2, pcx - 8, pcy - 14, ">", GFX_RGB(255, 255, 255));
	}

	/* Interactive Transport Control Bar */
	int by_doc = y + ph;
	int by = oy + by_doc - sy;
	gfx_fill(c, (struct gfx_rect){ ox + mx, by, pw, 48 }, GFX_RGB(20, 20, 26));
	gfx_hline(c, ox + mx, by, pw, GFX_RGB(42, 42, 52));

	/* Scrubber Progress Bar (clickable HIT_YT_SEEK) */
	int dur_ms = (t->yt_dur_sec > 0) ? (t->yt_dur_sec * 1000) : (t->yt_sb_cnt * iv_ms);
	if (dur_ms < 1000) dur_ms = 1000;
	int track_x = mx + 12;
	int track_w = pw - 24;
	struct gfx_rect seek_r = { track_x, by_doc + 2, track_w, 14 };
	add_hitbox(t, seek_r, HIT_YT_SEEK, 0, NULL);

	int fill_w = (int)((int64_t)t->yt_cur_ms * track_w / dur_ms);
	if (fill_w < 0) fill_w = 0;
	if (fill_w > track_w) fill_w = track_w;
	gfx_fill(c, (struct gfx_rect){ ox + track_x, by + 6, track_w, 5 }, GFX_RGB(62, 62, 76));
	if (fill_w > 0)
		gfx_fill(c, (struct gfx_rect){ ox + track_x, by + 6, fill_w, 5 }, GFX_RGB(239, 68, 68));
	gfx_fill_circle(c, ox + track_x + fill_w, by + 8, 5, GFX_RGB(248, 113, 113));

	/* Buttons Row: [Play/Pause] [-10s] [+10s] [1x]  0:14 / 3:33 */
	int bx = mx + 12;
	int btn_y = by_doc + 18;
	struct gfx_rect pbtn = { bx, btn_y, 64, 24 };
	int phit = add_hitbox(t, pbtn, HIT_YT_PLAY, 0, NULL);
	draw_rounded_box(c, (struct gfx_rect){ ox + pbtn.x, oy + pbtn.y - sy, pbtn.w, pbtn.h },
	                 t->yt_playing ? GFX_RGB(44, 44, 56) : GFX_RGB(220, 38, 38),
	                 (phit == a->hover_hit) ? GFX_RGB(255, 255, 255) : GFX_RGB(82, 82, 98));
	const char *plbl = t->yt_playing ? "Pause" : "Play";
	int plw = bf_text_w(BF_SMALL, plbl);
	bf_draw(c, BF_SMALL, ox + pbtn.x + (pbtn.w - plw) / 2, oy + pbtn.y + 4 - sy,
	        plbl, GFX_RGB(255, 255, 255));
	bx += 70;

	struct gfx_rect rbtn = { bx, btn_y, 44, 24 };
	int rhit = add_hitbox(t, rbtn, HIT_YT_SKIP, -10, NULL);
	draw_rounded_box(c, (struct gfx_rect){ ox + rbtn.x, oy + rbtn.y - sy, rbtn.w, rbtn.h },
	                 (rhit == a->hover_hit) ? GFX_RGB(52, 52, 66) : GFX_RGB(32, 32, 42),
	                 GFX_RGB(68, 68, 82));
	bf_draw(c, BF_SMALL, ox + rbtn.x + 8, oy + rbtn.y + 4 - sy, "-10s", GFX_RGB(226, 232, 240));
	bx += 50;

	struct gfx_rect fbtn = { bx, btn_y, 46, 24 };
	int fhit = add_hitbox(t, fbtn, HIT_YT_SKIP, 10, NULL);
	draw_rounded_box(c, (struct gfx_rect){ ox + fbtn.x, oy + fbtn.y - sy, fbtn.w, fbtn.h },
	                 (fhit == a->hover_hit) ? GFX_RGB(52, 52, 66) : GFX_RGB(32, 32, 42),
	                 GFX_RGB(68, 68, 82));
	bf_draw(c, BF_SMALL, ox + fbtn.x + 7, oy + fbtn.y + 4 - sy, "+10s", GFX_RGB(226, 232, 240));
	bx += 52;

	struct gfx_rect spbtn = { bx, btn_y, 38, 24 };
	int sphit = add_hitbox(t, spbtn, HIT_YT_SPEED, 0, NULL);
	draw_rounded_box(c, (struct gfx_rect){ ox + spbtn.x, oy + spbtn.y - sy, spbtn.w, spbtn.h },
	                 (sphit == a->hover_hit) ? GFX_RGB(52, 52, 66) : GFX_RGB(32, 32, 42),
	                 (t->yt_speed > 1) ? GFX_RGB(239, 68, 68) : GFX_RGB(68, 68, 82));
	char splbl[8];
	snprintf(splbl, sizeof(splbl), "%dx", t->yt_speed > 0 ? t->yt_speed : 1);
	int splw = bf_text_w(BF_SMALL, splbl);
	bf_draw(c, BF_SMALL, ox + spbtn.x + (spbtn.w - splw) / 2, oy + spbtn.y + 4 - sy,
	        splbl, GFX_RGB(248, 250, 252));
	bx += 48;

	char cur_s[16], tot_s[16], tmeta[96];
	format_yt_time(t->yt_cur_ms / 1000, cur_s, sizeof(cur_s));
	format_yt_time(dur_ms / 1000, tot_s, sizeof(tot_s));
	if (t->yt_sb_cnt > 0) {
		snprintf(tmeta, sizeof(tmeta), "%s / %s  |  Storyboard Video (Space: Play, <-/->: Seek)", cur_s, tot_s);
	} else {
		snprintf(tmeta, sizeof(tmeta), "%s / %s  |  HQ Poster Preview", cur_s, tot_s);
	}
	bf_draw(c, BF_SMALL, ox + bx, oy + btn_y + 4 - sy, tmeta, GFX_RGB(203, 213, 225));

	/* Title */
	y += ph + 60;
	y = draw_wrapped_lines(c, mx, y, pw, 2,
	                       t->yt_cur.title[0] ? t->yt_cur.title : t->yt_cur.id,
	                       BF_H2, GFX_RGB(255, 255, 255), sy, ox, oy);
	y += 10;

	/* Channel row (clickable channel link) + Views + Duration */
	gfx_fill_circle(c, ox + mx + 16, oy + y + 16 - sy, 15, GFX_RGB(220, 38, 38));
	char cinit[2] = { (char)toupper((unsigned char)(t->yt_cur.author[0] ? t->yt_cur.author[0] : 'Y')), 0 };
	int ciw = bf_text_w(BF_BODY_BOLD, cinit);
	bf_draw(c, BF_BODY_BOLD, ox + mx + 16 - ciw / 2, oy + y + 6 - sy, cinit, GFX_RGB(255, 255, 255));

	const char *aname = t->yt_cur.author[0] ? t->yt_cur.author : "YouTube";
	int aw = bf_text_w(BF_BODY_BOLD, aname);
	if (t->yt_cur.channel_id[0]) {
		char curl[URL_MAX];
		snprintf(curl, sizeof(curl), "https://www.youtube.com/channel/%s", t->yt_cur.channel_id);
		struct gfx_rect cr = { mx + 38, y + 2, aw + 16, 28 };
		int chit = add_hitbox(t, cr, HIT_URL, 0, curl);
		draw_rounded_box(c, (struct gfx_rect){ ox + cr.x, oy + cr.y - sy, cr.w, cr.h },
		                 (chit == a->hover_hit) ? GFX_RGB(42, 42, 54) : GFX_RGB(28, 28, 36),
		                 (chit == a->hover_hit) ? GFX_RGB(239, 68, 68) : GFX_RGB(52, 52, 64));
		bf_draw(c, BF_BODY_BOLD, ox + cr.x + 8, oy + cr.y + 4 - sy, aname, GFX_RGB(248, 250, 252));
	} else {
		bf_draw(c, BF_BODY_BOLD, ox + mx + 40, oy + y + 6 - sy, aname, GFX_RGB(248, 250, 252));
	}

	char vmeta[96];
	snprintf(vmeta, sizeof(vmeta), "%s%s%s",
	         t->yt_cur.views[0] ? t->yt_cur.views : "",
	         (t->yt_cur.views[0] && t->yt_cur.duration[0]) ? "  |  " : "",
	         t->yt_cur.duration[0] ? t->yt_cur.duration : t->yt_cur.id);
	int vmw = bf_text_w(BF_SMALL, vmeta);
	int vmx = mx + pw - vmw;
	if (vmx < mx + 64 + aw) vmx = mx + 64 + aw;
	bf_draw(c, BF_SMALL, ox + vmx, oy + y + 9 - sy, vmeta, GFX_RGB(148, 163, 184));
	y += 42;

	/* Description Card */
	if (t->yt_cur.desc[0]) {
		int end_y = draw_wrapped_lines(NULL, mx + 14, y + 12, pw - 28, 8,
		                               t->yt_cur.desc, BF_BODY, GFX_RGB(203, 213, 225), sy, ox, oy);
		int box_h = (end_y - y) + 14;
		if (box_h < 56) box_h = 56;
		draw_rounded_box(c, (struct gfx_rect){ ox + mx, oy + y - sy, pw, box_h },
		                 GFX_RGB(24, 24, 30), GFX_RGB(48, 48, 58));
		draw_wrapped_lines(c, mx + 14, y + 12, pw - 28, 8,
		                   t->yt_cur.desc, BF_BODY, GFX_RGB(203, 213, 225), sy, ox, oy);
		y += box_h + 16;
	}
	t->content_h = y + 28;
}

#define DEVTOOLS_H 186

static void paint_devtools(struct app *a, struct tab *t, struct gfx_canvas *c, struct gfx_rect dr)
{
	/* Chromium-style dark DevTools drawer */
	gfx_fill(c, dr, GFX_RGB(15, 23, 42));
	gfx_hline(c, dr.x, dr.y, dr.w, GFX_RGB(56, 189, 248));
	gfx_fill(c, (struct gfx_rect){ dr.x, dr.y + 1, dr.w, 24 }, GFX_RGB(30, 41, 59));
	gfx_hline(c, dr.x, dr.y + 25, dr.w, GFX_RGB(51, 65, 85));

	static const char *const TABS[3] = { "Console", "Elements", "Source" };
	int tx = dr.x + 8;
	for (int i = 0; i < 3; i++) {
		int tw = 78;
		bool act = (a->devtools_tab == i);
		gfx_fill(c, (struct gfx_rect){ tx, dr.y + 3, tw, 21 },
		         act ? GFX_RGB(15, 23, 42) : GFX_RGB(30, 41, 59));
		if (act) gfx_hline(c, tx, dr.y + 23, tw, GFX_RGB(56, 189, 248));
		gfx_text(c, tx + 10, dr.y + 7, TABS[i],
		         act ? GFX_RGB(56, 189, 248) : GFX_RGB(148, 163, 184), 1);
		tx += tw + 4;
	}

	char meta[64];
	snprintf(meta, sizeof(meta), "DOM:%d Box:%d CSS:%d", t->nnodes, t->nboxes, t->ncss);
	gfx_text(c, dr.x + dr.w - 205, dr.y + 7, meta, GFX_RGB(148, 163, 184), 1);
	draw_rounded_box(c, (struct gfx_rect){ dr.x + dr.w - 26, dr.y + 4, 20, 18 },
	                 GFX_RGB(51, 65, 85), GFX_RGB(100, 116, 139));
	gfx_text(c, dr.x + dr.w - 19, dr.y + 7, "x", GFX_RGB(248, 250, 252), 1);

	int by = dr.y + 30;
	int bh = dr.h - 32;

	if (a->devtools_tab == 0) {
		/* Console log + interactive JS REPL */
		int prompt_h = 26;
		int log_h = bh - prompt_h - 4;
		int max_lines = log_h / 16;
		if (max_lines < 1) max_lines = 1;
		int start = t->nconsole > max_lines ? (t->nconsole - max_lines) : 0;
		if (t->nconsole == 0) {
			gfx_text(c, dr.x + 10, by + 2,
			         "BabraiChromium JS Console -- click prompt below, type JS & press Enter",
			         GFX_RGB(100, 116, 139), 1);
		}
		for (int i = start; i < t->nconsole; i++) {
			int ly = by + (i - start) * 16;
			uint8_t k = t->console_kind[i];
			gfx_color col = (k == 1) ? GFX_RGB(125, 211, 252)
			              : (k == 2) ? GFX_RGB(74, 222, 128)
			                         : GFX_RGB(226, 232, 240);
			const char *pfx = (k == 1) ? "> " : (k == 2) ? "< " : "  ";
			char line[136];
			snprintf(line, sizeof(line), "%s%.104s", pfx, t->console_lines[i]);
			gfx_text(c, dr.x + 10, ly, line, col, 1);
		}
		int py = dr.y + dr.h - prompt_h;
		gfx_fill(c, (struct gfx_rect){ dr.x + 4, py, dr.w - 8, prompt_h - 3 },
		         a->repl_focused ? GFX_RGB(2, 18, 36) : GFX_RGB(20, 30, 48));
		gfx_outline(c, (struct gfx_rect){ dr.x + 4, py, dr.w - 8, prompt_h - 3 },
		            a->repl_focused ? GFX_RGB(56, 189, 248) : GFX_RGB(51, 65, 85));
		gfx_text(c, dr.x + 10, py + 5, ">", GFX_RGB(56, 189, 248), 1);
		if (a->repl_buf[0]) {
			gfx_text(c, dr.x + 24, py + 5, a->repl_buf, GFX_RGB(248, 250, 252), 1);
		} else {
			gfx_text(c, dr.x + 24, py + 5, "Type JS expression (e.g. 2+2, inc(), document.title='Hi')...",
			         GFX_RGB(100, 116, 139), 1);
		}
		if (a->repl_focused) {
			int cx = dr.x + 24 + (int)strlen(a->repl_buf) * GFX_CELL_W;
			if (cx < dr.x + dr.w - 12)
				gfx_vline(c, cx, py + 4, 15, GFX_RGB(56, 189, 248));
		}
	} else if (a->devtools_tab == 1) {
		/* Elements DOM inspector */
		int max_lines = bh / 15;
		int row = 0, depth = 0;
		for (int i = 0; i < t->nnodes && row < max_lines; i++) {
			struct doc_node *nd = &t->nodes[i];
			char line[128];
			int ind = depth * 12;
			if (ind > 72) ind = 72;
			if (nd->kind == NODE_BOX_OPEN && nd->box_idx >= 0 && nd->box_idx < t->nboxes && t->boxes) {
				struct css_box *bx = &t->boxes[nd->box_idx];
				snprintf(line, sizeof(line), "<div%s%s%s%s>",
				         bx->id[0] ? "#" : "", bx->id,
				         bx->is_flex ? " display:flex" : "",
				         bx->hidden ? " [hidden]" : "");
				gfx_text(c, dr.x + 10 + ind, by + row * 15, line, GFX_RGB(125, 211, 252), 1);
				depth++;
				row++;
			} else if (nd->kind == NODE_BOX_CLOSE) {
				if (depth > 0) depth--;
			} else if (nd->kind == NODE_RUN && nd->text && nd->text[0]) {
				snprintf(line, sizeof(line), "<text%s%s> \"%.56s\"",
				         nd->id[0] ? "#" : "", nd->id, nd->text);
				gfx_text(c, dr.x + 10 + ind, by + row * 15, line, GFX_RGB(226, 232, 240), 1);
				row++;
			} else if (nd->kind == NODE_INPUT && nd->input_idx >= 0 && nd->input_idx < t->ninputs) {
				struct html_input *inp = &t->inputs[nd->input_idx];
				snprintf(line, sizeof(line), "<input%s%s value=\"%.32s\"%s>",
				         inp->id[0] ? "#" : "", inp->id, inp->value,
				         inp->onclick[0] ? " onclick" : "");
				gfx_text(c, dr.x + 10 + ind, by + row * 15, line, GFX_RGB(250, 204, 21), 1);
				row++;
			} else if (nd->kind == NODE_IMG && nd->img_idx >= 0 && nd->img_idx < t->nimgs && t->imgs[nd->img_idx]) {
				snprintf(line, sizeof(line), "<img %dx%d>",
				         t->imgs[nd->img_idx]->width, t->imgs[nd->img_idx]->height);
				gfx_text(c, dr.x + 10 + ind, by + row * 15, line, GFX_RGB(74, 222, 128), 1);
				row++;
			}
		}
	} else {
		/* Source viewer */
		if (!t->raw_html || !t->raw_html[0]) {
			gfx_text(c, dr.x + 10, by + 4, "(No HTML source available for this page)", GFX_RGB(148, 163, 184), 1);
		} else {
			int max_lines = bh / 15;
			int max_cols = (dr.w - 24) / GFX_CELL_W;
			if (max_cols > 110) max_cols = 110;
			const char *p = t->raw_html;
			int row = 0;
			while (*p && row < max_lines) {
				char line[120];
				int n = 0;
				while (*p && *p != '\n' && n < max_cols) {
					char ch = *p++;
					if (ch >= 32 && ch < 127) line[n++] = ch;
					else if (ch == '\t') line[n++] = ' ';
				}
				while (*p && *p != '\n') p++;
				if (*p == '\n') p++;
				line[n] = 0;
				gfx_text(c, dr.x + 10, by + row * 15, line,
				         (line[0] == '<') ? GFX_RGB(125, 211, 252) : GFX_RGB(203, 213, 225), 1);
				row++;
			}
		}
	}
}

static void vp_paint(struct ui_widget *w, struct gfx_canvas *c, void *arg)
{
	struct app *a = arg;
	struct tab *t = &a->tabs[a->cur];
	struct gfx_rect vr = w->r;
	if (vr.w <= SCROLLBAR_W || vr.h <= 0) return;

	struct gfx_rect page_r = vr;
	if (a->devtools_open && vr.h > DEVTOOLS_H + 80) {
		page_r.h = vr.h - DEVTOOLS_H;
	}

	gfx_set_clip(c, page_r);
	if (t->mode == PAGE_START) paint_start_page(a, t, c, page_r);
	else if (t->mode == PAGE_SETTINGS) paint_settings_page(a, t, c, page_r);
	else if (t->mode == PAGE_YT_HOME) paint_yt_home(a, t, c, page_r);
	else if (t->mode == PAGE_YT_SEARCH) paint_yt_search(a, t, c, page_r);
	else if (t->mode == PAGE_YT_CHANNEL) paint_yt_channel(a, t, c, page_r);
	else if (t->mode == PAGE_YT_WATCH) paint_yt_watch(a, t, c, page_r);
	else if (t->mode == PAGE_ERROR) paint_error_page(a, t, c, page_r);
	else paint_web_page(a, t, c, page_r);

	clamp_scroll(t, page_r.h);

	int sbx = page_r.x + page_r.w - SCROLLBAR_W;
	bool light = (t->mode == PAGE_WEB || t->mode == PAGE_ERROR || t->mode == PAGE_START || t->mode == PAGE_SETTINGS);
	gfx_fill(c, (struct gfx_rect){ sbx, page_r.y, SCROLLBAR_W, page_r.h },
	         light ? GFX_RGB(241, 245, 249) : GFX_RGB(12, 24, 42));
	gfx_vline(c, sbx, page_r.y, page_r.h,
	          light ? GFX_RGB(203, 213, 225) : GFX_RGB(30, 58, 95));

	if (t->content_h > page_r.h) {
		int th = (page_r.h * page_r.h) / t->content_h;
		if (th < 24) th = 24;
		int max_s = t->content_h - page_r.h;
		int ty = page_r.y + (t->scroll_y * (page_r.h - th)) / (max_s > 0 ? max_s : 1);
		draw_rounded_box(c, (struct gfx_rect){ sbx + 2, ty + 1, SCROLLBAR_W - 4, th - 2 },
		                 GFX_RGB(97, 85, 216), GFX_RGB(139, 92, 246));
	}

	/* Floating Find-in-Page bar (Ctrl+F) with live match counter */
	if (a->find_open) {
		struct gfx_rect fr = { page_r.x + page_r.w - SCROLLBAR_W - 252, page_r.y + 8, 244, 28 };
		draw_rounded_box(c, fr, GFX_RGB(255, 243, 205), GFX_RGB(217, 164, 65));
		char fl[96];
		if (a->find_buf[0])
			snprintf(fl, sizeof(fl), "Find: %.16s| (%d)", a->find_buf, a->find_matches);
		else
			snprintf(fl, sizeof(fl), "Find in page...");
		gfx_text(c, fr.x + 8, fr.y + 7, fl, GFX_RGB(32, 33, 36), 1);
	}

	/* Floating BabraiBrowser Menu popup (matching chrome.css #menu-popup + app-menu.js) */
	if (a->menu_open) {
		static const char *const ITEMS[9] = {
			"New Tab              Ctrl+T",
			"Find in Page         Ctrl+F",
			"Bookmarks",
			"Downloads",
			"Toggle DevTools      Ctrl+K",
			"View Page Source     Ctrl+U",
			"Settings",
			"About BabraiBrowser",
			"Clear Browsing Data"
		};
		int mw = 216, mh = 9 * 24 + 12;
		struct gfx_rect mr = { page_r.x + page_r.w - SCROLLBAR_W - mw - 6, page_r.y + 6, mw, mh };
		gfx_fill(c, (struct gfx_rect){ mr.x + 3, mr.y + 3, mr.w, mr.h }, GFX_RGBA(15, 23, 42, 42));
		draw_rounded_box(c, mr, GFX_RGB(255, 255, 255), GFX_RGB(205, 208, 212));
		for (int i = 0; i < 9; i++) {
			gfx_text(c, mr.x + 12, mr.y + 8 + i * 24, ITEMS[i],
			         (i == 8) ? GFX_RGB(217, 48, 37) : GFX_RGB(32, 33, 36), 1);
		}
	}

	gfx_set_clip(c, vr);
	if (a->devtools_open && vr.h > DEVTOOLS_H + 80) {
		struct gfx_rect dr = { vr.x, vr.y + page_r.h, vr.w, DEVTOOLS_H };
		paint_devtools(a, t, c, dr);
	}
}

static int hit_test(struct tab *t, int x, int y)
{
	if (!t->hits) return -1;
	int dy = y + t->scroll_y;
	for (int i = 0; i < t->nhits; i++) {
		if (gfx_contains(t->hits[i].r, x, dy)) return i;
	}
	return -1;
}

static void vp_mouse(struct ui_widget *w, enum ui_mouse what, int x, int y, int buttons, void *arg)
{
	struct app *a = arg;
	struct tab *t = &a->tabs[a->cur];
	int vw = w->r.w, vh = w->r.h;
	int page_h = (a->devtools_open && vh > DEVTOOLS_H + 80) ? (vh - DEVTOOLS_H) : vh;
	(void)buttons;

	if (what == UI_PRESS) {
		/* Clicks inside floating Menu popup */
		if (a->menu_open) {
			int mw = 216, mh = 9 * 24 + 12;
			int mx0 = vw - SCROLLBAR_W - mw - 6, my0 = 6;
			a->menu_open = false;
			if (x >= mx0 && x < mx0 + mw && y >= my0 && y < my0 + mh) {
				int idx = (y - my0 - 6) / 24;
				if (idx == 0) { open_new_tab(a, "babrai://start"); return; }
				if (idx == 1) { a->find_open = true; ui_focus(w); ui_redraw(w); return; }
				if (idx == 2) { navigate(a, "babrai://bookmarks", true); return; }
				if (idx == 3) { navigate(a, "babrai://downloads", true); return; }
				if (idx == 4) { a->devtools_open = !a->devtools_open; a->repl_focused = a->devtools_open && a->devtools_tab == 0; refresh_ui(a); return; }
				if (idx == 5) { a->devtools_open = true; a->devtools_tab = 2; a->repl_focused = false; refresh_ui(a); return; }
				if (idx == 6) { navigate(a, "babrai://settings", true); return; }
				if (idx == 7) { navigate(a, "babrai://about", true); return; }
				if (idx == 8) {
					http_clear_cookies(); http_clear_dns_cache(); g_ls_count = 0; a->nrecent = 0;
					snprintf(a->clear_msg, sizeof(a->clear_msg), "Cookies, DNS cache, storage & recent cleared.");
					snprintf(t->status, sizeof(t->status), "Browsing data cleared.");
					refresh_ui(a);
					return;
				}
			}
			ui_redraw(w);
			return;
		}
		/* Clicks inside the Chromium DevTools drawer */
		if (a->devtools_open && vh > DEVTOOLS_H + 80 && y >= page_h) {
			int dy = y - page_h;
			t->active_input = -1;
			ui_focus(w);
			if (dy < 26) {
				if (x >= vw - 28) {
					a->devtools_open = false;
					a->repl_focused = false;
				} else if (x >= 8 && x < 8 + 78) {
					a->devtools_tab = 0;
				} else if (x >= 90 && x < 90 + 78) {
					a->devtools_tab = 1;
					a->repl_focused = false;
				} else if (x >= 172 && x < 172 + 78) {
					a->devtools_tab = 2;
					a->repl_focused = false;
				}
			} else if (a->devtools_tab == 0) {
				a->repl_focused = true;
			}
			ui_redraw(w);
			return;
		}
		a->repl_focused = false;
		if (x >= vw - SCROLLBAR_W && t->content_h > page_h) {
			a->dragging_sb = true;
			int max_s = t->content_h - page_h;
			t->scroll_y = (y * max_s) / (page_h > 1 ? page_h : 1);
			clamp_scroll(t, page_h);
			ui_redraw(w);
			return;
		}
		int hi = hit_test(t, x, y);
		if (hi >= 0) {
			struct hitbox hb = t->hits[hi];
			if (hb.kind != HIT_YT_SEARCH_BOX) a->yt_search_focused = false;
			if (hb.kind == HIT_URL && hb.url[0]) {
				navigate(a, hb.url, true);
			} else if (hb.kind == HIT_FOCUS_URL) {
				ui_focus(a->url_entry);
			} else if (hb.kind == HIT_TOGGLE_SHIELD) {
				a->shield_on = !a->shield_on;
				refresh_ui(a);
			} else if (hb.kind == HIT_INPUT) {
				t->active_input = hb.ref;
				ui_focus(w);
				ui_redraw(w);
			} else if (hb.kind == HIT_CHECK && hb.ref >= 0 && hb.ref < t->ninputs) {
				t->inputs[hb.ref].checked = !t->inputs[hb.ref].checked;
				ui_redraw(w);
			} else if (hb.kind == HIT_SUBMIT) {
				submit_form(a, t, hb.ref);
			} else if (hb.kind == HIT_JS && hb.url[0]) {
				tab_init_js(t);
				if (t->js) js_eval(t->js, hb.url, strlen(hb.url));
				refresh_ui(a);
			} else if (hb.kind == HIT_SET_SEARCH && hb.ref >= 0 && hb.ref < 4) {
				a->search_idx = hb.ref;
				snprintf(t->status, sizeof(t->status), "Search engine set to %s", SEARCH_PRESETS[a->search_idx].label);
				refresh_ui(a);
			} else if (hb.kind == HIT_CLEAR_DATA) {
				http_clear_cookies();
				http_clear_dns_cache();
				g_ls_count = 0;
				a->nrecent = 0;
				snprintf(a->clear_msg, sizeof(a->clear_msg), "Cookies, DNS cache, storage & recent cleared.");
				snprintf(t->status, sizeof(t->status), "Browsing data cleared.");
				refresh_ui(a);
			} else if (hb.kind == HIT_YT_SEARCH_BOX) {
				a->yt_search_focused = true;
				ui_focus(w);
				ui_redraw(w);
			} else if (hb.kind == HIT_YT_SEARCH_GO) {
				yt_open_search(a, a->yt_search_buf);
			} else if (hb.kind == HIT_YT_CAT && hb.ref >= 0 && hb.ref < 6) {
				yt_select_cat(a, hb.ref);
			} else if (hb.kind == HIT_YT_PLAY) {
				yt_toggle_play(a, t);
			} else if (hb.kind == HIT_YT_SEEK) {
				int rel_x = x - hb.r.x;
				if (rel_x < 0) rel_x = 0;
				if (rel_x > hb.r.w) rel_x = hb.r.w;
				int iv = (t->yt_sb_iv_ms > 0) ? t->yt_sb_iv_ms : 2000;
				int dur_ms = (t->yt_dur_sec > 0) ? (t->yt_dur_sec * 1000) : (t->yt_sb_cnt * iv);
				int target_ms = (hb.r.w > 0 && dur_ms > 0)
				              ? (int)((int64_t)rel_x * dur_ms / hb.r.w) : 0;
				yt_seek_ms(a, t, target_ms);
			} else if (hb.kind == HIT_YT_SKIP) {
				yt_seek_ms(a, t, t->yt_cur_ms + hb.ref * 1000);
			} else if (hb.kind == HIT_YT_SPEED) {
				if (t->yt_speed <= 1) t->yt_speed = 2;
				else if (t->yt_speed == 2) t->yt_speed = 4;
				else t->yt_speed = 1;
				ui_redraw(w);
			}
		} else {
			a->yt_search_focused = false;
			t->active_input = -1;
			ui_focus(w);
			ui_redraw(w);
		}
	} else if (what == UI_DRAG && a->dragging_sb) {
		int max_s = t->content_h - vh;
		t->scroll_y = (y * max_s) / (vh > 1 ? vh : 1);
		clamp_scroll(t, vh);
		ui_redraw(w);
	} else if (what == UI_RELEASE) {
		a->dragging_sb = false;
	} else if (what == UI_MOVE) {
		int hi = (x < vw - SCROLLBAR_W) ? hit_test(t, x, y) : -1;
		if (hi != a->hover_hit) {
			a->hover_hit = hi;
			if (hi >= 0 && t->hits[hi].kind == HIT_URL && t->hits[hi].url[0]) {
				ui_set_text(a->status_lbl, t->hits[hi].url);
			} else {
				ui_set_text(a->status_lbl, t->status);
			}
			ui_redraw(w);
		}
	}
}

static bool vp_key(struct ui_widget *w, int key, void *arg)
{
	struct app *a = arg;
	struct tab *t = &a->tabs[a->cur];
	int vh = (a->devtools_open && w->r.h > DEVTOOLS_H + 80) ? (w->r.h - DEVTOOLS_H) : w->r.h;

	/* Find-in-Page typing (Ctrl+F) */
	if (a->find_open) {
		size_t fl = strlen(a->find_buf);
		if (key == 0x1B) { a->find_open = false; ui_redraw(w); return true; }
		if (key == '\b' || key == 0x7F) {
			if (fl > 0) a->find_buf[fl - 1] = 0;
			ui_redraw(w);
			return true;
		}
		if (key >= 32 && key < 127) {
			if (fl + 1 < sizeof(a->find_buf)) { a->find_buf[fl] = (char)key; a->find_buf[fl + 1] = 0; }
			ui_redraw(w);
			return true;
		}
	}

	/* DevTools Console REPL input */
	if (a->devtools_open && a->devtools_tab == 0 && a->repl_focused) {
		size_t rl = strlen(a->repl_buf);
		if (key == 0x1B) { a->repl_focused = false; ui_redraw(w); return true; }
		if (key == '\b' || key == 0x7F) {
			if (rl > 0) a->repl_buf[rl - 1] = 0;
			ui_redraw(w);
			return true;
		}
		if (key == '\r' || key == '\n') {
			if (rl > 0) {
				tab_console_push(t, 1, a->repl_buf);
				tab_init_js(t);
				if (t->js) {
					js_eval(t->js, a->repl_buf, rl);
					if (t->js->has_last) {
						char out[128];
						js_to_str(t->js, t->js->last_val, out, sizeof(out));
						tab_console_push(t, 2, out);
					}
				}
				a->repl_buf[0] = 0;
				refresh_ui(a);
			}
			return true;
		}
		if (key >= 32 && key < 127) {
			if (rl + 1 < sizeof(a->repl_buf)) { a->repl_buf[rl] = (char)key; a->repl_buf[rl + 1] = 0; }
			ui_redraw(w);
			return true;
		}
	}

	/* In-page YouTube Search Bar typing */
	if (a->yt_search_focused) {
		size_t yl = strlen(a->yt_search_buf);
		if (key == 0x1B) { a->yt_search_focused = false; ui_redraw(w); return true; }
		if (key == '\r' || key == '\n') {
			a->yt_search_focused = false;
			yt_open_search(a, a->yt_search_buf);
			return true;
		}
		if (key == '\b' || key == 0x7F) {
			if (yl > 0) a->yt_search_buf[yl - 1] = 0;
			ui_redraw(w);
			return true;
		}
		if (key >= 32 && key < 127) {
			if (yl + 1 < sizeof(a->yt_search_buf)) {
				a->yt_search_buf[yl] = (char)key;
				a->yt_search_buf[yl + 1] = 0;
			}
			ui_redraw(w);
			return true;
		}
	}

	/* If an HTML <input> on the page is focused, type directly into it! */
	if (t->mode == PAGE_WEB && t->active_input >= 0 && t->active_input < t->ninputs) {
		struct html_input *inp = &t->inputs[t->active_input];
		size_t len = strlen(inp->value);
		if (key == '\r' || key == '\n') {
			submit_form(a, t, inp->form_idx);
			return true;
		}
		if (key == 0x1B) { /* Escape */
			t->active_input = -1;
			ui_redraw(w);
			return true;
		}
		if (key == '\b' || key == 0x7F) {
			if (len > 0) { inp->value[len - 1] = 0; ui_redraw(w); }
			return true;
		}
		if (key >= 32 && key < 127) {
			if (len + 1 < sizeof(inp->value)) {
				inp->value[len] = (char)key;
				inp->value[len + 1] = 0;
				ui_redraw(w);
			}
			return true;
		}
	}

	/* YouTube Watch player keyboard shortcuts */
	if (t->mode == PAGE_YT_WATCH) {
		if (key == ' ') { yt_toggle_play(a, t); return true; }
		if (key == ZKT_KEY_LEFT) { yt_seek_ms(a, t, t->yt_cur_ms - 10000); return true; }
		if (key == ZKT_KEY_RIGHT) { yt_seek_ms(a, t, t->yt_cur_ms + 10000); return true; }
		if (key == 's' || key == 'S') {
			if (t->yt_speed <= 1) t->yt_speed = 2;
			else if (t->yt_speed == 2) t->yt_speed = 4;
			else t->yt_speed = 1;
			ui_redraw(w);
			return true;
		}
	}

	if (key == ZKT_KEY_DOWN || key == 'j') t->scroll_y += 32;
	else if (key == ZKT_KEY_UP || key == 'k') t->scroll_y -= 32;
	else if (key == ZKT_KEY_PGDN || key == ' ') t->scroll_y += vh - 40;
	else if (key == ZKT_KEY_PGUP) t->scroll_y -= vh - 40;
	else if (key == ZKT_KEY_HOME) t->scroll_y = 0;
	else if (key == ZKT_KEY_END) t->scroll_y = t->content_h;
	else return false;

	clamp_scroll(t, vh);
	ui_redraw(w);
	return true;
}

static const struct ui_custom VP_OPS = {
	.paint = vp_paint,
	.key = vp_key,
	.mouse = vp_mouse,
	.resized = NULL,
	.focusable = true,
};

/* --- Built-in HTML5 Showcase Page (babrai://htmltest) --- */

static const char HTML_SHOWCASE[] =
	"<html><head><title>HTML5 Showcase</title></head><body>"
	"<h1>BabraiBrowser HTML5 &amp; CSS Engine</h1>"
	"<p>Full <b>bold</b>, <i>italic</i>, <u>underline</u>, <s>strikethrough</s>, "
	"<code>inline code</code>, <mark>highlighted</mark>, and "
	"<span style=\"color:#dc2626;font-weight:bold\">CSS colored</span> text flowing inline with "
	"<a href=\"https://www.google.com/\">live HTTPS links</a>!</p>"
	"<h2>Interactive Search Form (Live DuckDuckGo)</h2>"
	"<form action=\"https://html.duckduckgo.com/html/\" method=\"get\">"
	"<input type=\"text\" name=\"q\" placeholder=\"Type a query and press Enter...\">"
	"<input type=\"checkbox\" name=\"kl\" value=\"us-en\" checked> Safe search "
	"<input type=\"submit\" value=\"Search DuckDuckGo\"></form>"
	"<h2>HTML Tables &amp; Lists</h2>"
	"<table><tr><th>Feature</th><th>Status</th><th>Protocol / Format</th></tr>"
	"<tr><td>TLS 1.3 HTTPS</td><td>Active</td><td>X25519 + ChaCha20-Poly1305</td></tr>"
	"<tr><td>Images</td><td>Active</td><td>PNG, GIF87a/89a, BMP</td></tr>"
	"<tr><td>HTML5 Layout</td><td>Active</td><td>Inline flow, Tables, Forms, CSS</td></tr></table>"
	"<ol><li>Ordered item one with <b>rich formatting</b></li>"
	"<li>Ordered item two with <a href=\"https://example.com/\">Example.com</a></li></ol>"
	"<blockquote>Frutiger Aero meets native freestanding C on ManiOS 0.31.0!</blockquote>"
	"<pre>GET / HTTP/1.1\nHost: www.google.com\nTLS: 1.3 (RFC 8446)</pre>"
	"</body></html>";

/* --- Navigation & Tab Management --- */

static void refresh_ui(struct app *a)
{
	struct tab *t = &a->tabs[a->cur];
	for (int i = 0; i < MAX_TABS; i++) {
		if (i < a->ntabs) {
			char label[24];
			snprintf(label, sizeof(label), "%s%.14s",
			         i == a->cur ? "> " : "", a->tabs[i].title);
			ui_set_text(a->tab_btns[i], label);
			ui_set_visible(a->tab_btns[i], true);
		} else {
			ui_set_visible(a->tab_btns[i], false);
		}
	}
	ui_set_text(a->url_entry, t->url);
	ui_set_text(a->status_lbl, t->status);

	char shost[128];
	shost[0] = 0;
	extract_host(t->url, shost, sizeof(shost));
	if (t->babrai_ca) ui_set_text(a->btn_sec, "BabraiCA");
	else if (private_tld_kind(shost)) ui_set_text(a->btn_sec, "BABRAI");
	else if (strncmp(t->url, "https://", 8) == 0) ui_set_text(a->btn_sec, "HTTPS");
	else if (strncmp(t->url, "http://", 7) == 0) ui_set_text(a->btn_sec, "HTTP");
	else ui_set_text(a->btn_sec, "CORE");

	char sh[24];
	snprintf(sh, sizeof(sh), "Shield:%s(%d)", a->shield_on ? "ON" : "OFF", a->blocked_count);
	ui_set_text(a->btn_shield, sh);
	ui_set_text(a->btn_devtools, a->devtools_open ? "*Dev" : "Dev");

	bool marked = false;
	for (int i = 0; i < a->nmarks; i++) {
		if (strcmp(a->marks[i].url, t->url) == 0) { marked = true; break; }
	}
	ui_set_text(a->btn_mark, marked ? "*Saved" : "+Mark");

	char wtitle[80];
	snprintf(wtitle, sizeof(wtitle), "%.40s - BabraiBrowser", t->title);
	ui_set_title(a->ui, wtitle);
	a->hover_hit = -1;
	yt_sync_timer(a);
	ui_redraw(a->viewport);
}

/* --- Native YouTube Home, Search, Channel & Playable Watch Loader --- */

static bool xml_extract_tag(const char *xml, const char *open_tag, const char *close_tag,
                            char *out, size_t cap)
{
	const char *s = strstr(xml, open_tag);
	if (!s) return false;
	s += strlen(open_tag);
	const char *e = strstr(s, close_tag);
	if (!e) return false;
	size_t n = (size_t)(e - s);
	if (n >= cap) n = cap - 1;
	char tmp[512];
	if (n >= sizeof(tmp)) n = sizeof(tmp) - 1;
	memcpy(tmp, s, n);
	tmp[n] = 0;
	decode_entities(tmp, out, cap);
	return out[0] != 0;
}

static void json_escape_str(const char *in, char *out, size_t cap)
{
	size_t o = 0;
	for (size_t i = 0; in[i] && o + 2 < cap; i++) {
		unsigned char c = (unsigned char)in[i];
		if (c == '"' || c == '\\') {
			out[o++] = '\\';
			out[o++] = (char)c;
		} else if (c >= 32 && c < 127) {
			out[o++] = (char)c;
		} else if (c == '\t' || c == '\n' || c == '\r') {
			out[o++] = ' ';
		}
	}
	out[o] = 0;
}

static const char *mem_find_str(const char *start, const char *end, const char *needle)
{
	size_t nlen = strlen(needle);
	if (!nlen || start + nlen > end) return NULL;
	const char *lim = end - nlen;
	for (const char *p = start; p <= lim; p++) {
		if (*p == needle[0] && memcmp(p, needle, nlen) == 0) return p;
	}
	return NULL;
}

static bool json_extract_str_range(const char *start, const char *end,
                                   const char *key, char *out, size_t cap)
{
	if (!start || !end || start >= end || cap == 0) return false;
	out[0] = 0;
	char pat[64];
	int plen = snprintf(pat, sizeof(pat), "\"%s\"", key);
	if (plen <= 0) return false;

	const char *cur = start;
	while (cur < end) {
		const char *p = mem_find_str(cur, end, pat);
		if (!p) return false;
		p += plen;
		while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
		if (p >= end || *p != ':') { cur = p; continue; }
		p++;
		while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
		if (p >= end || *p != '"') { cur = p; continue; }
		p++;
		size_t o = 0;
		while (p < end && *p != '"' && o + 1 < cap) {
			if (*p == '\\' && p + 1 < end) {
				char esc = p[1];
				if (esc == 'u' && p + 5 < end) {
					char hx[5] = { p[2], p[3], p[4], p[5], 0 };
					unsigned long cp = strtoul(hx, NULL, 16);
					if (cp >= 32 && cp < 127) out[o++] = (char)cp;
					else if (cp == 0x2018 || cp == 0x2019) out[o++] = '\'';
					else if (cp == 0x201C || cp == 0x201D) out[o++] = '"';
					else if (cp == 0x2013 || cp == 0x2014) out[o++] = '-';
					else if (cp == 0x2026) out[o++] = '.';
					p += 6;
					continue;
				}
				if (esc == 'n') { out[o++] = '\n'; p += 2; continue; }
				if (esc == 'r') { p += 2; continue; }
				if (esc == 't') { out[o++] = ' '; p += 2; continue; }
				out[o++] = esc;
				p += 2;
				continue;
			}
			unsigned char b = (unsigned char)*p;
			if (b >= 0x80) {
				if (b == 0xE2 && p + 2 < end && (unsigned char)p[1] == 0x80) {
					unsigned char b2 = (unsigned char)p[2];
					if (b2 == 0x98 || b2 == 0x99) out[o++] = '\'';
					else if (b2 == 0x9C || b2 == 0x9D) out[o++] = '"';
					else if (b2 == 0x93 || b2 == 0x94) out[o++] = '-';
					else if (b2 == 0xA6) out[o++] = '.';
					p += 3;
					continue;
				}
				if (b >= 0xF0) { p += (p + 4 <= end ? 4 : end - p); continue; }
				if (b >= 0xE0) { p += (p + 3 <= end ? 3 : end - p); continue; }
				if (b >= 0xC0) {
					if (b == 0xC2 && p + 1 < end && (unsigned char)p[1] == 0xA0) {
						out[o++] = ' ';
						p += 2;
						continue;
					}
					if (p + 1 < end && o + 2 < cap) {
						out[o++] = *p++;
						out[o++] = *p++;
						continue;
					}
					p += (p + 2 <= end ? 2 : end - p);
					continue;
				}
				p++;
				continue;
			}
			out[o++] = *p++;
		}
		out[o] = 0;
		return o > 0;
	}
	return false;
}

static bool json_extract_str(const char *js, const char *key, char *out, size_t cap)
{
	return json_extract_str_range(js, js + strlen(js), key, out, cap);
}

static bool json_find_obj_range(const char *start, const char *end, const char *key,
                                const char **obj_s, const char **obj_e)
{
	char pat[64];
	int plen = snprintf(pat, sizeof(pat), "\"%s\"", key);
	if (plen <= 0) return false;
	const char *cur = start;
	while (cur < end) {
		const char *p = mem_find_str(cur, end, pat);
		if (!p) return false;
		p += plen;
		while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
		if (p >= end || *p != ':') { cur = p; continue; }
		p++;
		while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
		if (p >= end || *p != '{') { cur = p; continue; }
		const char *s = p;
		int depth = 0;
		bool in_str = false;
		while (p < end) {
			char ch = *p++;
			if (in_str) {
				if (ch == '\\' && p < end) p++;
				else if (ch == '"') in_str = false;
			} else {
				if (ch == '"') in_str = true;
				else if (ch == '{') depth++;
				else if (ch == '}') {
					depth--;
					if (depth == 0) {
						*obj_s = s;
						*obj_e = p;
						return true;
					}
				}
			}
		}
		return false;
	}
	return false;
}

static bool json_extract_nested_text(const char *start, const char *end,
                                     const char *field, char *out, size_t cap)
{
	const char *os = NULL, *oe = NULL;
	if (!json_find_obj_range(start, end, field, &os, &oe)) return false;
	if (json_extract_str_range(os, oe, "text", out, cap)) return true;
	return json_extract_str_range(os, oe, "simpleText", out, cap);
}

/* --- Storyboard Video Playback Cache, Parser & Timer --- */

static struct gfx_canvas *yt_find_sb_sheet(const struct tab *t, int sheet)
{
	if (sheet < 0) return NULL;
	for (int i = 0; i < MAX_YT_SB_CACHE; i++) {
		if (t->yt_sb_cache[i].sheet == sheet && t->yt_sb_cache[i].cv)
			return t->yt_sb_cache[i].cv;
	}
	return NULL;
}

static void yt_build_sb_url(const struct tab *t, int sheet, char *out, size_t cap)
{
	char sname[32];
	const char *nm = t->yt_sb_name[0] ? t->yt_sb_name : "M$M";
	const char *dm = strstr(nm, "$M");
	if (dm) {
		int pre = (int)(dm - nm);
		snprintf(sname, sizeof(sname), "%.*s%d%s", pre, nm, sheet, dm + 2);
	} else {
		snprintf(sname, sizeof(sname), "%s", nm);
	}

	size_t o = 0;
	for (const char *p = t->yt_sb_base; *p && o + 16 < cap; ) {
		if (p[0] == '$' && p[1] == 'L') {
			int w = snprintf(out + o, cap - o, "%d", t->yt_sb_lvl);
			if (w > 0) o += (size_t)w;
			p += 2;
		} else if (p[0] == '$' && p[1] == 'N') {
			int w = snprintf(out + o, cap - o, "%s", sname);
			if (w > 0) o += (size_t)w;
			p += 2;
		} else {
			out[o++] = *p++;
		}
	}
	out[o] = 0;
	if (t->yt_sb_rs[0] && o + strlen(t->yt_sb_rs) + 8 < cap) {
		snprintf(out + o, cap - o, "%srs=%s", strchr(out, '?') ? "&" : "?", t->yt_sb_rs);
	}
}

static struct gfx_canvas *yt_ensure_sb_sheet(struct app *a, struct tab *t, int sheet)
{
	if (sheet < 0 || !t->yt_sb_base[0] || t->yt_sb_cnt <= 0) return NULL;
	struct gfx_canvas *cached = yt_find_sb_sheet(t, sheet);
	if (cached) return cached;
	if (sheet == t->yt_sb_fail_sheet) return NULL;

	char sb_url[URL_MAX];
	yt_build_sb_url(t, sheet, sb_url, sizeof(sb_url));
	struct gfx_canvas *cv = fetch_image(a, sb_url);
	if (!cv) {
		t->yt_sb_fail_sheet = sheet;
		return NULL;
	}
	int slot = t->yt_sb_next_evict % MAX_YT_SB_CACHE;
	if (t->yt_sb_cache[slot].cv) {
		gfx_canvas_free(t->yt_sb_cache[slot].cv);
	}
	t->yt_sb_cache[slot].sheet = sheet;
	t->yt_sb_cache[slot].cv = cv;
	t->yt_sb_next_evict = (slot + 1) % MAX_YT_SB_CACHE;
	return cv;
}

static bool yt_parse_storyboard(struct tab *t, const char *spec)
{
	if (!spec || !spec[0]) return false;
	const char *bar = strchr(spec, '|');
	if (!bar) return false;
	size_t blen = (size_t)(bar - spec);
	if (blen == 0 || blen >= sizeof(t->yt_sb_base)) return false;
	memcpy(t->yt_sb_base, spec, blen);
	t->yt_sb_base[blen] = 0;

	int best_w = 0;
	int lvl = 0;
	const char *p = bar + 1;
	while (*p) {
		const char *nxt = strchr(p, '|');
		size_t llen = nxt ? (size_t)(nxt - p) : strlen(p);
		char tok[256];
		if (llen >= sizeof(tok)) llen = sizeof(tok) - 1;
		memcpy(tok, p, llen);
		tok[llen] = 0;

		/* w#h#cnt#cols#rows#iv_ms#name#rs$TOKEN */
		char *parts[8];
		int np = 0;
		char *s = tok;
		while (np < 8) {
			parts[np++] = s;
			char *h = strchr(s, '#');
			if (!h) break;
			*h = 0;
			s = h + 1;
		}
		if (np >= 8) {
			int w = atoi(parts[0]);
			int h = atoi(parts[1]);
			int cnt = atoi(parts[2]);
			int cols = atoi(parts[3]);
			int rows = atoi(parts[4]);
			int iv = atoi(parts[5]);
			const char *name = parts[6];
			const char *rs_raw = parts[7];
			const char *dol = strchr(rs_raw, '$');
			const char *rs = dol ? (dol + 1) : rs_raw;
			bool prefer = (w > best_w && w <= 320 && h > 0 && cols > 0 && rows > 0 && cnt > 0 && rs[0]);
			if (prefer) {
				best_w = w;
				t->yt_sb_lvl = lvl;
				t->yt_sb_fw = w;
				t->yt_sb_fh = h;
				t->yt_sb_cnt = cnt;
				t->yt_sb_cols = cols;
				t->yt_sb_rows = rows;
				if (iv <= 0) {
					iv = (t->yt_dur_sec > 0 && cnt > 0) ? ((t->yt_dur_sec * 1000) / cnt) : 2000;
				}
				if (iv < 500) iv = 500;
				t->yt_sb_iv_ms = iv;
				snprintf(t->yt_sb_name, sizeof(t->yt_sb_name), "%s", name);
				snprintf(t->yt_sb_rs, sizeof(t->yt_sb_rs), "%s", rs);
			}
		}
		lvl++;
		if (!nxt) break;
		p = nxt + 1;
	}
	return (best_w > 0 && t->yt_sb_cnt > 0);
}

static void on_yt_tick(struct ui *ui, void *arg)
{
	(void)ui;
	struct app *a = arg;
	struct tab *t = &a->tabs[a->cur];
	if (t->mode != PAGE_YT_WATCH || !t->yt_playing || t->yt_sb_cnt <= 0) {
		yt_sync_timer(a);
		return;
	}
	int iv = (t->yt_sb_iv_ms > 0) ? t->yt_sb_iv_ms : 2000;
	int dur_ms = (t->yt_dur_sec > 0) ? (t->yt_dur_sec * 1000) : (t->yt_sb_cnt * iv);
	int sp = (t->yt_speed > 0) ? t->yt_speed : 1;
	t->yt_cur_ms += 250 * sp;
	if (t->yt_cur_ms >= dur_ms) {
		t->yt_cur_ms = dur_ms;
		t->yt_playing = false;
		yt_sync_timer(a);
	}
	int f = t->yt_cur_ms / iv;
	if (f >= t->yt_sb_cnt) f = t->yt_sb_cnt - 1;
	int per = t->yt_sb_cols * t->yt_sb_rows;
	if (per > 0) {
		yt_ensure_sb_sheet(a, t, f / per);
	}
	ui_redraw(a->viewport);
}

static void yt_sync_timer(struct app *a)
{
	if (!a || !a->ui) return;
	struct tab *t = &a->tabs[a->cur];
	if (t->mode == PAGE_YT_WATCH && t->yt_playing && t->yt_sb_cnt > 0) {
		ui_set_timer(a->ui, 250, on_yt_tick, a);
	} else {
		ui_set_timer(a->ui, 0, NULL, NULL);
	}
}

static void yt_seek_ms(struct app *a, struct tab *t, int new_ms)
{
	int iv = (t->yt_sb_iv_ms > 0) ? t->yt_sb_iv_ms : 2000;
	int dur_ms = (t->yt_dur_sec > 0) ? (t->yt_dur_sec * 1000) : (t->yt_sb_cnt * iv);
	if (new_ms < 0) new_ms = 0;
	if (dur_ms > 0 && new_ms > dur_ms) new_ms = dur_ms;
	t->yt_cur_ms = new_ms;
	if (t->yt_sb_cnt > 0 && t->yt_sb_cols > 0 && t->yt_sb_rows > 0) {
		int f = t->yt_cur_ms / iv;
		if (f >= t->yt_sb_cnt) f = t->yt_sb_cnt - 1;
		int sheet = f / (t->yt_sb_cols * t->yt_sb_rows);
		yt_ensure_sb_sheet(a, t, sheet);
	}
	ui_redraw(a->viewport);
}

static void yt_toggle_play(struct app *a, struct tab *t)
{
	if (t->yt_sb_cnt <= 0) return;
	int iv = (t->yt_sb_iv_ms > 0) ? t->yt_sb_iv_ms : 2000;
	int dur_ms = (t->yt_dur_sec > 0) ? (t->yt_dur_sec * 1000) : (t->yt_sb_cnt * iv);
	t->yt_playing = !t->yt_playing;
	if (t->yt_playing) {
		if (t->yt_cur_ms >= dur_ms) t->yt_cur_ms = 0;
		int f = t->yt_cur_ms / iv;
		if (f >= t->yt_sb_cnt) f = t->yt_sb_cnt - 1;
		int per = t->yt_sb_cols * t->yt_sb_rows;
		if (per > 0) yt_ensure_sb_sheet(a, t, f / per);
	}
	yt_sync_timer(a);
	ui_redraw(a->viewport);
}

/* --- Streaming InnerTube ANDROID_VR Search Parser --- */

#define YT_SCAN_CAP 16384

struct yt_search_scan {
	char *buf;
	size_t len;
	struct yt_video *vids;
	int nvids;
	int max_vids;
};

static void yt_search_parse_one(struct yt_search_scan *sc, const char *blk, const char *end)
{
	if (sc->nvids >= sc->max_vids) return;
	char vid[16];
	if (!json_extract_str_range(blk, end, "videoId", vid, sizeof(vid))) return;
	if (strlen(vid) < 8) return;
	for (int i = 0; i < sc->nvids; i++) {
		if (strcmp(sc->vids[i].id, vid) == 0) return;
	}
	struct yt_video *v = &sc->vids[sc->nvids];
	memset(v, 0, sizeof(*v));
	v->img_idx = -1;
	snprintf(v->id, sizeof(v->id), "%s", vid);
	json_extract_nested_text(blk, end, "title", v->title, sizeof(v->title));
	const char *bs = NULL, *be = NULL;
	if (json_find_obj_range(blk, end, "longBylineText", &bs, &be)) {
		if (!json_extract_str_range(bs, be, "text", v->author, sizeof(v->author)))
			json_extract_str_range(bs, be, "simpleText", v->author, sizeof(v->author));
		json_extract_str_range(bs, be, "browseId", v->channel_id, sizeof(v->channel_id));
	}
	json_extract_nested_text(blk, end, "publishedTimeText", v->date, sizeof(v->date));
	char vraw[32];
	vraw[0] = 0;
	if (json_extract_nested_text(blk, end, "viewCountText", vraw, sizeof(vraw))) {
		format_yt_views(vraw, v->views, sizeof(v->views));
	}
	json_extract_nested_text(blk, end, "lengthText", v->duration, sizeof(v->duration));
	if (v->title[0]) sc->nvids++;
}

static void yt_search_drain(struct yt_search_scan *sc, bool final_flush)
{
	while (sc->nvids < sc->max_vids && sc->len > 0) {
		sc->buf[sc->len] = 0;
		char *p = strstr(sc->buf, "\"compactVideoRenderer\"");
		if (!p) {
			if (final_flush) { sc->len = 0; break; }
			if (sc->len > 32) {
				memmove(sc->buf, sc->buf + sc->len - 32, 32);
				sc->len = 32;
			}
			break;
		}
		if (p > sc->buf) {
			size_t rem = sc->len - (size_t)(p - sc->buf);
			memmove(sc->buf, p, rem);
			sc->len = rem;
			sc->buf[sc->len] = 0;
			p = sc->buf;
		}
		char *p2 = strstr(p + 22, "\"compactVideoRenderer\"");
		if (!p2 && !final_flush && sc->len < 4096) {
			break;
		}
		const char *blk_end = p2 ? p2 : (sc->buf + sc->len);
		yt_search_parse_one(sc, p, blk_end);
		if (p2) {
			size_t rem = sc->len - (size_t)(p2 - sc->buf);
			memmove(sc->buf, p2, rem);
			sc->len = rem;
		} else if (!final_flush && sc->len > 32) {
			memmove(sc->buf, sc->buf + sc->len - 32, 32);
			sc->len = 32;
		} else {
			sc->len = 0;
		}
	}
}

static int yt_search_sink(void *ctx, const void *data, size_t n)
{
	struct yt_search_scan *sc = ctx;
	if (sc->nvids >= sc->max_vids) return 1;
	const char *p = data;
	while (n > 0) {
		size_t avail = (YT_SCAN_CAP - 1) - sc->len;
		if (avail == 0) {
			yt_search_drain(sc, false);
			if (sc->nvids >= sc->max_vids) return 1;
			avail = (YT_SCAN_CAP - 1) - sc->len;
			if (avail == 0) { sc->len = 0; avail = YT_SCAN_CAP - 1; }
		}
		size_t take = (n < avail) ? n : avail;
		memcpy(sc->buf + sc->len, p, take);
		sc->len += take;
		p += take;
		n -= take;
		yt_search_drain(sc, false);
		if (sc->nvids >= sc->max_vids) return 1;
	}
	return 0;
}

static int yt_run_search(struct app *a, struct tab *t, const char *query)
{
	if (!query || !query[0]) return 0;
	char qesc[192];
	json_escape_str(query, qesc, sizeof(qesc));
	char body[384];
	int blen = snprintf(body, sizeof(body),
	                    "{\"context\":{\"client\":{\"clientName\":\"ANDROID_VR\","
	                    "\"clientVersion\":\"1.60.19\",\"androidSdkVersion\":32}},"
	                    "\"query\":\"%s\"}", qesc);
	if (blen <= 0) return 0;

	struct yt_search_scan sc;
	memset(&sc, 0, sizeof(sc));
	sc.buf = malloc(YT_SCAN_CAP);
	if (!sc.buf) return 0;
	sc.vids = t->yt_vids;
	sc.max_vids = MAX_YT_VIDS;

	struct http_result res;
	memset(&res, 0, sizeof(res));
	http_post("https://www.youtube.com/youtubei/v1/search",
	          "application/json", body, (size_t)blen, yt_search_sink, &sc, &res);
	yt_search_drain(&sc, true);
	free(sc.buf);

	t->yt_nvids = sc.nvids;
	for (int i = 0; i < t->yt_nvids; i++) {
		char th_url[128];
		snprintf(th_url, sizeof(th_url), "https://i.ytimg.com/vi/%s/mqdefault.jpg", t->yt_vids[i].id);
		struct gfx_canvas *cv = fetch_image(a, th_url);
		if (cv && t->nimgs < MAX_IMAGES) {
			t->yt_vids[i].img_idx = t->nimgs++;
			t->imgs[t->yt_vids[i].img_idx] = cv;
		}
	}
	return t->yt_nvids;
}

static void yt_open_search(struct app *a, const char *query)
{
	if (!query) return;
	while (*query == ' ') query++;
	if (!query[0]) return;
	char enc[192], url[URL_MAX];
	url_encode(query, enc, sizeof(enc));
	snprintf(url, sizeof(url), "https://www.youtube.com/results?search_query=%s", enc);
	navigate(a, url, true);
}

static void yt_select_cat(struct app *a, int cat_idx)
{
	if (cat_idx < 0 || cat_idx >= 6) return;
	struct tab *t = &a->tabs[a->cur];
	tab_clear_doc(t);
	t->yt_cat_idx = cat_idx;
	snprintf(t->yt_query, sizeof(t->yt_query), "%s", YT_CATS[cat_idx].query);
	snprintf(t->status, sizeof(t->status), "Loading YouTube %s ...", YT_CATS[cat_idx].label);
	ui_set_text(a->status_lbl, t->status);
	ui_update(a->ui);

	yt_run_search(a, t, YT_CATS[cat_idx].query);
	t->mode = PAGE_YT_HOME;
	snprintf(t->title, TITLE_MAX, "YouTube - %s", YT_CATS[cat_idx].label);
	snprintf(t->status, sizeof(t->status), "YouTube Home (%s) -- %d videos loaded via HTTPS",
	         YT_CATS[cat_idx].label, t->yt_nvids);
	refresh_ui(a);
}

struct yt_cid_scan {
	char win[96];
	size_t wlen;
	char cid[32];
	bool found;
};

static int yt_cid_sink(void *ctx, const void *buf, size_t n)
{
	struct yt_cid_scan *sc = ctx;
	if (sc->found) return 1;
	const char *p = buf;
	for (size_t i = 0; i < n; i++) {
		if (sc->wlen >= sizeof(sc->win) - 1) {
			memmove(sc->win, sc->win + 32, sc->wlen - 32);
			sc->wlen -= 32;
		}
		sc->win[sc->wlen++] = p[i];
		sc->win[sc->wlen] = 0;
		const char *m = strstr(sc->win, "channel_id=UC");
		if (m) m += 11;
		if (!m) { m = strstr(sc->win, "\"externalId\":\"UC"); if (m) m += 14; }
		if (!m) { m = strstr(sc->win, "\"browseId\":\"UC"); if (m) m += 12; }
		if (m && strlen(m) >= 24) {
			size_t cn = 0;
			while (cn < 24 && (isalnum((unsigned char)m[cn]) || m[cn] == '-' || m[cn] == '_')) {
				sc->cid[cn] = m[cn];
				cn++;
			}
			sc->cid[cn] = 0;
			if (cn >= 22) {
				sc->found = true;
				return 1; /* stop downloading immediately! */
			}
		}
	}
	return 0;
}

static bool try_load_youtube(struct app *a, struct tab *t, const char *url)
{
	char host[128];
	if (!extract_host(url, host, sizeof(host))) return false;
	bool is_yt = (strstr(host, "youtube.com") != NULL || strcmp(host, "youtu.be") == 0);
	if (!is_yt) return false;

	/* Case 1: Video Watch URL (youtube.com/watch?v=..., youtu.be/..., youtube.com/shorts/...) */
	const char *vid = NULL;
	const char *vp = strstr(url, "v=");
	if (vp && strstr(url, "/watch")) vid = vp + 2;
	else if (strcmp(host, "youtu.be") == 0) {
		const char *sl = strstr(url, "youtu.be/");
		if (sl) vid = sl + 9;
	} else {
		const char *sh = strstr(url, "/shorts/");
		if (sh) vid = sh + 8;
	}
	if (vid) {
		char id[16];
		size_t n = 0;
		while (vid[n] && vid[n] != '&' && vid[n] != '?' && vid[n] != '/' && n + 1 < sizeof(id)) {
			id[n] = vid[n];
			n++;
		}
		id[n] = 0;
		if (n >= 8) {
			snprintf(t->yt_cur.id, sizeof(t->yt_cur.id), "%s", id);
			t->yt_speed = 1;
			snprintf(t->status, sizeof(t->status), "Loading YouTube player %s ...", id);
			ui_set_text(a->status_lbl, t->status);
			ui_update(a->ui);

			/* Primary: InnerTube ANDROID_VR /youtubei/v1/player for metadata + storyboard video */
			char pbody[256];
			int pblen = snprintf(pbody, sizeof(pbody),
			                     "{\"context\":{\"client\":{\"clientName\":\"ANDROID_VR\","
			                     "\"clientVersion\":\"1.60.19\",\"androidSdkVersion\":32}},"
			                     "\"videoId\":\"%s\"}", id);
			uint8_t *pbuf = malloc(512 * 1024);
			if (pbuf && pblen > 0) {
				struct dl_buf pd = { pbuf, 0, (512 * 1024) - 1 };
				struct http_result pres;
				memset(&pres, 0, sizeof(pres));
				if (http_post("https://www.youtube.com/youtubei/v1/player",
				              "application/json", pbody, (size_t)pblen,
				              dl_sink, &pd, &pres) == 0 && pres.status == 200 && pd.len > 64) {
					pbuf[pd.len] = 0;
					const char *js = (const char *)pbuf;
					const char *je = js + pd.len;
					const char *vs = NULL, *ve = NULL;
					if (json_find_obj_range(js, je, "videoDetails", &vs, &ve)) {
						json_extract_str_range(vs, ve, "title", t->yt_cur.title, sizeof(t->yt_cur.title));
						json_extract_str_range(vs, ve, "author", t->yt_cur.author, sizeof(t->yt_cur.author));
						json_extract_str_range(vs, ve, "channelId", t->yt_cur.channel_id, sizeof(t->yt_cur.channel_id));
						json_extract_str_range(vs, ve, "shortDescription", t->yt_cur.desc, sizeof(t->yt_cur.desc));
						char lsec[24], vraw[32];
						if (json_extract_str_range(vs, ve, "lengthSeconds", lsec, sizeof(lsec))) {
							t->yt_dur_sec = atoi(lsec);
							if (t->yt_dur_sec > 0)
								format_yt_time(t->yt_dur_sec, t->yt_cur.duration, sizeof(t->yt_cur.duration));
						}
						if (json_extract_str_range(vs, ve, "viewCount", vraw, sizeof(vraw))) {
							format_yt_views(vraw, t->yt_cur.views, sizeof(t->yt_cur.views));
						}
					}
					const char *ss = NULL, *se = NULL;
					if (json_find_obj_range(js, je, "playerStoryboardSpecRenderer", &ss, &se)) {
						char spec[1024];
						if (json_extract_str_range(ss, se, "spec", spec, sizeof(spec))) {
							yt_parse_storyboard(t, spec);
						}
					}
				}
				free(pbuf);
			}

			/* Fallback: oEmbed JSON if InnerTube player didn't return title */
			if (!t->yt_cur.title[0]) {
				char oe_url[256];
				snprintf(oe_url, sizeof(oe_url),
				         "https://www.youtube.com/oembed?url=https://www.youtube.com/watch?v=%s&format=json", id);
				uint8_t *obuf = malloc(8192);
				if (obuf) {
					struct dl_buf d = { obuf, 0, 8191 };
					struct http_result res;
					memset(&res, 0, sizeof(res));
					if (http_get(oe_url, dl_sink, &d, &res) == 0 && res.status == 200) {
						obuf[d.len] = 0;
						json_extract_str((const char *)obuf, "title", t->yt_cur.title, sizeof(t->yt_cur.title));
						json_extract_str((const char *)obuf, "author_name", t->yt_cur.author, sizeof(t->yt_cur.author));
					}
					free(obuf);
				}
			}

			/* Fetch HQ poster thumbnail + eagerly preload storyboard sheet 0 for instant playback */
			char th_url[128];
			snprintf(th_url, sizeof(th_url), "https://i.ytimg.com/vi/%s/hqdefault.jpg", id);
			struct gfx_canvas *cv = fetch_image(a, th_url);
			if (cv && t->nimgs < MAX_IMAGES) {
				t->yt_cur.img_idx = t->nimgs++;
				t->imgs[t->yt_cur.img_idx] = cv;
			}
			bool has_sb = false;
			if (t->yt_sb_cnt > 0) {
				has_sb = (yt_ensure_sb_sheet(a, t, 0) != NULL);
			}

			t->mode = PAGE_YT_WATCH;
			snprintf(t->title, TITLE_MAX, "%s", t->yt_cur.title[0] ? t->yt_cur.title : id);
			if (has_sb) {
				snprintf(t->status, sizeof(t->status),
				         "YouTube Watch -- %s (%d storyboard frames ready -- click Play or press Space)",
				         t->title, t->yt_sb_cnt);
			} else {
				snprintf(t->status, sizeof(t->status), "YouTube Watch -- %s (HQ preview loaded)", t->title);
			}
			record_recent(a, t->url, t->title);
			refresh_ui(a);
			return true;
		}
	}

	/* Case 2: Search URL (youtube.com/results?search_query=...) */
	const char *res_p = strstr(url, "/results");
	if (res_p) {
		const char *qp = strstr(res_p, "search_query=");
		if (qp) qp += 13;
		else {
			qp = strstr(res_p, "?q=");
			if (qp) qp += 3;
		}
		if (qp) {
			char raw_q[192];
			size_t qn = 0;
			while (qp[qn] && qp[qn] != '&' && qp[qn] != '#' && qn + 1 < sizeof(raw_q)) {
				raw_q[qn] = qp[qn];
				qn++;
			}
			raw_q[qn] = 0;
			url_decode(raw_q, t->yt_query, sizeof(t->yt_query));
			snprintf(a->yt_search_buf, sizeof(a->yt_search_buf), "%s", t->yt_query);

			snprintf(t->status, sizeof(t->status), "Searching YouTube for \"%s\" ...", t->yt_query);
			ui_set_text(a->status_lbl, t->status);
			ui_update(a->ui);

			yt_run_search(a, t, t->yt_query);
			t->mode = PAGE_YT_SEARCH;
			snprintf(t->title, TITLE_MAX, "%s - YouTube", t->yt_query[0] ? t->yt_query : "Search");
			snprintf(t->status, sizeof(t->status), "YouTube Search: \"%s\" -- %d videos, %d thumbnails",
			         t->yt_query, t->yt_nvids, t->nimgs);
			record_recent(a, t->url, t->title);
			refresh_ui(a);
			return true;
		}
	}

	/* Case 3: Channel URL (youtube.com/@handle or /channel/UC...) */
	const char *at = strstr(url, "/@");
	const char *chp = strstr(url, "/channel/UC");
	if (at || chp) {
		char cid[32];
		cid[0] = 0;
		t->yt_handle[0] = 0;
		if (at) {
			size_t hn = 0;
			while (at[1 + hn] && at[1 + hn] != '/' && at[1 + hn] != '?' && hn + 1 < sizeof(t->yt_handle)) {
				t->yt_handle[hn] = at[1 + hn];
				hn++;
			}
			t->yt_handle[hn] = 0;
		}
		if (chp) {
			const char *s = chp + 9;
			size_t cn = 0;
			while (s[cn] && s[cn] != '/' && s[cn] != '?' && cn + 1 < sizeof(cid)) { cid[cn] = s[cn]; cn++; }
			cid[cn] = 0;
		} else {
			snprintf(t->status, sizeof(t->status), "Resolving YouTube channel %s ...", t->yt_handle);
			ui_set_text(a->status_lbl, t->status);
			ui_update(a->ui);
			struct yt_cid_scan sc;
			memset(&sc, 0, sizeof(sc));
			struct http_result res;
			memset(&res, 0, sizeof(res));
			http_get(url, yt_cid_sink, &sc, &res);
			if (sc.found) {
				snprintf(cid, sizeof(cid), "%s", sc.cid);
			}
		}
		if (!cid[0]) return false;

		snprintf(t->yt_channel_id, sizeof(t->yt_channel_id), "%s", cid);
		snprintf(t->status, sizeof(t->status), "Fetching YouTube feed (%s) ...", cid);
		ui_set_text(a->status_lbl, t->status);
		ui_update(a->ui);

		char feed_url[160];
		snprintf(feed_url, sizeof(feed_url), "https://www.youtube.com/feeds/videos.xml?channel_id=%s", cid);
		uint8_t *xml = malloc(65536);
		if (!xml) return false;
		struct dl_buf fd = { xml, 0, 65535 };
		struct http_result fres;
		memset(&fres, 0, sizeof(fres));
		int frc = http_get(feed_url, dl_sink, &fd, &fres);
		xml[fd.len] = 0;
		if (frc < 0 || fres.status != 200 || fd.len < 64) {
			free(xml);
			return false;
		}

		if (!xml_extract_tag((const char *)xml, "<title>", "</title>", t->yt_channel, sizeof(t->yt_channel))) {
			snprintf(t->yt_channel, sizeof(t->yt_channel), "%s", t->yt_handle[0] ? t->yt_handle : cid);
		}

		const char *cur = (const char *)xml;
		t->yt_nvids = 0;
		while (t->yt_nvids < MAX_YT_VIDS && (cur = strstr(cur, "<entry>")) != NULL) {
			const char *end = strstr(cur, "</entry>");
			if (!end) break;
			size_t elen = (size_t)(end - cur);
			char *ent = malloc(elen + 1);
			if (!ent) break;
			memcpy(ent, cur, elen);
			ent[elen] = 0;

			struct yt_video *v = &t->yt_vids[t->yt_nvids];
			memset(v, 0, sizeof(*v));
			v->img_idx = -1;
			snprintf(v->author, sizeof(v->author), "%s", t->yt_channel);
			snprintf(v->channel_id, sizeof(v->channel_id), "%s", cid);
			xml_extract_tag(ent, "<yt:videoId>", "</yt:videoId>", v->id, sizeof(v->id));
			xml_extract_tag(ent, "<title>", "</title>", v->title, sizeof(v->title));
			char pub[32];
			if (xml_extract_tag(ent, "<published>", "</published>", pub, sizeof(pub))) {
				snprintf(v->date, sizeof(v->date), "%.10s", pub);
			}
			const char *st = strstr(ent, "views=\"");
			if (st) {
				st += 7;
				char vraw[24];
				size_t vn = 0;
				while (st[vn] && st[vn] != '"' && vn + 1 < sizeof(vraw)) { vraw[vn] = st[vn]; vn++; }
				vraw[vn] = 0;
				format_yt_views(vraw, v->views, sizeof(v->views));
			}
			xml_extract_tag(ent, "<media:description>", "</media:description>", v->desc, sizeof(v->desc));
			free(ent);

			if (v->id[0]) {
				char th_url[128];
				snprintf(th_url, sizeof(th_url), "https://i.ytimg.com/vi/%s/mqdefault.jpg", v->id);
				struct gfx_canvas *cv = fetch_image(a, th_url);
				if (cv && t->nimgs < MAX_IMAGES) {
					v->img_idx = t->nimgs++;
					t->imgs[v->img_idx] = cv;
				}
				t->yt_nvids++;
			}
			cur = end + 8;
		}
		free(xml);

		t->mode = PAGE_YT_CHANNEL;
		snprintf(t->title, TITLE_MAX, "%s - YouTube", t->yt_channel);
		snprintf(t->status, sizeof(t->status), "YouTube Channel: %s -- %d videos, %d JPEG thumbnails",
		         t->yt_channel, t->yt_nvids, t->nimgs);
		record_recent(a, t->url, t->title);
		refresh_ui(a);
		return true;
	}

	/* Case 4: YouTube Homepage (youtube.com, www.youtube.com/, m.youtube.com/) */
	t->yt_cat_idx = 0;
	snprintf(t->yt_query, sizeof(t->yt_query), "%s", YT_CATS[0].query);
	snprintf(t->status, sizeof(t->status), "Loading YouTube Home (%s) ...", YT_CATS[0].label);
	ui_set_text(a->status_lbl, t->status);
	ui_update(a->ui);

	yt_run_search(a, t, YT_CATS[0].query);
	t->mode = PAGE_YT_HOME;
	snprintf(t->title, TITLE_MAX, "YouTube");
	snprintf(t->status, sizeof(t->status), "YouTube Home (%s) -- %d live videos loaded via HTTPS",
	         YT_CATS[0].label, t->yt_nvids);
	record_recent(a, t->url, t->title);
	refresh_ui(a);
	return true;
}

static const char *profile_path(void)
{
	static const char *const CANDS[] = {
		"/n/ata0p1/babrai.cfg", "/n/ata0/babrai.cfg",
		"/n/vd0p1/babrai.cfg",  "/n/vd0/babrai.cfg",
		"/n/sd0p1/babrai.cfg",  "/n/sd0/babrai.cfg",
		"/n/hd0p1/babrai.cfg",  "/n/hd0/babrai.cfg",
		NULL
	};
	for (int i = 0; CANDS[i]; i++) {
		FILE *f = fopen(CANDS[i], "rb");
		if (f) { fclose(f); return CANDS[i]; }
	}
	for (int i = 0; CANDS[i]; i++) {
		FILE *f = fopen(CANDS[i], "ab");
		if (f) { fclose(f); return CANDS[i]; }
	}
	return NULL;
}

static void profile_save(const struct app *a)
{
	const char *path = profile_path();
	if (!path) return;
	FILE *f = fopen(path, "wb");
	if (!f) return;
	fprintf(f, "search=%d\nshield=%d\n", a->search_idx, a->shield_on ? 1 : 0);
	for (int i = 0; i < a->nmarks; i++) {
		fprintf(f, "mark=%s|%s\n", a->marks[i].title, a->marks[i].url);
	}
	fclose(f);
}

static void profile_load(struct app *a)
{
	const char *path = profile_path();
	if (!path) return;
	FILE *f = fopen(path, "rb");
	if (!f) return;
	char line[URL_MAX + 64];
	int loaded_marks = 0;
	while (fgets(line, sizeof(line), f)) {
		size_t l = strlen(line);
		while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = 0;
		if (strncmp(line, "search=", 7) == 0) {
			int si = atoi(line + 7);
			if (si >= 0 && si < 4) a->search_idx = si;
		} else if (strncmp(line, "shield=", 7) == 0) {
			a->shield_on = (atoi(line + 7) != 0);
		} else if (strncmp(line, "mark=", 5) == 0) {
			char *bar = strchr(line + 5, '|');
			if (bar) {
				*bar = 0;
				if (loaded_marks == 0) a->nmarks = 0;
				if (a->nmarks < MAX_MARKS) {
					struct bookmark *m = &a->marks[a->nmarks++];
					snprintf(m->title, sizeof(m->title), "%.24s", line + 5);
					snprintf(m->url, sizeof(m->url), "%s", bar + 1);
					m->color = GFX_RGB(97, 85, 216);
					m->glyph = (char)toupper((unsigned char)(m->title[0] ? m->title[0] : 'B'));
					loaded_marks++;
				}
			}
		}
	}
	fclose(f);
}

static void record_download(struct app *a, const char *url, const uint8_t *data, size_t len)
{
	const char *sl = strrchr(url, '/');
	const char *name = (sl && sl[1]) ? (sl + 1) : "download.bin";
	char clean[48];
	size_t ci = 0;
	for (size_t i = 0; name[i] && name[i] != '?' && name[i] != '#' && ci + 1 < sizeof(clean); i++) {
		char ch = name[i];
		clean[ci++] = (isalnum((unsigned char)ch) || ch == '.' || ch == '-' || ch == '_') ? ch : '_';
	}
	if (ci == 0) snprintf(clean, sizeof(clean), "download.bin");
	else clean[ci] = 0;

	/* Attempt saving to mounted FAT disk if available */
	char saved_to[96];
	saved_to[0] = 0;
	const char *p = profile_path();
	if (p) {
		char dpath[96];
		const char *psl = strrchr(p, '/');
		size_t dl = psl ? (size_t)(psl - p + 1) : 0;
		snprintf(dpath, sizeof(dpath), "%.*s%s", (int)dl, p, clean);
		FILE *f = fopen(dpath, "wb");
		if (f) {
			fwrite(data, 1, len, f);
			fclose(f);
			snprintf(saved_to, sizeof(saved_to), "%s", dpath);
		}
	}
	int lim = a->ndownloads < MAX_DOWNLOADS ? a->ndownloads : (MAX_DOWNLOADS - 1);
	for (int j = lim; j > 0; j--) a->downloads[j] = a->downloads[j - 1];
	snprintf(a->downloads[0].name, sizeof(a->downloads[0].name), "%s", clean);
	snprintf(a->downloads[0].url, sizeof(a->downloads[0].url), "%s", url);
	snprintf(a->downloads[0].saved_path, sizeof(a->downloads[0].saved_path), "%s", saved_to);
	a->downloads[0].bytes = len;
	if (a->ndownloads < MAX_DOWNLOADS) a->ndownloads++;
}

static void record_recent(struct app *a, const char *url, const char *title)
{
	if (!url || (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0)) return;
	for (int i = 0; i < a->nrecent; i++) {
		if (strcmp(a->recent[i].url, url) == 0) {
			for (int j = i; j > 0; j--) a->recent[j] = a->recent[j - 1];
			snprintf(a->recent[0].title, sizeof(a->recent[0].title), "%s", (title && title[0]) ? title : url);
			snprintf(a->recent[0].url, sizeof(a->recent[0].url), "%s", url);
			return;
		}
	}
	int lim = a->nrecent < MAX_RECENT ? a->nrecent : (MAX_RECENT - 1);
	for (int j = lim; j > 0; j--) a->recent[j] = a->recent[j - 1];
	snprintf(a->recent[0].title, sizeof(a->recent[0].title), "%s", (title && title[0]) ? title : url);
	snprintf(a->recent[0].url, sizeof(a->recent[0].url), "%s", url);
	if (a->nrecent < MAX_RECENT) a->nrecent++;
}

static void navigate_req(struct app *a, const char *raw_url, bool record_hist, const char *post_body)
{
	struct tab *t = &a->tabs[a->cur];
	char url[URL_MAX];

	while (*raw_url == ' ') raw_url++;
	if (!raw_url[0]) {
		snprintf(url, sizeof(url), "babrai://start");
	} else if (strncmp(raw_url, "http://", 7) == 0 ||
	           strncmp(raw_url, "https://", 8) == 0 ||
	           strncmp(raw_url, "babrai://", 9) == 0 || strncmp(raw_url, "chrome://", 9) == 0) {
		snprintf(url, sizeof(url), "%s", raw_url);
	} else if (!strchr(raw_url, ' ') &&
	           (strchr(raw_url, '.') || strncmp(raw_url, "localhost", 9) == 0 ||
	            strcmp(raw_url, "babrai") == 0 || strcmp(raw_url, "maneki") == 0)) {
		snprintf(url, sizeof(url), "https://%s", raw_url);
	} else {
		char q[128];
		url_encode(raw_url, q, sizeof(q));
		const char *tmpl = SEARCH_PRESETS[a->search_idx].tmpl;
		const char *pct = strstr(tmpl, "%s");
		if (pct) {
			size_t pre = (size_t)(pct - tmpl);
			snprintf(url, sizeof(url), "%.*s%s%s", (int)pre, tmpl, q, pct + 2);
		} else {
			snprintf(url, sizeof(url), "https://html.duckduckgo.com/html/?q=%s", q);
		}
	}

	snprintf(t->url, sizeof(t->url), "%s", url);
	if (record_hist && t->hist_pos + 1 < MAX_HIST) {
		t->hist_pos++;
		snprintf(t->history[t->hist_pos], URL_MAX, "%s", url);
		t->hist_len = t->hist_pos + 1;
	}

	tab_clear_doc(t);

	if (strcmp(url, "babrai://start") == 0 || strcmp(url, "chrome://newtab") == 0) {
		t->mode = PAGE_START;
		snprintf(t->title, TITLE_MAX, "New Tab");
		snprintf(t->status, sizeof(t->status), "BabraiBrowser 0.2.0 -- Privacy-first ManiOS Browser");
		refresh_ui(a);
		return;
	}
	if (strcmp(url, "babrai://settings") == 0 || strcmp(url, "chrome://settings") == 0) {
		t->mode = PAGE_SETTINGS;
		snprintf(t->title, TITLE_MAX, "Settings");
		snprintf(t->status, sizeof(t->status), "BabraiBrowser Settings");
		refresh_ui(a);
		return;
	}
	if (strcmp(url, "babrai://about") == 0) {
		int dq_pub = 0, dq_bab = 0, dq_man = 0, dq_hit = 0;
		http_dns_stats(&dq_pub, &dq_bab, &dq_man, &dq_hit);
		char *page = malloc(4096);
		if (page) {
			snprintf(page, 4096,
				"<!doctype html><html><head><title>About BabraiBrowser</title><style>"
				":root{--s:#dee1e6;--c:#ffffff;--b:#cdd0d4;--t:#202124;--d:#5f6368;--p:#7c4fe0;--ok:#1e8e3e}"
				"body{background:var(--s);color:var(--t);max-width:700px;margin:16px auto}"
				".card{background:var(--c);border:1px solid var(--b);border-radius:10px;padding:14px;margin-bottom:12px}"
				".stats{display:flex;gap:10px}"
				".stat{background:#f1f3f4;border:1px solid var(--b);border-radius:8px;padding:10px}"
				".fp{background:#f1f3f4;border:1px solid var(--b);border-radius:6px;padding:8px;color:var(--p)}"
				"</style></head><body>"
				"<h1>BabraiBrowser</h1><p>Version 0.2.0 (ManiOS Native Edition) -- Privacy &amp; Diagnostics</p>"
				"<div class='card'><h3>Status</h3>"
				"<p style='color:#1e8e3e'><b>ManiOS Native Sandbox active</b> -- Zero Babrai telemetry, no background Google calls, HTTPS never downgraded.</p></div>"
				"<div class='card'><h3>DNS queries this session (in-memory only)</h3><div class='stats'>"
				"<div class='stat'><h3>%d</h3><p>Public DNS</p></div>"
				"<div class='stat'><h3>%d</h3><p>.babrai DoH</p></div>"
				"<div class='stat'><h3>%d</h3><p>.maneki DoH</p></div>"
				"<div class='stat'><h3>%d</h3><p>DoH Cache</p></div>"
				"<div class='stat'><h3>%d</h3><p>Blocked</p></div>"
				"</div></div>"
				"<div class='card'><h3>Trusted private CA (.babrai / .maneki only)</h3>"
				"<div class='fp'><code>B7:40:F7:8F:2C:BD:3A:7A:64:BA:48:72:77:36:4E:56:9B:0E:61:2A:14:B2:96:DA:33:F8:D8:6B:86:57:E8:16</code></div>"
				"<p>SHA-256 of ZygHosting Babrai Root CA (RFC 8484 HTTP/2 DoH: ZygDNS 64.247.176.250 / Manikineko 81.169.237.72).</p></div>"
				"<div class='card'><h3>Engine Build</h3>"
				"<p>OS: ManiOS ZKT (i386) | TLS 1.3 + ALPN h2 | HTTP/2 DoH | CSS Flexbox + Vars | PNG/JPEG/GIF/BMP/SVG | JS/DOM + DevTools</p></div>"
				"</body></html>",
				dq_pub, dq_bab, dq_man, dq_hit, a->blocked_count);
			t->mode = PAGE_WEB;
			parse_html(a, t, page, strlen(page));
			free(page);
		}
		snprintf(t->status, sizeof(t->status), "BabraiBrowser 0.2.0 -- babrai://about");
		refresh_ui(a);
		return;
	}
	if (strcmp(url, "babrai://bookmarks") == 0) {
		char *page = malloc(4096);
		if (page) {
			size_t o = (size_t)snprintf(page, 4096,
				"<!doctype html><html><head><title>Bookmarks</title><style>"
				"body{background:#f6f7fb;color:#1e293b;max-width:700px;margin:16px auto}"
				".card{background:#ffffff;border:1px solid #e4e8f0;border-radius:10px;padding:12px;margin-bottom:10px}"
				"</style></head><body><h1>Your Bookmarks</h1>");
			for (int i = 0; i < a->nmarks && o + 256 < 4096; i++) {
				o += (size_t)snprintf(page + o, 4096 - o,
					"<div class='card'><p><b><a href='%s'>%s</a></b></p><p>%s</p></div>",
					a->marks[i].url, a->marks[i].title, a->marks[i].url);
			}
			snprintf(page + o, 4096 - o, "</body></html>");
			t->mode = PAGE_WEB;
			parse_html(a, t, page, strlen(page));
			free(page);
		}
		snprintf(t->status, sizeof(t->status), "Bookmarks (%d saved)", a->nmarks);
		refresh_ui(a);
		return;
	}
	if (strcmp(url, "babrai://downloads") == 0) {
		char *page = malloc(4096);
		if (page) {
			size_t o = (size_t)snprintf(page, 4096,
				"<!doctype html><html><head><title>Downloads</title><style>"
				"body{background:#f6f7fb;color:#1e293b;max-width:700px;margin:16px auto}"
				".card{background:#ffffff;border:1px solid #e4e8f0;border-radius:10px;padding:12px;margin-bottom:10px}"
				"</style></head><body><h1>Downloads (this session)</h1>");
			if (a->ndownloads == 0) {
				o += (size_t)snprintf(page + o, 4096 - o,
					"<div class='card'><p>No downloads yet in this session.</p></div>");
			}
			for (int i = 0; i < a->ndownloads && o + 320 < 4096; i++) {
				o += (size_t)snprintf(page + o, 4096 - o,
					"<div class='card'><p><b>%s</b> (%u bytes)%s%s</p><p>%s</p></div>",
					a->downloads[i].name, (unsigned)a->downloads[i].bytes,
					a->downloads[i].saved_path[0] ? " -- Saved to " : " -- Session memory",
					a->downloads[i].saved_path,
					a->downloads[i].url);
			}
			snprintf(page + o, 4096 - o, "</body></html>");
			t->mode = PAGE_WEB;
			parse_html(a, t, page, strlen(page));
			free(page);
		}
		snprintf(t->status, sizeof(t->status), "Downloads (%d)", a->ndownloads);
		refresh_ui(a);
		return;
	}
	if (strcmp(url, "chrome://version") == 0 || strcmp(url, "babrai://version") == 0) {
		static const char VERSION_HTML[] =
			"<!doctype html><html><head><title>About BabraiChromium</title><style>"
			":root{--bg:#f1f5f9;--card:#ffffff;--accent:#0284c7;--ink:#0f172a}"
			"body{background:var(--bg);color:var(--ink);max-width:720px;margin:14px auto}"
			".hdr{display:flex;justify-content:space-between;background:#0f172a;color:#f8fafc;padding:12px;border-radius:8px;margin-bottom:12px}"
			".grid{display:flex;gap:12px;margin-bottom:12px}"
			".card{background:var(--card);border:1px solid #cbd5e1;border-radius:8px;padding:12px;box-shadow:0 2px 6px #000}"
			"</style></head><body>"
			"<div class='hdr'><div><b>BabraiChromium 1.0</b></div><div>ManiOS i386 (ZKT)</div></div>"
			"<div class='grid'>"
			"<div class='card'><svg width='36' height='36' viewBox='0 0 36 36'>"
			"<circle cx='18' cy='18' r='16' fill='#0284c7'/><circle cx='18' cy='18' r='8' fill='#38bdf8'/>"
			"<circle cx='18' cy='18' r='4' fill='#ffffff'/></svg>"
			"<h3>Layout &amp; CSS</h3><p>Cascade + Specificity, Box Model, Flexbox, CSS Variables (--*), Box Shadows.</p></div>"
			"<div class='card'><h3>JS &amp; Web APIs</h3>"
			"<p>Arrays, Functions, DOM createElement/appendChild, fetch(), localStorage, Events, DevTools REPL.</p></div>"
			"<div class='card'><h3>Network &amp; Media</h3>"
			"<p>TLS 1.3, HTTP/1.1 gzip/POST/Cookies, PNG (16-bit/Adam7/tRNS), Progressive JPEG, GIF, BMP, SVG.</p></div>"
			"</div></body></html>";
		t->mode = PAGE_WEB;
		parse_html(a, t, VERSION_HTML, strlen(VERSION_HTML));
		snprintf(t->status, sizeof(t->status), "BabraiChromium 1.0 -- chrome://version");
		refresh_ui(a);
		return;
	}
	if (strcmp(url, "babrai://htmltest") == 0) {
		t->mode = PAGE_WEB;
		parse_html(a, t, HTML_SHOWCASE, strlen(HTML_SHOWCASE));
		snprintf(t->status, sizeof(t->status), "HTML5 Showcase -- %d nodes, %d form inputs",
		         t->nnodes, t->ninputs);
		refresh_ui(a);
		return;
	}

	if (a->shield_on && is_tracker_url(url)) {
		a->blocked_count++;
		t->mode = PAGE_ERROR;
		snprintf(t->title, TITLE_MAX, "Blocked");
		snprintf(t->err_title, sizeof(t->err_title), "Blocked by Babrai Shield");
		snprintf(t->err_detail, sizeof(t->err_detail),
		         "Tracker or ad domain blocked: %s. Disable Shield to allow.", url);
		snprintf(t->status, sizeof(t->status), "Shield blocked %s", url);
		refresh_ui(a);
		return;
	}

	if (try_load_youtube(a, t, url)) {
		return;
	}

	char host[128];
	extract_host(url, host, sizeof(host));
	snprintf(t->title, TITLE_MAX, "%s", host[0] ? host : "Loading...");
	snprintf(t->status, sizeof(t->status), "Fetching %s ...", url);
	ui_set_text(a->status_lbl, t->status);
	ui_update(a->ui);

	uint8_t *raw = malloc(HTML_CAP + 1);
	if (!raw) {
		t->mode = PAGE_ERROR;
		snprintf(t->err_title, sizeof(t->err_title), "Out of Memory");
		snprintf(t->err_detail, sizeof(t->err_detail), "Could not allocate page buffer.");
		refresh_ui(a);
		return;
	}
	struct dl_buf d = { raw, 0, HTML_CAP };
	struct http_result res;
	memset(&res, 0, sizeof(res));
	int rc = post_body
	       ? http_post(url, "application/x-www-form-urlencoded", post_body, strlen(post_body), dl_sink, &d, &res)
	       : http_get(url, dl_sink, &d, &res);
	raw[d.len] = 0;

	if (rc < 0) {
		t->mode = PAGE_ERROR;
		snprintf(t->title, TITLE_MAX, "Error");
		snprintf(t->err_title, sizeof(t->err_title), "Cannot Load Page");
		snprintf(t->err_detail, sizeof(t->err_detail), "%s -- %s",
		         url, res.error[0] ? res.error : "connection failed");
		snprintf(t->status, sizeof(t->status), "Error: %s", res.error[0] ? res.error : "failed");
		free(raw);
		refresh_ui(a);
		return;
	}

	if (res.final_url[0]) {
		snprintf(t->url, sizeof(t->url), "%s", res.final_url);
		snprintf(url, sizeof(url), "%s", res.final_url);
	}
	t->babrai_ca = (res.babrai_ca != 0);

	if (res.status >= 400 && d.len == 0) {
		t->mode = PAGE_ERROR;
		snprintf(t->title, TITLE_MAX, "HTTP %d", res.status);
		snprintf(t->err_title, sizeof(t->err_title), "HTTP Error %d", res.status);
		snprintf(t->err_detail, sizeof(t->err_detail), "Server returned HTTP status %d for %s.",
		         res.status, url);
		snprintf(t->status, sizeof(t->status), "HTTP %d -- %s", res.status, url);
		free(raw);
		refresh_ui(a);
		return;
	}

	/* Direct image URL: show the photo instead of parsing JPEG/PNG
	 * binary as HTML gibberish. Sniff magic bytes first, then the URL
	 * extension (servers often send the wrong/no Content-Type). */
	{
		struct gfx_canvas *cv = NULL;
		if (d.len >= 16) cv = img_decode(raw, d.len);
		if (!cv && url_looks_like_image(url) && d.len >= 16)
			cv = img_decode(raw, d.len);
		if (cv) {
			t->mode = PAGE_WEB;
			if (t->nimgs < MAX_IMAGES) {
				t->imgs[t->nimgs++] = cv;
				struct doc_node *nd = tab_push_node(t, NODE_IMG);
				if (nd) nd->align = 1;
			} else {
				gfx_canvas_free(cv);
			}
			snprintf(t->title, TITLE_MAX, "%s", url);
			snprintf(t->status, sizeof(t->status), "Image %dx%d -- %u bytes -- %s",
			         t->nimgs ? t->imgs[t->nimgs - 1]->width : 0,
			         t->nimgs ? t->imgs[t->nimgs - 1]->height : 0,
			         (unsigned)d.len, url);
			free(raw);
			refresh_ui(a);
			return;
		}
	}
	/* Binary file download detection (ZIP/ELF/PDF/GZIP payloads) */
	if (d.len >= 4 && ((raw[0] == 'P' && raw[1] == 'K' && raw[2] == 3 && raw[3] == 4) ||
	                   (raw[0] == 0x7F && raw[1] == 'E' && raw[2] == 'L' && raw[3] == 'F') ||
	                   (raw[0] == '%' && raw[1] == 'P' && raw[2] == 'D' && raw[3] == 'F') ||
	                   (raw[0] == 0x1F && raw[1] == 0x8B))) {
		record_download(a, url, raw, d.len);
		free(raw);
		navigate(a, "babrai://downloads", false);
		return;
	}
	t->mode = PAGE_WEB;
	parse_html(a, t, (const char *)raw, d.len);
	record_recent(a, t->url, t->title);
	if (res.resolved_ip[0]) {
		snprintf(t->status, sizeof(t->status), "HTTP %d (DoH -> %s%s) -- %u B -- %d CSS, %d img%s",
		         res.status, res.resolved_ip, t->babrai_ca ? ", Babrai CA" : "",
		         (unsigned)d.len, t->ncss, t->nimgs, t->nimgs == 1 ? "" : "s");
	} else {
		snprintf(t->status, sizeof(t->status), "HTTP %d -- %u bytes -- %d CSS, %d img%s -- %s",
		         res.status, (unsigned)d.len, t->ncss, t->nimgs, t->nimgs == 1 ? "" : "s", url);
	}
	free(raw);
	refresh_ui(a);
}

static void open_new_tab(struct app *a, const char *url)
{
	if (a->ntabs >= MAX_TABS) return;
	int idx = a->ntabs++;
	memset(&a->tabs[idx], 0, sizeof(a->tabs[idx]));
	a->tabs[idx].hist_pos = -1;
	a->tabs[idx].active_input = -1;
	a->cur = idx;
	navigate(a, url, true);
}

/* --- Toolbar Callbacks --- */

static void on_tab_click(struct ui_widget *w, void *arg)
{
	struct app *a = arg;
	for (int i = 0; i < a->ntabs; i++) {
		if (a->tab_btns[i] == w) { a->cur = i; refresh_ui(a); return; }
	}
}

static void on_new_tab(struct ui_widget *w, void *arg) { (void)w; open_new_tab(arg, "babrai://start"); }

static void on_close_tab(struct ui_widget *w, void *arg)
{
	(void)w;
	struct app *a = arg;
	if (a->ntabs <= 1) { navigate(a, "babrai://start", true); return; }
	tab_clear_doc(&a->tabs[a->cur]);
	for (int i = a->cur; i + 1 < a->ntabs; i++) a->tabs[i] = a->tabs[i + 1];
	a->ntabs--;
	if (a->cur >= a->ntabs) a->cur = a->ntabs - 1;
	refresh_ui(a);
}

static void on_back(struct ui_widget *w, void *arg)
{
	(void)w;
	struct app *a = arg;
	struct tab *t = &a->tabs[a->cur];
	if (t->hist_pos > 0) {
		t->hist_pos--;
		char dest[URL_MAX];
		snprintf(dest, sizeof(dest), "%s", t->history[t->hist_pos]);
		navigate(a, dest, false);
	}
}

static void on_fwd(struct ui_widget *w, void *arg)
{
	(void)w;
	struct app *a = arg;
	struct tab *t = &a->tabs[a->cur];
	if (t->hist_pos + 1 < t->hist_len) {
		t->hist_pos++;
		char dest[URL_MAX];
		snprintf(dest, sizeof(dest), "%s", t->history[t->hist_pos]);
		navigate(a, dest, false);
	}
}

static void on_reload(struct ui_widget *w, void *arg)
{
	(void)w;
	struct app *a = arg;
	char dest[URL_MAX];
	snprintf(dest, sizeof(dest), "%s", a->tabs[a->cur].url);
	navigate(a, dest, false);
}

static void on_home(struct ui_widget *w, void *arg) { (void)w; navigate(arg, "babrai://start", true); }
static void on_go(struct ui_widget *w, void *arg)
{
	(void)w;
	struct app *a = arg;
	navigate(a, ui_get_text(a->url_entry), true);
	ui_focus(a->viewport);
}

static void on_mark(struct ui_widget *w, void *arg)
{
	(void)w;
	struct app *a = arg;
	struct tab *t = &a->tabs[a->cur];
	for (int i = 0; i < a->nmarks; i++) {
		if (strcmp(a->marks[i].url, t->url) == 0) {
			for (int j = i; j + 1 < a->nmarks; j++) a->marks[j] = a->marks[j + 1];
			a->nmarks--;
			profile_save(a);
			refresh_ui(a);
			return;
		}
	}
	if (a->nmarks < MAX_MARKS) {
		for (int j = a->nmarks; j > 0; j--) a->marks[j] = a->marks[j - 1];
		a->nmarks++;
		struct bookmark *m = &a->marks[0];
		snprintf(m->title, sizeof(m->title), "%.24s", t->title);
		snprintf(m->url, sizeof(m->url), "%s", t->url);
		m->color = GFX_RGB(97, 85, 216);
		m->glyph = (char)toupper((unsigned char)(m->title[0] ? m->title[0] : 'B'));
		profile_save(a);
		refresh_ui(a);
	}
}

static void on_shield(struct ui_widget *w, void *arg)
{
	(void)w;
	struct app *a = arg;
	a->shield_on = !a->shield_on;
	profile_save(a);
	refresh_ui(a);
}

static void on_sec(struct ui_widget *w, void *arg)
{
	(void)w;
	navigate(arg, "babrai://about", true);
}

static void on_menu(struct ui_widget *w, void *arg)
{
	(void)w;
	struct app *a = arg;
	a->menu_open = !a->menu_open;
	ui_redraw(a->viewport);
}

static void on_devtools(struct ui_widget *w, void *arg)
{
	(void)w;
	struct app *a = arg;
	a->devtools_open = !a->devtools_open;
	a->repl_focused = a->devtools_open && (a->devtools_tab == 0);
	if (a->devtools_open) ui_focus(a->viewport);
	refresh_ui(a);
}

static bool on_key(struct ui *ui, int key, void *arg)
{
	struct app *a = arg;
	if (key == 0x14) { open_new_tab(a, "babrai://start"); return true; }
	if (key == 0x17) { on_close_tab(NULL, a); return true; }
	if (key == 0x0C) { ui_focus(a->url_entry); return true; }
	if (key == 0x12) { on_reload(NULL, a); return true; }
	if (key == 0x04) { on_mark(NULL, a); return true; }
	if (key == '\t' && a->ntabs > 1) {
		a->cur = (a->cur + 1) % a->ntabs;
		refresh_ui(a);
		return true;
	}
	if (key == 0x06) { /* Ctrl+F: Find in Page */
		a->find_open = !a->find_open;
		a->repl_focused = false;
		if (a->find_open) ui_focus(a->viewport);
		ui_redraw(a->viewport);
		return true;
	}
	if (key == 0x0B) { /* Ctrl+K: Toggle DevTools */
		on_devtools(NULL, a);
		return true;
	}
	if (key == 0x15) { /* Ctrl+U: View Source in DevTools */
		a->devtools_open = true;
		a->devtools_tab = 2;
		a->repl_focused = false;
		refresh_ui(a);
		return true;
	}
	if (key == 0x1D) { /* Ctrl+] : Zoom In */
		a->zoom_step = 1;
		refresh_ui(a);
		return true;
	}
	if (key == 0x1F) { /* Ctrl+- : Zoom Out / Reset */
		a->zoom_step = 0;
		refresh_ui(a);
		return true;
	}
	(void)ui;
	return false;
}

int main(int argc, char **argv)
{
	static struct app app;
	memset(&app, 0, sizeof(app));
	app.shield_on = true;
	app.hover_hit = -1;

	static const struct bookmark DEFAULTS[] = {
		{ "Google",          "https://www.google.com/",                       GFX_RGB(37, 99, 235),  'G' },
		{ "Wikipedia",       "https://en.wikipedia.org/wiki/Operating_system",GFX_RGB(15, 118, 110), 'W' },
		{ "Hacker News",     "https://news.ycombinator.com/",                 GFX_RGB(234, 88, 12),  'Y' },
		{ "DuckDuckGo",      "https://html.duckduckgo.com/html/",             GFX_RGB(217, 119, 6),  'D' },
		{ "YouTube",         "https://www.youtube.com/",                      GFX_RGB(220, 38, 38),  'Y' },
		{ "Babrai Settings", "babrai://settings",                             GFX_RGB(124, 58, 237), 'S' },
	};
	app.nmarks = (int)(sizeof(DEFAULTS) / sizeof(DEFAULTS[0]));
	memcpy(app.marks, DEFAULTS, sizeof(DEFAULTS));
	profile_load(&app);

	app.ui = ui_open("BabraiBrowser", 780, 540);
	if (!app.ui) {
		fprintf(stderr, "browser: cannot open window (is ManiDE running?)\n");
		return 1;
	}
	struct ui_widget *root = ui_root(app.ui);
	ui_set_padding(root, 6);

	struct ui_widget *tabbar = ui_hbox(root, 4);
	for (int i = 0; i < MAX_TABS; i++) {
		app.tab_btns[i] = ui_button(tabbar, "Tab", on_tab_click, &app);
		ui_set_visible(app.tab_btns[i], false);
	}
	app.btn_new = ui_button(tabbar, "+", on_new_tab, &app);
	app.btn_close = ui_button(tabbar, "x", on_close_tab, &app);

	struct ui_widget *nav = ui_hbox(root, 4);
	app.btn_back = ui_button(nav, "<", on_back, &app);
	app.btn_fwd = ui_button(nav, ">", on_fwd, &app);
	app.btn_reload = ui_button(nav, "R", on_reload, &app);
	app.btn_home = ui_button(nav, "Home", on_home, &app);
	app.btn_sec = ui_button(nav, "CORE", on_sec, &app);
	app.url_entry = ui_entry(nav, "babrai://start", URL_MAX - 1, on_go, &app);
	ui_set_expand(app.url_entry, 1);
	app.btn_go = ui_button(nav, "Go", on_go, &app);
	app.btn_mark = ui_button(nav, "+Mark", on_mark, &app);
	app.btn_shield = ui_button(nav, "Shield:ON(0)", on_shield, &app);
	app.btn_devtools = ui_button(nav, "Dev", on_devtools, &app);
	app.btn_menu = ui_button(nav, "...", on_menu, &app);

	app.viewport = ui_custom(root, &VP_OPS, &app);
	ui_set_expand(app.viewport, 1);

	app.status_lbl = ui_label(root, "Ready");
	ui_set_text_color(app.status_lbl, ui_theme.dim);

	ui_on_key(app.ui, on_key, &app);
	open_new_tab(&app, argc > 1 ? argv[1] : "babrai://start");
	ui_focus(app.viewport);
	ui_run(app.ui);

	for (int i = 0; i < app.ntabs; i++) tab_clear_doc(&app.tabs[i]);
	ui_free(app.ui);
	return 0;
}
