/* SPDX-License-Identifier: 0BSD */
#ifndef CURVE_SHELL_DOCK_ICONS_H
#define CURVE_SHELL_DOCK_ICONS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct dock_icon_bitmap {
	uint32_t *pixels; /* premultiplied ARGB32 */
	int width;
	int height;
} dock_icon_bitmap_t;

/* Resolve an icon name / app id to a readable PNG path in Frost / hicolor / pixmaps. */
bool dock_icon_find_path(const char *icon_name, const char *app_id,
                         char *out_path, size_t cap);

/* Lookup or lazily decode & cache premultiplied ARGB32 PNG icon.
 * Returns NULL when no PNG exists (caller should render Pebble glyph fallback). */
const dock_icon_bitmap_t *dock_icon_get(const char *icon_name, const char *app_id);

/* Free all cached icon bitmaps on shell shutdown. */
void dock_icon_cache_clear(void);

#endif /* CURVE_SHELL_DOCK_ICONS_H */
