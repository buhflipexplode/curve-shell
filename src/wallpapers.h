/* SPDX-License-Identifier: 0BSD */
#ifndef CURVE_SHELL_WALLPAPERS_H
#define CURVE_SHELL_WALLPAPERS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MAX_WALLPAPERS  192
#define WALL_THUMB_W    152
#define WALL_THUMB_H     68

typedef struct wallpaper_item {
	char path[512];
	char real_path[512];
	char title[96];
	char folder[96];
	bool is_system;
	bool thumb_attempted;
	bool thumb_ok;
	uint32_t *thumb_rgb; /* WALL_THUMB_W * WALL_THUMB_H (0xFFRRGGBB) */
} wallpaper_item_t;

typedef struct wallpaper_list {
	wallpaper_item_t items[MAX_WALLPAPERS];
	int count;
	int user_count;
} wallpaper_list_t;

/* Case-insensitive check for .png, .jpg, .jpeg, .webp, .bmp, .tga */
bool wallpaper_has_supported_ext(const char *filename);

/* Recursive directory scan (depth-bounded, symlink-safe) */
void wallpaper_scan_dir(wallpaper_list_t *list, const char *root_dir,
                        const char *rel_prefix, bool is_system);

/* Scan ~/Pictures/Wallpaper, ~/Pictures/Wallpapers, and /usr/share/backgrounds/curve */
void wallpaper_list_load(wallpaper_list_t *list);

/* Free all cached thumbnail buffers */
void wallpaper_list_free(wallpaper_list_t *list);

/* Case-insensitive filter across title, folder, and path */
int wallpaper_list_filter(const wallpaper_list_t *list, const char *query,
                          int *out_indices, int max_out);

/* True if item matches active_path (comparing both raw path and resolved realpath) */
bool wallpaper_item_is_active(const wallpaper_item_t *item, const char *active_path);

/* Lazily decode & cover-scale thumbnail (JPEG/PNG/BMP/TGA via stb_image + libpng, optional WebP) */
bool wallpaper_ensure_thumb(wallpaper_item_t *item);

/* Seed scenic landscape thumbnails for headless --render-proof when no images exist on disk */
void wallpaper_list_seed_demo(wallpaper_list_t *list);

#endif /* CURVE_SHELL_WALLPAPERS_H */
