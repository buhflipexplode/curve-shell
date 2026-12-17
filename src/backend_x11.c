/* SPDX-License-Identifier: 0BSD */
#include "backend.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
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

	int scr_w;
	int scr_h;
	uint8_t depth;

	/* Popover override-redirect window */
	xcb_window_t pop_win;
	bool pop_mapped;
	int card_x, card_y, card_w, card_h;
	uint32_t *pop_pixels;
	int pop_cap;

	/* Radial corner dock override-redirect window */
	xcb_window_t dock_win;
	bool dock_mapped;
	int dock_size;
	uint32_t *dock_pixels;

	shell_state_t *st;
	const ui_fonts_t *fonts;
	const backend_opts_t *opts;
	bool quit;
} x11_ctx_t;

/* Flatten ARGB premultiplied pixels onto opaque backdrop for 24-bit X11 visuals */
static void put_argb_to_window(x11_ctx_t *ctx, xcb_window_t win,
                               uint32_t *pixels, int w, int h, uint32_t opaque_bg)
{
	if (!pixels || w <= 0 || h <= 0) return;
	uint32_t br = (opaque_bg >> 16) & 0xFFu;
	uint32_t bg = (opaque_bg >> 8) & 0xFFu;
	uint32_t bb = opaque_bg & 0xFFu;

	if (ctx->depth == 24) {
		size_t n = (size_t)w * (size_t)h;
		for (size_t i = 0; i < n; i++) {
			uint32_t p = pixels[i];
			uint32_t a = (p >> 24) & 0xFFu;
			if (a < 255) {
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
				pixels[i] = (0xFFu << 24) | (r << 16) | (g << 8) | b;
			}
		}
	}

	/* Upload in horizontal bands to stay well under X11 max-request-length */
	int band_rows = 64;
	for (int y = 0; y < h; y += band_rows) {
		int rows = (y + band_rows <= h) ? band_rows : (h - y);
		xcb_put_image(ctx->conn, XCB_IMAGE_FORMAT_Z_PIXMAP, win, ctx->gc,
		              (uint16_t)w, (uint16_t)rows, 0, (int16_t)y, 0, ctx->depth,
		              (uint32_t)(w * rows * 4),
		              (const uint8_t *)(pixels + (size_t)y * (size_t)w));
	}
	xcb_flush(ctx->conn);
}

static void x11_pop_hide(x11_ctx_t *ctx)
{
	if (ctx->pop_mapped) {
		xcb_ungrab_pointer(ctx->conn, XCB_CURRENT_TIME);
		xcb_ungrab_keyboard(ctx->conn, XCB_CURRENT_TIME);
		xcb_unmap_window(ctx->conn, ctx->pop_win);
		xcb_flush(ctx->conn);
		ctx->pop_mapped = false;
	}
	ctx->st->active_view = VIEW_NONE;
}

static void x11_pop_render(x11_ctx_t *ctx)
{
	if (ctx->st->active_view == VIEW_NONE) {
		x11_pop_hide(ctx);
		return;
	}

	view_card_rect(ctx->st, ctx->scr_w, ctx->scr_h,
	               &ctx->card_x, &ctx->card_y, &ctx->card_w, &ctx->card_h);
	if (ctx->card_w <= 0 || ctx->card_h <= 0) return;

	int need = ctx->card_w * ctx->card_h;
	if (need > ctx->pop_cap) {
		free(ctx->pop_pixels);
		ctx->pop_pixels = malloc((size_t)need * sizeof(uint32_t));
		ctx->pop_cap = ctx->pop_pixels ? need : 0;
	}
	if (!ctx->pop_pixels) return;

	uint32_t vals[5] = {
		(uint32_t)ctx->card_x, (uint32_t)ctx->card_y,
		(uint32_t)ctx->card_w, (uint32_t)ctx->card_h,
		XCB_STACK_MODE_ABOVE
	};
	xcb_configure_window(ctx->conn, ctx->pop_win,
	                     XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
	                     XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT |
	                     XCB_CONFIG_WINDOW_STACK_MODE, vals);

	if (!ctx->pop_mapped) {
		xcb_map_window(ctx->conn, ctx->pop_win);
		xcb_grab_pointer(ctx->conn, 1, ctx->pop_win,
		                 XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_BUTTON_RELEASE |
		                 XCB_EVENT_MASK_POINTER_MOTION,
		                 XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC,
		                 XCB_NONE, XCB_NONE, XCB_CURRENT_TIME);
		xcb_grab_keyboard(ctx->conn, 1, ctx->pop_win, XCB_CURRENT_TIME,
		                  XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
		ctx->pop_mapped = true;
	}

	ui_surface_t surf;
	if (ui_surface_init(&surf, ctx->pop_pixels, ctx->card_w, ctx->card_h)) {
		const curve_theme_t *t = shell_state_theme(ctx->st);
		ui_clear(&surf, t->bg_popover | 0xFF000000u);
		view_render_popover(ctx->st, &surf, ctx->fonts, 0, 0);
		ui_surface_fini(&surf);
		put_argb_to_window(ctx, ctx->pop_win, ctx->pop_pixels,
		                   ctx->card_w, ctx->card_h, t->bg_popover);
	}
	ctx->st->want_redraw = false;
}

static void x11_dock_render(x11_ctx_t *ctx)
{
	if (!ctx->dock_mapped || !ctx->dock_pixels) return;
	/* Collapsed corner cue is 20x20 on opaque 24-bit X11 so it never blocks desktop */
	int sz = ctx->st->dock_expanded ? DOCK_EXPANDED_SIZE : 20;
	if (sz != ctx->dock_size) {
		ctx->dock_size = sz;
		uint32_t vals[5] = {
			(uint32_t)(ctx->scr_w - sz), (uint32_t)(ctx->scr_h - sz),
			(uint32_t)sz, (uint32_t)sz, XCB_STACK_MODE_ABOVE
		};
		xcb_configure_window(ctx->conn, ctx->dock_win,
		                     XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
		                     XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT |
		                     XCB_CONFIG_WINDOW_STACK_MODE, vals);
	}

	ui_surface_t surf;
	if (ui_surface_init(&surf, ctx->dock_pixels, ctx->dock_size, ctx->dock_size)) {
		const curve_theme_t *t = shell_state_theme(ctx->st);
		dock_render(ctx->st, &surf, ctx->fonts);
		ui_surface_fini(&surf);
		put_argb_to_window(ctx, ctx->dock_win, ctx->dock_pixels,
		                   ctx->dock_size, ctx->dock_size, t->bg_popover);
	}
	ctx->st->want_dock_redraw = false;
}

static void handle_x11_event(x11_ctx_t *ctx, xcb_generic_event_t *ev)
{
	uint8_t type = ev->response_type & ~0x80u;
	switch (type) {
	case XCB_EXPOSE: {
		xcb_expose_event_t *e = (xcb_expose_event_t *)ev;
		if (e->window == ctx->pop_win && ctx->pop_mapped)
			ctx->st->want_redraw = true;
		else if (e->window == ctx->dock_win && ctx->dock_mapped)
			ctx->st->want_dock_redraw = true;
		break;
	}
	case XCB_ENTER_NOTIFY: {
		xcb_enter_notify_event_t *e = (xcb_enter_notify_event_t *)ev;
		if (e->event == ctx->dock_win) {
			dock_pointer_move(ctx->st, e->event_x, e->event_y, ctx->dock_size, ctx->dock_size);
		}
		break;
	}
	case XCB_LEAVE_NOTIFY: {
		xcb_leave_notify_event_t *e = (xcb_leave_notify_event_t *)ev;
		if (e->event == ctx->dock_win && e->detail != XCB_NOTIFY_DETAIL_INFERIOR) {
			dock_pointer_leave(ctx->st);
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
			dock_pointer_move(ctx->st, e->event_x, e->event_y, ctx->dock_size, ctx->dock_size);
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
			if (pressed && !inside && !ctx->st->dragging_vol && !ctx->st->dragging_bright) {
				ctx->st->want_dismiss = true;
				break;
			}
			if (e->detail >= 1 && e->detail <= 3)
				view_pointer_button(ctx->st, rx, ry, e->detail, pressed);
		} else if (e->event == ctx->dock_win) {
			if (pressed && (e->detail == 4 || e->detail == 5)) {
				dock_pointer_scroll(ctx->st, e->detail == 4 ? -1 : 1);
			} else if (e->detail >= 1 && e->detail <= 3) {
				dock_pointer_button(ctx->st, e->event_x, e->event_y,
				                    ctx->dock_size, ctx->dock_size, e->detail, pressed);
			}
		}
		break;
	}
	case XCB_KEY_PRESS: {
		xcb_key_press_event_t *e = (xcb_key_press_event_t *)ev;
		if (!ctx->pop_mapped || !ctx->keysyms) break;
		int col = (e->state & XCB_MOD_MASK_SHIFT) ? 1 : 0;
		xcb_keysym_t sym = xcb_key_symbols_get_keysym(ctx->keysyms, e->detail, col);
		char utf8[4] = "";
		if (sym >= 0x20 && sym <= 0x7E) {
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

static void accept_ipc_client_x11(x11_ctx_t *ctx)
{
	int cfd = accept(ctx->opts->listen_fd, NULL, NULL);
	if (cfd < 0) return;

	char buf[256] = "";
	ssize_t n = read(cfd, buf, sizeof(buf) - 1);
	if (n > 0) {
		buf[n] = '\0';
		char reply[128] = "";
		bool should_quit = false;
		shell_handle_ipc_command(ctx->st, buf, reply, sizeof(reply), &should_quit);
		if (reply[0]) {
			ssize_t wr = write(cfd, reply, strlen(reply));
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

	ctx.gc = xcb_generate_id(ctx.conn);
	xcb_create_gc(ctx.conn, ctx.gc, ctx.screen->root, 0, NULL);

	/* Create popover override-redirect window */
	uint32_t pop_mask = XCB_CW_BACK_PIXEL | XCB_CW_OVERRIDE_REDIRECT | XCB_CW_EVENT_MASK;
	uint32_t pop_vals[3] = {
		0x181416u, 1u,
		XCB_EVENT_MASK_EXPOSURE | XCB_EVENT_MASK_BUTTON_PRESS |
		XCB_EVENT_MASK_BUTTON_RELEASE | XCB_EVENT_MASK_POINTER_MOTION |
		XCB_EVENT_MASK_KEY_PRESS
	};
	ctx.pop_win = xcb_generate_id(ctx.conn);
	xcb_create_window(ctx.conn, XCB_COPY_FROM_PARENT, ctx.pop_win, ctx.screen->root,
	                  10, 46, 300, 300, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
	                  ctx.screen->root_visual, pop_mask, pop_vals);

	/* Create dock override-redirect corner window */
	if (opts->daemon_mode || opts->dock_only) {
		ctx.dock_pixels = malloc((size_t)DOCK_EXPANDED_SIZE * DOCK_EXPANDED_SIZE * sizeof(uint32_t));
		ctx.dock_size = 20;
		uint32_t dock_mask = XCB_CW_BACK_PIXEL | XCB_CW_OVERRIDE_REDIRECT | XCB_CW_EVENT_MASK;
		uint32_t dock_vals[3] = {
			0x181416u, 1u,
			XCB_EVENT_MASK_EXPOSURE | XCB_EVENT_MASK_ENTER_WINDOW |
			XCB_EVENT_MASK_LEAVE_WINDOW | XCB_EVENT_MASK_POINTER_MOTION |
			XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_BUTTON_RELEASE
		};
		ctx.dock_win = xcb_generate_id(ctx.conn);
		xcb_create_window(ctx.conn, XCB_COPY_FROM_PARENT, ctx.dock_win, ctx.screen->root,
		                  (int16_t)(ctx.scr_w - 20), (int16_t)(ctx.scr_h - 20), 20, 20, 0,
		                  XCB_WINDOW_CLASS_INPUT_OUTPUT, ctx.screen->root_visual,
		                  dock_mask, dock_vals);
		xcb_map_window(ctx.conn, ctx.dock_win);
		ctx.dock_mapped = true;
		st->want_dock_redraw = true;
	}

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

		if (st->want_dock_redraw && ctx.dock_mapped)
			x11_dock_render(&ctx);

		struct pollfd fds[2];
		nfds_t nfds = 1;
		fds[0].fd = xfd;
		fds[0].events = POLLIN;
		fds[0].revents = 0;
		if (opts->listen_fd >= 0) {
			fds[1].fd = opts->listen_fd;
			fds[1].events = POLLIN;
			fds[1].revents = 0;
			nfds = 2;
		}

		int pr = poll(fds, nfds, 500);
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
		if (nfds == 2 && (fds[1].revents & POLLIN)) {
			accept_ipc_client_x11(&ctx);
		}
	}

	x11_pop_hide(&ctx);
	free(ctx.pop_pixels);
	free(ctx.dock_pixels);
	if (ctx.dock_win) xcb_destroy_window(ctx.conn, ctx.dock_win);
	if (ctx.pop_win) xcb_destroy_window(ctx.conn, ctx.pop_win);
	xcb_free_gc(ctx.conn, ctx.gc);
	if (ctx.keysyms) xcb_key_symbols_free(ctx.keysyms);
	xcb_disconnect(ctx.conn);
	return 0;
}
