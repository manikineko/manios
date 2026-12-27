/* Lock screen, tabbed Aero Settings Control Panel, theme palette, and config persistence.
 *
 * Lock screen: calm sky-blue gradient, large purple Roboto HH:MM clock and white
 * date in the top-left, and a frosted Aero glass password prompt.
 *
 * Settings (520x340 Aero Control Panel with sidebar):
 *   - Appearance: visual wallpaper thumbnails, live Aero accent color, default layout
 *   - Sound:      mute/unmute system sounds + live Test buttons for all 4 chimes
 *   - Security:   change lock password (show/hide), lock-on-start toggle, Lock Now
 *   - System:     live host/kernel/display/memory/network/audio info + Reboot / Power Off
 */
#include <errno.h>
#include <auth.h>
#include "manide.h"
#include <dirent.h>
#include <manios.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wpapsk.h>

#define KEY_ESCAPE 0x1B
#define KEY_TAB '\t'

static const char *const WP_NAMES[WP_COUNT] = { "Cyan Cat", "Green Hill", "Solid Dark" };
static const char *const WP_KEYS[WP_COUNT] = { "cat", "hill", "none" };
static const char *const WP_FILES[WP_COUNT] = { "wallpaper", "hill", NULL };
static struct gfx_canvas *wp_thumbs[WP_COUNT];

static const char *const TAB_NAMES[SET_TABS] = { "Appearance", "Sound", "Network", "Security", "System" };

static const char *const LOCK_THEME_NAMES[LOCK_COUNT] = { "Classic", "Frosted", "Magazine" };

struct wifi_entry {
	char ssid[33];
	bool secure;
	int signal;
	int channel;
};

struct wifi_info {
	bool available;
	bool connected;
	bool connecting; /* a join runs in the background */
	int error;       /* why the last join failed (errno), 0: it did not */
	char note[320];  /* what the driver says: its stage, or why not */
	char ssid[33];
	char driver[32];
	int signal;
	struct wifi_entry nets[4];
	int count;
};

static long slurp_small(const char *path, char *buf, size_t size);

static void read_wifi_info(struct wifi_info *w)
{
	memset(w, 0, sizeof(*w));
	char buf[1024];
	if (slurp_small("/dev/wifi", buf, sizeof(buf)) <= 0) {
		return;
	}
	w->available = true;
	for (char *line = strtok(buf, "\r\n"); line; line = strtok(NULL, "\r\n")) {
		if (!strcmp(line, "state connected")) {
			w->connected = true;
		} else if (!strcmp(line, "state connecting")) {
			w->connecting = true;
		} else if (!strncmp(line, "error ", 6)) {
			w->error = atoi(line + 6);
		} else if (!strncmp(line, "note ", 5)) {
			strlcpy(w->note, line + 5, sizeof(w->note));
		} else if (!strncmp(line, "ssid ", 5)) {
			strlcpy(w->ssid, line + 5, sizeof(w->ssid));
		} else if (!strncmp(line, "driver ", 7)) {
			strlcpy(w->driver, line + 7, sizeof(w->driver));
		} else if (!strncmp(line, "signal ", 7)) {
			w->signal = atoi(line + 7);
		} else if (!strncmp(line, "net ", 4) && w->count < 4) {
			struct wifi_entry *e = &w->nets[w->count];
			char *p = line + 4;
			char *sp = p;
			size_t n = 0;
			while (*sp && *sp != ' ') { /* "\\ " is a space inside the name */
				if (*sp == '\\' && sp[1]) {
					sp++;
				}
				if (n + 1 < sizeof(e->ssid)) {
					e->ssid[n++] = *sp;
				}
				sp++;
			}
			e->ssid[n] = '\0';
			if (*sp != ' ') continue;
			sp++;
			char *sp2 = strchr(sp, ' ');
			if (!sp2) continue;
			*sp2++ = '\0';
			e->secure = strcmp(sp, "Open") != 0;
			e->signal = atoi(sp2);
			char *sp3 = strchr(sp2, ' ');
			e->channel = sp3 ? atoi(sp3 + 1) : 1;
			w->count++;
		}
	}
}

/* Why a Wi-Fi command failed, from the negative errno wifi_cmd() returns. */
static const char *wifi_fail_text(int rc)
{
	switch (-rc) {
	case EACCES:
		return "Passphrase too short (min 6)";
	case EBUSY:
		return "Still connecting, wait a moment";
	case ENOSYS:
		return "This Wi-Fi driver can scan but cannot join networks yet";
	case ENODEV:
		return "No Wi-Fi driver for this adapter";
	case ENOENT:
		return "That network is gone: scan again";
	default:
		return "Could not connect";
	}
}

/* Why a background join failed, from the errno /dev/wifi reports. */
static const char *wifi_join_fail_text(int err)
{
	switch (err) {
	case EACCES:
		return "Could not connect: wrong passphrase?";
	case ETIMEDOUT:
		return "Could not connect: no answer";
	case EIO:
		return "Could not connect: the adapter failed";
	case ENOENT:
		return "That network is gone: scan again";
	default:
		return "Could not connect";
	}
}

static int wifi_cmd(const char *cmd)
{
	int fd = open("/dev/wifi", OWRITE);
	if (fd < 0) {
		return -1;
	}
	long n = write(fd, cmd, strlen(cmd));
	int err = errno;
	close(fd);
	return n < 0 ? (err > 0 ? -err : -1) : 0;
}

struct accent_def {
	const char *name;
	gfx_color focus;
	gfx_color glass_top;
	gfx_color glass_bot;
	gfx_color rim;
};

static const struct accent_def ACCENTS[ACC_COUNT] = {
	{ "Cyan",    GFX_RGB(0x3F, 0xC8, 0xD8), GFX_RGBA(0x16, 0x4E, 0x74, 224), GFX_RGBA(0x0D, 0x2E, 0x48, 236), GFX_RGBA(0x88, 0xE2, 0xFA, 180) },
	{ "Blue",    GFX_RGB(0x5A, 0xA8, 0xFA), GFX_RGBA(0x18, 0x3E, 0x7A, 224), GFX_RGBA(0x0E, 0x24, 0x4C, 236), GFX_RGBA(0x98, 0xC8, 0xFF, 180) },
	{ "Violet",  GFX_RGB(0xA4, 0x78, 0xF8), GFX_RGBA(0x3A, 0x26, 0x72, 224), GFX_RGBA(0x22, 0x16, 0x48, 236), GFX_RGBA(0xC8, 0xAE, 0xFF, 180) },
	{ "Emerald", GFX_RGB(0x4E, 0xD4, 0x8E), GFX_RGBA(0x14, 0x52, 0x3C, 224), GFX_RGBA(0x0C, 0x32, 0x24, 236), GFX_RGBA(0x90, 0xF0, 0xBC, 180) },
	{ "Amber",   GFX_RGB(0xF0, 0x9A, 0x3E), GFX_RGBA(0x64, 0x3C, 0x16, 224), GFX_RGBA(0x3E, 0x24, 0x0E, 236), GFX_RGBA(0xFF, 0xCE, 0x8E, 180) },
};

static const struct {
	const char *label;
	int w, h;
} RESOLUTIONS[4] = {
	{ "640x480",  640,  480 },
	{ "800x600",  800,  600 },
	{ "1024x768", 1024, 768 },
	{ "1280x720", 1280, 720 },
};

static const struct {
	const char *label;
	const char *file;
} SOUNDS[4] = {
	{ "Startup chime",       "startup.wav" },
	{ "Shutdown chime",      "shutdown.wav" },
	{ "Notification / Bell", "notify.wav" },
	{ "Error / Alert",       "error.wav" },
};

static const char *const WEEKDAYS[7] = {
	"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday",
};
static const char *const MONTHS[12] = {
	"January", "February", "March", "April", "May", "June",
	"July", "August", "September", "October", "November", "December",
};

gfx_color theme_focus(void)
{
	int i = D.accent_choice >= 0 && D.accent_choice < ACC_COUNT ? D.accent_choice : 0;
	return ACCENTS[i].focus;
}

gfx_color theme_glass_top(bool focused)
{
	if (!focused) {
		return GFX_RGBA(0x14, 0x28, 0x3C, 205);
	}
	int i = D.accent_choice >= 0 && D.accent_choice < ACC_COUNT ? D.accent_choice : 0;
	return ACCENTS[i].glass_top;
}

gfx_color theme_glass_bot(bool focused)
{
	if (!focused) {
		return GFX_RGBA(0x0D, 0x1A, 0x28, 220);
	}
	int i = D.accent_choice >= 0 && D.accent_choice < ACC_COUNT ? D.accent_choice : 0;
	return ACCENTS[i].glass_bot;
}

static gfx_color theme_rim(void)
{
	int i = D.accent_choice >= 0 && D.accent_choice < ACC_COUNT ? D.accent_choice : 0;
	return ACCENTS[i].rim;
}

static void civil(long days, int *year, int *month, int *day)
{
	long z = days + 719468;
	long era = z / 146097;
	long doe = z - era * 146097;
	long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	long mp = (5 * doy + 2) / 153;
	*day = (int)(doy - (153 * mp + 2) / 5 + 1);
	*month = (int)(mp < 10 ? mp + 3 : mp - 9);
	*year = (int)(yoe + era * 400 + (*month <= 2));
}

static long slurp_small(const char *path, char *buf, size_t size)
{
	int fd = open(path, OREAD);
	if (fd < 0) {
		return -1;
	}
	long n = read(fd, buf, size - 1);
	close(fd);
	buf[n > 0 ? n : 0] = '\0';
	return n;
}

/* --- config --- */

static void apply_cfg_file(const char *path)
{
	char buf[512];
	if (slurp_small(path, buf, sizeof(buf)) <= 0) {
		return;
	}
	for (char *line = strtok(buf, "\r\n"); line; line = strtok(NULL, "\r\n")) {
		if (!strncmp(line, "passhash=sha256:", 16)) {
			strlcpy(D.lock_hash, line + 9, sizeof(D.lock_hash));
		} else if (!strncmp(line, "password=", 9) && line[9]) {
			/* before 1.0 the password was kept as it was typed: keep it as a hash from now on */
			auth_hash_password(line + 9, D.lock_hash);
			D.cfg_dirty = true;
		} else if (!strncmp(line, "wallpaper=", 10)) {
			for (int i = 0; i < WP_COUNT; i++) {
				if (!strcmp(line + 10, WP_KEYS[i])) {
					D.wp_choice = i;
				}
			}
		} else if (!strncmp(line, "accent=", 7)) {
			int a = atoi(line + 7);
			if (a >= 0 && a < ACC_COUNT) {
				D.accent_choice = a;
			}
		} else if (!strncmp(line, "lock_theme=", 11)) {
			int t = atoi(line + 11);
			if (t >= 0 && t < LOCK_COUNT) {
				D.lock_theme = t;
			}
		} else if (!strncmp(line, "sound=", 6)) {
			D.sound_enabled = atoi(line + 6) != 0;
		} else if (!strncmp(line, "lock_on_start=", 14)) {
			D.lock_on_start = atoi(line + 14) != 0;
		} else if (!strncmp(line, "layout=", 7)) {
			int l = atoi(line + 7);
			if (l >= 0 && l < LAYOUTS) {
				for (int w = 0; w < WORKSPACES; w++) {
					D.wss[w].layout = (enum layout)l;
				}
			}
		} else if (!strncmp(line, "resolution=", 11)) {
			char *x = strchr(line + 11, 'x');
			if (x) {
				int rw = atoi(line + 11);
				int rh = atoi(x + 1);
				if (rw >= 640 && rh >= 480) {
					D.cfg_width = rw;
					D.cfg_height = rh;
				}
			}
		}
	}
}

static void config_save(void);

void config_load(void)
{
	auth_hash_password("manios", D.lock_hash); /* until one is set: "manios" */
	D.wp_choice = WP_CAT;
	D.accent_choice = ACC_CYAN;
	D.lock_theme = LOCK_CLASSIC;
	D.sound_enabled = true;
	D.lock_on_start = false;
	apply_cfg_file("/boot/etc/manide.cfg");
	DIR *d = opendir("/n");
	struct dirent *e;
	while (d && (e = readdir(d))) {
		char p[128];
		snprintf(p, sizeof(p), "/n/%s/manios/etc/manide.cfg", e->d_name);
		apply_cfg_file(p);
	}
	if (d) {
		closedir(d);
	}
	if (D.cfg_dirty) { /* a pre-1.0 file with the password in clear text: rewrite it hashed */
		D.cfg_dirty = false;
		config_save();
	}
}

static void config_save(void)
{
	DIR *d = opendir("/n");
	struct dirent *e;
	while (d && (e = readdir(d))) {
		char dir[128], p[144];
		snprintf(dir, sizeof(dir), "/n/%s/manios/etc", e->d_name);
		int dfd = open(dir, OREAD);
		if (dfd < 0) {
			continue;
		}
		close(dfd);
		snprintf(p, sizeof(p), "%s/manide.cfg", dir);
		int fd = open(p, OWRITE | O_CREAT | O_TRUNC);
		if (fd >= 0) {
			char out[400];
			int len = snprintf(out, sizeof(out),
			                   "passhash=%s\nwallpaper=%s\naccent=%d\nlock_theme=%d\nsound=%d\n"
			                   "lock_on_start=%d\nlayout=%d\nresolution=%dx%d\n",
			                   D.lock_hash, WP_KEYS[D.wp_choice], D.accent_choice,
			                   D.lock_theme,
			                   D.sound_enabled ? 1 : 0, D.lock_on_start ? 1 : 0,
			                   (int)D.wss[D.ws].layout, D.width, D.height);
			if (len > 0) {
				write(fd, out, (size_t)len);
			}
			close(fd);
			break;
		}
	}
	if (d) {
		closedir(d);
	}
}

/* The network joined here is kept for the next start (setup joins it):
 * manios/etc/wifi.cfg on the first disk that has manios/etc, with the
 * network's key, never the passphrase. NULL ssid: forgotten. */
static void wifi_remember(const char *ssid, const char *psk)
{
	DIR *d = opendir("/n");
	struct dirent *e;
	while (d && (e = readdir(d))) {
		char dir[128], p[144];
		snprintf(dir, sizeof(dir), "/n/%s/manios/etc", e->d_name);
		int dfd = open(dir, OREAD);
		if (dfd < 0) {
			continue;
		}
		close(dfd);
		snprintf(p, sizeof(p), "%s/wifi.cfg", dir);
		if (!ssid) {
			unlink(p);
			continue;
		}
		int fd = open(p, OWRITE | O_CREAT | O_TRUNC);
		if (fd >= 0) {
			char out[200];
			int len = snprintf(out, sizeof(out),
			                   "# The Wi-Fi network joined at each start (setup); psk is its WPA2 key.\n"
			                   "ssid=%s\npsk=%s\n", ssid, psk);
			if (len > 0) {
				write(fd, out, (size_t)len);
			}
			memset(out, 0, sizeof(out));
			close(fd);
			break;
		}
	}
	if (d) {
		closedir(d);
	}
}

static struct gfx_canvas *load_wp_asset(const char *file, int w, int h)
{
	if (!file) {
		return NULL;
	}
	char path[64];
	snprintf(path, sizeof(path), "/boot/share/manide/%s", file);
	struct gfx_canvas *c = wallpaper_load(path, w, h);
	if (c) {
		return c;
	}
	DIR *d = opendir("/n");
	struct dirent *e;
	while (!c && d && (e = readdir(d))) {
		char p[128];
		snprintf(p, sizeof(p), "/n/%s/manios/pkg/share/manide/%s", e->d_name, file);
		c = wallpaper_load(p, w, h);
		if (!c && !strcmp(file, "wallpaper")) {
			snprintf(p, sizeof(p), "/n/%s/manios/pkg/share/manide/wall.mwp", e->d_name);
			c = wallpaper_load(p, w, h);
		}
	}
	if (d) {
		closedir(d);
	}
	return c;
}

void set_wallpaper_choice(int choice)
{
	if (choice < 0 || choice >= WP_COUNT) {
		return;
	}
	D.wp_choice = choice;
	gfx_canvas_free(D.wallpaper);
	D.wallpaper = load_wp_asset(WP_FILES[choice], D.width, D.height);
	damage_all();
}

/* --- lock screen --- */

static struct gfx_rect lock_card_rect(void)
{
	int w = 290, h = 116;
	int x = (D.width - w) / 2;
	int y = D.height * 58 / 100;
	if (y + h + 20 > D.height) {
		y = D.height - h - 20;
	}
	return (struct gfx_rect){ x, y, w, h };
}

static struct gfx_rect lock_btn_rect(void)
{
	struct gfx_rect c = lock_card_rect();
	return (struct gfx_rect){ c.x + c.w - 86, c.y + c.h - 32, 72, 22 };
}

void lock_open(void)
{
	D.menu_open = false;
	D.prompt_open = false;
	D.settings_open = false;
	D.locked = true;
	D.lock_default = auth_check_line(D.lock_hash, "manios");
	D.lock_input[0] = '\0';
	D.lock_error[0] = '\0';
	damage_all();
}

static void lock_submit(void)
{
	if (auth_check_line(D.lock_hash, D.lock_input)) {
		D.locked = false;
		D.lock_input[0] = '\0';
		D.lock_error[0] = '\0';
		play_sound("notify.wav");
		damage_all();
	} else {
		D.lock_input[0] = '\0';
		strlcpy(D.lock_error, "Wrong password", sizeof(D.lock_error));
		play_sound("error.wav");
		damage(lock_card_rect());
	}
}

void lock_key(int key)
{
	size_t len = strlen(D.lock_input);
	if (key == '\n' || key == '\r') {
		lock_submit();
		return;
	}
	if (key == '\b' || key == 0x7F) {
		if (len) {
			D.lock_input[len - 1] = '\0';
		}
	} else if (key == 0x15) {
		D.lock_input[0] = '\0';
	} else if (key >= ' ' && key <= '~' && len + 1 < sizeof(D.lock_input)) {
		D.lock_input[len] = (char)key;
		D.lock_input[len + 1] = '\0';
		D.lock_error[0] = '\0';
	}
	damage(lock_card_rect());
}

void lock_click(int x, int y)
{
	struct gfx_rect btn = lock_btn_rect();
	if (D.lock_theme == LOCK_MAGAZINE) {
		btn = (struct gfx_rect){ lock_card_rect().x + lock_card_rect().w / 2 - 36,
		                         lock_card_rect().y + lock_card_rect().h - 34, 72, 26 };
	}
	if (gfx_contains(btn, x, y)) {
		lock_submit();
	}
}

void draw_lock(struct gfx_canvas *c)
{
	int w = D.width, h = D.height;
	struct gfx_rect clip = c->clip;
	int x0 = clip.x < 0 ? 0 : clip.x;
	int y0 = clip.y < 0 ? 0 : clip.y;
	int x1 = clip.x + clip.w > w ? w : clip.x + clip.w;
	int y1 = clip.y + clip.h > h ? h : clip.y + clip.h;

	/* Background by theme. */
	if (D.lock_theme == LOCK_FROSTED && D.wallpaper) {
		gfx_blit(c, 0, 0, D.wallpaper, (struct gfx_rect){ 0, 0, w, h });
		/* Dim the wallpaper behind the lock. */
		for (int y = y0; y < y1; y++) {
			uint32_t *row = c->pixels + (size_t)y * (size_t)w;
			for (int x = x0; x < x1; x++) {
				uint32_t p = row[x];
				uint8_t r = GFX_R(p) / 2, g = GFX_G(p) / 2, b = GFX_B(p) / 2;
				row[x] = GFX_RGBA(r, g, b, 255);
			}
		}
	} else if (D.lock_theme == LOCK_MAGAZINE) {
		/* Magazine: dark background, large clock centered. */
		int denom = (w > 1 ? w - 1 : 1) + (h > 1 ? h - 1 : 1);
		for (int y = y0; y < y1; y++) {
			uint32_t *row = c->pixels + (size_t)y * (size_t)w;
			for (int x = x0; x < x1; x++) {
				int t = ((w - 1 - x) * 120 + y * 180) / denom;
				if (t < 0) t = 0;
				if (t > 255) t = 255;
				int r = 0x0A + (0x1A - 0x0A) * t / 255;
				int g = 0x0D + (0x1F - 0x0D) * t / 255;
				int b = 0x12 + (0x2A - 0x12) * t / 255;
				row[x] = GFX_RGB(r, g, b);
			}
		}
	} else {
		/* Classic: calm sky-blue gradient. */
		int denom = (w > 1 ? w - 1 : 1) + (h > 1 ? h - 1 : 1);
		for (int y = y0; y < y1; y++) {
			uint32_t *row = c->pixels + (size_t)y * (size_t)w;
			for (int x = x0; x < x1; x++) {
				int t = ((w - 1 - x) * 180 + y * 255) / denom;
				if (t < 0) t = 0;
				if (t > 255) t = 255;
				int r = 0x52 + (0x8A - 0x52) * t / 255;
				int g = 0x7E + (0xB0 - 0x7E) * t / 255;
				int b = 0xC2 + (0xE0 - 0xC2) * t / 255;
				row[x] = GFX_RGB(r, g, b);
			}
		}
	}

	char tbuf[24];
	unsigned long secs = slurp_small("/dev/time", tbuf, sizeof(tbuf)) > 0 ? strtoul(tbuf, NULL, 10) : 0;
	long days = (long)(secs / 86400);
	int year, month, day;
	civil(days, &year, &month, &day);
	int wday = (int)((days + 4) % 7);
	if (wday < 0) wday += 7;
	unsigned long s = secs % 86400;

	char hhmm[8], date[48];
	snprintf(hhmm, sizeof(hhmm), "%02lu:%02lu", s / 3600, s / 60 % 60);
	snprintf(date, sizeof(date), "%s, %d %s",
	         WEEKDAYS[wday], day, MONTHS[(month >= 1 && month <= 12) ? month - 1 : 0]);

	if (D.lock_theme == LOCK_MAGAZINE) {
		/* Magazine: large centered clock. */
		int cw = ui_text_width(&ui_font_clock, hhmm);
		int cx = (w - cw) / 2;
		int cy = h / 3;
		ui_text(c, &ui_font_clock, cx + 3, cy + 3, hhmm, GFX_RGBA(0x00, 0x00, 0x00, 120));
		ui_text(c, &ui_font_clock, cx, cy, hhmm, C_TEXT);
		int dw = ui_text_width(&ui_font_20, date);
		int dx = (w - dw) / 2;
		int dy = cy + ui_font_clock.line_h + 16;
		ui_text(c, &ui_font_20, dx + 2, dy + 2, date, GFX_RGBA(0x00, 0x00, 0x00, 100));
		ui_text(c, &ui_font_20, dx, dy, date, C_DIM);
	} else {
		/* Classic / Frosted: clock top-left. */
		int cx = D.width * 7 / 100;
		int cy = D.height * 12 / 100;
		ui_text(c, &ui_font_clock, cx + 2, cy + 2, hhmm, GFX_RGBA(0x4A, 0x35, 0xA8, 70));
		ui_text(c, &ui_font_clock, cx, cy, hhmm, GFX_RGB(0x6E, 0x56, 0xD8));
		int dy = cy + ui_font_clock.line_h + 4;
		ui_text(c, &ui_font_20, cx + 2, dy, date, GFX_RGBA(255, 255, 255, 240));
	}

	/* Password card. */
	struct gfx_rect card = lock_card_rect();
	if (D.lock_theme == LOCK_MAGAZINE) {
		card.y = h * 60 / 100;
		if (card.y + card.h + 20 > h) {
			card.y = h - card.h - 20;
		}
		card.x = (w - card.w) / 2;
	}
	aero_shadow(c, card);
	aero_glass(c, card, GLASS_FROST_TOP, GLASS_FROST_BOT, 48);
	gfx_outline(c, card, theme_rim());
	ui_text(c, &ui_font_12, card.x + 14, card.y + 10, "ManiOS Locked", C_TEXT);
	ui_text(c, &ui_font_12, card.x + 14, card.y + 27,
	        D.lock_default ? "No password set yet: it is \"manios\"" : "Enter password to unlock:", C_DIM);

	struct gfx_rect field = { card.x + 14, card.y + 46, card.w - 28, 24 };
	gfx_fill(c, field, GFX_RGBA(0x06, 0x10, 0x1A, 225));
	gfx_outline(c, field, theme_focus());

	char stars[PASS_MAX + 1];
	size_t n = strlen(D.lock_input);
	if (n > PASS_MAX) n = PASS_MAX;
	memset(stars, '*', n);
	stars[n] = '\0';
	int tx = field.x + 8;
	int ty = field.y + (field.h - ui_font_12.line_h) / 2;
	int end = tx + ui_text(c, &ui_font_12, tx, ty, stars, C_TEXT);
	if (end < field.x + field.w - 6) {
		gfx_fill(c, (struct gfx_rect){ end + 1, ty + 1, 2, 12 }, theme_focus());
	}

	if (D.lock_error[0]) {
		ui_text(c, &ui_font_12, card.x + 14, card.y + card.h - 28, D.lock_error, C_ACCENT);
	}
	struct gfx_rect btn = lock_btn_rect();
	if (D.lock_theme == LOCK_MAGAZINE) {
		btn = (struct gfx_rect){ card.x + card.w / 2 - 36, card.y + card.h - 34, 72, 26 };
	}
	aero_glass(c, btn, GFX_RGBA(0x4E, 0xD8, 0xEC, 245), GFX_RGBA(0x28, 0x9C, 0xB8, 250), 80);
	gfx_outline(c, btn, GFX_RGBA(0xB8, 0xF4, 0xFF, 180));
	int bw = ui_text_width(&ui_font_12, "Unlock");
	ui_text(c, &ui_font_12, btn.x + (btn.w - bw) / 2, btn.y + (btn.h - ui_font_12.line_h) / 2, "Unlock", C_DARK);
}

/* --- Tabbed Aero Settings Control Panel --- */

#define SET_W 520
#define SET_H 376
#define SET_TITLE_H 24
#define SET_SIDE_W 124

static struct gfx_rect set_box_rect(void)
{
	int w = D.width - 24 < SET_W ? D.width - 24 : SET_W;
	int h = D.height - 40 < SET_H ? D.height - 40 : SET_H;
	return (struct gfx_rect){ (D.width - w) / 2, (D.height - h) / 2, w, h };
}

static struct gfx_rect set_xbtn_rect(void)
{
	struct gfx_rect b = set_box_rect();
	return (struct gfx_rect){ b.x + b.w - 22, b.y + 4, 17, 17 };
}

static struct gfx_rect set_tab_rect(int i)
{
	struct gfx_rect b = set_box_rect();
	return (struct gfx_rect){ b.x + 10, b.y + SET_TITLE_H + 12 + i * 34, SET_SIDE_W - 20, 28 };
}

static struct gfx_rect set_body_rect(void)
{
	struct gfx_rect b = set_box_rect();
	return (struct gfx_rect){ b.x + SET_SIDE_W + 12, b.y + SET_TITLE_H + 12,
	                          b.w - SET_SIDE_W - 24, b.h - SET_TITLE_H - 52 };
}

static struct gfx_rect set_close_rect(void)
{
	struct gfx_rect b = set_box_rect();
	return (struct gfx_rect){ b.x + b.w - 88, b.y + b.h - 34, 74, 24 };
}

/* Appearance tab rects */
static struct gfx_rect set_wp_card_rect(int i)
{
	struct gfx_rect r = set_body_rect();
	int cw = (r.w - 16) / WP_COUNT;
	return (struct gfx_rect){ r.x + i * (cw + 8), r.y + 22, cw, 74 };
}

static struct gfx_rect set_accent_rect(int i)
{
	struct gfx_rect r = set_body_rect();
	int sw = (r.w - 4 * 8) / ACC_COUNT;
	return (struct gfx_rect){ r.x + i * (sw + 8), r.y + 124, sw, 26 };
}

static struct gfx_rect set_layout_rect(int i)
{
	struct gfx_rect r = set_body_rect();
	int lw = (r.w - 16) / LAYOUTS;
	return (struct gfx_rect){ r.x + i * (lw + 8), r.y + 182, lw, 26 };
}

static struct gfx_rect set_res_rect(int i)
{
	struct gfx_rect r = set_body_rect();
	int rw = (r.w - 3 * 8) / 4;
	return (struct gfx_rect){ r.x + i * (rw + 8), r.y + 236, rw, 26 };
}

/* Sound tab rects */
static struct gfx_rect set_sound_toggle_rect(void)
{
	struct gfx_rect r = set_body_rect();
	return (struct gfx_rect){ r.x + r.w - 92, r.y + 4, 92, 24 };
}

static struct gfx_rect set_sound_test_rect(int i)
{
	struct gfx_rect r = set_body_rect();
	return (struct gfx_rect){ r.x + r.w - 68, r.y + 72 + i * 34, 68, 24 };
}

/* Network / Wi-Fi tab rects */
static struct gfx_rect set_wifi_scan_rect(void)
{
	struct gfx_rect r = set_body_rect();
	return (struct gfx_rect){ r.x + r.w - 152, r.y + 38, 66, 22 };
}

static struct gfx_rect set_wifi_disc_rect(void)
{
	struct gfx_rect r = set_body_rect();
	return (struct gfx_rect){ r.x + r.w - 80, r.y + 38, 80, 22 };
}

static struct gfx_rect set_wifi_row_rect(int i)
{
	struct gfx_rect r = set_body_rect();
	return (struct gfx_rect){ r.x, r.y + 70 + i * 32, r.w, 28 };
}

static struct gfx_rect set_wifi_pass_rect(void)
{
	struct gfx_rect r = set_body_rect();
	return (struct gfx_rect){ r.x, r.y + 210, r.w - 84, 24 };
}

static struct gfx_rect set_wifi_conn_rect(void)
{
	struct gfx_rect r = set_body_rect();
	return (struct gfx_rect){ r.x + r.w - 78, r.y + 210, 78, 24 };
}

/* Security tab rects */
static struct gfx_rect set_pass_rect(void)
{
	struct gfx_rect r = set_body_rect();
	return (struct gfx_rect){ r.x, r.y + 24, r.w - 140, 26 };
}

static struct gfx_rect set_show_rect(void)
{
	struct gfx_rect r = set_body_rect();
	return (struct gfx_rect){ r.x + r.w - 134, r.y + 24, 58, 26 };
}

static struct gfx_rect set_save_rect(void)
{
	struct gfx_rect r = set_body_rect();
	return (struct gfx_rect){ r.x + r.w - 70, r.y + 24, 70, 26 };
}

static struct gfx_rect set_autolock_rect(void)
{
	struct gfx_rect r = set_body_rect();
	return (struct gfx_rect){ r.x + r.w - 92, r.y + 74, 92, 24 };
}

static struct gfx_rect set_lock_theme_rect(void)
{
	struct gfx_rect r = set_body_rect();
	return (struct gfx_rect){ r.x, r.y + 112, r.w - 140, 26 };
}

static struct gfx_rect set_locknow_rect(void)
{
	struct gfx_rect r = set_body_rect();
	return (struct gfx_rect){ r.x, r.y + 146, 136, 28 };
}

/* System tab rects */
static struct gfx_rect set_reboot_rect(void)
{
	struct gfx_rect r = set_body_rect();
	return (struct gfx_rect){ r.x, r.y + r.h - 30, 108, 26 };
}

static struct gfx_rect set_poweroff_rect(void)
{
	struct gfx_rect r = set_body_rect();
	return (struct gfx_rect){ r.x + 118, r.y + r.h - 30, 108, 26 };
}

static void damage_settings(void)
{
	struct gfx_rect b = set_box_rect();
	damage((struct gfx_rect){ b.x, b.y, b.w + 2, b.h + 2 });
}

void settings_open(void)
{
	D.menu_open = false;
	D.prompt_open = false;
	D.settings_open = true;
	D.set_pass[0] = '\0'; /* the password is kept as a hash: type a new one to change it */
	D.set_status[0] = '\0';
	damage_settings();
}

static void settings_close(void)
{
	D.settings_open = false;
	damage_settings();
}

static void settings_save_pass(void)
{
	if (!D.set_pass[0]) {
		strlcpy(D.set_status, "Password cannot be empty", sizeof(D.set_status));
		play_sound("error.wav");
	} else {
		auth_hash_password(D.set_pass, D.lock_hash);
		D.set_pass[0] = '\0';
		config_save();
		strlcpy(D.set_status, "Lock password saved", sizeof(D.set_status));
		play_sound("notify.wav");
	}
	damage_settings();
}

static void wifi_connect_selected(void)
{
	struct wifi_info w;
	read_wifi_info(&w);
	if (!w.available || D.wifi_sel < 0 || D.wifi_sel >= w.count) {
		return;
	}
	const struct wifi_entry *e = &w.nets[D.wifi_sel];
	char cmd[160], esc[2 * 32 + 1];
	size_t en = 0;
	for (const char *q = e->ssid; *q && en + 3 < sizeof(esc); q++) {
		if (*q == ' ' || *q == '\\') {
			esc[en++] = '\\';
		}
		esc[en++] = *q;
	}
	esc[en] = '\0';
	if (e->secure) {
		snprintf(cmd, sizeof(cmd), "connect %s %s", esc, D.wifi_pass);
	} else {
		snprintf(cmd, sizeof(cmd), "connect %s", esc);
	}
	int rc = wifi_cmd(cmd);
	memset(cmd, 0, sizeof(cmd));
	if (rc == 0) {
		D.wifi_join_psk[0] = '\0';
		if (e->secure) {
			wpa_psk_hex(D.wifi_pass, e->ssid, D.wifi_join_psk);
		}
		memset(D.wifi_pass, 0, sizeof(D.wifi_pass));
		strlcpy(D.wifi_join_ssid, e->ssid, sizeof(D.wifi_join_ssid));
		read_wifi_info(&w);
		if (w.connecting) { /* a real adapter: the join goes on in the kernel */
			D.wifi_joining = true;
			D.wifi_poll_at = uptime_ms() + 400;
			snprintf(D.set_status, sizeof(D.set_status), "Connecting to %s...", e->ssid);
		} else {
			snprintf(D.set_status, sizeof(D.set_status), "Connected to %s", e->ssid);
			wifi_remember(D.wifi_join_ssid, D.wifi_join_psk);
			memset(D.wifi_join_psk, 0, sizeof(D.wifi_join_psk));
			play_sound("notify.wav");
			damage_bar();
		}
	} else {
		strlcpy(D.set_status, wifi_fail_text(rc), sizeof(D.set_status));
		play_sound("error.wav");
	}
	damage_settings();
}

/* Called every pass of the main loop: while a join runs in the kernel,
 * looks at /dev/wifi a few times a second and says how it ended. */
void settings_tick(void)
{
	if (!D.wifi_joining || uptime_ms() < D.wifi_poll_at) {
		return;
	}
	D.wifi_poll_at = uptime_ms() + 400;
	struct wifi_info w;
	read_wifi_info(&w);
	if (w.connecting) {
		if (D.settings_open && D.set_tab == SET_NETWORK) {
			damage_settings(); /* the driver's note shows the stage */
		}
		return;
	}
	D.wifi_joining = false;
	if (w.connected) {
		snprintf(D.set_status, sizeof(D.set_status), "Connected to %s", w.ssid);
		wifi_remember(D.wifi_join_ssid, D.wifi_join_psk);
		play_sound("notify.wav");
	} else {
		strlcpy(D.set_status, wifi_join_fail_text(w.error), sizeof(D.set_status));
		play_sound("error.wav");
	}
	memset(D.wifi_join_psk, 0, sizeof(D.wifi_join_psk));
	damage_bar();
	if (D.settings_open) {
		damage_settings();
	}
}

void settings_key(int key)
{
	if (key == KEY_ESCAPE) {
		settings_close();
		return;
	}
	if (key == KEY_TAB) {
		D.set_tab = (D.set_tab + 1) % SET_TABS;
		D.set_status[0] = '\0';
		damage_settings();
		return;
	}
	if (D.set_tab == SET_NETWORK) {
		size_t len = strlen(D.wifi_pass);
		if (key == '\n' || key == '\r') {
			wifi_connect_selected();
			return;
		}
		if (key == '\b' || key == 0x7F) {
			if (len) {
				D.wifi_pass[len - 1] = '\0';
			}
		} else if (key == 0x15) {
			D.wifi_pass[0] = '\0';
		} else if (key >= ' ' && key <= '~' && len + 1 < sizeof(D.wifi_pass)) {
			D.wifi_pass[len] = (char)key;
			D.wifi_pass[len + 1] = '\0';
			D.set_status[0] = '\0';
		}
		damage_settings();
		return;
	}
	if (D.set_tab == SET_SECURITY) {
		size_t len = strlen(D.set_pass);
		if (key == '\n' || key == '\r') {
			settings_save_pass();
			return;
		}
		if (key == '\b' || key == 0x7F) {
			if (len) {
				D.set_pass[len - 1] = '\0';
			}
		} else if (key == 0x15) {
			D.set_pass[0] = '\0';
		} else if (key >= ' ' && key <= '~' && len + 1 < sizeof(D.set_pass)) {
			D.set_pass[len] = (char)key;
			D.set_pass[len + 1] = '\0';
			D.set_status[0] = '\0';
		}
		damage_settings();
		return;
	}
	if (key == ZKT_KEY_DOWN) {
		D.set_tab = (D.set_tab + 1) % SET_TABS;
		D.set_status[0] = '\0';
		damage_settings();
	} else if (key == ZKT_KEY_UP) {
		D.set_tab = (D.set_tab + SET_TABS - 1) % SET_TABS;
		D.set_status[0] = '\0';
		damage_settings();
	}
}

void settings_click(int x, int y)
{
	if (!gfx_contains(set_box_rect(), x, y) || gfx_contains(set_close_rect(), x, y)
	    || gfx_contains(set_xbtn_rect(), x, y)) {
		settings_close();
		return;
	}
	for (int i = 0; i < SET_TABS; i++) {
		if (gfx_contains(set_tab_rect(i), x, y)) {
			D.set_tab = i;
			D.set_status[0] = '\0';
			damage_settings();
			return;
		}
	}
	if (D.set_tab == SET_APPEARANCE) {
		for (int i = 0; i < WP_COUNT; i++) {
			if (gfx_contains(set_wp_card_rect(i), x, y)) {
				set_wallpaper_choice(i);
				config_save();
				snprintf(D.set_status, sizeof(D.set_status), "Wallpaper: %s", WP_NAMES[i]);
				play_sound("notify.wav");
				return;
			}
		}
		for (int i = 0; i < ACC_COUNT; i++) {
			if (gfx_contains(set_accent_rect(i), x, y)) {
				D.accent_choice = i;
				config_save();
				snprintf(D.set_status, sizeof(D.set_status), "Aero accent: %s", ACCENTS[i].name);
				play_sound("notify.wav");
				damage_all();
				return;
			}
		}
		for (int i = 0; i < LAYOUTS; i++) {
			if (gfx_contains(set_layout_rect(i), x, y)) {
				D.wss[D.ws].layout = (enum layout)i;
				retile();
				config_save();
				snprintf(D.set_status, sizeof(D.set_status), "Layout: %s", layout_name((enum layout)i));
				damage_all();
				return;
			}
		}
		for (int i = 0; i < 4; i++) {
			if (gfx_contains(set_res_rect(i), x, y)) {
				if (resize_display(RESOLUTIONS[i].w, RESOLUTIONS[i].h) == 0) {
					D.cfg_width = D.width;
					D.cfg_height = D.height;
					config_save();
					snprintf(D.set_status, sizeof(D.set_status), "Resolution: %dx%d", D.width, D.height);
					play_sound("notify.wav");
				} else {
					strlcpy(D.set_status, "Mode switch not supported", sizeof(D.set_status));
					play_sound("error.wav");
				}
				damage_all();
				return;
			}
		}
	} else if (D.set_tab == SET_SOUND) {
		if (gfx_contains(set_sound_toggle_rect(), x, y)) {
			D.sound_enabled = !D.sound_enabled;
			config_save();
			strlcpy(D.set_status, D.sound_enabled ? "System sounds enabled" : "System sounds muted",
			        sizeof(D.set_status));
			if (D.sound_enabled) {
				play_sound("notify.wav");
			}
			damage_settings();
			return;
		}
		for (int i = 0; i < 4; i++) {
			if (gfx_contains(set_sound_test_rect(i), x, y)) {
				if (!D.has_audio) {
					strlcpy(D.set_status, "No sound card (/dev/audio)", sizeof(D.set_status));
				} else if (!D.sound_enabled) {
					strlcpy(D.set_status, "Unmute sounds first", sizeof(D.set_status));
				} else {
					play_sound(SOUNDS[i].file);
					snprintf(D.set_status, sizeof(D.set_status), "Playing %s...", SOUNDS[i].label);
				}
				damage_settings();
				return;
			}
		}
	} else if (D.set_tab == SET_NETWORK) {
		if (gfx_contains(set_wifi_scan_rect(), x, y)) {
			int rc = wifi_cmd("scan");
			strlcpy(D.set_status, rc == -EBUSY ? wifi_fail_text(rc) : "Wi-Fi scan complete",
			        sizeof(D.set_status));
			play_sound(rc == -EBUSY ? "error.wav" : "notify.wav");
			damage_settings();
			return;
		}
		if (gfx_contains(set_wifi_disc_rect(), x, y)) {
			int rc = wifi_cmd("disconnect");
			if (rc != -EBUSY) {
				wifi_remember(NULL, NULL); /* not joined at the next start either */
			}
			strlcpy(D.set_status, rc == -EBUSY ? wifi_fail_text(rc) : "Wi-Fi disconnected and forgotten",
			        sizeof(D.set_status));
			damage_bar();
			damage_settings();
			return;
		}
		if (gfx_contains(set_wifi_conn_rect(), x, y)) {
			wifi_connect_selected();
			return;
		}
		struct wifi_info w;
		read_wifi_info(&w);
		for (int i = 0; i < w.count; i++) {
			if (gfx_contains(set_wifi_row_rect(i), x, y)) {
				D.wifi_sel = i;
				D.wifi_pass[0] = '\0';
				if (!w.nets[i].secure) {
					wifi_connect_selected();
				} else {
					snprintf(D.set_status, sizeof(D.set_status), "Enter passphrase for %s", w.nets[i].ssid);
					damage_settings();
				}
				return;
			}
		}
	} else if (D.set_tab == SET_SECURITY) {
		if (gfx_contains(set_show_rect(), x, y)) {
			D.set_show_pass = !D.set_show_pass;
			damage_settings();
		} else if (gfx_contains(set_save_rect(), x, y)) {
			settings_save_pass();
		} else if (gfx_contains(set_autolock_rect(), x, y)) {
			D.lock_on_start = !D.lock_on_start;
			config_save();
			strlcpy(D.set_status, D.lock_on_start ? "Will lock on ManiDE start" : "Start unlocked",
			        sizeof(D.set_status));
			damage_settings();
		} else if (gfx_contains(set_lock_theme_rect(), x, y)) {
			D.lock_theme = (D.lock_theme + 1) % LOCK_COUNT;
			config_save();
			snprintf(D.set_status, sizeof(D.set_status), "Lock theme: %s", LOCK_THEME_NAMES[D.lock_theme]);
			play_sound("notify.wav");
			damage_settings();
		} else if (gfx_contains(set_locknow_rect(), x, y)) {
			lock_open();
		}
	} else if (D.set_tab == SET_SYSTEM) {
		int want = gfx_contains(set_reboot_rect(), x, y) ? 1 : gfx_contains(set_poweroff_rect(), x, y) ? 2 : 0;
		if (want && D.set_power_arm == want && uptime_ms() < D.set_power_until) {
			/* the second click: close the desktop (with its chime), then do it */
			D.exit_action = want == 1 ? "/bin/reboot" : "/bin/poweroff";
			D.quit = true;
		} else if (want) {
			D.set_power_arm = want;
			D.set_power_until = uptime_ms() + 5000;
			strlcpy(D.set_status, want == 1 ? "Click Reboot again to confirm" : "Click Power Off again to confirm",
			        sizeof(D.set_status));
			damage_settings();
		} else if (D.set_power_arm) {
			D.set_power_arm = 0;
			D.set_status[0] = '\0';
			damage_settings();
		}
	}
}

/* Draws real downscaled wallpaper thumbnail inside each picker card. */
static void draw_wp_thumb(struct gfx_canvas *c, struct gfx_rect r, int kind)
{
	if (kind >= 0 && kind < WP_COUNT && WP_FILES[kind]) {
		if (!wp_thumbs[kind] || wp_thumbs[kind]->width != r.w || wp_thumbs[kind]->height != r.h) {
			gfx_canvas_free(wp_thumbs[kind]);
			wp_thumbs[kind] = load_wp_asset(WP_FILES[kind], r.w, r.h);
		}
		if (wp_thumbs[kind]) {
			gfx_blit(c, r.x, r.y, wp_thumbs[kind], (struct gfx_rect){ 0, 0, r.w, r.h });
			return;
		}
	}
	gfx_gradient(c, r, GFX_RGB(0x12, 0x18, 0x22), GFX_RGB(0x08, 0x0B, 0x10));
}

static void draw_pill_btn(struct gfx_canvas *c, struct gfx_rect r, const char *txt,
                          bool active, bool danger)
{
	if (danger) {
		aero_glass(c, r, GFX_RGBA(0xC8, 0x38, 0x38, 235), GFX_RGBA(0x88, 0x1C, 0x20, 245), 72);
		gfx_outline(c, r, GFX_RGBA(0xFF, 0xA8, 0xA8, 175));
	} else if (active) {
		gfx_color f = theme_focus();
		uint8_t fr = GFX_R(f), fg = GFX_G(f), fb = GFX_B(f);
		aero_glass(c, r, GFX_RGBA(fr, fg, fb, 245),
		           GFX_RGBA(fr * 2 / 3, fg * 2 / 3, fb * 2 / 3, 250), 78);
		gfx_outline(c, r, GFX_RGBA(255, 255, 255, 190));
	} else {
		aero_glass(c, r, GFX_RGBA(0x18, 0x34, 0x4E, 210), GFX_RGBA(0x0E, 0x1E, 0x30, 225), 46);
		gfx_outline(c, r, GFX_RGBA(0x70, 0xB8, 0xD8, 120));
	}
	int tw = ui_text_width(&ui_font_12, txt);
	ui_text(c, &ui_font_12, r.x + (r.w - tw) / 2, r.y + (r.h - ui_font_12.line_h) / 2,
	        txt, active ? C_DARK : C_TEXT);
}

static void draw_tab_appearance(struct gfx_canvas *c, struct gfx_rect r)
{
	ui_text(c, &ui_font_12, r.x, r.y, "Desktop Wallpaper", C_TEXT);
	for (int i = 0; i < WP_COUNT; i++) {
		struct gfx_rect card = set_wp_card_rect(i);
		bool active = D.wp_choice == i;
		aero_glass(c, card, GFX_RGBA(0x14, 0x2E, 0x46, 210), GFX_RGBA(0x0B, 0x1A, 0x2A, 225), 36);
		struct gfx_rect th = { card.x + 4, card.y + 4, card.w - 8, card.h - 24 };
		draw_wp_thumb(c, th, i);
		gfx_outline(c, th, GFX_RGBA(255, 255, 255, 70));
		gfx_outline(c, card, active ? theme_focus() : GFX_RGBA(0x70, 0xB0, 0xD0, 100));
		int tw = ui_text_width(&ui_font_12, WP_NAMES[i]);
		ui_text(c, &ui_font_12, card.x + (card.w - tw) / 2, card.y + card.h - 18,
		        WP_NAMES[i], active ? theme_focus() : C_TEXT);
	}

	ui_text(c, &ui_font_12, r.x, r.y + 104, "Aero Glass Accent", C_TEXT);
	for (int i = 0; i < ACC_COUNT; i++) {
		struct gfx_rect sw = set_accent_rect(i);
		bool active = D.accent_choice == i;
		gfx_color col = ACCENTS[i].focus;
		uint8_t cr = GFX_R(col), cg = GFX_G(col), cb = GFX_B(col);
		aero_glass(c, sw, GFX_RGBA(cr, cg, cb, active ? 245 : 165),
		           GFX_RGBA(cr * 2 / 3, cg * 2 / 3, cb * 2 / 3, active ? 250 : 185), 70);
		gfx_outline(c, sw, active ? GFX_RGB(255, 255, 255) : GFX_RGBA(255, 255, 255, 80));
		int tw = ui_text_width(&ui_font_12, ACCENTS[i].name);
		ui_text(c, &ui_font_12, sw.x + (sw.w - tw) / 2, sw.y + (sw.h - ui_font_12.line_h) / 2,
		        ACCENTS[i].name, active ? C_DARK : C_TEXT);
	}

	ui_text(c, &ui_font_12, r.x, r.y + 162, "Workspace Layout", C_TEXT);
	static const char *const LNAMES[LAYOUTS] = { "Grid", "Tall", "Mono" };
	for (int i = 0; i < LAYOUTS; i++) {
		draw_pill_btn(c, set_layout_rect(i), LNAMES[i], (int)D.wss[D.ws].layout == i, false);
	}

	ui_text(c, &ui_font_12, r.x, r.y + 216, "Display Resolution", C_TEXT);
	for (int i = 0; i < 4; i++) {
		bool active = D.width == RESOLUTIONS[i].w && D.height == RESOLUTIONS[i].h;
		draw_pill_btn(c, set_res_rect(i), RESOLUTIONS[i].label, active, false);
	}
}

static void draw_tab_sound(struct gfx_canvas *c, struct gfx_rect r)
{
	ui_text(c, &ui_font_12, r.x, r.y + 8, "System Sounds", C_TEXT);
	draw_pill_btn(c, set_sound_toggle_rect(), D.sound_enabled ? "Enabled" : "Muted",
	              D.sound_enabled, false);

	ui_text(c, &ui_font_12, r.x, r.y + 38,
	        D.has_audio ? "Audio hardware: Ready (/dev/audio)" : "Audio hardware: No sound card detected",
	        D.has_audio ? C_GREEN : C_DIM);

	gfx_hline(c, r.x, r.y + 60, r.w, GFX_RGBA(255, 255, 255, 40));
	for (int i = 0; i < 4; i++) {
		struct gfx_rect tb = set_sound_test_rect(i);
		ui_text(c, &ui_font_12, r.x, tb.y + 4, SOUNDS[i].label, C_TEXT);
		draw_pill_btn(c, tb, "Test", false, false);
	}
}

static void draw_signal_bars(struct gfx_canvas *c, int x, int y, int sig)
{
	int bars = sig >= 80 ? 4 : sig >= 60 ? 3 : sig >= 40 ? 2 : 1;
	for (int i = 0; i < 4; i++) {
		int bh = 4 + i * 3;
		gfx_color col = i < bars ? theme_focus() : GFX_RGBA(255, 255, 255, 50);
		gfx_fill(c, (struct gfx_rect){ x + i * 5, y + 13 - bh, 3, bh }, col);
	}
}

/* `s` in lines of at most `w` pixels, broken at spaces, from y down to
 * `bottom`; what does not fit is left out. */
static void draw_wrapped(struct gfx_canvas *c, int x, int y, int w, int bottom, const char *s,
                         gfx_color color)
{
	char line[128];
	while (*s && y + ui_font_12.line_h <= bottom) {
		size_t n = 0, cut = 0;
		while (s[n] && n + 1 < sizeof(line)) {
			line[n] = s[n];
			line[n + 1] = '\0';
			if (ui_text_width(&ui_font_12, line) > w) {
				break;
			}
			n++;
			if (s[n] == ' ' || !s[n]) {
				cut = n;
			}
		}
		if (!cut) {
			cut = n ? n : 1; /* one long word: break it */
		}
		memcpy(line, s, cut);
		line[cut] = '\0';
		ui_text(c, &ui_font_12, x, y, line, color);
		s += cut;
		while (*s == ' ') {
			s++;
		}
		y += ui_font_12.line_h;
	}
}

static void draw_tab_network(struct gfx_canvas *c, struct gfx_rect r)
{
	/* Wired Ethernet summary from /dev/net; Wi-Fi's own address too */
	char netbuf[512], wired[64] = "Ethernet: not connected", wifi_ip[24] = "";
	if (slurp_small("/dev/net", netbuf, sizeof(netbuf)) > 0) {
		for (char *line = strtok(netbuf, "\r\n"); line; line = strtok(NULL, "\r\n")) {
			if (!strncmp(line, "wlan", 4)) {
				const char *sp = strchr(line, ' ');
				if (sp && strncmp(sp + 1, "0.0.0.0", 7)) {
					size_t m = strcspn(sp + 1, "/ ");
					if (m >= sizeof(wifi_ip)) m = sizeof(wifi_ip) - 1;
					memcpy(wifi_ip, sp + 1, m);
					wifi_ip[m] = '\0';
				}
				continue;
			}
			/* a port without a cable (no address) is not connected */
			const char *sp0 = strchr(line, ' ');
			if (strncmp(line, "lo ", 3) != 0 && sp0 && strncmp(sp0 + 1, "0.0.0.0", 7)
			    && !strcmp(wired, "Ethernet: not connected")) {
				char iface[16] = "", ip[24] = "";
				char *sp = strchr(line, ' ');
				if (sp) {
					size_t n = (size_t)(sp - line);
					if (n >= sizeof(iface)) n = sizeof(iface) - 1;
					memcpy(iface, line, n);
					iface[n] = '\0';
					char *sp2 = strchr(sp + 1, ' ');
					size_t m = sp2 ? (size_t)(sp2 - (sp + 1)) : strlen(sp + 1);
					if (m >= sizeof(ip)) m = sizeof(ip) - 1;
					memcpy(ip, sp + 1, m);
					ip[m] = '\0';
					snprintf(wired, sizeof(wired), "Ethernet: %s (%s)", iface, ip);
				}
			}
		}
	}
	ui_text(c, &ui_font_12, r.x, r.y + 4, wired, C_DIM);

	/* Wi-Fi status from /dev/wifi */
	struct wifi_info w;
	read_wifi_info(&w);
	char wstat[112];
	if (!w.available) {
		strlcpy(wstat, "Wi-Fi: /dev/wifi unavailable", sizeof(wstat));
	} else if (w.connected) {
		snprintf(wstat, sizeof(wstat), "Wi-Fi: Connected to %s (%d%%)%s%s", w.ssid, w.signal,
		         wifi_ip[0] ? ", " : "", wifi_ip);
	} else if (w.connecting) {
		snprintf(wstat, sizeof(wstat), "Wi-Fi: Connecting to %s...", w.ssid);
	} else if (!strncmp(w.driver, "none", 4)) {
		strlcpy(wstat, "Wi-Fi: no Wi-Fi adapter in this machine", sizeof(wstat));
	} else {
		snprintf(wstat, sizeof(wstat), "Wi-Fi: Disconnected (%s)", w.driver);
	}
	ui_text(c, &ui_font_12, r.x, r.y + 22, wstat, w.connected ? C_GREEN : C_TEXT);
	draw_pill_btn(c, set_wifi_scan_rect(), "Scan", false, false);
	draw_pill_btn(c, set_wifi_disc_rect(), "Disconnect", false, false);

	/* Available Wi-Fi networks */
	for (int i = 0; i < w.count; i++) {
		struct gfx_rect row = set_wifi_row_rect(i);
		bool sel = i == D.wifi_sel;
		bool is_cur = w.connected && !strcmp(w.ssid, w.nets[i].ssid);
		if (sel) {
			aero_glass(c, row, theme_glass_top(true), theme_glass_bot(true), 52);
			gfx_outline(c, row, theme_focus());
		} else {
			aero_glass(c, row, GFX_RGBA(0x10, 0x24, 0x38, 175), GFX_RGBA(0x0A, 0x16, 0x24, 195), 28);
			gfx_outline(c, row, GFX_RGBA(0x70, 0xB8, 0xD8, 70));
		}
		ui_text(c, &ui_font_12, row.x + 10, row.y + 6, w.nets[i].ssid,
		        is_cur ? C_GREEN : C_TEXT);
		const char *tag = is_cur ? "Connected" : (w.nets[i].secure ? "WPA2" : "Open");
		int tw = ui_text_width(&ui_font_12, tag);
		ui_text(c, &ui_font_12, row.x + row.w - 34 - tw, row.y + 6, tag,
		        is_cur ? C_GREEN : C_DIM);
		draw_signal_bars(c, row.x + row.w - 26, row.y + 7, w.nets[i].signal);
	}

	/* Passphrase input + Connect button for selected network */
	if (w.count > 0 && D.wifi_sel >= 0 && D.wifi_sel < w.count) {
		char lbl[64];
		snprintf(lbl, sizeof(lbl), "Passphrase for %s:", w.nets[D.wifi_sel].ssid);
		ui_text(c, &ui_font_12, r.x, r.y + 194, lbl, C_DIM);
		struct gfx_rect pf = set_wifi_pass_rect();
		gfx_fill(c, pf, GFX_RGBA(0x06, 0x10, 0x1A, 225));
		gfx_outline(c, pf, theme_focus());
		char stars[PASS_MAX + 1];
		size_t n = strlen(D.wifi_pass);
		if (n > PASS_MAX) n = PASS_MAX;
		memset(stars, '*', n);
		stars[n] = '\0';
		int ty = pf.y + (pf.h - ui_font_12.line_h) / 2;
		int end = pf.x + 8 + ui_text(c, &ui_font_12, pf.x + 8, ty, stars, C_TEXT);
		if (end < pf.x + pf.w - 6) {
			gfx_fill(c, (struct gfx_rect){ end + 1, ty + 1, 2, 12 }, theme_focus());
		}
		draw_pill_btn(c, set_wifi_conn_rect(), "Connect", true, false);
	}

	/* What the driver says (a real adapter): the join's stage, or why not */
	if (w.note[0]) {
		draw_wrapped(c, r.x, r.y + 242, r.w, r.y + r.h, w.note, C_DIM);
	}
}

static void draw_tab_security(struct gfx_canvas *c, struct gfx_rect r)
{
	ui_text(c, &ui_font_12, r.x, r.y + 4, "Lock Screen Password (Enter to save)", C_TEXT);
	struct gfx_rect pf = set_pass_rect();
	gfx_fill(c, pf, GFX_RGBA(0x06, 0x10, 0x1A, 225));
	gfx_outline(c, pf, theme_focus());

	char shown[PASS_MAX + 1];
	if (D.set_show_pass) {
		strlcpy(shown, D.set_pass, sizeof(shown));
	} else {
		size_t n = strlen(D.set_pass);
		if (n > PASS_MAX) n = PASS_MAX;
		memset(shown, '*', n);
		shown[n] = '\0';
	}
	int ty = pf.y + (pf.h - ui_font_12.line_h) / 2;
	int end = pf.x + 8 + ui_text(c, &ui_font_12, pf.x + 8, ty, shown, C_TEXT);
	if (end < pf.x + pf.w - 6) {
		gfx_fill(c, (struct gfx_rect){ end + 1, ty + 1, 2, 12 }, theme_focus());
	}

	draw_pill_btn(c, set_show_rect(), D.set_show_pass ? "Hide" : "Show", false, false);
	struct gfx_rect sb = set_save_rect();
	aero_glass(c, sb, GFX_RGBA(0xEE, 0x92, 0x42, 245), GFX_RGBA(0xC6, 0x62, 0x1E, 250), 75);
	gfx_outline(c, sb, GFX_RGBA(0xFF, 0xCE, 0x98, 180));
	int sw = ui_text_width(&ui_font_12, "Save");
	ui_text(c, &ui_font_12, sb.x + (sb.w - sw) / 2, sb.y + (sb.h - ui_font_12.line_h) / 2, "Save", C_DARK);

	ui_text(c, &ui_font_12, r.x, r.y + 78, "Require password on startup", C_TEXT);
	draw_pill_btn(c, set_autolock_rect(), D.lock_on_start ? "On" : "Off", D.lock_on_start, false);

	ui_text(c, &ui_font_12, r.x, r.y + 102, "Lock screen theme", C_TEXT);
	draw_pill_btn(c, set_lock_theme_rect(), LOCK_THEME_NAMES[D.lock_theme],
	              false, false);

	gfx_hline(c, r.x, r.y + 136, r.w, GFX_RGBA(255, 255, 255, 40));
	draw_pill_btn(c, set_locknow_rect(), "Lock Screen Now", false, false);
	ui_text(c, &ui_font_12, r.x + 148, r.y + 166, "Shortcut: Alt+Shift+L", C_DIM);
}

static void draw_tab_system(struct gfx_canvas *c, struct gfx_rect r)
{
	struct gfx_rect info = { r.x, r.y, r.w, r.h - 44 };
	aero_glass(c, info, GFX_RGBA(0x0B, 0x1E, 0x30, 185), GFX_RGBA(0x07, 0x12, 0x1E, 205), 32);
	gfx_outline(c, info, GFX_RGBA(0x70, 0xB8, 0xD8, 95));

	char host[32] = "manios", stat[512] = "", ver[24] = "0.31.0", disp[40], mems[48];
	if (slurp_small("/dev/sysname", host, sizeof(host)) > 0) {
		host[strcspn(host, "\r\n")] = '\0';
	}
	unsigned long total = 0, free_k = 0;
	if (slurp_small("/dev/sysstat", stat, sizeof(stat)) > 0) {
		const char *v = strstr(stat, "version ");
		if (v) {
			v += 8;
			size_t k = 0;
			while (v[k] && v[k] != ' ' && v[k] != '\n' && k + 1 < sizeof(ver)) {
				ver[k] = v[k];
				k++;
			}
			ver[k] = '\0';
		}
		const char *m = strstr(stat, "memory ");
		if (m) {
			char *end = NULL;
			total = strtoul(m + 7, &end, 10);
			if (end) {
				free_k = strtoul(end, NULL, 10);
			}
		}
	}
	snprintf(disp, sizeof(disp), "%d x %d (32-bit Aero)", D.width, D.height);
	if (total) {
		snprintf(mems, sizeof(mems), "%lu MiB used / %lu MiB total",
		         (total - free_k) / 1024, total / 1024);
	} else {
		strlcpy(mems, "unknown", sizeof(mems));
	}

	const char *rows[6][2] = {
		{ "Hostname", host },
		{ "Kernel",   ver },
		{ "Display",  disp },
		{ "Memory",   mems },
		{ "Audio",    D.has_audio ? "/dev/audio ready" : "No sound card" },
		{ "Desktop",  "ManiDE Aero" },
	};
	for (int i = 0; i < 6; i++) {
		int ry = info.y + 12 + i * 26;
		ui_text(c, &ui_font_12, info.x + 14, ry, rows[i][0], C_DIM);
		ui_text(c, &ui_font_12, info.x + 104, ry, rows[i][1], C_TEXT);
	}

	draw_pill_btn(c, set_reboot_rect(), D.set_power_arm == 1 ? "Restart?" : "Reboot", false, D.set_power_arm == 1);
	draw_pill_btn(c, set_poweroff_rect(), D.set_power_arm == 2 ? "Shut down?" : "Power Off", false, true);
}

void draw_settings(struct gfx_canvas *c)
{
	struct gfx_rect b = set_box_rect();
	aero_shadow(c, b);
	aero_glass(c, b, GFX_RGBA(0x10, 0x2A, 0x44, 228), GFX_RGBA(0x08, 0x18, 0x2A, 240), 44);
	gfx_outline(c, b, theme_rim());

	/* Aero titlebar + close button */
	aero_glass(c, (struct gfx_rect){ b.x + 1, b.y + 1, b.w - 2, SET_TITLE_H },
	           theme_glass_top(true), theme_glass_bot(true), 70);
	ui_text(c, &ui_font_12, b.x + 12, b.y + 5, "ManiDE Settings", C_TEXT);

	struct gfx_rect xb = set_xbtn_rect();
	aero_glass(c, xb, GFX_RGBA(0xC8, 0x38, 0x38, 235), GFX_RGBA(0x88, 0x1C, 0x20, 245), 72);
	gfx_line(c, xb.x + 5, xb.y + 5, xb.x + 11, xb.y + 11, C_TEXT);
	gfx_line(c, xb.x + 11, xb.y + 5, xb.x + 5, xb.y + 11, C_TEXT);

	/* Left glass sidebar */
	struct gfx_rect side = { b.x + 1, b.y + SET_TITLE_H + 1, SET_SIDE_W, b.h - SET_TITLE_H - 2 };
	gfx_fill(c, side, GFX_RGBA(0x06, 0x14, 0x22, 135));
	gfx_vline(c, side.x + side.w, side.y, side.h, GFX_RGBA(255, 255, 255, 45));

	for (int i = 0; i < SET_TABS; i++) {
		struct gfx_rect tr = set_tab_rect(i);
		bool active = D.set_tab == i;
		draw_pill_btn(c, tr, TAB_NAMES[i], active, false);
	}

	/* Active tab body */
	struct gfx_rect body = set_body_rect();
	if (D.set_tab == SET_APPEARANCE) {
		draw_tab_appearance(c, body);
	} else if (D.set_tab == SET_SOUND) {
		draw_tab_sound(c, body);
	} else if (D.set_tab == SET_NETWORK) {
		draw_tab_network(c, body);
	} else if (D.set_tab == SET_SECURITY) {
		draw_tab_security(c, body);
	} else {
		draw_tab_system(c, body);
	}

	/* Bottom status bar + Close button */
	if (D.set_status[0]) {
		ui_text(c, &ui_font_12, b.x + SET_SIDE_W + 12, b.y + b.h - 29, D.set_status, C_GREEN);
	}
	draw_pill_btn(c, set_close_rect(), "Close", false, false);
}
