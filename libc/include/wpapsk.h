/* The WPA2-Personal key of a network, for userspace (install, setup): a
 * copy of the parts of zkt/net/wpa.c that derive it. */
#ifndef MANIOS_WPAPSK_H
#define MANIOS_WPAPSK_H

/* PBKDF2-HMAC-SHA1(passphrase, SSID, 4096 rounds, 32 bytes) (IEEE
 * 802.11i, Annex H.4), as 64 lowercase hex digits and a NUL: what
 * wpa_passphrase writes as psk=. Saved instead of the passphrase; the
 * kernel's /dev/wifi takes it in its place. A passphrase of 64 hex
 * digits is the key already: it comes back lowercased. */
void wpa_psk_hex(const char *passphrase, const char *ssid, char out[65]);

#endif
