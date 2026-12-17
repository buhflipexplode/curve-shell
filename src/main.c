/* SPDX-License-Identifier: 0BSD */
#include "backend.h"
#include "desktop_apps.h"
#include "ipc.h"
#include "pebble.h"
#include "theme.h"
#include "ui_draw.h"
#include "views.h"

#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CURVE_SHELL_VERSION "0.1.0"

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
		"  --dock                  Run standalone bottom-right radial corner dock\n"
		"  --toggle <view>         Toggle view (app-menu|window-menu|calendar|quick-settings)\n"
		"  --hide                  Dismiss any open popover in the running daemon\n"
		"  --quit                  Stop the running daemon\n"
		"  --theme <dark|light>    Override color palette for standalone or proof rendering\n"
		"  --render-proof <dir>    Render PNG visual proofs of all popovers and dock to <dir>\n"
		"  -v, --version           Print version and exit\n"
		"  -h, --help              Show this help text and exit\n");
}

/* ---------- Headless PNG Proof Renderer (--render-proof <dir>) ---------- */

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
		ui_clear(&s, t->is_light ? 0xFFE6DFE2u : 0xFF100D0Fu);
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
	st->dock_expanded = expanded;
	st->dock_hover_idx = expanded ? 0 : -1;
	int sz = expanded ? DOCK_EXPANDED_SIZE : DOCK_COLLAPSED_SIZE;
	int bw = sz + 16, bh = sz + 16;
	uint32_t *pix = calloc((size_t)bw * (size_t)bh, sizeof(uint32_t));
	if (!pix) return false;

	ui_surface_t s;
	bool ok = false;
	if (ui_surface_init(&s, pix, bw, bh)) {
		const curve_theme_t *t = shell_state_theme(st);
		/* Draw dock anchored to bottom-right of proof canvas */
		ui_surface_t sub;
		uint32_t *subpix = calloc((size_t)sz * (size_t)sz, sizeof(uint32_t));
		if (subpix && ui_surface_init(&sub, subpix, sz, sz)) {
			dock_render(st, &sub, fonts);
			ui_clear(&s, t->is_light ? 0xFFE6DFE2u : 0xFF100D0Fu);
			/* Composite dock into bottom-right of proof canvas */
			pixman_image_composite32(PIXMAN_OP_OVER, sub.img, NULL, s.img,
			                         0, 0, 0, 0, 16, 16, sz, sz);
			ui_surface_fini(&sub);
		}
		free(subpix);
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

	/* Populate realistic demo WM/quick state so proofs exercise every visual element */
	if (strcmp(st.qs.username, "root") == 0)
		snprintf(st.qs.username, sizeof(st.qs.username), "curve");
	snprintf(st.wm.focused_app, sizeof(st.wm.focused_app), "foot");
	snprintf(st.wm.apps_running, sizeof(st.wm.apps_running), "foot,firefox,thunar");
	snprintf(st.wm.layout, sizeof(st.wm.layout), "master-stack");
	st.wm.scrim = 28;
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

	char path[512];
	bool ok = true;

	st.theme_override = true;
	st.theme_override_light = false;

	snprintf(path, sizeof(path), "%s/app-menu.png", dir);
	ok &= render_single_card_png(&st, &fonts, VIEW_APP_MENU, path);

	snprintf(path, sizeof(path), "%s/window-menu.png", dir);
	st.win_selected = 4; /* highlight coral Close hover to verify WCAG AAA */
	ok &= render_single_card_png(&st, &fonts, VIEW_WINDOW_MENU, path);

	snprintf(path, sizeof(path), "%s/calendar.png", dir);
	ok &= render_single_card_png(&st, &fonts, VIEW_CALENDAR, path);

	snprintf(path, sizeof(path), "%s/quick-settings.png", dir);
	ok &= render_single_card_png(&st, &fonts, VIEW_QUICK_SETTINGS, path);

	snprintf(path, sizeof(path), "%s/radial-dock.png", dir);
	ok &= render_dock_png(&st, &fonts, true, path);

	snprintf(path, sizeof(path), "%s/radial-dock-collapsed.png", dir);
	ok &= render_dock_png(&st, &fonts, false, path);

	/* Composite overview sheet (1280x720) showing all overlays together */
	{
		int W = 1280, H = 720;
		uint32_t *pix = calloc((size_t)W * (size_t)H, sizeof(uint32_t));
		ui_surface_t s;
		if (pix && ui_surface_init(&s, pix, W, H)) {
			ui_clear(&s, 0xFF100D0Fu);
			/* Subtle top bar placeholder strip (38px) so anchoring is visible */
			ui_fill_rect(&s, 0, 0, W, 38, 0xFF181416u);
			ui_fill_rect(&s, 0, 37, W, 1, 0xFF32282Bu);
			ui_draw_glyph_centered(&s, fonts.icon, 24.0f, 19.0f, 0xFFEA8383u, PB_CURVE_LINUX);
			ui_draw_text(&s, fonts.sans_bold, 38, 24, 0xFFF5ECEEu, "Curve Shell 0.1.0 Visual Proof");

			st.active_view = VIEW_APP_MENU;
			view_render_popover(&st, &s, &fonts, 14, 46);

			st.active_view = VIEW_WINDOW_MENU;
			view_render_popover(&st, &s, &fonts, 372, 46);

			st.active_view = VIEW_CALENDAR;
			view_render_popover(&st, &s, &fonts, 574, 46);

			st.active_view = VIEW_QUICK_SETTINGS;
			view_render_popover(&st, &s, &fonts, 966, 46);

			/* Expanded radial corner dock in bottom-right */
			st.dock_expanded = true;
			st.dock_hover_idx = 0;
			uint32_t *dpix = calloc((size_t)DOCK_EXPANDED_SIZE * DOCK_EXPANDED_SIZE, sizeof(uint32_t));
			ui_surface_t ds;
			if (dpix && ui_surface_init(&ds, dpix, DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE)) {
				dock_render(&st, &ds, &fonts);
				pixman_image_composite32(PIXMAN_OP_OVER, ds.img, NULL, s.img,
				                         0, 0, 0, 0,
				                         W - DOCK_EXPANDED_SIZE, H - DOCK_EXPANDED_SIZE,
				                         DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE);
				ui_surface_fini(&ds);
			}
			free(dpix);

			snprintf(path, sizeof(path), "%s/overview-composite.png", dir);
			ok &= ui_surface_write_png(&s, path);
			ui_surface_fini(&s);
		}
		free(pix);
	}

	/* Daylight Paper light theme proof */
	st.theme_override = true;
	st.theme_override_light = true;
	snprintf(path, sizeof(path), "%s/quick-settings-light.png", dir);
	ok &= render_single_card_png(&st, &fonts, VIEW_QUICK_SETTINGS, path);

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
	bool send_quit = false;
	bool theme_override = false;
	bool theme_light = false;
	const char *render_proof_dir = NULL;
	const char *toggle_arg = NULL;
	shell_view_t req_view = VIEW_NONE;

	static const struct option long_opts[] = {
		{ "daemon",         no_argument,       NULL, 1 },
		{ "app-menu",       no_argument,       NULL, 2 },
		{ "window-menu",    no_argument,       NULL, 3 },
		{ "calendar",       no_argument,       NULL, 4 },
		{ "quick-settings", no_argument,       NULL, 5 },
		{ "dock",           no_argument,       NULL, 6 },
		{ "toggle",         required_argument, NULL, 7 },
		{ "hide",           no_argument,       NULL, 8 },
		{ "quit",           no_argument,       NULL, 9 },
		{ "theme",          required_argument, NULL, 10 },
		{ "render-proof",   required_argument, NULL, 11 },
		{ "version",        no_argument,       NULL, 'v' },
		{ "help",           no_argument,       NULL, 'h' },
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

	if (send_hide || send_quit) {
		char reply[128];
		const char *cmd = send_quit ? "quit" : "hide";
		if (ipc_shell_send(cmd, reply, sizeof(reply)))
			return 0;
		return 1;
	}

	/* If invoked as a direct CLI trigger and daemon is running, toggle instantaneously via socket */
	if (!daemon_mode && !dock_only && req_view != VIEW_NONE) {
		char msg[64], reply[128];
		snprintf(msg, sizeof(msg), "toggle %s",
		         toggle_arg ? toggle_arg : shell_view_to_name(req_view));
		if (ipc_shell_send(msg, reply, sizeof(reply)))
			return 0;
	}

	/* Default when invoked with no flags: show usage unless a mode was chosen */
	if (!daemon_mode && !dock_only && req_view == VIEW_NONE) {
		usage(stderr);
		return 1;
	}

	int listen_fd = -1;
	if (daemon_mode) {
		listen_fd = ipc_shell_listen();
		if (listen_fd == -2) {
			/* Another daemon is already active */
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
	ui_fonts_fini(&fonts);
	return rc;
}
