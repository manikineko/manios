/* ManiDE: the ManiOS desktop (M12, M18) -- a tiling window manager,
 * its compositor, status bar, menu and run prompt. Design:
 * docs/desktop/DESIGN.md. One process:
 *
 *   main.c   start-up, the session, the main loop, launching, exit
 *   wsys.c   the /dev/wsys file server (zrpsrv.h): windows as files
 *   tile.c   workspaces, layouts, focus
 *   bar.c    the status bar's facts: time, CPU, memory, network
 *   draw.c   composition: bar, panes, menu, prompt, pointer
 *   input.c  keys (Alt bindings) and the mouse
 */
#ifndef MANIDE_H
#define MANIDE_H

#include <gfx.h>
#include <stdbool.h>
#include <zrpsrv.h>

#define BAR_H 22        /* the status bar */
#define HEAD_H 19       /* a pane's title strip */
#define GAP 4           /* between panes, and around them */
#define CLOSE_W 13      /* the close mark at a strip's right end */
#define FOLD_W 13       /* the fold/unfold mark beside close */
#define MAX_WINDOWS 16
#define WORKSPACES 9
#define TITLE_MAX 48
#define EVENT_QUEUE 1024
#define MIN_SIZE 16
#define MD_ICON_SZ    16
#define MD_ICON_COUNT 18
#define MD_ICON_START 0
enum md_icon {
	MD_ICON_ABOUT = 1, MD_ICON_BABRAI, MD_ICON_CALCULATOR, MD_ICON_CLOCK,
	MD_ICON_EDITOR, MD_ICON_FILES, MD_ICON_LOCK, MD_ICON_MANIDOS,
	MD_ICON_MANIWRITE, MD_ICON_NETSURF, MD_ICON_PAINT, MD_ICON_PROCESSES,
	MD_ICON_SETTINGS, MD_ICON_SYSTEM_INFO, MD_ICON_TERMINAL, MD_ICON_WELCOME, MD_ICON_SOFTWARE,
};
#define MD_START_SZ   24
#define PROMPT_MAX 60
#define PASS_MAX 32

enum wallpaper_choice { WP_CAT, WP_HILL, WP_NONE, WP_COUNT };
enum accent_choice { ACC_CYAN, ACC_BLUE, ACC_VIOLET, ACC_EMERALD, ACC_AMBER, ACC_COUNT };
enum lock_theme { LOCK_CLASSIC, LOCK_FROSTED, LOCK_MAGAZINE, LOCK_COUNT };
enum settings_tab { SET_APPEARANCE, SET_SOUND, SET_NETWORK, SET_SECURITY, SET_SYSTEM, SET_TABS };

/* The palette (DESIGN.md §6): frosted glass, dark desk, cyan focus,
 * amber accent, ManiOS warm mark for what is current. */
#define C_DESK      GFX_RGB(0x08, 0x0A, 0x0E)
#define C_BAR       GFX_RGB(0x0E, 0x12, 0x1A)
#define C_PANE      GFX_RGB(0x0B, 0x0E, 0x14)
#define C_HEAD      GFX_RGB(0x10, 0x15, 0x1D)
#define C_EDGE      GFX_RGB(0x22, 0x2B, 0x36)
#define C_FOCUS     GFX_RGB(0x4E, 0xD8, 0xEC)
#define C_ACCENT    GFX_RGB(0xF0, 0x9A, 0x3E)
#define C_TEXT      GFX_RGB(0xE8, 0xEC, 0xF2)
#define C_DIM       GFX_RGB(0x8A, 0x94, 0xA2)
#define C_DARK      GFX_RGB(0x0A, 0x0D, 0x12)
#define C_GREEN     GFX_RGB(0x8F, 0xC8, 0x6A)
#define C_MENU      GFX_RGB(0x14, 0x1A, 0x22)
/* Frosted glass layer tints (used by aero_glass in lock.c / draw.c). */
#define GLASS_FROST_TOP   GFX_RGBA(0x10, 0x1A, 0x26, 200)
#define GLASS_FROST_BOT   GFX_RGBA(0x08, 0x0E, 0x16, 210)
#define GLASS_FROST_RIM   GFX_RGBA(0x6E, 0xA8, 0xB8, 140)

enum layout { LAYOUT_GRID, LAYOUT_TALL, LAYOUT_MONO, LAYOUTS };

struct window {
	int id;
	char title[TITLE_MAX + 1];
	int ws;                  /* its workspace, 0 to WORKSPACES - 1 */
	bool shown;              /* on the workspace in view, and tiled */
	bool folded;             /* shaded down to a compact Aero glass tab */
	struct gfx_rect pane;    /* its place on screen: edge, strip, content */
	struct gfx_rect content; /* where its image goes */
	int told_w, told_h;      /* the size last offered ("r W H") */
	struct gfx_canvas *image; /* its pixels, at the size it chose */
	struct zsrv_node *dir, *image_node, *event_node;
	struct zsrv_fid *owner;  /* the fid on `new` that made it */
	char events[EVENT_QUEUE];
	int nevents;             /* bytes queued: whole lines */
};

struct workspace {
	enum layout layout;
	int master;               /* LAYOUT_TALL: the first pane's share, % */
	struct window *focus;     /* the focus when last shown */
};

struct menu_item {
	const char *label;
	const char *command; /* NULL: a separator, or "Exit ManiDE" if label is set */
	int icon; /* MD_ICON_* index into MD_ICONS_16 */
};

struct desktop {
	int width, height;
	struct gfx_screen screen;
	struct gfx_canvas *back;
	struct gfx_canvas *wallpaper;
	struct zsrv *srv;
	int kbd, mouse;

	struct window *order[MAX_WINDOWS]; /* the tiling order */
	int count;
	struct window *focus;
	int ws;                             /* the workspace in view */
	int place_ws;                       /* where new windows go */
	struct workspace wss[WORKSPACES];
	int next_id;

	struct gfx_rect damage;

	int px, py, buttons;     /* the pointer */
	struct window *grab;     /* gets the pointer while a button is held */
	bool alt_next;           /* the next key byte came with Alt */

	bool menu_open;
	int menu_sel;
	bool prompt_open;
	char prompt[PROMPT_MAX + 1];
	char hint[128];          /* what Tab could complete */

	bool quit;
	char osd[32];        /* a message shown for a moment at the bottom of the screen (volume) */
	uint32_t osd_until;  /* uptime ms; 0: none */
	bool quiet; /* on a VESA framebuffer: no console messages, they would be drawn over the desktop */
	bool has_audio;

	int wp_choice;
	int accent_choice;
	int lock_theme;       /* lock screen theme: LOCK_CLASSIC, LOCK_FROSTED, LOCK_MAGAZINE */
	int cfg_width, cfg_height;
	bool sound_enabled;
	bool lock_on_start;
	bool lock_default;   /* the lock password is still the shipped "manios": the lock screen says so */
	char lock_hash[160]; /* sha256:SALT:HASH of the lock password (1.0: no longer kept as typed) */
	bool cfg_dirty;
	bool locked;
	char lock_input[PASS_MAX + 1];
	char lock_error[32];

	bool settings_open;
	int set_tab;
	bool set_show_pass;
	char set_pass[PASS_MAX + 1];
	char set_status[96];
	int menu_power_arm;         /* 1: Restart was picked once in the F1 menu, 2: Power off */
	uint32_t menu_power_until;  /* ...pick it again before this (uptime ms) to do it */
	int set_power_arm;          /* 1: Reboot was clicked once, 2: Power Off */
	uint32_t set_power_until;   /* ...and a second click before this (uptime ms) confirms it */
	const char *exit_action;    /* run once ManiDE has closed and the chime has played */
	int wifi_sel;
	char wifi_pass[PASS_MAX + 1];
	bool wifi_joining;      /* a background join was started; Settings follows it */
	char wifi_join_ssid[33];
	char wifi_join_psk[65]; /* its key (not the passphrase): saved once joined */
	uint32_t wifi_poll_at;  /* uptime ms of the next look at /dev/wifi */
};

extern struct desktop D;
extern const struct menu_item MENU[];
extern const int MENU_COUNT;

/* The new ManiDE icons (icons.c): 16x16 set + the 24x24 start orb. */
extern const uint32_t MD_ICONS_16[MD_ICON_COUNT][MD_ICON_SZ * MD_ICON_SZ];
extern const uint32_t MD_START_ICON[MD_START_SZ * MD_START_SZ];

/* main.c */
void launch(const char *command);
int play_sound(const char *name);
int resize_display(int width, int height);
void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* wsys.c */
int wsys_init(int fd);
void window_destroy(struct window *w);
void post_event(struct window *w, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* tile.c */
void retile(void);
void set_focus(struct window *w);
void focus_step(int delta);
void swap_step(int delta);
void show_workspace(int ws);
void send_to_workspace(struct window *w, int ws);
void next_layout(void);
void grow_master(int delta);
void toggle_fold(struct window *w);
const char *layout_name(enum layout l);
struct gfx_rect tiling_area(void);
struct gfx_rect strip_rect(const struct window *w);
struct gfx_rect close_rect(const struct window *w);
struct gfx_rect fold_rect(const struct window *w);
struct window *window_at(int x, int y);
void add_window(struct window *w);
void remove_window(struct window *w);

/* bar.c */
void bar_init(void);
/* Refreshes the facts; true when the bar's text changed. */
bool bar_update(void);
/* The facts, and the date and time. */
const char *bar_left(void);
const char *bar_right(void);

struct prop_glyph {
	uint8_t code;
	uint8_t w, h;
	int8_t xo, yo;
	uint8_t adv;
	uint16_t off;
};

struct prop_font {
	uint8_t line_h;
	uint8_t count;
	const struct prop_glyph *glyphs;
	const uint8_t *data;
};

extern const struct prop_font ui_font_12;
extern const struct prop_font ui_font_20;
extern const struct prop_font ui_font_clock;

/* draw.c */
int ui_text(struct gfx_canvas *c, const struct prop_font *f, int x, int y, const char *s,
            gfx_color color);
int ui_text_width(const struct prop_font *f, const char *s);
void aero_glass(struct gfx_canvas *c, struct gfx_rect r, gfx_color top, gfx_color bot,
                uint8_t shine);
void aero_shadow(struct gfx_canvas *c, struct gfx_rect r);
void damage(struct gfx_rect r);
void damage_all(void);
void damage_bar(void);
void compose(void);
struct gfx_rect cursor_rect(void);
/* Where the bar shows "ManiDE" (the menu) and workspace ws. */
struct gfx_rect bar_logo_rect(void);
struct gfx_rect osd_rect(void);
void volume_key(const char *cmd);
struct gfx_rect bar_ws_rect(int ws);
struct gfx_rect menu_item_rect(int i);
struct gfx_rect menu_rect(void);

/* input.c */
void handle_key(int key, bool alt);
void handle_mouse(int dx, int dy, int buttons);
void open_prompt(void);

/* wallpaper.c */
struct gfx_canvas *wallpaper_load(const char *path, int width, int height);

/* lock.c */
void config_load(void);
void set_wallpaper_choice(int choice);
gfx_color theme_focus(void);
gfx_color theme_glass_top(bool focused);
gfx_color theme_glass_bot(bool focused);
void lock_open(void);
void lock_key(int key);
void lock_click(int x, int y);
void draw_lock(struct gfx_canvas *c);
void settings_open(void);
void settings_key(int key);
void settings_click(int x, int y);
void settings_tick(void); /* follows a Wi-Fi join that runs in the background */
void draw_settings(struct gfx_canvas *c);

#endif
