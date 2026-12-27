/* Unified ManiOS image content handler for NetSurf 3.11.
 * Decodes PNG, JPEG, WebP, GIF, BMP, ICO (embedded PNG), and SVG using
 * ManiOS's freestanding integer-only decoders in desktop/apps/img_dec.h. */

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <gfx.h>
#include "../apps/img_dec.h"

#include "utils/utils.h"
#include "utils/log.h"
#include "netsurf/bitmap.h"
#include "content/llcache.h"
#include "content/content_protected.h"
#include "content/content_factory.h"
#include "desktop/gui_internal.h"
#include "desktop/bitmap.h"
#include "image/image_cache.h"

static struct gfx_canvas *manios_decode_any(const uint8_t *data, size_t len)
{
	if (!data || len < 16)
		return NULL;

	/* Check ICO container (00 00 01 00): extract embedded PNG if present */
	if (data[0] == 0 && data[1] == 0 && data[2] == 1 && data[3] == 0 && len >= 22) {
		uint16_t count = (uint16_t)(data[4] | ((uint16_t)data[5] << 8));
		if (count > 16)
			count = 16;
		for (uint16_t i = 0; i < count; i++) {
			size_t off = 6u + (size_t)i * 16u;
			if (off + 16u > len)
				break;
			uint32_t sz = img_le32(data + off + 8);
			uint32_t img_off = img_le32(data + off + 12);
			if (img_off < len && sz <= len - img_off && sz >= 16) {
				if (data[img_off] == 137 && data[img_off + 1] == 'P' &&
				    data[img_off + 2] == 'N' && data[img_off + 3] == 'G') {
					struct gfx_canvas *cv = png_decode(data + img_off, sz);
					if (cv)
						return cv;
				}
			}
		}
		return NULL;
	}

	return img_decode(data, len);
}

static struct bitmap *manios_canvas_to_bitmap(struct gfx_canvas *cv)
{
	if (!cv || cv->width <= 0 || cv->height <= 0 || !cv->pixels)
		return NULL;

	bool opaque = true;
	size_t npix = (size_t)cv->width * (size_t)cv->height;
	for (size_t i = 0; i < npix; i++) {
		if ((cv->pixels[i] >> 24) < 0xFF) {
			opaque = false;
			break;
		}
	}

	unsigned int flags = opaque ? BITMAP_OPAQUE : BITMAP_NONE;
	struct bitmap *bm = guit->bitmap->create(cv->width, cv->height, flags);
	if (!bm)
		return NULL;

	uint8_t *dst = guit->bitmap->get_buffer(bm);
	if (!dst) {
		guit->bitmap->destroy(bm);
		return NULL;
	}

	size_t stride = guit->bitmap->get_rowstride(bm);
	for (int y = 0; y < cv->height; y++) {
		memcpy(dst + (size_t)y * stride,
		       cv->pixels + (size_t)y * (size_t)cv->width,
		       (size_t)cv->width * 4u);
	}

	guit->bitmap->set_opaque(bm, opaque);
	guit->bitmap->modified(bm);
	return bm;
}

static struct bitmap *manios_img_cache_convert(struct content *c)
{
	size_t data_size = 0;
	const uint8_t *data = content__get_source_data(c, &data_size);
	struct gfx_canvas *cv = manios_decode_any(data, data_size);
	if (!cv)
		return NULL;
	struct bitmap *bm = manios_canvas_to_bitmap(cv);
	gfx_canvas_free(cv);
	return bm;
}

static nserror manios_img_create(const content_handler *handler,
                                 lwc_string *imime_type,
                                 const struct http_parameter *params,
                                 llcache_handle *llcache,
                                 const char *fallback_charset,
                                 bool quirks,
                                 struct content **c)
{
	struct content *ic = calloc(1, sizeof(struct content));
	if (!ic)
		return NSERROR_NOMEM;

	nserror res = content__init(ic, handler, imime_type, params,
	                            llcache, fallback_charset, quirks);
	if (res != NSERROR_OK) {
		free(ic);
		return res;
	}
	*c = ic;
	return NSERROR_OK;
}

static bool manios_img_convert(struct content *c)
{
	size_t data_size = 0;
	const uint8_t *data = content__get_source_data(c, &data_size);
	struct gfx_canvas *cv = manios_decode_any(data, data_size);
	if (!cv)
		return false;

	c->width = cv->width;
	c->height = cv->height;
	c->size = (size_t)cv->width * (size_t)cv->height * 4u;

	struct bitmap *bm = manios_canvas_to_bitmap(cv);
	gfx_canvas_free(cv);
	if (!bm)
		return false;

	image_cache_add(c, bm, manios_img_cache_convert);
	content_set_ready(c);
	content_set_done(c);
	return true;
}

static nserror manios_img_clone(const struct content *old, struct content **new_c)
{
	struct content *ic = calloc(1, sizeof(struct content));
	if (!ic)
		return NSERROR_NOMEM;

	nserror res = content__clone(old, ic);
	if (res != NSERROR_OK) {
		content_destroy(ic);
		return res;
	}

	if (old->status == CONTENT_STATUS_READY || old->status == CONTENT_STATUS_DONE) {
		if (!manios_img_convert(ic)) {
			content_destroy(ic);
			return NSERROR_CLONE_FAILED;
		}
	}

	*new_c = ic;
	return NSERROR_OK;
}

static const content_handler manios_img_content_handler = {
	.create = manios_img_create,
	.data_complete = manios_img_convert,
	.destroy = image_cache_destroy,
	.redraw = image_cache_redraw,
	.clone = manios_img_clone,
	.get_internal = image_cache_get_internal,
	.type = image_cache_content_type,
	.is_opaque = image_cache_is_opaque,
	.no_share = false,
};

static const char *manios_img_types[] = {
	"image/png",
	"image/jpeg",
	"image/jpg",
	"image/pjpeg",
	"image/webp",
	"image/gif",
	"image/bmp",
	"image/x-ms-bmp",
	"image/svg+xml",
	"image/svg",
	"image/x-icon",
	"image/vnd.microsoft.icon",
};

nserror manios_img_init(void)
{
	for (size_t i = 0; i < sizeof(manios_img_types) / sizeof(manios_img_types[0]); i++) {
		nserror err = content_factory_register_handler(
			manios_img_types[i], &manios_img_content_handler);
		if (err != NSERROR_OK)
			return err;
	}
	return NSERROR_OK;
}
