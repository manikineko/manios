/* A minimal HTTP/1.1 client over dial() (http.c): GET of an http:// URL,
 * with the body handed to a callback as it arrives. Plain HTTP only --
 * ManiOS has no TLS -- so whatever is fetched must be checked by other
 * means (pkg verifies signatures and SHA-256 sums). */
#ifndef MANIOS_HTTP_H
#define MANIOS_HTTP_H

#include <stddef.h>

/* Called for each piece of the body; returns 0 to go on, nonzero to
 * stop (http_get then returns -1 with errno EINTR... set by the caller). */
typedef int (*http_sink)(void *ctx, const void *data, size_t len);

struct http_result {
	int status;            /* 200, 404, ... */
	long length;           /* the body's length, or -1 if not announced */
	int babrai_ca;         /* 1 if server cert chain matched pinned Babrai Root CA */
	char resolved_ip[32];  /* resolved IPv4 when routed via DoH (.babrai/.maneki) */
	char content_type[96]; /* Content-Type header value, if present */
	char location[512];    /* a redirect's Location, if any */
	char final_url[512];   /* final URL after redirects */
	char error[96];        /* why it failed, for messages */
};

/* Fetches url ("http://HOST[:PORT]/PATH" or "https://..."), following up to
 * 8 redirects. Returns 0 when a response was received (look at res->status:
 * the body was only delivered for 2xx), or -1 with res->error set. */
int http_get(const char *url, http_sink sink, void *ctx, struct http_result *res);

/* Sends an HTTP/HTTPS POST request with optional body and content-type. */
int http_post(const char *url, const char *content_type,
              const void *body_data, size_t body_len,
              http_sink sink, void *ctx, struct http_result *res);

/* Clears all cookies stored in the in-memory cookie jar. */
void http_clear_cookies(void);

/* Clears the in-memory private-TLD DoH cache and returns live DNS query counters. */
void http_clear_dns_cache(void);
void http_dns_stats(int *public_q, int *babrai_q, int *maneki_q, int *cache_hits);

#endif
