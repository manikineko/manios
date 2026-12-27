/* Intel PRO/Wireless 2200BG and 2915ABG (the "ipw2200" family).
 *
 * Scans, joins open and WPA2-PSK (CCMP) networks -- the 4-way handshake
 * and the CCMP data path are in zkt/net/wpa.c -- and carries data as
 * wlan0. Polled: a service thread empties the receive ring every few ms,
 * because on some machines (the HP nx7010) the card's interrupt never
 * arrives. Every join restarts the adapter and scans afresh.
 *
 * The adapter runs Intel's own firmware, which does the radio work
 * (scanning, joining); the host talks to it through a command ring, four
 * transmit rings and a receive ring in memory it reads by DMA, and a
 * block of registers. The firmware is not part of ManiOS (Intel's licence
 * does not allow shipping it inside a BSD-licensed image): it is read
 * from a file, `iwi-bss`, in <disk>/manios/firmware/ or /boot/firmware/.
 * Everything is brought up the first time a scan is asked for, so a
 * machine without the firmware, or with the radio switched off, only
 * ever has this driver idle.
 *
 * The register, command and ring layouts are those of OpenBSD's iwi(4)
 * driver, which this one follows; that driver is
 *
 * Copyright (c) 2004-2008
 *      Damien Bergamini <damien.bergamini@free.fr>. All rights reserved.
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE. */
#include "iwi.h"
#include <stdbool.h>
#include <stdint.h>
#include "kpage.h"
#include "heap.h"
#include "cpu.h"
#include "io.h"
#include "irq.h"
#include "kerrno.h"
#include "kprintf.h"
#include "kstring.h"
#include "mmio.h"
#include "mutex.h"
#include "net.h"
#include "pci.h"
#include "random.h"
#include "sched.h"
#include "timer.h"
#include "vfs.h"
#include "wifi.h"
#include "wpa.h"

#define CMD_RING_COUNT 16
#define TX_RING_COUNT  32 /* nothing is sent yet; 32 x 128 B is one page */
#define RX_RING_COUNT  32
#define RX_BUF_BYTES   2048
#define TX_DESC_BYTES  128
#define FW_MAX_BYTES   (384 * 1024)

/* Registers. */
#define CSR_INTR          0x0008
#define CSR_INTR_MASK     0x000c
#define CSR_INDIRECT_ADDR 0x0010
#define CSR_INDIRECT_DATA 0x0014
#define CSR_AUTOINC_ADDR  0x0018
#define CSR_AUTOINC_DATA  0x001c
#define CSR_RST           0x0020
#define CSR_CTL           0x0024
#define CSR_IO            0x0030
#define CSR_CMD_BASE      0x0200
#define CSR_CMD_SIZE      0x0204
#define CSR_TX_BASE(ac)   (0x0208 + (ac) * 8)
#define CSR_TX_SIZE(ac)   (0x020c + (ac) * 8)
#define CSR_RX_RIDX       0x02a0
#define CSR_RX_BASE       0x0500
#define CSR_CMD_WIDX      0x0f80
#define CSR_TX_WIDX(ac)   (0x0f84 + (ac) * 4)
#define CSR_RX_WIDX       0x0fa0
#define CSR_READ_INT      0x0ff4

#define INTR_RX_DONE     0x00000002u
#define INTR_CMD_DONE    0x00000800u
#define INTR_FW_INITED   0x01000000u
#define INTR_RADIO_OFF   0x04000000u
#define INTR_FATAL_ERROR 0x40000000u
#define INTR_PARITY      0x80000000u
#define INTR_TX_DONE     0x0000f000u
#define INTR_MASK                                                                                  \
	(INTR_RX_DONE | INTR_CMD_DONE | INTR_TX_DONE | INTR_FW_INITED | INTR_RADIO_OFF                 \
	 | INTR_FATAL_ERROR | INTR_PARITY)

#define RST_PRINCETON_RESET 0x00000001u
#define RST_SW_RESET        0x00000080u
#define RST_MASTER_DISABLED 0x00000100u
#define RST_STOP_MASTER     0x00000200u
#define CTL_CLOCK_READY     0x00000001u
#define CTL_ALLOW_STANDBY   0x00000002u
#define CTL_INIT            0x00000004u
#define IO_RADIO_ENABLED    0x00010000u
#define READ_INT_INIT_HOST  0x20000000u
#define CB_DEFAULT_CTL      0x8cea0000u
#define CB_MAXDATALEN       8191u

#define MEM_EEPROM_CTL 0x00300040u
#define MEM_EVENT_CTL  0x00300004u
#define EEPROM_MAC     0x21
#define EEPROM_C       (1u << 0)
#define EEPROM_S       (1u << 1)
#define EEPROM_D       (1u << 2)
#define EEPROM_Q       (1u << 4)

/* Commands and what comes back. */
#define HDR_TYPE_COMMAND 1
#define HDR_TYPE_NOTIF   3
#define HDR_TYPE_FRAME   9
#define HDR_FLAG_IRQ     0x04

#define CMD_ENABLE         2
#define CMD_SET_CONFIG     6
#define CMD_SET_MAC        11
#define CMD_SET_RTS        15
#define CMD_SET_FRAG       16
#define CMD_SET_POWER_MODE 17
#define CMD_SET_RATES      22
#define CMD_SCAN           26
#define CMD_DISABLE        33
#define CMD_SET_RANDOM     34
#define CMD_SET_TX_POWER   35

#define NOTIF_ASSOCIATION   10
#define NOTIF_AUTHENTICATION 11
#define NOTIF_SCAN_COMPLETE 13
#define NOTIF_BAD_LINK      15
#define NOTIF_BEACON        17

#define CMD_SET_ESSID       8
#define CMD_ASSOCIATE       21
#define CMD_SET_OPTIE       31
#define CMD_SET_SENSITIVITY 42
#define AUTHENTICATED       9
#define ASSOCIATED          12
#define ASSOC_ASSOCIATE     0
#define ASSOC_DISASSOCIATE  2
#define ASSOC_POLICY_RSN    (1 << 1)
#define DATA_CMD_TX         0x0b
#define DATA_FLAG_NO_WEP    (1 << 5)
#define DATA_FLAG_NEED_ACK  (1 << 7)
#define CSR_TX_RIDX(ac)     (0x0284 + (ac) * 4)
#define TX_BUF_BYTES        2048
#define RXQ_FRAMES          16
#define LLC_LEN             8

#define MODE_11A 0
#define MODE_11B 1
#define MODE_11G 2
#define CHAN_2GHZ (1 << 6)
#define SCAN_TYPE_BROADCAST 0x33

struct fw_hdr {
	uint8_t oldvermaj, oldvermin, vermaj, vermin;
	uint32_t bootsz, ucodesz, mainsz;
} __attribute__((packed));

struct hdr {
	uint8_t type, seq, flags, reserved;
} __attribute__((packed));

struct cmd_desc {
	struct hdr hdr;
	uint8_t type;
	uint8_t len;
	uint16_t reserved;
	uint8_t data[120];
} __attribute__((packed));

struct notif {
	uint32_t reserved[2];
	uint8_t type, flags;
	uint16_t len;
} __attribute__((packed));

struct rx_frame {
	uint32_t reserved1[2];
	uint8_t chan, status, rate, rssi, agc, rssi_dbm;
	uint16_t signal, noise;
	uint8_t antenna, control;
	uint8_t reserved2[2];
	uint16_t len;
} __attribute__((packed));

struct config_cmd {
	uint8_t bluetooth_coexistence, reserved1, answer_pbreq, allow_invalid_frames;
	uint8_t multicast_enabled, exclude_unicast_unencrypted, disable_unicast_decryption;
	uint8_t exclude_multicast_unencrypted, disable_multicast_decryption, antenna, reserved2;
	uint8_t bg_autodetection, reserved3, enable_multicast_filtering, bluetooth_threshold;
	uint8_t silence_threshold, allow_beacon_and_probe_resp, allow_mgt, report_noise, reserved5;
} __attribute__((packed));

struct rateset {
	uint8_t mode, nrates, type, reserved, rates[12];
} __attribute__((packed));

struct txpower {
	uint8_t nchan, mode;
	struct {
		uint8_t chan, power;
	} __attribute__((packed)) chan[37];
} __attribute__((packed));

struct scan_cmd {
	uint32_t index;
	uint8_t channels[54];
	uint8_t type[27];
	uint8_t reserved1;
	uint16_t reserved2;
	uint16_t passive, directed, broadcast, bdirected;
} __attribute__((packed));

struct associate_cmd {
	uint8_t chan, auth, type, reserved1;
	uint16_t policy;
	uint8_t plen, mode;
	uint8_t bssid[6];
	uint8_t tstamp[8];
	uint16_t capinfo, lintval, intval;
	uint8_t dst[6];
	uint32_t reserved3;
	uint16_t reserved4;
} __attribute__((packed));

struct tx_desc {
	struct hdr hdr;
	uint32_t reserved1;
	uint8_t station, reserved2[3];
	uint8_t cmd, seq;
	uint16_t len;
	uint8_t priority, flags, xflags, txkey;
	uint8_t wepkey[16];
	uint8_t rate, antenna;
	uint8_t reserved3[10];
	uint8_t wh[32];
	uint32_t iv[2];
	uint32_t nseg;
	uint32_t seg_addr[6];
	uint16_t seg_len[6];
} __attribute__((packed));

/* What a scan learned about one network, enough to join it. */
struct cand {
	char ssid[WIFI_SSID_MAX + 1];
	uint8_t bssid[6], chan, nrates, rates[12], tstamp[8];
	uint16_t cap, intval;
	int8_t dbm;
	uint8_t sec;
	bool ccmp; /* RSN with CCMP for both the group and the pairwise keys, and PSK */
};

enum { J_NONE, J_ASSOCIATING, J_EAPOL, J_RUN };

static struct mutex lock = MUTEX_INIT;

static struct {
	bool found, up, failed;
	const struct pci_device *pci;
	volatile uint8_t *regs;
	uint8_t mac[6];
	struct cmd_desc *cmd;
	uintptr_t cmd_phys;
	uint8_t *tx[4];
	uintptr_t tx_phys[4];
	uint8_t *rx_page[RX_RING_COUNT / 2]; /* a page holds two 2 KB buffers */
	uintptr_t rx_page_phys[RX_RING_COUNT / 2];
	unsigned cmd_cur, rx_cur;
	bool cmd_inflight;
	volatile uint32_t pending; /* interrupt bits seen, not yet handled */
	bool radio;
	bool scan_done, scanning;
	volatile bool busy; /* a scan, join or start-up owns the card: the network thread skips it */
	volatile unsigned n_irq; /* interrupts that were the card's */
	bool service_started;
	struct wifi_bss *out;
	int nout, max;
	char note[96];
	char diag[200];
	unsigned n_frames, n_mgmt, n_notif, n_badlen, notif_seen;
	uint8_t first_hdr_types[6];
	unsigned nhdr;
	struct cand cand[WIFI_MAX_NETS];
	/* joining */
	int jstate;
	bool authed, auth_seen, assoc_done, keyed, rsn;
	bool need_restart; /* a join failed after it was sent: the firmware may be half-joined */
	uint16_t assoc_status, assoc_id;
	char jlog[48]; /* the join's notices, "type.state ..." */
	unsigned jlog_len;
	struct cand cur;
	struct wpa wpa;
	uint16_t txseq;
	unsigned tx_cur;
	uint8_t *tx_page[TX_RING_COUNT / 2];
	uintptr_t tx_page_phys[TX_RING_COUNT / 2];
	struct netif ifc;
	bool ifc_registered;
	struct {
		uint16_t len;
		uint8_t data[ETH_FRAME_MAX + 8];
	} rxq[RXQ_FRAMES];
	unsigned rxq_head, rxq_tail;
	unsigned n_dataframes, n_eapol, n_eapol_bad, n_eapol_tx, n_dec_fail, n_tx;
} sc;

/* --- registers ------------------------------------------------------ */

static uint32_t csr_r(uint32_t reg)
{
	return *(volatile uint32_t *)(sc.regs + reg);
}

static void csr_w(uint32_t reg, uint32_t v)
{
	*(volatile uint32_t *)(sc.regs + reg) = v;
}

static void mem_w4(uint32_t addr, uint32_t v)
{
	csr_w(CSR_INDIRECT_ADDR, addr);
	csr_w(CSR_INDIRECT_DATA, v);
}

static void mem_w2(uint32_t addr, uint16_t v)
{
	csr_w(CSR_INDIRECT_ADDR, addr);
	*(volatile uint16_t *)(sc.regs + CSR_INDIRECT_DATA) = v;
}

static void mem_w1(uint32_t addr, uint8_t v)
{
	csr_w(CSR_INDIRECT_ADDR, addr);
	*(volatile uint8_t *)(sc.regs + CSR_INDIRECT_DATA) = v;
}

static uint32_t mem_r4(uint32_t addr)
{
	csr_w(CSR_INDIRECT_ADDR, addr);
	return csr_r(CSR_INDIRECT_DATA);
}

static uint8_t mem_r1(uint32_t addr)
{
	csr_w(CSR_INDIRECT_ADDR, addr);
	return *(volatile uint8_t *)(sc.regs + CSR_INDIRECT_DATA);
}

/* About a microsecond each: a read of an unused port. */
static void udelay(unsigned us)
{
	while (us--) {
		io_wait();
	}
}

/* The timer ticks at 100 Hz: timer_sleep_ms(1) sleeps 10-20 ms. Waits
 * are therefore deadlines on the uptime clock, never counts of sleeps
 * (a "3000 x 1 ms" loop was 45 s on the HP and froze Settings). */
static uint64_t ms_from_now(unsigned ms)
{
	return timer_uptime_ms() + ms;
}

static bool past(uint64_t deadline)
{
	return timer_uptime_ms() >= deadline;
}

static void set_note(const char *s)
{
	ksnprintf(sc.note, sizeof(sc.note), "%s", s);
}

/* --- interrupt ------------------------------------------------------- */

static void iwi_irq(void)
{
	if (!sc.regs) {
		return;
	}
	uint32_t r = csr_r(CSR_INTR);
	if (r == 0 || r == 0xffffffffu) {
		return;
	}
	csr_w(CSR_INTR, r);
	sc.pending |= r;
	sc.n_irq++;
	if ((r & (INTR_RX_DONE | INTR_FATAL_ERROR)) && sc.ifc_registered) {
		netif_notify();
	}
}

/* --- the EEPROM ------------------------------------------------------ */

static void eeprom_ctl(uint32_t v)
{
	mem_w4(MEM_EEPROM_CTL, v);
	udelay(1);
}

static uint16_t eeprom_word(uint8_t addr)
{
	eeprom_ctl(0);
	eeprom_ctl(EEPROM_S);
	eeprom_ctl(EEPROM_S | EEPROM_C);
	eeprom_ctl(EEPROM_S);
	eeprom_ctl(EEPROM_S | EEPROM_D); /* start bit */
	eeprom_ctl(EEPROM_S | EEPROM_D | EEPROM_C);
	eeprom_ctl(EEPROM_S | EEPROM_D); /* READ opcode (10) */
	eeprom_ctl(EEPROM_S | EEPROM_D | EEPROM_C);
	eeprom_ctl(EEPROM_S);
	eeprom_ctl(EEPROM_S | EEPROM_C);
	for (int n = 7; n >= 0; n--) {
		uint32_t d = (uint32_t)((addr >> n) & 1) << 2;
		eeprom_ctl(EEPROM_S | d);
		eeprom_ctl(EEPROM_S | d | EEPROM_C);
	}
	eeprom_ctl(EEPROM_S);
	uint16_t val = 0;
	for (int n = 15; n >= 0; n--) {
		eeprom_ctl(EEPROM_S | EEPROM_C);
		eeprom_ctl(EEPROM_S);
		uint32_t t = mem_r4(MEM_EEPROM_CTL);
		val |= (uint16_t)(((t & EEPROM_Q) >> 4) << n);
	}
	eeprom_ctl(0);
	eeprom_ctl(EEPROM_S);
	eeprom_ctl(0);
	eeprom_ctl(EEPROM_C);
	return val;
}

/* --- reset and firmware ---------------------------------------------- */

static void stop_master(void)
{
	csr_w(CSR_INTR_MASK, 0);
	csr_w(CSR_RST, RST_STOP_MASTER);
	for (int i = 0; i < 5; i++) {
		if (csr_r(CSR_RST) & RST_MASTER_DISABLED) {
			break;
		}
		udelay(10);
	}
	csr_w(CSR_RST, csr_r(CSR_RST) | RST_PRINCETON_RESET);
}

static int reset_adapter(void)
{
	stop_master();
	csr_w(CSR_CTL, csr_r(CSR_CTL) | CTL_INIT);
	csr_w(CSR_READ_INT, READ_INT_INIT_HOST);
	int i;
	for (i = 0; i < 1000; i++) {
		if (csr_r(CSR_CTL) & CTL_CLOCK_READY) {
			break;
		}
		udelay(200);
	}
	if (i == 1000) {
		set_note("no clock after reset");
		return -ETIMEDOUT;
	}
	csr_w(CSR_RST, csr_r(CSR_RST) | RST_SW_RESET);
	udelay(10);
	csr_w(CSR_CTL, csr_r(CSR_CTL) | CTL_INIT);
	csr_w(CSR_AUTOINC_ADDR, 0);
	for (i = 0; i < 0xc000; i++) {
		csr_w(CSR_AUTOINC_DATA, 0);
	}
	return 0;
}

static int load_ucode(const uint8_t *data, uint32_t size)
{
	csr_w(CSR_RST, csr_r(CSR_RST) | RST_STOP_MASTER);
	int i;
	for (i = 0; i < 5; i++) {
		if (csr_r(CSR_RST) & RST_MASTER_DISABLED) {
			break;
		}
		udelay(10);
	}
	if (i == 5) {
		set_note("ucode: master did not stop");
		return -ETIMEDOUT;
	}
	mem_w4(0x3000e0, 0x80000000u);
	udelay(5000);
	csr_w(CSR_RST, csr_r(CSR_RST) & ~RST_PRINCETON_RESET);
	udelay(5000);
	mem_w4(0x3000e0, 0);
	udelay(1000);
	mem_w4(MEM_EVENT_CTL, 1);
	udelay(1000);
	mem_w4(MEM_EVENT_CTL, 0);
	udelay(1000);
	mem_w1(0x200000, 0x00);
	mem_w1(0x200000, 0x40);
	udelay(1000);
	/* the adapter wants the address set for every word */
	for (uint32_t off = 0; off < size; off += 2) {
		uint16_t w = (uint16_t)(data[off] | (off + 1 < size ? data[off + 1] << 8 : 0));
		mem_w2(0x200010, w);
	}
	mem_w1(0x200000, 0x00);
	mem_w1(0x200000, 0x80);
	for (i = 0; i < 100; i++) {
		if (mem_r1(0x200000) & 1) {
			break;
		}
		udelay(100);
	}
	if (i == 100) {
		set_note("microcode did not start");
		return -ETIMEDOUT;
	}
	for (i = 0; i < 7; i++) {
		(void)mem_r4(0x200004); /* read the answer or the firmware won't initialize */
	}
	mem_w1(0x200000, 0x00);
	return 0;
}

static uint32_t le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Waits for interrupt bits, up to `ms`; returns whether `bits` came. */
static bool wait_bits(uint32_t bits, unsigned ms)
{
	for (uint64_t end = ms_from_now(ms); !past(end);) {
		uint32_t r = csr_r(CSR_INTR);
		if (r && r != 0xffffffffu) { /* polled too, in case the line is not ours */
			csr_w(CSR_INTR, r);
			sc.pending |= r;
		}
		if (sc.pending & bits) {
			return true;
		}
		timer_sleep_ms(1);
	}
	return (sc.pending & bits) != 0;
}

#define FW_CHUNK    4096u /* one page of DMA memory per command block */
#define FW_CHUNKS   128

/* The command blocks that make the adapter read a firmware part by DMA.
 * The part is copied page by page into DMA pages (a block per page), as
 * the machine may have no 100 KB of contiguous memory below 16 MiB. */
static int load_firmware(const uint8_t *part, uint32_t size)
{
	void *pages[FW_CHUNKS];
	unsigned npages = 0;
	int rc = 0;
	const uint8_t *p = part, *end = part + size;

	mem_w4(0x3000a0, 0x27000);
	csr_w(CSR_AUTOINC_ADDR, 0x27000);
	while (p + 8 <= end && !rc) {
		uint32_t dst = le32(p);
		uint32_t len = le32(p + 4);
		p += 8;
		if (len > (uint32_t)(end - p)) {
			set_note("firmware file is damaged");
			rc = -EINVAL;
			break;
		}
		while (len > 0) {
			uint32_t mlen = len < FW_CHUNK ? len : FW_CHUNK;
			uintptr_t phys;
			if (npages == FW_CHUNKS || !(pages[npages] = kpage_alloc(&phys))) {
				set_note("no DMA memory for the firmware");
				rc = -ENOMEM;
				break;
			}
			memcpy(pages[npages], p, mlen);
			npages++;
			uint32_t src = (uint32_t)phys;
			uint32_t ctl = CB_DEFAULT_CTL | mlen;
			csr_w(CSR_AUTOINC_DATA, ctl);
			csr_w(CSR_AUTOINC_DATA, src);
			csr_w(CSR_AUTOINC_DATA, dst);
			csr_w(CSR_AUTOINC_DATA, ctl ^ src ^ dst);
			p += mlen;
			dst += mlen;
			len -= mlen;
		}
	}
	if (rc == 0) {
		uint32_t sentinel = csr_r(CSR_AUTOINC_ADDR);
		csr_w(CSR_AUTOINC_DATA, 0);
		csr_w(CSR_RST, csr_r(CSR_RST) & ~(RST_MASTER_DISABLED | RST_STOP_MASTER));
		mem_w4(0x3000a4, 0x540100);
		int i;
		for (i = 0; i < 400; i++) {
			if (mem_r4(0x3000d0) >= sentinel) {
				break;
			}
			udelay(100);
		}
		if (i == 400) {
			set_note("firmware blocks were not processed");
			rc = -ETIMEDOUT;
		}
	}
	if (rc == 0) {
		mem_w4(0x3000a4, 0x540c00);
		sc.pending = 0;
		csr_w(CSR_INTR_MASK, INTR_MASK);
		csr_w(CSR_RST, 0);
		csr_w(CSR_CTL, csr_r(CSR_CTL) | CTL_ALLOW_STANDBY);
		bool ok = wait_bits(INTR_FW_INITED | INTR_FATAL_ERROR, 1000);
		if (!ok || (sc.pending & INTR_FATAL_ERROR)) {
			set_note("firmware did not initialize");
			rc = -ETIMEDOUT;
		}
	}
	while (npages) {
		kpage_free(pages[--npages]);
	}
	return rc;
}

/* --- reading the firmware file --------------------------------------- */

static int read_file(const char *path, uint8_t *buf, size_t max)
{
	struct file *f;
	if (vfs_open(path, OREAD, &f) != 0) {
		return -ENOENT;
	}
	size_t got = 0;
	for (;;) {
		long n = vfs_read(f, buf + got, max - got);
		if (n <= 0) {
			break;
		}
		got += (size_t)n;
		if (got == max) {
			vfs_close(f);
			return -E2BIG;
		}
	}
	vfs_close(f);
	return (int)got;
}

/* The firmware lives in <disk>/manios/firmware/ (a package puts it there)
 * or /boot/firmware/. An 8.3 name is tried too, for disks (FAT, ISO 9660
 * without Rock Ridge) that cannot hold "iwi-bss". */
static int find_firmware(uint8_t *buf, size_t max)
{
	static const char *const names[] = { "iwi-bss", "iwibss.fw", "IWIBSS.FW" };
	static const char *const dirs[] = { "manios/firmware", "MANIOS/FIRMWARE" };
	char path[96];
	int n;
	for (unsigned i = 0; i < 3; i++) {
		ksnprintf(path, sizeof(path), "/boot/firmware/%s", names[i]);
		n = read_file(path, buf, max);
		if (n > 0) {
			return n;
		}
	}
	struct file *dir;
	if (vfs_open("/n", OREAD, &dir) != 0) {
		return -ENOENT;
	}
	struct dirent e;
	while (vfs_readdir(dir, &e) == 1) {
		for (unsigned d = 0; d < 2; d++) {
			for (unsigned i = 0; i < 3; i++) {
				ksnprintf(path, sizeof(path), "/n/%s/%s/%s", e.name, dirs[d], names[i]);
				n = read_file(path, buf, max);
				if (n > 0) {
					vfs_close(dir);
					return n;
				}
			}
		}
	}
	vfs_close(dir);
	return -ENOENT;
}

/* --- the command ring -------------------------------------------------- */

#define CSR_CMD_RIDX 0x0280

/* A command is finished when the card says so (the interrupt) or has read
 * past it (its read index): either is enough, so one lost interrupt can
 * not leave the driver waiting for ever. */
static bool cmd_finished(void)
{
	return !sc.cmd_inflight || (csr_r(CSR_CMD_RIDX) % CMD_RING_COUNT) == sc.cmd_cur;
}

static void service_pending(void)
{
	uint32_t flags = cpu_irq_save(); /* the interrupt handler ORs into `pending` too */
	uint32_t r = csr_r(CSR_INTR);
	if (r && r != 0xffffffffu) {
		csr_w(CSR_INTR, r);
		sc.pending |= r;
	}
	bool done = (sc.pending & INTR_CMD_DONE) != 0;
	sc.pending &= ~(INTR_CMD_DONE | INTR_TX_DONE);
	cpu_irq_restore(flags);
	if (done || cmd_finished()) {
		sc.cmd_inflight = false;
	}
}

static int send_cmd(uint8_t type, const void *data, uint8_t len, bool wait)
{
	/* one command at a time: the previous one must be done */
	for (uint64_t end = ms_from_now(2000); sc.cmd_inflight && !past(end);) {
		service_pending();
		if (sc.cmd_inflight) {
			timer_sleep_ms(1);
		}
	}
	struct cmd_desc *d = &sc.cmd[sc.cmd_cur];
	memset(d, 0, sizeof(*d));
	d->hdr.type = HDR_TYPE_COMMAND;
	d->hdr.flags = HDR_FLAG_IRQ;
	d->type = type;
	d->len = len;
	if (len) {
		memcpy(d->data, data, len);
	}
	sc.cmd_cur = (sc.cmd_cur + 1) % CMD_RING_COUNT;
	sc.cmd_inflight = true;
	csr_w(CSR_CMD_WIDX, sc.cmd_cur);
	if (!wait) {
		return 0;
	}
	for (uint64_t end = ms_from_now(3000); !past(end);) {
		service_pending();
		if (!sc.cmd_inflight) {
			return 0;
		}
		if (sc.pending & INTR_FATAL_ERROR) {
			break;
		}
		timer_sleep_ms(1);
	}
	ksnprintf(sc.note, sizeof(sc.note), "command %u was not answered (intr %x, ridx %u/%u)", type,
	          (unsigned)sc.pending, (unsigned)csr_r(CSR_CMD_RIDX), sc.cmd_cur);
	kprintf("iwi: %s\n", sc.note);
	sc.cmd_inflight = false;
	return -ETIMEDOUT;
}

/* --- configuration ---------------------------------------------------- */

static int configure(void)
{
	int rc;
	struct config_cmd cfg;
	memset(&cfg, 0, sizeof(cfg));
	cfg.multicast_enabled = 1;
	cfg.silence_threshold = 30;
	cfg.report_noise = 1;
	if ((rc = send_cmd(CMD_SET_MAC, sc.mac, 6, true)) != 0) {
		return rc;
	}
	if ((rc = send_cmd(CMD_SET_CONFIG, &cfg, sizeof(cfg), true)) != 0) {
		return rc;
	}
	uint32_t v = 0; /* CAM: always awake */
	if ((rc = send_cmd(CMD_SET_POWER_MODE, &v, 4, true)) != 0) {
		return rc;
	}
	v = 2347;
	if ((rc = send_cmd(CMD_SET_RTS, &v, 4, true)) != 0) {
		return rc;
	}
	v = 2346;
	if ((rc = send_cmd(CMD_SET_FRAG, &v, 4, true)) != 0) {
		return rc;
	}
	struct txpower tp;
	memset(&tp, 0, sizeof(tp));
	for (int ch = 1; ch <= 14; ch++) {
		tp.chan[ch - 1].chan = (uint8_t)ch;
		tp.chan[ch - 1].power = 20;
	}
	tp.nchan = 14;
	tp.mode = MODE_11G;
	if ((rc = send_cmd(CMD_SET_TX_POWER, &tp, sizeof(tp), true)) != 0) {
		return rc;
	}
	tp.mode = MODE_11B;
	if ((rc = send_cmd(CMD_SET_TX_POWER, &tp, sizeof(tp), true)) != 0) {
		return rc;
	}
	static const uint8_t g_rates[12] = { 2, 4, 11, 22, 12, 18, 24, 36, 48, 72, 96, 108 };
	struct rateset rs;
	memset(&rs, 0, sizeof(rs));
	rs.mode = MODE_11G;
	rs.type = 1; /* supported */
	rs.nrates = 12;
	memcpy(rs.rates, g_rates, 12);
	if ((rc = send_cmd(CMD_SET_RATES, &rs, sizeof(rs), true)) != 0) {
		return rc;
	}
	memset(&rs, 0, sizeof(rs));
	rs.mode = MODE_11A;
	rs.type = 1;
	if ((rc = send_cmd(CMD_SET_RATES, &rs, sizeof(rs), true)) != 0) {
		return rc;
	}
	uint32_t seed;
	random_bytes(&seed, sizeof(seed));
	if ((rc = send_cmd(CMD_SET_RANDOM, &seed, 4, true)) != 0) {
		return rc;
	}
	return send_cmd(CMD_ENABLE, 0, 0, true);
}

/* --- bringing it up ---------------------------------------------------- */

static int bring_up(void)
{
	int rc;
	if ((rc = reset_adapter()) != 0) {
		return rc;
	}
	sc.mac[0] = 0;
	for (int i = 0; i < 3; i++) {
		uint16_t w = eeprom_word((uint8_t)(EEPROM_MAC + i));
		sc.mac[i * 2] = (uint8_t)(w & 0xff);
		sc.mac[i * 2 + 1] = (uint8_t)(w >> 8);
	}

	uint8_t *file = kmalloc(FW_MAX_BYTES);
	if (!file) {
		set_note("no memory for the firmware file");
		return -ENOMEM;
	}
	int n = find_firmware(file, FW_MAX_BYTES);
	if (n < (int)sizeof(struct fw_hdr)) {
		kfree(file);
		set_note("no firmware: put iwibss.fw in manios/firmware/");
		return -ENOENT;
	}
	const struct fw_hdr *h = (const struct fw_hdr *)file;
	uint32_t bootsz = h->bootsz, ucodesz = h->ucodesz, mainsz = h->mainsz;
	if (h->vermaj < 3 || !bootsz || !ucodesz || !mainsz
	    || (uint64_t)sizeof(*h) + bootsz + ucodesz + mainsz > (uint64_t)n) {
		kfree(file);
		set_note("the firmware file is not usable");
		return -EINVAL;
	}
	const uint8_t *boot = file + sizeof(*h);
	const uint8_t *ucode = boot + bootsz;
	const uint8_t *fwmain = ucode + ucodesz;

	/* The rings, whose addresses the adapter is told after its microcode runs.
	 * Allocated once: a restart after a crash reuses them. */
	if (!sc.cmd) {
		sc.cmd = kpage_alloc(&sc.cmd_phys); /* 16 x 128 B: half a page */
		/* Nothing is sent yet, so the four transmit rings share one block. */
		sc.tx[0] = kpage_alloc(&sc.tx_phys[0]); /* TX_RING_COUNT descriptors of 128 B: one page */
		for (int ac = 1; ac < 4; ac++) {
			sc.tx[ac] = sc.tx[0];
			sc.tx_phys[ac] = sc.tx_phys[0];
		}
		int rx_got = 0;
		for (int i = 0; i < RX_RING_COUNT / 2; i++) {
			sc.rx_page[i] = kpage_alloc(&sc.rx_page_phys[i]);
			rx_got += sc.rx_page[i] != 0;
		}
		int tx_got = 0;
		for (int i = 0; i < TX_RING_COUNT / 2; i++) {
			sc.tx_page[i] = kpage_alloc(&sc.tx_page_phys[i]);
			tx_got += sc.tx_page[i] != 0;
		}
		if (!sc.cmd || !sc.tx[0] || rx_got != RX_RING_COUNT / 2 || tx_got != TX_RING_COUNT / 2) {
			ksnprintf(sc.diag, sizeof(sc.diag), "alloc: cmd=%d tx=%d rx pages=%d of %d", sc.cmd != 0,
			          sc.tx[0] != 0, rx_got, RX_RING_COUNT / 2);
			kfree(file);
			set_note("no memory for the rings");
			return -ENOMEM;
		}

	}
	sc.cmd_cur = sc.rx_cur = sc.tx_cur = 0;
	sc.cmd_inflight = false;
	sc.jstate = J_NONE;
	sc.keyed = false;
	sc.rxq_head = sc.rxq_tail = 0;
	sc.pending = 0;

	if ((rc = load_firmware(boot, bootsz)) != 0 || (rc = load_ucode(ucode, ucodesz)) != 0) {
		kfree(file);
		return rc;
	}
	stop_master();
	csr_w(CSR_CMD_BASE, (uint32_t)sc.cmd_phys);
	csr_w(CSR_CMD_SIZE, CMD_RING_COUNT);
	csr_w(CSR_CMD_WIDX, 0);
	for (int ac = 0; ac < 4; ac++) {
		csr_w(CSR_TX_BASE(ac), (uint32_t)sc.tx_phys[ac]);
		csr_w(CSR_TX_SIZE(ac), TX_RING_COUNT);
		csr_w(CSR_TX_WIDX(ac), 0);
	}
	for (int i = 0; i < RX_RING_COUNT; i++) {
		csr_w(CSR_RX_BASE + (uint32_t)i * 4,
		      (uint32_t)sc.rx_page_phys[i / 2] + (uint32_t)(i % 2) * RX_BUF_BYTES);
	}
	csr_w(CSR_RX_WIDX, RX_RING_COUNT - 1);
	rc = load_firmware(fwmain, mainsz);
	kfree(file);
	if (rc != 0) {
		return rc;
	}
	if ((rc = configure()) != 0) {
		return rc;
	}
	sc.radio = (csr_r(CSR_IO) & IO_RADIO_ENABLED) != 0;
	return 0;
}

static int iwi_transmit(struct netif *ifc, const uint8_t *frame, size_t len);
static void iwi_poll(struct netif *ifc);
static void iwi_service(void *unused);

/* The card's firmware stopped (its fatal-error flag): drop the connection;
 * the next scan or connect starts the adapter again. */
static void note_crash(void)
{
	sc.up = false;
	sc.jstate = J_NONE;
	sc.keyed = false;
	sc.ifc.ip = sc.ifc.gateway = sc.ifc.netmask = 0;
	csr_w(CSR_INTR_MASK, 0);
	set_note("the adapter's firmware stopped; it restarts at the next scan");
	kprintf("iwi: the firmware reported a fatal error (up %lu s, %u interrupts)\n",
	        (unsigned long)(timer_uptime_ms() / 1000), sc.n_irq);
}

static int ensure_up(void)
{
	mutex_lock(&lock);
	if (sc.up) {
		service_pending(); /* reads the card's flags: a crash may not have raised an interrupt */
	}
	if (sc.up && (sc.pending & INTR_FATAL_ERROR)) {
		note_crash();
	}
	if (sc.up) {
		mutex_unlock(&lock);
		return 0;
	}
	if (sc.failed) {
		mutex_unlock(&lock);
		return -EIO;
	}
	kprintf("iwi: bringing up the adapter (%02x:%02x.%u)\n", sc.pci->bus, sc.pci->dev, sc.pci->fn);
	sc.busy = true;
	int rc = bring_up();
	sc.busy = false;
	if (rc != 0) {
		sc.failed = true;
		kprintf("iwi: %s\n", sc.note);
		csr_w(CSR_INTR_MASK, 0);
		mutex_unlock(&lock);
		return rc;
	}
	sc.up = true;
	sc.need_restart = false;
	set_note(sc.radio ? "" : "radio is off (the wireless switch?)");
	kprintf("iwi: up, %02x:%02x:%02x:%02x:%02x:%02x%s\n", sc.mac[0], sc.mac[1], sc.mac[2], sc.mac[3],
	        sc.mac[4], sc.mac[5], sc.radio ? "" : ", radio off");
	if (!sc.ifc_registered) { /* the network thread reads the card's ring whenever it signals */
		memcpy(sc.ifc.name, "wlan0", 6);
		memcpy(sc.ifc.mac, sc.mac, 6);
		sc.ifc.transmit = iwi_transmit;
		sc.ifc.poll = iwi_poll;
		netif_register(&sc.ifc);
		sc.ifc_registered = true;
	}
	if (!sc.service_started) {
		sc.service_started = thread_create("iwi", iwi_service, 0) != 0;
	}
	mutex_unlock(&lock);
	return 0;
}

/* --- scanning ------------------------------------------------------------ */

static bool rsn_ccmp_psk(const uint8_t *v, unsigned l)
{
	static const uint8_t OUI[3] = { 0x00, 0x0f, 0xac };
	if (l < 2 + 4 + 2 + 4 + 2 + 4 || v[0] != 1 || memcmp(v + 2, OUI, 3) != 0 || v[5] != 4) {
		return false; /* the group cipher must be CCMP */
	}
	unsigned p = 6, n = (unsigned)(v[p] | v[p + 1] << 8);
	bool pair = false, akm = false;
	p += 2;
	for (unsigned i = 0; i < n && p + 4 <= l; i++, p += 4) {
		pair |= !memcmp(v + p, OUI, 3) && v[p + 3] == 4;
	}
	if (p + 2 > l) {
		return false;
	}
	n = (unsigned)(v[p] | v[p + 1] << 8);
	p += 2;
	for (unsigned i = 0; i < n && p + 4 <= l; i++, p += 4) {
		akm |= !memcmp(v + p, OUI, 3) && v[p + 3] == 2;
	}
	return pair && akm;
}

static void note_bss(const uint8_t *f, unsigned len, int dbm)
{
	if (len < 36) {
		return;
	}
	unsigned fc = (unsigned)f[0] | (unsigned)f[1] << 8;
	unsigned type = (fc >> 2) & 3, subtype = (fc >> 4) & 15;
	sc.n_frames++;
	if (type != 0 || (subtype != 8 && subtype != 5)) { /* beacon or probe response */
		return;
	}
	sc.n_mgmt++;
	unsigned cap = (unsigned)f[34] | (unsigned)f[35] << 8;
	struct cand c;
	memset(&c, 0, sizeof(c));
	int sec = (cap & 0x10) ? 1 : 0; /* privacy bit: WEP, unless an RSN/WPA IE says more */
	unsigned ext = 0;
	uint8_t extr[4];
	for (unsigned p = 36; p + 2 <= len;) {
		unsigned id = f[p], l = f[p + 1];
		if (p + 2 + l > len) {
			break;
		}
		const uint8_t *v = f + p + 2;
		if (id == 0 && l <= WIFI_SSID_MAX) {
			memcpy(c.ssid, v, l);
			c.ssid[l] = '\0';
		} else if (id == 1) {
			c.nrates = (uint8_t)(l < 12 ? l : 12);
			memcpy(c.rates, v, c.nrates);
		} else if (id == 50) {
			ext = l < 4 ? l : 4;
			memcpy(extr, v, ext);
		} else if (id == 3 && l == 1) {
			c.chan = v[0];
		} else if (id == 48) {
			sec = 3;
			c.ccmp = rsn_ccmp_psk(v, l);
		} else if (id == 221 && l >= 4 && v[0] == 0x00 && v[1] == 0x50 && v[2] == 0xf2 && v[3] == 1
		           && sec < 2) {
			sec = 2;
		}
		p += 2 + l;
	}
	for (unsigned i = 0; i < ext && c.nrates < 12; i++) {
		c.rates[c.nrates++] = extr[i];
	}
	if (!c.ssid[0]) {
		return; /* hidden */
	}
	for (char *q = c.ssid; *q; q++) {
		if ((unsigned char)*q < ' ' || (unsigned char)*q > '~') {
			*q = '?';
		}
	}
	memcpy(c.bssid, f + 16, 6);
	memcpy(c.tstamp, f + 24, 8);
	c.intval = (uint16_t)(f[32] | f[33] << 8);
	c.cap = (uint16_t)cap;
	c.dbm = (int8_t)dbm;
	c.sec = (uint8_t)sec;
	int pct = 2 * (dbm + 100);
	pct = pct < 1 ? 1 : pct > 100 ? 100 : pct;
	for (int i = 0; i < sc.nout; i++) {
		if (!strcmp(sc.out[i].ssid, c.ssid)) {
			if (pct > sc.out[i].signal) {
				sc.out[i].signal = (uint8_t)pct;
				sc.out[i].channel = c.chan;
				sc.cand[i] = c;
			}
			return;
		}
	}
	if (sc.nout < sc.max && sc.nout < WIFI_MAX_NETS) {
		struct wifi_bss *b = &sc.out[sc.nout];
		memcpy(b->ssid, c.ssid, sizeof(b->ssid));
		b->secure = sec != 0;
		b->security = (uint8_t)sec;
		b->signal = (uint8_t)pct;
		b->channel = c.chan;
		sc.cand[sc.nout++] = c;
	}
}

/* --- sending ---------------------------------------------------------------- */

/* One 802.11 data frame: `body` is what follows the header (LLC and up, or
 * already encrypted). Caller holds `lock`. */
static int tx_raw(const uint8_t *wh, const uint8_t *body, size_t blen)
{
	unsigned ridx = csr_r(CSR_TX_RIDX(0)) % TX_RING_COUNT;
	unsigned queued = (sc.tx_cur + TX_RING_COUNT - ridx) % TX_RING_COUNT;
	if (queued >= TX_RING_COUNT - 2 || blen + 24 > TX_BUF_BYTES) {
		return -ENOMEM;
	}
	unsigned i = sc.tx_cur;
	uint8_t *buf = sc.tx_page[i / 2] + (size_t)(i % 2) * TX_BUF_BYTES;
	uintptr_t phys = sc.tx_page_phys[i / 2] + (size_t)(i % 2) * TX_BUF_BYTES;
	memcpy(buf, body, blen);
	struct tx_desc *d = (struct tx_desc *)(sc.tx[0] + (size_t)i * TX_DESC_BYTES);
	memset(d, 0, sizeof(*d));
	d->hdr.type = 0; /* data */
	d->hdr.flags = HDR_FLAG_IRQ;
	d->cmd = DATA_CMD_TX;
	d->len = (uint16_t)blen;
	d->flags = DATA_FLAG_NO_WEP | ((wh[4] & 1) ? 0 : DATA_FLAG_NEED_ACK);
	memcpy(d->wh, wh, 24);
	d->nseg = 1;
	d->seg_addr[0] = (uint32_t)phys;
	d->seg_len[0] = (uint16_t)blen;
	sc.tx_cur = (i + 1) % TX_RING_COUNT;
	csr_w(CSR_TX_WIDX(0), sc.tx_cur);
	return 0;
}

/* An Ethernet-shaped payload (ethertype + data) to `da`, as 802.11 to the access point. */
static int tx_data(const uint8_t *da, uint16_t ethertype, const uint8_t *payload, size_t plen,
                   bool protect)
{
	static uint8_t body[TX_BUF_BYTES], enc[TX_BUF_BYTES];
	uint8_t wh[24];
	if (plen + LLC_LEN + 16 > sizeof(body)) {
		return -E2BIG;
	}
	memset(wh, 0, sizeof(wh));
	wh[0] = 0x08; /* data */
	wh[1] = (uint8_t)(0x01 | (protect ? 0x40 : 0)); /* to the AP, protected */
	memcpy(wh + 4, sc.cur.bssid, 6);
	memcpy(wh + 10, sc.mac, 6);
	memcpy(wh + 16, da, 6);
	sc.txseq = (uint16_t)((sc.txseq + 1) & 0xfff);
	wh[22] = (uint8_t)(sc.txseq << 4);
	wh[23] = (uint8_t)(sc.txseq >> 4);
	static const uint8_t llc[6] = { 0xaa, 0xaa, 0x03, 0, 0, 0 };
	memcpy(body, llc, 6);
	put_be16(body + 6, ethertype);
	memcpy(body + LLC_LEN, payload, plen);
	if (protect) {
		size_t n = ccmp_encrypt(&sc.wpa, wh, 24, body, plen + LLC_LEN, enc);
		return tx_raw(wh, enc, n);
	}
	return tx_raw(wh, body, plen + LLC_LEN);
}

static int iwi_transmit(struct netif *ifc, const uint8_t *frame, size_t len)
{
	(void)ifc;
	if (len < ETH_HEADER || sc.jstate != J_RUN) {
		return -ENETUNREACH;
	}
	mutex_lock(&lock);
	int rc = tx_data(frame, get_be16(frame + 12), frame + ETH_HEADER, len - ETH_HEADER, sc.keyed);
	mutex_unlock(&lock);
	return rc;
}

/* --- receiving -------------------------------------------------------------- */

static void rx_enqueue(const uint8_t *da, const uint8_t *sa, uint16_t ethertype, const uint8_t *p,
                       size_t plen)
{
	unsigned next = (sc.rxq_head + 1) % RXQ_FRAMES;
	if (next == sc.rxq_tail || plen + ETH_HEADER > sizeof(sc.rxq[0].data)) {
		sc.ifc.rx_dropped++;
		return;
	}
	uint8_t *d = sc.rxq[sc.rxq_head].data;
	memcpy(d, da, 6);
	memcpy(d + 6, sa, 6);
	put_be16(d + 12, ethertype);
	memcpy(d + ETH_HEADER, p, plen);
	sc.rxq[sc.rxq_head].len = (uint16_t)(plen + ETH_HEADER);
	sc.rxq_head = next;
}

static void rx_data(const uint8_t *f, unsigned len)
{
	static uint8_t plain[2048];
	unsigned qos = (f[0] >> 4) & 8;
	unsigned hdrlen = 24 + (qos ? 2 : 0);
	if (len < hdrlen + LLC_LEN || !(f[1] & 2) || (f[1] & 1) || memcmp(f + 10, sc.cur.bssid, 6) != 0) {
		return;
	}
	if (((f[0] >> 4) & 7) != 0) { /* only plain data and QoS data carry payload */
		return;
	}
	sc.n_dataframes++;
	const uint8_t *body = f + hdrlen;
	unsigned blen = len - hdrlen;
	if (f[1] & 0x40) {
		if (!sc.keyed) {
			return;
		}
		int n = ccmp_decrypt(&sc.wpa, f, hdrlen, body, blen, plain);
		if (n < (int)LLC_LEN) {
			sc.n_dec_fail++;
			return;
		}
		body = plain;
		blen = (unsigned)n;
	}
	static const uint8_t llc[6] = { 0xaa, 0xaa, 0x03, 0, 0, 0 };
	if (blen < LLC_LEN || memcmp(body, llc, 6) != 0) {
		return;
	}
	uint16_t et = get_be16(body + 6);
	const uint8_t *pl = body + LLC_LEN;
	unsigned plen = blen - LLC_LEN;
	if (et == 0x888e) { /* EAPOL: the WPA2 handshake */
		sc.n_eapol++;
		if (!sc.rsn || sc.jstate < J_ASSOCIATING) {
			return;
		}
		static uint8_t reply[200];
		size_t rl = 0;
		bool was_keyed = sc.keyed;
		unsigned ev = wpa_eapol(&sc.wpa, pl, plen, reply, &rl);
		sc.n_eapol_bad += (ev & WPA_EV_BAD) != 0;
		if (rl) {
			/* messages 2 and 4 go out in the clear (the key is not in
			 * use yet); a later group-key reply is encrypted */
			int trc = tx_data(sc.cur.bssid, 0x888e, reply, rl, was_keyed);
			sc.n_eapol_tx += trc == 0;
		}
		if (ev & WPA_EV_PTK) {
			sc.keyed = true;
		}
		if (sc.keyed && sc.wpa.have_gtk && (sc.jstate == J_ASSOCIATING || sc.jstate == J_EAPOL)) {
			sc.jstate = J_RUN;
		}
		return;
	}
	if (sc.jstate != J_RUN || (sc.rsn && !(f[1] & 0x40))) {
		return; /* unprotected data on a protected network: not accepted */
	}
	rx_enqueue(f + 4, f + 16, et, pl, plen);
	netif_notify();
}

static void rx_notif(const uint8_t *n, unsigned len)
{
	const struct notif *nf = (const struct notif *)n;
	const uint8_t *pl = n + sizeof(*nf);
	unsigned avail = len - sizeof(*nf);
	if (nf->len < avail) {
		avail = nf->len;
	}
	sc.n_notif++;
	sc.notif_seen |= 1u << (nf->type & 31);
	if (sc.jstate != J_NONE && nf->type != NOTIF_SCAN_COMPLETE && sc.jlog_len + 9 < sizeof(sc.jlog)) {
		char e[10];
		int k = ksnprintf(e, sizeof(e), "%u.%u ", nf->type, avail ? pl[0] : 0);
		/* the same notice again and again (a beacon report) is logged once */
		if (sc.jlog_len < (unsigned)k || memcmp(sc.jlog + sc.jlog_len - k, e, (size_t)k) != 0) {
			memcpy(sc.jlog + sc.jlog_len, e, (size_t)k + 1);
			sc.jlog_len += (unsigned)k;
		}
	}
	switch (nf->type) {
	case NOTIF_SCAN_COMPLETE:
		sc.scan_done = true;
		break;
	case NOTIF_AUTHENTICATION:
		/* 1..4 are steps on the way (frame sent, answer seen); 0 failed */
		sc.auth_seen = true;
		if (pl[0] == AUTHENTICATED) {
			sc.authed = true;
		} else if (pl[0] == 0 && sc.jstate >= J_ASSOCIATING) {
			sc.authed = false;
			sc.jstate = J_NONE;
		}
		break;
	case NOTIF_ASSOCIATION:
		/* the state, 11 bytes of padding, then the access point's
		 * association response (FreeBSD's iwi; OpenBSD's struct has no
		 * padding, which read two bytes of its address as "status") */
		if (pl[0] == ASSOCIATED) {
			const uint8_t *fr = pl + 12;
			if (avail >= 12 + 24 + 6 && (fr[0] == 0x10 || fr[0] == 0x30)) {
				sc.assoc_status = (uint16_t)(fr[26] | fr[27] << 8);
				sc.assoc_id = (uint16_t)((fr[28] | fr[29] << 8) & 0x3fff);
			}
			if (sc.jstate == J_ASSOCIATING && !sc.assoc_status) {
				/* the first handshake message may be in this same batch */
				sc.jstate = sc.rsn ? J_EAPOL : J_RUN;
			}
			sc.assoc_done = true;
		} else if (pl[0] == 0 && sc.jstate >= J_EAPOL) { /* deassociated */
			sc.jstate = J_NONE;
			sc.keyed = false;
			sc.ifc.ip = sc.ifc.gateway = 0;
			set_note("the access point dropped the connection");
		}
		break;
	default:
		break;
	}
}

static void rx_poll(void)
{
	uint32_t hw = csr_r(CSR_RX_RIDX) % RX_RING_COUNT;
	if (hw == sc.rx_cur) {
		return;
	}
	while (sc.rx_cur != hw) {
		const uint8_t *buf = sc.rx_page[sc.rx_cur / 2] + (size_t)(sc.rx_cur % 2) * RX_BUF_BYTES;
		const struct hdr *h = (const struct hdr *)buf;
		if (sc.nhdr < sizeof(sc.first_hdr_types)) {
			sc.first_hdr_types[sc.nhdr++] = h->type;
		}
		if (h->type == HDR_TYPE_FRAME) {
			const struct rx_frame *fr = (const struct rx_frame *)(buf + sizeof(*h));
			unsigned len = fr->len;
			if (len + sizeof(*h) + sizeof(*fr) <= RX_BUF_BYTES && len >= 24) {
				const uint8_t *f = buf + sizeof(*h) + sizeof(*fr);
				unsigned t = (f[0] >> 2) & 3;
				if (t == 2) {
					rx_data(f, len);
				} else if (sc.scanning) {
					note_bss(f, len, (int8_t)fr->rssi_dbm);
				}
			}
		} else if (h->type == HDR_TYPE_NOTIF) {
			rx_notif(buf + sizeof(*h), RX_BUF_BYTES - (unsigned)sizeof(*h));
		}
		sc.rx_cur = (sc.rx_cur + 1) % RX_RING_COUNT;
	}
	csr_w(CSR_RX_WIDX, hw == 0 ? RX_RING_COUNT - 1 : hw - 1);
}

/* The network thread: what arrived since last time goes up the stack. */
static void iwi_poll(struct netif *ifc)
{
	(void)ifc;
	static uint8_t frame[ETH_FRAME_MAX + 8];
	if (!sc.up || sc.busy || !mutex_trylock(&lock)) {
		return; /* a scan or join has the card and reads it itself */
	}
	if (sc.up && !sc.busy) {
		service_pending();
		if (sc.pending & INTR_FATAL_ERROR) {
			note_crash();
			mutex_unlock(&lock);
			return;
		}
		rx_poll();
	}
	mutex_unlock(&lock);
	for (;;) {
		if (!mutex_trylock(&lock)) {
			return; /* whoever has it notifies again when frames wait */
		}
		if (sc.rxq_tail == sc.rxq_head) {
			mutex_unlock(&lock);
			return;
		}
		unsigned n = sc.rxq[sc.rxq_tail].len;
		memcpy(frame, sc.rxq[sc.rxq_tail].data, n);
		sc.rxq_tail = (sc.rxq_tail + 1) % RXQ_FRAMES;
		mutex_unlock(&lock);
		netif_input(&sc.ifc, frame, n);
	}
}

/* Services the card every few milliseconds, interrupts or not: the
 * receive ring must be emptied while nobody is scanning or joining, or the
 * firmware's notices fill it and the firmware stops (seen on the HP). */
static void iwi_service(void *unused)
{
	(void)unused;
	for (;;) {
		timer_sleep_ms(sc.jstate == J_RUN ? 5 : 20);
		if (!sc.up || sc.busy || !mutex_trylock(&lock)) {
			continue;
		}
		bool have = false;
		if (sc.up && !sc.busy) {
			service_pending();
			if (sc.pending & INTR_FATAL_ERROR) {
				note_crash();
			} else {
				rx_poll();
				have = sc.rxq_tail != sc.rxq_head;
			}
		}
		mutex_unlock(&lock);
		if (have) {
			netif_notify();
		}
	}
}

/* --- scanning ----------------------------------------------------------------- */

static int scan_locked(struct wifi_bss *out, int max_nets);

/* A fresh start of the adapter: reset, firmware, configuration. Caller
 * holds `lock` and has set `busy`. */
static int restart(void)
{
	kprintf("iwi: restarting the adapter\n");
	csr_w(CSR_INTR_MASK, 0);
	sc.up = false;
	sc.jstate = J_NONE;
	sc.keyed = false;
	sc.ifc.ip = sc.ifc.gateway = sc.ifc.netmask = 0;
	int rc = bring_up();
	if (rc != 0) {
		sc.failed = true;
		kprintf("iwi: %s\n", sc.note);
		csr_w(CSR_INTR_MASK, 0);
		return rc;
	}
	sc.up = true;
	sc.need_restart = false;
	return 0;
}

static int iwi_scan(struct wifi_bss *out, int max_nets)
{
	if (ensure_up() != 0) {
		return 0;
	}
	if (!sc.radio) {
		set_note("radio is off (the wireless switch?)");
		return 0;
	}
	mutex_lock(&lock);
	sc.busy = true;
	if (sc.jstate != J_NONE) { /* joined: keep what the last scan found, and the connection */
		int n = 0;
		for (int i = 0; i < WIFI_MAX_NETS && i < max_nets && sc.cand[i].ssid[0]; i++, n++) {
			memcpy(out[i].ssid, sc.cand[i].ssid, sizeof(out[i].ssid));
			out[i].secure = sc.cand[i].sec != 0;
			out[i].security = sc.cand[i].sec;
			int pct = 2 * (sc.cand[i].dbm + 100);
			out[i].signal = (uint8_t)(pct < 1 ? 1 : pct > 100 ? 100 : pct);
			out[i].channel = sc.cand[i].chan;
		}
		sc.busy = false;
		mutex_unlock(&lock);
		return n;
	}
	if (sc.need_restart && restart() != 0) {
		sc.busy = false;
		mutex_unlock(&lock);
		return 0;
	}
	int n = scan_locked(out, max_nets);
	sc.busy = false;
	mutex_unlock(&lock);
	return n;
}

/* One scan of channels 1-13 into `out` and sc.cand. Caller holds `lock`
 * and has set `busy`. */
static int scan_locked(struct wifi_bss *out, int max_nets)
{
	sc.out = out;
	sc.max = max_nets;
	sc.nout = 0;
	memset(sc.cand, 0, sizeof(sc.cand));
	sc.scan_done = false;
	sc.scanning = true;
	sc.n_frames = sc.n_mgmt = sc.n_notif = sc.nhdr = 0;
	sc.notif_seen = 0;
	struct scan_cmd s;
	memset(&s, 0, sizeof(s));
	s.broadcast = 60;
	memset(s.type, SCAN_TYPE_BROADCAST, sizeof(s.type));
	s.channels[0] = CHAN_2GHZ | 13;
	for (int ch = 1; ch <= 13; ch++) {
		s.channels[ch] = (uint8_t)ch;
	}
	if (send_cmd(CMD_SCAN, &s, sizeof(s), false) != 0) {
		sc.scanning = false;
		return 0;
	}
	for (uint64_t end = ms_from_now(8000); !sc.scan_done && !past(end);) {
		service_pending();
		rx_poll();
		if (sc.pending & INTR_FATAL_ERROR) {
			note_crash();
			break;
		}
		timer_sleep_ms(1);
	}
	service_pending();
	rx_poll();
	sc.scanning = false;
	ksnprintf(sc.diag, sizeof(sc.diag), "scan: done=%d frames=%u mgmt=%u notif=%u kinds=%x",
	          sc.scan_done, sc.n_frames, sc.n_mgmt, sc.n_notif, sc.notif_seen);
	kprintf("iwi: %s\n", sc.diag);
	if (!sc.scan_done && !sc.failed) {
		set_note("the scan did not finish");
	} else if (sc.scan_done) {
		set_note("");
	}
	return sc.nout;
}

/* --- joining ----------------------------------------------------------------- */

static bool wait_run(unsigned ms)
{
	for (uint64_t end = ms_from_now(ms); sc.jstate != J_RUN && !past(end);) {
		service_pending();
		rx_poll();
		if (sc.jstate == J_NONE || (sc.pending & INTR_FATAL_ERROR)) {
			return false;
		}
		timer_sleep_ms(1);
	}
	return sc.jstate == J_RUN;
}

/* What the join is doing, for Settings (the note) and the console. */
static void stage(const char *what)
{
	ksnprintf(sc.note, sizeof(sc.note), "joining %s: %s", sc.cur.ssid, what);
	kprintf("iwi: %s\n", sc.note);
}

static int join_inner(const struct cand *c, const char *pass);

static int join(const struct cand *c, const char *pass)
{
	sc.n_dataframes = sc.n_eapol = sc.n_eapol_bad = sc.n_eapol_tx = sc.n_dec_fail = 0;
	int rc = join_inner(c, pass);
	ksnprintf(sc.diag, sizeof(sc.diag),
	          "join: auth=%d assoc=%d st=%u aid=%u data=%u eapol=%u/%u bad=%u keyed=%d dec=%u; notices %s",
	          sc.authed, sc.assoc_done, sc.assoc_status, sc.assoc_id, sc.n_dataframes, sc.n_eapol,
	          sc.n_eapol_tx, sc.n_eapol_bad, sc.keyed, sc.n_dec_fail, sc.jlog[0] ? sc.jlog : "none");
	kprintf("iwi: %s\n", sc.diag);
	return rc;
}

static int join_inner(const struct cand *c, const char *pass)
{
	int rc;
	sc.cur = *c;
	sc.rsn = c->sec >= 2;
	sc.keyed = false;
	sc.authed = sc.auth_seen = sc.assoc_done = false;
	sc.assoc_status = sc.assoc_id = 0;
	sc.rxq_head = sc.rxq_tail = 0;
	sc.jlog[0] = '\0';
	sc.jlog_len = 0;
	if (sc.rsn) {
		stage("deriving the key from the passphrase");
		uint8_t pmk[32];
		wpa_pmk(pass, (const uint8_t *)c->ssid, strlen(c->ssid), pmk);
		wpa_start(&sc.wpa, pmk, c->bssid, sc.mac);
		memset(pmk, 0, sizeof(pmk));
	}
	stage("setting up the adapter");
	struct config_cmd cfg;
	memset(&cfg, 0, sizeof(cfg));
	cfg.multicast_enabled = 1;
	cfg.disable_unicast_decryption = 1; /* the host does CCMP */
	cfg.disable_multicast_decryption = 1;
	cfg.silence_threshold = 30;
	cfg.report_noise = 1;
	cfg.allow_mgt = 1;
	cfg.bg_autodetection = 1;
	if ((rc = send_cmd(CMD_SET_CONFIG, &cfg, sizeof(cfg), true)) != 0
	    || (rc = send_cmd(CMD_SET_ESSID, c->ssid, (uint8_t)strlen(c->ssid), true)) != 0) {
		return rc;
	}
	struct rateset rs;
	memset(&rs, 0, sizeof(rs));
	rs.mode = MODE_11G;
	rs.type = 0; /* negotiated */
	rs.nrates = c->nrates;
	memcpy(rs.rates, c->rates, c->nrates);
	if ((rc = send_cmd(CMD_SET_RATES, &rs, sizeof(rs), true)) != 0) {
		return rc;
	}
	uint32_t sens = (uint8_t)c->dbm;
	if ((rc = send_cmd(CMD_SET_SENSITIVITY, &sens, 4, true)) != 0) {
		return rc;
	}
	if (sc.rsn && (rc = send_cmd(CMD_SET_OPTIE, sc.wpa.rsn_ie, WPA_RSN_IE_LEN, true)) != 0) {
		return rc;
	}
	struct associate_cmd a;
	memset(&a, 0, sizeof(a));
	a.chan = c->chan;
	a.type = ASSOC_ASSOCIATE;
	a.policy = sc.rsn ? ASSOC_POLICY_RSN : 0;
	a.mode = MODE_11G;
	memcpy(a.bssid, c->bssid, 6);
	memcpy(a.tstamp, c->tstamp, 8);
	a.capinfo = (uint16_t)(0x0001 | (c->cap & 0x0020) | 0x0400);
	a.plen = (c->cap & 0x0020) ? 0x04 : 0; /* short preamble, as the access point allows */
	a.lintval = 10;
	a.intval = c->intval;
	memcpy(a.dst, c->bssid, 6);
	sc.jstate = J_ASSOCIATING;
	stage("associating");
	if ((rc = send_cmd(CMD_ASSOCIATE, &a, sizeof(a), true)) != 0) {
		sc.jstate = J_NONE;
		return rc;
	}
	/* up to 10 s; but 5 s without any authentication notice means the
	 * firmware never got going, and a fresh start is the better bet */
	uint64_t t0 = timer_uptime_ms();
	while (!sc.assoc_done && !(sc.pending & INTR_FATAL_ERROR)) {
		uint64_t el = timer_uptime_ms() - t0;
		if (el >= 10000 || (el >= 5000 && !sc.auth_seen)) {
			break;
		}
		timer_sleep_ms(1);
		service_pending();
		rx_poll();
	}
	if (!sc.assoc_done) {
		sc.jstate = J_NONE;
		if (sc.pending & INTR_FATAL_ERROR) {
			return -EIO; /* the caller notes the crash */
		}
		set_note(sc.authed ? "the access point did not accept the association"
		                   : "the access point did not answer");
		return -ETIMEDOUT;
	}
	if (sc.assoc_status) {
		sc.jstate = J_NONE;
		ksnprintf(sc.note, sizeof(sc.note), "association refused (status %u)", sc.assoc_status);
		return -EACCES;
	}
	if (!sc.rsn) {
		sc.jstate = J_RUN;
		return 0;
	}
	if (sc.jstate == J_ASSOCIATING) {
		sc.jstate = J_EAPOL;
	}
	stage("WPA2 handshake");
	if (!wait_run(8000)) {
		sc.jstate = J_NONE;
		if (sc.pending & INTR_FATAL_ERROR) {
			return -EIO;
		}
		set_note(sc.n_eapol ? "the WPA2 handshake failed: wrong passphrase?"
		                    : "the access point never started the WPA2 handshake");
		return sc.n_eapol ? -EACCES : -ETIMEDOUT;
	}
	return 0;
}

/* Which scanned network `ssid` is and whether it can be joined with
 * `pass`: its index, or why not. Caller holds `lock`. */
static int pick(const char *ssid, const char *pass)
{
	int idx = -1;
	for (int i = 0; i < WIFI_MAX_NETS; i++) {
		if (sc.cand[i].ssid[0] && !strcmp(sc.cand[i].ssid, ssid)) {
			idx = i;
			break;
		}
	}
	if (idx < 0) {
		return -ENOENT; /* scan first */
	}
	if (sc.cand[idx].sec == 1 || sc.cand[idx].sec == 2 || (sc.cand[idx].sec == 3 && !sc.cand[idx].ccmp)) {
		set_note("only open and WPA2-AES (CCMP) networks are supported");
		return -ENOSYS;
	}
	if (sc.cand[idx].sec == 3 && (!pass || strlen(pass) < 8 || strlen(pass) > 64)) {
		return -EACCES;
	}
	return idx;
}

/* Quick, from the last scan: /dev/wifi asks before it starts a join.
 * Without one (a saved network joined at boot), only the passphrase. */
static int iwi_check(const char *ssid, const char *pass)
{
	if (!sc.up || !sc.cand[0].ssid[0]) {
		size_t n = pass ? strlen(pass) : 0;
		return n && (n < 8 || n > 64) ? -EACCES : 0; /* the join scans first */
	}
	if (!sc.radio) {
		set_note("radio is off (the wireless switch?)");
		return -ENETUNREACH;
	}
	mutex_lock(&lock);
	int rc = pick(ssid, pass);
	mutex_unlock(&lock);
	return rc < 0 ? rc : 0;
}

/* Runs in /dev/wifi's join thread: may take half a minute. */
static int iwi_connect(const char *ssid, const char *pass)
{
	if (ensure_up() != 0) {
		return -EIO;
	}
	if (!sc.radio) {
		set_note("radio is off (the wireless switch?)");
		return -ENETUNREACH;
	}
	mutex_lock(&lock);
	sc.busy = true;
	/* never scanned (a saved network at boot): the join's own scan decides */
	int idx = sc.cand[0].ssid[0] ? pick(ssid, pass) : 0;
	int rc = idx < 0 ? idx : 0;
	/* As OpenBSD's driver does: each association follows a scan in a
	 * firmware that has not tried to join before. After a failed or
	 * earlier join, or a crash, the adapter starts afresh; then a scan
	 * (the access point's channel and clock, as they are now); then the
	 * join. Tried twice when the access point did not answer at all. */
	for (int attempt = 0; idx >= 0 && attempt < 2; attempt++) {
		if (attempt > 0 || sc.need_restart || sc.jstate != J_NONE || !sc.up) {
			stage("restarting the adapter");
			if ((rc = restart()) != 0) {
				break;
			}
		}
		stage("scanning");
		static struct wifi_bss fresh[WIFI_MAX_NETS];
		scan_locked(fresh, WIFI_MAX_NETS);
		if (!sc.up) { /* it crashed while scanning: the next attempt starts it again */
			rc = -EIO;
			continue;
		}
		if ((idx = pick(ssid, pass)) < 0) {
			rc = idx;
			if (rc == -ENOENT) {
				set_note("the network was not found by a new scan");
			}
			break;
		}
		rc = join(&sc.cand[idx], pass ? pass : "");
		if (rc == 0) {
			break;
		}
		sc.need_restart = true;
		if (sc.pending & INTR_FATAL_ERROR) {
			note_crash();
		} else if (sc.auth_seen) {
			break; /* it answered: trying again would end the same way */
		}
	}
	if (rc == 0) {
		sc.ifc.ip = sc.ifc.gateway = sc.ifc.netmask = 0;
		stage("asking for an address (DHCP)");
	}
	sc.busy = false;
	mutex_unlock(&lock);
	netif_notify(); /* whatever arrived while this thread had the card */
	if (rc == 0) {
		dhcp_start(&sc.ifc);
		for (uint64_t end = ms_from_now(10000); !dhcp_leased() && !past(end);) {
			timer_sleep_ms(50);
		}
		/* the boot-time stand-in address of an interface without a cable would win the route */
		for (struct netif *o = netif_first(); o; o = o->next) {
			if (o != &sc.ifc && !o->loopback && o->ip == IP_ADDR(10, 0, 2, 15) && dhcp_leased()) {
				o->ip = o->gateway = 0;
			}
		}
		set_note(dhcp_leased() ? "connected" : "connected; no DHCP answer yet");
	}
	return rc;
}

static void iwi_disconnect(void)
{
	if (!sc.up || sc.jstate == J_NONE) {
		return;
	}
	mutex_lock(&lock);
	struct associate_cmd a;
	memset(&a, 0, sizeof(a));
	a.type = ASSOC_DISASSOCIATE;
	memcpy(a.bssid, sc.cur.bssid, 6);
	memcpy(a.dst, sc.cur.bssid, 6);
	send_cmd(CMD_ASSOCIATE, &a, sizeof(a), true);
	sc.jstate = J_NONE;
	sc.keyed = false;
	sc.ifc.ip = sc.ifc.gateway = sc.ifc.netmask = 0;
	set_note("");
	mutex_unlock(&lock);
}

static const char *iwi_status(void)
{
	static char both[320];
	ksnprintf(both, sizeof(both), "%s%s%s", sc.note, sc.note[0] && sc.diag[0] ? "; " : "", sc.diag);
	if (sc.up || sc.n_irq) {
		size_t n = strlen(both);
		/* none come on the HP (IRQ 11, level-triggered): it is polled */
		ksnprintf(both + n, sizeof(both) - n, "%sirqs=%u", both[0] ? "; " : "", sc.n_irq);
	}
	return both;
}

static const struct wifi_driver drv = { "iwi (Intel PRO/Wireless 2200BG)", iwi_scan, iwi_connect,
	                                    iwi_disconnect, iwi_status, iwi_check };

/* The adapter is found at boot and left alone until a scan asks for it. */
void iwi_probe(void)
{
	static const uint16_t IDS[] = { 0x4220, 0x4221, 0x4223, 0x4224 };
	for (unsigned i = 0; i < sizeof(IDS) / sizeof(IDS[0]) && !sc.pci; i++) {
		sc.pci = pci_find(0x8086, IDS[i]);
	}
	if (!sc.pci) {
		return;
	}
	uint32_t mmio = pci_bar_mem(sc.pci, 0);
	if (!mmio || sc.pci->irq == 0 || sc.pci->irq >= 16) {
		kprintf("iwi: found %04x:%04x but it has no memory window or interrupt\n", sc.pci->vendor,
		        sc.pci->device);
		sc.pci = 0;
		return;
	}
	pci_enable(sc.pci);
	/* the device-specific "retry timeout" register 0x41 must be clear */
	pci_write32(sc.pci, 0x40, pci_read32(sc.pci, 0x40) & ~0x0000ff00u);
	sc.regs = (volatile uint8_t *)mmio_map(mmio, 0x1000);
	if (!sc.regs) {
		kprintf("iwi: cannot map its registers\n");
		sc.pci = 0;
		return;
	}
	csr_w(CSR_INTR_MASK, 0); /* quiet until a scan wants it */
	irq_install_handler(sc.pci->irq, iwi_irq);
	sc.found = true;
	wifi_register_driver(&drv);
	kprintf("iwi: Intel PRO/Wireless %04x:%04x at pci %02x:%02x.%x, irq %d (idle until a scan)\n",
	        sc.pci->vendor, sc.pci->device, sc.pci->bus, sc.pci->dev, sc.pci->fn, sc.pci->irq);
}
