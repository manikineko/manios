/* Intel PRO/Wireless 2200BG and 2915ABG (the "ipw2200" family).
 *
 * Phase 1: bring the adapter up and scan for networks. Connecting comes
 * in the next phase, so connect() says it is not there yet.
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
#include "io.h"
#include "irq.h"
#include "kerrno.h"
#include "kprintf.h"
#include "kstring.h"
#include "mmio.h"
#include "pci.h"
#include "random.h"
#include "timer.h"
#include "vfs.h"
#include "wifi.h"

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

#define NOTIF_SCAN_COMPLETE 13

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
	unsigned cmd_cur, cmd_next, cmd_queued, rx_cur;
	volatile uint32_t pending; /* interrupt bits seen, not yet handled */
	bool radio;
	bool scan_done;
	struct wifi_bss *out;
	int nout, max;
	char note[64];
	char diag[120];
	unsigned n_frames, n_mgmt, n_notif, n_badlen, notif_seen;
	uint8_t first_hdr_types[6];
	unsigned nhdr;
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
	for (unsigned t = 0; t < ms; t++) {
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

static void ack_command_done(void)
{
	sc.cmd_next = (sc.cmd_next + 1) % CMD_RING_COUNT;
	if (--sc.cmd_queued > 0) {
		csr_w(CSR_CMD_WIDX, sc.cmd_next);
	}
}

/* Handles what the interrupt (or polling) has noted: a finished command. */
static void service_pending(void)
{
	uint32_t r = csr_r(CSR_INTR);
	if (r && r != 0xffffffffu) {
		csr_w(CSR_INTR, r);
		sc.pending |= r;
	}
	if (sc.pending & INTR_CMD_DONE) {
		sc.pending &= ~INTR_CMD_DONE;
		if (sc.cmd_queued) {
			ack_command_done();
		}
	}
	sc.pending &= ~INTR_TX_DONE;
}

static int send_cmd(uint8_t type, const void *data, uint8_t len, bool wait)
{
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
	if (++sc.cmd_queued == 1) {
		sc.cmd_next = sc.cmd_cur;
		csr_w(CSR_CMD_WIDX, sc.cmd_next);
	}
	if (!wait) {
		return 0;
	}
	for (int t = 0; t < 1000; t++) {
		service_pending();
		if (sc.cmd_queued == 0) {
			return 0;
		}
		if (sc.pending & INTR_FATAL_ERROR) {
			break;
		}
		timer_sleep_ms(1);
	}
	set_note("a command was not answered");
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

	/* The rings, whose addresses the adapter is told after its microcode runs. */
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
	if (!sc.cmd || !sc.tx[0] || rx_got != RX_RING_COUNT / 2) {
		ksnprintf(sc.diag, sizeof(sc.diag), "alloc: cmd=%d tx=%d rx pages=%d of %d", sc.cmd != 0,
		          sc.tx[0] != 0, rx_got, RX_RING_COUNT / 2);
		kfree(file);
		set_note("no memory for the rings");
		return -ENOMEM;
	}
	sc.cmd_cur = sc.cmd_next = sc.cmd_queued = sc.rx_cur = 0;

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

static int ensure_up(void)
{
	if (sc.up) {
		return 0;
	}
	if (sc.failed) {
		return -EIO;
	}
	kprintf("iwi: bringing up the adapter (%02x:%02x.%u)\n", sc.pci->bus, sc.pci->dev, sc.pci->fn);
	int rc = bring_up();
	if (rc != 0) {
		sc.failed = true;
		kprintf("iwi: %s\n", sc.note);
		csr_w(CSR_INTR_MASK, 0);
		return rc;
	}
	sc.up = true;
	set_note(sc.radio ? "" : "radio is off (the wireless switch?)");
	kprintf("iwi: up, %02x:%02x:%02x:%02x:%02x:%02x%s\n", sc.mac[0], sc.mac[1], sc.mac[2], sc.mac[3],
	        sc.mac[4], sc.mac[5], sc.radio ? "" : ", radio off");
	return 0;
}

/* --- scanning ------------------------------------------------------------ */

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
	char ssid[WIFI_SSID_MAX + 1] = "";
	int chan = 0, sec = (cap & 0x10) ? 1 : 0; /* privacy bit: WEP, unless an RSN/WPA IE says more */
	for (unsigned p = 36; p + 2 <= len;) {
		unsigned id = f[p], l = f[p + 1];
		if (p + 2 + l > len) {
			break;
		}
		const uint8_t *v = f + p + 2;
		if (id == 0 && l <= WIFI_SSID_MAX) {
			memcpy(ssid, v, l);
			ssid[l] = '\0';
		} else if (id == 3 && l == 1) {
			chan = v[0];
		} else if (id == 48) {
			sec = 3;
		} else if (id == 221 && l >= 4 && v[0] == 0x00 && v[1] == 0x50 && v[2] == 0xf2 && v[3] == 1
		           && sec < 2) {
			sec = 2;
		}
		p += 2 + l;
	}
	if (!ssid[0]) {
		return; /* hidden */
	}
	for (char *c = ssid; *c; c++) {
		if ((unsigned char)*c < ' ' || (unsigned char)*c > '~') {
			*c = '?';
		}
	}
	int pct = 2 * (dbm + 100);
	pct = pct < 1 ? 1 : pct > 100 ? 100 : pct;
	for (int i = 0; i < sc.nout; i++) {
		if (!strcmp(sc.out[i].ssid, ssid)) {
			if (pct > sc.out[i].signal) {
				sc.out[i].signal = (uint8_t)pct;
				sc.out[i].channel = (uint8_t)chan;
			}
			return;
		}
	}
	if (sc.nout < sc.max) {
		struct wifi_bss *b = &sc.out[sc.nout++];
		memcpy(b->ssid, ssid, sizeof(b->ssid));
		b->secure = sec != 0;
		b->security = (uint8_t)sec;
		b->signal = (uint8_t)pct;
		b->channel = (uint8_t)chan;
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
			if (len + sizeof(*h) + sizeof(*fr) <= RX_BUF_BYTES) {
				note_bss(buf + sizeof(*h) + sizeof(*fr), len, (int8_t)fr->rssi_dbm);
			}
		} else if (h->type == HDR_TYPE_NOTIF) {
			const struct notif *nf = (const struct notif *)(buf + sizeof(*h));
			sc.n_notif++;
			sc.notif_seen |= 1u << (nf->type & 31);
			if (nf->type == NOTIF_SCAN_COMPLETE) {
				sc.scan_done = true;
			}
		}
		sc.rx_cur = (sc.rx_cur + 1) % RX_RING_COUNT;
	}
	csr_w(CSR_RX_WIDX, hw == 0 ? RX_RING_COUNT - 1 : hw - 1);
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
	sc.out = out;
	sc.max = max_nets;
	sc.nout = 0;
	sc.scan_done = false;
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
		return 0;
	}
	for (int t = 0; t < 6000 && !sc.scan_done; t++) {
		service_pending();
		rx_poll();
		if (sc.pending & INTR_FATAL_ERROR) {
			set_note("the adapter reported a fatal error");
			sc.up = false;
			sc.failed = true;
			break;
		}
		timer_sleep_ms(1);
	}
	service_pending();
	rx_poll();
	ksnprintf(sc.diag, sizeof(sc.diag), "scan: done=%d rx=%u frames=%u mgmt=%u notif=%u kinds=%x intr=%x ridx=%u hdr=%u,%u,%u",
	          sc.scan_done, sc.rx_cur, sc.n_frames, sc.n_mgmt, sc.n_notif, sc.notif_seen,
	          (unsigned)sc.pending, (unsigned)csr_r(CSR_RX_RIDX), sc.first_hdr_types[0],
	          sc.first_hdr_types[1], sc.first_hdr_types[2]);
	kprintf("iwi: %s\n", sc.diag);
	if (!sc.scan_done && !sc.failed) {
		set_note("the scan did not finish");
	} else if (sc.scan_done) {
		set_note("");
	}
	return sc.nout;
}

static int iwi_connect(const char *ssid, const char *pass)
{
	(void)ssid;
	(void)pass;
	set_note("joining a network is not written yet");
	return -ENOSYS;
}

static void iwi_disconnect(void)
{
}

static const char *iwi_status(void)
{
	static char both[200];
	ksnprintf(both, sizeof(both), "%s%s%s", sc.note, sc.note[0] && sc.diag[0] ? "; " : "", sc.diag);
	return both;
}

static const struct wifi_driver drv = { "iwi (Intel PRO/Wireless 2200BG)", iwi_scan, iwi_connect,
	                                    iwi_disconnect, iwi_status };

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
