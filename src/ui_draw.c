/* SPDX-License-Identifier: 0BSD */
#include "ui_draw.h"

#include <math.h>
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static inline float clampf(float v, float lo, float hi)
{
	if (v < lo) return lo;
	if (v > hi) return hi;
	return v;
}

/* Blend non-premultiplied ARGB color with extra coverage [0..1] over premultiplied dst pixel */
static inline void blend_pixel(uint32_t *dst, uint32_t argb, float cov)
{
	if (cov <= 0.0f) return;
	uint32_t sa_raw = (argb >> 24) & 0xFFu;
	float fa = ((float)sa_raw / 255.0f) * cov;
	if (fa <= 0.001f) return;

	uint32_t sr = (argb >> 16) & 0xFFu;
	uint32_t sg = (argb >> 8) & 0xFFu;
	uint32_t sb = argb & 0xFFu;

	if (fa >= 0.999f) {
		*dst = (0xFFu << 24) | (sr << 16) | (sg << 8) | sb;
		return;
	}

	uint32_t d = *dst;
	uint32_t da = (d >> 24) & 0xFFu;
	uint32_t dr = (d >> 16) & 0xFFu;
	uint32_t dg = (d >> 8) & 0xFFu;
	uint32_t db = d & 0xFFu;

	float inv = 1.0f - fa;
	uint32_t oa = (uint32_t)(fa * 255.0f + (float)da * inv + 0.5f);
	uint32_t or_ = (uint32_t)((float)sr * fa + (float)dr * inv + 0.5f);
	uint32_t og = (uint32_t)((float)sg * fa + (float)dg * inv + 0.5f);
	uint32_t ob = (uint32_t)((float)sb * fa + (float)db * inv + 0.5f);
	if (oa > 255u) oa = 255u;
	if (or_ > 255u) or_ = 255u;
	if (og > 255u) og = 255u;
	if (ob > 255u) ob = 255u;

	*dst = (oa << 24) | (or_ << 16) | (og << 8) | ob;
}

static pixman_color_t argb_to_pixman(uint32_t argb)
{
	uint16_t a = (uint16_t)(((argb >> 24) & 0xFFu) * 257u);
	uint16_t r = (uint16_t)(((argb >> 16) & 0xFFu) * 257u);
	uint16_t g = (uint16_t)(((argb >> 8) & 0xFFu) * 257u);
	uint16_t b = (uint16_t)((argb & 0xFFu) * 257u);
	pixman_color_t c;
	c.alpha = a;
	c.red   = (uint16_t)(((uint32_t)r * a) / 65535u);
	c.green = (uint16_t)(((uint32_t)g * a) / 65535u);
	c.blue  = (uint16_t)(((uint32_t)b * a) / 65535u);
	return c;
}

bool ui_fonts_init(ui_fonts_t *f)
{
	memset(f, 0, sizeof(*f));
	if (!fcft_init(FCFT_LOG_COLORIZE_NEVER, false, FCFT_LOG_CLASS_ERROR))
		return false;

	const char *sans_names[] = {
		"Inter:size=10",
		"DejaVu Sans:size=10",
		"sans-serif:size=10",
		"Pebble:size=11",
	};
	const char *sans_bold_names[] = {
		"Inter:size=10:weight=semibold",
		"DejaVu Sans:size=10:weight=bold",
		"sans-serif:size=10:weight=bold",
		"Pebble:size=11",
	};
	const char *sans_sm_names[] = {
		"Inter:size=8.5",
		"DejaVu Sans:size=8.5",
		"sans-serif:size=8.5",
		"Pebble:size=9.5",
	};
	const char *mono_names[] = {
		"JetBrains Mono:size=9",
		"DejaVu Sans Mono:size=9",
		"monospace:size=9",
		"Pebble:size=10",
	};
	const char *icon_names[] = {
		"Pebble:size=12",
		"DejaVu Sans:size=12",
	};
	const char *icon_lg_names[] = {
		"Pebble:size=14.5",
		"DejaVu Sans:size=14",
	};

	f->sans      = fcft_from_name(4, sans_names, NULL);
	f->sans_bold = fcft_from_name(4, sans_bold_names, NULL);
	f->sans_sm   = fcft_from_name(4, sans_sm_names, NULL);
	f->mono      = fcft_from_name(4, mono_names, NULL);
	f->icon      = fcft_from_name(2, icon_names, NULL);
	f->icon_lg   = fcft_from_name(2, icon_lg_names, NULL);

	if (!f->sans) {
		const char *fb[] = { "sans-serif:size=10" };
		f->sans = fcft_from_name(1, fb, NULL);
	}
	if (!f->sans_bold) f->sans_bold = f->sans;
	if (!f->sans_sm)   f->sans_sm   = f->sans;
	if (!f->mono)      f->mono      = f->sans;
	if (!f->icon)      f->icon      = f->sans;
	if (!f->icon_lg)   f->icon_lg   = f->icon;

	return f->sans != NULL;
}

void ui_fonts_fini(ui_fonts_t *f)
{
	if (f->icon_lg && f->icon_lg != f->icon && f->icon_lg != f->sans)
		fcft_destroy(f->icon_lg);
	if (f->icon && f->icon != f->sans)
		fcft_destroy(f->icon);
	if (f->mono && f->mono != f->sans)
		fcft_destroy(f->mono);
	if (f->sans_sm && f->sans_sm != f->sans)
		fcft_destroy(f->sans_sm);
	if (f->sans_bold && f->sans_bold != f->sans)
		fcft_destroy(f->sans_bold);
	if (f->sans)
		fcft_destroy(f->sans);
	memset(f, 0, sizeof(*f));
	fcft_fini();
}

bool ui_surface_init(ui_surface_t *s, uint32_t *pixels, int w, int h)
{
	memset(s, 0, sizeof(*s));
	if (!pixels || w <= 0 || h <= 0)
		return false;
	s->pixels = pixels;
	s->width  = w;
	s->height = h;
	s->stride = w * 4;
	s->img    = pixman_image_create_bits(PIXMAN_a8r8g8b8, w, h, pixels, s->stride);
	return s->img != NULL;
}

void ui_surface_fini(ui_surface_t *s)
{
	if (s->img) {
		pixman_image_unref(s->img);
		s->img = NULL;
	}
}

void ui_clear(ui_surface_t *s, uint32_t argb)
{
	if (!s || !s->pixels) return;
	uint32_t a = (argb >> 24) & 0xFFu;
	if (a == 0) {
		memset(s->pixels, 0, (size_t)s->stride * (size_t)s->height);
		return;
	}
	uint32_t r = (((argb >> 16) & 0xFFu) * a + 127u) / 255u;
	uint32_t g = (((argb >> 8) & 0xFFu) * a + 127u) / 255u;
	uint32_t b = ((argb & 0xFFu) * a + 127u) / 255u;
	uint32_t premul = (a << 24) | (r << 16) | (g << 8) | b;
	size_t n = (size_t)s->width * (size_t)s->height;
	for (size_t i = 0; i < n; i++)
		s->pixels[i] = premul;
}

void ui_clear_rect(ui_surface_t *s, int x, int y, int w, int h)
{
	if (!s || !s->pixels || w <= 0 || h <= 0) return;
	int x0 = x < 0 ? 0 : x;
	int y0 = y < 0 ? 0 : y;
	int x1 = (x + w) > s->width ? s->width : (x + w);
	int y1 = (y + h) > s->height ? s->height : (y + h);
	if (x0 >= x1 || y0 >= y1) return;
	size_t row_bytes = (size_t)(x1 - x0) * sizeof(uint32_t);
	for (int py = y0; py < y1; py++) {
		memset(s->pixels + (size_t)py * (size_t)s->width + (size_t)x0, 0, row_bytes);
	}
}

void ui_blit_rgba_scaled(ui_surface_t *s, int dx, int dy, int dw, int dh,
                         const uint32_t *src_premul, int src_w, int src_h,
                         float opacity, int clip_y0, int clip_y1)
{
	if (!s || !s->pixels || !src_premul || dw <= 0 || dh <= 0 || src_w <= 0 || src_h <= 0)
		return;
	if (opacity <= 0.001f) return;
	if (opacity > 1.0f) opacity = 1.0f;

	int x0 = dx < 0 ? 0 : dx;
	int y0 = dy < 0 ? 0 : dy;
	int x1 = (dx + dw) > s->width ? s->width : (dx + dw);
	int y1 = (dy + dh) > s->height ? s->height : (dy + dh);
	if (clip_y0 > y0) y0 = clip_y0;
	if (clip_y1 > 0 && clip_y1 < y1) y1 = clip_y1;
	if (x0 >= x1 || y0 >= y1) return;

	float sx_step = (float)src_w / (float)dw;
	float sy_step = (float)src_h / (float)dh;

	for (int py = y0; py < y1; py++) {
		float fy = ((float)(py - dy) + 0.5f) * sy_step - 0.5f;
		int iy0 = (int)floorf(fy);
		float wy = fy - (float)iy0;
		int iy1 = iy0 + 1;
		if (iy0 < 0) iy0 = 0;
		if (iy0 >= src_h) iy0 = src_h - 1;
		if (iy1 < 0) iy1 = 0;
		if (iy1 >= src_h) iy1 = src_h - 1;

		const uint32_t *r0 = src_premul + (size_t)iy0 * (size_t)src_w;
		const uint32_t *r1 = src_premul + (size_t)iy1 * (size_t)src_w;
		uint32_t *drow = s->pixels + (size_t)py * (size_t)s->width;

		for (int px = x0; px < x1; px++) {
			float fx = ((float)(px - dx) + 0.5f) * sx_step - 0.5f;
			int ix0 = (int)floorf(fx);
			float wx = fx - (float)ix0;
			int ix1 = ix0 + 1;
			if (ix0 < 0) ix0 = 0;
			if (ix0 >= src_w) ix0 = src_w - 1;
			if (ix1 < 0) ix1 = 0;
			if (ix1 >= src_w) ix1 = src_w - 1;

			uint32_t p00 = r0[ix0], p10 = r0[ix1];
			uint32_t p01 = r1[ix0], p11 = r1[ix1];

			float w00 = (1.0f - wx) * (1.0f - wy);
			float w10 = wx * (1.0f - wy);
			float w01 = (1.0f - wx) * wy;
			float w11 = wx * wy;

			float sa = (((p00 >> 24) & 0xFFu) * w00 + ((p10 >> 24) & 0xFFu) * w10 +
			            ((p01 >> 24) & 0xFFu) * w01 + ((p11 >> 24) & 0xFFu) * w11) * opacity;
			if (sa < 0.5f) continue;

			float sr = (((p00 >> 16) & 0xFFu) * w00 + ((p10 >> 16) & 0xFFu) * w10 +
			            ((p01 >> 16) & 0xFFu) * w01 + ((p11 >> 16) & 0xFFu) * w11) * opacity;
			float sg = (((p00 >> 8) & 0xFFu) * w00 + ((p10 >> 8) & 0xFFu) * w10 +
			            ((p01 >> 8) & 0xFFu) * w01 + ((p11 >> 8) & 0xFFu) * w11) * opacity;
			float sb = ((p00 & 0xFFu) * w00 + (p10 & 0xFFu) * w10 +
			            (p01 & 0xFFu) * w01 + (p11 & 0xFFu) * w11) * opacity;

			uint32_t d = drow[px];
			float inv = 1.0f - (sa / 255.0f);
			if (inv < 0.0f) inv = 0.0f;
			uint32_t oa = (uint32_t)(sa + (float)((d >> 24) & 0xFFu) * inv + 0.5f);
			uint32_t or_ = (uint32_t)(sr + (float)((d >> 16) & 0xFFu) * inv + 0.5f);
			uint32_t og = (uint32_t)(sg + (float)((d >> 8) & 0xFFu) * inv + 0.5f);
			uint32_t ob = (uint32_t)(sb + (float)(d & 0xFFu) * inv + 0.5f);
			if (oa > 255u) oa = 255u;
			if (or_ > 255u) or_ = 255u;
			if (og > 255u) og = 255u;
			if (ob > 255u) ob = 255u;
			drow[px] = (oa << 24) | (or_ << 16) | (og << 8) | ob;
		}
	}
}

void ui_fill_rect(ui_surface_t *s, int x, int y, int w, int h, uint32_t argb)
{
	if (!s || !s->pixels || w <= 0 || h <= 0) return;
	int x0 = x < 0 ? 0 : x;
	int y0 = y < 0 ? 0 : y;
	int x1 = (x + w) > s->width ? s->width : (x + w);
	int y1 = (y + h) > s->height ? s->height : (y + h);
	for (int py = y0; py < y1; py++) {
		uint32_t *row = s->pixels + (size_t)py * (size_t)s->width;
		for (int px = x0; px < x1; px++)
			blend_pixel(&row[px], argb, 1.0f);
	}
}

/* Signed distance to a rounded box centered at (cx, cy) with half-extents (hx, hy) and radius r */
static inline float sdf_round_box(float px, float py, float cx, float cy,
                                  float hx, float hy, float r)
{
	float qx = fabsf(px - cx) - (hx - r);
	float qy = fabsf(py - cy) - (hy - r);
	float ox = qx > 0.0f ? qx : 0.0f;
	float oy = qy > 0.0f ? qy : 0.0f;
	float inner = qx > qy ? qx : qy;
	if (inner > 0.0f) inner = 0.0f;
	return sqrtf(ox * ox + oy * oy) + inner - r;
}

void ui_fill_round_rect(ui_surface_t *s, float x, float y, float w, float h,
                        float r, uint32_t argb)
{
	if (!s || !s->pixels || w <= 0.0f || h <= 0.0f) return;
	float max_r = (w < h ? w : h) * 0.5f;
	if (r > max_r) r = max_r;
	if (r < 0.0f) r = 0.0f;

	float cx = x + w * 0.5f;
	float cy = y + h * 0.5f;
	float hx = w * 0.5f;
	float hy = h * 0.5f;

	int x0 = (int)floorf(x - 1.0f);
	int y0 = (int)floorf(y - 1.0f);
	int x1 = (int)ceilf(x + w + 1.0f);
	int y1 = (int)ceilf(y + h + 1.0f);
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > s->width) x1 = s->width;
	if (y1 > s->height) y1 = s->height;

	for (int py = y0; py < y1; py++) {
		uint32_t *row = s->pixels + (size_t)py * (size_t)s->width;
		float fy = (float)py + 0.5f;
		for (int px = x0; px < x1; px++) {
			float fx = (float)px + 0.5f;
			float d = sdf_round_box(fx, fy, cx, cy, hx, hy, r);
			if (d >= 0.5f) continue;
			float cov = clampf(0.5f - d, 0.0f, 1.0f);
			blend_pixel(&row[px], argb, cov);
		}
	}
}

void ui_stroke_round_rect(ui_surface_t *s, float x, float y, float w, float h,
                          float r, float thickness, uint32_t argb)
{
	if (!s || !s->pixels || w <= 0.0f || h <= 0.0f || thickness <= 0.0f) return;
	float max_r = (w < h ? w : h) * 0.5f;
	if (r > max_r) r = max_r;
	if (r < 0.0f) r = 0.0f;

	float cx = x + w * 0.5f;
	float cy = y + h * 0.5f;
	float hx = w * 0.5f;
	float hy = h * 0.5f;

	int x0 = (int)floorf(x - thickness - 1.0f);
	int y0 = (int)floorf(y - thickness - 1.0f);
	int x1 = (int)ceilf(x + w + thickness + 1.0f);
	int y1 = (int)ceilf(y + h + thickness + 1.0f);
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > s->width) x1 = s->width;
	if (y1 > s->height) y1 = s->height;

	for (int py = y0; py < y1; py++) {
		uint32_t *row = s->pixels + (size_t)py * (size_t)s->width;
		float fy = (float)py + 0.5f;
		for (int px = x0; px < x1; px++) {
			float fx = (float)px + 0.5f;
			float d = sdf_round_box(fx, fy, cx, cy, hx, hy, r);
			/* Stroke inset inside the box boundary: d in [-thickness, 0] */
			if (d >= 0.5f || d <= -thickness - 0.5f) continue;
			float outer_cov = clampf(0.5f - d, 0.0f, 1.0f);
			float inner_cov = clampf(d + thickness + 0.5f, 0.0f, 1.0f);
			float cov = outer_cov < inner_cov ? outer_cov : inner_cov;
			blend_pixel(&row[px], argb, cov);
		}
	}
}

void ui_blit_round_rgb(ui_surface_t *s, int x, int y, int w, int h, float r,
                       const uint32_t *src_rgb, int src_w, int src_h)
{
	if (!s || !s->pixels || !src_rgb || w <= 0 || h <= 0 || src_w <= 0 || src_h <= 0)
		return;
	float max_r = (float)(w < h ? w : h) * 0.5f;
	if (r > max_r) r = max_r;
	if (r < 0.0f) r = 0.0f;

	float cx = (float)x + (float)w * 0.5f;
	float cy = (float)y + (float)h * 0.5f;
	float hx = (float)w * 0.5f;
	float hy = (float)h * 0.5f;

	int x0 = x < 0 ? 0 : x;
	int y0 = y < 0 ? 0 : y;
	int x1 = (x + w) > s->width ? s->width : (x + w);
	int y1 = (y + h) > s->height ? s->height : (y + h);

	for (int py = y0; py < y1; py++) {
		uint32_t *row = s->pixels + (size_t)py * (size_t)s->width;
		int sy = ((py - y) * src_h) / h;
		if (sy < 0) sy = 0;
		if (sy >= src_h) sy = src_h - 1;
		const uint32_t *srow = src_rgb + (size_t)sy * (size_t)src_w;
		float fy = (float)py + 0.5f;
		for (int px = x0; px < x1; px++) {
			float fx = (float)px + 0.5f;
			float d = sdf_round_box(fx, fy, cx, cy, hx, hy, r);
			if (d >= 0.5f) continue;
			float cov = clampf(0.5f - d, 0.0f, 1.0f);
			int sx = ((px - x) * src_w) / w;
			if (sx < 0) sx = 0;
			if (sx >= src_w) sx = src_w - 1;
			uint32_t col = 0xFF000000u | (srow[sx] & 0x00FFFFFFu);
			blend_pixel(&row[px], col, cov);
		}
	}
}

void ui_draw_shadow_round_rect(ui_surface_t *s, float x, float y, float w, float h,
                               float r, int spread, uint32_t shadow_argb)
{
	/* Shell window shadows are intentionally disabled (zero shadow halo). */
	(void)s; (void)x; (void)y; (void)w; (void)h;
	(void)r; (void)spread; (void)shadow_argb;
}

void ui_fill_circle(ui_surface_t *s, float cx, float cy, float r, uint32_t argb)
{
	if (!s || !s->pixels || r <= 0.0f) return;
	int x0 = (int)floorf(cx - r - 1.0f);
	int y0 = (int)floorf(cy - r - 1.0f);
	int x1 = (int)ceilf(cx + r + 1.0f);
	int y1 = (int)ceilf(cy + r + 1.0f);
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > s->width) x1 = s->width;
	if (y1 > s->height) y1 = s->height;

	for (int py = y0; py < y1; py++) {
		uint32_t *row = s->pixels + (size_t)py * (size_t)s->width;
		float dy = ((float)py + 0.5f) - cy;
		for (int px = x0; px < x1; px++) {
			float dx = ((float)px + 0.5f) - cx;
			float d = sqrtf(dx * dx + dy * dy) - r;
			if (d >= 0.5f) continue;
			float cov = clampf(0.5f - d, 0.0f, 1.0f);
			blend_pixel(&row[px], argb, cov);
		}
	}
}

void ui_stroke_circle(ui_surface_t *s, float cx, float cy, float r,
                      float thickness, uint32_t argb)
{
	if (!s || !s->pixels || r <= 0.0f || thickness <= 0.0f) return;
	float half = thickness * 0.5f;
	int x0 = (int)floorf(cx - r - half - 1.0f);
	int y0 = (int)floorf(cy - r - half - 1.0f);
	int x1 = (int)ceilf(cx + r + half + 1.0f);
	int y1 = (int)ceilf(cy + r + half + 1.0f);
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > s->width) x1 = s->width;
	if (y1 > s->height) y1 = s->height;

	for (int py = y0; py < y1; py++) {
		uint32_t *row = s->pixels + (size_t)py * (size_t)s->width;
		float dy = ((float)py + 0.5f) - cy;
		for (int px = x0; px < x1; px++) {
			float dx = ((float)px + 0.5f) - cx;
			float dist = fabsf(sqrtf(dx * dx + dy * dy) - r) - half;
			if (dist >= 0.5f) continue;
			float cov = clampf(0.5f - dist, 0.0f, 1.0f);
			blend_pixel(&row[px], argb, cov);
		}
	}
}

/* Fill Quadrant-2 (upper-left) quarter circle relative to bottom-right corner (cx, cy) */
void ui_fill_sector_q2(ui_surface_t *s, float cx, float cy, float r, uint32_t argb)
{
	if (!s || !s->pixels || r <= 0.0f) return;
	int x0 = (int)floorf(cx - r - 1.0f);
	int y0 = (int)floorf(cy - r - 1.0f);
	int x1 = (int)ceilf(cx + 1.0f);
	int y1 = (int)ceilf(cy + 1.0f);
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > s->width) x1 = s->width;
	if (y1 > s->height) y1 = s->height;

	for (int py = y0; py < y1; py++) {
		uint32_t *row = s->pixels + (size_t)py * (size_t)s->width;
		float fy = (float)py + 0.5f;
		if (fy > cy) continue;
		float dy = fy - cy;
		for (int px = x0; px < x1; px++) {
			float fx = (float)px + 0.5f;
			if (fx > cx) continue;
			float dx = fx - cx;
			float d = sqrtf(dx * dx + dy * dy) - r;
			if (d >= 0.5f) continue;
			float cov = clampf(0.5f - d, 0.0f, 1.0f);
			blend_pixel(&row[px], argb, cov);
		}
	}
}

void ui_stroke_arc_q2(ui_surface_t *s, float cx, float cy, float r,
                      float thickness, uint32_t argb, bool dashed)
{
	if (!s || !s->pixels || r <= 0.0f || thickness <= 0.0f) return;
	float half = thickness * 0.5f;
	int x0 = (int)floorf(cx - r - half - 1.0f);
	int y0 = (int)floorf(cy - r - half - 1.0f);
	int x1 = (int)ceilf(cx + 1.0f);
	int y1 = (int)ceilf(cy + 1.0f);
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > s->width) x1 = s->width;
	if (y1 > s->height) y1 = s->height;

	for (int py = y0; py < y1; py++) {
		uint32_t *row = s->pixels + (size_t)py * (size_t)s->width;
		float fy = (float)py + 0.5f;
		if (fy > cy) continue;
		float dy = fy - cy;
		for (int px = x0; px < x1; px++) {
			float fx = (float)px + 0.5f;
			if (fx > cx) continue;
			float dx = fx - cx;
			float dist = fabsf(sqrtf(dx * dx + dy * dy) - r) - half;
			if (dist >= 0.5f) continue;
			if (dashed) {
				/* Angle in Q2: dx <= 0, dy <= 0 -> atan2(-dy, -dx) in [0, pi/2] */
				float ang = atan2f(-dy, -dx);
				float arc_len = ang * r;
				float seg = fmodf(arc_len, 10.0f);
				if (seg > 5.0f) continue;
			}
			float cov = clampf(0.5f - dist, 0.0f, 1.0f);
			blend_pixel(&row[px], argb, cov);
		}
	}
}

/* UTF-8 decoder */
static uint32_t utf8_next(const char **p)
{
	const unsigned char *s = (const unsigned char *)*p;
	if (!*s) return 0;
	if (s[0] < 0x80) {
		*p += 1;
		return s[0];
	}
	if ((s[0] & 0xE0) == 0xC0 && s[1]) {
		*p += 2;
		return ((uint32_t)(s[0] & 0x1F) << 6) | (uint32_t)(s[1] & 0x3F);
	}
	if ((s[0] & 0xF0) == 0xE0 && s[1] && s[2]) {
		*p += 3;
		return ((uint32_t)(s[0] & 0x0F) << 12) |
		       ((uint32_t)(s[1] & 0x3F) << 6) |
		       (uint32_t)(s[2] & 0x3F);
	}
	if ((s[0] & 0xF8) == 0xF0 && s[1] && s[2] && s[3]) {
		*p += 4;
		return ((uint32_t)(s[0] & 0x07) << 18) |
		       ((uint32_t)(s[1] & 0x3F) << 12) |
		       ((uint32_t)(s[2] & 0x3F) << 6) |
		       (uint32_t)(s[3] & 0x3F);
	}
	*p += 1;
	return 0xFFFD;
}

int ui_measure_text(struct fcft_font *font, const char *text)
{
	if (!font || !text) return 0;
	int w = 0;
	const char *p = text;
	uint32_t cp;
	while ((cp = utf8_next(&p)) != 0) {
		const struct fcft_glyph *g = fcft_rasterize_char_utf32(font, cp, FCFT_SUBPIXEL_NONE);
		if (g) w += g->advance.x;
	}
	return w;
}

int ui_draw_text(ui_surface_t *s, struct fcft_font *font,
                 int x, int y_baseline, uint32_t argb, const char *text)
{
	if (!s || !s->img || !font || !text || !*text) return 0;
	pixman_color_t pcol = argb_to_pixman(argb);
	pixman_image_t *src = pixman_image_create_solid_fill(&pcol);
	if (!src) return 0;

	int pen_x = x;
	const char *p = text;
	uint32_t cp;
	while ((cp = utf8_next(&p)) != 0) {
		const struct fcft_glyph *g = fcft_rasterize_char_utf32(font, cp, FCFT_SUBPIXEL_NONE);
		if (!g) continue;
		if (g->pix) {
			int gx = pen_x + g->x;
			int gy = y_baseline - g->y;
			if (g->is_color_glyph) {
				pixman_image_composite32(PIXMAN_OP_OVER, g->pix, NULL, s->img,
				                         0, 0, 0, 0, gx, gy, g->width, g->height);
			} else {
				pixman_image_composite32(PIXMAN_OP_OVER, src, g->pix, s->img,
				                         0, 0, 0, 0, gx, gy, g->width, g->height);
			}
		}
		pen_x += g->advance.x;
	}
	pixman_image_unref(src);
	return pen_x - x;
}

int ui_draw_text_ellipsize(ui_surface_t *s, struct fcft_font *font,
                           int x, int y_baseline, int max_w,
                           uint32_t argb, const char *text)
{
	if (!text || !*text || max_w <= 0) return 0;
	if (ui_measure_text(font, text) <= max_w)
		return ui_draw_text(s, font, x, y_baseline, argb, text);

	int ell_w = ui_measure_text(font, "...");
	if (ell_w >= max_w) return 0;

	char buf[256];
	size_t len = 0;
	int w = 0;
	const char *p = text;
	while (*p && len + 8 < sizeof(buf)) {
		const char *prev = p;
		uint32_t cp = utf8_next(&p);
		const struct fcft_glyph *g = fcft_rasterize_char_utf32(font, cp, FCFT_SUBPIXEL_NONE);
		int adv = g ? g->advance.x : 0;
		if (w + adv + ell_w > max_w) break;
		size_t n = (size_t)(p - prev);
		memcpy(buf + len, prev, n);
		len += n;
		w += adv;
	}
	memcpy(buf + len, "...", 4);
	return ui_draw_text(s, font, x, y_baseline, argb, buf);
}

int ui_draw_glyph_centered(ui_surface_t *s, struct fcft_font *font,
                           float cx, float cy, uint32_t argb, uint32_t codepoint)
{
	if (!s || !s->img || !font || codepoint == 0) return 0;
	const struct fcft_glyph *g = fcft_rasterize_char_utf32(font, codepoint, FCFT_SUBPIXEL_NONE);
	if (!g || !g->pix) return 0;

	pixman_color_t pcol = argb_to_pixman(argb);
	pixman_image_t *src = pixman_image_create_solid_fill(&pcol);
	if (!src) return 0;

	int gx = (int)floorf(cx - (float)g->width * 0.5f + 0.5f);
	int gy = (int)floorf(cy - (float)g->height * 0.5f + 0.5f);
	if (g->is_color_glyph) {
		pixman_image_composite32(PIXMAN_OP_OVER, g->pix, NULL, s->img,
		                         0, 0, 0, 0, gx, gy, g->width, g->height);
	} else {
		pixman_image_composite32(PIXMAN_OP_OVER, src, g->pix, s->img,
		                         0, 0, 0, 0, gx, gy, g->width, g->height);
	}
	pixman_image_unref(src);
	return g->advance.x;
}

bool ui_surface_write_png(const ui_surface_t *s, const char *path)
{
	if (!s || !s->pixels || !path) return false;
	FILE *fp = fopen(path, "wb");
	if (!fp) return false;

	png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
	if (!png) {
		fclose(fp);
		return false;
	}
	png_infop info = png_create_info_struct(png);
	if (!info) {
		png_destroy_write_struct(&png, NULL);
		fclose(fp);
		return false;
	}
	if (setjmp(png_jmpbuf(png))) {
		png_destroy_write_struct(&png, &info);
		fclose(fp);
		return false;
	}

	png_init_io(png, fp);
	png_set_IHDR(png, info, (png_uint_32)s->width, (png_uint_32)s->height,
	             8, PNG_COLOR_TYPE_RGBA, PNG_INTERLACE_NONE,
	             PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
	png_write_info(png, info);

	uint8_t *rowbuf = malloc((size_t)s->width * 4u);
	if (!rowbuf) {
		png_destroy_write_struct(&png, &info);
		fclose(fp);
		return false;
	}

	for (int y = 0; y < s->height; y++) {
		const uint32_t *src = s->pixels + (size_t)y * (size_t)s->width;
		for (int x = 0; x < s->width; x++) {
			uint32_t p = src[x];
			uint32_t a = (p >> 24) & 0xFFu;
			uint32_t r = (p >> 16) & 0xFFu;
			uint32_t g = (p >> 8) & 0xFFu;
			uint32_t b = p & 0xFFu;
			/* Un-premultiply for standard PNG RGBA */
			if (a > 0 && a < 255) {
				r = (r * 255u + a / 2u) / a;
				g = (g * 255u + a / 2u) / a;
				b = (b * 255u + a / 2u) / a;
				if (r > 255u) r = 255u;
				if (g > 255u) g = 255u;
				if (b > 255u) b = 255u;
			}
			rowbuf[x * 4 + 0] = (uint8_t)r;
			rowbuf[x * 4 + 1] = (uint8_t)g;
			rowbuf[x * 4 + 2] = (uint8_t)b;
			rowbuf[x * 4 + 3] = (uint8_t)a;
		}
		png_write_row(png, rowbuf);
	}

	free(rowbuf);
	png_write_end(png, NULL);
	png_destroy_write_struct(&png, &info);
	fclose(fp);
	return true;
}
