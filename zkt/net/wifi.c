/* /dev/wifi: kernel Wi-Fi control and status device.
 *
 * Reading /dev/wifi returns key-value status lines followed by "net" scan
 * entries ("net SSID WPA2|Open SIGNAL CHANNEL"). Writing commands:
 *   scan
 *   connect SSID [PASSPHRASE]
 *   disconnect
 *
 * A join runs in the background (the virtual networks' too, and those of
 * any hardware driver with a check() hook): the connect command returns
 * once the request is accepted, "state connecting" is read until the join
 * ends, and then "state connected" or, after a failure, "state
 * disconnected" with "error ERRNO". While a join runs, every command is
 * refused with EBUSY.
 *
 * If a real 802.11 PCI/USB driver calls wifi_register_driver(), /dev/wifi
 * delegates to it. In a virtual machine without one it exposes a virtual
 * wlan0 with pretend networks, so userspace tools and ManiDE Settings can
 * scan, connect, and test Wi-Fi flows in QEMU. On real hardware without
 * a driver it says so ("no driver" for a controller it cannot drive,
 * "none" for no controller at all) and lists nothing. */
#include "wifi.h"
#include "cpuinfo.h"
#include "device.h"
#include "kerrno.h"
#include "kprintf.h"
#include "kstring.h"
#include "mutex.h"
#include "pci.h"
#include "sched.h"
#include "timer.h"

static const struct wifi_driver *hw_drv;

static struct wifi_bss nets[WIFI_MAX_NETS] = {
	{ "ManiOS-5G",   true,  94, 36, 3 },
	{ "Home-WiFi",   true,  81,  6, 3 },
	{ "Cafe-Guest",  false, 68,  1, 0 },
	{ "Office Corp", true,  52, 11, 3 },
};
static int net_count = 4;

static bool connected;
static char cur_ssid[WIFI_SSID_MAX + 1];
static bool cur_secure;
static uint8_t cur_signal;
static uint8_t cur_channel;
static char pci_note[48];
/* The background join (drivers with check()): */
static volatile bool connecting;
static int last_error; /* positive errno of the last failed join; 0: none */
static char join_ssid[WIFI_SSID_MAX + 1];
static char join_pass[WIFI_PASS_MAX + 1];
static struct mutex cmd_lock = MUTEX_INIT; /* one command at a time */
/* A real wireless controller is in the machine and no driver drives it: the
 * pretend networks below would be a lie, so there are none. */
static bool no_driver;

void wifi_register_driver(const struct wifi_driver *drv)
{
	hw_drv = drv;
	no_driver = false;
	pci_note[0] = '\0';
}

static int find_net(const char *ssid)
{
	for (int i = 0; i < net_count; i++) {
		if (!strcmp(nets[i].ssid, ssid)) {
			return i;
		}
	}
	return -1;
}

static void do_scan(void)
{
	if (no_driver) {
		net_count = 0;
		return;
	}
	if (hw_drv && hw_drv->scan) {
		int n = hw_drv->scan(nets, WIFI_MAX_NETS);
		if (n >= 0) {
			net_count = n;
		}
		return;
	}
	/* Slight realistic signal variation on rescan. */
	uint32_t t = timer_uptime_ms();
	for (int i = 0; i < net_count; i++) {
		int base = i == 0 ? 92 : i == 1 ? 79 : i == 2 ? 66 : 50;
		int jitter = (int)((t / 137u + (uint32_t)i * 7u) % 7u) - 3;
		int s = base + jitter;
		if (s < 10) s = 10;
		if (s > 100) s = 100;
		nets[i].signal = (uint8_t)s;
		if (connected && !strcmp(nets[i].ssid, cur_ssid)) {
			cur_signal = nets[i].signal;
		}
	}
}

static void note_current(const char *ssid)
{
	int idx = find_net(ssid);
	if (idx >= 0) {
		cur_secure = nets[idx].secure;
		cur_signal = nets[idx].signal;
		cur_channel = nets[idx].channel;
	}
}

/* The virtual networks: one can be joined if it is listed and, when
 * secured, the passphrase is long enough. */
static int virt_check(const char *ssid, const char *pass)
{
	int idx = find_net(ssid);
	if (idx < 0) {
		return -ENOENT;
	}
	if (nets[idx].secure && (!pass || strlen(pass) < 6)) {
		return -EACCES;
	}
	return 0;
}

/* ...and joining one takes a moment, as a real join does, so the
 * background path below is what the tests in QEMU go through. */
static int virt_connect(const char *ssid, const char *pass)
{
	timer_sleep_ms(1500);
	return virt_check(ssid, pass);
}

static int (*join_fn)(const char *ssid, const char *pass);

/* The join thread: a driver's connect() may take many seconds (the
 * association, the WPA2 handshake, DHCP); nobody waits for it. */
static void join_thread(void *unused)
{
	(void)unused;
	int rc = join_fn(join_ssid, join_pass[0] ? join_pass : 0);
	memset(join_pass, 0, sizeof(join_pass));
	if (rc == 0) {
		note_current(join_ssid);
		memcpy(cur_ssid, join_ssid, sizeof(cur_ssid));
		connected = true;
		kprintf("wifi: connected to %s\n", cur_ssid);
	} else {
		last_error = -rc;
		cur_ssid[0] = '\0';
		kprintf("wifi: could not connect to %s (error %d)\n", join_ssid, -rc);
	}
	connecting = false;
}

static int start_join(int (*check)(const char *, const char *), int (*connect)(const char *, const char *),
                      const char *ssid, const char *pass)
{
	int rc = check(ssid, pass);
	if (rc < 0) {
		return rc;
	}
	size_t n = strlen(ssid), m = pass ? strlen(pass) : 0;
	if (n > WIFI_SSID_MAX || m > WIFI_PASS_MAX) {
		return -EINVAL;
	}
	memcpy(join_ssid, ssid, n + 1);
	memcpy(join_pass, pass ? pass : "", m + 1);
	join_fn = connect;
	connected = false;
	memcpy(cur_ssid, join_ssid, n + 1);
	last_error = 0;
	connecting = true;
	if (!thread_create("wifi-join", join_thread, 0)) {
		connecting = false;
		memset(join_pass, 0, sizeof(join_pass));
		cur_ssid[0] = '\0';
		return -ENOMEM;
	}
	return 0;
}

static int do_connect(const char *ssid, const char *pass)
{
	if (!ssid || !ssid[0]) {
		return -EINVAL;
	}
	if (no_driver) {
		return -ENODEV;
	}
	if (!hw_drv) {
		return start_join(virt_check, virt_connect, ssid, pass);
	}
	if (!hw_drv->connect) {
		return -ENOSYS;
	}
	if (hw_drv->check) {
		return start_join(hw_drv->check, hw_drv->connect, ssid, pass);
	}
	int rc = hw_drv->connect(ssid, pass); /* a driver that joins at once */
	if (rc < 0) {
		return rc;
	}
	note_current(ssid);
	size_t n = strlen(ssid);
	if (n > WIFI_SSID_MAX) {
		n = WIFI_SSID_MAX;
	}
	memcpy(cur_ssid, ssid, n);
	cur_ssid[n] = '\0';
	connected = true;
	return 0;
}

static void do_disconnect(void)
{
	if (hw_drv && hw_drv->disconnect) {
		hw_drv->disconnect();
	}
	connected = false;
	cur_ssid[0] = '\0';
	cur_secure = false;
	cur_signal = 0;
	cur_channel = 0;
}

/* A name in a "net" line or a connect command: a space (or backslash)
 * in it is written "\\ " (backslash first), so names like "Galaxy A33" survive. */
static void escape_name(char *dst, size_t cap, const char *src)
{
	size_t n = 0;
	for (; *src && n + 3 < cap; src++) {
		if (*src == ' ' || *src == '\\') {
			dst[n++] = '\\';
		}
		dst[n++] = *src;
	}
	dst[n] = '\0';
}

static long wifi_read(struct device *dev, uint32_t offset, void *buf, size_t len)
{
	(void)dev;
	char text[1024];
	int n = 0;
	const char *drv = hw_drv ? hw_drv->name : (pci_note[0] ? pci_note : "virtual-wlan0");
	n += ksnprintf(text + n, sizeof(text) - (size_t)n,
	               "state %s\niface wlan0\ndriver %s\n",
	               connecting ? "connecting" : connected ? "connected" : "disconnected", drv);
	if (connecting) {
		n += ksnprintf(text + n, sizeof(text) - (size_t)n, "ssid %s\n", cur_ssid);
	} else if (!connected && last_error) {
		n += ksnprintf(text + n, sizeof(text) - (size_t)n, "error %d\n", last_error);
	}
	if (connected) {
		n += ksnprintf(text + n, sizeof(text) - (size_t)n,
		               "ssid %s\nsecurity %s\nsignal %u\nchannel %u\n",
		               cur_ssid, cur_secure ? "WPA2-PSK" : "Open",
		               (unsigned)cur_signal, (unsigned)cur_channel);
	}
	if (hw_drv && hw_drv->status && hw_drv->status()[0]) {
		n += ksnprintf(text + n, sizeof(text) - (size_t)n, "note %s\n", hw_drv->status());
	}
	for (int i = 0; i < net_count && n < (int)sizeof(text) - 64; i++) {
		static const char *const SEC[] = { "Open", "WEP", "WPA", "WPA2" };
		const char *sec = nets[i].security ? SEC[nets[i].security & 3] : nets[i].secure ? "WPA2" : "Open";
		char esc[2 * WIFI_SSID_MAX + 1];
		escape_name(esc, sizeof(esc), nets[i].ssid);
		n += ksnprintf(text + n, sizeof(text) - (size_t)n,
		               "net %s %s %u %u\n",
		               esc, sec,
		               (unsigned)nets[i].signal, (unsigned)nets[i].channel);
	}
	if (offset >= (uint32_t)n) {
		return 0;
	}
	if (len > (size_t)n - offset) {
		len = (size_t)n - offset;
	}
	memcpy(buf, text + offset, len);
	return (long)len;
}

static long wifi_command(char *cmd);

static long wifi_write(struct device *dev, uint32_t offset, const void *buf, size_t len)
{
	(void)dev;
	(void)offset;
	char cmd[160];
	size_t copy = len < sizeof(cmd) - 1 ? len : sizeof(cmd) - 1;
	memcpy(cmd, buf, copy);
	cmd[copy] = '\0';
	while (copy > 0 && (cmd[copy - 1] == '\n' || cmd[copy - 1] == '\r' || cmd[copy - 1] == ' ')) {
		cmd[--copy] = '\0';
	}
	if (connecting) {
		return -EBUSY; /* a join is running; it says when it is done */
	}
	mutex_lock(&cmd_lock);
	long rc = wifi_command(cmd);
	mutex_unlock(&cmd_lock);
	memset(cmd, 0, sizeof(cmd)); /* it may have held a passphrase */
	return rc < 0 ? rc : (long)len;
}

static long wifi_command(char *cmd)
{
	if (connecting) {
		return -EBUSY;
	}
	if (!strcmp(cmd, "scan")) {
		last_error = 0;
		do_scan();
		return 0;
	}
	if (!strcmp(cmd, "disconnect")) {
		last_error = 0;
		do_disconnect();
		return 0;
	}
	if (!strncmp(cmd, "connect ", 8)) {
		char *p = cmd + 8;
		while (*p == ' ') p++;
		char ssid[WIFI_SSID_MAX + 1];
		size_t n = 0;
		while (*p && *p != ' ') { /* the name, with "\\ " standing for a space */
			if (*p == '\\' && p[1]) {
				p++;
			}
			if (n < WIFI_SSID_MAX) {
				ssid[n++] = *p;
			}
			p++;
		}
		ssid[n] = '\0';
		while (*p == ' ') p++;
		return do_connect(ssid, *p ? p : 0);
	}
	return -EINVAL;
}

static const struct char_device_ops wifi_ops = {
	.pread = wifi_read,
	.pwrite = wifi_write,
};
static struct device wifi_device = {
	.name = "wifi",
	.class = DEVICE_CHAR,
	.char_ops = &wifi_ops,
};

/* A virtual machine: the CPU says so, or a PCI device only virtual
 * machines have (QEMU/Bochs display, virtio, VirtualBox, VMware, Hyper-V). */
static bool in_vm(void)
{
	static const uint16_t VM_VENDORS[] = { 0x1234, 0x1af4, 0x1b36, 0x80ee, 0x15ad, 0x1414 };
	if (cpu_hypervisor()) {
		return true;
	}
	for (const struct pci_device *d = pci_next(0); d; d = pci_next(d)) {
		for (unsigned i = 0; i < sizeof(VM_VENDORS) / sizeof(VM_VENDORS[0]); i++) {
			if (d->vendor == VM_VENDORS[i]) {
				return true;
			}
		}
	}
	return false;
}

void wifi_init(void)
{
	/* Report any real PCI wireless controller (class 0x02, subclass 0x80). */
	for (const struct pci_device *d = pci_next(0); d; d = pci_next(d)) {
		if (d->class == 0x02 && d->subclass == 0x80) {
			ksnprintf(pci_note, sizeof(pci_note), "pci-%04x:%04x (no driver)",
			          (unsigned)d->vendor, (unsigned)d->device);
			no_driver = true;
			net_count = 0;
			kprintf("wifi: detected PCI wireless controller %04x:%04x at %02x:%02x.%u, no driver for it\n",
			        (unsigned)d->vendor, (unsigned)d->device,
			        (unsigned)d->bus, (unsigned)d->dev, (unsigned)d->fn);
			break;
		}
	}
	if (!no_driver && !in_vm()) {
		/* real hardware and no wireless controller: no pretend networks */
		strlcpy(pci_note, "none (no Wi-Fi adapter)", sizeof(pci_note));
		no_driver = true;
		net_count = 0;
	}
	device_register(&wifi_device);
}
