/* SPDX-License-Identifier: 0BSD */
#include "backend.h"
#include "x11_cursor.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <xcb/randr.h>
#include <xcb/shape.h>
#include <xcb/xcb.h>
#include <xcb/xcb_keysyms.h>
#include <xkbcommon/xkbcommon-keysyms.h>

static volatile sig_atomic_t g_x11_stop = 0;

static void on_x11_sig(int sig)
{
	(void)sig;
	g_x11_stop = 1;
}

typedef struct x11_ctx {
	xcb_connection_t *conn;
	xcb_screen_t *screen;
	xcb_key_symbols_t *keysyms;
	xcb_gcontext_t gc;
	xcb_cursor_t cursor;

	int scr_w;
	int scr_h;
	uint8_t depth;
	bool has_shape;
	bool has_randr;

	xcb_atom_t atom_xrootpmap;
	xcb_atom_t atom_esetroot;
	xcb_atom_t atom_net_active_win;

	/* Offscreen backbuffer pixmap for atomic tear-free xcb_copy_area blits */
	xcb_pixmap_t back_pmap;
	int back_w;
	int back_h;

	/* Popover override-redirect window */
	xcb_window_t pop_win;
	xcb_window_t saved_focus_win;
	bool pop_mapped;
	bool pop_kb_grabbed;
	int card_x, card_y, card_w, card_h;
	int prev_pop_x, prev_pop_y, prev_pop_w, prev_pop_h;
	uint32_t *pop_pixels;
	uint32_t *pop_bg;
	int pop_cap;

	/* Unified 3-Mode Dock override-redirect window (Corner & Right-Edge Vertical) */
	xcb_window_t dock_win;
	bool dock_mapped;
	dock_mode_t prev_dock_mode;
	int dock_x, dock_y, dock_w, dock_h;
	int prev_dock_x, prev_dock_y, prev_dock_w, prev_dock_h;
	bool prev_dock_ctx_open;
	int prev_dock_ctx_x, prev_dock_ctx_y;
	int prev_dock_hover_idx;
	bool prev_vdock_tucked;
	uint32_t *dock_pixels;
	int dock_pixels_cap;
	uint32_t *dock_bg_cache; /* cached wallpaper patch matching current dock rect */
	int dock_bg_cap;
	int dock_bg_rx, dock_bg_ry, dock_bg_w, dock_bg_h;
	int dock_bg_mon_x, dock_bg_mon_y, dock_bg_mon_w, dock_bg_mon_h;
	bool dock_bg_valid;
	bool was_dock_expanded;
	bool dock_opened_outside;
	uint16_t prev_dock_btn_mask;

	/* Notification toast override-redirect window (X11 server mode) */
	xcb_window_t toast_win;
	bool toast_mapped;
	int toast_x, toast_y, toast_w, toast_h;
	uint32_t *toast_pixels;
	uint32_t *toast_bg;

	uint64_t last_bg_poll_ms;
	uint64_t last_cursor_poll_ms;
	time_t last_theme_mtime;
	time_t last_dock_conf_mtime;
	int wm_sub_fd;
	char wm_sub_buf[8192];
	size_t wm_sub_len;

	shell_state_t *st;
	const ui_fonts_t *fonts;
	const backend_opts_t *opts;
	bool quit;
} x11_ctx_t;

static xcb_atom_t intern_atom(xcb_connection_t *conn, const char *name)
{
	xcb_intern_atom_cookie_t ck = xcb_intern_atom(conn, 0, (uint16_t)strlen(name), name);
	xcb_intern_atom_reply_t *rep = xcb_intern_atom_reply(conn, ck, NULL);
	if (!rep) return XCB_ATOM_NONE;
	xcb_atom_t a = rep->atom;
	free(rep);
	return a;
}

static xcb_pixmap_t query_root_wallpaper_pixmap(x11_ctx_t *ctx)
{
	xcb_atom_t atoms[2] = { ctx->atom_xrootpmap, ctx->atom_esetroot };
	for (int i = 0; i < 2; i++) {
		if (atoms[i] == XCB_ATOM_NONE) continue;
		xcb_get_property_cookie_t ck = xcb_get_property(
			ctx->conn, 0, ctx->screen->root, atoms[i], XCB_ATOM_PIXMAP, 0, 1);
		xcb_get_property_reply_t *rep = xcb_get_property_reply(ctx->conn, ck, NULL);
		if (rep) {
			xcb_pixmap_t pmap = XCB_NONE;
			if (rep->type == XCB_ATOM_PIXMAP && rep->format == 32 &&
			    xcb_get_property_value_length(rep) >= 4) {
				pmap = *(const xcb_pixmap_t *)xcb_get_property_value(rep);
			}
			free(rep);
			if (pmap != XCB_NONE)
				return pmap;
		}
	}
	return XCB_NONE;
}

/* Sample a (w x h) region at root coordinates (rx, ry) from _XROOTPMAP_ID
 * (or fallback drawable) into 0xFFRRGGBB pixels. */
static bool sample_drawable_rect(x11_ctx_t *ctx, xcb_drawable_t draw,
                                 int rx, int ry, int w, int h,
                                 uint32_t *out_rgb, uint32_t fallback_rgb)
{
	if (!out_rgb || w <= 0 || h <= 0) return false;
	for (int i = 0; i < w * h; i++)
		out_rgb[i] = 0xFF000000u | (fallback_rgb & 0x00FFFFFFu);

	if (draw == XCB_NONE) return false;

	/* Clamp sample region strictly inside screen bounds so X11 never returns BadMatch */
	int sx0 = rx < 0 ? 0 : rx;
	int sy0 = ry < 0 ? 0 : ry;
	int sx1 = (rx + w) > ctx->scr_w ? ctx->scr_w : (rx + w);
	int sy1 = (ry + h) > ctx->scr_h ? ctx->scr_h : (ry + h);
	int sw = sx1 - sx0;
	int sh = sy1 - sy0;
	if (sw <= 0 || sh <= 0) return false;

	xcb_get_image_cookie_t ck = xcb_get_image(
		ctx->conn, XCB_IMAGE_FORMAT_Z_PIXMAP, draw,
		(int16_t)sx0, (int16_t)sy0, (uint16_t)sw, (uint16_t)sh, ~0u);
	xcb_get_image_reply_t *rep = xcb_get_image_reply(ctx->conn, ck, NULL);
	if (!rep) return false;

	const uint8_t *data = xcb_get_image_data(rep);
	int len = xcb_get_image_data_length(rep);
	int stride = sh > 0 ? (len / sh) : 0;
	bool ok = false;

	if (data && stride >= sw * 4) {
		for (int y = 0; y < sh; y++) {
			const uint8_t *srow = data + (size_t)y * (size_t)stride;
			uint32_t *drow = out_rgb + (size_t)(sy0 - ry + y) * (size_t)w + (size_t)(sx0 - rx);
			for (int x = 0; x < sw; x++) {
				uint32_t b = srow[x * 4 + 0];
				uint32_t g = srow[x * 4 + 1];
				uint32_t r = srow[x * 4 + 2];
				drow[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
			}
		}
		ok = true;
	} else if (data && stride >= sw * 3) {
		for (int y = 0; y < sh; y++) {
			const uint8_t *srow = data + (size_t)y * (size_t)stride;
			uint32_t *drow = out_rgb + (size_t)(sy0 - ry + y) * (size_t)w + (size_t)(sx0 - rx);
			for (int x = 0; x < sw; x++) {
				uint32_t b = srow[x * 3 + 0];
				uint32_t g = srow[x * 3 + 1];
				uint32_t r = srow[x * 3 + 2];
				drow[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
			}
		}
		ok = true;
	}

	free(rep);
	return ok;
}

/* Determine active monitor geometry on X11 (via curvewm-ctl status or XRandR fallback) */
static void x11_get_active_monitor(x11_ctx_t *ctx, int *mx, int *my, int *mw, int *mh)
{
	if (ctx->st->wm.has_active_output_geom &&
	    ctx->st->wm.active_out_w > 0 && ctx->st->wm.active_out_h > 0) {
		*mx = ctx->st->wm.active_out_x;
		*my = ctx->st->wm.active_out_y;
		*mw = ctx->st->wm.active_out_w;
		*mh = ctx->st->wm.active_out_h;
		return;
	}

	if (ctx->has_randr) {
		int px = ctx->scr_w / 2, py = ctx->scr_h / 2;
		xcb_query_pointer_reply_t *prep = xcb_query_pointer_reply(
			ctx->conn, xcb_query_pointer(ctx->conn, ctx->screen->root), NULL);
		if (prep) {
			px = prep->root_x;
			py = prep->root_y;
			free(prep);
		}

		xcb_randr_get_screen_resources_current_reply_t *res =
			xcb_randr_get_screen_resources_current_reply(
				ctx->conn,
				xcb_randr_get_screen_resources_current(ctx->conn, ctx->screen->root),
				NULL);
		if (res) {
			int nc = xcb_randr_get_screen_resources_current_crtcs_length(res);
			xcb_randr_crtc_t *crtcs = xcb_randr_get_screen_resources_current_crtcs(res);
			bool found = false;
			int first_x = 0, first_y = 0, first_w = 0, first_h = 0;
			for (int i = 0; i < nc; i++) {
				xcb_randr_get_crtc_info_reply_t *ci = xcb_randr_get_crtc_info_reply(
					ctx->conn, xcb_randr_get_crtc_info(ctx->conn, crtcs[i], XCB_CURRENT_TIME), NULL);
				if (!ci) continue;
				if (ci->width > 0 && ci->height > 0 && ci->num_outputs > 0) {
					if (first_w == 0) {
						first_x = ci->x; first_y = ci->y;
						first_w = ci->width; first_h = ci->height;
					}
					if (px >= ci->x && px < ci->x + (int)ci->width &&
					    py >= ci->y && py < ci->y + (int)ci->height) {
						*mx = ci->x; *my = ci->y;
						*mw = ci->width; *mh = ci->height;
						found = true;
						free(ci);
						break;
					}
				}
				free(ci);
			}
			free(res);
			if (found) return;
			if (first_w > 0 && first_h > 0) {
				*mx = first_x; *my = first_y;
				*mw = first_w; *mh = first_h;
				return;
			}
		}
	}

	*mx = 0;
	*my = 0;
	*mw = ctx->scr_w;
	*mh = ctx->scr_h;
}

/* Refresh the wallpaper cache for the active dock region (rx, ry, bw, bh). */
static void x11_refresh_dock_bg_cache(x11_ctx_t *ctx, int rx, int ry, int bw, int bh,
                                      int mon_x, int mon_y, int mon_w, int mon_h,
                                      bool allow_root_fallback)
{
	if (bw <= 0 || bh <= 0) return;
	int need = bw * bh;
	if (need > ctx->dock_bg_cap) {
		free(ctx->dock_bg_cache);
		ctx->dock_bg_cache = malloc((size_t)need * sizeof(uint32_t));
		ctx->dock_bg_cap = ctx->dock_bg_cache ? need : 0;
	}
	if (!ctx->dock_bg_cache) return;
	const curve_theme_t *t = shell_state_theme(ctx->st);

	xcb_pixmap_t pmap = query_root_wallpaper_pixmap(ctx);
	if (pmap != XCB_NONE) {
		if (sample_drawable_rect(ctx, pmap, rx, ry, bw, bh,
		                         ctx->dock_bg_cache, t->bg_popover)) {
			ctx->dock_bg_rx = rx;
			ctx->dock_bg_ry = ry;
			ctx->dock_bg_w = bw;
			ctx->dock_bg_h = bh;
			ctx->dock_bg_mon_x = mon_x;
			ctx->dock_bg_mon_y = mon_y;
			ctx->dock_bg_mon_w = mon_w;
			ctx->dock_bg_mon_h = mon_h;
			ctx->dock_bg_valid = true;
			return;
		}
	}

	if (allow_root_fallback && !ctx->dock_mapped) {
		if (sample_drawable_rect(ctx, ctx->screen->root, rx, ry, bw, bh,
		                         ctx->dock_bg_cache, t->bg_popover)) {
			ctx->dock_bg_rx = rx;
			ctx->dock_bg_ry = ry;
			ctx->dock_bg_w = bw;
			ctx->dock_bg_h = bh;
			ctx->dock_bg_mon_x = mon_x;
			ctx->dock_bg_mon_y = mon_y;
			ctx->dock_bg_mon_w = mon_w;
			ctx->dock_bg_mon_h = mon_h;
			ctx->dock_bg_valid = true;
			return;
		}
	}

	for (int i = 0; i < need; i++)
		ctx->dock_bg_cache[i] = t->bg_popover | 0xFF000000u;
	ctx->dock_bg_rx = rx;
	ctx->dock_bg_ry = ry;
	ctx->dock_bg_w = bw;
	ctx->dock_bg_h = bh;
	ctx->dock_bg_mon_x = mon_x;
	ctx->dock_bg_mon_y = mon_y;
	ctx->dock_bg_mon_w = mon_w;
	ctx->dock_bg_mon_h = mon_h;
	ctx->dock_bg_valid = true;
}

/* Apply YXBanded XShape BOUNDING and INPUT rectangles derived from alpha >= 16.
 * Eliminates rectangular X11 window occlusion and passes outside clicks through! */
static void x11_apply_window_shape(x11_ctx_t *ctx, xcb_window_t win,
                                   const uint32_t *premul_pixels, int w, int h,
                                   bool add_corner_hotzone)
{
	if (!ctx->has_shape || !premul_pixels || w <= 0 || h <= 0)
		return;

	size_t cap = (size_t)h * 4u + 8u;
	xcb_rectangle_t *rects = malloc(cap * sizeof(xcb_rectangle_t));
	if (!rects) return;

	uint32_t n = 0;
	for (int y = 0; y < h; y++) {
		const uint32_t *row = premul_pixels + (size_t)y * (size_t)w;
		int x = 0;
		while (x < w) {
			while (x < w && ((row[x] >> 24) & 0xFFu) < 16u)
				x++;
			if (x >= w) break;
			int x0 = x;
			while (x < w && ((row[x] >> 24) & 0xFFu) >= 16u)
				x++;
			if (n < cap) {
				rects[n].x = (int16_t)x0;
				rects[n].y = (int16_t)y;
				rects[n].width = (uint16_t)(x - x0);
				rects[n].height = 1;
				n++;
			}
		}
	}

	/* Include 2x2 corner hotzone in BOTH BOUNDING and INPUT shapes (X11 clips
	 * effective input to BOUNDING intersect INPUT; those 4 pixels are wallpaper-sampled
	 * so they are visually seamless while allowing fast corner slams to (SW-1, SH-1)!). */
	if (add_corner_hotzone && w >= 4 && h >= 4 && n < cap) {
		rects[n].x = (int16_t)(w - 3);
		rects[n].y = (int16_t)(h - 3);
		rects[n].width = 3;
		rects[n].height = 3;
		n++;
	}
	xcb_shape_rectangles(ctx->conn, XCB_SHAPE_SO_SET, XCB_SHAPE_SK_BOUNDING,
	                     XCB_CLIP_ORDERING_UNSORTED, win, 0, 0, n, rects);
	xcb_shape_rectangles(ctx->conn, XCB_SHAPE_SO_SET, XCB_SHAPE_SK_INPUT,
	                     XCB_CLIP_ORDERING_UNSORTED, win, 0, 0, n, rects);
	free(rects);
}

/* Composite premultiplied ARGB pixels over sampled wallpaper backdrop (or opaque fallback),
 * upload to offscreen back_pmap, and atomically blit via xcb_copy_area. */
static void blit_composited_to_window(x11_ctx_t *ctx, xcb_window_t win,
                                      uint32_t *pixels, const uint32_t *bg_pixels,
                                      int bg_stride, int w, int h, uint32_t fallback_bg)
{
	if (!pixels || w <= 0 || h <= 0) return;
	uint32_t fbr = (fallback_bg >> 16) & 0xFFu;
	uint32_t fbg = (fallback_bg >> 8) & 0xFFu;
	uint32_t fbb = fallback_bg & 0xFFu;

	if (ctx->depth == 24) {
		for (int y = 0; y < h; y++) {
			uint32_t *row = pixels + (size_t)y * (size_t)w;
			const uint32_t *brow = bg_pixels ? (bg_pixels + (size_t)y * (size_t)bg_stride) : NULL;
			for (int x = 0; x < w; x++) {
				uint32_t p = row[x];
				uint32_t a = (p >> 24) & 0xFFu;
				if (a < 255u) {
					uint32_t br = brow ? ((brow[x] >> 16) & 0xFFu) : fbr;
					uint32_t bg = brow ? ((brow[x] >> 8) & 0xFFu)  : fbg;
					uint32_t bb = brow ? (brow[x] & 0xFFu)         : fbb;
					uint32_t r = (p >> 16) & 0xFFu;
					uint32_t g = (p >> 8) & 0xFFu;
					uint32_t b = p & 0xFFu;
					uint32_t inv = 255u - a;
					r = r + (br * inv + 127u) / 255u;
					g = g + (bg * inv + 127u) / 255u;
					b = b + (bb * inv + 127u) / 255u;
					if (r > 255u) r = 255u;
					if (g > 255u) g = 255u;
					if (b > 255u) b = 255u;
					row[x] = (0xFFu << 24) | (r << 16) | (g << 8) | b;
				}
			}
		}
	}

	if (ctx->back_w < w || ctx->back_h < h) {
		if (ctx->back_pmap)
			xcb_free_pixmap(ctx->conn, ctx->back_pmap);
		ctx->back_w = w > 384 ? w : 384;
		ctx->back_h = h > 420 ? h : 420;
		ctx->back_pmap = xcb_generate_id(ctx->conn);
		xcb_create_pixmap(ctx->conn, ctx->depth, ctx->back_pmap, ctx->screen->root,
		                  (uint16_t)ctx->back_w, (uint16_t)ctx->back_h);
	}

	int band_rows = 64;
	for (int y = 0; y < h; y += band_rows) {
		int rows = (y + band_rows <= h) ? band_rows : (h - y);
		xcb_put_image(ctx->conn, XCB_IMAGE_FORMAT_Z_PIXMAP, ctx->back_pmap, ctx->gc,
		              (uint16_t)w, (uint16_t)rows, 0, (int16_t)y, 0, ctx->depth,
		              (uint32_t)(w * rows * 4),
		              (const uint8_t *)(pixels + (size_t)y * (size_t)w));
	}
	/* Single atomic server-side copy prevents any band-upload tearing on hover */
	xcb_copy_area(ctx->conn, ctx->back_pmap, win, ctx->gc,
	              0, 0, 0, 0, (uint16_t)w, (uint16_t)h);
	xcb_flush(ctx->conn);
}

static void x11_save_prev_focus(x11_ctx_t *ctx)
{
	xcb_get_input_focus_reply_t *rep = xcb_get_input_focus_reply(
		ctx->conn, xcb_get_input_focus(ctx->conn), NULL);
	if (!rep)
		return;
	if (rep->focus != ctx->pop_win && rep->focus != ctx->dock_win &&
	    rep->focus != ctx->toast_win)
		ctx->saved_focus_win = rep->focus;
	free(rep);
}

static void x11_restore_prev_focus(x11_ctx_t *ctx)
{
	if (ctx->saved_focus_win != XCB_NONE &&
	    ctx->saved_focus_win != XCB_INPUT_FOCUS_POINTER_ROOT) {
		xcb_void_cookie_t ck = xcb_set_input_focus_checked(
			ctx->conn, XCB_INPUT_FOCUS_POINTER_ROOT,
			ctx->saved_focus_win, XCB_CURRENT_TIME);
		xcb_generic_error_t *err = xcb_request_check(ctx->conn, ck);
		if (err) {
			free(err);
			xcb_set_input_focus(ctx->conn, XCB_INPUT_FOCUS_POINTER_ROOT,
			                    XCB_INPUT_FOCUS_POINTER_ROOT, XCB_CURRENT_TIME);
		}
	}
	ctx->saved_focus_win = XCB_NONE;
}

static void x11_acquire_pop_keyboard(x11_ctx_t *ctx, bool need_kb)
{
	if (!ctx->keysyms)
		ctx->keysyms = xcb_key_symbols_alloc(ctx->conn);

	/* Ensure pop_win holds X11 input focus immediately (even across VT switch
	 * or while a passive WM shortcut grab is still releasing). */
	xcb_set_input_focus(ctx->conn, XCB_INPUT_FOCUS_POINTER_ROOT,
	                    ctx->pop_win, XCB_CURRENT_TIME);

	if (need_kb) {
		if (!ctx->pop_kb_grabbed) {
			xcb_grab_keyboard_cookie_t gck = xcb_grab_keyboard(
				ctx->conn, 1, ctx->pop_win, XCB_CURRENT_TIME,
				XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
			xcb_grab_keyboard_reply_t *grep = xcb_grab_keyboard_reply(
				ctx->conn, gck, NULL);
			ctx->pop_kb_grabbed = (grep && grep->status == XCB_GRAB_STATUS_SUCCESS);
			free(grep);
		}
	} else if (ctx->pop_kb_grabbed) {
		xcb_ungrab_keyboard(ctx->conn, XCB_CURRENT_TIME);
		ctx->pop_kb_grabbed = false;
	}
	xcb_flush(ctx->conn);
}

static void x11_pop_hide(x11_ctx_t *ctx)
{
	if (ctx->pop_mapped) {
		xcb_ungrab_pointer(ctx->conn, XCB_CURRENT_TIME);
		if (ctx->pop_kb_grabbed) {
			xcb_ungrab_keyboard(ctx->conn, XCB_CURRENT_TIME);
			ctx->pop_kb_grabbed = false;
		}
		xcb_unmap_window(ctx->conn, ctx->pop_win);
		x11_restore_prev_focus(ctx);
		xcb_flush(ctx->conn);
		ctx->pop_mapped = false;
	} else if (ctx->pop_kb_grabbed) {
		xcb_ungrab_keyboard(ctx->conn, XCB_CURRENT_TIME);
		x11_restore_prev_focus(ctx);
		xcb_flush(ctx->conn);
		ctx->pop_kb_grabbed = false;
	}
	ctx->st->active_view = VIEW_NONE;
}

static void x11_pop_render(x11_ctx_t *ctx)
{
	if (ctx->st->active_view == VIEW_NONE) {
		x11_pop_hide(ctx);
		return;
	}

	int mon_x = 0, mon_y = 0, mon_w = ctx->scr_w, mon_h = ctx->scr_h;
	x11_get_active_monitor(ctx, &mon_x, &mon_y, &mon_w, &mon_h);

	int rel_x = 0, rel_y = 0;
	view_card_rect(ctx->st, mon_w, mon_h,
	               &rel_x, &rel_y, &ctx->card_w, &ctx->card_h);
	ctx->card_x = mon_x + rel_x;
	ctx->card_y = mon_y + rel_y;
	if (ctx->card_w <= 0 || ctx->card_h <= 0) return;

	int need = ctx->card_w * ctx->card_h;
	if (need > ctx->pop_cap) {
		free(ctx->pop_pixels);
		free(ctx->pop_bg);
		ctx->pop_pixels = malloc((size_t)need * sizeof(uint32_t));
		ctx->pop_bg = malloc((size_t)need * sizeof(uint32_t));
		ctx->pop_cap = (ctx->pop_pixels && ctx->pop_bg) ? need : 0;
	}
	if (!ctx->pop_pixels || !ctx->pop_bg) return;

	bool geom_changed = (!ctx->pop_mapped ||
	                     ctx->card_x != ctx->prev_pop_x ||
	                     ctx->card_y != ctx->prev_pop_y ||
	                     ctx->card_w != ctx->prev_pop_w ||
	                     ctx->card_h != ctx->prev_pop_h);

	const curve_theme_t *t = shell_state_theme(ctx->st);

	if (geom_changed) {
		/* Sample underlying wallpaper for clean rounded corners */
		xcb_pixmap_t pmap = query_root_wallpaper_pixmap(ctx);
		if (pmap != XCB_NONE) {
			sample_drawable_rect(ctx, pmap, ctx->card_x, ctx->card_y,
			                     ctx->card_w, ctx->card_h, ctx->pop_bg, t->bg_popover);
		} else if (!ctx->pop_mapped) {
			sample_drawable_rect(ctx, ctx->screen->root, ctx->card_x, ctx->card_y,
			                     ctx->card_w, ctx->card_h, ctx->pop_bg, t->bg_popover);
		} else {
			for (int i = 0; i < need; i++)
				ctx->pop_bg[i] = t->bg_popover | 0xFF000000u;
		}

		uint32_t vals[5] = {
			(uint32_t)ctx->card_x, (uint32_t)ctx->card_y,
			(uint32_t)ctx->card_w, (uint32_t)ctx->card_h,
			XCB_STACK_MODE_ABOVE
		};
		xcb_configure_window(ctx->conn, ctx->pop_win,
		                     XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
		                     XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT |
		                     XCB_CONFIG_WINDOW_STACK_MODE, vals);
		ctx->prev_pop_x = ctx->card_x;
		ctx->prev_pop_y = ctx->card_y;
		ctx->prev_pop_w = ctx->card_w;
		ctx->prev_pop_h = ctx->card_h;
	}

	ui_surface_t surf;
	if (ui_surface_init(&surf, ctx->pop_pixels, ctx->card_w, ctx->card_h)) {
		ui_clear(&surf, 0x00000000u);
		view_render_popover(ctx->st, &surf, ctx->fonts, 0, 0);
		ui_surface_fini(&surf);

		if (geom_changed) {
			x11_apply_window_shape(ctx, ctx->pop_win, ctx->pop_pixels,
			                       ctx->card_w, ctx->card_h, false);
		}

		bool need_kb = view_needs_text_input(ctx->st->active_view);
		if (!ctx->pop_mapped) {
			x11_save_prev_focus(ctx);
			xcb_map_window(ctx->conn, ctx->pop_win);
			xcb_grab_pointer(ctx->conn, 1, ctx->pop_win,
			                 XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_BUTTON_RELEASE |
			                 XCB_EVENT_MASK_POINTER_MOTION,
			                 XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC,
			                 XCB_NONE, ctx->cursor, XCB_CURRENT_TIME);
			ctx->pop_mapped = true;
			x11_acquire_pop_keyboard(ctx, need_kb);
		} else {
			x11_acquire_pop_keyboard(ctx, need_kb);
		}

		blit_composited_to_window(ctx, ctx->pop_win, ctx->pop_pixels,
		                          ctx->pop_bg, ctx->card_w,
		                          ctx->card_w, ctx->card_h, t->bg_popover);
	}
	ctx->st->want_redraw = false;
}

static void x11_dock_hide(x11_ctx_t *ctx)
{
	if (ctx->dock_win && ctx->dock_mapped) {
		xcb_unmap_window(ctx->conn, ctx->dock_win);
		xcb_flush(ctx->conn);
		ctx->dock_mapped = false;
	}
	ctx->prev_dock_w = 0;
	ctx->prev_dock_h = 0;
	ctx->prev_dock_ctx_open = false;
	ctx->prev_dock_hover_idx = -1;
	ctx->was_dock_expanded = false;
}

static void x11_dock_render(x11_ctx_t *ctx)
{
	if (!ctx->dock_win) return;
	if (ctx->st->dock_mode == DOCK_MODE_OFF || ctx->st->dock_hidden) {
		x11_dock_hide(ctx);
		ctx->st->want_dock_redraw = false;
		return;
	}

	int mon_x = 0, mon_y = 0, mon_w = ctx->scr_w, mon_h = ctx->scr_h;
	x11_get_active_monitor(ctx, &mon_x, &mon_y, &mon_w, &mon_h);
	int bar_h = ctx->st->wm.bar_height > 0 ? ctx->st->wm.bar_height : 38;

	int dx = 0, dy = 0, dw = 0, dh = 0;
	int bg_rx = 0, bg_ry = 0, bg_w = 0, bg_h = 0;
	bool is_vert = (ctx->st->dock_mode == DOCK_MODE_VERTICAL);

	if (is_vert) {
		ctx->st->vdock.out_w = mon_w;
		ctx->st->vdock.out_h = mon_h;
		ctx->st->vdock.bar_h = bar_h;
		dw = VDOCK_SURF_W;
		dh = vdock_desired_surface_height(ctx->st->dock_entry_count,
		                                  ctx->st->dock_pinned_count, mon_h, bar_h);
		int avail_top = mon_y + bar_h + 8;
		int avail_h = mon_h - bar_h - 16;
		if (avail_h < dh) avail_h = dh;
		dx = mon_x + mon_w - dw;
		dy = avail_top + (avail_h - dh) / 2;
		bg_rx = dx;
		bg_ry = dy;
		bg_w = dw;
		bg_h = dh;
	} else {
		int sz = ctx->st->dock_expanded ? DOCK_EXPANDED_SIZE : DOCK_COLLAPSED_SIZE;
		dw = sz;
		dh = sz;
		dx = mon_x + mon_w - sz;
		dy = mon_y + mon_h - sz;
		bg_rx = mon_x + mon_w - DOCK_EXPANDED_SIZE;
		bg_ry = mon_y + mon_h - DOCK_EXPANDED_SIZE;
		bg_w = DOCK_EXPANDED_SIZE;
		bg_h = DOCK_EXPANDED_SIZE;
	}

	int need = dw * dh;
	if (need > ctx->dock_pixels_cap) {
		free(ctx->dock_pixels);
		ctx->dock_pixels = malloc((size_t)need * sizeof(uint32_t));
		ctx->dock_pixels_cap = ctx->dock_pixels ? need : 0;
	}
	if (!ctx->dock_pixels) return;

	if (!ctx->dock_bg_valid ||
	    bg_rx != ctx->dock_bg_rx || bg_ry != ctx->dock_bg_ry ||
	    bg_w != ctx->dock_bg_w || bg_h != ctx->dock_bg_h ||
	    mon_x != ctx->dock_bg_mon_x || mon_y != ctx->dock_bg_mon_y ||
	    mon_w != ctx->dock_bg_mon_w || mon_h != ctx->dock_bg_mon_h) {
		x11_refresh_dock_bg_cache(ctx, bg_rx, bg_ry, bg_w, bg_h,
		                          mon_x, mon_y, mon_w, mon_h, !ctx->dock_mapped);
	}

	bool geom_changed = (!ctx->dock_mapped ||
	                     ctx->st->dock_mode != ctx->prev_dock_mode ||
	                     dx != ctx->prev_dock_x ||
	                     dy != ctx->prev_dock_y ||
	                     dw != ctx->prev_dock_w ||
	                     dh != ctx->prev_dock_h);
	bool ctx_open = ctx->st->dock_ctx.open;
	int cur_hover = is_vert ? ctx->st->vdock.hover_idx
	                        : ((ctx->st->dock_expanded && !ctx_open) ? ctx->st->dock_hover_idx : -1);
	bool cur_tucked = is_vert && (ctx->st->vdock.slide >= 0.85f) && !ctx_open;
	bool shape_changed = geom_changed ||
	                     is_vert || /* vertical hover mag / slide / tooltip changes exact rounded shape */
	                     ctx_open != ctx->prev_dock_ctx_open ||
	                     cur_tucked != ctx->prev_vdock_tucked ||
	                     (ctx_open && (ctx->st->dock_ctx.x != ctx->prev_dock_ctx_x ||
	                                   ctx->st->dock_ctx.y != ctx->prev_dock_ctx_y)) ||
	                     (ctx->st->dock_expanded && cur_hover != ctx->prev_dock_hover_idx);

	ctx->dock_x = dx;
	ctx->dock_y = dy;
	ctx->dock_w = dw;
	ctx->dock_h = dh;

	ui_surface_t surf;
	if (!ui_surface_init(&surf, ctx->dock_pixels, dw, dh))
		return;

	const curve_theme_t *t = shell_state_theme(ctx->st);
	dock_render(ctx->st, &surf, ctx->fonts);
	if (!is_vert && !ctx->st->dock_expanded)
		dock_mark_dot_drawn(ctx->st);
	ui_surface_fini(&surf);

	if (geom_changed) {
		uint32_t vals[5] = {
			(uint32_t)dx, (uint32_t)dy,
			(uint32_t)dw, (uint32_t)dh, XCB_STACK_MODE_ABOVE
		};
		xcb_configure_window(ctx->conn, ctx->dock_win,
		                     XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
		                     XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT |
		                     XCB_CONFIG_WINDOW_STACK_MODE, vals);
		ctx->prev_dock_mode = ctx->st->dock_mode;
		ctx->prev_dock_x = dx;
		ctx->prev_dock_y = dy;
		ctx->prev_dock_w = dw;
		ctx->prev_dock_h = dh;
	}
	if (shape_changed) {
		x11_apply_window_shape(ctx, ctx->dock_win, ctx->dock_pixels, dw, dh, false);
		ctx->prev_dock_ctx_open = ctx_open;
		ctx->prev_dock_ctx_x = ctx->st->dock_ctx.x;
		ctx->prev_dock_ctx_y = ctx->st->dock_ctx.y;
		ctx->prev_dock_hover_idx = cur_hover;
		ctx->prev_vdock_tucked = cur_tucked;
	}

	if (!ctx->dock_mapped) {
		xcb_map_window(ctx->conn, ctx->dock_win);
		ctx->dock_mapped = true;
	}

	const uint32_t *bg_sub = NULL;
	int bg_stride = dw;
	if (ctx->dock_bg_cache) {
		if (is_vert) {
			bg_sub = ctx->dock_bg_cache;
			bg_stride = ctx->dock_bg_w;
		} else {
			int off = DOCK_EXPANDED_SIZE - dw;
			bg_sub = ctx->dock_bg_cache + (size_t)off * (size_t)DOCK_EXPANDED_SIZE + (size_t)off;
			bg_stride = DOCK_EXPANDED_SIZE;
		}
	}

	blit_composited_to_window(ctx, ctx->dock_win, ctx->dock_pixels,
	                          bg_sub, bg_stride,
	                          dw, dh, t->bg_popover);
	ctx->st->want_dock_redraw = false;
}

static void x11_toast_hide(x11_ctx_t *ctx)
{
	if (ctx->toast_win && ctx->toast_mapped) {
		xcb_unmap_window(ctx->conn, ctx->toast_win);
		xcb_flush(ctx->conn);
		ctx->toast_mapped = false;
	}
}

static void x11_toast_render(x11_ctx_t *ctx)
{
	ctx->st->want_toast_redraw = false;
	if (!ctx->toast_win || !ctx->toast_pixels || !ctx->toast_bg)
		return;
	if (!ctx->st->toast_visible) {
		x11_toast_hide(ctx);
		return;
	}

	int mon_x = 0, mon_y = 0, mon_w = ctx->scr_w, mon_h = ctx->scr_h;
	x11_get_active_monitor(ctx, &mon_x, &mon_y, &mon_w, &mon_h);
	int bar_h = ctx->st->wm.bar_height > 0 ? ctx->st->wm.bar_height : 38;
	int tw = TOAST_W;
	int th = toast_height(ctx->st);
	int tx = mon_x + mon_w - tw - 12;
	int ty = mon_y + bar_h + 10;
	if (tx < mon_x + 8) tx = mon_x + 8;

	bool geom_changed = (!ctx->toast_mapped || tx != ctx->toast_x ||
	                     ty != ctx->toast_y || tw != ctx->toast_w || th != ctx->toast_h);
	ctx->toast_x = tx;
	ctx->toast_y = ty;
	ctx->toast_w = tw;
	ctx->toast_h = th;

	const curve_theme_t *t = shell_state_theme(ctx->st);
	if (geom_changed) {
		xcb_pixmap_t pmap = query_root_wallpaper_pixmap(ctx);
		if (pmap != XCB_NONE) {
			sample_drawable_rect(ctx, pmap, tx, ty, tw, th, ctx->toast_bg, t->bg_popover);
		} else {
			for (int i = 0; i < tw * th; i++)
				ctx->toast_bg[i] = t->bg_popover | 0xFF000000u;
		}
		uint32_t vals[5] = {
			(uint32_t)tx, (uint32_t)ty, (uint32_t)tw, (uint32_t)th,
			XCB_STACK_MODE_ABOVE
		};
		xcb_configure_window(ctx->conn, ctx->toast_win,
		                     XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
		                     XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT |
		                     XCB_CONFIG_WINDOW_STACK_MODE, vals);
	}

	ui_surface_t surf;
	if (!ui_surface_init(&surf, ctx->toast_pixels, tw, th))
		return;
	toast_render(ctx->st, &surf, ctx->fonts);
	ui_surface_fini(&surf);

	if (geom_changed) {
		x11_apply_window_shape(ctx, ctx->toast_win, ctx->toast_pixels, tw, th, false);
	}
	if (!ctx->toast_mapped) {
		xcb_map_window(ctx->conn, ctx->toast_win);
		ctx->toast_mapped = true;
	}
	blit_composited_to_window(ctx, ctx->toast_win, ctx->toast_pixels,
	                          ctx->toast_bg, tw, tw, th, t->bg_popover);
}

static void handle_x11_event(x11_ctx_t *ctx, xcb_generic_event_t *ev)
{
	uint8_t type = ev->response_type & ~0x80u;
	switch (type) {
	case XCB_EXPOSE: {
		xcb_expose_event_t *e = (xcb_expose_event_t *)ev;
		if (e->count != 0) break; /* wait for final expose in batch */
		if (e->window == ctx->pop_win && ctx->pop_mapped)
			ctx->st->want_redraw = true;
		else if (e->window == ctx->dock_win && ctx->dock_mapped)
			ctx->st->want_dock_redraw = true;
		else if (e->window == ctx->toast_win && ctx->toast_mapped)
			ctx->st->want_toast_redraw = true;
		break;
	}
	case XCB_PROPERTY_NOTIFY: {
		xcb_property_notify_event_t *e = (xcb_property_notify_event_t *)ev;
		if (e->window == ctx->screen->root) {
			if (e->atom == ctx->atom_xrootpmap || e->atom == ctx->atom_esetroot) {
				ctx->dock_bg_valid = false;
				if (ctx->dock_mapped)
					ctx->st->want_dock_redraw = true;
				if (ctx->pop_mapped) {
					ctx->prev_pop_w = 0; /* force corner re-sample */
					ctx->st->want_redraw = true;
				}
			} else if (e->atom == ctx->atom_net_active_win &&
			           ctx->atom_net_active_win != XCB_ATOM_NONE) {
				/* Focus click on any desktop client window collapses the dock immediately
				 * AND keeps dock_win stacked in the overlay layer above raised client windows! */
				if (ctx->st->dock_expanded) {
					dock_collapse(ctx->st, false);
				} else if (ctx->dock_mapped && ctx->dock_win && !ctx->st->dock_hidden) {
					uint32_t st_above = XCB_STACK_MODE_ABOVE;
					xcb_configure_window(ctx->conn, ctx->dock_win,
					                     XCB_CONFIG_WINDOW_STACK_MODE, &st_above);
					xcb_flush(ctx->conn);
				}
			}
		}
		break;
	}
	case XCB_CONFIGURE_NOTIFY: {
		xcb_configure_notify_event_t *e = (xcb_configure_notify_event_t *)ev;
		if (e->window == ctx->screen->root) {
			ctx->scr_w = e->width;
			ctx->scr_h = e->height;
			ctx->dock_bg_valid = false;
			if (ctx->dock_mapped)
				ctx->st->want_dock_redraw = true;
			if (ctx->pop_mapped)
				ctx->st->want_redraw = true;
		}
		break;
	}
	case XCB_ENTER_NOTIFY: {
		xcb_enter_notify_event_t *e = (xcb_enter_notify_event_t *)ev;
		if (!ctx->pop_mapped && e->event == ctx->dock_win) {
			dock_pointer_move(ctx->st, e->event_x, e->event_y, ctx->dock_w, ctx->dock_h);
		}
		break;
	}
	case XCB_LEAVE_NOTIFY: {
		xcb_leave_notify_event_t *e = (xcb_leave_notify_event_t *)ev;
		if (e->event == ctx->dock_win &&
		    e->mode == XCB_NOTIFY_MODE_NORMAL &&
		    e->detail != XCB_NOTIFY_DETAIL_INFERIOR) {
			int rel_x = (int)e->root_x - ctx->dock_x;
			int rel_y = (int)e->root_y - ctx->dock_y;
			if (ctx->st->dock_mode == DOCK_MODE_VERTICAL) {
				if (!dock_point_in_ctx_menu(ctx->st, rel_x, rel_y)) {
					dock_pointer_leave(ctx->st);
				}
			} else {
				int br_x = ctx->dock_x + ctx->dock_w;
				int br_y = ctx->dock_y + ctx->dock_h;
				float dx = (float)br_x - (float)e->root_x;
				float dy = (float)br_y - (float)e->root_y;
				float dist = sqrtf(dx * dx + dy * dy);
				float max_r = ctx->st->dock_expanded ? (DOCK_EXPANDED_RADIUS + 4.0f)
				                                     : (DOCK_COLLAPSED_RADIUS + 4.0f);
				if (!dock_point_in_ctx_menu(ctx->st, rel_x, rel_y) &&
				    (dx < 0.0f || dy < 0.0f || dist > max_r)) {
					dock_pointer_leave(ctx->st);
				}
			}
		}
		break;
	}
	case XCB_MOTION_NOTIFY: {
		xcb_motion_notify_event_t *e = (xcb_motion_notify_event_t *)ev;
		if (ctx->pop_mapped) {
			int rx = e->root_x - ctx->card_x;
			int ry = e->root_y - ctx->card_y;
			view_pointer_move(ctx->st, rx, ry);
		} else if (e->event == ctx->dock_win) {
			dock_pointer_move(ctx->st, e->event_x, e->event_y, ctx->dock_w, ctx->dock_h);
		}
		break;
	}
	case XCB_BUTTON_PRESS:
	case XCB_BUTTON_RELEASE: {
		xcb_button_press_event_t *e = (xcb_button_press_event_t *)ev;
		bool pressed = (type == XCB_BUTTON_PRESS);
		if (ctx->pop_mapped) {
			if (pressed && (e->detail == 4 || e->detail == 5)) {
				view_pointer_scroll(ctx->st, e->detail == 4 ? -1 : 1);
				break;
			}
			int rx = e->root_x - ctx->card_x;
			int ry = e->root_y - ctx->card_y;
			bool inside = (rx >= 0 && rx < ctx->card_w && ry >= 0 && ry < ctx->card_h);
			if (pressed && !inside && !ctx->st->dragging_vol &&
			    !ctx->st->dragging_bright && !ctx->st->dragging_mic) {
				if (ctx->st->dock_expanded)
					dock_collapse(ctx->st, false);
				shell_notify_outside_dismiss(ctx->st);
				break;
			}
			if (e->detail >= 1 && e->detail <= 3)
				view_pointer_button(ctx->st, rx, ry, e->detail, pressed);
		} else if (e->event == ctx->toast_win && pressed) {
			toast_click(ctx->st);
		} else if (e->event == ctx->dock_win) {
			if (pressed && (e->detail == 4 || e->detail == 5 ||
			                e->detail == 6 || e->detail == 7)) {
				int step = (e->detail == 4 || e->detail == 6) ? -1 : 1;
				dock_pointer_scroll(ctx->st, step);
			} else if (e->detail >= 1 && e->detail <= 3) {
				dock_pointer_button(ctx->st, e->event_x, e->event_y,
				                    ctx->dock_w, ctx->dock_h, e->detail, pressed);
			}
		}
		break;
	}
	case XCB_MAPPING_NOTIFY: {
		xcb_mapping_notify_event_t *me = (xcb_mapping_notify_event_t *)ev;
		if (ctx->keysyms)
			xcb_refresh_keyboard_mapping(ctx->keysyms, me);
		break;
	}
	case XCB_KEY_PRESS: {
		xcb_key_press_event_t *e = (xcb_key_press_event_t *)ev;
		if (!ctx->keysyms) break;
		if (!ctx->pop_mapped) {
			if (ctx->st->dock_expanded && e->event == ctx->dock_win) {
				xcb_keysym_t sym = xcb_key_symbols_get_keysym(ctx->keysyms, e->detail, 0);
				if (sym != XCB_NO_SYMBOL)
					dock_key_event(ctx->st, (uint32_t)sym);
			}
			break;
		}
		uint16_t clean_mods = (e->state & 0x00FFu) &
			~(XCB_MOD_MASK_LOCK | XCB_MOD_MASK_2 | XCB_MOD_MASK_3 | XCB_MOD_MASK_5);
		bool mod_alt   = (clean_mods & XCB_MOD_MASK_1) != 0;
		bool mod_ctrl  = (clean_mods & XCB_MOD_MASK_CONTROL) != 0;
		bool mod_shift = (clean_mods & XCB_MOD_MASK_SHIFT) != 0;

		xcb_keysym_t base_sym = xcb_key_symbols_get_keysym(ctx->keysyms, e->detail, 0);
		int col = mod_shift ? 1 : 0;
		xcb_keysym_t sym = xcb_key_symbols_get_keysym(ctx->keysyms, e->detail, col);
		uint32_t probe_sym = (uint32_t)(base_sym != XCB_NO_SYMBOL ? base_sym : sym);

		/* Forward global WM shortcuts (Alt+1..0, Alt+Shift+1..0, Alt+Enter/Space/D/M/S/T/Q/F,
		 * Ctrl+K, media keys) immediately so an open search menu never traps keyboard navigation! */
		shell_view_t saved_view = ctx->st->active_view;
		if (shell_handle_global_shortcut(ctx->st, probe_sym, e->detail,
		                                 mod_alt, mod_ctrl, mod_shift, true, true)) {
			if (ctx->st->want_dismiss) {
				ctx->st->want_dismiss = false;
				x11_pop_hide(ctx);
				ctx->st->active_view = saved_view;
				shell_handle_global_shortcut(ctx->st, probe_sym, e->detail,
				                             mod_alt, mod_ctrl, mod_shift, true, false);
				ctx->st->active_view = VIEW_NONE;
				if (!ctx->opts->daemon_mode && !ctx->opts->dock_only)
					ctx->quit = true;
				else
					ctx->st->want_dismiss = false;
			} else {
				shell_handle_global_shortcut(ctx->st, probe_sym, e->detail,
				                             mod_alt, mod_ctrl, mod_shift, true, false);
			}
			break;
		}

		char utf8[4] = "";
		if (!mod_alt && !mod_ctrl && sym >= 0x20 && sym <= 0x7E) {
			utf8[0] = (char)sym;
			utf8[1] = '\0';
		}
		view_key_event(ctx->st, (uint32_t)sym, utf8);
		break;
	}
	default:
		break;
	}
}

static void x11_poll_collapsed_dock_cursor(x11_ctx_t *ctx)
{
	if (!ctx->dock_mapped || ctx->st->dock_mode == DOCK_MODE_OFF || ctx->st->dock_hidden)
		return;

	if (ctx->st->dock_mode == DOCK_MODE_VERTICAL) {
		vdock_tick(ctx->st, shell_now_ms());
		/* When tucked on X11, check if cursor touched right screen edge to reveal smoothly */
		uint64_t now = shell_now_ms();
		if (ctx->st->vdock.wants_hide && !ctx->st->vdock.revealed &&
		    now - ctx->last_cursor_poll_ms >= 50ULL) {
			ctx->last_cursor_poll_ms = now;
			xcb_query_pointer_reply_t *rep = xcb_query_pointer_reply(
				ctx->conn, xcb_query_pointer(ctx->conn, ctx->screen->root), NULL);
			if (rep) {
				int right_edge = ctx->dock_x + ctx->dock_w;
				if (rep->root_x >= right_edge - VDOCK_HOT_EDGE_W - 2 &&
				    rep->root_y >= ctx->dock_y && rep->root_y <= ctx->dock_y + ctx->dock_h) {
					dock_pointer_move(ctx->st, rep->root_x - ctx->dock_x,
					                  rep->root_y - ctx->dock_y, ctx->dock_w, ctx->dock_h);
				}
				free(rep);
			}
		}
		return;
	}

	if (ctx->st->dock_expanded)
		return;

	uint64_t now = shell_now_ms();
	if (now - ctx->last_cursor_poll_ms < 33ULL)
		return;
	ctx->last_cursor_poll_ms = now;

	xcb_query_pointer_reply_t *rep = xcb_query_pointer_reply(
		ctx->conn, xcb_query_pointer(ctx->conn, ctx->screen->root), NULL);
	if (!rep) return;

	int mon_x = 0, mon_y = 0, mon_w = ctx->scr_w, mon_h = ctx->scr_h;
	if (ctx->dock_bg_valid && ctx->dock_bg_mon_w > 0 && ctx->dock_bg_mon_h > 0) {
		mon_x = ctx->dock_bg_mon_x;
		mon_y = ctx->dock_bg_mon_y;
		mon_w = ctx->dock_bg_mon_w;
		mon_h = ctx->dock_bg_mon_h;
	}
	dock_update_cursor_global(ctx->st, (float)rep->root_x, (float)rep->root_y,
	                          (float)mon_x, (float)mon_y, (float)mon_w, (float)mon_h);
	dock_dot_step(ctx->st, 0.28f);
	free(rep);
}

static void x11_poll_expanded_dock(x11_ctx_t *ctx)
{
	if (!ctx->dock_mapped || ctx->st->dock_mode != DOCK_MODE_CORNER || ctx->st->dock_hidden ||
	    (!ctx->st->dock_expanded && !ctx->st->dock_rearm_leave)) {
		ctx->was_dock_expanded = false;
		ctx->prev_dock_btn_mask = 0;
		return;
	}

	xcb_query_pointer_reply_t *rep = xcb_query_pointer_reply(
		ctx->conn, xcb_query_pointer(ctx->conn, ctx->screen->root), NULL);
	if (!rep) return;

	uint16_t btns = rep->mask & (XCB_BUTTON_MASK_1 | XCB_BUTTON_MASK_2 | XCB_BUTTON_MASK_3);
	int br_x = ctx->dock_x + ctx->dock_w;
	int br_y = ctx->dock_y + ctx->dock_h;
	float dx = (float)br_x - (float)rep->root_x;
	float dy = (float)br_y - (float)rep->root_y;
	float dist = sqrtf(dx * dx + dy * dy);

	if (!ctx->st->dock_expanded) {
		if (dx < 0.0f || dy < 0.0f || dist > (DOCK_COLLAPSED_RADIUS + 4.0f)) {
			ctx->st->dock_rearm_leave = false;
		}
		ctx->was_dock_expanded = false;
		ctx->prev_dock_btn_mask = btns;
		free(rep);
		return;
	}

	if (!ctx->was_dock_expanded) {
		ctx->was_dock_expanded = true;
		ctx->prev_dock_btn_mask = btns;
		ctx->dock_opened_outside = (dx < 0.0f || dy < 0.0f || dist > (DOCK_EXPANDED_RADIUS + 14.0f));
	}

	int rel_x = (int)rep->root_x - ctx->dock_x;
	int rel_y = (int)rep->root_y - ctx->dock_y;
	bool in_ctx = dock_point_in_ctx_menu(ctx->st, rel_x, rel_y);
	bool inside_fan = (dx >= 0.0f && dy >= 0.0f && dist <= (DOCK_EXPANDED_RADIUS + 14.0f));

	if (inside_fan)
		ctx->dock_opened_outside = false;

	if (!in_ctx && !inside_fan && !ctx->dock_opened_outside) {
		dock_pointer_leave(ctx->st);
		ctx->was_dock_expanded = false;
		ctx->prev_dock_btn_mask = 0;
		free(rep);
		return;
	}

	if ((btns & (uint16_t)~ctx->prev_dock_btn_mask) != 0) {
		if (!in_ctx && !dock_hit_orb(ctx->st, rel_x, rel_y, ctx->dock_w, ctx->dock_h, NULL)) {
			dock_collapse(ctx->st, dist <= (DOCK_COLLAPSED_RADIUS + 4.0f));
			ctx->was_dock_expanded = false;
			ctx->prev_dock_btn_mask = btns;
			free(rep);
			return;
		}
	}

	if (!ctx->dock_opened_outside)
		dock_pointer_move(ctx->st, rel_x, rel_y, ctx->dock_w, ctx->dock_h);
	ctx->prev_dock_btn_mask = btns;
	free(rep);
}

static void drain_wm_sub_x11(x11_ctx_t *ctx)
{
	if (ctx->wm_sub_fd < 0) return;
	bool got_push = false;
	for (;;) {
		if (ctx->wm_sub_len + 1 >= sizeof(ctx->wm_sub_buf))
			ctx->wm_sub_len = 0;
		ssize_t n = read(ctx->wm_sub_fd, ctx->wm_sub_buf + ctx->wm_sub_len,
		                 sizeof(ctx->wm_sub_buf) - 1 - ctx->wm_sub_len);
		if (n > 0) {
			ctx->wm_sub_len += (size_t)n;
			ctx->wm_sub_buf[ctx->wm_sub_len] = '\0';
			char *start = ctx->wm_sub_buf;
			char *nl;
			while ((nl = strchr(start, '\n')) != NULL) {
				*nl = '\0';
				int new_ws = 0;
				bool has_th = false, th_light = false;
				if (ipc_wm_parse_json_push(start, &new_ws, &has_th, &th_light)) {
					shell_on_wm_ws_update(ctx->st, new_ws, has_th, th_light);
					got_push = true;
				}
				start = nl + 1;
			}
			size_t rem = strlen(start);
			if (rem > 0 && start != ctx->wm_sub_buf)
				memmove(ctx->wm_sub_buf, start, rem);
			ctx->wm_sub_len = rem;
			ctx->wm_sub_buf[rem] = '\0';
		} else if (n == 0) {
			close(ctx->wm_sub_fd);
			ctx->wm_sub_fd = -1;
			ctx->wm_sub_len = 0;
			break;
		} else {
			if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
				close(ctx->wm_sub_fd);
				ctx->wm_sub_fd = -1;
				ctx->wm_sub_len = 0;
			}
			break;
		}
	}
	if (got_push) {
		ipc_wm_get_status(&ctx->st->wm);
		dock_refresh_windows(ctx->st);
	}
}

static void check_bg_updates_x11(x11_ctx_t *ctx)
{
	uint64_t now = shell_now_ms();
	if (now - ctx->last_bg_poll_ms < 1000ULL)
		return;
	ctx->last_bg_poll_ms = now;

	if (ctx->wm_sub_fd < 0) {
		ctx->wm_sub_fd = ipc_wm_subscribe();
		ctx->wm_sub_len = 0;
	}

	/* Reload ~/.config/curve/dock.conf if edited externally */
	{
		char dpath[512];
		dock_config_path(dpath, sizeof(dpath));
		struct stat dst;
		if (stat(dpath, &dst) == 0 && dst.st_mtime != ctx->last_dock_conf_mtime) {
			ctx->last_dock_conf_mtime = dst.st_mtime;
			dock_reload_config(ctx->st);
			if (ctx->pop_mapped && (ctx->st->active_view == VIEW_APP_MENU ||
			                        ctx->st->active_view == VIEW_QUICK_SETTINGS))
				ctx->st->want_redraw = true;
		}
	}

	bool need_wm = (ctx->st->wm.output_count > 1);
	const char *home = getenv("HOME");
	if (home && *home) {
		char tpath[512];
		snprintf(tpath, sizeof(tpath), "%s/.config/curve/theme", home);
		struct stat st;
		if (stat(tpath, &st) == 0 && st.st_mtime != ctx->last_theme_mtime) {
			ctx->last_theme_mtime = st.st_mtime;
			need_wm = true;
		}
	}

	if (need_wm) {
		bool old_light = ctx->st->wm.theme_light;
		int old_ox = ctx->st->wm.active_out_x;
		int old_oy = ctx->st->wm.active_out_y;
		if (ipc_wm_get_status(&ctx->st->wm)) {
			if (ctx->st->wm.theme_light != old_light) {
				ctx->st->want_dock_redraw = true;
				if (ctx->pop_mapped) ctx->st->want_redraw = true;
			}
			if (ctx->dock_mapped && !ctx->st->dock_expanded &&
			    (ctx->st->wm.active_out_x != old_ox || ctx->st->wm.active_out_y != old_oy)) {
				ctx->st->want_dock_redraw = true;
			}
		}
	}
}

static void accept_ipc_client_x11(x11_ctx_t *ctx)
{
	int cfd = accept(ctx->opts->listen_fd, NULL, NULL);
	if (cfd < 0) return;

	fcntl(cfd, F_SETFD, FD_CLOEXEC);
	int fl = fcntl(cfd, F_GETFL, 0);
	if (fl >= 0) fcntl(cfd, F_SETFL, fl | O_NONBLOCK);

	struct pollfd pfd = { .fd = cfd, .events = POLLIN };
	if (poll(&pfd, 1, 50) <= 0) {
		close(cfd);
		return;
	}

	char buf[256] = "";
	ssize_t n = read(cfd, buf, sizeof(buf) - 1);
	if (n > 0) {
		buf[n] = '\0';
		char reply[2048] = "";
		bool should_quit = false;
		shell_handle_ipc_command(ctx->st, buf, reply, sizeof(reply), &should_quit);
		if (reply[0]) {
			ssize_t wr = send(cfd, reply, strlen(reply), MSG_NOSIGNAL | MSG_DONTWAIT);
			(void)wr;
		}
		if (should_quit) ctx->quit = true;
	}
	close(cfd);
}

int backend_x11_run(shell_state_t *st, const ui_fonts_t *fonts,
                    const backend_opts_t *opts)
{
	x11_ctx_t ctx;
	memset(&ctx, 0, sizeof(ctx));
	ctx.st = st;
	ctx.fonts = fonts;
	ctx.opts = opts;
	ctx.wm_sub_fd = -1;
	ctx.prev_dock_hover_idx = -1;

	setenv("XCURSOR_THEME", "Adwaita", 0);
	setenv("XCURSOR_SIZE", "24", 0);

	signal(SIGINT, on_x11_sig);
	signal(SIGTERM, on_x11_sig);
	signal(SIGPIPE, SIG_IGN);

	int screen_num = 0;
	ctx.conn = xcb_connect(NULL, &screen_num);
	if (xcb_connection_has_error(ctx.conn)) {
		fprintf(stderr, "curve-shell: failed to connect to X11 display\n");
		return 1;
	}

	const xcb_setup_t *setup = xcb_get_setup(ctx.conn);
	xcb_screen_iterator_t it = xcb_setup_roots_iterator(setup);
	for (int i = 0; i < screen_num; i++) xcb_screen_next(&it);
	ctx.screen = it.data;
	ctx.scr_w = ctx.screen->width_in_pixels;
	ctx.scr_h = ctx.screen->height_in_pixels;
	ctx.depth = ctx.screen->root_depth;
	ctx.keysyms = xcb_key_symbols_alloc(ctx.conn);

	const xcb_query_extension_reply_t *shape_ext = xcb_get_extension_data(ctx.conn, &xcb_shape_id);
	ctx.has_shape = (shape_ext && shape_ext->present);
	const xcb_query_extension_reply_t *randr_ext = xcb_get_extension_data(ctx.conn, &xcb_randr_id);
	ctx.has_randr = (randr_ext && randr_ext->present);

	ctx.atom_xrootpmap      = intern_atom(ctx.conn, "_XROOTPMAP_ID");
	ctx.atom_esetroot       = intern_atom(ctx.conn, "ESETROOT_PMAP_ID");
	ctx.atom_net_active_win = intern_atom(ctx.conn, "_NET_ACTIVE_WINDOW");

	/* Watch root window property changes (_XROOTPMAP_ID live wallpaper updates) */
	{
		uint32_t root_ev = XCB_EVENT_MASK_PROPERTY_CHANGE | XCB_EVENT_MASK_STRUCTURE_NOTIFY;
		xcb_change_window_attributes(ctx.conn, ctx.screen->root, XCB_CW_EVENT_MASK, &root_ev);
	}

	ctx.gc = xcb_generate_id(ctx.conn);
	xcb_create_gc(ctx.conn, ctx.gc, ctx.screen->root, 0, NULL);
	ctx.cursor = curve_x11_load_left_ptr_cursor(ctx.conn, ctx.screen->root);

	/* Create popover override-redirect window with XCB_BACK_PIXMAP_NONE
	 * so X11 never flashes a solid dark square on map or resize! */
	uint32_t pop_mask = XCB_CW_BACK_PIXMAP | XCB_CW_OVERRIDE_REDIRECT | XCB_CW_EVENT_MASK;
	uint32_t pop_vals[3] = {
		XCB_BACK_PIXMAP_NONE, 1u,
		XCB_EVENT_MASK_EXPOSURE | XCB_EVENT_MASK_BUTTON_PRESS |
		XCB_EVENT_MASK_BUTTON_RELEASE | XCB_EVENT_MASK_POINTER_MOTION |
		XCB_EVENT_MASK_KEY_PRESS
	};
	ctx.pop_win = xcb_generate_id(ctx.conn);
	xcb_create_window(ctx.conn, XCB_COPY_FROM_PARENT, ctx.pop_win, ctx.screen->root,
	                  10, 46, 300, 300, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
	                  ctx.screen->root_visual, pop_mask, pop_vals);
	curve_x11_apply_window_cursor(ctx.conn, ctx.pop_win, ctx.cursor);

	/* Create dock override-redirect window (shaped + wallpaper-sampled; Corner or Vertical) */
	if (opts->daemon_mode || opts->dock_only) {
		ctx.dock_w = DOCK_COLLAPSED_SIZE;
		ctx.dock_h = DOCK_COLLAPSED_SIZE;

		int mon_x = 0, mon_y = 0, mon_w = ctx.scr_w, mon_h = ctx.scr_h;
		x11_get_active_monitor(&ctx, &mon_x, &mon_y, &mon_w, &mon_h);

		uint32_t dock_mask = XCB_CW_BACK_PIXMAP | XCB_CW_OVERRIDE_REDIRECT | XCB_CW_EVENT_MASK;
		uint32_t dock_vals[3] = {
			XCB_BACK_PIXMAP_NONE, 1u,
			XCB_EVENT_MASK_EXPOSURE | XCB_EVENT_MASK_ENTER_WINDOW |
			XCB_EVENT_MASK_LEAVE_WINDOW | XCB_EVENT_MASK_POINTER_MOTION |
			XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_BUTTON_RELEASE |
			XCB_EVENT_MASK_KEY_PRESS
		};
		ctx.dock_win = xcb_generate_id(ctx.conn);
		xcb_create_window(ctx.conn, XCB_COPY_FROM_PARENT, ctx.dock_win, ctx.screen->root,
		                  (int16_t)(mon_x + mon_w - DOCK_COLLAPSED_SIZE),
		                  (int16_t)(mon_y + mon_h - DOCK_COLLAPSED_SIZE),
		                  DOCK_COLLAPSED_SIZE, DOCK_COLLAPSED_SIZE, 0,
		                  XCB_WINDOW_CLASS_INPUT_OUTPUT, ctx.screen->root_visual,
		                  dock_mask, dock_vals);
		curve_x11_apply_window_cursor(ctx.conn, ctx.dock_win, ctx.cursor);
		if (st->dock_mode != DOCK_MODE_OFF && !st->dock_hidden)
			x11_dock_render(&ctx);
	}

	{
		char dpath[512];
		dock_config_path(dpath, sizeof(dpath));
		struct stat dst;
		if (stat(dpath, &dst) == 0)
			ctx.last_dock_conf_mtime = dst.st_mtime;
	}

	if (opts->daemon_mode) {
		int th = toast_height(st);
		ctx.toast_pixels = calloc((size_t)TOAST_W * (size_t)th, sizeof(uint32_t));
		ctx.toast_bg = calloc((size_t)TOAST_W * (size_t)th, sizeof(uint32_t));
		uint32_t tmask = XCB_CW_BACK_PIXMAP | XCB_CW_OVERRIDE_REDIRECT | XCB_CW_EVENT_MASK;
		uint32_t tvals[3] = {
			XCB_BACK_PIXMAP_NONE, 1u,
			XCB_EVENT_MASK_EXPOSURE | XCB_EVENT_MASK_BUTTON_PRESS
		};
		ctx.toast_win = xcb_generate_id(ctx.conn);
		xcb_create_window(ctx.conn, XCB_COPY_FROM_PARENT, ctx.toast_win, ctx.screen->root,
		                  0, 48, (uint16_t)TOAST_W, (uint16_t)th, 0,
		                  XCB_WINDOW_CLASS_INPUT_OUTPUT, ctx.screen->root_visual,
		                  tmask, tvals);
		curve_x11_apply_window_cursor(ctx.conn, ctx.toast_win, ctx.cursor);
		shell_notif_start(st, true);
	}

	ctx.wm_sub_fd = ipc_wm_subscribe();

	if (opts->initial_view != VIEW_NONE) {
		shell_state_open_view(st, opts->initial_view);
		x11_pop_render(&ctx);
	}
	xcb_flush(ctx.conn);

	int xfd = xcb_get_file_descriptor(ctx.conn);

	while (!ctx.quit && !g_x11_stop) {
		if (st->want_open_view != VIEW_NONE) {
			shell_view_t v = st->want_open_view;
			st->want_open_view = VIEW_NONE;
			shell_state_open_view(st, v);
			x11_pop_render(&ctx);
		}
		if (st->want_dismiss) {
			st->want_dismiss = false;
			x11_pop_hide(&ctx);
			if (!opts->daemon_mode && !opts->dock_only) {
				ctx.quit = true;
				break;
			}
		} else if (st->want_redraw || (st->active_view != VIEW_NONE && !ctx.pop_mapped)) {
			x11_pop_render(&ctx);
		}

		if (ctx.dock_win) {
			if (st->dock_hidden && ctx.dock_mapped) {
				x11_dock_hide(&ctx);
				st->want_dock_redraw = false;
			} else if (st->want_dock_redraw || (!st->dock_hidden && !ctx.dock_mapped)) {
				x11_dock_render(&ctx);
			}
		}
		if (st->want_toast_redraw && ctx.toast_win)
			x11_toast_render(&ctx);

		struct pollfd fds[4];
		nfds_t nfds = 1;
		int listen_idx = -1;
		int sub_idx = -1;
		int notif_idx = -1;
		fds[0].fd = xfd;
		fds[0].events = POLLIN;
		fds[0].revents = 0;
		if (opts->listen_fd >= 0) {
			listen_idx = (int)nfds;
			fds[nfds].fd = opts->listen_fd;
			fds[nfds].events = POLLIN;
			fds[nfds].revents = 0;
			nfds++;
		}
		if (ctx.wm_sub_fd >= 0) {
			sub_idx = (int)nfds;
			fds[nfds].fd = ctx.wm_sub_fd;
			fds[nfds].events = POLLIN;
			fds[nfds].revents = 0;
			nfds++;
		}
		int nfd = shell_notif_fd(st);
		if (nfd >= 0) {
			notif_idx = (int)nfds;
			fds[nfds].fd = nfd;
			fds[nfds].events = POLLIN;
			fds[nfds].revents = 0;
			nfds++;
		}

		bool pending_kb_grab = (ctx.pop_mapped &&
		                        view_needs_text_input(st->active_view) &&
		                        !ctx.pop_kb_grabbed);
		bool vdock_fast = (ctx.dock_mapped && st->dock_mode == DOCK_MODE_VERTICAL &&
		                   (dock_needs_fast_tick(st) || (st->vdock.wants_hide && !st->vdock.revealed)));
		bool track_dot = (ctx.dock_mapped && st->dock_mode == DOCK_MODE_CORNER &&
		                  !st->dock_hidden && !st->dock_expanded);
		int poll_ms = pending_kb_grab ? 20 :
		              (vdock_fast ? 16 :
		               (track_dot ? 33 :
		                ((ctx.dock_mapped && st->dock_mode == DOCK_MODE_CORNER &&
		                  !st->dock_hidden && (st->dock_expanded || st->dock_rearm_leave)) ? 60 :
		                 (st->toast_visible ? 150 : 500))));
		int pr = poll(fds, nfds, poll_ms);
		if (pr < 0) {
			if (errno == EINTR) continue;
			break;
		}
		if (fds[0].revents & (POLLHUP | POLLERR)) {
			ctx.quit = true;
			break;
		}
		xcb_generic_event_t *ev;
		while ((ev = xcb_poll_for_event(ctx.conn)) != NULL) {
			handle_x11_event(&ctx, ev);
			free(ev);
		}
		if (xcb_connection_has_error(ctx.conn)) {
			ctx.quit = true;
			break;
		}
		if (listen_idx >= 0 && (fds[listen_idx].revents & POLLIN)) {
			accept_ipc_client_x11(&ctx);
		}
		if (sub_idx >= 0 && (fds[sub_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
			drain_wm_sub_x11(&ctx);
		}
		if (notif_idx >= 0 && (fds[notif_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
			shell_notif_dispatch(st);
		}
		shell_notif_tick(st);
		if (ctx.pop_mapped && view_needs_text_input(st->active_view) && !ctx.pop_kb_grabbed) {
			x11_acquire_pop_keyboard(&ctx, true);
		}
		x11_poll_collapsed_dock_cursor(&ctx);
		x11_poll_expanded_dock(&ctx);
		check_bg_updates_x11(&ctx);
	}

	if (ctx.wm_sub_fd >= 0) close(ctx.wm_sub_fd);
	x11_toast_hide(&ctx);
	x11_pop_hide(&ctx);
	free(ctx.toast_pixels);
	free(ctx.toast_bg);
	free(ctx.pop_pixels);
	free(ctx.pop_bg);
	free(ctx.dock_pixels);
	free(ctx.dock_bg_cache);
	if (ctx.back_pmap) xcb_free_pixmap(ctx.conn, ctx.back_pmap);
	if (ctx.toast_win) xcb_destroy_window(ctx.conn, ctx.toast_win);
	if (ctx.dock_win) xcb_destroy_window(ctx.conn, ctx.dock_win);
	if (ctx.pop_win) xcb_destroy_window(ctx.conn, ctx.pop_win);
	if (ctx.cursor != XCB_NONE) xcb_free_cursor(ctx.conn, ctx.cursor);
	xcb_free_gc(ctx.conn, ctx.gc);
	if (ctx.keysyms) xcb_key_symbols_free(ctx.keysyms);
	xcb_disconnect(ctx.conn);
	return 0;
}
