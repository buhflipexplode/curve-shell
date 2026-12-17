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
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

/* Linux evdev button numbers */
#define EV_BTN_LEFT   0x110u
#define EV_BTN_RIGHT  0x111u
#define EV_BTN_MIDDLE 0x112u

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
} wl_shm_buf_t;

typedef struct wl_ctx {
	struct wl_display *display;
	struct wl_registry *registry;
	struct wl_compositor *compositor;
	struct wl_shm *shm;
	struct zwlr_layer_shell_v1 *layer_shell;
	struct wl_seat *seat;
	struct wl_pointer *pointer;
	struct wl_keyboard *keyboard;

	struct xkb_context *xkb_ctx;
	struct xkb_keymap *xkb_keymap;
	struct xkb_state *xkb_state;

	/* Popover layer surface (full-screen transparent overlay when active) */
	struct wl_surface *pop_surface;
	struct zwlr_layer_surface_v1 *pop_layer;
	wl_shm_buf_t pop_buf;
	int pop_w;
	int pop_h;
	bool pop_configured;
	int card_x, card_y, card_w, card_h;

	/* Radial corner dock surface */
	struct wl_surface *dock_surface;
	struct zwlr_layer_surface_v1 *dock_layer;
	wl_shm_buf_t dock_buf;
	int dock_w;
	int dock_h;
	bool dock_configured;
	bool dock_was_expanded;

	/* Pointer focus tracking */
	struct wl_surface *ptr_surface;
	int ptr_x;
	int ptr_y;

	shell_state_t *st;
	const ui_fonts_t *fonts;
	const backend_opts_t *opts;
	bool quit;
} wl_ctx_t;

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
}

static bool shm_buf_alloc(struct wl_shm *shm, wl_shm_buf_t *b, int w, int h)
{
	if (w <= 0 || h <= 0) return false;
	if (b->buffer && b->width == w && b->height == h) return true;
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
	b->pixels = mem;
	b->size = sz;
	b->width = w;
	b->height = h;
	return true;
}

/* ---------- Popover Surface Lifecycle & Rendering ---------- */

static void pop_destroy(wl_ctx_t *ctx)
{
	if (ctx->ptr_surface == ctx->pop_surface)
		ctx->ptr_surface = NULL;
	if (ctx->pop_layer) {
		zwlr_layer_surface_v1_destroy(ctx->pop_layer);
		ctx->pop_layer = NULL;
	}
	if (ctx->pop_surface) {
		wl_surface_destroy(ctx->pop_surface);
		ctx->pop_surface = NULL;
	}
	shm_buf_destroy(&ctx->pop_buf);
	ctx->pop_configured = false;
	ctx->st->active_view = VIEW_NONE;
}

static void pop_render(wl_ctx_t *ctx)
{
	if (!ctx->pop_surface || !ctx->pop_configured || ctx->st->active_view == VIEW_NONE)
		return;
	if (ctx->pop_w <= 0 || ctx->pop_h <= 0) return;
	if (!shm_buf_alloc(ctx->shm, &ctx->pop_buf, ctx->pop_w, ctx->pop_h))
		return;

	ui_surface_t surf;
	if (!ui_surface_init(&surf, ctx->pop_buf.pixels, ctx->pop_w, ctx->pop_h))
		return;

	ui_clear(&surf, 0x00000000u);
	view_card_rect(ctx->st, ctx->pop_w, ctx->pop_h,
	               &ctx->card_x, &ctx->card_y, &ctx->card_w, &ctx->card_h);
	view_render_popover(ctx->st, &surf, ctx->fonts, ctx->card_x, ctx->card_y);
	ui_surface_fini(&surf);

	wl_surface_attach(ctx->pop_surface, ctx->pop_buf.buffer, 0, 0);
	wl_surface_damage_buffer(ctx->pop_surface, 0, 0, ctx->pop_w, ctx->pop_h);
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
	if (!ctx->opts->daemon_mode)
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
	if (ctx->pop_surface) {
		if (ctx->pop_configured)
			pop_render(ctx);
		return;
	}

	ctx->pop_surface = wl_compositor_create_surface(ctx->compositor);
	ctx->pop_layer = zwlr_layer_shell_v1_get_layer_surface(
		ctx->layer_shell, ctx->pop_surface, NULL,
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

static void dock_render_wl(wl_ctx_t *ctx)
{
	if (!ctx->dock_surface || !ctx->dock_configured) return;

	int target = ctx->st->dock_expanded ? DOCK_EXPANDED_SIZE : DOCK_COLLAPSED_SIZE;
	if (ctx->dock_w != target || ctx->dock_h != target) {
		zwlr_layer_surface_v1_set_size(ctx->dock_layer, (uint32_t)target, (uint32_t)target);
		wl_surface_commit(ctx->dock_surface);
		ctx->dock_was_expanded = ctx->st->dock_expanded;
		return;
	}

	if (!shm_buf_alloc(ctx->shm, &ctx->dock_buf, ctx->dock_w, ctx->dock_h))
		return;

	ui_surface_t surf;
	if (!ui_surface_init(&surf, ctx->dock_buf.pixels, ctx->dock_w, ctx->dock_h))
		return;

	dock_render(ctx->st, &surf, ctx->fonts);
	ui_surface_fini(&surf);

	wl_surface_attach(ctx->dock_surface, ctx->dock_buf.buffer, 0, 0);
	wl_surface_damage_buffer(ctx->dock_surface, 0, 0, ctx->dock_w, ctx->dock_h);
	wl_surface_commit(ctx->dock_surface);
	ctx->st->want_dock_redraw = false;
}

static void dock_layer_configure(void *data, struct zwlr_layer_surface_v1 *ls,
                                 uint32_t serial, uint32_t w, uint32_t h)
{
	wl_ctx_t *ctx = data;
	zwlr_layer_surface_v1_ack_configure(ls, serial);
	ctx->dock_w = (int)w;
	ctx->dock_h = (int)h;
	ctx->dock_configured = true;
	dock_render_wl(ctx);
}

static void dock_layer_closed(void *data, struct zwlr_layer_surface_v1 *ls)
{
	(void)ls;
	wl_ctx_t *ctx = data;
	ctx->quit = true;
}

static const struct zwlr_layer_surface_v1_listener DOCK_LAYER_LISTENER = {
	.configure = dock_layer_configure,
	.closed = dock_layer_closed,
};

static void dock_create_wl(wl_ctx_t *ctx)
{
	ctx->dock_surface = wl_compositor_create_surface(ctx->compositor);
	ctx->dock_layer = zwlr_layer_shell_v1_get_layer_surface(
		ctx->layer_shell, ctx->dock_surface, NULL,
		ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "curve-shell-dock");
	zwlr_layer_surface_v1_set_anchor(ctx->dock_layer,
		ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
	zwlr_layer_surface_v1_set_size(ctx->dock_layer, DOCK_COLLAPSED_SIZE, DOCK_COLLAPSED_SIZE);
	zwlr_layer_surface_v1_set_exclusive_zone(ctx->dock_layer, 0);
	zwlr_layer_surface_v1_set_keyboard_interactivity(
		ctx->dock_layer, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
	zwlr_layer_surface_v1_add_listener(ctx->dock_layer, &DOCK_LAYER_LISTENER, ctx);
	wl_surface_commit(ctx->dock_surface);
}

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
	if (surface == ctx->dock_surface)
		dock_pointer_leave(ctx->st);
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
		if (pressed && !inside && !ctx->st->dragging_vol && !ctx->st->dragging_bright) {
			ctx->st->want_dismiss = true;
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
	if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
	double v = wl_fixed_to_double(value);
	int step = v > 0.0 ? 1 : (v < 0.0 ? -1 : 0);
	if (ctx->ptr_surface == ctx->dock_surface) {
		dock_pointer_scroll(ctx->st, step);
	} else if (ctx->ptr_surface == ctx->pop_surface) {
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

	if (ctx->xkb_state) xkb_state_unref(ctx->xkb_state);
	if (ctx->xkb_keymap) xkb_keymap_unref(ctx->xkb_keymap);
	ctx->xkb_keymap = xkb_keymap_new_from_string(
		ctx->xkb_ctx, map, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
	munmap(map, size);
	if (ctx->xkb_keymap)
		ctx->xkb_state = xkb_state_new(ctx->xkb_keymap);
}

static void on_kb_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf, struct wl_array *ks)
{ (void)d; (void)k; (void)s; (void)sf; (void)ks; }
static void on_kb_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf)
{ (void)d; (void)k; (void)s; (void)sf; }

static void on_kb_key(void *data, struct wl_keyboard *kb, uint32_t serial,
                      uint32_t time, uint32_t key, uint32_t state)
{
	(void)kb; (void)serial; (void)time;
	wl_ctx_t *ctx = data;
	if (state != WL_KEYBOARD_KEY_STATE_PRESSED) return;
	if (!ctx->xkb_state) return;

	uint32_t kc = key + 8;
	xkb_keysym_t sym = xkb_state_key_get_one_sym(ctx->xkb_state, kc);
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
	if ((caps & WL_SEAT_CAPABILITY_POINTER) && !ctx->pointer) {
		ctx->pointer = wl_seat_get_pointer(seat);
		wl_pointer_add_listener(ctx->pointer, &PTR_LISTENER, ctx);
	}
	if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !ctx->keyboard) {
		ctx->keyboard = wl_seat_get_keyboard(seat);
		wl_keyboard_add_listener(ctx->keyboard, &KB_LISTENER, ctx);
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
		ctx->layer_shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, 1);
	} else if (strcmp(iface, wl_seat_interface.name) == 0 && !ctx->seat) {
		ctx->seat = wl_registry_bind(reg, name, &wl_seat_interface,
		                             version < 5 ? version : 5);
		wl_seat_add_listener(ctx->seat, &SEAT_LISTENER, ctx);
	}
}

static void on_reg_remove(void *d, struct wl_registry *r, uint32_t n) { (void)d; (void)r; (void)n; }

static const struct wl_registry_listener REG_LISTENER = {
	.global = on_reg_global,
	.global_remove = on_reg_remove,
};

static void accept_ipc_client(wl_ctx_t *ctx)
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

int backend_wayland_run(shell_state_t *st, const ui_fonts_t *fonts,
                        const backend_opts_t *opts)
{
	wl_ctx_t ctx;
	memset(&ctx, 0, sizeof(ctx));
	ctx.st = st;
	ctx.fonts = fonts;
	ctx.opts = opts;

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

	if (opts->daemon_mode || opts->dock_only)
		dock_create_wl(&ctx);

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
		} else if (st->active_view != VIEW_NONE && !ctx.pop_surface) {
			pop_ensure_mapped(&ctx);
		} else if (st->want_redraw && ctx.pop_surface && ctx.pop_configured) {
			pop_render(&ctx);
		}

		if (st->want_dock_redraw && ctx.dock_surface && ctx.dock_configured)
			dock_render_wl(&ctx);

		while (wl_display_prepare_read(ctx.display) != 0) {
			if (wl_display_dispatch_pending(ctx.display) < 0) {
				ctx.quit = true;
				break;
			}
		}
		if (ctx.quit) break;
		wl_display_flush(ctx.display);

		struct pollfd fds[2];
		nfds_t nfds = 1;
		fds[0].fd = wl_fd;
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
		if (nfds == 2 && (fds[1].revents & POLLIN)) {
			accept_ipc_client(&ctx);
		}
	}

	pop_destroy(&ctx);
	if (ctx.dock_layer) zwlr_layer_surface_v1_destroy(ctx.dock_layer);
	if (ctx.dock_surface) wl_surface_destroy(ctx.dock_surface);
	shm_buf_destroy(&ctx.dock_buf);
	if (ctx.pointer) wl_pointer_destroy(ctx.pointer);
	if (ctx.keyboard) wl_keyboard_destroy(ctx.keyboard);
	if (ctx.seat) wl_seat_destroy(ctx.seat);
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
