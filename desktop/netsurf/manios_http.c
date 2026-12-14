/* Native ManiOS HTTP/HTTPS fetcher for NetSurf 3.11.
 * Bridges NetSurf's fetcher vtable onto ManiOS libc/http.c + libc/tls.c
 * (TLS 1.3, gzip/deflate, cookies, redirects, .babrai/.maneki DoH, Babrai CA). */

#include <ctype.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <http.h>
#include <manios.h>
#include <libwapcaplet/libwapcaplet.h>

#include "netsurf/inttypes.h"
#include "utils/corestrings.h"
#include "utils/log.h"
#include "utils/nsurl.h"
#include "utils/ring.h"
#include "utils/utils.h"

#include "content/fetch.h"
#include "content/fetchers.h"

#define MANIOS_HTTP_MAX_BODY (4 * 1024 * 1024)

struct fetch_manios_ctx {
	struct fetch *parent_fetch;
	nsurl *url;
	bool only_2xx;
	char *post_urlenc;
	bool aborted;
	bool locked;
	bool started;
	struct fetch_manios_ctx *r_next;
	struct fetch_manios_ctx *r_prev;
};

struct http_buf {
	uint8_t *data;
	size_t len;
	size_t cap;
};

/* 1-slot redirect body cache so FETCH_REDIRECT does not fetch the same URL twice. */
static struct {
	char url[512];
	int status;
	char content_type[96];
	uint8_t *data;
	size_t len;
	bool valid;
} redir_cache;

static struct fetch_manios_ctx *http_ring = NULL;

static const char *const blocked_hosts[] = {
	"doubleclick.net",
	"googlesyndication.com",
	"google-analytics.com",
	"googletagmanager.com",
	"googleadservices.com",
	"adservice.google.com",
	"connect.facebook.net",
	"facebook.net",
	"scorecardresearch.com",
	"hotjar.com",
	"mixpanel.com",
	"amplitude.com",
	"fullstory.com",
	NULL
};

static bool host_is_blocked(const char *url)
{
	const char *p = strstr(url, "://");
	if (!p)
		return false;
	p += 3;
	const char *end = p;
	while (*end && *end != '/' && *end != ':' && *end != '?' && *end != '#')
		end++;
	size_t hlen = (size_t)(end - p);
	if (hlen == 0 || hlen >= 256)
		return false;
	char host[256];
	for (size_t i = 0; i < hlen; i++)
		host[i] = (char)tolower((unsigned char)p[i]);
	host[hlen] = '\0';

	for (int i = 0; blocked_hosts[i]; i++) {
		size_t blen = strlen(blocked_hosts[i]);
		if (hlen == blen && strcmp(host, blocked_hosts[i]) == 0)
			return true;
		if (hlen > blen && host[hlen - blen - 1] == '.' &&
		    strcmp(host + hlen - blen, blocked_hosts[i]) == 0)
			return true;
	}
	return false;
}

static bool url_is_skipped_asset(const char *url)
{
	/* Skip web fonts that NetSurf doesn't render and known 1x1 tracking beacons */
	if (strstr(url, "CentralAutoLogin") != NULL ||
	    strstr(url, "/t/sl_h") != NULL)
		return true;
	const char *q = strchr(url, '?');
	size_t len = q ? (size_t)(q - url) : strlen(url);
	static const char *const exts[] = { ".woff2", ".woff", ".ttf", ".otf", ".eot", NULL };
	for (int i = 0; exts[i]; i++) {
		size_t el = strlen(exts[i]);
		if (len >= el && strncasecmp(url + len - el, exts[i], el) == 0)
			return true;
	}
	return false;
}

static bool url_is_image_priority_low(const char *url)
{
	/* Defer images/icons behind HTML documents and CSS stylesheets so pages
	 * lay out and paint immediately instead of blocking on 20+ thumbnails. */
	if (strstr(url, "only=styles") != NULL)
		return false;
	const char *q = strchr(url, '?');
	size_t len = q ? (size_t)(q - url) : strlen(url);
	static const char *const img_exts[] = {
		".png", ".jpg", ".jpeg", ".gif", ".webp", ".ico", ".svg", ".bmp", NULL
	};
	for (int i = 0; img_exts[i]; i++) {
		size_t el = strlen(img_exts[i]);
		if (len >= el && strncasecmp(url + len - el, img_exts[i], el) == 0)
			return true;
	}
	if (strstr(url, "/avatars/") != NULL || strstr(url, "/ip3/") != NULL)
		return true;
	return false;
}

static int manios_http_sink(void *ctx, const void *data, size_t len)
{
	struct http_buf *b = (struct http_buf *)ctx;
	if (!len)
		return 0;
	if (b->len + len > MANIOS_HTTP_MAX_BODY) {
		size_t room = (b->len < MANIOS_HTTP_MAX_BODY) ? (MANIOS_HTTP_MAX_BODY - b->len) : 0;
		if (room == 0)
			return 0;
		len = room;
	}
	if (b->len + len > b->cap) {
		size_t ncap = b->cap ? b->cap * 2 : 16384;
		while (ncap < b->len + len)
			ncap *= 2;
		if (ncap > MANIOS_HTTP_MAX_BODY)
			ncap = MANIOS_HTTP_MAX_BODY;
		uint8_t *nb = realloc(b->data, ncap);
		if (!nb)
			return -1;
		b->data = nb;
		b->cap = ncap;
	}
	memcpy(b->data + b->len, data, len);
	b->len += len;
	return 0;
}

static void strip_fragment(const char *src, char *dst, size_t dst_sz)
{
	size_t i = 0;
	while (src[i] && src[i] != '#' && i + 1 < dst_sz) {
		dst[i] = src[i];
		i++;
	}
	dst[i] = '\0';
}

static const char *guess_content_type(const char *url, const uint8_t *data, size_t len)
{
	if (data && len >= 4) {
		if (data[0] == 137 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G')
			return "image/png";
		if (data[0] == 0xFF && data[1] == 0xD8)
			return "image/jpeg";
		if (data[0] == 'G' && data[1] == 'I' && data[2] == 'F')
			return "image/gif";
		if (data[0] == 'B' && data[1] == 'M')
			return "image/bmp";
		if (len >= 12 && memcmp(data, "RIFF", 4) == 0 && memcmp(data + 8, "WEBP", 4) == 0)
			return "image/webp";
	}
	const char *q = strchr(url, '?');
	size_t ulen = q ? (size_t)(q - url) : strlen(url);
	if (ulen >= 4 && strncasecmp(url + ulen - 4, ".css", 4) == 0)
		return "text/css";
	if (ulen >= 3 && strncasecmp(url + ulen - 3, ".js", 3) == 0)
		return "application/javascript";
	if (ulen >= 4 && strncasecmp(url + ulen - 4, ".png", 4) == 0)
		return "image/png";
	if ((ulen >= 4 && strncasecmp(url + ulen - 4, ".jpg", 4) == 0) ||
	    (ulen >= 5 && strncasecmp(url + ulen - 5, ".jpeg", 5) == 0))
		return "image/jpeg";
	if (ulen >= 5 && strncasecmp(url + ulen - 5, ".webp", 5) == 0)
		return "image/webp";
	if (ulen >= 4 && strncasecmp(url + ulen - 4, ".gif", 4) == 0)
		return "image/gif";
	if (ulen >= 4 && strncasecmp(url + ulen - 4, ".svg", 4) == 0)
		return "image/svg+xml";
	if (ulen >= 4 && strncasecmp(url + ulen - 4, ".ico", 4) == 0)
		return "image/x-icon";
	if (ulen >= 4 && strncasecmp(url + ulen - 4, ".txt", 4) == 0)
		return "text/plain; charset=utf-8";
	if (data && len >= 5) {
		size_t p = 0;
		while (p < len && p < 64 && isspace(data[p]))
			p++;
		if (p + 4 <= len && strncasecmp((const char *)data + p, "<svg", 4) == 0)
			return "image/svg+xml";
	}
	return "text/html; charset=utf-8";
}

static bool fetch_manios_initialise(lwc_string *scheme)
{
	(void)scheme;
	return true;
}

static void fetch_manios_finalise(lwc_string *scheme)
{
	(void)scheme;
	if (redir_cache.valid) {
		free(redir_cache.data);
		redir_cache.data = NULL;
		redir_cache.len = 0;
		redir_cache.valid = false;
	}
}

static bool fetch_manios_can_fetch(const nsurl *url)
{
	(void)url;
	return true;
}

static void fetch_manios_send_callback(const fetch_msg *msg, struct fetch_manios_ctx *c)
{
	c->locked = true;
	fetch_send_callback(msg, c->parent_fetch);
	c->locked = false;
}

static void fetch_manios_send_header(struct fetch_manios_ctx *c, const char *fmt, ...)
{
	char header[256];
	fetch_msg msg;
	va_list ap;
	int len;

	va_start(ap, fmt);
	len = vsnprintf(header, sizeof(header), fmt, ap);
	va_end(ap);

	if (len <= 0 || len >= (int)sizeof(header))
		return;

	msg.type = FETCH_HEADER;
	msg.data.header_or_data.buf = (const uint8_t *)header;
	msg.data.header_or_data.len = (size_t)len;
	fetch_manios_send_callback(&msg, c);
}

static void *fetch_manios_setup(struct fetch *parent_fetch, nsurl *url,
                                bool only_2xx, bool downgrade_tls,
                                const char *post_urlenc,
                                const struct fetch_multipart_data *post_multipart,
                                const char **headers)
{
	(void)downgrade_tls;
	(void)post_multipart;
	(void)headers;

	struct fetch_manios_ctx *ctx = calloc(1, sizeof(*ctx));
	if (!ctx)
		return NULL;

	ctx->parent_fetch = parent_fetch;
	ctx->url = nsurl_ref(url);
	ctx->only_2xx = only_2xx;
	if (post_urlenc)
		ctx->post_urlenc = strdup(post_urlenc);

	return ctx;
}

static bool fetch_manios_start(void *vctx)
{
	struct fetch_manios_ctx *c = (struct fetch_manios_ctx *)vctx;
	if (!c->started) {
		c->started = true;
		RING_INSERT(http_ring, c);
	}
	return true;
}

static void fetch_manios_abort(void *vctx)
{
	struct fetch_manios_ctx *c = (struct fetch_manios_ctx *)vctx;
	c->aborted = true;
}

static void fetch_manios_free(void *vctx)
{
	struct fetch_manios_ctx *c = (struct fetch_manios_ctx *)vctx;
	if (c->url)
		nsurl_unref(c->url);
	free(c->post_urlenc);
	free(c);
}

static void fetch_manios_deliver(struct fetch_manios_ctx *c,
                                 const char *req_url,
                                 int status,
                                 const char *ct_in,
                                 const uint8_t *data,
                                 size_t len)
{
	fetch_msg msg;
	const char *ct = (ct_in && ct_in[0]) ? ct_in : guess_content_type(req_url, data, len);

	if (status <= 0)
		status = 200;
	fetch_set_http_code(c->parent_fetch, status);

	fetch_manios_send_header(c, "HTTP/1.1 %d OK\r\n", status);
	if (!c->aborted)
		fetch_manios_send_header(c, "Content-Type: %s\r\n", ct);
	if (!c->aborted)
		fetch_manios_send_header(c, "Content-Length: %lu\r\n", (unsigned long)len);
	if (!c->aborted && data && len > 0) {
		msg.type = FETCH_DATA;
		msg.data.header_or_data.buf = data;
		msg.data.header_or_data.len = len;
		fetch_manios_send_callback(&msg, c);
	}
	if (!c->aborted) {
		msg.type = FETCH_FINISHED;
		fetch_manios_send_callback(&msg, c);
	}
}

static void fetch_manios_process_one(struct fetch_manios_ctx *c)
{
	char req_url[512];
	strip_fragment(nsurl_access(c->url), req_url, sizeof(req_url));

	/* Check 1-slot redirect cache first */
	if (redir_cache.valid && strcmp(redir_cache.url, req_url) == 0 && !c->post_urlenc) {
		uint8_t *data = redir_cache.data;
		size_t len = redir_cache.len;
		int status = redir_cache.status;
		char ct[96];
		strncpy(ct, redir_cache.content_type, sizeof(ct) - 1);
		ct[sizeof(ct) - 1] = '\0';

		redir_cache.data = NULL;
		redir_cache.len = 0;
		redir_cache.valid = false;

		fetch_manios_deliver(c, req_url, status, ct, data, len);
		free(data);
		return;
	}

	/* Block known tracker/ad domains and skipped font assets immediately */
	if (host_is_blocked(req_url) || url_is_skipped_asset(req_url)) {
		fetch_set_http_code(c->parent_fetch, 404);
		fetch_msg msg;
		msg.type = FETCH_ERROR;
		msg.data.error = "Blocked tracker or unsupported font asset";
		fetch_manios_send_callback(&msg, c);
		return;
	}

	struct http_buf buf;
	memset(&buf, 0, sizeof(buf));
	struct http_result res;
	memset(&res, 0, sizeof(res));

	int rc;
	if (c->post_urlenc) {
		rc = http_post(req_url, "application/x-www-form-urlencoded",
		               c->post_urlenc, strlen(c->post_urlenc),
		               manios_http_sink, &buf, &res);
	} else {
		rc = http_get(req_url, manios_http_sink, &buf, &res);
	}

	if (c->aborted) {
		free(buf.data);
		return;
	}

	if (rc < 0) {
		free(buf.data);
		fetch_msg msg;
		msg.type = FETCH_ERROR;
		msg.data.error = res.error[0] ? res.error : "HTTP fetch failed";
		fetch_manios_send_callback(&msg, c);
		return;
	}

	/* If http_get followed a redirect to a different URL, inform NetSurf via
	 * FETCH_REDIRECT and cache the already-downloaded body so the follow-up
	 * request completes instantaneously without a second network round-trip. */
	if (!c->post_urlenc && res.final_url[0]) {
		char final_clean[512];
		strip_fragment(res.final_url, final_clean, sizeof(final_clean));
		if (final_clean[0] && strcmp(final_clean, req_url) != 0) {
			if (redir_cache.valid)
				free(redir_cache.data);
			strncpy(redir_cache.url, final_clean, sizeof(redir_cache.url) - 1);
			redir_cache.url[sizeof(redir_cache.url) - 1] = '\0';
			redir_cache.status = res.status;
			strncpy(redir_cache.content_type, res.content_type, sizeof(redir_cache.content_type) - 1);
			redir_cache.content_type[sizeof(redir_cache.content_type) - 1] = '\0';
			redir_cache.data = buf.data;
			redir_cache.len = buf.len;
			redir_cache.valid = true;

			fetch_set_http_code(c->parent_fetch, 302);
			fetch_msg msg;
			msg.type = FETCH_REDIRECT;
			msg.data.redirect = final_clean;
			fetch_manios_send_callback(&msg, c);
			return;
		}
	}

	fetch_manios_deliver(c, req_url, res.status, res.content_type, buf.data, buf.len);
	free(buf.data);
}

static uint32_t g_last_net_fetch_ms = 0;

static void fetch_manios_poll(lwc_string *scheme)
{
	(void)scheme;
	struct fetch_manios_ctx *c;
	struct fetch_manios_ctx *pick = NULL;
	struct fetch_manios_ctx *save_ring = NULL;

	/* First drain any aborted entries and pick highest-priority unlocked item
	 * (HTML / CSS stylesheets first, images/icons after). */
	while (http_ring != NULL) {
		c = http_ring;
		RING_REMOVE(http_ring, c);

		if (c->locked) {
			RING_INSERT(save_ring, c);
			continue;
		}
		if (c->aborted) {
			fetch_remove_from_queues(c->parent_fetch);
			fetch_free(c->parent_fetch);
			continue;
		}

		if (!pick) {
			pick = c;
		} else if (url_is_image_priority_low(nsurl_access(pick->url)) &&
		           !url_is_image_priority_low(nsurl_access(c->url))) {
			RING_INSERT(save_ring, pick);
			pick = c;
		} else {
			RING_INSERT(save_ring, c);
		}
	}

	http_ring = save_ring;

	if (!pick)
		return;

	/* fetcher_poll calls us twice per tick (once for http, once for https).
	 * Limit to 1 blocking network fetch per UI tick so ManiDE repaints smoothly. */
	uint32_t now = uptime_ms();
	if (g_last_net_fetch_ms != 0 && (now - g_last_net_fetch_ms) < 15u &&
	    !(redir_cache.valid && !pick->post_urlenc)) {
		RING_INSERT(http_ring, pick);
		return;
	}

	fetch_manios_process_one(pick);
	g_last_net_fetch_ms = uptime_ms();
	fetch_remove_from_queues(pick->parent_fetch);
	fetch_free(pick->parent_fetch);
}

nserror fetch_manios_http_register(void)
{
	nserror err;
	const struct fetcher_operation_table ops = {
		.initialise = fetch_manios_initialise,
		.acceptable = fetch_manios_can_fetch,
		.setup = fetch_manios_setup,
		.start = fetch_manios_start,
		.abort = fetch_manios_abort,
		.free = fetch_manios_free,
		.poll = fetch_manios_poll,
		.finalise = fetch_manios_finalise,
	};

	err = fetcher_add(lwc_string_ref(corestring_lwc_http), &ops);
	if (err != NSERROR_OK)
		return err;

	err = fetcher_add(lwc_string_ref(corestring_lwc_https), &ops);
	return err;
}
