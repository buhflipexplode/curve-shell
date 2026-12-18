/* SPDX-License-Identifier: 0BSD */
#include "dock_icons.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

/* Static PNG-only stb_image decoder (no symbol collisions with wallpapers.c) */
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#endif
#include "stb_image.h"
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

#define DOCK_ICON_CACHE_MAX 96

typedef struct dock_icon_cache_entry {
	char key[128];
	bool loaded;
	bool valid;
	dock_icon_bitmap_t bmp;
} dock_icon_cache_entry_t;

static dock_icon_cache_entry_t g_icon_cache[DOCK_ICON_CACHE_MAX];
static int g_icon_cache_count = 0;

static void safe_copy(char *dst, size_t cap, const char *src)
{
	if (!dst || cap == 0) return;
	if (!src) {
		dst[0] = '\0';
		return;
	}
	size_t n = strlen(src);
	if (n >= cap) n = cap - 1;
	memcpy(dst, src, n);
	dst[n] = '\0';
}

static bool file_readable_png(const char *path)
{
	if (!path || !*path) return false;
	size_t n = strlen(path);
	if (n < 5 || strcasecmp(path + n - 4, ".png") != 0)
		return false;
	return access(path, R_OK) == 0;
}

static bool search_name_in_themes(const char *name, char *out, size_t cap)
{
	if (!name || !*name) return false;

	if (name[0] == '/') {
		if (file_readable_png(name)) {
			safe_copy(out, cap, name);
			return true;
		}
		return false;
	}

	/* Strip optional .png suffix for uniform probing */
	char clean[128];
	safe_copy(clean, sizeof(clean), name);
	size_t clen = strlen(clean);
	if (clen > 4 && strcasecmp(clean + clen - 4, ".png") == 0)
		clean[clen - 4] = '\0';
	if (!clean[0]) return false;

	const char *home = getenv("HOME");
	static const char *FROST_SIZES[] = { "64x64", "48x48", "96x96", "128x128", "32x32" };
	static const char *FROST_CATS[]  = { "apps", "categories", "places", "devices", "status" };
	static const char *HI_SIZES[]    = { "64x64", "48x48", "128x128", "256x256", "32x32" };

	char cand[512];

	/* 1. User Frost override */
	if (home && *home) {
		for (size_t s = 0; s < 3; s++) {
			snprintf(cand, sizeof(cand), "%s/.local/share/icons/Frost/%s/apps/%s.png",
			         home, FROST_SIZES[s], clean);
			if (access(cand, R_OK) == 0) {
				safe_copy(out, cap, cand);
				return true;
			}
		}
	}

	/* 2. System Frost theme (Curve Linux default icon theme) */
	for (size_t s = 0; s < sizeof(FROST_SIZES) / sizeof(FROST_SIZES[0]); s++) {
		for (size_t c = 0; c < sizeof(FROST_CATS) / sizeof(FROST_CATS[0]); c++) {
			snprintf(cand, sizeof(cand), "/usr/share/icons/Frost/%s/%s/%s.png",
			         FROST_SIZES[s], FROST_CATS[c], clean);
			if (access(cand, R_OK) == 0) {
				safe_copy(out, cap, cand);
				return true;
			}
		}
	}

	/* 3. User hicolor */
	if (home && *home) {
		for (size_t s = 0; s < 3; s++) {
			snprintf(cand, sizeof(cand), "%s/.local/share/icons/hicolor/%s/apps/%s.png",
			         home, HI_SIZES[s], clean);
			if (access(cand, R_OK) == 0) {
				safe_copy(out, cap, cand);
				return true;
			}
		}
	}

	/* 4. System hicolor */
	for (size_t s = 0; s < sizeof(HI_SIZES) / sizeof(HI_SIZES[0]); s++) {
		snprintf(cand, sizeof(cand), "/usr/share/icons/hicolor/%s/apps/%s.png",
		         HI_SIZES[s], clean);
		if (access(cand, R_OK) == 0) {
			safe_copy(out, cap, cand);
			return true;
		}
	}

	/* 5. /usr/share/pixmaps */
	snprintf(cand, sizeof(cand), "/usr/share/pixmaps/%s.png", clean);
	if (access(cand, R_OK) == 0) {
		safe_copy(out, cap, cand);
		return true;
	}

	return false;
}

bool dock_icon_find_path(const char *icon_name, const char *app_id,
                         char *out_path, size_t cap)
{
	if (!out_path || cap == 0) return false;
	out_path[0] = '\0';

	/* 1. Direct icon_name & app_id probes */
	if (icon_name && *icon_name && search_name_in_themes(icon_name, out_path, cap))
		return true;
	if (app_id && *app_id && (!icon_name || strcasecmp(icon_name, app_id) != 0)) {
		if (search_name_in_themes(app_id, out_path, cap))
			return true;
	}

	/* 2. Lowercase app_id + reverse-DNS leaf segment (e.g. org.xfce.thunar -> thunar) */
	if (app_id && *app_id) {
		char lower[128];
		size_t n = strlen(app_id);
		if (n >= sizeof(lower)) n = sizeof(lower) - 1;
		for (size_t i = 0; i < n; i++)
			lower[i] = (char)tolower((unsigned char)app_id[i]);
		lower[n] = '\0';
		if (strcmp(lower, app_id) != 0 && search_name_in_themes(lower, out_path, cap))
			return true;

		const char *dot = strrchr(lower, '.');
		if (dot && dot[1] && search_name_in_themes(dot + 1, out_path, cap))
			return true;
	}

	/* 3. Curve Linux friendly Frost / /opt aliases for core apps */
	const char *key = (app_id && *app_id) ? app_id : (icon_name ? icon_name : "");
	static const struct {
		const char *id;
		const char *alias1;
		const char *alias2;
	} ALIASES[] = {
		{ "foot",            "utilities-terminal",    "org.gnome.Ptyxis" },
		{ "st",              "utilities-terminal",    "org.gnome.Ptyxis" },
		{ "terminal",        "utilities-terminal",    "foot" },
		{ "thunar",          "system-file-manager",   "org.xfce.thunar" },
		{ "files",           "system-file-manager",   "org.gnome.Nautilus" },
		{ "ee",              "accessories-text-editor","org.gnome.TextEditor" },
		{ "settings",        "preferences-system",    "org.gnome.Settings" },
		{ "wallpaper",       "org.gnome.Loupe",       "preferences-desktop-theme" },
		{ "curve-wallpaper", "org.gnome.Loupe",       "preferences-desktop-theme" },
		{ "htop",            "htop",                  "net.nokyan.Resources" },
		{ "btop",            "btop",                  "net.nokyan.Resources" },
		{ "mpv",             "video-player",          "multimedia-video-player" },
		{ "firefox",         "/opt/firefox/browser/chrome/icons/default/default64.png", "help-browser" },
		{ "navigator",       "/opt/firefox/browser/chrome/icons/default/default64.png", "help-browser" },
		{ "telegram",        "org.telegram.desktop",  "telegram" },
		{ "spotify",         "spotify-client",        "spotify" },
		{ "discord",         "discord",               "/usr/share/pixmaps/discord.png" },
	};

	for (size_t i = 0; i < sizeof(ALIASES) / sizeof(ALIASES[0]); i++) {
		if (strcasecmp(key, ALIASES[i].id) == 0 ||
		    (icon_name && strcasecmp(icon_name, ALIASES[i].id) == 0)) {
			if (ALIASES[i].alias1 && search_name_in_themes(ALIASES[i].alias1, out_path, cap))
				return true;
			if (ALIASES[i].alias2 && search_name_in_themes(ALIASES[i].alias2, out_path, cap))
				return true;
		}
	}

	return false;
}

static bool decode_png_premul(const char *path, dock_icon_bitmap_t *out)
{
	int w = 0, h = 0, ch = 0;
	unsigned char *rgba = stbi_load(path, &w, &h, &ch, 4);
	if (!rgba || w <= 0 || h <= 0 || w > 1024 || h > 1024) {
		if (rgba) stbi_image_free(rgba);
		return false;
	}

	uint32_t *pix = malloc((size_t)w * (size_t)h * sizeof(uint32_t));
	if (!pix) {
		stbi_image_free(rgba);
		return false;
	}

	size_t n = (size_t)w * (size_t)h;
	for (size_t i = 0; i < n; i++) {
		uint32_t r = rgba[i * 4 + 0];
		uint32_t g = rgba[i * 4 + 1];
		uint32_t b = rgba[i * 4 + 2];
		uint32_t a = rgba[i * 4 + 3];
		if (a == 0) {
			pix[i] = 0;
		} else if (a == 255) {
			pix[i] = 0xFF000000u | (r << 16) | (g << 8) | b;
		} else {
			uint32_t pr = (r * a + 127u) / 255u;
			uint32_t pg = (g * a + 127u) / 255u;
			uint32_t pb = (b * a + 127u) / 255u;
			pix[i] = (a << 24) | (pr << 16) | (pg << 8) | pb;
		}
	}
	stbi_image_free(rgba);

	out->pixels = pix;
	out->width = w;
	out->height = h;
	return true;
}

const dock_icon_bitmap_t *dock_icon_get(const char *icon_name, const char *app_id)
{
	char key[128];
	snprintf(key, sizeof(key), "%s|%s",
	         icon_name ? icon_name : "",
	         app_id ? app_id : "");
	if (key[0] == '|' && key[1] == '\0')
		return NULL;

	for (int i = 0; i < g_icon_cache_count; i++) {
		if (strcasecmp(g_icon_cache[i].key, key) == 0)
			return g_icon_cache[i].valid ? &g_icon_cache[i].bmp : NULL;
	}

	int slot = g_icon_cache_count;
	if (slot >= DOCK_ICON_CACHE_MAX) {
		/* Evict oldest entry */
		free(g_icon_cache[0].bmp.pixels);
		memmove(&g_icon_cache[0], &g_icon_cache[1],
		        (DOCK_ICON_CACHE_MAX - 1) * sizeof(dock_icon_cache_entry_t));
		slot = DOCK_ICON_CACHE_MAX - 1;
	} else {
		g_icon_cache_count++;
	}

	dock_icon_cache_entry_t *e = &g_icon_cache[slot];
	memset(e, 0, sizeof(*e));
	safe_copy(e->key, sizeof(e->key), key);
	e->loaded = true;

	char path[512];
	if (dock_icon_find_path(icon_name, app_id, path, sizeof(path))) {
		e->valid = decode_png_premul(path, &e->bmp);
	}
	return e->valid ? &e->bmp : NULL;
}

void dock_icon_cache_clear(void)
{
	for (int i = 0; i < g_icon_cache_count; i++) {
		free(g_icon_cache[i].bmp.pixels);
		g_icon_cache[i].bmp.pixels = NULL;
	}
	g_icon_cache_count = 0;
}
