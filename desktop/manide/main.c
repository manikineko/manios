/* manide [-n | -s SESSION] [WIDTH HEIGHT] -- ManiDE, the ManiOS desktop
 * (DESIGN.md). Defaults to the current framebuffer's size, or 800x600
 * if the screen is in text mode; needs a display of at least 640x480.
 * It starts the programs its session file lists
 * (/boot/etc/manide, or when ManiDE is a package its share/manide/session;
 * or SESSION; -n: none), and exits with Alt+Shift+Q
 * or from its menu, restoring the text console.
 *
 * `manide -m` is the helper that mounts the window system: ManiDE can't
 * mount its own pipe, because mounting waits for the server to answer
 * -- and the server is ManiDE. */
#include "manide.h"
#include <dirent.h>
#include <errno.h>
#include <manios.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TICK_MS 250
#define BURST_MS 5
#define SHUTDOWN_MS 3000
#define SESSION "/boot/etc/manide"
#define SESSION_WAIT_MS 3000 /* for each program's window, at most */
#define ARGS_MAX 15

struct desktop D;

const struct menu_item MENU[] = {
	{ "Terminal", "term", MD_ICON_TERMINAL },
	{ "NetSurf", "netsurf", MD_ICON_NETSURF },
	{ "BabraiBrowser", "browser", MD_ICON_BABRAI },
	{ "System info", "term fetch", MD_ICON_SYSTEM_INFO },
	{ "Processes", "term top", MD_ICON_PROCESSES },
	{ "ManiDOS", "term dos", MD_ICON_MANIDOS },
	{ "Files", "files", MD_ICON_FILES },
	{ "Calculator", "calc", MD_ICON_CALCULATOR },
	{ "Paint", "paint", MD_ICON_PAINT },
	{ "Software", "software", MD_ICON_SOFTWARE },
	{ "Install ManiOS", "installer", MD_ICON_SOFTWARE },
	{ "Welcome", "welcome", MD_ICON_WELCOME },
	{ "Clock", "clock", MD_ICON_CLOCK },
	{ "About ManiOS", "about", MD_ICON_ABOUT },
	{ NULL, NULL, MD_ICON_START },
	{ "Settings", "!settings", MD_ICON_SETTINGS },
	{ "Lock screen", "!lock", MD_ICON_LOCK },
	{ "Restart", "!reboot", MD_ICON_START },
	{ "Power off", "!poweroff", MD_ICON_START },
	{ "Exit ManiDE", NULL, MD_ICON_START },
};
const int MENU_COUNT = sizeof(MENU) / sizeof(MENU[0]);

static int consctl_fd = -1; /* /dev/consctl, holding the kernel console off the screen */

/* Progress goes to the console (and the serial line, which tests read). */
void say(const char *fmt, ...)
{
	if (D.quiet) {
		return;
	}
	va_list ap;
	va_start(ap, fmt);
	fputs("manide: ", stdout);
	vprintf(fmt, ap);
	va_end(ap);
	putchar('\n');
	fflush(stdout);
}

/* Starts a command: words split at spaces, the first a program in
 * /bin unless it has a slash. The pid, or -1. */
static int start(const char *command)
{
	char copy[128], path[160], *argv[ARGS_MAX + 1];
	int argc = 0;
	strlcpy(copy, command, sizeof(copy));
	for (char *p = strtok(copy, " \t"); p && argc < ARGS_MAX; p = strtok(NULL, " \t")) {
		argv[argc++] = p;
	}
	argv[argc] = NULL;
	if (!argc) {
		return -1;
	}
	snprintf(path, sizeof(path), "%s%s", strchr(argv[0], '/') ? "" : "/bin/", argv[0]);
	int pid = spawn(path, argv);
	if (pid < 0) {
		say("%s: %s", path, strerror(errno));
		play_sound("error.wav");
		return -1;
	}
	char words[128] = "";
	for (int i = 0; i < argc; i++) {
		if (i) {
			strlcat(words, " ", sizeof(words));
		}
		strlcat(words, argv[i], sizeof(words));
	}
	say("started %s (pid %d)", words, pid);
	return pid;
}

void launch(const char *command)
{
	start(command);
}

int resize_display(int width, int height)
{
	if (width == D.width && height == D.height) {
		return 0;
	}
	if (width < 640 || height < 480) {
		return -1;
	}
	struct gfx_canvas *nb = gfx_canvas_new(width, height);
	if (!nb) {
		return -1;
	}
	if (gfx_screen_resize(&D.screen, width, height) < 0) {
		gfx_canvas_free(nb);
		return -1;
	}
	/* If the driver returned a slightly different size, match it. */
	if (D.screen.width != width || D.screen.height != height) {
		struct gfx_canvas *exact = gfx_canvas_new(D.screen.width, D.screen.height);
		gfx_canvas_free(nb);
		if (!exact) {
			return -1;
		}
		nb = exact;
	}
	gfx_canvas_free(D.back);
	D.back = nb;
	D.width = D.screen.width;
	D.height = D.screen.height;
	if (D.px >= D.width) {
		D.px = D.width - 1;
	}
	if (D.py >= D.height) {
		D.py = D.height - 1;
	}
	set_wallpaper_choice(D.wp_choice);
	retile();
	damage_all();
	say("display %dx%d", D.width, D.height);
	return 0;
}

/* Plays a ManiDE sound file (/boot/share/manide/<name> or package share)
 * via /bin/play when /dev/audio is present. Returns the child pid, or -1. */
int play_sound(const char *name)
{
	if (!D.has_audio || !D.sound_enabled) {
		return -1;
	}

	char path[128];
	snprintf(path, sizeof(path), "/boot/share/manide/%s", name);
	int fd = open(path, OREAD);
	if (fd < 0) {
		DIR *d = opendir("/n");
		struct dirent *e;
		while (fd < 0 && d && (e = readdir(d))) {
			snprintf(path, sizeof(path), "/n/%s/manios/pkg/share/manide/%s", e->d_name, name);
			fd = open(path, OREAD);
		}
		if (d) {
			closedir(d);
		}
	}
	if (fd < 0) {
		return -1;
	}
	close(fd);
	char *argv[] = { "play", path, NULL };
	return spawn("/bin/play", argv);
}

static int session_pid; /* the session program being waited for */

/* Logs children that exited; -1 once there are none left. */
static int reap_children(void)
{
	int status, pid;
	while ((pid = reap(&status)) > 0) {
		if (pid == session_pid) {
			session_pid = -1; /* gone without a window: on with the session */
		}
		if (status & ZKT_WAIT_KILLED) {
			say("pid %d killed (vector %d)", pid, ZKT_WAIT_VECTOR(status));
		} else {
			say("pid %d exited (status %d)", pid, ZKT_WAIT_CODE(status));
		}
	}
	return pid;
}

static void read_keys(void)
{
	unsigned char buf[64];
	long n = read(D.kbd, buf, sizeof(buf));
	for (long i = 0; i < n; i++) {
		if (buf[i] == ZKT_KEY_ALT) {
			D.alt_next = true; /* the key comes next, maybe in the next read */
			continue;
		}
		bool alt = D.alt_next;
		D.alt_next = false;
		handle_key(buf[i], alt);
	}
}

static void read_mouse(void)
{
	char buf[512];
	long n = read(D.mouse, buf, sizeof(buf) - 1);
	if (n <= 0) {
		return;
	}
	buf[n] = '\0';
	for (char *p = buf; *p == 'm';) {
		int dx = (int)strtol(p + 1, &p, 10);
		int dy = (int)strtol(p, &p, 10);
		int buttons = (int)strtol(p, &p, 10);
		handle_mouse(dx, dy, buttons);
		while (*p == '\n') {
			p++;
		}
	}
}

/* Waits up to timeout_ms for requests and input, handles them, redraws. */
static void step(int timeout_ms)
{
	struct zkt_pollfd pf[3];
	int n = 0;
	pf[n++] = (struct zkt_pollfd){ D.srv->fd, 0 };
	int kbd = D.kbd >= 0 ? n++ : -1, mouse = D.mouse >= 0 ? n++ : -1;
	if (kbd >= 0) {
		pf[kbd] = (struct zkt_pollfd){ D.kbd, 0 };
	}
	if (mouse >= 0) {
		pf[mouse] = (struct zkt_pollfd){ D.mouse, 0 };
	}
	if (poll(pf, n, timeout_ms) > 0) {
		/* A burst of requests is handled before redrawing: a program
		 * sends its image in pieces, one after another, so wait a
		 * moment for the next before composing. */
		for (int i = 0; pf[0].ready && i < 64; i++) {
			zsrv_handle(D.srv);
			poll(pf, 1, BURST_MS);
		}
		if (kbd >= 0 && pf[kbd].ready) {
			read_keys();
		}
		if (mouse >= 0 && pf[mouse].ready) {
			read_mouse();
		}
	}
	if (bar_update()) {
		if (D.locked) {
			damage_all();
		} else {
			damage_bar();
		}
	}
	if (D.osd_until && uptime_ms() >= D.osd_until) {
		D.osd_until = 0;
		damage(osd_rect());
	}
	settings_tick();
	reap_children();
	compose();
}

/* --- the session --- */

static int session_fd = -1;
static char session_buf[1024];
static int session_len;
static int session_count;
static uint32_t session_since;

/* The next line of the session file, without its newline; 0 at the end. */
static int session_line(char *line, size_t size)
{
	for (;;) {
		char *nl = memchr(session_buf, '\n', (size_t)session_len);
		if (nl || (session_fd < 0 && session_len)) {
			int len = nl ? (int)(nl - session_buf) : session_len;
			int copy = len < (int)size - 1 ? len : (int)size - 1;
			memcpy(line, session_buf, (size_t)copy);
			line[copy] = '\0';
			int used = nl ? len + 1 : len;
			memmove(session_buf, session_buf + used, (size_t)(session_len - used));
			session_len -= used;
			return 1;
		}
		if (session_fd < 0) {
			return 0;
		}
		long n = read(session_fd, session_buf + session_len, sizeof(session_buf) - (size_t)session_len);
		if (n <= 0 || session_len + n == (long)sizeof(session_buf)) {
			close(session_fd);
			session_fd = -1;
		}
		session_len += n > 0 ? (int)n : 0;
	}
}

/* Runs the session one program at a time, each once the one before has
 * its window (or has exited, or had SESSION_WAIT_MS), so the panes come
 * in the file's order. Called from the main loop. */
static void session_step(void)
{
	if (session_pid) {
		bool waited = uptime_ms() - session_since >= SESSION_WAIT_MS;
		if (session_pid > 0 && D.count <= session_count && !waited) {
			return;
		}
		session_pid = 0;
	}
	char line[128];
	while (session_line(line, sizeof(line))) {
		char *p = line + strspn(line, " \t");
		if (!*p || *p == '#') {
			continue;
		}
		if (!strncmp(p, "workspace ", 10)) {
			int ws = atoi(p + 10);
			if (ws >= 1 && ws <= WORKSPACES) {
				D.place_ws = ws - 1;
			}
			continue;
		}
		session_count = D.count;
		session_since = uptime_ms();
		int pid = start(p);
		if (pid > 0) {
			session_pid = pid;
			return;
		}
	}
	D.place_ws = D.ws; /* the session is over */
}

static void session_open(const char *path)
{
	session_fd = open(path, OREAD);
	if (session_fd < 0 && !strcmp(path, SESSION)) {
		/* Installed as a package (0.30.0, the base system has no
		 * /boot/etc/manide): the first disk's manios/pkg/share/manide. */
		DIR *d = opendir("/n");
		struct dirent *e;
		char p[96];
		while (session_fd < 0 && d && (e = readdir(d))) {
			snprintf(p, sizeof(p), "/n/%s/manios/pkg/share/manide/session", e->d_name);
			session_fd = open(p, OREAD);
		}
		if (d) {
			closedir(d);
		}
	}
	if (session_fd < 0) {
		say("no session: %s: %s", path, strerror(errno));
	}
}

/* Serves the helper's mount until it has finished. */
static int mount_wsys(int client_end)
{
	int saved = dup(0);
	char *argv[] = { "manide", "-m", NULL };
	dup2(client_end, 0);
	int helper = spawn("/bin/manide", argv);
	dup2(saved, 0);
	close(saved);
	close(client_end);
	if (helper < 0) {
		return -1;
	}
	uint32_t deadline = uptime_ms() + 5000;
	while (uptime_ms() < deadline) {
		struct zkt_pollfd pf = { D.srv->fd, 0 };
		if (poll(&pf, 1, 50) > 0) {
			zsrv_handle(D.srv);
		}
		int status;
		if (reap(&status) == helper) {
			return status == 0 ? 0 : -1;
		}
	}
	return -1;
}

static int mount_helper(void)
{
	if (mountfd(0, "/dev", BIND_FLAG_AFTER, NULL) < 0) {
		perror("manide: mounting /dev/wsys");
		return 1;
	}
	return 0;
}

/* If the kernel already has a graphics mode (gfx=auto/WxH or Bochs default),
 * use its size as the default so ManiDE matches the screen. Otherwise fall
 * back to the traditional 800x600 default. */
static void default_size(int *width, int *height)
{
	int fd = open("/dev/fbctl", OREAD);
	if (fd < 0) {
		return;
	}
	char buf[64];
	long n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0) {
		return;
	}
	buf[n] = '\0';
	if (strncmp(buf, "text", 4) == 0) {
		return;
	}
	char *p = buf;
	long w = strtol(p, &p, 10);
	long h = strtol(p, &p, 10);
	if (w > 0 && h > 0) {
		*width = (int)w;
		*height = (int)h;
	}
}

int main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "-m")) {
		return mount_helper();
	}
	int width = 800, height = 600, arg = 1;
	bool explicit_size = false;
	default_size(&width, &height);
	const char *session = SESSION;
	const char *wallpaper = NULL;
	while (arg < argc && argv[arg][0] == '-') {
		if (!strcmp(argv[arg], "-n")) {
			session = NULL;
			arg++;
		} else if (!strcmp(argv[arg], "-s") && arg + 1 < argc) {
			session = argv[arg + 1];
			arg += 2;
		} else if (!strcmp(argv[arg], "-w") && arg + 1 < argc) {
			wallpaper = argv[arg + 1];
			arg += 2;
		} else {
			fprintf(stderr, "usage: manide [-n | -s SESSION] [-w WALLPAPER] [WIDTH HEIGHT]\n");
			return 2;
		}
	}
	if (argc - arg == 2) {
		width = atoi(argv[arg]);
		height = atoi(argv[arg + 1]);
		explicit_size = true;
	} else if (argc != arg) {
		fprintf(stderr, "usage: manide [-n | -s SESSION] [-w WALLPAPER] [WIDTH HEIGHT]\n");
		return 2;
	}
	for (int i = 0; i < WORKSPACES; i++) {
		D.wss[i] = (struct workspace){ LAYOUT_GRID, 55, NULL };
	}
	config_load();
	if (!explicit_size && D.cfg_width >= 640 && D.cfg_height >= 480) {
		width = D.cfg_width;
		height = D.cfg_height;
	}
	if (width < 640 || height < 480) {
		fprintf(stderr, "manide: the screen must be at least 640x480\n");
		return 2;
	}

	/* Probe /dev/audio before mounting /dev/wsys on /dev (after), so a
	 * missing audio device never falls through to our own unserved pipe. */
	int afd = open("/dev/audio", OWRITE);
	if (afd >= 0) {
		D.has_audio = true;
		close(afd);
	}

	/* Our own namespace: /dev/wsys is for us and what we start. */
	int probe = open("/dev/wsys", OREAD);
	if (probe >= 0) {
		close(probe);
		fprintf(stderr, "manide: already running (there is a /dev/wsys)\n");
		return 1;
	}
	int fds[2];
	if (nsfork() < 0 || pipe(fds) < 0 || wsys_init(fds[0]) < 0 || mount_wsys(fds[1]) < 0) {
		fprintf(stderr, "manide: cannot serve /dev/wsys\n");
		return 1;
	}

	if (gfx_screen_open(&D.screen, width, height) < 0) {
		fprintf(stderr,
		        "manide: cannot set a %dx%d mode: %s (a Bochs VBE display is needed, or boot "
		        "with gfx=auto for a real one's own VESA mode)\n",
		        width, height, strerror(errno));
		return 1;
	}
	D.quiet = D.screen.vesa;
	if (D.screen.vesa) {
		/* the kernel's messages would be drawn over the desktop: they go
		 * to COM1 only while this stays open (closed at exit, or by a crash) */
		consctl_fd = open("/dev/consctl", OWRITE);
		if (consctl_fd >= 0) {
			write(consctl_fd, "screenoff", 9);
		}
	}
	D.width = D.screen.width;
	D.height = D.screen.height;
	D.back = gfx_canvas_new(D.width, D.height);
	D.kbd = open("/dev/kbd", OREAD);
	D.mouse = open("/dev/mouse", OREAD);
	if (!D.back || D.kbd < 0) {
		gfx_screen_close(&D.screen);
		fprintf(stderr, "manide: out of memory, or no keyboard\n");
		return 1;
	}
	if (wallpaper) {
		D.wallpaper = wallpaper_load(wallpaper, D.width, D.height);
	} else {
		set_wallpaper_choice(D.wp_choice);
	}
	if (D.lock_on_start) {
		lock_open();
	}
	D.px = D.width / 2;
	D.py = D.height / 2;
	D.next_id = 1;
	bar_init();
	damage_all();
	compose();
	play_sound("startup.wav");
	say("%dx%d, serving /dev/wsys; Alt+Enter: terminal, F1: menu%s", D.width, D.height,
	    D.mouse < 0 ? " (no mouse)" : "");
	if (session) {
		session_open(session);
	}

	while (!D.quit) {
		session_step();
		step(session_pid ? 50 : TICK_MS);
	}

	/* Close every window; the applications see end of file on their
	 * events and exit, and their last requests still need answers. */
	say("exiting");
	while (D.count) {
		window_destroy(D.order[D.count - 1]);
	}
	compose();
	int snd_pid = play_sound("shutdown.wav");
	uint32_t deadline = uptime_ms() + (snd_pid > 0 ? 6000 : SHUTDOWN_MS);
	while (reap_children() >= 0 && uptime_ms() < deadline) {
		step(50);
	}
	gfx_screen_close(&D.screen);
	D.quiet = false;
	if (consctl_fd >= 0) {
		write(consctl_fd, "screenon", 8);
		close(consctl_fd);
		consctl_fd = -1;
	}
	gfx_canvas_free(D.wallpaper);
	close(D.kbd);
	if (D.mouse >= 0) {
		close(D.mouse);
	}
	say("bye");
	if (D.exit_action) {
		/* Restart / Power Off from Settings: the desktop is closed, the
		 * chime has played; the command stops what is left and writes /dev/power. */
		char *argv[] = { (char *)D.exit_action, NULL };
		int pid = spawn(D.exit_action, argv);
		if (pid > 0) {
			wait(pid, NULL);
		}
	}
	return 0;
}
