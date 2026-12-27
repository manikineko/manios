/* installer -- ManiOS's graphical installer: the install program's questions
 * as a form. Pick the disk and what goes on it, a Wi-Fi network (with a
 * real adapter: joined now for the packages, and at each start of the
 * installed system), name the machine, set the root password (empty: none)
 * and the lock screen password, then Install: the whole disk is erased (a
 * second click confirms), and `install -y` does the work -- the system,
 * then the profile's packages -- with its output and a progress bar shown
 * here. The passwords and the Wi-Fi passphrase go to it on its standard
 * input, never on a command line. Done, Restart (take the CD out).
 * installer -v also offers QEMU's virtual Wi-Fi networks (for tests). */
#include <dirent.h>
#include <errno.h>
#include <manios.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ui.h>
#include <zkt_abi.h>

#define PWMAX 64
#define OUT_MAX 8192

struct pwfield {
	char text[PWMAX + 1];
	int len;
};

struct profile {
	const char *name, *title;
};
static const struct profile PROFILES[] = {
	{ "desktop", "Desktop: ManiDE and ManiDOS" },
	{ "server", "Server: the shell, the network and pkg" },
	{ "server-dos", "Server + DOS: ManiDOS and the DOS tools" },
	{ "custom", "Custom: the packages you name below" },
};

#define NETS 12

static struct app {
	struct ui *ui;
	struct ui_widget *disks, *profiles, *host, *pkgs, *status, *out, *go, *restart, *bar;
	struct pwfield root, again, lock, wpass;
	struct ui_widget *w_root, *w_again, *w_lock;
	struct ui_widget *wifi_box, *nets, *w_wpass, *wifi_status, *scan, *join;
	int armed, pid, from;
	int wifi, joining, npackages, done_steps;
	uint32_t scan_at, poll_at;
	char log[OUT_MAX];
	size_t loglen;
	char ssids[NETS][33];
} app;

/* --- a password field: dots, no echo --- */

static void pw_paint(struct ui_widget *w, struct gfx_canvas *c, void *arg)
{
	struct pwfield *f = arg;
	gfx_fill(c, w->r, ui_theme.field);
	gfx_outline(c, w->r, ui_has_focus(w) ? ui_theme.focus : ui_theme.edge);
	char dots[PWMAX + 1];
	memset(dots, '*', (size_t)f->len);
	dots[f->len] = 0;
	gfx_text(c, w->r.x + 6, w->r.y + (w->r.h - GFX_CELL_H) / 2, dots, ui_theme.text, 1);
	if (ui_has_focus(w)) {
		gfx_fill(c, (struct gfx_rect){ w->r.x + 6 + f->len * GFX_CELL_W, w->r.y + 4, 2, w->r.h - 8 },
		         ui_theme.accent);
	}
}

static bool pw_key(struct ui_widget *w, int key, void *arg)
{
	struct pwfield *f = arg;
	if (key == '\b' || key == 0x7F) {
		if (f->len) {
			f->text[--f->len] = 0;
		}
	} else if (key >= 32 && key < 127 && f->len < PWMAX) {
		f->text[f->len++] = (char)key;
		f->text[f->len] = 0;
	} else {
		return false;
	}
	ui_redraw(w);
	return true;
}

static struct ui_widget *pwfield(struct ui_widget *parent, struct pwfield *f)
{
	static const struct ui_custom ops = { pw_paint, pw_key, NULL, NULL, true };
	struct ui_widget *w = ui_custom(parent, &ops, f);
	ui_set_size(w, 0, 22);
	return w;
}

/* --- Wi-Fi (/dev/wifi) --- */

struct wstate {
	char state[16], driver[64], ssid[33], note[320];
	int count;
	char net[NETS][33], sec[NETS][8];
	int signal[NETS];
};

static void wifi_read(struct wstate *w)
{
	memset(w, 0, sizeof(*w));
	FILE *f = fopen("/dev/wifi", "r");
	char line[400];
	while (f && fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (!strncmp(line, "state ", 6)) {
			snprintf(w->state, sizeof(w->state), "%s", line + 6);
		} else if (!strncmp(line, "driver ", 7)) {
			snprintf(w->driver, sizeof(w->driver), "%s", line + 7);
		} else if (!strncmp(line, "ssid ", 5)) {
			snprintf(w->ssid, sizeof(w->ssid), "%s", line + 5);
		} else if (!strncmp(line, "note ", 5)) {
			snprintf(w->note, sizeof(w->note), "%s", line + 5);
		} else if (!strncmp(line, "net ", 4) && w->count < NETS) {
			char *name = w->net[w->count];
			const char *p = line + 4;
			size_t n = 0;
			for (; *p && *p != ' '; p++) { /* "\\ " is a space in the name */
				if (*p == '\\' && p[1]) {
					p++;
				}
				if (n + 1 < sizeof(w->net[0])) {
					name[n++] = *p;
				}
			}
			name[n] = 0;
			if (sscanf(p, " %7s %d", w->sec[w->count], &w->signal[w->count]) >= 1) {
				w->count++;
			}
		}
	}
	if (f) {
		fclose(f);
	}
}

static int wifi_cmd(const char *cmd)
{
	int fd = open("/dev/wifi", OWRITE);
	if (fd < 0) {
		return -errno;
	}
	long n = write(fd, cmd, strlen(cmd));
	int err = errno;
	close(fd);
	return n < 0 ? -err : 0;
}

static const char *wifi_selected(void)
{
	int i = app.wifi ? ui_list_selected(app.nets) : 0;
	return i > 0 && i <= NETS ? app.ssids[i - 1] : NULL;
}

/* The list again from the driver's last scan, keeping the selection. */
static void wifi_list(const struct wstate *w)
{
	char keep[33] = "";
	const char *sel = wifi_selected();
	snprintf(keep, sizeof(keep), "%s", sel ? sel : !strcmp(w->state, "connected") ? w->ssid : "");
	ui_list_clear(app.nets);
	ui_list_add(app.nets, "(none: no Wi-Fi)", ui_theme.dim, NULL);
	int at = 0;
	for (int i = 0; i < w->count; i++) {
		char row[64];
		snprintf(app.ssids[i], sizeof(app.ssids[i]), "%s", w->net[i]);
		snprintf(row, sizeof(row), "%s\t%s %d%%", w->net[i], w->sec[i], w->signal[i]);
		ui_list_add(app.nets, row, ui_theme.text, NULL);
		if (keep[0] && !strcmp(keep, w->net[i])) {
			at = i + 1;
		}
	}
	ui_list_select(app.nets, at);
}

static void wifi_say(const char *s)
{
	ui_set_text(app.wifi_status, s);
}

static void on_scan(struct ui_widget *w, void *arg)
{
	(void)w;
	(void)arg;
	int rc = wifi_cmd("scan");
	if (rc < 0) {
		wifi_say(rc == -EBUSY ? "busy: a join is running" : "the scan did not start");
		return;
	}
	wifi_say("scanning...");
	app.scan_at = uptime_ms() + 3000;
}

static void on_join(struct ui_widget *w, void *arg)
{
	(void)w;
	(void)arg;
	const char *ssid = wifi_selected();
	if (!ssid) {
		wifi_say("pick a network first");
		return;
	}
	char esc[80], cmd[160];
	size_t k = 0;
	for (const char *p = ssid; *p && k + 3 < sizeof(esc); p++) {
		if (*p == ' ' || *p == '\\') {
			esc[k++] = '\\';
		}
		esc[k++] = *p;
	}
	esc[k] = 0;
	snprintf(cmd, sizeof(cmd), "connect %s%s%s", esc, app.wpass.len ? " " : "", app.wpass.text);
	int rc = wifi_cmd(cmd);
	memset(cmd, 0, sizeof(cmd));
	if (rc < 0) {
		wifi_say(rc == -EBUSY ? "busy: a join is running" : "cannot join this one");
		return;
	}
	char s[64];
	snprintf(s, sizeof(s), "joining %s...", ssid);
	wifi_say(s);
	app.joining = 1;
	app.poll_at = uptime_ms() + 500;
}

/* From the timer: a scan's results, a join's progress. */
static void wifi_tick(void)
{
	uint32_t now = uptime_ms();
	if (app.scan_at && now >= app.scan_at) {
		struct wstate w;
		app.scan_at = 0;
		wifi_read(&w);
		wifi_list(&w);
		char s[48];
		snprintf(s, sizeof(s), "%d network%s found", w.count, w.count == 1 ? "" : "s");
		wifi_say(s);
	}
	if (!app.joining || now < app.poll_at) {
		return;
	}
	app.poll_at = now + 500;
	struct wstate w;
	wifi_read(&w);
	char s[96];
	if (!strcmp(w.state, "connecting")) {
		snprintf(s, sizeof(s), "%.36s", w.note);
		s[strcspn(s, ";")] = 0; /* the stage, not the counters */
		wifi_say(s);
		return;
	}
	app.joining = 0;
	if (!strcmp(w.state, "connected")) {
		snprintf(s, sizeof(s), "connected to %s", w.ssid);
	} else {
		snprintf(s, sizeof(s), "not connected%s%.30s", w.note[0] ? ": " : "", w.note);
	}
	wifi_say(s);
}

/* --- the form --- */

static void status(const char *s)
{
	ui_set_text(app.status, s);
}

static int is_disk_name(const char *n)
{
	if (strncmp(n, "ata", 3) && strncmp(n, "sata", 4) && strncmp(n, "vd", 2)) {
		return 0;
	}
	const char *p = strrchr(n, 'p');
	return !(p && p > n && p[-1] >= '0' && p[-1] <= '9' && p[1] >= '0' && p[1] <= '9');
}

static void find_disks(void)
{
	DIR *d = opendir("/dev");
	struct dirent *e;
	while (d && (e = readdir(d))) {
		if (!is_disk_name(e->d_name)) {
			continue;
		}
		char p[48], row[64];
		struct zkt_dirent st;
		snprintf(p, sizeof(p), "/dev/%s", e->d_name);
		int fd = open(p, OREAD);
		if (fd >= 0 && fstat(fd, &st) == 0 && st.type == ZKT_TYPE_DEVICE) {
			snprintf(row, sizeof(row), "%-8s %lu MiB", e->d_name, (unsigned long)(st.size / (1024 * 1024)));
			ui_list_add(app.disks, row, ui_theme.text, strdup(e->d_name));
		}
		if (fd >= 0) {
			close(fd);
		}
	}
	if (d) {
		closedir(d);
	}
	if (ui_list_count(app.disks)) {
		ui_list_select(app.disks, 0);
	}
}

static void disarm(void)
{
	if (app.armed) {
		app.armed = 0;
		ui_set_text(app.go, "Install");
	}
}

static void changed(struct ui_widget *w, void *arg)
{
	(void)w;
	(void)arg;
	disarm();
}

static void run_install(void)
{
	const char *disk = ui_list_data(app.disks, ui_list_selected(app.disks));
	const struct profile *pr = &PROFILES[ui_list_selected(app.profiles)];
	char *argv[16];
	int n = 0;
	char pkgs[200];
	argv[n++] = "install";
	argv[n++] = "-y";
	argv[n++] = "--passwords-stdin";
	argv[n++] = "--profile";
	argv[n++] = (char *)pr->name;
	if (!strcmp(pr->name, "custom") && ui_get_text(app.pkgs)[0]) {
		snprintf(pkgs, sizeof(pkgs), "%s", ui_get_text(app.pkgs));
		for (char *p = pkgs; *p; p++) {
			*p = *p == ' ' ? ',' : *p;
		}
		argv[n++] = "--pkg";
		argv[n++] = pkgs;
	}
	if (ui_get_text(app.host)[0]) {
		argv[n++] = "--hostname";
		argv[n++] = (char *)ui_get_text(app.host);
	}
	argv[n++] = "--net";
	argv[n++] = "dhcp";
	const char *ssid = wifi_selected();
	if (ssid) {
		argv[n++] = "--wifi";
		argv[n++] = (char *)ssid;
	}
	argv[n++] = (char *)disk;
	argv[n] = NULL;

	int in[2], out[2];
	if (pipe(in) < 0 || pipe(out) < 0) {
		status("cannot make pipes");
		return;
	}
	int saved[3] = { dup(0), dup(1), dup(2) };
	dup2(in[1], 0);
	dup2(out[1], 1);
	dup2(out[1], 2);
	/* (pipe ends: in[1] is what install reads, out[1] what it writes to) */
	app.pid = spawn("/bin/install", argv);
	for (int fd = 0; fd < 3; fd++) {
		dup2(saved[fd], fd);
		close(saved[fd]);
	}
	close(out[1]);
	if (app.pid < 0) {
		close(in[0]);
		close(in[1]);
		close(out[0]);
		app.pid = 0;
		status("cannot run install");
		return;
	}
	char pwlines[3 * PWMAX + 4];
	int len = snprintf(pwlines, sizeof(pwlines), "%s\n%s\n%s\n", app.root.text, app.lock.text,
	                   ssid ? app.wpass.text : "");
	write(in[0], pwlines, (size_t)len);
	memset(pwlines, 0, sizeof(pwlines));
	close(in[0]);
	close(in[1]);
	app.from = out[0];
	app.loglen = 0;
	app.log[0] = 0;
	app.npackages = 0;
	app.done_steps = 0;
	ui_set_progress(app.bar, 0, 1);
	ui_set_visible(app.bar, true);
	ui_set_enabled(app.go, false);
	if (app.wifi) {
		ui_set_enabled(app.scan, false);
		ui_set_enabled(app.join, false);
	}
	status("installing: do not turn the machine off");
}

static void on_install(struct ui_widget *w, void *arg)
{
	(void)w;
	(void)arg;
	if (app.pid) {
		return;
	}
	if (ui_list_selected(app.disks) < 0) {
		status("there is no hard disk to install on");
		return;
	}
	if (strcmp(app.root.text, app.again.text)) {
		status("the two root passwords differ");
		return;
	}
	if (app.joining) {
		status("wait for the Wi-Fi join to end");
		return;
	}
	if (!app.armed) {
		char s[96];
		snprintf(s, sizeof(s), "ALL of %s will be erased. Click again to install.",
		         (const char *)ui_list_data(app.disks, ui_list_selected(app.disks)));
		status(s);
		ui_set_text(app.go, "Erase and install");
		app.armed = 1;
		return;
	}
	app.armed = 0;
	ui_set_text(app.go, "Install");
	run_install();
}

static void on_restart(struct ui_widget *w, void *arg)
{
	(void)w;
	(void)arg;
	char *argv[] = { "reboot", NULL };
	spawn("/bin/reboot", argv);
}

/* How far install is, from its output: the summary (with the package
 * list), the boot area written and checked, the installed system being
 * finished, then one step per package. */
static void progress(void)
{
	const char *pk = strstr(app.log, "  packages:  ");
	if (pk && !app.npackages && strchr(pk, '\n')) {
		pk += 13;
		int words = 0, in = 0;
		for (; *pk && *pk != '\n'; pk++) {
			words += *pk != ' ' && !in;
			in = *pk != ' ';
		}
		app.npackages = strncmp(pk - 4, "none", 4) ? words : 0;
		app.npackages = app.npackages ? app.npackages : -1;
	}
	int steps = 0;
	steps += strstr(app.log, "writing the boot area") != NULL;
	steps += strstr(app.log, "checking what was written") != NULL;
	steps += strstr(app.log, "finishing the installed system") != NULL;
	for (const char *p = app.log; (p = strstr(p, "pkg: installed ")); p++) {
		steps++;
	}
	int max = 4 + (app.npackages > 0 ? app.npackages : 0);
	if (strstr(app.log, " is installed on ")) {
		steps = max;
	}
	steps = steps > max - 1 && !strstr(app.log, " is installed on ") ? max - 1 : steps;
	if (steps != app.done_steps) {
		app.done_steps = steps;
		ui_set_progress(app.bar, steps, max);
	}
}

static void tick(struct ui *ui, void *arg)
{
	(void)ui;
	(void)arg;
	if (app.wifi) {
		wifi_tick();
	}
	if (!app.pid) {
		return;
	}
	for (;;) {
		struct zkt_pollfd pf = { app.from, 0 };
		if (poll(&pf, 1, 0) <= 0) {
			return;
		}
		char buf[256];
		long n = read(app.from, buf, sizeof(buf));
		if (n <= 0) {
			break;
		}
		for (long i = 0; i < n && app.loglen < OUT_MAX - 1; i++) {
			app.log[app.loglen++] = buf[i] == '\r' ? '\n' : buf[i];
		}
		app.log[app.loglen] = 0;
		ui_set_text(app.out, app.log);
		ui_text_goto(app.out, ui_text_lines(app.out) - 1);
		progress();
	}
	close(app.from);
	int st = 0;
	wait(app.pid, &st);
	app.pid = 0;
	ui_set_enabled(app.go, true);
	if (app.wifi) {
		ui_set_enabled(app.scan, true);
		ui_set_enabled(app.join, true);
	}
	if (st == 0) {
		status("Installed. Take the CD out, then Restart.");
		ui_set_visible(app.restart, true);
	} else {
		status("The install failed (see the messages above).");
	}
}

int main(int argc, char **argv)
{
	/* -v: offer the virtual Wi-Fi networks too (QEMU, for tests) */
	int virt = argc > 1 && !strcmp(argv[1], "-v");
	app.ui = ui_open("Install ManiOS", 760, 580);
	if (!app.ui) {
		fprintf(stderr, "installer: no window: %s\n", strerror(errno));
		return 1;
	}
	struct ui_widget *root = ui_root(app.ui);
	ui_set_padding(root, 8);
	struct ui_widget *l = ui_label(root, "Install ManiOS on a hard disk");
	ui_set_scale(l, 2);

	/* Wi-Fi: only with a real adapter (QEMU's virtual one is left out) */
	struct wstate w;
	wifi_read(&w);
	app.wifi = w.driver[0] && (virt || strncmp(w.driver, "virtual", 7)) && strncmp(w.driver, "none", 4)
	           && !strstr(w.driver, "no driver");
	/* two equal columns with Wi-Fi, else the disk and profile lists alone */
	struct ui_widget *top = app.wifi ? ui_grid(root, 2, 12) : ui_hbox(root, 12);
	struct ui_widget *left = ui_vbox(top, 4);
	ui_set_expand(left, 1);
	ui_label(left, "Disk (all of it is erased)");
	app.disks = ui_list(left, NULL, NULL);
	ui_set_size(app.disks, 0, 56);
	ui_on_change(app.disks, changed, NULL);
	ui_label(left, "What goes on it");
	app.profiles = ui_list(left, NULL, NULL);
	ui_set_size(app.profiles, 0, 70);
	for (int i = 0; i < 4; i++) {
		ui_list_add(app.profiles, PROFILES[i].title, ui_theme.text, NULL);
	}
	ui_list_select(app.profiles, 0);
	ui_on_change(app.profiles, changed, NULL);

	if (app.wifi) {
		app.wifi_box = ui_vbox(top, 4);
		ui_set_expand(app.wifi_box, 1);
		ui_label(app.wifi_box, "Wi-Fi network");
		app.nets = ui_list(app.wifi_box, on_join, NULL);
		ui_set_size(app.nets, 0, 74);
		struct ui_widget *g = ui_grid(app.wifi_box, 2, 4);
		ui_label(g, "Passphrase");
		app.w_wpass = pwfield(g, &app.wpass);
		struct ui_widget *row = ui_hbox(app.wifi_box, 8);
		app.scan = ui_button(row, "Scan", on_scan, NULL);
		app.join = ui_button(row, "Connect", on_join, NULL);
		app.wifi_status = ui_label(app.wifi_box, "");
		ui_set_text_color(app.wifi_status, ui_theme.dim);
		wifi_list(&w);
		if (!strcmp(w.state, "connected")) {
			char s[64];
			snprintf(s, sizeof(s), "connected to %s", w.ssid);
			wifi_say(s);
		} else if (!w.count) {
			on_scan(NULL, NULL);
		}
	}

	struct ui_widget *g = ui_grid(root, 2, 4);
	ui_label(g, "Machine name");
	app.host = ui_entry(g, "manios", 30, NULL, NULL);
	ui_label(g, "Packages (custom)");
	app.pkgs = ui_entry(g, "", 120, NULL, NULL);
	ui_label(g, "Root password");
	app.w_root = pwfield(g, &app.root);
	ui_label(g, "Root password again");
	app.w_again = pwfield(g, &app.again);
	ui_label(g, "Lock screen password");
	app.w_lock = pwfield(g, &app.lock);

	app.bar = ui_progress(root);
	ui_set_visible(app.bar, false);
	app.out = ui_text(root, true);
	ui_set_expand(app.out, 1);
	struct ui_widget *buttons = ui_hbox(root, 8);
	app.go = ui_button(buttons, "Install", on_install, NULL);
	app.restart = ui_button(buttons, "Restart", on_restart, NULL);
	ui_set_visible(app.restart, false);
	app.status = ui_label(root, "Empty root password: nobody is asked. Empty lock password: manios.");
	ui_set_text_color(app.status, ui_theme.dim);
	ui_set_timer(app.ui, 100, tick, NULL);
	find_disks();
	ui_update(app.ui);
	ui_run(app.ui);
	ui_free(app.ui);
	return 0;
}
