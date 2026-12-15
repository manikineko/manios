/* /dev/wifi: kernel wireless management interface and driver hook. */
#ifndef ZKT_NET_WIFI_H
#define ZKT_NET_WIFI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WIFI_SSID_MAX 32
#define WIFI_PASS_MAX 64
#define WIFI_MAX_NETS 12

/* What a scan saw: how a network is secured. */
enum { WIFI_SEC_OPEN, WIFI_SEC_WEP, WIFI_SEC_WPA, WIFI_SEC_WPA2 };

struct wifi_bss {
	char ssid[WIFI_SSID_MAX + 1];
	bool secure;      /* true = WPA2-PSK, false = Open */
	uint8_t signal;   /* 0..100% */
	uint8_t channel;  /* 802.11 channel */
	uint8_t security; /* WIFI_SEC_*; 0 from the virtual stub, where secure says it */
};

struct wifi_driver {
	const char *name;
	int (*scan)(struct wifi_bss *out, int max_nets);
	int (*connect)(const char *ssid, const char *pass);
	void (*disconnect)(void);
	const char *(*status)(void); /* optional: why nothing works, or "" */
	/* Optional, quick, no radio work: whether connect(ssid, pass) can be
	 * tried at all (0) or why not (-ENOENT, -EACCES, ...). A driver with
	 * it is joined in the background: connect() runs in a thread of its
	 * own and /dev/wifi says "state connecting" meanwhile. */
	int (*check)(const char *ssid, const char *pass);
};

/* Registers a real 802.11 hardware driver; overrides the virtual fallback. */
void wifi_register_driver(const struct wifi_driver *drv);

/* Probes PCI for wireless NICs and registers /dev/wifi. Called by net_init(). */
void wifi_init(void);

#endif
