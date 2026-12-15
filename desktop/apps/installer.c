/* installer -- ManiOS's graphical installer: the install program's questions
 * as a form. Pick the disk and what goes on it, name the machine, set the
 * root password (empty: none) and the lock screen password, then Install:
 * the whole disk is erased (a second click confirms), and `install -y` does
 * the work with its output shown here. The passwords go to it on its
 * standard input, never on a command line. Done, Restart (take the CD out). */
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

static struct app {
	struct ui *ui;
	struct ui_widget *disks, *profiles, *host, *pkgs, *status, *out, *go, *restart;
	struct pwfield root, again, lock;
	struct ui_widget *w_root, *w_again, *w_lock;
	int armed, pid, from;
	char log[OUT_MAX];
	size_t loglen;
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
	char pwlines[2 * PWMAX + 4];
	int len = snprintf(pwlines, sizeof(pwlines), "%s\n%s\n", app.root.text, app.lock.text);
	write(in[0], pwlines, (size_t)len);
	memset(pwlines, 0, sizeof(pwlines));
	close(in[0]);
	close(in[1]);
	app.from = out[0];
	app.loglen = 0;
	app.log[0] = 0;
	ui_set_enabled(app.go, false);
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

static void tick(struct ui *ui, void *arg)
{
	(void)ui;
	(void)arg;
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
	}
	close(app.from);
	int st = 0;
	wait(app.pid, &st);
	app.pid = 0;
	ui_set_enabled(app.go, true);
	if (st == 0) {
		status("Installed. Take the CD out, then Restart.");
		ui_set_visible(app.restart, true);
	} else {
		status("The install failed (see the messages above).");
	}
}

int main(int argc, char **argv)
{
	(void)argc;
	(void)argv;
	app.ui = ui_open("Install ManiOS", 640, 480);
	if (!app.ui) {
		fprintf(stderr, "installer: no window: %s\n", strerror(errno));
		return 1;
	}
	struct ui_widget *root = ui_root(app.ui);
	ui_set_padding(root, 8);
	struct ui_widget *l = ui_label(root, "Install ManiOS on a hard disk");
	ui_set_scale(l, 2);
	ui_label(root, "Disk (all of it is erased)");
	app.disks = ui_list(root, NULL, NULL);
	ui_set_size(app.disks, 0, 56);
	ui_on_change(app.disks, changed, NULL);
	ui_label(root, "What goes on it");
	app.profiles = ui_list(root, NULL, NULL);
	ui_set_size(app.profiles, 0, 70);
	for (int i = 0; i < 4; i++) {
		ui_list_add(app.profiles, PROFILES[i].title, ui_theme.text, NULL);
	}
	ui_list_select(app.profiles, 0);
	ui_on_change(app.profiles, changed, NULL);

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

	app.out = ui_text(root, true);
	ui_set_expand(app.out, 1);
	struct ui_widget *bar = ui_hbox(root, 8);
	app.go = ui_button(bar, "Install", on_install, NULL);
	app.restart = ui_button(bar, "Restart", on_restart, NULL);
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
