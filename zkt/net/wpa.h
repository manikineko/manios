/* WPA2-Personal (WPA2-PSK with CCMP): the crypto it needs, the 4-way and
 * group key handshakes, and CCMP for data frames. Hardware-independent:
 * a Wi-Fi driver feeds it EAPOL frames and encrypts/decrypts data frames
 * with it. Written from IEEE 802.11i (RFC 3394 key wrap, RFC 3610 CCM,
 * FIPS 180 SHA-1, FIPS 197 AES, RFC 2898 PBKDF2). */
#ifndef ZKT_NET_WPA_H
#define ZKT_NET_WPA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* --- primitives --- */
void wpa_sha1(const uint8_t *data, size_t len, uint8_t out[20]);
void wpa_hmac_sha1(const uint8_t *key, size_t klen, const uint8_t *data, size_t len,
                   uint8_t out[20]);
/* The 256-bit pairwise master key of a passphrase and an SSID. */
void wpa_pmk(const char *pass, const uint8_t *ssid, size_t ssid_len, uint8_t pmk[32]);

struct aes_key {
	uint8_t rk[176];
};
void aes_set_key(struct aes_key *k, const uint8_t key[16]);
void aes_encrypt(const struct aes_key *k, const uint8_t in[16], uint8_t out[16]);
void aes_decrypt(const struct aes_key *k, const uint8_t in[16], uint8_t out[16]);
/* RFC 3394: `in` is n*8 bytes (n >= 3), `out` gets in - 8. 0 if the check value matched. */
int aes_unwrap(const uint8_t kek[16], const uint8_t *in, size_t inlen, uint8_t *out);
/* AES-CCM with an 8-byte tag and a 13-byte nonce (what CCMP uses). `out` may equal `in`. */
void ccm_seal(const struct aes_key *k, const uint8_t nonce[13], const uint8_t *aad, size_t aadlen,
              const uint8_t *in, size_t len, uint8_t *out, uint8_t tag[8]);
int ccm_open(const struct aes_key *k, const uint8_t nonce[13], const uint8_t *aad, size_t aadlen,
             const uint8_t *in, size_t len, uint8_t *out, const uint8_t tag[8]);

/* --- the handshake --- */
#define WPA_EV_PTK 1 /* the pairwise key is installed (message 3 accepted) */
#define WPA_EV_GTK 2 /* a group key arrived */
#define WPA_EV_BAD 4 /* the frame was rejected (MIC, replay, format) */

#define WPA_RSN_IE_LEN 22

struct wpa {
	uint8_t pmk[32], ptk[48];
	uint8_t aa[6], spa[6]; /* the access point's and our address */
	uint8_t anonce[32], snonce[32];
	uint8_t rsn_ie[WPA_RSN_IE_LEN]; /* what we asked for in the association */
	uint64_t replay;                 /* last accepted replay counter */
	bool have_replay, have_ptk;
	struct aes_key tk, gtk;
	uint8_t gtk_raw[16];
	int gtk_id;
	bool have_gtk;
	uint64_t tx_pn;        /* next packet number we send */
	uint64_t rx_pn_uc;     /* highest accepted pairwise packet number */
	uint64_t rx_pn_gtk[4]; /* per key id */
};

/* Starts for one association; builds our RSN information element
 * (WPA2, CCMP, PSK) into w->rsn_ie. */
void wpa_start(struct wpa *w, const uint8_t pmk[32], const uint8_t aa[6], const uint8_t spa[6]);

/* One EAPOL frame (from the 802.1X header on) from the access point.
 * Fills `reply` (at least 160 bytes; *reply_len 0 if none) and returns
 * WPA_EV_* flags. */
unsigned wpa_eapol(struct wpa *w, const uint8_t *eapol, size_t len, uint8_t *reply,
                   size_t *reply_len);

/* --- CCMP for data frames --- */
/* `hdr` is the 802.11 header (24 or 26 bytes, 30/32 with four addresses are
 * not supported), `body` the payload. Encrypts: writes the 8-byte CCMP
 * header + ciphertext + 8-byte MIC to `out` (len+16 bytes); returns that length. */
size_t ccmp_encrypt(struct wpa *w, const uint8_t *hdr, size_t hdrlen, const uint8_t *body,
                    size_t len, uint8_t *out);
/* `body` starts at the CCMP header; returns the plaintext length (written to
 * `out`) or -1 if it is not valid. */
int ccmp_decrypt(struct wpa *w, const uint8_t *hdr, size_t hdrlen, const uint8_t *body, size_t len,
                 uint8_t *out);

/* Self-test against published vectors; true if all pass. */
bool wpa_selftest(void);

#endif
