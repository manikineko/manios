#include "kconsole.h"
#include <stdbool.h>
#include "cpu.h"
#include "device.h"
#include "kerrno.h"
#include "kstring.h"
#include "lfb_console.h"
#include "mutex.h"
#include "poll.h"
#include "process.h"
#include "ring.h"
#include "sched.h"
#include "serial.h"
#include "vga_text.h"

static const char HEX_DIGITS[] = "0123456789abcdef";

static struct mutex output_lock = MUTEX_INIT;
static volatile bool quiet;   /* the screen is left out */
/* A desktop on the firmware's framebuffer (ManiDE, gfx=real) owns the
 * screen: "screenoff" on /dev/consctl keeps kernel messages off it (they
 * still go to COM1) until "screenon" or until that process closes it. */
static volatile bool screen_off;
static uint32_t screen_owner;
static bool use_lfb;

static uint8_t input_storage[256];
static struct ring input = RING_INIT(input_storage);
static struct waitq input_ready = WAITQ_INIT;

void kconsole_init(void)
{
	serial_init();
	vga_clear();
}

/* Switch the kernel console to draw into a linear framebuffer.
 * Called from fb.c once a VESA LFB is mapped. */
void kconsole_use_lfb(uintptr_t base, uint32_t width, uint32_t height,
                      uint32_t pitch)
{
	lfb_console_init(base, width, height, pitch);
	use_lfb = true;
}

static void screen_write(const char *s, size_t len)
{
	if (use_lfb) {
		lfb_console_write(s, len);
	} else {
		vga_write(s, len);
	}
}

/* Two ways to keep a message whole. A thread that may block takes a
 * mutex and lets the serial interrupt drain its output, so ticks keep
 * running meanwhile. Early boot, IRQ handlers, code that already turned
 * interrupts off, and panics can't block: they write synchronously with
 * interrupts off, which also flushes anything still buffered first. */
void kconsole_write_n(const char *s, size_t len)
{
	if (serial_buffered() && thread_current() && cpu_interrupts_enabled()) {
		mutex_lock(&output_lock);
		serial_write_buffered(s, len);
		if (!quiet && !screen_off) {
			screen_write(s, len);
		}
		mutex_unlock(&output_lock);
	} else {
		uint32_t flags = cpu_irq_save();
		serial_write_polled(s, len);
		if (!quiet && !screen_off) {
			screen_write(s, len);
		}
		cpu_irq_restore(flags);
	}
}

void kconsole_set_quiet(bool q)
{
	quiet = q;
	if (!q) {
		screen_off = false; /* a panic is always shown */
	}
}

void kconsole_progress(const char *s)
{
	if (quiet) {
		uint32_t flags = cpu_irq_save();
		screen_write(s, strlen(s));
		cpu_irq_restore(flags);
	}
}

void kconsole_write(const char *s)
{
	kconsole_write_n(s, strlen(s));
}

void kconsole_putc(char c)
{
	kconsole_write_n(&c, 1);
}

void kconsole_write_hex32(uint32_t value)
{
	char buf[9];
	buf[8] = '\0';
	for (int i = 7; i >= 0; i--) {
		buf[i] = HEX_DIGITS[value & 0xF];
		value >>= 4;
	}
	kconsole_write(buf);
}

void kconsole_write_dec(uint32_t value)
{
	char buf[11];
	int i = 10;
	buf[i] = '\0';
	do {
		buf[--i] = (char)('0' + value % 10);
		value /= 10;
	} while (value);
	kconsole_write(&buf[i]);
}

/* The foreground: what ^C stops (0.31). The shell names the processes of
 * the command it waits for ("fg PID..." to /dev/consctl) and clears them
 * ("fg") when they are done. */
#define FG_MAX 8
static uint32_t fg[FG_MAX];
static bool raw_mode;
static uint32_t raw_owner; /* the process that turned raw mode on */

void console_input(char c)
{
	if (c == 0x03 && !raw_mode) { /* ^C: stop the foreground, drop the line */
		kconsole_write("^C\n"); /* first: a killed program's shell prompts at once */
		/* Taken out of fg before any kill: a kill may switch to the shell
		 * right away (from idle), which names its next command's
		 * processes while this is still running. */
		uint32_t victims[FG_MAX];
		memcpy(victims, fg, sizeof(fg));
		memset(fg, 0, sizeof(fg));
		bool any = false;
		for (int i = 0; i < FG_MAX; i++) {
			if (victims[i]) {
				any |= process_kill(victims[i]) == 0;
			}
		}
		if (!any && !ring_full(&input)) {
			ring_push(&input, 0x15);    /* at a prompt: the line goes, */
			if (!ring_full(&input)) {
				ring_push(&input, '\r'); /* and an empty one prompts again */
			}
		}
		waitq_wake_all(&input_ready);
		poll_notify();
		return;
	}
	if (!ring_full(&input)) {
		ring_push(&input, (uint8_t)c);
	}
	waitq_wake_all(&input_ready);
	poll_notify();
}

/* The next key; -1 if the reader was killed (0.31) while it waited. */
static int raw_getc(void)
{
	uint32_t flags = cpu_irq_save();
	while (ring_empty(&input)) {
		if (thread_interrupted()) {
			cpu_irq_restore(flags);
			return -1;
		}
		waitq_sleep(&input_ready);
	}
	char c = (char)ring_pop(&input);
	cpu_irq_restore(flags);
	return (unsigned char)c;
}

/* The line discipline: the console is "cooked", as Plan 9's /dev/cons
 * is. Input is echoed and edited a line at a time, and a read returns at
 * most one line. Serves the monitor and user programs alike. */
#define CTRL_D 0x04
#define CTRL_U 0x15

static struct mutex reader_lock = MUTEX_INIT;
static char line[CONSOLE_LINE_MAX];
static size_t line_len, line_pos; /* a finished line, handed out from line_pos */

/* Terminals send '\r' for Enter, and some follow it with '\n'. Either
 * ends the line, but a '\n' right after a '\r' is swallowed rather than
 * taken as an empty line. Returns false for end of file: ^D on an empty
 * line. ^D after some input ends the line without a newline. */
static bool after_cr;

static int edit_line(void)
{
	line_len = 0;
	for (;;) {
		int c = raw_getc();
		if (c < 0) {
			line_len = 0;
			return -1;
		}
		if (c == '\n' && after_cr) {
			after_cr = false;
			continue;
		}
		after_cr = c == '\r';

		if (c == '\r' || c == '\n') {
			kconsole_write("\n");
			line[line_len++] = '\n';
			return 1;
		}
		if (c == CTRL_D) {
			return line_len > 0;
		}
		if (c == '\b' || c == 0x7F || c == CTRL_U) {
			do {
				if (line_len) {
					line_len--;
					kconsole_write("\b \b");
				}
			} while (c == CTRL_U && line_len);
			continue;
		}
		/* One byte stays free for the newline. */
		if (c >= 0x20 && c < 0x7F && line_len + 1 < CONSOLE_LINE_MAX) {
			line[line_len++] = (char)c;
			kconsole_putc((char)c);
		}
	}
}

/* Raw mode (0.30, /dev/consctl "rawon", as in Plan 9): reads return the
 * keys as they come, at least one, without echo or editing; the
 * keyboard's arrows and editing keys arrive as the ANSI sequences a
 * terminal sends (input.c). "rawoff", or the process that turned it on
 * closing consctl (or exiting), ends it. */

bool console_is_raw(void)
{
	return raw_mode;
}

static long cons_read(struct device *dev, void *buf, size_t len)
{
	(void)dev;
	if (!len) {
		return 0;
	}
	mutex_lock(&reader_lock);
	if (raw_mode && line_pos == line_len) {
		uint8_t *out = buf;
		size_t n = 0;
		uint32_t flags = cpu_irq_save();
		while (ring_empty(&input)) {
			if (thread_interrupted()) {
				cpu_irq_restore(flags);
				mutex_unlock(&reader_lock);
				return -EINTR;
			}
			waitq_sleep(&input_ready);
		}
		while (n < len && !ring_empty(&input)) {
			out[n++] = ring_pop(&input);
		}
		cpu_irq_restore(flags);
		mutex_unlock(&reader_lock);
		return (long)n;
	}
	if (line_pos == line_len) {
		line_pos = 0;
		int got = edit_line();
		if (got <= 0) {
			line_len = 0;
			mutex_unlock(&reader_lock);
			return got < 0 ? -EINTR : 0;
		}
	}
	size_t n = line_len - line_pos < len ? line_len - line_pos : len;
	memcpy(buf, line + line_pos, n);
	line_pos += n;
	mutex_unlock(&reader_lock);
	return (long)n;
}

/* Called with interrupts off. A read would not block once a line is
 * waiting: the rest of one already edited, or the end of one (or ^D)
 * in the input not yet edited. */
static int cons_poll(struct device *dev)
{
	(void)dev;
	if (line_pos < line_len) {
		return 1;
	}
	if (raw_mode) {
		return !ring_empty(&input);
	}
	bool cr = after_cr;
	for (uint32_t i = input.tail; i != input.head; i++) {
		uint8_t c = input.buf[i & (input.size - 1)];
		if (c == '\n' && cr) {
			cr = false; /* swallowed, as edit_line does */
			continue;
		}
		if (c == '\r' || c == '\n' || c == CTRL_D) {
			return 1;
		}
		cr = false;
	}
	return 0;
}

static long cons_write(struct device *dev, const void *buf, size_t len)
{
	(void)dev;
	kconsole_write_n(buf, len);
	return (long)len;
}

static const struct char_device_ops cons_ops = { .read = cons_read, .write = cons_write,
	                                              .poll = cons_poll };
static struct device cons_device = { .name = "cons", .class = DEVICE_CHAR, .char_ops = &cons_ops };

/* /dev/consctl: "rawon", "rawoff"; "fg PID..." and "fg" (0.31);
 * "screenoff", "screenon" (1.0). */
static long consctl_write(struct device *dev, const void *buf, size_t len)
{
	(void)dev;
	const char *s = buf;
	struct process *me = process_current();
	if (len >= 5 && !memcmp(s, "rawon", 5)) {
		raw_mode = true;
		raw_owner = me ? process_pid(me) : 0;
	} else if (len >= 6 && !memcmp(s, "rawoff", 6)) {
		raw_mode = false;
	} else if (len >= 9 && !memcmp(s, "screenoff", 9)) {
		screen_owner = me ? process_pid(me) : 0;
		screen_off = true;
		return (long)len;
	} else if (len >= 8 && !memcmp(s, "screenon", 8)) {
		screen_off = false;
		return (long)len;
	} else if (len >= 2 && !memcmp(s, "fg", 2) && (len == 2 || s[2] == ' ' || s[2] == '\n')) {
		uint32_t pids[FG_MAX] = { 0 };
		int n = 0;
		for (size_t i = 2; i < len && n < FG_MAX;) {
			while (i < len && (s[i] == ' ' || s[i] == '\n')) {
				i++;
			}
			uint32_t v = 0;
			bool digits = false;
			while (i < len && s[i] >= '0' && s[i] <= '9') {
				v = v * 10 + (uint32_t)(s[i++] - '0');
				digits = true;
			}
			if (i < len && s[i] != ' ' && s[i] != '\n') {
				return -EINVAL;
			}
			if (digits && v) {
				pids[n++] = v;
			}
		}
		uint32_t flags = cpu_irq_save();
		memcpy(fg, pids, sizeof(fg));
		cpu_irq_restore(flags);
		return (long)len;
	} else {
		return -EINVAL;
	}
	waitq_wake_all(&input_ready);
	return (long)len;
}

/* Reading says which mode the console is in, once: a file of one line. */
static long consctl_pread(struct device *dev, uint32_t offset, void *buf, size_t len)
{
	(void)dev;
	const char *state = raw_mode ? "rawon\n" : "rawoff\n";
	size_t size = strlen(state);
	if (offset >= size) {
		return 0;
	}
	size_t n = size - offset < len ? size - offset : len;
	memcpy(buf, state + offset, n);
	return (long)n;
}

static long consctl_pwrite(struct device *dev, uint32_t offset, const void *buf, size_t len)
{
	(void)offset;
	return consctl_write(dev, buf, len);
}

static uint32_t consctl_size(struct device *dev)
{
	(void)dev;
	return raw_mode ? 6 : 7;
}

static void consctl_close(struct device *dev)
{
	(void)dev;
	struct process *me = process_current();
	if (!me || process_pid(me) == raw_owner) {
		raw_mode = false;
	}
	if (!me || process_pid(me) == screen_owner) {
		screen_off = false;
	}
}

static const struct char_device_ops consctl_ops = { .write = consctl_write, .pread = consctl_pread,
	                                                 .pwrite = consctl_pwrite, .size = consctl_size,
	                                                 .close = consctl_close };
static struct device consctl_device = { .name = "consctl", .class = DEVICE_CHAR,
	                                    .char_ops = &consctl_ops };

void console_register(void)
{
	device_register(&cons_device);
	device_register(&consctl_device);
}
