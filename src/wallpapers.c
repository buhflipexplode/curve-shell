/* SPDX-License-Identifier: 0BSD */
#include "wallpapers.h"

#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <limits.h>
#include <math.h>
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

/* Configure vendored public-domain stb_image.h (JPEG, PNG, BMP, TGA) */
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_BMP
#define STBI_ONLY_TGA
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

static bool ci_contains(const char *hay, const char *needle)
{
	if (!needle || !*needle) return true;
	if (!hay || !*hay) return false;
	size_t nlen = strlen(needle);
	for (const char *p = hay; *p; p++) {
		if (strncasecmp(p, needle, nlen) == 0)
			return true;
	}
	return false;
}

bool wallpaper_has_supported_ext(const char *filename)
{
	if (!filename || !*filename) return false;
	const char *dot = strrchr(filename, '.');
	if (!dot || !dot[1]) return false;
	return strcasecmp(dot, ".png") == 0 ||
	       strcasecmp(dot, ".jpg") == 0 ||
	       strcasecmp(dot, ".jpeg") == 0 ||
	       strcasecmp(dot, ".webp") == 0 ||
	       strcasecmp(dot, ".bmp") == 0 ||
	       strcasecmp(dot, ".tga") == 0;
}

static void strip_extension(const char *filename, char *out, size_t cap)
{
	safe_copy(out, cap, filename);
	char *dot = strrchr(out, '.');
	if (dot && dot > out)
		*dot = '\0';
}

static bool is_default_alias(const char *title)
{
	return strcasecmp(title, "default") == 0;
}

static int find_by_realpath(const wallpaper_list_t *list, const char *rp)
{
	for (int i = 0; i < list->count; i++) {
		if (strcmp(list->items[i].real_path, rp) == 0)
			return i;
	}
	return -1;
}

static void scan_dir_rec(wallpaper_list_t *list, const char *dir_path,
                         const char *rel_prefix, bool is_system, int depth)
{
	if (!list || !dir_path || !*dir_path || depth > 8)
		return;

	DIR *d = opendir(dir_path);
	if (!d) return;

	struct dirent *ent;
	while ((ent = readdir(d)) != NULL) {
		const char *fn = ent->d_name;
		if (!fn[0] || fn[0] == '.')
			continue;

		char full[512];
		int nw = snprintf(full, sizeof(full), "%s/%s", dir_path, fn);
		if (nw < 0 || (size_t)nw >= sizeof(full))
			continue;

		struct stat st;
		if (stat(full, &st) != 0)
			continue;

		if (S_ISDIR(st.st_mode)) {
			char sub_rel[96];
			if (rel_prefix && *rel_prefix)
				snprintf(sub_rel, sizeof(sub_rel), "%s/%s", rel_prefix, fn);
			else
				safe_copy(sub_rel, sizeof(sub_rel), fn);
			scan_dir_rec(list, full, sub_rel, is_system, depth + 1);
			continue;
		}

		if (!S_ISREG(st.st_mode) || !wallpaper_has_supported_ext(fn))
			continue;

		char resolved[PATH_MAX];
		const char *rp = realpath(full, resolved) ? resolved : full;

		char title[96];
		strip_extension(fn, title, sizeof(title));

		int existing = find_by_realpath(list, rp);
		if (existing >= 0) {
			/* Prefer descriptive filename (e.g. twilight-ridge.jpg) over default.jpg alias */
			if (is_default_alias(list->items[existing].title) && !is_default_alias(title)) {
				safe_copy(list->items[existing].path, sizeof(list->items[existing].path), full);
				safe_copy(list->items[existing].title, sizeof(list->items[existing].title), title);
			}
			continue;
		}

		if (list->count >= MAX_WALLPAPERS)
			continue;

		wallpaper_item_t *it = &list->items[list->count++];
		memset(it, 0, sizeof(*it));
		safe_copy(it->path, sizeof(it->path), full);
		safe_copy(it->real_path, sizeof(it->real_path), rp);
		safe_copy(it->title, sizeof(it->title), title);
		if (rel_prefix && *rel_prefix) {
			safe_copy(it->folder, sizeof(it->folder), rel_prefix);
		} else {
			safe_copy(it->folder, sizeof(it->folder), is_system ? "System" : "Pictures");
		}
		it->is_system = is_system;
		if (!is_system)
			list->user_count++;
	}
	closedir(d);
}

static int cmp_wallpapers(const void *a, const void *b)
{
	const wallpaper_item_t *wa = (const wallpaper_item_t *)a;
	const wallpaper_item_t *wb = (const wallpaper_item_t *)b;
	/* User wallpapers come before system wallpapers */
	if (wa->is_system != wb->is_system)
		return wa->is_system ? 1 : -1;
	int fc = strcasecmp(wa->folder, wb->folder);
	if (fc != 0) return fc;
	return strcasecmp(wa->title, wb->title);
}

void wallpaper_scan_dir(wallpaper_list_t *list, const char *root_dir,
                        const char *rel_prefix, bool is_system)
{
	scan_dir_rec(list, root_dir, rel_prefix, is_system, 0);
}

void wallpaper_list_free(wallpaper_list_t *list)
{
	if (!list) return;
	for (int i = 0; i < list->count; i++) {
		free(list->items[i].thumb_rgb);
		list->items[i].thumb_rgb = NULL;
		list->items[i].thumb_attempted = false;
		list->items[i].thumb_ok = false;
	}
	list->count = 0;
	list->user_count = 0;
}

void wallpaper_list_load(wallpaper_list_t *list)
{
	if (!list) return;
	wallpaper_list_free(list);

	const char *home = getenv("HOME");
	if (home && *home) {
		char d1[512], d2[512];
		snprintf(d1, sizeof(d1), "%s/Pictures/Wallpaper", home);
		snprintf(d2, sizeof(d2), "%s/Pictures/Wallpapers", home);
		wallpaper_scan_dir(list, d1, "", false);
		wallpaper_scan_dir(list, d2, "", false);
	}

	wallpaper_scan_dir(list, "/usr/share/backgrounds/curve", "System", true);

	if (list->count > 1)
		qsort(list->items, (size_t)list->count, sizeof(wallpaper_item_t), cmp_wallpapers);
}

int wallpaper_list_filter(const wallpaper_list_t *list, const char *query,
                          int *out_indices, int max_out)
{
	if (!list || !out_indices || max_out <= 0) return 0;
	int n = 0;
	for (int i = 0; i < list->count && n < max_out; i++) {
		const wallpaper_item_t *it = &list->items[i];
		if (!query || !*query ||
		    ci_contains(it->title, query) ||
		    ci_contains(it->folder, query) ||
		    ci_contains(it->path, query)) {
			out_indices[n++] = i;
		}
	}
	return n;
}

bool wallpaper_item_is_active(const wallpaper_item_t *item, const char *active_path)
{
	if (!item || !active_path || !*active_path)
		return false;
	if (strcmp(item->path, active_path) == 0 ||
	    strcmp(item->real_path, active_path) == 0)
		return true;
	char resolved[PATH_MAX];
	if (realpath(active_path, resolved)) {
		if (strcmp(item->real_path, resolved) == 0 ||
		    strcmp(item->path, resolved) == 0)
			return true;
	}
	return false;
}

/* ---------- Thumbnail Decoding & Anti-Aliased Cover Downsampling ---------- */

static void downsample_cover_rgba(const uint8_t *rgba, int iw, int ih,
                                  uint32_t *dst, int dw, int dh)
{
	/* Compute centered cover crop in source image coordinates */
	double src_aspect = (double)iw / (double)ih;
	double dst_aspect = (double)dw / (double)dh;
	double crop_x = 0.0, crop_y = 0.0, crop_w = (double)iw, crop_h = (double)ih;

	if (src_aspect > dst_aspect) {
		crop_w = (double)ih * dst_aspect;
		crop_x = ((double)iw - crop_w) * 0.5;
	} else {
		crop_h = (double)iw / dst_aspect;
		crop_y = ((double)ih - crop_h) * 0.5;
	}

	/* 3x3 area box filter per thumbnail pixel for crisp downsampling */
	const int SAMPLES = 3;
	for (int y = 0; y < dh; y++) {
		double y0 = crop_y + ((double)y * crop_h) / (double)dh;
		double y1 = crop_y + ((double)(y + 1) * crop_h) / (double)dh;
		for (int x = 0; x < dw; x++) {
			double x0 = crop_x + ((double)x * crop_w) / (double)dw;
			double x1 = crop_x + ((double)(x + 1) * crop_w) / (double)dw;

			uint32_t r_acc = 0, g_acc = 0, b_acc = 0;
			int cnt = 0;
			for (int sy_i = 0; sy_i < SAMPLES; sy_i++) {
				int sy = (int)(y0 + (y1 - y0) * ((double)sy_i + 0.5) / (double)SAMPLES);
				if (sy < 0) sy = 0;
				if (sy >= ih) sy = ih - 1;
				for (int sx_i = 0; sx_i < SAMPLES; sx_i++) {
					int sx = (int)(x0 + (x1 - x0) * ((double)sx_i + 0.5) / (double)SAMPLES);
					if (sx < 0) sx = 0;
					if (sx >= iw) sx = iw - 1;
					const uint8_t *p = rgba + ((size_t)sy * (size_t)iw + (size_t)sx) * 4u;
					uint32_t a = p[3];
					/* Composite over dark matte base if translucent PNG */
					r_acc += (p[0] * a + 0x18u * (255u - a)) / 255u;
					g_acc += (p[1] * a + 0x14u * (255u - a)) / 255u;
					b_acc += (p[2] * a + 0x16u * (255u - a)) / 255u;
					cnt++;
				}
			}
			uint32_t r = r_acc / (uint32_t)cnt;
			uint32_t g = g_acc / (uint32_t)cnt;
			uint32_t b = b_acc / (uint32_t)cnt;
			dst[(size_t)y * (size_t)dw + (size_t)x] =
				0xFF000000u | (r << 16) | (g << 8) | b;
		}
	}
}

static uint8_t *decode_png_libpng(const char *path, int *out_w, int *out_h)
{
	FILE *fp = fopen(path, "rb");
	if (!fp) return NULL;

	png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
	if (!png) {
		fclose(fp);
		return NULL;
	}
	png_infop info = png_create_info_struct(png);
	if (!info) {
		png_destroy_read_struct(&png, NULL, NULL);
		fclose(fp);
		return NULL;
	}

	uint8_t *rgba = NULL;
	png_bytep *rows = NULL;
	if (setjmp(png_jmpbuf(png))) {
		free(rows);
		free(rgba);
		png_destroy_read_struct(&png, &info, NULL);
		fclose(fp);
		return NULL;
	}

	png_init_io(png, fp);
	png_read_info(png, info);

	png_uint_32 w = png_get_image_width(png, info);
	png_uint_32 h = png_get_image_height(png, info);
	if (w == 0 || h == 0 || w > 16384 || h > 16384) {
		png_destroy_read_struct(&png, &info, NULL);
		fclose(fp);
		return NULL;
	}

	png_byte color_type = png_get_color_type(png, info);
	png_byte bit_depth  = png_get_bit_depth(png, info);
	if (bit_depth == 16) png_set_strip_16(png);
	if (color_type == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(png);
	if (color_type == PNG_COLOR_TYPE_GRAY && bit_depth < 8) png_set_expand_gray_1_2_4_to_8(png);
	if (png_get_valid(png, info, PNG_INFO_tRNS)) png_set_tRNS_to_alpha(png);
	if (color_type == PNG_COLOR_TYPE_RGB ||
	    color_type == PNG_COLOR_TYPE_GRAY ||
	    color_type == PNG_COLOR_TYPE_PALETTE)
		png_set_filler(png, 0xFF, PNG_FILLER_AFTER);
	if (color_type == PNG_COLOR_TYPE_GRAY || color_type == PNG_COLOR_TYPE_GRAY_ALPHA)
		png_set_gray_to_rgb(png);

	png_read_update_info(png, info);

	rgba = malloc((size_t)w * (size_t)h * 4u);
	rows = malloc((size_t)h * sizeof(png_bytep));
	if (!rgba || !rows) {
		free(rows);
		free(rgba);
		png_destroy_read_struct(&png, &info, NULL);
		fclose(fp);
		return NULL;
	}
	for (png_uint_32 y = 0; y < h; y++)
		rows[y] = rgba + (size_t)y * (size_t)w * 4u;

	png_read_image(png, rows);
	free(rows);
	png_destroy_read_struct(&png, &info, NULL);
	fclose(fp);

	*out_w = (int)w;
	*out_h = (int)h;
	return rgba;
}

/* Optional runtime WebP decoding when extra/libwebp is installed */
static uint8_t *decode_webp_dlopen(const char *path, int *out_w, int *out_h)
{
	typedef uint8_t *(*webp_decode_rgba_fn)(const uint8_t *, size_t, int *, int *);
	typedef void (*webp_free_fn)(void *);

	static bool tried_dl = false;
	static webp_decode_rgba_fn fn_decode = NULL;
	static webp_free_fn fn_free = NULL;

	if (!tried_dl) {
		tried_dl = true;
		void *h = dlopen("libwebp.so.7", RTLD_LAZY);
		if (!h) h = dlopen("libwebp.so", RTLD_LAZY);
		if (h) {
			fn_decode = (webp_decode_rgba_fn)dlsym(h, "WebPDecodeRGBA");
			fn_free = (webp_free_fn)dlsym(h, "WebPFree");
		}
	}
	if (!fn_decode) return NULL;

	FILE *fp = fopen(path, "rb");
	if (!fp) return NULL;
	if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
	long fsz = ftell(fp);
	if (fsz <= 0 || fsz > 64L * 1024L * 1024L) { fclose(fp); return NULL; }
	rewind(fp);

	uint8_t *raw = malloc((size_t)fsz);
	if (!raw) { fclose(fp); return NULL; }
	if (fread(raw, 1, (size_t)fsz, fp) != (size_t)fsz) {
		free(raw);
		fclose(fp);
		return NULL;
	}
	fclose(fp);

	int w = 0, h = 0;
	uint8_t *wrgba = fn_decode(raw, (size_t)fsz, &w, &h);
	free(raw);
	if (!wrgba || w <= 0 || h <= 0) return NULL;

	size_t nbytes = (size_t)w * (size_t)h * 4u;
	uint8_t *copy = malloc(nbytes);
	if (copy) memcpy(copy, wrgba, nbytes);
	if (fn_free) fn_free(wrgba);
	else free(wrgba);

	if (!copy) return NULL;
	*out_w = w;
	*out_h = h;
	return copy;
}

bool wallpaper_ensure_thumb(wallpaper_item_t *item)
{
	if (!item) return false;
	if (item->thumb_attempted) return item->thumb_ok;
	item->thumb_attempted = true;

	int iw = 0, ih = 0, ch = 0;
	uint8_t *rgba = NULL;
	bool from_stbi = false;

	const char *dot = strrchr(item->path, '.');
	if (dot && strcasecmp(dot, ".webp") == 0) {
		rgba = decode_webp_dlopen(item->path, &iw, &ih);
	} else {
		rgba = stbi_load(item->path, &iw, &ih, &ch, 4);
		if (rgba) {
			from_stbi = true;
		} else if (dot && strcasecmp(dot, ".png") == 0) {
			rgba = decode_png_libpng(item->path, &iw, &ih);
		}
	}

	if (!rgba || iw <= 0 || ih <= 0) {
		if (rgba) {
			if (from_stbi) stbi_image_free(rgba);
			else free(rgba);
		}
		return false;
	}

	item->thumb_rgb = malloc((size_t)WALL_THUMB_W * (size_t)WALL_THUMB_H * sizeof(uint32_t));
	if (item->thumb_rgb) {
		downsample_cover_rgba(rgba, iw, ih, item->thumb_rgb, WALL_THUMB_W, WALL_THUMB_H);
		item->thumb_ok = true;
	}

	if (from_stbi) stbi_image_free(rgba);
	else free(rgba);
	return item->thumb_ok;
}

static void fill_scenic_demo_thumb(uint32_t *dst, int w, int h,
                                   uint32_t sky_top, uint32_t sky_bot,
                                   uint32_t ridge1, uint32_t ridge2, float phase)
{
	for (int y = 0; y < h; y++) {
		float ty = (float)y / (float)(h - 1);
		uint32_t sr = (uint32_t)((1.0f - ty) * ((sky_top >> 16) & 0xFFu) + ty * ((sky_bot >> 16) & 0xFFu));
		uint32_t sg = (uint32_t)((1.0f - ty) * ((sky_top >> 8) & 0xFFu)  + ty * ((sky_bot >> 8) & 0xFFu));
		uint32_t sb = (uint32_t)((1.0f - ty) * (sky_top & 0xFFu)         + ty * (sky_bot & 0xFFu));
		for (int x = 0; x < w; x++) {
			float fx = (float)x / (float)w;
			float h1 = 0.48f + 0.14f * sinf(fx * 5.2f + phase) + 0.06f * cosf(fx * 11.0f);
			float h2 = 0.66f + 0.10f * sinf(fx * 7.4f + phase * 1.7f);
			uint32_t col = 0xFF000000u | (sr << 16) | (sg << 8) | sb;
			if (ty > h2) col = 0xFF000000u | ridge2;
			else if (ty > h1) col = 0xFF000000u | ridge1;
			dst[(size_t)y * (size_t)w + (size_t)x] = col;
		}
	}
}

void wallpaper_list_seed_demo(wallpaper_list_t *list)
{
	if (!list || list->count > 0) return;
	static const struct {
		const char *path;
		const char *title;
		const char *folder;
		bool sys;
		uint32_t st, sb, r1, r2;
		float ph;
	} demos[4] = {
		{ "/usr/share/backgrounds/curve/twilight-ridge.jpg", "twilight-ridge", "System", true,
		  0x231C2Eu, 0x7A4B57u, 0x2A2230u, 0x171319u, 0.4f },
		{ "/usr/share/backgrounds/curve/ocean-horizon.jpg", "ocean-horizon", "System", true,
		  0x1A2E3Bu, 0x4E7A8Au, 0x204252u, 0x132630u, 1.9f },
		{ "/usr/share/backgrounds/curve/misty-forest.jpg", "misty-forest", "System", true,
		  0x24332Eu, 0x5D756Bu, 0x2A3D35u, 0x17231Eu, 3.1f },
		{ "/home/curve/Pictures/Wallpapers/Alpine/coral-peaks.jpg", "coral-peaks", "Alpine", false,
		  0x2B1E24u, 0xB5686Bu, 0x3A272Du, 0x1D1518u, 4.5f },
	};

	for (int i = 0; i < 4; i++) {
		wallpaper_item_t *it = &list->items[list->count++];
		memset(it, 0, sizeof(*it));
		safe_copy(it->path, sizeof(it->path), demos[i].path);
		safe_copy(it->real_path, sizeof(it->real_path), demos[i].path);
		safe_copy(it->title, sizeof(it->title), demos[i].title);
		safe_copy(it->folder, sizeof(it->folder), demos[i].folder);
		it->is_system = demos[i].sys;
		if (!demos[i].sys) list->user_count++;
		it->thumb_rgb = malloc((size_t)WALL_THUMB_W * (size_t)WALL_THUMB_H * sizeof(uint32_t));
		it->thumb_attempted = true;
		if (it->thumb_rgb) {
			fill_scenic_demo_thumb(it->thumb_rgb, WALL_THUMB_W, WALL_THUMB_H,
			                       demos[i].st, demos[i].sb, demos[i].r1, demos[i].r2, demos[i].ph);
			it->thumb_ok = true;
		}
	}
}
