/* software -- the graphical package manager: what pkg knows, in a window.
 *
 * A search box, the packages (and the groups, @NAME) in a list, what is
 * known about the selected one below it, and buttons: Install, Remove,
 * Upgrade all, Refresh (pkg update). Everything is done by running pkg, whose
 * output is shown as it comes. When a root password is set (passwd), Install,
 * Remove and Upgrade ask for it first: type it (it shows as dots), Enter.
 * It then holds for five minutes, like sudo. `software -t` lists the parsed
 * packages with no window (for tests). */
#include <auth.h>
#include <errno.h>
#include <manios.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ui.h>
#include <zkt_abi.h>

#define MAX_ROWS 400
#define OUT_MAX 8192

struct row {
	char name[24];  /* a package, or @group */
	char text[160]; /* what the list shows */
	int installed;
};

struct app {
	struct ui *ui;
	struct ui_widget *search, *list, *detail, *status, *b_install, *b_remove, *b_upgrade, *b_refresh;
	struct row rows[MAX_ROWS];
	int nrows;
	/* a running pkg */
	int pid, from;
	char out[OUT_MAX];
	size_t outlen;
	/* the root password being typed, and what it is for */
	int asking;
	char pw[AUTH_PW_MAX + 1];
	int pw_len;
	char pending[8];
	char pending_arg[24];
};

static struct app app;

static void shown(const char *text)
{
	ui_set_text(app.detail, text);
}

/* Runs pkg with these arguments; its output (and errors) to a pipe. */
static int start_pkg(char *const argv[], int *pid_out)
{
	int out[2];
	if (pipe(out) < 0) {
		return -1;
	}
	int saved[3] = { dup(0), dup(1), dup(2) };
	dup2(out[1], 1);
	dup2(out[1], 2);
	int pid = spawn("/bin/pkg", argv);
	for (int fd = 0; fd < 3; fd++) {
		dup2(saved[fd], fd);
		close(saved[fd]);
	}
	close(out[1]);
	if (pid < 0) {
		close(out[0]);
		return -1;
	}
	*pid_out = pid;
	return out[0];
}

/* Waits for pkg and gathers all of its output. */
static size_t capture(char *const argv[], char *buf, size_t size)
{
	int pid;
	int fd = start_pkg(argv, &pid);
	size_t got = 0;
	if (fd < 0) {
		buf[0] = 0;
		return 0;
	}
	long n;
	while (got < size - 1 && (n = read(fd, buf + got, size - 1 - got)) > 0) {
		got += (size_t)n;
	}
	close(fd);
	wait(pid, NULL);
	buf[got] = 0;
	return got;
}

/* "name     1.2.0        native Title [installed]" */
static void parse(char *text)
{
	app.nrows = 0;
	for (char *line = text; *line && app.nrows < MAX_ROWS;) {
		char *end = strchr(line, '\n');
		if (end) {
			*end = 0;
		}
		struct row *r = &app.rows[app.nrows];
		if (line[0] == '@' || (line[0] && line[0] != ' ' && strncmp(line, "groups", 6) && strncmp(line, "pkg:", 4))) {
			char name[24], ver[24], kind[12];
			if (line[0] == '@') {
				char *colon = strchr(line, ':');
				if (colon) {
					*colon = 0;
					snprintf(r->name, sizeof(r->name), "%s", line);
					snprintf(r->text, sizeof(r->text), "%-9s group of:%s", line, colon + 1);
					r->installed = 0;
					app.nrows++;
				}
			} else if (sscanf(line, "%23s %23s %11s", name, ver, kind) == 3) {
				const char *title = line;
				for (int skip = 0; skip < 3; skip++) {
					while (*title && *title != ' ') {
						title++;
					}
					while (*title == ' ') {
						title++;
					}
				}
				r->installed = strstr(title, "[installed]") != NULL;
				snprintf(r->name, sizeof(r->name), "%s", name);
				snprintf(r->text, sizeof(r->text), "%-9s %s\t%s %s", name, title, ver, kind);
				app.nrows++;
			}
		}
		if (!end) {
			break;
		}
		line = end + 1;
	}
}

static int contains(const char *hay, const char *needle)
{
	size_t n = strlen(needle);
	for (; *hay; hay++) {
		size_t i = 0;
		while (i < n && hay[i]) {
			char a = hay[i], b = needle[i];
			if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
			if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
			if (a != b) {
				break;
			}
			i++;
		}
		if (i == n) {
			return 1;
		}
	}
	return 0;
}

static void describe(struct ui_widget *w, void *arg);

static void fill_list(void)
{
	const char *q = ui_get_text(app.search);
	ui_list_clear(app.list);
	for (int i = 0; i < app.nrows; i++) {
		if (!q[0] || contains(app.rows[i].text, q)) {
			ui_list_add(app.list, app.rows[i].text,
			            app.rows[i].installed ? GFX_RGB(0x6C, 0xD0, 0x7A) : ui_theme.text,
			            &app.rows[i]);
		}
	}
	if (ui_list_count(app.list)) {
		ui_list_select(app.list, 0);
		describe(NULL, NULL);
	} else {
		shown("");
	}
	ui_redraw(app.list);
}

static void reload(void)
{
	static char text[16384];
	char *argv[] = { "pkg", "list", NULL };
	capture(argv, text, sizeof(text));
	parse(text);
	fill_list();
	char s[64];
	snprintf(s, sizeof(s), "%d entries", app.nrows);
	ui_set_text(app.status, s);
}

static struct row *current(void)
{
	int i = ui_list_selected(app.list);
	return i >= 0 ? ui_list_data(app.list, i) : NULL;
}

static void describe(struct ui_widget *w, void *arg)
{
	(void)w;
	(void)arg;
	struct row *r = current();
	if (!r || app.pid) {
		return;
	}
	if (r->name[0] == '@') {
		char t[240];
		const char *of = strchr(r->text, ':');
		snprintf(t, sizeof(t), "Group %s\n\nMembers:%s\n\nInstall puts all of them on this system.", r->name,
		         of ? of + 1 : "");
		shown(t);
		return;
	}
	static char text[2048];
	char *argv[] = { "pkg", "info", r->name, NULL };
	capture(argv, text, sizeof(text));
	shown(text);
}

static void set_busy(int busy)
{
	ui_set_enabled(app.b_install, !busy);
	ui_set_enabled(app.b_remove, !busy);
	ui_set_enabled(app.b_upgrade, !busy);
	ui_set_enabled(app.b_refresh, !busy);
}

/* Runs: pkg CMD [ARG] in the background, its output coming into the text. */
static void run_pkg(const char *cmd, const char *arg)
{
	char *argv[4] = { "pkg", (char *)cmd, (char *)arg, NULL };
	app.from = start_pkg(argv, &app.pid);
	if (app.from < 0) {
		app.pid = 0;
		ui_set_text(app.status, "cannot run pkg");
		return;
	}
	app.outlen = 0;
	app.out[0] = 0;
	set_busy(1);
	char s[64];
	snprintf(s, sizeof(s), "pkg %s%s%s ...", cmd, arg ? " " : "", arg ? arg : "");
	ui_set_text(app.status, s);
	shown("");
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
		for (long i = 0; i < n && app.outlen < OUT_MAX - 1; i++) {
			app.out[app.outlen++] = buf[i] == '\r' ? '\n' : buf[i];
		}
		app.out[app.outlen] = 0;
		shown(app.out);
	}
	close(app.from);
	int status = 0;
	wait(app.pid, &status);
	app.pid = 0;
	set_busy(0);
	ui_set_text(app.status, status == 0 ? "done" : "pkg reported a problem (see above)");
	/* keep the output; the list is refreshed behind it */
	char keep[OUT_MAX];
	snprintf(keep, sizeof(keep), "%s", app.out);
	reload();
	shown(keep);
}

/* --- the root password --- */

static void show_pw(void)
{
	char s[96], dots[AUTH_PW_MAX + 1];
	int n = app.pw_len;
	memset(dots, '*', (size_t)n);
	dots[n] = 0;
	snprintf(s, sizeof(s), "Root password (Enter, Esc cancels): %s", dots);
	ui_set_text(app.status, s);
}

static void do_pending(void)
{
	run_pkg(app.pending, app.pending_arg[0] ? app.pending_arg : NULL);
}

static void ask_then_run(const char *cmd, const char *arg)
{
	snprintf(app.pending, sizeof(app.pending), "%s", cmd);
	snprintf(app.pending_arg, sizeof(app.pending_arg), "%s", arg ? arg : "");
	if (auth_have_root() && !auth_sudo_valid()) {
		app.asking = 1;
		app.pw_len = 0;
		app.pw[0] = 0;
		show_pw();
		return;
	}
	do_pending();
}

static bool typed(struct ui *ui, int key, void *arg)
{
	(void)ui;
	(void)arg;
	if (!app.asking) {
		return false;
	}
	if (key == '\n' || key == '\r') {
		app.asking = 0;
		int ok = auth_check_root(app.pw);
		memset(app.pw, 0, sizeof(app.pw));
		app.pw_len = 0;
		if (ok) {
			auth_sudo_grant();
			do_pending();
		} else {
			ui_set_text(app.status, "wrong password");
		}
	} else if (key == 0x1B) {
		app.asking = 0;
		memset(app.pw, 0, sizeof(app.pw));
		app.pw_len = 0;
		ui_set_text(app.status, "cancelled");
	} else if (key == '\b' || key == 0x7F) {
		if (app.pw_len) {
			app.pw[--app.pw_len] = 0;
		}
		show_pw();
	} else if (key >= 32 && key < 127 && app.pw_len < AUTH_PW_MAX) {
		app.pw[app.pw_len++] = (char)key;
		app.pw[app.pw_len] = 0;
		show_pw();
	}
	return true; /* nothing reaches the widgets while it asks */
}

static void on_install(struct ui_widget *w, void *arg)
{
	(void)w;
	(void)arg;
	struct row *r = current();
	if (r) {
		ask_then_run("install", r->name);
	}
}

static void on_remove(struct ui_widget *w, void *arg)
{
	(void)w;
	(void)arg;
	struct row *r = current();
	if (r && r->name[0] != '@') {
		ask_then_run("remove", r->name);
	}
}

static void on_upgrade(struct ui_widget *w, void *arg)
{
	(void)w;
	(void)arg;
	ask_then_run("upgrade", NULL);
}

static void on_refresh(struct ui_widget *w, void *arg)
{
	(void)w;
	(void)arg;
	run_pkg("update", NULL); /* reading the index needs no password */
}

static void on_search(struct ui_widget *w, void *arg)
{
	(void)w;
	(void)arg;
	if (!app.pid) {
		fill_list();
	}
}

int main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "-t")) {
		static char text[16384];
		char *a[] = { "pkg", "list", NULL };
		capture(a, text, sizeof(text));
		parse(text);
		for (int i = 0; i < app.nrows; i++) {
			printf("%s|%d|%s\n", app.rows[i].name, app.rows[i].installed, app.rows[i].text);
		}
		return 0;
	}
	app.ui = ui_open("Software", 560, 420);
	if (!app.ui) {
		fprintf(stderr, "software: no window: %s\n", strerror(errno));
		return 1;
	}
	struct ui_widget *root = ui_root(app.ui);
	ui_set_padding(root, 6);
	app.search = ui_entry(root, "", 40, NULL, NULL);
	ui_on_change(app.search, on_search, NULL);
	app.list = ui_list(root, on_install, NULL);
	ui_set_expand(app.list, 3);
	ui_on_change(app.list, describe, NULL);
	app.detail = ui_text(root, true);
	ui_set_expand(app.detail, 2);
	struct ui_widget *bar = ui_hbox(root, 6);
	app.b_install = ui_button(bar, "Install", on_install, NULL);
	app.b_remove = ui_button(bar, "Remove", on_remove, NULL);
	app.b_upgrade = ui_button(bar, "Upgrade all", on_upgrade, NULL);
	app.b_refresh = ui_button(bar, "Refresh", on_refresh, NULL);
	app.status = ui_label(root, "");
	ui_set_text_color(app.status, ui_theme.dim);
	ui_on_key(app.ui, typed, NULL);
	ui_set_timer(app.ui, 100, tick, NULL);
	ui_update(app.ui);
	reload();
	ui_focus(app.search);
	ui_run(app.ui);
	ui_free(app.ui);
	return 0;
}
