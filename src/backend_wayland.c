/* SPDX-License-Identifier: 0BSD */
#include "backend.h"
#include "xdg-shell-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

/* Linux evdev button numbers */
#define EV_BTN_LEFT   0x110u
#define EV_BTN_RIGHT  0x111u
#define EV_BTN_MIDDLE 0x112u

#define WL_BUF_RING_SIZE 3
#define MAX_WL_OUTPUTS  16

static volatile sig_atomic_t g_wl_stop = 0;

static void on_wl_sig(int sig)
{
	(void)sig;
	g_wl_stop = 1;
}

typedef struct wl_shm_buf {
	struct wl_buffer *buffer;
	uint32_t *pixels;
	size_t size;
	int width;
	int height;
	bool busy;
	bool has_dirty_rect;
	int dirty_x;
	int dirty_y;
	int dirty_w;
	int dirty_h;
} wl_shm_buf_t;

typedef struct wl_out_info {
	bool used;
	uint32_t reg_name;
	struct wl_output *wl_out;
	char name[64];
	int x;
	int y;
	int width;
	int height;
} wl_out_info_t;

typedef struct wl_ctx {
	struct wl_display *display;
	struct wl_registry *registry;
	struct wl_compositor *compositor;
	struct wl_shm *shm;
	struct zwlr_layer_shell_v1 *layer_shell;
	uint32_t layer_shell_ver;
	struct wl_seat *seat;
	uint32_t seat_reg_name;
	struct wl_pointer *pointer;
	struct wl_keyboard *keyboard;

	wl_out_info_t outputs[MAX_WL_OUTPUTS];

	struct xkb_context *xkb_ctx;
	struct xkb_keymap *xkb_keymap;
	struct xkb_state *xkb_state;

	/* Popover layer surface (triple-buffered SHM ring, zero in-flight overwrite) */
	struct wl_surface *pop_surface;
	struct zwlr_layer_surface_v1 *pop_layer;
	struct wl_output *pop_bound_output;
	wl_shm_buf_t pop_bufs[WL_BUF_RING_SIZE];
	int pop_w;
	int pop_h;
	bool pop_configured;
	int card_x, card_y, card_w, card_h;

	/* Unified 3-Mode Dock surface (triple-buffered SHM ring) */
	struct wl_surface *dock_surface;
	struct zwlr_layer_surface_v1 *dock_layer;
	struct wl_output *dock_bound_output;
	dock_mode_t dock_surface_mode;
	wl_shm_buf_t dock_bufs[WL_BUF_RING_SIZE];
	int dock_w;
	int dock_h;
	int dock_req_w;
	int dock_req_h;
	int dock_kb_mode; /* -1=unset, 0=none, 1=on_demand */
	bool dock_configured;
	int dock_region_mode; /* 0=unset, 1=corner-col, 2=corner-exp, 3=vert-tuck, 4=vert-idle, 5=vert-hov, 6=vert-ctx */
	bool dock_region_ctx_open;
	int dock_region_ctx_x;
	int dock_region_ctx_y;
	int dock_region_pill_y;
	int dock_region_pill_h;

	/* Pointer & keyboard focus tracking */
	struct wl_surface *ptr_surface;
	struct wl_surface *kb_surface;
	int ptr_x;
	int ptr_y;

	/* Background theme/output/dock watcher & live curvewm subscribe stream */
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
} wl_ctx_t;

static void on_shm_buf_release(void *data, struct wl_buffer *wl_buf)
{
	(void)wl_buf;
	wl_shm_buf_t *b = data;
	b->busy = false;
}

static const struct wl_buffer_listener SHM_BUF_LISTENER = {
	.release = on_shm_buf_release,
};

static void shm_buf_destroy(wl_shm_buf_t *b)
{
	if (b->buffer) {
		wl_buffer_destroy(b->buffer);
		b->buffer = NULL;
	}
	if (b->pixels && b->size > 0) {
		munmap(b->pixels, b->size);
		b->pixels = NULL;
	}
	b->size = 0;
	b->width = 0;
	b->height = 0;
	b->busy = false;
	b->has_dirty_rect = false;
}

static void shm_ring_destroy(wl_shm_buf_t ring[WL_BUF_RING_SIZE])
{
	for (int i = 0; i < WL_BUF_RING_SIZE; i++)
		shm_buf_destroy(&ring[i]);
}

static bool shm_buf_alloc_one(struct wl_shm *shm, wl_shm_buf_t *b, int w, int h)
{
	if (w <= 0 || h <= 0) return false;
	if (b->buffer && b->width == w && b->height == h)
		return true;
	shm_buf_destroy(b);

	int stride = w * 4;
	size_t sz = (size_t)stride * (size_t)h;

	const char *dir = getenv("XDG_RUNTIME_DIR");
	if (!dir || !*dir) dir = "/tmp";
	char tmpl[256];
	snprintf(tmpl, sizeof(tmpl), "%s/curve-shell-shm-XXXXXX", dir);
	int fd = mkstemp(tmpl);
	if (fd < 0) return false;
	unlink(tmpl);

	if (ftruncate(fd, (off_t)sz) < 0) {
		close(fd);
		return false;
	}

	uint32_t *mem = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (mem == MAP_FAILED) {
		close(fd);
		return false;
	}

	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)sz);
	close(fd);
	if (!pool) {
		munmap(mem, sz);
		return false;
	}

	b->buffer = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	if (!b->buffer) {
		munmap(mem, sz);
		return false;
	}
	wl_buffer_add_listener(b->buffer, &SHM_BUF_LISTENER, b);
	b->pixels = mem;
	b->size = sz;
	b->width = w;
	b->height = h;
	b->busy = false;
	b->has_dirty_rect = false;
	return true;
}

/* Acquire a non-busy SHM buffer from the 3-slot ring.
 * NEVER returns an in-flight compositor buffer! */
static wl_shm_buf_t *shm_ring_acquire(struct wl_shm *shm,
                                      wl_shm_buf_t ring[WL_BUF_RING_SIZE],
                                      int w, int h)
{
	for (int i = 0; i < WL_BUF_RING_SIZE; i++) {
		if (!ring[i].busy) {
			if (!shm_buf_alloc_one(shm, &ring[i], w, h))
				return NULL;
			return &ring[i];
		}
	}
	return NULL;
}

/* ---------- Multi-Monitor Output Lookup ---------- */

static struct wl_output *find_active_wl_output(wl_ctx_t *ctx)
{
	if (ctx->st->wm.active_output[0]) {
		for (int i = 0; i < MAX_WL_OUTPUTS; i++) {
			if (ctx->outputs[i].used && ctx->outputs[i].wl_out &&
			    ctx->outputs[i].name[0] &&
			    strcmp(ctx->outputs[i].name, ctx->st->wm.active_output) == 0) {
				return ctx->outputs[i].wl_out;
			}
		}
	}
	if (ctx->st->wm.has_active_output_geom) {
		for (int i = 0; i < MAX_WL_OUTPUTS; i++) {
			if (ctx->outputs[i].used && ctx->outputs[i].wl_out &&
			    ctx->outputs[i].x == ctx->st->wm.active_out_x &&
			    ctx->outputs[i].y == ctx->st->wm.active_out_y) {
				return ctx->outputs[i].wl_out;
			}
		}
	}
	for (int i = 0; i < MAX_WL_OUTPUTS; i++) {
		if (ctx->outputs[i].used && ctx->outputs[i].wl_out)
			return ctx->outputs[i].wl_out;
	}
	return NULL;
}

/* ---------- Popover Surface Lifecycle & Rendering ---------- */

static void pop_destroy_surface_only(wl_ctx_t *ctx)
{
	if (ctx->ptr_surface == ctx->pop_surface)
		ctx->ptr_surface = NULL;
	if (ctx->kb_surface == ctx->pop_surface)
		ctx->kb_surface = NULL;
	if (ctx->pop_layer) {
		zwlr_layer_surface_v1_destroy(ctx->pop_layer);
		ctx->pop_layer = NULL;
	}
	if (ctx->pop_surface) {
		wl_surface_destroy(ctx->pop_surface);
		ctx->pop_surface = NULL;
	}
	shm_ring_destroy(ctx->pop_bufs);
	ctx->pop_bound_output = NULL;
	ctx->pop_configured = false;
}

static void pop_destroy(wl_ctx_t *ctx)
{
	pop_destroy_surface_only(ctx);
	ctx->st->active_view = VIEW_NONE;
}

static void clamp_rect(int *x, int *y, int *w, int *h, int max_w, int max_h)
{
	int x0 = *x < 0 ? 0 : *x;
	int y0 = *y < 0 ? 0 : *y;
	int x1 = (*x + *w) > max_w ? max_w : (*x + *w);
	int y1 = (*y + *h) > max_h ? max_h : (*y + *h);
	if (x1 < x0) x1 = x0;
	if (y1 < y0) y1 = y0;
	*x = x0;
	*y = y0;
	*w = x1 - x0;
	*h = y1 - y0;
}

static void pop_render(wl_ctx_t *ctx)
{
	if (!ctx->pop_surface || !ctx->pop_configured || ctx->st->active_view == VIEW_NONE)
		return;
	if (ctx->pop_w <= 0 || ctx->pop_h <= 0) return;

	wl_shm_buf_t *b = shm_ring_acquire(ctx->shm, ctx->pop_bufs, ctx->pop_w, ctx->pop_h);
	if (!b) {
		/* All 3 buffers are still held by compositor; keep want_redraw=true
		 * so we render immediately when wl_buffer.release arrives! */
		ctx->st->want_redraw = true;
		return;
	}

	ui_surface_t surf;
	if (!ui_surface_init(&surf, b->pixels, ctx->pop_w, ctx->pop_h))
		return;

	if (b->has_dirty_rect) {
		ui_clear_rect(&surf, b->dirty_x, b->dirty_y, b->dirty_w, b->dirty_h);
	}

	view_card_rect(ctx->st, ctx->pop_w, ctx->pop_h,
	               &ctx->card_x, &ctx->card_y, &ctx->card_w, &ctx->card_h);
	view_render_popover(ctx->st, &surf, ctx->fonts, ctx->card_x, ctx->card_y);
	ui_surface_fini(&surf);

	int nx = ctx->card_x - 2;
	int ny = ctx->card_y - 2;
	int nw = ctx->card_w + 4;
	int nh = ctx->card_h + 4;
	clamp_rect(&nx, &ny, &nw, &nh, ctx->pop_w, ctx->pop_h);

	int dmg_x = nx, dmg_y = ny, dmg_w = nw, dmg_h = nh;
	if (b->has_dirty_rect && b->dirty_w > 0 && b->dirty_h > 0) {
		int ux0 = nx < b->dirty_x ? nx : b->dirty_x;
		int uy0 = ny < b->dirty_y ? ny : b->dirty_y;
		int ux1 = (nx + nw) > (b->dirty_x + b->dirty_w) ? (nx + nw) : (b->dirty_x + b->dirty_w);
		int uy1 = (ny + nh) > (b->dirty_y + b->dirty_h) ? (ny + nh) : (b->dirty_y + b->dirty_h);
		dmg_x = ux0;
		dmg_y = uy0;
		dmg_w = ux1 - ux0;
		dmg_h = uy1 - uy0;
		clamp_rect(&dmg_x, &dmg_y, &dmg_w, &dmg_h, ctx->pop_w, ctx->pop_h);
	}

	b->dirty_x = nx;
	b->dirty_y = ny;
	b->dirty_w = nw;
	b->dirty_h = nh;
	b->has_dirty_rect = true;
	b->busy = true;

	wl_surface_attach(ctx->pop_surface, b->buffer, 0, 0);
	wl_surface_damage_buffer(ctx->pop_surface, dmg_x, dmg_y,
	                         dmg_w > 0 ? dmg_w : ctx->pop_w,
	                         dmg_h > 0 ? dmg_h : ctx->pop_h);
	wl_surface_commit(ctx->pop_surface);
	ctx->st->want_redraw = false;
}

static void pop_layer_configure(void *data, struct zwlr_layer_surface_v1 *ls,
                                uint32_t serial, uint32_t w, uint32_t h)
{
	wl_ctx_t *ctx = data;
	zwlr_layer_surface_v1_ack_configure(ls, serial);
	ctx->pop_w = w > 0 ? (int)w : 1280;
	ctx->pop_h = h > 0 ? (int)h : 720;
	ctx->pop_configured = true;
	pop_render(ctx);
}

static void pop_layer_closed(void *data, struct zwlr_layer_surface_v1 *ls)
{
	(void)ls;
	wl_ctx_t *ctx = data;
	pop_destroy(ctx);
	if (!ctx->opts->daemon_mode && !ctx->opts->dock_only)
		ctx->quit = true;
}

static const struct zwlr_layer_surface_v1_listener POP_LAYER_LISTENER = {
	.configure = pop_layer_configure,
	.closed = pop_layer_closed,
};

static void pop_ensure_mapped(wl_ctx_t *ctx)
{
	if (ctx->st->active_view == VIEW_NONE) {
		pop_destroy(ctx);
		return;
	}

	struct wl_output *target_out = find_active_wl_output(ctx);
	if (ctx->pop_surface && ctx->pop_bound_output != target_out) {
		pop_destroy_surface_only(ctx);
	}

	if (ctx->pop_surface) {
		if (ctx->pop_layer) {
			zwlr_layer_surface_v1_set_keyboard_interactivity(
				ctx->pop_layer, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
		}
		if (ctx->pop_configured)
			pop_render(ctx);
		return;
	}

	ctx->pop_bound_output = target_out;
	ctx->pop_surface = wl_compositor_create_surface(ctx->compositor);
	ctx->pop_layer = zwlr_layer_shell_v1_get_layer_surface(
		ctx->layer_shell, ctx->pop_surface, target_out,
		ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "curve-shell-popover");
	zwlr_layer_surface_v1_set_anchor(ctx->pop_layer,
		ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
		ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
		ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
		ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
	zwlr_layer_surface_v1_set_size(ctx->pop_layer, 0, 0);
	zwlr_layer_surface_v1_set_exclusive_zone(ctx->pop_layer, -1);
	zwlr_layer_surface_v1_set_keyboard_interactivity(
		ctx->pop_layer, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
	zwlr_layer_surface_v1_add_listener(ctx->pop_layer, &POP_LAYER_LISTENER, ctx);
	wl_surface_commit(ctx->pop_surface);
}

/* ---------- Dock Surface Lifecycle & Rendering ---------- */

static void dock_destroy_wl(wl_ctx_t *ctx)
{
	if (ctx->ptr_surface == ctx->dock_surface)
		ctx->ptr_surface = NULL;
	if (ctx->kb_surface == ctx->dock_surface)
		ctx->kb_surface = NULL;
	if (ctx->dock_layer) {
		zwlr_layer_surface_v1_destroy(ctx->dock_layer);
		ctx->dock_layer = NULL;
	}
	if (ctx->dock_surface) {
		wl_surface_destroy(ctx->dock_surface);
		ctx->dock_surface = NULL;
	}
	shm_ring_destroy(ctx->dock_bufs);
	ctx->dock_bound_output = NULL;
	ctx->dock_configured = false;
	ctx->dock_req_w = 0;
	ctx->dock_req_h = 0;
	ctx->dock_kb_mode = -1;
	ctx->dock_region_mode = 0;
	ctx->dock_region_ctx_open = false;
}

static void add_q2_region_bands(struct wl_region *reg, int buf_w, int buf_h, int r, int step)
{
	for (int band = 0; band < buf_h; band += step) {
		int y_bot = band + step;
		if (y_bot > buf_h) y_bot = buf_h;
		int dy = buf_h - y_bot;
		if (dy < 0) dy = 0;
		int span_x = 0;
		if (dy < r) {
			while ((span_x + 1) * (span_x + 1) + dy * dy <= r * r)
				span_x++;
		}
		if (span_x > 0) {
			int rx = buf_w - span_x;
			if (rx < 0) rx = 0;
			wl_region_add(reg, rx, band, buf_w - rx, y_bot - band);
		}
	}
}

static void get_active_wl_output_geom(wl_ctx_t *ctx, int *out_w, int *out_h)
{
	int w = 1280, h = 720;
	if (ctx->st->wm.has_active_output_geom &&
	    ctx->st->wm.active_out_w > 0 && ctx->st->wm.active_out_h > 0) {
		w = ctx->st->wm.active_out_w;
		h = ctx->st->wm.active_out_h;
	} else {
		struct wl_output *target = find_active_wl_output(ctx);
		for (int i = 0; i < MAX_WL_OUTPUTS; i++) {
			if (ctx->outputs[i].used && ctx->outputs[i].wl_out == target &&
			    ctx->outputs[i].width > 0 && ctx->outputs[i].height > 0) {
				w = ctx->outputs[i].width;
				h = ctx->outputs[i].height;
				break;
			}
		}
	}
	if (out_w) *out_w = w;
	if (out_h) *out_h = h;
}

static void dock_update_input_region(wl_ctx_t *ctx)
{
	if (!ctx->dock_surface) return;

	if (ctx->st->dock_mode == DOCK_MODE_VERTICAL) {
		vdock_layout_t lay;
		vdock_compute_layout(ctx->st->dock_entries, ctx->st->dock_entry_count,
		                     ctx->st->dock_pinned_count, &ctx->st->vdock,
		                     ctx->dock_w, ctx->dock_h, shell_now_ms(), &lay);
		bool tucked = (ctx->st->vdock.slide >= 0.85f && !ctx->st->dock_ctx.open);
		int want_mode = tucked ? 3 :
		                (ctx->st->dock_ctx.open ? 6 :
		                 (ctx->st->vdock.hovered ? 5 : 4));
		/* Quantize pill_y/pill_h to 8px bands so hover magnification never spams wl_region */
		int qpy = (lay.pill_y / 8) * 8;
		int qph = ((lay.pill_h + 7) / 8) * 8;
		if (ctx->dock_region_mode == want_mode &&
		    ctx->dock_region_ctx_open == ctx->st->dock_ctx.open &&
		    ctx->dock_region_pill_y == qpy &&
		    ctx->dock_region_pill_h == qph &&
		    (!ctx->st->dock_ctx.open ||
		     (ctx->dock_region_ctx_x == ctx->st->dock_ctx.x &&
		      ctx->dock_region_ctx_y == ctx->st->dock_ctx.y)))
			return;

		struct wl_region *reg = wl_compositor_create_region(ctx->compositor);
		if (!reg) return;

		if (tucked) {
			/* Precise 4px hot-edge strip flush against right edge so clicks pass through */
			wl_region_add(reg, ctx->dock_w - VDOCK_HOT_EDGE_W, 0,
			              VDOCK_HOT_EDGE_W, ctx->dock_h);
		} else if (ctx->st->dock_ctx.open) {
			/* Full surface while context menu is open so outside click dismisses cleanly */
			wl_region_add(reg, 0, 0, ctx->dock_w, ctx->dock_h);
		} else if (ctx->st->vdock.hovered) {
			int rx = ctx->dock_w - VDOCK_EDGE_MARGIN - VDOCK_PILL_W - 34;
			if (rx < 0) rx = 0;
			int ry = lay.pill_y - 16;
			int rh = lay.pill_h + 32;
			if (ry < 0) { rh += ry; ry = 0; }
			if (ry + rh > ctx->dock_h) rh = ctx->dock_h - ry;
			wl_region_add(reg, rx, ry, ctx->dock_w - rx, rh);
		} else {
			/* Tight vertical pill + right margin; clicks to the left pass straight through */
			int rx = ctx->dock_w - VDOCK_EDGE_MARGIN - VDOCK_PILL_W - 4;
			if (rx < 0) rx = 0;
			int ry = lay.pill_y - 4;
			int rh = lay.pill_h + 8;
			if (ry < 0) { rh += ry; ry = 0; }
			if (ry + rh > ctx->dock_h) rh = ctx->dock_h - ry;
			wl_region_add(reg, rx, ry, ctx->dock_w - rx, rh);
		}

		wl_surface_set_input_region(ctx->dock_surface, reg);
		wl_region_destroy(reg);
		ctx->dock_region_mode = want_mode;
		ctx->dock_region_ctx_open = ctx->st->dock_ctx.open;
		ctx->dock_region_ctx_x = ctx->st->dock_ctx.x;
		ctx->dock_region_ctx_y = ctx->st->dock_ctx.y;
		ctx->dock_region_pill_y = qpy;
		ctx->dock_region_pill_h = qph;
		return;
	}

	int want_mode = ctx->st->dock_expanded ? 2 : 1;
	bool want_ctx = ctx->st->dock_expanded && ctx->st->dock_ctx.open;
	if (ctx->dock_region_mode == want_mode &&
	    ctx->dock_region_ctx_open == want_ctx &&
	    (!want_ctx || (ctx->dock_region_ctx_x == ctx->st->dock_ctx.x &&
	                   ctx->dock_region_ctx_y == ctx->st->dock_ctx.y)))
		return;

	struct wl_region *reg = wl_compositor_create_region(ctx->compositor);
	if (!reg) return;

	if (!ctx->st->dock_expanded) {
		/* Exact quarter-circle input region flush with bottom-right corner so clicks outside pass through */
		add_q2_region_bands(reg, ctx->dock_w, ctx->dock_h, (int)DOCK_COLLAPSED_RADIUS + 1, 2);
	} else {
		/* Banded Q2 quarter-circle fan approximation + optional right-click context menu rect */
		add_q2_region_bands(reg, ctx->dock_w, ctx->dock_h, (int)DOCK_EXPANDED_RADIUS + 2, 4);
		if (want_ctx) {
			wl_region_add(reg, ctx->st->dock_ctx.x, ctx->st->dock_ctx.y,
			              ctx->st->dock_ctx.w, ctx->st->dock_ctx.h);
		}
	}
	wl_surface_set_input_region(ctx->dock_surface, reg);
	wl_region_destroy(reg);
	ctx->dock_region_mode = want_mode;
	ctx->dock_region_ctx_open = want_ctx;
	ctx->dock_region_ctx_x = ctx->st->dock_ctx.x;
	ctx->dock_region_ctx_y = ctx->st->dock_ctx.y;
}

static void dock_render_wl(wl_ctx_t *ctx)
{
	if (ctx->st->dock_mode == DOCK_MODE_OFF || ctx->st->dock_hidden) {
		dock_destroy_wl(ctx);
		ctx->st->want_dock_redraw = false;
		return;
	}
	if (!ctx->dock_surface || !ctx->dock_configured) return;

	int target_w = DOCK_COLLAPSED_SIZE;
	int target_h = DOCK_COLLAPSED_SIZE;
	if (ctx->st->dock_mode == DOCK_MODE_VERTICAL) {
		int ow = 1280, oh = 720;
		get_active_wl_output_geom(ctx, &ow, &oh);
		int bh = ctx->st->wm.bar_height > 0 ? ctx->st->wm.bar_height : 38;
		ctx->st->vdock.out_w = ow;
		ctx->st->vdock.out_h = oh;
		ctx->st->vdock.bar_h = bh;
		target_w = VDOCK_SURF_W;
		target_h = vdock_desired_surface_height(ctx->st->dock_entry_count,
		                                        ctx->st->dock_pinned_count, oh, bh);
	} else {
		target_w = ctx->st->dock_expanded ? DOCK_EXPANDED_SIZE : DOCK_COLLAPSED_SIZE;
		target_h = target_w;
	}

	if (ctx->layer_shell_ver >= 4 && ctx->dock_layer) {
		int want_kb = ((ctx->st->dock_mode == DOCK_MODE_CORNER && ctx->st->dock_expanded) ||
		               ctx->st->dock_ctx.open) ? 1 : 0;
		if (ctx->dock_kb_mode != want_kb) {
			zwlr_layer_surface_v1_set_keyboard_interactivity(
				ctx->dock_layer,
				want_kb ? ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND
				        : ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
			ctx->dock_kb_mode = want_kb;
		}
	}

	if (ctx->dock_w != target_w || ctx->dock_h != target_h) {
		if (ctx->dock_req_w != target_w || ctx->dock_req_h != target_h) {
			ctx->dock_req_w = target_w;
			ctx->dock_req_h = target_h;
			ctx->dock_region_mode = 0;
			zwlr_layer_surface_v1_set_size(ctx->dock_layer, (uint32_t)target_w, (uint32_t)target_h);
			wl_surface_commit(ctx->dock_surface);
			ctx->st->want_dock_redraw = false;
			return;
		}
		/* Compositor already configured a clamped size for this target; render safely at (dock_w, dock_h) */
		if (ctx->dock_w <= 0 || ctx->dock_h <= 0)
			return;
	}

	wl_shm_buf_t *b = shm_ring_acquire(ctx->shm, ctx->dock_bufs, ctx->dock_w, ctx->dock_h);
	if (!b) {
		ctx->st->want_dock_redraw = true;
		return;
	}

	ui_surface_t surf;
	if (!ui_surface_init(&surf, b->pixels, ctx->dock_w, ctx->dock_h))
		return;

	dock_render(ctx->st, &surf, ctx->fonts);
	if (ctx->st->dock_mode == DOCK_MODE_CORNER && !ctx->st->dock_expanded)
		dock_mark_dot_drawn(ctx->st);
	ui_surface_fini(&surf);

	dock_update_input_region(ctx);
	b->busy = true;
	wl_surface_attach(ctx->dock_surface, b->buffer, 0, 0);
	wl_surface_damage_buffer(ctx->dock_surface, 0, 0, ctx->dock_w, ctx->dock_h);
	wl_surface_commit(ctx->dock_surface);
	ctx->st->want_dock_redraw = false;
}

static void dock_layer_configure(void *data, struct zwlr_layer_surface_v1 *ls,
                                 uint32_t serial, uint32_t w, uint32_t h)
{
	wl_ctx_t *ctx = data;
	zwlr_layer_surface_v1_ack_configure(ls, serial);
	if (w == 0 || h == 0) return;
	ctx->dock_w = (int)w;
	ctx->dock_h = (int)h;
	if (ctx->dock_req_w == 0 || ctx->dock_req_h == 0) {
		ctx->dock_req_w = (int)w;
		ctx->dock_req_h = (int)h;
	}
	ctx->dock_configured = true;
	ctx->dock_region_mode = 0;
	dock_render_wl(ctx);
}

static void dock_layer_closed(void *data, struct zwlr_layer_surface_v1 *ls)
{
	(void)ls;
	wl_ctx_t *ctx = data;
	dock_destroy_wl(ctx);
}

static const struct zwlr_layer_surface_v1_listener DOCK_LAYER_LISTENER = {
	.configure = dock_layer_configure,
	.closed = dock_layer_closed,
};

static void dock_create_wl(wl_ctx_t *ctx)
{
	dock_destroy_wl(ctx);
	if (ctx->st->dock_mode == DOCK_MODE_OFF || ctx->st->dock_hidden) return;
	struct wl_output *target_out = find_active_wl_output(ctx);
	ctx->dock_bound_output = target_out;
	ctx->dock_surface_mode = ctx->st->dock_mode;
	ctx->dock_surface = wl_compositor_create_surface(ctx->compositor);
	if (!ctx->dock_surface) return;
	ctx->dock_layer = zwlr_layer_shell_v1_get_layer_surface(
		ctx->layer_shell, ctx->dock_surface, target_out,
		ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "curve-shell-dock");
	if (!ctx->dock_layer) {
		wl_surface_destroy(ctx->dock_surface);
		ctx->dock_surface = NULL;
		return;
	}

	if (ctx->st->dock_mode == DOCK_MODE_VERTICAL) {
		int ow = 1280, oh = 720;
		get_active_wl_output_geom(ctx, &ow, &oh);
		int bh = ctx->st->wm.bar_height > 0 ? ctx->st->wm.bar_height : 38;
		ctx->st->vdock.out_w = ow;
		ctx->st->vdock.out_h = oh;
		ctx->st->vdock.bar_h = bh;
		int sh = vdock_desired_surface_height(ctx->st->dock_entry_count,
		                                      ctx->st->dock_pinned_count, oh, bh);
		/* Vertically centered on the RIGHT edge, strictly clearing the 38px top bar */
		zwlr_layer_surface_v1_set_anchor(ctx->dock_layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
		zwlr_layer_surface_v1_set_margin(ctx->dock_layer, bh + 8, 0, 8, 0);
		zwlr_layer_surface_v1_set_size(ctx->dock_layer, (uint32_t)VDOCK_SURF_W, (uint32_t)sh);
		ctx->dock_req_w = VDOCK_SURF_W;
		ctx->dock_req_h = sh;
	} else {
		zwlr_layer_surface_v1_set_anchor(ctx->dock_layer,
			ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
		zwlr_layer_surface_v1_set_margin(ctx->dock_layer, 0, 0, 0, 0);
		zwlr_layer_surface_v1_set_size(ctx->dock_layer, DOCK_COLLAPSED_SIZE, DOCK_COLLAPSED_SIZE);
		ctx->dock_req_w = DOCK_COLLAPSED_SIZE;
		ctx->dock_req_h = DOCK_COLLAPSED_SIZE;
	}
	zwlr_layer_surface_v1_set_exclusive_zone(ctx->dock_layer, 0);
	zwlr_layer_surface_v1_set_keyboard_interactivity(
		ctx->dock_layer, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
	ctx->dock_kb_mode = 0;
	zwlr_layer_surface_v1_add_listener(ctx->dock_layer, &DOCK_LAYER_LISTENER, ctx);
	wl_surface_commit(ctx->dock_surface);
}

/* ---------- wl_output Listener ---------- */

static void on_out_geom(void *data, struct wl_output *wl_out, int32_t x, int32_t y,
                        int32_t pw, int32_t ph, int32_t sub, const char *make,
                        const char *model, int32_t transform)
{
	(void)wl_out; (void)pw; (void)ph; (void)sub; (void)make; (void)model; (void)transform;
	wl_out_info_t *oi = data;
	oi->x = x;
	oi->y = y;
}

static void on_out_mode(void *data, struct wl_output *wl_out, uint32_t flags,
                        int32_t w, int32_t h, int32_t refresh)
{
	(void)wl_out; (void)refresh;
	wl_out_info_t *oi = data;
	if (flags & WL_OUTPUT_MODE_CURRENT) {
		oi->width = w;
		oi->height = h;
	}
}

static void on_out_done(void *d, struct wl_output *o) { (void)d; (void)o; }
static void on_out_scale(void *d, struct wl_output *o, int32_t s) { (void)d; (void)o; (void)s; }

static void on_out_name(void *data, struct wl_output *wl_out, const char *name)
{
	(void)wl_out;
	wl_out_info_t *oi = data;
	if (name)
		snprintf(oi->name, sizeof(oi->name), "%s", name);
}

static void on_out_desc(void *d, struct wl_output *o, const char *desc)
{
	(void)d; (void)o; (void)desc;
}

static const struct wl_output_listener OUT_LISTENER = {
	.geometry = on_out_geom,
	.mode = on_out_mode,
	.done = on_out_done,
	.scale = on_out_scale,
	.name = on_out_name,
	.description = on_out_desc,
};

/* ---------- Pointer & Keyboard Listeners ---------- */

static void on_ptr_enter(void *data, struct wl_pointer *ptr, uint32_t serial,
                         struct wl_surface *surface, wl_fixed_t sx, wl_fixed_t sy)
{
	(void)ptr; (void)serial;
	wl_ctx_t *ctx = data;
	ctx->ptr_surface = surface;
	ctx->ptr_x = wl_fixed_to_int(sx);
	ctx->ptr_y = wl_fixed_to_int(sy);

	if (surface == ctx->dock_surface) {
		if (ctx->st->dock_mode == DOCK_MODE_CORNER &&
		    !ctx->st->dock_expanded && !ctx->st->dock_hidden) {
			dock_update_cursor_global(ctx->st, (float)ctx->ptr_x, (float)ctx->ptr_y,
			                          0.0f, 0.0f, (float)ctx->dock_w, (float)ctx->dock_h);
			dock_dot_step(ctx->st, 0.35f);
		}
		dock_pointer_move(ctx->st, ctx->ptr_x, ctx->ptr_y, ctx->dock_w, ctx->dock_h);
	} else if (surface == ctx->pop_surface) {
		view_pointer_move(ctx->st, ctx->ptr_x - ctx->card_x, ctx->ptr_y - ctx->card_y);
	}
}

static void on_ptr_leave(void *data, struct wl_pointer *ptr, uint32_t serial,
                         struct wl_surface *surface)
{
	(void)ptr; (void)serial;
	wl_ctx_t *ctx = data;
	if (surface == ctx->dock_surface) {
		dock_pointer_leave(ctx->st);
	} else if (surface == ctx->pop_surface) {
		/* NEVER dismiss a bar menu on pointer-leave; only clear hover highlight */
		if (!ctx->st->dragging_vol && !ctx->st->dragging_bright)
			view_pointer_move(ctx->st, -1, -1);
	}
	if (ctx->ptr_surface == surface)
		ctx->ptr_surface = NULL;
}

static void on_ptr_motion(void *data, struct wl_pointer *ptr, uint32_t time,
                          wl_fixed_t sx, wl_fixed_t sy)
{
	(void)ptr; (void)time;
	wl_ctx_t *ctx = data;
	ctx->ptr_x = wl_fixed_to_int(sx);
	ctx->ptr_y = wl_fixed_to_int(sy);

	if (ctx->ptr_surface == ctx->dock_surface) {
		if (ctx->st->dock_mode == DOCK_MODE_CORNER &&
		    !ctx->st->dock_expanded && !ctx->st->dock_hidden) {
			dock_update_cursor_global(ctx->st, (float)ctx->ptr_x, (float)ctx->ptr_y,
			                          0.0f, 0.0f, (float)ctx->dock_w, (float)ctx->dock_h);
			dock_dot_step(ctx->st, 0.35f);
		}
		dock_pointer_move(ctx->st, ctx->ptr_x, ctx->ptr_y, ctx->dock_w, ctx->dock_h);
	} else if (ctx->ptr_surface == ctx->pop_surface) {
		view_pointer_move(ctx->st, ctx->ptr_x - ctx->card_x, ctx->ptr_y - ctx->card_y);
	}
}

static void on_ptr_button(void *data, struct wl_pointer *ptr, uint32_t serial,
                          uint32_t time, uint32_t button, uint32_t state)
{
	(void)ptr; (void)serial; (void)time;
	wl_ctx_t *ctx = data;
	bool pressed = (state == WL_POINTER_BUTTON_STATE_PRESSED);
	uint32_t btn = (button == EV_BTN_LEFT) ? 1u :
	               (button == EV_BTN_MIDDLE) ? 2u :
	               (button == EV_BTN_RIGHT) ? 3u : 0u;
	if (btn == 0) return;

	if (ctx->ptr_surface == ctx->dock_surface) {
		dock_pointer_button(ctx->st, ctx->ptr_x, ctx->ptr_y,
		                    ctx->dock_w, ctx->dock_h, btn, pressed);
	} else if (ctx->ptr_surface == ctx->pop_surface) {
		int rx = ctx->ptr_x - ctx->card_x;
		int ry = ctx->ptr_y - ctx->card_y;
		bool inside = (rx >= 0 && rx < ctx->card_w && ry >= 0 && ry < ctx->card_h);
		if (pressed && !inside && !ctx->st->dragging_vol &&
		    !ctx->st->dragging_bright && !ctx->st->dragging_mic) {
			if (ctx->st->dock_expanded)
				dock_collapse(ctx->st, false);
			shell_notify_outside_dismiss(ctx->st);
			return;
		}
		view_pointer_button(ctx->st, rx, ry, btn, pressed);
	}
}

static void on_ptr_axis(void *data, struct wl_pointer *ptr, uint32_t time,
                        uint32_t axis, wl_fixed_t value)
{
	(void)ptr; (void)time;
	wl_ctx_t *ctx = data;
	if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL &&
	    axis != WL_POINTER_AXIS_HORIZONTAL_SCROLL)
		return;
	double v = wl_fixed_to_double(value);
	int step = v > 0.0 ? 1 : (v < 0.0 ? -1 : 0);
	if (step == 0) return;
	if (ctx->ptr_surface == ctx->dock_surface) {
		dock_pointer_scroll(ctx->st, step);
	} else if (ctx->ptr_surface == ctx->pop_surface &&
	           axis == WL_POINTER_AXIS_VERTICAL_SCROLL) {
		view_pointer_scroll(ctx->st, step);
	}
}

static void on_ptr_frame(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void on_ptr_axis_source(void *d, struct wl_pointer *p, uint32_t s) { (void)d; (void)p; (void)s; }
static void on_ptr_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d; (void)p; (void)t; (void)a; }
static void on_ptr_axis_discrete(void *d, struct wl_pointer *p, uint32_t a, int32_t s) { (void)d; (void)p; (void)a; (void)s; }

static const struct wl_pointer_listener PTR_LISTENER = {
	.enter = on_ptr_enter,
	.leave = on_ptr_leave,
	.motion = on_ptr_motion,
	.button = on_ptr_button,
	.axis = on_ptr_axis,
	.frame = on_ptr_frame,
	.axis_source = on_ptr_axis_source,
	.axis_stop = on_ptr_axis_stop,
	.axis_discrete = on_ptr_axis_discrete,
};

static void reset_xkb_depressed_mods(wl_ctx_t *ctx)
{
	if (!ctx->xkb_state)
		return;
	xkb_mod_mask_t locked = xkb_state_serialize_mods(
		ctx->xkb_state, XKB_STATE_MODS_LOCKED);
	xkb_layout_index_t grp = xkb_state_serialize_layout(
		ctx->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);
	xkb_state_update_mask(ctx->xkb_state, 0, 0, locked, 0, 0, grp);
}

static void release_wl_pointer(wl_ctx_t *ctx)
{
	if (!ctx->pointer)
		return;
	ctx->ptr_surface = NULL;
	ctx->st->dragging_vol = false;
	ctx->st->dragging_bright = false;
	if (wl_pointer_get_version(ctx->pointer) >= WL_POINTER_RELEASE_SINCE_VERSION)
		wl_pointer_release(ctx->pointer);
	else
		wl_pointer_destroy(ctx->pointer);
	ctx->pointer = NULL;
}

static void release_wl_keyboard(wl_ctx_t *ctx)
{
	if (!ctx->keyboard)
		return;
	ctx->kb_surface = NULL;
	if (wl_keyboard_get_version(ctx->keyboard) >= WL_KEYBOARD_RELEASE_SINCE_VERSION)
		wl_keyboard_release(ctx->keyboard);
	else
		wl_keyboard_destroy(ctx->keyboard);
	ctx->keyboard = NULL;
	if (ctx->xkb_state) {
		xkb_state_unref(ctx->xkb_state);
		ctx->xkb_state = ctx->xkb_keymap ? xkb_state_new(ctx->xkb_keymap) : NULL;
	}
}

static void on_kb_keymap(void *data, struct wl_keyboard *kb, uint32_t fmt,
                         int32_t fd, uint32_t size)
{
	(void)kb;
	wl_ctx_t *ctx = data;
	if (fmt != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) {
		close(fd);
		return;
	}
	char *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (map == MAP_FAILED) return;

	if (ctx->xkb_state) {
		xkb_state_unref(ctx->xkb_state);
		ctx->xkb_state = NULL;
	}
	if (ctx->xkb_keymap) {
		xkb_keymap_unref(ctx->xkb_keymap);
		ctx->xkb_keymap = NULL;
	}
	ctx->xkb_keymap = xkb_keymap_new_from_string(
		ctx->xkb_ctx, map, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
	munmap(map, size);
	if (ctx->xkb_keymap)
		ctx->xkb_state = xkb_state_new(ctx->xkb_keymap);
}

static void on_kb_enter(void *data, struct wl_keyboard *k, uint32_t s,
                        struct wl_surface *sf, struct wl_array *ks)
{
	(void)k; (void)s; (void)ks;
	wl_ctx_t *ctx = data;
	ctx->kb_surface = sf;
	/* Clear any stale depressed/latched modifier bits before compositor sends fresh modifiers */
	reset_xkb_depressed_mods(ctx);
}

static void on_kb_leave(void *data, struct wl_keyboard *k, uint32_t s,
                        struct wl_surface *sf)
{
	(void)k; (void)s;
	wl_ctx_t *ctx = data;
	if (ctx->kb_surface == sf)
		ctx->kb_surface = NULL;
	reset_xkb_depressed_mods(ctx);
}

static void on_kb_key(void *data, struct wl_keyboard *kb, uint32_t serial,
                      uint32_t time, uint32_t key, uint32_t state)
{
	(void)kb; (void)serial; (void)time;
	wl_ctx_t *ctx = data;
	if (state != WL_KEYBOARD_KEY_STATE_PRESSED) return;
	if (!ctx->xkb_state) return;

	uint32_t kc = key + 8;
	xkb_keysym_t sym = xkb_state_key_get_one_sym(ctx->xkb_state, kc);
	bool mod_alt = xkb_state_mod_name_is_active(
		ctx->xkb_state, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0;
	bool mod_ctrl = xkb_state_mod_name_is_active(
		ctx->xkb_state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0;
	bool mod_shift = xkb_state_mod_name_is_active(
		ctx->xkb_state, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0;
	if (shell_handle_global_shortcut(ctx->st, (uint32_t)sym,
	                                 (uint8_t)(kc <= 255 ? kc : 0),
	                                 mod_alt, mod_ctrl, mod_shift, false, false)) {
		return;
	}
	if (ctx->st->active_view == VIEW_NONE &&
	    (ctx->st->dock_expanded || ctx->st->dock_mode == DOCK_MODE_VERTICAL)) {
		if (dock_key_event(ctx->st, (uint32_t)sym))
			return;
	}
	char utf8[16] = "";
	xkb_state_key_get_utf8(ctx->xkb_state, kc, utf8, sizeof(utf8));
	view_key_event(ctx->st, (uint32_t)sym, utf8);
}

static void on_kb_modifiers(void *data, struct wl_keyboard *kb, uint32_t serial,
                            uint32_t dep, uint32_t lat, uint32_t lck, uint32_t grp)
{
	(void)kb; (void)serial;
	wl_ctx_t *ctx = data;
	if (ctx->xkb_state)
		xkb_state_update_mask(ctx->xkb_state, dep, lat, lck, 0, 0, grp);
}

static void on_kb_repeat(void *d, struct wl_keyboard *k, int32_t r, int32_t dl)
{ (void)d; (void)k; (void)r; (void)dl; }

static const struct wl_keyboard_listener KB_LISTENER = {
	.keymap = on_kb_keymap,
	.enter = on_kb_enter,
	.leave = on_kb_leave,
	.key = on_kb_key,
	.modifiers = on_kb_modifiers,
	.repeat_info = on_kb_repeat,
};

static void on_seat_caps(void *data, struct wl_seat *seat, uint32_t caps)
{
	wl_ctx_t *ctx = data;
	if (caps & WL_SEAT_CAPABILITY_POINTER) {
		if (!ctx->pointer) {
			ctx->pointer = wl_seat_get_pointer(seat);
			wl_pointer_add_listener(ctx->pointer, &PTR_LISTENER, ctx);
		}
	} else if (ctx->pointer) {
		release_wl_pointer(ctx);
	}

	if (caps & WL_SEAT_CAPABILITY_KEYBOARD) {
		if (!ctx->keyboard) {
			ctx->keyboard = wl_seat_get_keyboard(seat);
			wl_keyboard_add_listener(ctx->keyboard, &KB_LISTENER, ctx);
		}
	} else if (ctx->keyboard) {
		release_wl_keyboard(ctx);
	}
}

static void on_seat_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }

static const struct wl_seat_listener SEAT_LISTENER = {
	.capabilities = on_seat_caps,
	.name = on_seat_name,
};

/* ---------- Registry ---------- */

static void on_reg_global(void *data, struct wl_registry *reg, uint32_t name,
                          const char *iface, uint32_t version)
{
	wl_ctx_t *ctx = data;
	if (strcmp(iface, wl_compositor_interface.name) == 0) {
		ctx->compositor = wl_registry_bind(reg, name, &wl_compositor_interface,
		                                   version < 4 ? version : 4);
	} else if (strcmp(iface, wl_shm_interface.name) == 0) {
		ctx->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
	} else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
		uint32_t v = version < 4 ? version : 4;
		ctx->layer_shell_ver = v;
		ctx->layer_shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, v);
	} else if (strcmp(iface, wl_seat_interface.name) == 0 && !ctx->seat) {
		ctx->seat_reg_name = name;
		ctx->seat = wl_registry_bind(reg, name, &wl_seat_interface,
		                             version < 5 ? version : 5);
		wl_seat_add_listener(ctx->seat, &SEAT_LISTENER, ctx);
	} else if (strcmp(iface, wl_output_interface.name) == 0) {
		for (int i = 0; i < MAX_WL_OUTPUTS; i++) {
			if (!ctx->outputs[i].used) {
				uint32_t v = version < 4 ? version : 4;
				memset(&ctx->outputs[i], 0, sizeof(ctx->outputs[i]));
				ctx->outputs[i].used = true;
				ctx->outputs[i].reg_name = name;
				ctx->outputs[i].wl_out = wl_registry_bind(reg, name, &wl_output_interface, v);
				wl_output_add_listener(ctx->outputs[i].wl_out, &OUT_LISTENER, &ctx->outputs[i]);
				break;
			}
		}
	}
}

static void on_reg_remove(void *data, struct wl_registry *reg, uint32_t name)
{
	(void)reg;
	wl_ctx_t *ctx = data;
	if (ctx->seat && ctx->seat_reg_name == name) {
		release_wl_pointer(ctx);
		release_wl_keyboard(ctx);
		if (wl_seat_get_version(ctx->seat) >= WL_SEAT_RELEASE_SINCE_VERSION)
			wl_seat_release(ctx->seat);
		else
			wl_seat_destroy(ctx->seat);
		ctx->seat = NULL;
		ctx->seat_reg_name = 0;
		return;
	}
	for (int i = 0; i < MAX_WL_OUTPUTS; i++) {
		if (ctx->outputs[i].used && ctx->outputs[i].reg_name == name) {
			struct wl_output *removed = ctx->outputs[i].wl_out;
			ctx->outputs[i].used = false;
			ctx->outputs[i].wl_out = NULL;
			if (ctx->pop_bound_output == removed)
				pop_destroy_surface_only(ctx);
			if (ctx->dock_bound_output == removed)
				dock_destroy_wl(ctx);
			if (removed)
				wl_output_destroy(removed);
			if ((ctx->opts->daemon_mode || ctx->opts->dock_only) &&
			    !ctx->st->dock_hidden && !ctx->dock_surface)
				dock_create_wl(ctx);
			break;
		}
	}
}

static const struct wl_registry_listener REG_LISTENER = {
	.global = on_reg_global,
	.global_remove = on_reg_remove,
};

static void drain_wm_sub_wl(wl_ctx_t *ctx)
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

static void wl_poll_dock_cursor(wl_ctx_t *ctx)
{
	if (!(ctx->opts->daemon_mode || ctx->opts->dock_only))
		return;
	if (ctx->st->dock_mode == DOCK_MODE_OFF || ctx->st->dock_hidden ||
	    !ctx->dock_surface || !ctx->dock_configured)
		return;

	if (ctx->st->dock_mode == DOCK_MODE_VERTICAL) {
		vdock_tick(ctx->st, shell_now_ms());
		return;
	}

	if (ctx->st->dock_expanded)
		return;

	uint64_t now = shell_now_ms();
	if (now - ctx->last_cursor_poll_ms < 33ULL)
		return;
	ctx->last_cursor_poll_ms = now;

	int cx = 0, cy = 0, ox = 0, oy = 0, ow = 0, oh = 0;
	if (ipc_wm_get_cursor_pos(&cx, &cy, &ox, &oy, &ow, &oh)) {
		dock_update_cursor_global(ctx->st, (float)cx, (float)cy,
		                          (float)ox, (float)oy, (float)ow, (float)oh);
		dock_dot_step(ctx->st, 0.28f);
	}
}

static void check_bg_updates_wl(wl_ctx_t *ctx)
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
			if (ctx->st->active_view == VIEW_APP_MENU ||
			    ctx->st->active_view == VIEW_QUICK_SETTINGS)
				ctx->st->want_redraw = true;
		}
	}

	bool need_wm_poll = false;
	int out_cnt = 0;
	for (int i = 0; i < MAX_WL_OUTPUTS; i++)
		if (ctx->outputs[i].used) out_cnt++;
	if (out_cnt > 1)
		need_wm_poll = true;

	const char *home = getenv("HOME");
	if (home && *home) {
		char tpath[512];
		snprintf(tpath, sizeof(tpath), "%s/.config/curve/theme", home);
		struct stat st;
		if (stat(tpath, &st) == 0 && st.st_mtime != ctx->last_theme_mtime) {
			ctx->last_theme_mtime = st.st_mtime;
			need_wm_poll = true;
		}
	}

	if (need_wm_poll) {
		bool old_light = ctx->st->wm.theme_light;
		if (ipc_wm_get_status(&ctx->st->wm)) {
			if (ctx->st->wm.theme_light != old_light) {
				ctx->st->want_dock_redraw = true;
				if (ctx->st->active_view != VIEW_NONE)
					ctx->st->want_redraw = true;
			}
			if (ctx->dock_surface && !ctx->st->dock_expanded) {
				struct wl_output *target = find_active_wl_output(ctx);
				if (target && target != ctx->dock_bound_output)
					dock_create_wl(ctx);
			}
		}
	}
}

static void accept_ipc_client(wl_ctx_t *ctx)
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

int backend_wayland_run(shell_state_t *st, const ui_fonts_t *fonts,
                        const backend_opts_t *opts)
{
	wl_ctx_t ctx;
	memset(&ctx, 0, sizeof(ctx));
	ctx.st = st;
	ctx.fonts = fonts;
	ctx.opts = opts;
	ctx.wm_sub_fd = -1;

	signal(SIGINT, on_wl_sig);
	signal(SIGTERM, on_wl_sig);
	signal(SIGPIPE, SIG_IGN);

	ctx.display = wl_display_connect(NULL);
	if (!ctx.display) {
		fprintf(stderr, "curve-shell: failed to connect to Wayland display\n");
		return 1;
	}

	ctx.xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	ctx.registry = wl_display_get_registry(ctx.display);
	wl_registry_add_listener(ctx.registry, &REG_LISTENER, &ctx);
	wl_display_roundtrip(ctx.display);
	wl_display_roundtrip(ctx.display);

	if (!ctx.compositor || !ctx.shm || !ctx.layer_shell) {
		fprintf(stderr, "curve-shell: compositor missing wl_compositor/wl_shm/wlr-layer-shell\n");
		wl_display_disconnect(ctx.display);
		return 1;
	}

	if ((opts->daemon_mode || opts->dock_only) && !st->dock_hidden)
		dock_create_wl(&ctx);
	if (opts->daemon_mode)
		shell_notif_start(st, false);

	{
		char dpath[512];
		dock_config_path(dpath, sizeof(dpath));
		struct stat dst;
		if (stat(dpath, &dst) == 0)
			ctx.last_dock_conf_mtime = dst.st_mtime;
	}

	ctx.wm_sub_fd = ipc_wm_subscribe();

	if (opts->initial_view != VIEW_NONE) {
		shell_state_open_view(st, opts->initial_view);
		pop_ensure_mapped(&ctx);
	}

	int wl_fd = wl_display_get_fd(ctx.display);

	while (!ctx.quit && !g_wl_stop) {
		/* Apply state transitions requested by views or IPC */
		if (st->want_open_view != VIEW_NONE) {
			shell_view_t v = st->want_open_view;
			st->want_open_view = VIEW_NONE;
			shell_state_open_view(st, v);
			pop_ensure_mapped(&ctx);
		}
		if (st->want_dismiss) {
			st->want_dismiss = false;
			pop_destroy(&ctx);
			if (!opts->daemon_mode && !opts->dock_only) {
				ctx.quit = true;
				break;
			}
		} else if (st->active_view != VIEW_NONE) {
			struct wl_output *target = find_active_wl_output(&ctx);
			if (!ctx.pop_surface || ctx.pop_bound_output != target) {
				pop_ensure_mapped(&ctx);
			} else if (st->want_redraw && ctx.pop_configured) {
				pop_render(&ctx);
			}
		}

		if (opts->daemon_mode || opts->dock_only) {
			if (st->dock_mode == DOCK_MODE_OFF || st->dock_hidden) {
				if (ctx.dock_surface)
					dock_destroy_wl(&ctx);
				st->want_dock_redraw = false;
			} else {
				if (!ctx.dock_surface || ctx.dock_surface_mode != st->dock_mode)
					dock_create_wl(&ctx);
				if (st->want_dock_redraw && ctx.dock_surface && ctx.dock_configured)
					dock_render_wl(&ctx);
			}
		}

		while (wl_display_prepare_read(ctx.display) != 0) {
			if (wl_display_dispatch_pending(ctx.display) < 0) {
				ctx.quit = true;
				break;
			}
		}
		if (ctx.quit) break;
		wl_display_flush(ctx.display);

		struct pollfd fds[4];
		nfds_t nfds = 1;
		int listen_idx = -1;
		int sub_idx = -1;
		int notif_idx = -1;
		fds[0].fd = wl_fd;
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

		int poll_ms = 500;
		if ((opts->daemon_mode || opts->dock_only) && ctx.dock_surface && ctx.dock_configured) {
			if (st->dock_mode == DOCK_MODE_VERTICAL && dock_needs_fast_tick(st))
				poll_ms = 16;
			else if (st->dock_mode == DOCK_MODE_CORNER && !st->dock_expanded)
				poll_ms = 33;
		}
		int pr = poll(fds, nfds, poll_ms);
		if (pr < 0) {
			wl_display_cancel_read(ctx.display);
			if (errno == EINTR) continue;
			break;
		}
		if (fds[0].revents & POLLIN) {
			if (wl_display_read_events(ctx.display) < 0) {
				ctx.quit = true;
				break;
			}
			wl_display_dispatch_pending(ctx.display);
		} else {
			wl_display_cancel_read(ctx.display);
		}
		if (fds[0].revents & (POLLHUP | POLLERR)) {
			ctx.quit = true;
			break;
		}
		if (listen_idx >= 0 && (fds[listen_idx].revents & POLLIN)) {
			accept_ipc_client(&ctx);
		}
		if (sub_idx >= 0 && (fds[sub_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
			drain_wm_sub_wl(&ctx);
		}
		if (notif_idx >= 0 && (fds[notif_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
			shell_notif_dispatch(st);
		}
		wl_poll_dock_cursor(&ctx);
		check_bg_updates_wl(&ctx);
	}

	if (ctx.wm_sub_fd >= 0) close(ctx.wm_sub_fd);
	pop_destroy(&ctx);
	dock_destroy_wl(&ctx);
	for (int i = 0; i < MAX_WL_OUTPUTS; i++) {
		if (ctx.outputs[i].used && ctx.outputs[i].wl_out)
			wl_output_destroy(ctx.outputs[i].wl_out);
	}
	release_wl_pointer(&ctx);
	release_wl_keyboard(&ctx);
	if (ctx.seat) {
		if (wl_seat_get_version(ctx.seat) >= WL_SEAT_RELEASE_SINCE_VERSION)
			wl_seat_release(ctx.seat);
		else
			wl_seat_destroy(ctx.seat);
	}
	if (ctx.layer_shell) zwlr_layer_shell_v1_destroy(ctx.layer_shell);
	if (ctx.shm) wl_shm_destroy(ctx.shm);
	if (ctx.compositor) wl_compositor_destroy(ctx.compositor);
	if (ctx.registry) wl_registry_destroy(ctx.registry);
	if (ctx.xkb_state) xkb_state_unref(ctx.xkb_state);
	if (ctx.xkb_keymap) xkb_keymap_unref(ctx.xkb_keymap);
	if (ctx.xkb_ctx) xkb_context_unref(ctx.xkb_ctx);
	wl_display_disconnect(ctx.display);
	return 0;
}
