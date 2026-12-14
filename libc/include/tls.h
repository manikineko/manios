/* Minimal freestanding TLS 1.3 client (RFC 8446):
 * X25519 key exchange + TLS_CHACHA20_POLY1305_SHA256 (0x1303). */
#ifndef MANIOS_TLS_H
#define MANIOS_TLS_H

#include <stddef.h>
#include <stdint.h>

struct tls_conn;

/* Performs a TLS 1.3 client handshake over an already-connected TCP fd.
 * Returns a handle on success, or NULL (writing a short reason to err). */
struct tls_conn *tls_connect(int fd, const char *sni_host, char *err, size_t err_sz);

/* Same as tls_connect(), advertising the given ALPN protocol (e.g. "h2" or "http/1.1"). */
struct tls_conn *tls_connect_alpn(int fd, const char *sni_host, const char *alpn,
                                  char *err, size_t err_sz);

/* Returns 1 if the server's presented certificate chain includes the pinned
 * ZygHosting Babrai Root CA (SHA-256 B7:40:F7:8F:...:E8:16). */
int tls_has_babrai_root(const struct tls_conn *t);

/* Copies the SHA-256 fingerprint of the leaf certificate to out[32]. Returns 1 if available. */
int tls_peer_sha256(const struct tls_conn *t, uint8_t out[32]);

/* Reads decrypted application data; returns >0 bytes, 0 on clean EOF, -1 on error. */
long tls_read(struct tls_conn *t, void *buf, size_t len);

/* Encrypts and sends application data; returns bytes written or -1 on error. */
long tls_write(struct tls_conn *t, const void *buf, size_t len);

/* Sends close_notify and frees the TLS state (does not close the underlying fd). */
void tls_close(struct tls_conn *t);

#endif
