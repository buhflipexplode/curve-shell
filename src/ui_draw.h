/* SPDX-License-Identifier: 0BSD */
#ifndef CURVE_SHELL_UI_DRAW_H
#define CURVE_SHELL_UI_DRAW_H

#include <fcft/fcft.h>
#include <pixman.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct ui_fonts {
	struct fcft_font *sans;       /* 12px UI regular */
	struct fcft_font *sans_bold;  /* 12px UI semibold/bold */
	struct fcft_font *sans_sm;    /* 10.5px subtitle/metadata */
	struct fcft_font *mono;       /* 11px tabular monospace */
	struct fcft_font *icon;       /* 15px Pebble icon */
	struct fcft_font *icon_lg;    /* 18px Pebble icon */
} ui_fonts_t;

typedef struct ui_surface {
	uint32_t *pixels; /* premultiplied ARGB32 (PIXMAN_a8r8g8b8) */
	int width;
	int height;
	int stride;       /* bytes per row */
	pixman_image_t *img;
} ui_surface_t;

/* Initialize/destroy font set via fcft (Inter/DejaVu Sans + JetBrains Mono + Pebble) */
bool ui_fonts_init(ui_fonts_t *f);
void ui_fonts_fini(ui_fonts_t *f);

/* Surface management */
bool ui_surface_init(ui_surface_t *s, uint32_t *pixels, int w, int h);
void ui_surface_fini(ui_surface_t *s);
void ui_clear(ui_surface_t *s, uint32_t argb);
void ui_clear_rect(ui_surface_t *s, int x, int y, int w, int h);

/* Anti-aliased pixel blending & vector primitives */
void ui_fill_rect(ui_surface_t *s, int x, int y, int w, int h, uint32_t argb);
void ui_blit_round_rgb(ui_surface_t *s, int x, int y, int w, int h, float r,
                       const uint32_t *src_rgb, int src_w, int src_h);
/* Bilinear premultiplied ARGB32 icon blit with opacity (0..1) and optional vertical clip */
void ui_blit_rgba_scaled(ui_surface_t *s, int dx, int dy, int dw, int dh,
                         const uint32_t *src_premul, int src_w, int src_h,
                         float opacity, int clip_y0, int clip_y1);
void ui_fill_round_rect(ui_surface_t *s, float x, float y, float w, float h,
                        float r, uint32_t argb);
void ui_stroke_round_rect(ui_surface_t *s, float x, float y, float w, float h,
                          float r, float thickness, uint32_t argb);
void ui_draw_shadow_round_rect(ui_surface_t *s, float x, float y, float w, float h,
                               float r, int spread, uint32_t shadow_argb);
void ui_fill_circle(ui_surface_t *s, float cx, float cy, float r, uint32_t argb);
void ui_stroke_circle(ui_surface_t *s, float cx, float cy, float r,
                      float thickness, uint32_t argb);

/* Arc primitives for Bottom-Right Radial Corner Dock (angles in degrees,
 * standard screen coords where 0=right, 90=down, 180=left, 270=up;
 * Quadrant 2 of bottom-right corner spans 180..270 in screen coords,
 * i.e. 90..180 in mathematical top-left quadrant!). */
void ui_fill_sector_q2(ui_surface_t *s, float cx, float cy, float r, uint32_t argb);
void ui_stroke_arc_q2(ui_surface_t *s, float cx, float cy, float r,
                      float thickness, uint32_t argb, bool dashed);

/* Text & glyph rendering via fcft + pixman */
int ui_measure_text(struct fcft_font *font, const char *text);
int ui_draw_text(ui_surface_t *s, struct fcft_font *font,
                 int x, int y_baseline, uint32_t argb, const char *text);
int ui_draw_text_ellipsize(ui_surface_t *s, struct fcft_font *font,
                           int x, int y_baseline, int max_w,
                           uint32_t argb, const char *text);
int ui_draw_glyph_centered(ui_surface_t *s, struct fcft_font *font,
                           float cx, float cy, uint32_t argb, uint32_t codepoint);

/* Write surface to PNG (for --render-proof and tests) */
bool ui_surface_write_png(const ui_surface_t *s, const char *path);

#endif /* CURVE_SHELL_UI_DRAW_H */
