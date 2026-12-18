/* SPDX-License-Identifier: 0BSD */
#include "audio.h"
#include "backend.h"
#include "desktop_apps.h"
#include "ipc.h"
#include "notif.h"
#include "pebble.h"
#include "theme.h"
#include "ui_draw.h"
#include "views.h"
#include "wallpapers.h"

#include <getopt.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define CURVE_SHELL_VERSION "0.2.7"

static void usage(FILE *out)
{
	fprintf(out,
		"Usage: curve-shell [OPTIONS]\n"
		"\n"
		"Kerno-inspired Curve Linux desktop shell popovers and radial corner dock.\n"
		"\n"
		"Modes:\n"
		"  --daemon                Run resident daemon ($XDG_RUNTIME_DIR/curve-shell.sock) + radial dock\n"
		"  --app-menu              Toggle or show App Menu popover\n"
		"  --window-menu           Toggle or show Window Actions dropdown\n"
		"  --calendar              Toggle or show Calendar popover\n"
		"  --quick-settings        Toggle or show Quick Settings / Control Center\n"
		"  --wallpaper             Toggle or show Wallpaper Picker popover\n"
		"  --notifications         Toggle or show Notification Center popover\n"
		"  --dock                  Run standalone dock (Corner or Vertical per dock.conf)\n"
		"  --dock-mode <mode>      Set dock mode (corner|vertical|off|cycle) in ~/.config/curve/dock.conf\n"
		"  --dock-pin <app>        Pin an application to ~/.config/curve/dock.conf and refresh dock\n"
		"  --dock-unpin <app>      Unpin an application from ~/.config/curve/dock.conf and refresh dock\n"
		"  --dock-list             Print dock visibility and pinned apps from ~/.config/curve/dock.conf\n"
		"  --dock-hide             Hide the bottom-right corner dock persistently\n"
		"  --dock-show             Show the bottom-right corner dock persistently\n"
		"  --dock-toggle           Toggle bottom-right corner dock visibility persistently\n"
		"  --toggle <view>         Toggle view (app-menu|window-menu|calendar|quick-settings|wallpaper|notifications)\n"
		"  --anchor-x <px>         Horizontal anchor in logical pixels (for notifications popover)\n"
		"  --notif-dnd-toggle      Toggle Do Not Disturb and update $XDG_RUNTIME_DIR/curve-notifications.state\n"
		"  --notif-clear           Clear notification history and reset unread count\n"
		"  --hide                  Dismiss any open popover in the running daemon\n"
		"  --collapse-dock         Collapse the radial dock in the running daemon\n"
		"  --expand-dock           Expand the radial dock in the running daemon\n"
		"  --quit                  Stop the running daemon\n"
		"  --theme <dark|light>    Override color palette for standalone or proof rendering\n"
		"  --render-proof <dir>    Render PNG visual proofs of all popovers and dock to <dir>\n"
		"  -v, --version           Print version and exit\n"
		"  -h, --help              Show this help text and exit\n");
}

/* ---------- Headless PNG Proof Renderer (--render-proof <dir>) ---------- */

static void paint_scenic_backdrop(ui_surface_t *s)
{
	int w = s->width, h = s->height;
	for (int y = 0; y < h; y++) {
		float ty = (float)y / (float)(h > 1 ? h - 1 : 1);
		uint32_t sr = (uint32_t)((1.0f - ty) * 0x26u + ty * 0x88u);
		uint32_t sg = (uint32_t)((1.0f - ty) * 0x36u + ty * 0x56u);
		uint32_t sb = (uint32_t)((1.0f - ty) * 0x4Cu + ty * 0x64u);
		for (int x = 0; x < w; x++) {
			float fx = (float)x / (float)(w > 1 ? w : 1);
			float r1 = 0.56f + 0.10f * sinf(fx * 5.0f + 0.5f) + 0.04f * cosf(fx * 13.0f);
			float r2 = 0.72f + 0.08f * sinf(fx * 7.5f + 1.4f);
			uint32_t col = 0xFF000000u | (sr << 16) | (sg << 8) | sb;
			if (ty > r2) col = 0xFF1F2730u;
			else if (ty > r1) col = 0xFF333C4Au;
			s->pixels[(size_t)y * (size_t)w + (size_t)x] = col;
		}
	}
}

static bool render_single_card_png(shell_state_t *st, const ui_fonts_t *fonts,
                                   shell_view_t view, const char *path)
{
	st->active_view = view;
	int cx, cy, cw, ch;
	view_card_rect(st, 1280, 720, &cx, &cy, &cw, &ch);
	int pad = 20;
	int bw = cw + pad * 2;
	int bh = ch + pad * 2;
	uint32_t *pix = calloc((size_t)bw * (size_t)bh, sizeof(uint32_t));
	if (!pix) return false;

	ui_surface_t s;
	bool ok = false;
	if (ui_surface_init(&s, pix, bw, bh)) {
		const curve_theme_t *t = shell_state_theme(st);
		ui_clear(&s, t->is_light ? 0xFFE6DFE2u : 0xFF232B35u);
		view_render_popover(st, &s, fonts, pad, pad);
		ok = ui_surface_write_png(&s, path);
		ui_surface_fini(&s);
	}
	free(pix);
	return ok;
}

static bool render_dock_png(shell_state_t *st, const ui_fonts_t *fonts,
                            bool expanded, const char *path)
{
	st->dock_mode = DOCK_MODE_CORNER;
	st->dock_cfg.dock_mode = DOCK_MODE_CORNER;
	st->dock_cfg.dock_hidden = false;
	st->dock_expanded = expanded;
	st->dock_hidden = false;
	if (!st->dock_ctx.open)
		st->dock_hover_idx = expanded ? dock_item_for_slot(st, 0) : -1;
	int sz = expanded ? DOCK_EXPANDED_SIZE : DOCK_COLLAPSED_SIZE;
	int pad = expanded ? 28 : 90;
	int bw = sz + pad, bh = sz + pad;
	uint32_t *pix = calloc((size_t)bw * (size_t)bh, sizeof(uint32_t));
	if (!pix) return false;

	ui_surface_t s;
	bool ok = false;
	if (ui_surface_init(&s, pix, bw, bh)) {
		paint_scenic_backdrop(&s);
		ui_surface_t sub;
		uint32_t *subpix = calloc((size_t)sz * (size_t)sz, sizeof(uint32_t));
		if (subpix && ui_surface_init(&sub, subpix, sz, sz)) {
			dock_render(st, &sub, fonts);
			pixman_image_composite32(PIXMAN_OP_OVER, sub.img, NULL, s.img,
			                         0, 0, 0, 0, pad, pad, sz, sz);
			ui_surface_fini(&sub);
		}
		free(subpix);
		ok = ui_surface_write_png(&s, path);
		ui_surface_fini(&s);
	}
	free(pix);
	return ok;
}

static bool render_vdock_png(shell_state_t *st, const ui_fonts_t *fonts,
                             const char *title_label, const char *path)
{
	int W = 380, H = 560;
	uint32_t *pix = calloc((size_t)W * (size_t)H, sizeof(uint32_t));
	if (!pix) return false;

	ui_surface_t s;
	bool ok = false;
	if (ui_surface_init(&s, pix, W, H)) {
		paint_scenic_backdrop(&s);
		/* 38px top bar preview so we verify zero top-bar collision */
		ui_fill_rect(&s, 0, 0, W, 38, 0xFF181416u);
		ui_fill_rect(&s, 0, 37, W, 1, 0xFF32282Bu);
		if (fonts && fonts->icon)
			ui_draw_glyph_centered(&s, fonts->icon, 20.0f, 19.0f, 0xFFEA8383u, PB_CURVE_LINUX);
		if (title_label && fonts && fonts->sans_bold)
			ui_draw_text(&s, fonts->sans_bold, 34, 24, 0xFFF5ECEEu, title_label);

		st->vdock.out_w = W;
		st->vdock.out_h = H;
		st->vdock.bar_h = 38;
		int sw = VDOCK_SURF_W;
		int sh = vdock_desired_surface_height(st->dock_entry_count, st->dock_pinned_count, H, 38);
		int dy = 38 + 8 + ((H - 38 - 16) - sh) / 2;
		uint32_t *subpix = calloc((size_t)sw * (size_t)sh, sizeof(uint32_t));
		ui_surface_t sub;
		if (subpix && ui_surface_init(&sub, subpix, sw, sh)) {
			vdock_render(st, &sub, fonts);
			pixman_image_composite32(PIXMAN_OP_OVER, sub.img, NULL, s.img,
			                         0, 0, 0, 0, W - sw, dy, sw, sh);
			ui_surface_fini(&sub);
		}
		free(subpix);
		ok = ui_surface_write_png(&s, path);
		ui_surface_fini(&s);
	}
	free(pix);
	return ok;
}

/* Render 3-panel Quick Settings proof demonstrating all 3 Dock modes (Corner / Vertical / Off)
 * alongside Auto-Tile so the unified 3-mode cycle tile styling is unmistakable. */
static bool render_qs_3mode_proof(shell_state_t *st, const ui_fonts_t *fonts, const char *path)
{
	st->active_view = VIEW_QUICK_SETTINGS;
	st->qs_expand = QS_EXPAND_NONE;
	st->qs_scroll = 0;
	st->hover_id = -1;
	int cx, cy, cw, ch;
	view_card_rect(st, 1280, 720, &cx, &cy, &cw, &ch);
	int pad = 16;
	int gap = 14;
	int W = pad * 2 + cw * 3 + gap * 2;
	int H = pad * 2 + ch + 26;
	uint32_t *pix = calloc((size_t)W * (size_t)H, sizeof(uint32_t));
	if (!pix) return false;

	ui_surface_t s;
	bool ok = false;
	if (ui_surface_init(&s, pix, W, H)) {
		ui_clear(&s, 0xFF232B35u);
		static const dock_mode_t MODES[3] = { DOCK_MODE_CORNER, DOCK_MODE_VERTICAL, DOCK_MODE_OFF };
		static const char *HDRS[3] = {
			"1. Dock: Corner (Active)",
			"2. Dock: Vertical (Active)",
			"3. Dock: Off (Muted)"
		};
		for (int i = 0; i < 3; i++) {
			int px = pad + i * (cw + gap);
			int py = pad + 24;
			if (fonts && fonts->sans_bold)
				ui_draw_text(&s, fonts->sans_bold, px + 6, pad + 14, 0xFFF5ECEEu, HDRS[i]);
			dock_config_set_mode(&st->dock_cfg, MODES[i]);
			st->dock_mode = MODES[i];
			st->dock_hidden = (MODES[i] == DOCK_MODE_OFF);
			view_render_popover(st, &s, fonts, px, py);
		}
		ok = ui_surface_write_png(&s, path);
		ui_surface_fini(&s);
	}
	free(pix);
	return ok;
}

static bool render_dock_dot_proof(shell_state_t *st, const ui_fonts_t *fonts,
                                  float cursor_x, float cursor_y,
                                  const char *label, const char *path)
{
	st->dock_hidden = false;
	st->dock_expanded = false;
	st->dock_ctx_open = false;
	st->dock_hover_idx = -1;
	dock_update_cursor_global(st, cursor_x, cursor_y, 0.0f, 0.0f, 1280.0f, 720.0f);
	st->dock_dot_dx = st->dock_dot_target_dx;
	st->dock_dot_dy = st->dock_dot_target_dy;

	int bw = 180, bh = 140;
	uint32_t *pix = calloc((size_t)bw * (size_t)bh, sizeof(uint32_t));
	if (!pix) return false;

	ui_surface_t s;
	bool ok = false;
	if (ui_surface_init(&s, pix, bw, bh)) {
		paint_scenic_backdrop(&s);
		if (label && fonts && fonts->sans_sm) {
			ui_draw_text(&s, fonts->sans_bold, 10, 20, 0xFFF5ECEEu, label);
			char coords[48];
			snprintf(coords, sizeof(coords), "dx=%+.1f dy=%+.1f", st->dock_dot_dx, st->dock_dot_dy);
			ui_draw_text(&s, fonts->mono, 10, 36, 0xFFEA8383u, coords);
		}
		ui_surface_t sub;
		uint32_t *subpix = calloc((size_t)DOCK_COLLAPSED_SIZE * DOCK_COLLAPSED_SIZE, sizeof(uint32_t));
		if (subpix && ui_surface_init(&sub, subpix, DOCK_COLLAPSED_SIZE, DOCK_COLLAPSED_SIZE)) {
			dock_render(st, &sub, fonts);
			pixman_image_composite32(PIXMAN_OP_OVER, sub.img, NULL, s.img,
			                         0, 0, 0, 0,
			                         bw - DOCK_COLLAPSED_SIZE, bh - DOCK_COLLAPSED_SIZE,
			                         DOCK_COLLAPSED_SIZE, DOCK_COLLAPSED_SIZE);
			ui_surface_fini(&sub);
		}
		free(subpix);
		ok = ui_surface_write_png(&s, path);
		ui_surface_fini(&s);
	}
	free(pix);
	return ok;
}

/* Render side-by-side 24-bit X11 shaped + wallpaper-sampled proof (collapsed & expanded) */
static bool render_x11_shaped_dock_proof(shell_state_t *st, const ui_fonts_t *fonts,
                                         const char *path)
{
	int W = 520, H = 280;
	uint32_t *pix = calloc((size_t)W * (size_t)H, sizeof(uint32_t));
	if (!pix) return false;

	ui_surface_t s;
	bool ok = false;
	if (ui_surface_init(&s, pix, W, H)) {
		paint_scenic_backdrop(&s);

		/* Left panel: X11 collapsed flush quarter-circle + coral dot */
		ui_draw_text(&s, fonts->sans_bold, 16, 24, 0xFFF5ECEEu, "X11 Flush Quarter-Circle");
		ui_fill_rect(&s, 230, 36, 1, H - 36, 0x55FFFFFFu);
		{
			st->dock_hidden = false;
			st->dock_expanded = false;
			st->dock_ctx_open = false;
			st->dock_hover_idx = -1;
			st->dock_dot_dx = -3.2f;
			st->dock_dot_dy = -2.0f;
			int sz = DOCK_COLLAPSED_SIZE;
			uint32_t *dp = calloc((size_t)sz * (size_t)sz, sizeof(uint32_t));
			ui_surface_t ds;
			if (dp && ui_surface_init(&ds, dp, sz, sz)) {
				dock_render(st, &ds, fonts);
				int wx = 230 - sz, wy = H - sz;
				/* Simulate 24-bit X11 _XROOTPMAP_ID blend + XShape clip */
				for (int y = 0; y < sz; y++) {
					for (int x = 0; x < sz; x++) {
						uint32_t p = dp[y * sz + x];
						uint32_t a = (p >> 24) & 0xFFu;
						if (a < 16u) continue; /* clipped by XShape BOUNDING */
						uint32_t bg = s.pixels[(wy + y) * W + (wx + x)];
						uint32_t inv = 255u - a;
						uint32_t r = ((p >> 16) & 0xFFu) + ((((bg >> 16) & 0xFFu) * inv + 127u) / 255u);
						uint32_t g = ((p >> 8) & 0xFFu)  + ((((bg >> 8) & 0xFFu) * inv + 127u) / 255u);
						uint32_t b = (p & 0xFFu)         + (((bg & 0xFFu) * inv + 127u) / 255u);
						if (r > 255u) r = 255u;
						if (g > 255u) g = 255u;
						if (b > 255u) b = 255u;
						s.pixels[(wy + y) * W + (wx + x)] = 0xFF000000u | (r << 16) | (g << 8) | b;
					}
				}
				ui_surface_fini(&ds);
			}
			free(dp);
		}

		/* Right panel: X11 expanded fixed 152px revolver radial fan blended over _XROOTPMAP_ID */
		ui_draw_text(&s, fonts->sans_bold, 248, 24, 0xFFF5ECEEu, "X11 Shaped Radial Dock");
		{
			st->dock_expanded = true;
			st->dock_ctx_open = false;
			st->dock_scroll = 0;
			st->dock_hover_idx = dock_item_for_slot(st, 1);
			int sz = DOCK_EXPANDED_SIZE;
			uint32_t *dp = calloc((size_t)sz * (size_t)sz, sizeof(uint32_t));
			ui_surface_t ds;
			if (dp && ui_surface_init(&ds, dp, sz, sz)) {
				dock_render(st, &ds, fonts);
				int wx = W - sz, wy = H - sz;
				for (int y = 0; y < sz; y++) {
					for (int x = 0; x < sz; x++) {
						uint32_t p = dp[y * sz + x];
						uint32_t a = (p >> 24) & 0xFFu;
						if (a < 16u) continue; /* clipped by XShape BOUNDING */
						uint32_t bg = s.pixels[(wy + y) * W + (wx + x)];
						uint32_t inv = 255u - a;
						uint32_t r = ((p >> 16) & 0xFFu) + ((((bg >> 16) & 0xFFu) * inv + 127u) / 255u);
						uint32_t g = ((p >> 8) & 0xFFu)  + ((((bg >> 8) & 0xFFu) * inv + 127u) / 255u);
						uint32_t b = (p & 0xFFu)         + (((bg & 0xFFu) * inv + 127u) / 255u);
						if (r > 255u) r = 255u;
						if (g > 255u) g = 255u;
						if (b > 255u) b = 255u;
						s.pixels[(wy + y) * W + (wx + x)] = 0xFF000000u | (r << 16) | (g << 8) | b;
					}
				}
				ui_surface_fini(&ds);
			}
			free(dp);
		}

		ok = ui_surface_write_png(&s, path);
		ui_surface_fini(&s);
	}
	free(pix);
	return ok;
}

static int run_render_proofs(const char *dir)
{
	mkdir(dir, 0755);

	ui_fonts_t fonts;
	if (!ui_fonts_init(&fonts)) {
		fprintf(stderr, "curve-shell: fcft font init failed\n");
		return 1;
	}

	shell_state_t st;
	shell_state_init(&st);

	/* Populate realistic demo WM/quick/wallpaper state */
	if (strcmp(st.qs.username, "root") == 0)
		snprintf(st.qs.username, sizeof(st.qs.username), "curve");
	snprintf(st.wm.focused_app, sizeof(st.wm.focused_app), "foot");
	snprintf(st.wm.apps_running, sizeof(st.wm.apps_running), "foot,firefox,thunar");
	snprintf(st.wm.layout, sizeof(st.wm.layout), "master-stack");
	st.wm.brightness = 80;
	st.wm.scrim = 0;
	st.qs.wifi_on = true;
	snprintf(st.qs.wifi_sub, sizeof(st.qs.wifi_sub), "CurveNet-5G");
	st.qs.bt_on = true;
	snprintf(st.qs.bt_sub, sizeof(st.qs.bt_sub), "Enabled");
	st.qs.fw_on = true;
	snprintf(st.qs.fw_sub, sizeof(st.qs.fw_sub), "Active");
	st.qs.dnd_on = false;
	snprintf(st.qs.dnd_sub, sizeof(st.qs.dnd_sub), "Alerts on");
	st.qs.vol_pct = 72;
	st.qs.vol_muted = false;
	st.qs.bright_pct = 80;
	st.qs.bright_hw = true;

	/* Seed realistic audio state (Elgato Wave:3 + NYK NEMESIS + sleeping ALC1220) */
	memset(&st.audio, 0, sizeof(st.audio));
	st.audio.have_pactl = true;
	st.audio.card_count = 3;
	snprintf(st.audio.cards[0].name, sizeof(st.audio.cards[0].name), "alsa_card.wave3");
	snprintf(st.audio.cards[0].desc, sizeof(st.audio.cards[0].desc), "Elgato Wave:3");
	snprintf(st.audio.cards[0].active, sizeof(st.audio.cards[0].active), "output:analog-stereo+input:mono-fallback");
	st.audio.cards[0].profile_count = 3;
	snprintf(st.audio.cards[0].profiles[0].name, sizeof(st.audio.cards[0].profiles[0].name), "output:analog-stereo+input:mono-fallback");
	snprintf(st.audio.cards[0].profiles[0].desc, sizeof(st.audio.cards[0].profiles[0].desc), "Analog Stereo Output + Mono Input");
	st.audio.cards[0].profiles[0].sinks = 1; st.audio.cards[0].profiles[0].sources = 1; st.audio.cards[0].profiles[0].available = true;
	snprintf(st.audio.cards[0].profiles[1].name, sizeof(st.audio.cards[0].profiles[1].name), "output:analog-stereo");
	snprintf(st.audio.cards[0].profiles[1].desc, sizeof(st.audio.cards[0].profiles[1].desc), "Analog Stereo Output");
	st.audio.cards[0].profiles[1].sinks = 1; st.audio.cards[0].profiles[1].available = true;
	snprintf(st.audio.cards[0].profiles[2].name, sizeof(st.audio.cards[0].profiles[2].name), "pro-audio");
	snprintf(st.audio.cards[0].profiles[2].desc, sizeof(st.audio.cards[0].profiles[2].desc), "Pro Audio");
	st.audio.cards[0].profiles[2].sinks = 1; st.audio.cards[0].profiles[2].sources = 1; st.audio.cards[0].profiles[2].available = true;

	snprintf(st.audio.cards[1].name, sizeof(st.audio.cards[1].name), "alsa_card.alc1220");
	snprintf(st.audio.cards[1].desc, sizeof(st.audio.cards[1].desc), "HD-Audio Generic");
	snprintf(st.audio.cards[1].active, sizeof(st.audio.cards[1].active), "off");
	st.audio.cards[1].profile_count = 2;
	snprintf(st.audio.cards[1].profiles[0].name, sizeof(st.audio.cards[1].profiles[0].name), "output:analog-stereo+input:analog-stereo");
	snprintf(st.audio.cards[1].profiles[0].desc, sizeof(st.audio.cards[1].profiles[0].desc), "Analog Stereo Duplex");
	st.audio.cards[1].profiles[0].sinks = 1; st.audio.cards[1].profiles[0].sources = 1; st.audio.cards[1].profiles[0].priority = 6565;
	snprintf(st.audio.cards[1].profiles[1].name, sizeof(st.audio.cards[1].profiles[1].name), "pro-audio");
	snprintf(st.audio.cards[1].profiles[1].desc, sizeof(st.audio.cards[1].profiles[1].desc), "Pro Audio");
	st.audio.cards[1].profiles[1].sinks = 1; st.audio.cards[1].profiles[1].sources = 2; st.audio.cards[1].profiles[1].available = true;

	snprintf(st.audio.cards[2].name, sizeof(st.audio.cards[2].name), "alsa_card.nyk");
	snprintf(st.audio.cards[2].desc, sizeof(st.audio.cards[2].desc), "NYK NEMESIS");
	snprintf(st.audio.cards[2].active, sizeof(st.audio.cards[2].active), "input:analog-stereo");
	st.audio.cards[2].profile_count = 2;
	snprintf(st.audio.cards[2].profiles[0].name, sizeof(st.audio.cards[2].profiles[0].name), "input:analog-stereo");
	snprintf(st.audio.cards[2].profiles[0].desc, sizeof(st.audio.cards[2].profiles[0].desc), "Analog Stereo Input");
	st.audio.cards[2].profiles[0].sources = 1; st.audio.cards[2].profiles[0].available = true;
	snprintf(st.audio.cards[2].profiles[1].name, sizeof(st.audio.cards[2].profiles[1].name), "input:iec958-stereo");
	snprintf(st.audio.cards[2].profiles[1].desc, sizeof(st.audio.cards[2].profiles[1].desc), "Digital Stereo (IEC958) Input");
	st.audio.cards[2].profiles[1].sources = 1; st.audio.cards[2].profiles[1].available = true;

	st.audio.sink_count = 1;
	snprintf(st.audio.sinks[0].name, sizeof(st.audio.sinks[0].name), "alsa_output.wave3");
	snprintf(st.audio.sinks[0].desc, sizeof(st.audio.sinks[0].desc), "Elgato Wave 3 Analog Stereo");
	snprintf(st.audio.sinks[0].card_name, sizeof(st.audio.sinks[0].card_name), "alsa_card.wave3");
	st.audio.sinks[0].card = 0; st.audio.sinks[0].vol_pct = 72; st.audio.sinks[0].is_default = true;

	st.audio.source_count = 2;
	snprintf(st.audio.sources[0].name, sizeof(st.audio.sources[0].name), "alsa_input.nyk");
	snprintf(st.audio.sources[0].desc, sizeof(st.audio.sources[0].desc), "NYK NEMESIS Analog Stereo");
	snprintf(st.audio.sources[0].card_name, sizeof(st.audio.sources[0].card_name), "alsa_card.nyk");
	st.audio.sources[0].card = 2; st.audio.sources[0].vol_pct = 84; st.audio.sources[0].is_default = true;
	snprintf(st.audio.sources[1].name, sizeof(st.audio.sources[1].name), "alsa_input.wave3");
	snprintf(st.audio.sources[1].desc, sizeof(st.audio.sources[1].desc), "Elgato Wave 3 Mono");
	snprintf(st.audio.sources[1].card_name, sizeof(st.audio.sources[1].card_name), "alsa_card.wave3");
	st.audio.sources[1].card = 0; st.audio.sources[1].vol_pct = 100; st.audio.sources[1].muted = true;

	/* Seed demo notifications */
	int64_t now_ts = (int64_t)time(NULL);
	notif_store_init(&st.notif);
	notif_store_add(&st.notif, "Firefox", "Download Complete",
	                "curve-linux-2026.12-x86_64.iso finished saving to ~/Downloads.", 1, "", 0, now_ts - 420);
	notif_store_add(&st.notif, "WirePlumber", "Audio Profile Switched",
	                "Elgato Wave:3 active on Analog Stereo Output + Mono Input.", 1, "", 0, now_ts - 90);
	notif_store_add(&st.notif, "System", "Critical Thermal Alert",
	                "NVMe sensor briefly exceeded threshold; cooling nominal.", 2, "", 0, now_ts - 10);
	st.notif.unread = 0;

	wallpaper_list_load(&st.wallpapers);
	if (st.wallpapers.count == 0)
		wallpaper_list_seed_demo(&st.wallpapers);
	st.wall_filtered_count = wallpaper_list_filter(&st.wallpapers, "",
	                                               st.wall_filtered, MAX_WALLPAPERS);
	if (st.wallpapers.count > 0) {
		snprintf(st.active_wallpaper, sizeof(st.active_wallpaper), "%s",
		         st.wallpapers.items[0].path);
	}

	char path[512];
	bool ok = true;

	st.theme_override = true;
	st.theme_override_light = false;

	snprintf(path, sizeof(path), "%s/app-menu.png", dir);
	ok &= render_single_card_png(&st, &fonts, VIEW_APP_MENU, path);

	/* App Menu pin/unpin visual proof with clear coral pinned & muted unpinned icons */
	dock_config_defaults(&st.dock_cfg);
	st.dock_hidden = false;
	st.dock_item_count = dock_resolve_items(&st.dock_cfg, &st.apps, st.dock_items, DOCK_MAX_PINNED);
	st.hover_id = 301; /* hover pin button on slot 1 */
	snprintf(path, sizeof(path), "%s/app-menu-pin.png", dir);
	ok &= render_single_card_png(&st, &fonts, VIEW_APP_MENU, path);
	st.hover_id = -1;

	snprintf(path, sizeof(path), "%s/window-menu.png", dir);
	st.win_selected = 4;
	ok &= render_single_card_png(&st, &fonts, VIEW_WINDOW_MENU, path);

	snprintf(path, sizeof(path), "%s/calendar.png", dir);
	ok &= render_single_card_png(&st, &fonts, VIEW_CALENDAR, path);

	snprintf(path, sizeof(path), "%s/quick-settings.png", dir);
	st.qs_expand = QS_EXPAND_NONE;
	st.qs_scroll = 0;
	st.dock_hidden = false;
	ok &= render_single_card_png(&st, &fonts, VIEW_QUICK_SETTINGS, path);

	snprintf(path, sizeof(path), "%s/quick-settings-dock-toggle.png", dir);
	st.qs_expand = QS_EXPAND_NONE;
	st.qs_scroll = 0;
	st.dock_mode = DOCK_MODE_VERTICAL;
	st.dock_hidden = false;
	st.hover_id = 251; /* highlight 3-mode Dock cycle tile */
	ok &= render_single_card_png(&st, &fonts, VIEW_QUICK_SETTINGS, path);
	st.hover_id = -1;

	/* Wave 35 Quick Settings 3-mode Dock cycle tile proof (Corner / Vertical / Off) */
	snprintf(path, sizeof(path), "%s/quick-settings-dock-3mode.png", dir);
	ok &= render_qs_3mode_proof(&st, &fonts, path);
	dock_config_set_mode(&st.dock_cfg, DOCK_MODE_CORNER);
	st.dock_mode = DOCK_MODE_CORNER;
	st.dock_hidden = false;

	snprintf(path, sizeof(path), "%s/quick-settings-expanded.png", dir);
	st.qs_expand = QS_EXPAND_OUTPUT;
	st.qs_scroll = 0;
	ok &= render_single_card_png(&st, &fonts, VIEW_QUICK_SETTINGS, path);
	st.qs_expand = QS_EXPAND_NONE;

	/* No-mic Quick Settings proof */
	{
		int saved_sources = st.audio.source_count;
		st.audio.source_count = 0;
		snprintf(path, sizeof(path), "%s/quick-settings-nomic.png", dir);
		ok &= render_single_card_png(&st, &fonts, VIEW_QUICK_SETTINGS, path);
		st.audio.source_count = saved_sources;
	}

	snprintf(path, sizeof(path), "%s/notifications.png", dir);
	ok &= render_single_card_png(&st, &fonts, VIEW_NOTIFICATIONS, path);

	/* X11 Toast proof */
	{
		st.toast = st.notif.items[st.notif.count - 1];
		st.toast_visible = true;
		int tw = TOAST_W + 24, th = toast_height(&st) + 24;
		uint32_t *tpix = calloc((size_t)tw * (size_t)th, sizeof(uint32_t));
		ui_surface_t ts, tsub;
		if (tpix && ui_surface_init(&ts, tpix, tw, th)) {
			ui_clear(&ts, 0xFF232B35u);
			uint32_t *sp = calloc((size_t)TOAST_W * (size_t)toast_height(&st), sizeof(uint32_t));
			if (sp && ui_surface_init(&tsub, sp, TOAST_W, toast_height(&st))) {
				toast_render(&st, &tsub, &fonts);
				pixman_image_composite32(PIXMAN_OP_OVER, tsub.img, NULL, ts.img,
				                         0, 0, 0, 0, 12, 12, TOAST_W, toast_height(&st));
				ui_surface_fini(&tsub);
			}
			free(sp);
			snprintf(path, sizeof(path), "%s/toast.png", dir);
			ok &= ui_surface_write_png(&ts, path);
			ui_surface_fini(&ts);
		}
		free(tpix);
	}

	snprintf(path, sizeof(path), "%s/wallpaper-picker.png", dir);
	ok &= render_single_card_png(&st, &fonts, VIEW_WALLPAPER, path);

	/* Wave 33 Quarter-Circle & Subtle Cursor-Tracking Coral Dot Proofs */
	snprintf(path, sizeof(path), "%s/dock-collapsed-quarter.png", dir);
	ok &= render_dock_dot_proof(&st, &fonts, 1280.0f, 720.0f, "Rest (Corner)", path);

	snprintf(path, sizeof(path), "%s/dock-dot-topleft.png", dir);
	ok &= render_dock_dot_proof(&st, &fonts, 0.0f, 0.0f, "Cursor Top-Left", path);

	snprintf(path, sizeof(path), "%s/dock-dot-left.png", dir);
	ok &= render_dock_dot_proof(&st, &fonts, 0.0f, 720.0f, "Cursor Bottom-Left", path);

	snprintf(path, sizeof(path), "%s/dock-dot-top.png", dir);
	ok &= render_dock_dot_proof(&st, &fonts, 1280.0f, 0.0f, "Cursor Top-Right", path);

	/* Wave 35 Unified Smart Running-App + Right-Edge Vertical Dock + Corner Revolver Proofs */
	{
		dock_config_defaults(&st.dock_cfg);
		memset(&st.wm_wins, 0, sizeof(st.wm_wins));
		/* Seed realistic running windows: focused foot (2 windows), background firefox,
		 * plus 2 running UNPINNED apps (htop & mpv) to show divider + running coral dots! */
		st.wm_wins.count = 5;
		st.wm_wins.items[0] = (wm_window_t){ .id = 101, .ws = 1, .focused = true,  .x = 12, .y = 46, .w = 600, .h = 600, .app_id = "foot",    .title = "oksh - ~/lfs" };
		st.wm_wins.items[1] = (wm_window_t){ .id = 102, .ws = 2, .focused = false, .x = 12, .y = 46, .w = 600, .h = 600, .app_id = "foot",    .title = "bmake check" };
		st.wm_wins.items[2] = (wm_window_t){ .id = 103, .ws = 1, .focused = false, .x = 620,.y = 46, .w = 500, .h = 600, .app_id = "firefox", .title = "Curve Linux" };
		st.wm_wins.items[3] = (wm_window_t){ .id = 104, .ws = 3, .focused = false, .x = 12, .y = 46, .w = 600, .h = 600, .app_id = "htop",    .title = "htop" };
		st.wm_wins.items[4] = (wm_window_t){ .id = 105, .ws = 2, .focused = false, .x = 12, .y = 46, .w = 600, .h = 600, .app_id = "mpv",     .title = "demo.mkv" };
		snprintf(st.wm.focused_app, sizeof(st.wm.focused_app), "foot");
		snprintf(st.wm.apps_running, sizeof(st.wm.apps_running), "foot,firefox,htop,mpv");
		dock_rebuild_entries(&st);

		/* 1. Right-Edge Vertical Dock Idle (Frost icons + divider + focused pill dot + running dots) */
		st.dock_mode = DOCK_MODE_VERTICAL;
		st.dock_hidden = false;
		st.dock_ctx.open = false;
		st.vdock.slide = 0.0f;
		st.vdock.hovered = false;
		st.vdock.mag_strength = 0.0f;
		st.vdock.hover_idx = -1;
		st.vdock.hover_since_ms = 0;
		st.vdock.scroll_px = 0;
		snprintf(path, sizeof(path), "%s/vertical-dock-idle.png", dir);
		ok &= render_vdock_png(&st, &fonts, "Vertical Dock — Idle (Frost + Running Dots)", path);

		/* 2. Right-Edge Vertical Dock Parabolic Hover Magnification + Floating Tooltip Pill */
		{
			int sh = vdock_desired_surface_height(st.dock_entry_count, st.dock_pinned_count, 560, 38);
			vdock_layout_t lay;
			vdock_compute_layout(st.dock_entries, st.dock_entry_count, st.dock_pinned_count,
			                     &st.vdock, VDOCK_SURF_W, sh, shell_now_ms(), &lay);
			st.vdock.hovered = true;
			st.vdock.mag_strength = 1.0f;
			st.vdock.hover_idx = 1; /* Firefox */
			st.vdock.hover_since_ms = 0; /* show tooltip immediately */
			st.vdock.ptr_y = lay.slots[1].cy;
			snprintf(path, sizeof(path), "%s/vertical-dock-hover-mag.png", dir);
			ok &= render_vdock_png(&st, &fonts, "Vertical Dock — Parabolic Hover Wave + Tooltip", path);
		}

		/* 3. Right-Edge Vertical Dock Right-Click Context Menu */
		{
			int sh = vdock_desired_surface_height(st.dock_entry_count, st.dock_pinned_count, 560, 38);
			st.vdock.hovered = false;
			st.vdock.mag_strength = 0.0f;
			st.vdock.hover_idx = -1;
			vdock_layout_t lay;
			vdock_compute_layout(st.dock_entries, st.dock_entry_count, st.dock_pinned_count,
			                     &st.vdock, VDOCK_SURF_W, sh, shell_now_ms(), &lay);
			dock_build_ctx_menu(&st.dock_ctx, &st.dock_entries[0], 0, st.dock_pinned_count,
			                    DOCK_MODE_VERTICAL, (int)lay.slots[0].x, (int)lay.slots[0].cy,
			                    VDOCK_SURF_W, sh);
			st.dock_ctx.hover_row = 2; /* Highlight Close Window row */
			snprintf(path, sizeof(path), "%s/vertical-dock-context-menu.png", dir);
			ok &= render_vdock_png(&st, &fonts, "Vertical Dock — Matte-Dark Context Menu", path);
			st.dock_ctx.open = false;
		}

		/* 4. Corner Revolver Dock with Frost icons, running coral dots (focused + bg), hover pop + tooltip */
		st.dock_mode = DOCK_MODE_CORNER;
		st.dock_hidden = false;
		st.dock_expanded = true;
		st.dock_scroll = 0;
		st.dock_hover_idx = 0; /* Hover focused foot (2 windows) -> shows "Terminal (2)" + pop */
		st.dock_ctx.open = false;
		snprintf(path, sizeof(path), "%s/corner-revolver-running-dots.png", dir);
		ok &= render_dock_png(&st, &fonts, true, path);
	}

	/* Wave 34 Fixed-Size Revolver-Magazine Scrollable Radial Dock Proofs */
	memset(&st.wm_wins, 0, sizeof(st.wm_wins));
	dock_config_defaults(&st.dock_cfg);
	dock_rebuild_entries(&st);
	st.dock_scroll = 0;
	st.dock_orbit = 0.0f;
	st.dock_ctx.open = false;
	st.dock_ctx_open = false;
	snprintf(path, sizeof(path), "%s/revolver-dock-5pins.png", dir);
	ok &= render_dock_png(&st, &fonts, true, path);

	/* 14 pinned apps at pos 0 and rotated by +3: strictly identical 164x164 (R=152px) fan! */
	{
		static const char *EXTRA_PINS[9] = {
			"htop", "wallpaper", "calendar", "notifications",
			"app-menu", "palette", "netui", "bttui", "mpv"
		};
		for (int i = 0; i < 9; i++)
			dock_config_pin(&st.dock_cfg, EXTRA_PINS[i]);
		dock_rebuild_entries(&st);
		st.dock_scroll = 0;
		st.dock_orbit = 0.0f;
		snprintf(path, sizeof(path), "%s/revolver-dock-14pins-pos0.png", dir);
		ok &= render_dock_png(&st, &fonts, true, path);

		st.dock_expanded = true;
		dock_pointer_scroll(&st, 3);
		snprintf(path, sizeof(path), "%s/revolver-dock-14pins-rotated3.png", dir);
		ok &= render_dock_png(&st, &fonts, true, path);
	}

	/* Custom pinned dock (6 apps + compact right-click Matte-Dark context menu) */
	dock_config_defaults(&st.dock_cfg);
	dock_config_pin(&st.dock_cfg, "htop");
	dock_rebuild_entries(&st);
	st.dock_scroll = 0;
	st.dock_orbit = 0.0f;
	dock_build_ctx_menu(&st.dock_ctx, &st.dock_entries[2], 2, st.dock_pinned_count,
	                    DOCK_MODE_CORNER, 80, 80, DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE);
	st.dock_ctx.hover_row = 3;
	st.dock_ctx_open = true;
	snprintf(path, sizeof(path), "%s/dock-expanded-custom.png", dir);
	ok &= render_dock_png(&st, &fonts, true, path);
	st.dock_ctx.open = false;
	st.dock_ctx_open = false;
	st.dock_ctx_item_idx = -1;
	st.dock_ctx_hover = -1;

	snprintf(path, sizeof(path), "%s/radial-dock.png", dir);
	ok &= render_dock_png(&st, &fonts, true, path);

	st.dock_dot_dx = 0.0f;
	st.dock_dot_dy = 0.0f;
	snprintf(path, sizeof(path), "%s/radial-dock-collapsed.png", dir);
	ok &= render_dock_png(&st, &fonts, false, path);

	snprintf(path, sizeof(path), "%s/x11-shaped-dock.png", dir);
	ok &= render_x11_shaped_dock_proof(&st, &fonts, path);

	/* Composite overview sheet (1344x720) showing zero-shadow overlays + new mini-hub dock */
	{
		int W = 1344, H = 720;
		uint32_t *pix = calloc((size_t)W * (size_t)H, sizeof(uint32_t));
		ui_surface_t s;
		if (pix && ui_surface_init(&s, pix, W, H)) {
			paint_scenic_backdrop(&s);
			ui_fill_rect(&s, 0, 0, W, 38, 0xFF181416u);
			ui_fill_rect(&s, 0, 37, W, 1, 0xFF32282Bu);
			ui_draw_glyph_centered(&s, fonts.icon, 24.0f, 19.0f, 0xFFEA8383u, PB_CURVE_LINUX);
			ui_draw_text(&s, fonts.sans_bold, 38, 24, 0xFFF5ECEEu, "Curve Shell 0.2.7 Visual Proof (3-Mode Dock: Corner Revolver / Right-Edge Vertical / Off)");

			st.active_view = VIEW_APP_MENU;
			view_card_rect(&st, W, H, NULL, NULL, NULL, NULL);
			view_render_popover(&st, &s, &fonts, 12, 46);

			st.active_view = VIEW_NOTIFICATIONS;
			view_card_rect(&st, W, H, NULL, NULL, NULL, NULL);
			view_render_popover(&st, &s, &fonts, 364, 46);

			st.active_view = VIEW_CALENDAR;
			view_card_rect(&st, W, H, NULL, NULL, NULL, NULL);
			view_render_popover(&st, &s, &fonts, 736, 46);

			st.active_view = VIEW_QUICK_SETTINGS;
			view_card_rect(&st, W, H, NULL, NULL, NULL, NULL);
			view_render_popover(&st, &s, &fonts, 1032, 46);

			/* Collapsed mini-hub dock indicator preview in bottom-right corner */
			st.dock_expanded = false;
			st.dock_hover_idx = -1;
			uint32_t *cpix = calloc((size_t)DOCK_COLLAPSED_SIZE * DOCK_COLLAPSED_SIZE, sizeof(uint32_t));
			ui_surface_t cs;
			if (cpix && ui_surface_init(&cs, cpix, DOCK_COLLAPSED_SIZE, DOCK_COLLAPSED_SIZE)) {
				dock_render(&st, &cs, &fonts);
				pixman_image_composite32(PIXMAN_OP_OVER, cs.img, NULL, s.img,
				                         0, 0, 0, 0,
				                         W - DOCK_COLLAPSED_SIZE, H - DOCK_COLLAPSED_SIZE,
				                         DOCK_COLLAPSED_SIZE, DOCK_COLLAPSED_SIZE);
				ui_surface_fini(&cs);
			}
			free(cpix);

			snprintf(path, sizeof(path), "%s/overview-composite.png", dir);
			ok &= ui_surface_write_png(&s, path);
			ui_surface_fini(&s);
		}
		free(pix);
	}

	/* Daylight Paper light theme proofs */
	st.theme_override = true;
	st.theme_override_light = true;
	snprintf(path, sizeof(path), "%s/quick-settings-light.png", dir);
	ok &= render_single_card_png(&st, &fonts, VIEW_QUICK_SETTINGS, path);
	snprintf(path, sizeof(path), "%s/notifications-light.png", dir);
	ok &= render_single_card_png(&st, &fonts, VIEW_NOTIFICATIONS, path);

	shell_state_fini(&st);
	ui_fonts_fini(&fonts);
	if (!ok) {
		fprintf(stderr, "curve-shell: failed writing one or more proof PNGs to %s\n", dir);
		return 1;
	}
	printf("Rendered visual proofs into %s\n", dir);
	return 0;
}

int main(int argc, char **argv)
{
	bool daemon_mode = false;
	bool dock_only = false;
	bool send_hide = false;
	bool send_collapse_dock = false;
	bool send_expand_dock = false;
	bool send_quit = false;
	bool notif_dnd_toggle = false;
	bool notif_clear = false;
	bool dock_list = false;
	bool dock_hide = false;
	bool dock_show = false;
	bool dock_toggle = false;
	const char *dock_mode_arg = NULL;
	const char *dock_pin_arg = NULL;
	const char *dock_unpin_arg = NULL;
	bool theme_override = false;
	bool theme_light = false;
	int anchor_x = -1;
	const char *render_proof_dir = NULL;
	const char *toggle_arg = NULL;
	shell_view_t req_view = VIEW_NONE;

	static const struct option long_opts[] = {
		{ "daemon",           no_argument,       NULL, 1 },
		{ "app-menu",         no_argument,       NULL, 2 },
		{ "window-menu",      no_argument,       NULL, 3 },
		{ "calendar",         no_argument,       NULL, 4 },
		{ "quick-settings",   no_argument,       NULL, 5 },
		{ "dock",             no_argument,       NULL, 6 },
		{ "toggle",           required_argument, NULL, 7 },
		{ "hide",             no_argument,       NULL, 8 },
		{ "quit",             no_argument,       NULL, 9 },
		{ "theme",            required_argument, NULL, 10 },
		{ "render-proof",     required_argument, NULL, 11 },
		{ "wallpaper",        no_argument,       NULL, 12 },
		{ "collapse-dock",    no_argument,       NULL, 13 },
		{ "expand-dock",      no_argument,       NULL, 14 },
		{ "notifications",    no_argument,       NULL, 15 },
		{ "anchor-x",         required_argument, NULL, 16 },
		{ "notif-dnd-toggle", no_argument,       NULL, 17 },
		{ "notif-clear",      no_argument,       NULL, 18 },
		{ "dock-pin",         required_argument, NULL, 19 },
		{ "dock-unpin",       required_argument, NULL, 20 },
		{ "dock-list",        no_argument,       NULL, 21 },
		{ "dock-hide",        no_argument,       NULL, 22 },
		{ "dock-show",        no_argument,       NULL, 23 },
		{ "dock-toggle",      no_argument,       NULL, 24 },
		{ "dock-mode",        required_argument, NULL, 25 },
		{ "version",          no_argument,       NULL, 'v' },
		{ "help",             no_argument,       NULL, 'h' },
		{ NULL, 0, NULL, 0 }
	};

	int opt;
	while ((opt = getopt_long(argc, argv, "vh", long_opts, NULL)) != -1) {
		switch (opt) {
		case 1: daemon_mode = true; break;
		case 2: req_view = VIEW_APP_MENU; break;
		case 3: req_view = VIEW_WINDOW_MENU; break;
		case 4: req_view = VIEW_CALENDAR; break;
		case 5: req_view = VIEW_QUICK_SETTINGS; break;
		case 6: dock_only = true; break;
		case 7:
			toggle_arg = optarg;
			req_view = shell_parse_view_name(optarg);
			if (req_view == VIEW_NONE) {
				fprintf(stderr, "curve-shell: unknown view '%s'\n", optarg);
				return 1;
			}
			break;
		case 8: send_hide = true; break;
		case 9: send_quit = true; break;
		case 10:
			theme_override = true;
			theme_light = (strcmp(optarg, "light") == 0);
			break;
		case 11: render_proof_dir = optarg; break;
		case 12: req_view = VIEW_WALLPAPER; break;
		case 13: send_collapse_dock = true; break;
		case 14: send_expand_dock = true; break;
		case 15: req_view = VIEW_NOTIFICATIONS; break;
		case 16: {
			char *end = NULL;
			long v = strtol(optarg, &end, 10);
			if (!end || *end != '\0' || v < 0 || v > 100000) {
				fprintf(stderr, "curve-shell: invalid --anchor-x '%s'\n", optarg);
				return 1;
			}
			anchor_x = (int)v;
			break;
		}
		case 17: notif_dnd_toggle = true; break;
		case 18: notif_clear = true; break;
		case 19: dock_pin_arg = optarg; break;
		case 20: dock_unpin_arg = optarg; break;
		case 21: dock_list = true; break;
		case 22: dock_hide = true; break;
		case 23: dock_show = true; break;
		case 24: dock_toggle = true; break;
		case 25: dock_mode_arg = optarg; break;
		case 'v':
			printf("curve-shell %s\n", CURVE_SHELL_VERSION);
			return 0;
		case 'h':
			usage(stdout);
			return 0;
		default:
			usage(stderr);
			return 1;
		}
	}

	if (render_proof_dir)
		return run_render_proofs(render_proof_dir);

	if (notif_dnd_toggle || notif_clear) {
		notif_store_t ns;
		bool ok = notif_apply(notif_clear ? NOTIF_OP_CLEAR : NOTIF_OP_DND_TOGGLE, 0, &ns);
		char reply[128];
		(void)ipc_shell_send("notif-reload", reply, sizeof(reply));
		return ok ? 0 : 1;
	}

	if (dock_list || dock_pin_arg || dock_unpin_arg || dock_hide || dock_show || dock_toggle || dock_mode_arg) {
		desktop_app_list_t apps;
		desktop_apps_load(&apps);
		dock_config_t cfg;
		dock_config_load(&cfg);
		bool changed = false;

		if (dock_pin_arg) {
			char norm[64];
			if (!dock_normalize_app_id(&apps, dock_pin_arg, norm, sizeof(norm))) {
				fprintf(stderr, "curve-shell: invalid app id '%s'\n", dock_pin_arg);
				return 1;
			}
			if (!dock_config_is_pinned(&cfg, norm)) {
				if (!dock_config_pin(&cfg, norm)) {
					fprintf(stderr, "curve-shell: cannot pin '%s' (max %d pinned apps)\n",
					        norm, DOCK_MAX_PINNED);
					return 1;
				}
				changed = true;
			}
		}
		if (dock_unpin_arg) {
			char norm[64];
			if (!dock_normalize_app_id(&apps, dock_unpin_arg, norm, sizeof(norm))) {
				fprintf(stderr, "curve-shell: invalid app id '%s'\n", dock_unpin_arg);
				return 1;
			}
			if (dock_config_unpin(&cfg, norm))
				changed = true;
		}
		if (dock_mode_arg) {
			if (strcmp(dock_mode_arg, "cycle") == 0) {
				dock_config_set_mode(&cfg, dock_mode_next(cfg.dock_mode));
				changed = true;
			} else {
				dock_mode_t m = DOCK_MODE_CORNER;
				if (!dock_mode_parse(dock_mode_arg, &m)) {
					fprintf(stderr, "curve-shell: invalid --dock-mode '%s' (expected corner|vertical|off|cycle)\n",
					        dock_mode_arg);
					return 1;
				}
				dock_config_set_mode(&cfg, m);
				changed = true;
			}
		} else if (dock_hide) {
			dock_config_set_mode(&cfg, DOCK_MODE_OFF);
			changed = true;
		} else if (dock_show) {
			dock_mode_t restore = (cfg.last_active_mode == DOCK_MODE_VERTICAL)
			                          ? DOCK_MODE_VERTICAL : DOCK_MODE_CORNER;
			dock_config_set_mode(&cfg, restore);
			changed = true;
		} else if (dock_toggle) {
			if (cfg.dock_mode == DOCK_MODE_OFF) {
				dock_mode_t restore = (cfg.last_active_mode == DOCK_MODE_VERTICAL)
				                          ? DOCK_MODE_VERTICAL : DOCK_MODE_CORNER;
				dock_config_set_mode(&cfg, restore);
			} else {
				dock_config_set_mode(&cfg, DOCK_MODE_OFF);
			}
			changed = true;
		}

		if (changed) {
			if (!dock_config_save(&cfg)) {
				fprintf(stderr, "curve-shell: failed saving dock config\n");
				return 1;
			}
			char reply[128];
			(void)ipc_shell_send("dock-reload", reply, sizeof(reply));
		}

		if (dock_list) {
			dock_resolved_item_t items[DOCK_MAX_PINNED];
			int n = dock_resolve_items(&cfg, &apps, items, DOCK_MAX_PINNED);
			printf("dock_mode=%s\n", dock_mode_name(cfg.dock_mode));
			printf("dock_hidden=%d\n", cfg.dock_hidden ? 1 : 0);
			for (int i = 0; i < n; i++) {
				printf("%d. %s (%s)\n", i + 1, items[i].id, items[i].label);
			}
		}
		return 0;
	}

	if (send_hide || send_quit || send_collapse_dock || send_expand_dock) {
		char reply[128];
		const char *cmd = send_quit ? "quit"
			: (send_collapse_dock ? "collapse-dock"
			: (send_expand_dock ? "expand-dock" : "hide"));
		if (ipc_shell_send(cmd, reply, sizeof(reply)))
			return 0;
		return 1;
	}

	/* If invoked as a direct CLI trigger and daemon is running, toggle instantaneously via socket */
	if (!daemon_mode && !dock_only && req_view != VIEW_NONE) {
		char msg[96], reply[128];
		const char *vn = toggle_arg ? toggle_arg : shell_view_to_name(req_view);
		if (anchor_x >= 0)
			snprintf(msg, sizeof(msg), "toggle %s %d", vn, anchor_x);
		else
			snprintf(msg, sizeof(msg), "toggle %s", vn);
		if (ipc_shell_send(msg, reply, sizeof(reply)))
			return 0;
	}

	if (!daemon_mode && !dock_only && req_view == VIEW_NONE) {
		usage(stderr);
		return 1;
	}

	int listen_fd = -1;
	if (daemon_mode) {
		listen_fd = ipc_shell_listen();
		if (listen_fd == -2) {
			return 0;
		}
		if (listen_fd < 0) {
			fprintf(stderr, "curve-shell: failed to bind daemon socket\n");
			return 1;
		}
	}

	ui_fonts_t fonts;
	if (!ui_fonts_init(&fonts)) {
		fprintf(stderr, "curve-shell: failed to initialize fcft fonts\n");
		if (listen_fd >= 0) close(listen_fd);
		return 1;
	}

	shell_state_t st;
	shell_state_init(&st);
	st.notif_anchor_x = anchor_x;
	if (theme_override) {
		st.theme_override = true;
		st.theme_override_light = theme_light;
	}

	backend_opts_t bopts = {
		.daemon_mode = daemon_mode,
		.dock_only = dock_only,
		.initial_view = req_view,
		.listen_fd = listen_fd,
	};

	int rc = 1;
	if (getenv("WAYLAND_DISPLAY") != NULL) {
		rc = backend_wayland_run(&st, &fonts, &bopts);
	} else if (getenv("DISPLAY") != NULL) {
		rc = backend_x11_run(&st, &fonts, &bopts);
	} else {
		fprintf(stderr, "curve-shell: neither WAYLAND_DISPLAY nor DISPLAY is set\n");
		rc = 1;
	}

	if (listen_fd >= 0) {
		char spath[256];
		ipc_shell_socket_path(spath, sizeof(spath));
		close(listen_fd);
		unlink(spath);
	}
	shell_state_fini(&st);
	ui_fonts_fini(&fonts);
	return rc;
}
