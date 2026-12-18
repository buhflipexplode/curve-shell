/* SPDX-License-Identifier: 0BSD */
#include "views.h"
#include "backend.h"
#include "dock_icons.h"
#include "pebble.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* Normalized button codes */
#define BTN_CODE_LEFT   1u
#define BTN_CODE_MIDDLE 2u
#define BTN_CODE_RIGHT  3u

static void sync_legacy_ctx_fields(shell_state_t *st)
{
	if (!st) return;
	st->dock_ctx_open = st->dock_ctx.open;
	st->dock_ctx_item_idx = st->dock_ctx.open ? st->dock_ctx.entry_idx : -1;
	st->dock_ctx_x = st->dock_ctx.x;
	st->dock_ctx_y = st->dock_ctx.y;
	st->dock_ctx_hover = st->dock_ctx.hover_row;
}

static void dock_close_ctx_menu(shell_state_t *st);

static void dock_normalize_scroll(shell_state_t *st)
{
	if (!st) return;
	int n = st->dock_entry_count;
	st->dock_item_count = n;
	if (n <= DOCK_VISIBLE_SLOTS) {
		st->dock_scroll = 0;
		st->dock_orbit = 0.0f;
	} else {
		st->dock_scroll %= n;
		if (st->dock_scroll < 0)
			st->dock_scroll += n;
		st->dock_orbit = (float)st->dock_scroll;
	}
	if (st->dock_hover_idx >= n)
		st->dock_hover_idx = -1;
	if (st->vdock.hover_idx >= n)
		st->vdock.hover_idx = -1;
	if (st->dock_ctx.open && st->dock_ctx.entry_idx >= n) {
		dock_close_ctx_menu(st);
	}
}

void dock_rebuild_entries(shell_state_t *st)
{
	if (!st) return;
	char prev_ctx_id[64] = "";
	if (st->dock_ctx.open && st->dock_ctx.entry_idx >= 0 &&
	    st->dock_ctx.entry_idx < st->dock_entry_count) {
		snprintf(prev_ctx_id, sizeof(prev_ctx_id), "%s",
		         st->dock_entries[st->dock_ctx.entry_idx].id);
	}
	/* Also keep legacy dock_items[] populated for any tests reading dock_items[] directly */
	int resolved_n = dock_resolve_items(&st->dock_cfg, &st->apps,
	                                    st->dock_items, DOCK_MAX_PINNED);
	(void)resolved_n;
	st->dock_entry_count = dock_build_entries(&st->dock_cfg, &st->apps,
	                                          &st->wm_wins, &st->wm,
	                                          st->dock_entries, DOCK_MAX_ENTRIES,
	                                          &st->dock_pinned_count);
	if (st->dock_ctx.open && prev_ctx_id[0]) {
		if (st->dock_ctx.entry_idx < 0 ||
		    st->dock_ctx.entry_idx >= st->dock_entry_count ||
		    strcasecmp(st->dock_entries[st->dock_ctx.entry_idx].id, prev_ctx_id) != 0) {
			dock_close_ctx_menu(st);
		}
	}
	/* Keep legacy dock_items[] mirrored for first DOCK_MAX_PINNED entries */
	int mirror = st->dock_entry_count < DOCK_MAX_PINNED ? st->dock_entry_count : DOCK_MAX_PINNED;
	for (int i = 0; i < mirror; i++) {
		snprintf(st->dock_items[i].id, sizeof(st->dock_items[i].id), "%s", st->dock_entries[i].id);
		snprintf(st->dock_items[i].label, sizeof(st->dock_items[i].label), "%s", st->dock_entries[i].label);
		snprintf(st->dock_items[i].cmd, sizeof(st->dock_items[i].cmd), "%s", st->dock_entries[i].cmd);
		snprintf(st->dock_items[i].icon_name, sizeof(st->dock_items[i].icon_name), "%s", st->dock_entries[i].icon_name);
		st->dock_items[i].glyph = st->dock_entries[i].glyph;
		st->dock_items[i].open_view = st->dock_entries[i].open_view;
	}
	dock_normalize_scroll(st);

	/* Update right-edge intellihide overlap state for Vertical mode */
	int ox = st->wm.has_active_output_geom ? st->wm.active_out_x : 0;
	int oy = st->wm.has_active_output_geom ? st->wm.active_out_y : 0;
	int ow = (st->wm.has_active_output_geom && st->wm.active_out_w > 0)
	             ? st->wm.active_out_w : (st->vdock.out_w > 0 ? st->vdock.out_w : 1280);
	int oh = (st->wm.has_active_output_geom && st->wm.active_out_h > 0)
	             ? st->wm.active_out_h : (st->vdock.out_h > 0 ? st->vdock.out_h : 720);
	int bh = st->wm.bar_height > 0 ? st->wm.bar_height : 38;
	bool old_hide = st->vdock.wants_hide;
	st->vdock.wants_hide = dock_check_right_edge_overlap(
		&st->wm_wins, st->wm.ws, ox, oy, ow, oh, bh, VDOCK_PILL_W + VDOCK_EDGE_MARGIN + 6);
	if (st->vdock.wants_hide != old_hide && st->dock_mode == DOCK_MODE_VERTICAL)
		st->want_dock_redraw = true;
}

void dock_refresh_windows(shell_state_t *st)
{
	if (!st) return;
	wm_window_list_t prev = st->wm_wins;
	if (!ipc_wm_list_windows(&st->wm_wins)) {
		/* Keep empty list and rely on wm.apps_running fallback */
		memset(&st->wm_wins, 0, sizeof(st->wm_wins));
	}
	dock_rebuild_entries(st);
	if (prev.count != st->wm_wins.count ||
	    memcmp(&prev, &st->wm_wins, sizeof(prev)) != 0) {
		if (st->dock_mode == DOCK_MODE_VERTICAL ||
		    (st->dock_mode == DOCK_MODE_CORNER && st->dock_expanded)) {
			st->want_dock_redraw = true;
		}
	}
}

void dock_reload_config(shell_state_t *st)
{
	if (!st) return;
	dock_config_load(&st->dock_cfg);
	st->dock_mode = st->dock_cfg.dock_mode;
	st->dock_hidden = (st->dock_mode == DOCK_MODE_OFF);
	dock_rebuild_entries(st);
	if (st->dock_mode != DOCK_MODE_CORNER) {
		st->dock_expanded = false;
		st->dock_hover_idx = -1;
	}
	if (st->dock_mode == DOCK_MODE_OFF) {
		dock_close_ctx_menu(st);
		st->vdock.hovered = false;
		st->vdock.hover_idx = -1;
	}
	st->want_dock_redraw = true;
}

void dock_set_mode(shell_state_t *st, dock_mode_t mode)
{
	if (!st) return;
	dock_config_set_mode(&st->dock_cfg, mode);
	st->dock_mode = st->dock_cfg.dock_mode;
	st->dock_hidden = st->dock_cfg.dock_hidden;

	dock_close_ctx_menu(st);
	st->dock_expanded = false;
	st->dock_hover_idx = -1;
	st->dock_rearm_leave = false;
	st->vdock.hovered = false;
	st->vdock.hover_idx = -1;
	st->vdock.pressed = false;
	st->vdock.pressed_idx = -1;
	st->vdock.mag_strength = 0.0f;

	if (st->dock_mode == DOCK_MODE_CORNER) {
		st->dock_dot_has_drawn = false;
	} else if (st->dock_mode == DOCK_MODE_VERTICAL) {
		st->vdock.slide = 0.0f;
		st->vdock.revealed = true;
		st->vdock.leave_ms = 0;
		dock_refresh_windows(st);
	}

	dock_config_save(&st->dock_cfg);
	st->want_dock_redraw = true;
	if (st->active_view == VIEW_QUICK_SETTINGS)
		st->want_redraw = true;
}

void dock_cycle_mode(shell_state_t *st)
{
	if (!st) return;
	dock_set_mode(st, dock_mode_next(st->dock_mode));
}

void dock_set_hidden(shell_state_t *st, bool hidden)
{
	if (!st) return;
	if (hidden) {
		dock_set_mode(st, DOCK_MODE_OFF);
	} else {
		dock_mode_t restore = (st->dock_cfg.last_active_mode == DOCK_MODE_VERTICAL)
		                          ? DOCK_MODE_VERTICAL : DOCK_MODE_CORNER;
		dock_set_mode(st, restore);
	}
}

bool dock_needs_fast_tick(const shell_state_t *st)
{
	if (!st || st->dock_mode == DOCK_MODE_OFF) return false;
	if (st->dock_mode == DOCK_MODE_CORNER)
		return !st->dock_expanded;
	/* Vertical mode: fast 60fps tick only during active transitions, bounce, or hide delay */
	const vdock_state_t *vd = &st->vdock;
	float target_slide = vdock_is_tucked(vd, st->dock_ctx.open) ? 1.0f : 0.0f;
	float target_mag = (vd->hovered && !st->dock_ctx.open && vd->slide < 0.2f) ? 1.0f : 0.0f;
	if (fabsf(vd->slide - target_slide) > 0.005f) return true;
	if (fabsf(vd->mag_strength - target_mag) > 0.005f) return true;
	if (vd->bounce_app[0] != '\0') return true;
	if (vd->wants_hide && !vd->hovered && !st->dock_ctx.open && vd->revealed) return true;
	if (vd->hover_idx >= 0 && vd->hover_since_ms > 0 && !st->dock_ctx.open) {
		uint64_t now = shell_now_ms();
		if (now >= vd->hover_since_ms && (now - vd->hover_since_ms) < VDOCK_TOOLTIP_DWELL_MS + 80ULL)
			return true;
	}
	return false;
}

uint64_t shell_now_ms(void)
{
	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0;
	return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

/* ---------- Pure Calendar Math ---------- */

static bool is_leap_year(int y)
{
	return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

int cal_days_in_month(int year, int month)
{
	static const int days[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
	if (month < 1 || month > 12) return 30;
	if (month == 2 && is_leap_year(year)) return 29;
	return days[month - 1];
}

/* Sakamoto algorithm: returns 0=Mon .. 6=Sun for the 1st of year/month */
int cal_first_weekday_mon(int year, int month)
{
	static const int t[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
	int y = year;
	if (month < 3) y -= 1;
	int dow_sun = (y + y / 4 - y / 100 + y / 400 + t[month - 1] + 1) % 7;
	return (dow_sun + 6) % 7;
}

static int cal_weekday_mon(int year, int month, int day)
{
	int first = cal_first_weekday_mon(year, month);
	return (first + day - 1) % 7;
}

static void cal_set_today(shell_state_t *st)
{
	time_t now = time(NULL);
	struct tm lt;
	localtime_r(&now, &lt);
	st->today_year  = lt.tm_year + 1900;
	st->today_month = lt.tm_mon + 1;
	st->today_day   = lt.tm_mday;
	st->cal_year    = st->today_year;
	st->cal_month   = st->today_month;
	st->cal_sel_year  = st->today_year;
	st->cal_sel_month = st->today_month;
	st->cal_sel_day   = st->today_day;

	char zbuf[16] = "";
	char tzname_buf[16] = "";
	strftime(zbuf, sizeof(zbuf), "%z", &lt);
	strftime(tzname_buf, sizeof(tzname_buf), "%Z", &lt);
	if (strlen(zbuf) == 5) {
		if (!tzname_buf[0] || strcmp(tzname_buf, "UTC") == 0 || strcmp(tzname_buf, "GMT") == 0) {
			snprintf(st->tz_label, sizeof(st->tz_label), "UTC%c%c%c:%c%c",
			         zbuf[0], zbuf[1], zbuf[2], zbuf[3], zbuf[4]);
		} else {
			snprintf(st->tz_label, sizeof(st->tz_label), "%s UTC%c%c%c:%c%c",
			         tzname_buf, zbuf[0], zbuf[1], zbuf[2], zbuf[3], zbuf[4]);
		}
	} else {
		snprintf(st->tz_label, sizeof(st->tz_label), "UTC");
	}
}

/* ---------- Lifecycle & Refresh ---------- */

shell_view_t shell_parse_view_name(const char *name)
{
	if (!name) return VIEW_NONE;
	if (strcmp(name, "app-menu") == 0 || strcmp(name, "apps") == 0)
		return VIEW_APP_MENU;
	if (strcmp(name, "window-menu") == 0 || strcmp(name, "window") == 0)
		return VIEW_WINDOW_MENU;
	if (strcmp(name, "calendar") == 0 || strcmp(name, "cal") == 0)
		return VIEW_CALENDAR;
	if (strcmp(name, "quick-settings") == 0 || strcmp(name, "settings") == 0 ||
	    strcmp(name, "control-center") == 0)
		return VIEW_QUICK_SETTINGS;
	if (strcmp(name, "wallpaper") == 0 || strcmp(name, "wallpapers") == 0 ||
	    strcmp(name, "wallpaper-menu") == 0)
		return VIEW_WALLPAPER;
	if (strcmp(name, "notifications") == 0 || strcmp(name, "notification-center") == 0 ||
	    strcmp(name, "notif") == 0)
		return VIEW_NOTIFICATIONS;
	return VIEW_NONE;
}

const char *shell_view_to_name(shell_view_t v)
{
	switch (v) {
	case VIEW_APP_MENU:       return "app-menu";
	case VIEW_WINDOW_MENU:    return "window-menu";
	case VIEW_CALENDAR:       return "calendar";
	case VIEW_QUICK_SETTINGS: return "quick-settings";
	case VIEW_WALLPAPER:      return "wallpaper";
	case VIEW_NOTIFICATIONS:  return "notifications";
	default:                  return "none";
	}
}

bool view_needs_text_input(shell_view_t v)
{
	return (v == VIEW_APP_MENU || v == VIEW_WALLPAPER);
}

void shell_on_wm_ws_update(shell_state_t *st, int new_ws,
                           bool has_theme, bool theme_light)
{
	if (!st) return;
	if (has_theme && st->wm.theme_light != theme_light) {
		st->wm.theme_light = theme_light;
		st->want_dock_redraw = true;
		if (st->active_view != VIEW_NONE)
			st->want_redraw = true;
	}
	if (new_ws >= 1 && new_ws <= 10) {
		if (st->wm.ws >= 1 && st->wm.ws != new_ws) {
			if (st->active_view != VIEW_NONE)
				st->want_dismiss = true;
			if (st->dock_expanded)
				dock_collapse(st, false);
		}
		st->wm.ws = new_ws;
	}
}

static void shell_spawn_palette(bool is_x11)
{
	if (access("/usr/bin/curve-palette", X_OK) == 0) {
		ipc_spawn_cmd("/usr/bin/curve-palette");
		return;
	}
	const char *menu = getenv(is_x11 ? "CURVEWM_X11_MENU" : "MENU");
	if (!menu || !*menu) menu = getenv("MENU");
	if (is_x11 && (!menu || !*menu ||
	    strcmp(menu, "fuzzel") == 0 || strcmp(menu, "wofi") == 0 ||
	    strcmp(menu, "tofi") == 0 || strcmp(menu, "bemenu-wayland") == 0)) {
		menu = "dmenu_run";
	} else if (!menu || !*menu) {
		menu = "fuzzel";
	}
	ipc_spawn_cmd(menu);
}

static void shell_spawn_terminal(bool is_x11)
{
	const char *term = getenv(is_x11 ? "CURVEWM_X11_TERMINAL" : "TERMINAL");
	if (!term || !*term) term = getenv("TERMINAL");
	if (is_x11 && (!term || !*term ||
	    strcmp(term, "foot") == 0 || strcmp(term, "footclient") == 0)) {
		term = "st";
	} else if (!term || !*term) {
		term = "foot";
	}
	ipc_spawn_cmd(term);
}

bool shell_handle_global_shortcut(shell_state_t *st, uint32_t keysym,
                                  uint8_t keycode, bool mod_alt,
                                  bool mod_ctrl, bool mod_shift,
                                  bool is_x11, bool dry_run)
{
	if (!st) return false;

	/* Media, volume, brightness, and screenshot keys */
	switch (keysym) {
	case XKB_KEY_XF86AudioRaiseVolume:
		if (!dry_run) ipc_run_hotkey("vol-up", NULL);
		return true;
	case XKB_KEY_XF86AudioLowerVolume:
		if (!dry_run) ipc_run_hotkey("vol-down", NULL);
		return true;
	case XKB_KEY_XF86AudioMute:
		if (!dry_run) ipc_run_hotkey("vol-mute", NULL);
		return true;
	case XKB_KEY_XF86AudioMicMute:
		if (!dry_run) ipc_run_hotkey("mic-mute", NULL);
		return true;
	case XKB_KEY_XF86AudioPlay:
	case XKB_KEY_XF86AudioPause:
		if (!dry_run) ipc_run_hotkey("media-play-pause", NULL);
		return true;
	case XKB_KEY_XF86AudioNext:
		if (!dry_run) ipc_run_hotkey("media-next", NULL);
		return true;
	case XKB_KEY_XF86AudioPrev:
		if (!dry_run) ipc_run_hotkey("media-prev", NULL);
		return true;
	case XKB_KEY_XF86MonBrightnessUp:
		if (!dry_run) ipc_run_hotkey("bright-up", NULL);
		return true;
	case XKB_KEY_XF86MonBrightnessDown:
		if (!dry_run) ipc_run_hotkey("bright-down", NULL);
		return true;
	case XKB_KEY_Print:
	case XKB_KEY_Sys_Req:
		if (!dry_run)
			ipc_run_hotkey(mod_shift ? "screenshot-region" : "screenshot", NULL);
		return true;
	default:
		break;
	}

	/* Ctrl+K command palette */
	if (mod_ctrl && !mod_alt && !mod_shift &&
	    (keysym == XKB_KEY_k || keysym == XKB_KEY_K || keycode == 45)) {
		st->want_dismiss = true;
		if (!dry_run) shell_spawn_palette(is_x11);
		return true;
	}

	if (!mod_alt || mod_ctrl)
		return false;

	/* Alt+1..0 (switch workspace) / Alt+Shift+1..0 (move focused window to workspace) */
	int ws_num = 0;
	if (keycode >= 10 && keycode <= 18)
		ws_num = (int)(keycode - 9);
	else if (keycode == 19)
		ws_num = 10;
	else if (keysym >= XKB_KEY_1 && keysym <= XKB_KEY_9)
		ws_num = (int)(keysym - XKB_KEY_1 + 1);
	else if (keysym == XKB_KEY_0)
		ws_num = 10;

	if (ws_num >= 1 && ws_num <= 10) {
		st->want_dismiss = true;
		if (!dry_run) {
			char cmd[32];
			snprintf(cmd, sizeof(cmd), "%s %d", mod_shift ? "move-ws" : "ws", ws_num);
			if (!ipc_wm_send_cmd(cmd, NULL, 0)) {
				char scmd[64];
				snprintf(scmd, sizeof(scmd), "curvewm-ctl %s %d",
				         mod_shift ? "move-ws" : "ws", ws_num);
				ipc_spawn_cmd(scmd);
			}
			st->wm.ws = mod_shift ? st->wm.ws : ws_num;
		}
		return true;
	}

	if (mod_shift) {
		if (keysym == XKB_KEY_e || keysym == XKB_KEY_E || keycode == 26) {
			st->want_dismiss = true;
			if (!dry_run) ipc_run_logout("logout");
			return true;
		}
		if (keysym == XKB_KEY_l || keysym == XKB_KEY_L || keycode == 46) {
			st->want_dismiss = true;
			if (!dry_run) ipc_run_hotkey("lock", NULL);
			return true;
		}
		if (keysym == XKB_KEY_f || keysym == XKB_KEY_F || keycode == 41) {
			st->want_dismiss = true;
			if (!dry_run) ipc_wm_send_cmd("fullscreen", NULL, 0);
			return true;
		}
		if (keysym == XKB_KEY_Return || keysym == XKB_KEY_KP_Enter ||
		    keycode == 36 || keycode == 104) {
			st->want_dismiss = true;
			if (!dry_run) ipc_wm_send_cmd("focus master", NULL, 0);
			return true;
		}
		if (keysym == XKB_KEY_ISO_Left_Tab || keysym == XKB_KEY_Tab || keycode == 23) {
			st->want_dismiss = true;
			if (!dry_run) ipc_wm_send_cmd("focus prev", NULL, 0);
			return true;
		}
		return false;
	}

	switch (keysym) {
	case XKB_KEY_Return:
	case XKB_KEY_KP_Enter:
		st->want_dismiss = true;
		if (!dry_run) shell_spawn_terminal(is_x11);
		return true;
	case XKB_KEY_space:
	case XKB_KEY_d:
	case XKB_KEY_D:
		st->want_dismiss = true;
		if (!dry_run) shell_spawn_palette(is_x11);
		return true;
	case XKB_KEY_m:
	case XKB_KEY_M:
		if (st->active_view == VIEW_APP_MENU) {
			st->want_dismiss = true;
		} else if (!dry_run) {
			st->want_open_view = VIEW_APP_MENU;
		}
		return true;
	case XKB_KEY_s:
	case XKB_KEY_S:
		if (st->active_view == VIEW_QUICK_SETTINGS) {
			st->want_dismiss = true;
		} else if (!dry_run) {
			st->want_open_view = VIEW_QUICK_SETTINGS;
		}
		return true;
	case XKB_KEY_t:
	case XKB_KEY_T:
		st->want_dismiss = true;
		if (!dry_run) ipc_wm_send_cmd("layout cycle", NULL, 0);
		return true;
	case XKB_KEY_j:
	case XKB_KEY_J:
	case XKB_KEY_Tab:
	case XKB_KEY_ISO_Left_Tab:
		st->want_dismiss = true;
		if (!dry_run) ipc_wm_send_cmd("focus next", NULL, 0);
		return true;
	case XKB_KEY_k:
	case XKB_KEY_K:
		st->want_dismiss = true;
		if (!dry_run) ipc_wm_send_cmd("focus prev", NULL, 0);
		return true;
	case XKB_KEY_q:
	case XKB_KEY_Q:
		st->want_dismiss = true;
		if (!dry_run) ipc_wm_send_cmd("close", NULL, 0);
		return true;
	case XKB_KEY_f:
	case XKB_KEY_F:
		st->want_dismiss = true;
		if (!dry_run) ipc_wm_send_cmd("maximize", NULL, 0);
		return true;
	default:
		break;
	}
	return false;
}

bool shell_notify_outside_dismiss(shell_state_t *st)
{
	if (!st || st->active_view == VIEW_NONE)
		return false;
	uint64_t now = shell_now_ms();
	/* Ignore stale outside-click events arriving within 120ms of opening a view */
	if (st->view_opened_ms > 0 && now >= st->view_opened_ms &&
	    (now - st->view_opened_ms) < 120ULL) {
		return false;
	}
	st->last_outside_dismiss_view = st->active_view;
	st->last_outside_dismiss_ms = now;
	st->want_dismiss = true;
	return true;
}

void shell_handle_ipc_command(shell_state_t *st, const char *raw_cmd,
                              char *reply, size_t cap, bool *should_quit)
{
	char cmd[128];
	size_t n = 0;
	while (raw_cmd[n] && raw_cmd[n] != '\n' && raw_cmd[n] != '\r' && n + 1 < sizeof(cmd)) {
		cmd[n] = raw_cmd[n];
		n++;
	}
	cmd[n] = '\0';

	if (strcmp(cmd, "ping") == 0) {
		snprintf(reply, cap, "OK pong\n");
		return;
	}
	if (strcmp(cmd, "status") == 0) {
		const char *dstate = "collapsed";
		if (st->dock_mode == DOCK_MODE_OFF) dstate = "hidden";
		else if (st->dock_mode == DOCK_MODE_VERTICAL) dstate = "vertical";
		else if (st->dock_expanded) dstate = "expanded";
		snprintf(reply, cap, "OK view=%s dock=%s mode=%s hidden=%d pinned=%d entries=%d\n",
		         shell_view_to_name(st->active_view),
		         dstate,
		         dock_mode_name(st->dock_mode),
		         st->dock_hidden ? 1 : 0,
		         st->dock_pinned_count,
		         st->dock_entry_count);
		return;
	}
	if (strcmp(cmd, "search-status") == 0) {
		const char *q = (st->active_view == VIEW_WALLPAPER) ? st->wall_search : st->search;
		int cnt = (st->active_view == VIEW_WALLPAPER) ? st->wall_filtered_count : st->filtered_count;
		const char *top = "";
		if (st->active_view == VIEW_APP_MENU && st->filtered_count > 0 &&
		    st->app_selected >= 0 && st->app_selected < st->filtered_count) {
			top = st->apps.items[st->filtered[st->app_selected]].name;
		} else if (st->active_view == VIEW_WALLPAPER && st->wall_filtered_count > 0 &&
		           st->wall_selected >= 0 && st->wall_selected < st->wall_filtered_count) {
			top = st->wallpapers.items[st->wall_filtered[st->wall_selected]].title;
		}
		snprintf(reply, cap, "OK view=%s query=%s count=%d selected=%s\n",
		         shell_view_to_name(st->active_view), q, cnt, top);
		return;
	}
	if (strcmp(cmd, "hide") == 0) {
		st->want_dismiss = true;
		if (st->dock_expanded)
			dock_collapse(st, false);
		snprintf(reply, cap, "OK\n");
		return;
	}
	if (strcmp(cmd, "collapse-dock") == 0) {
		dock_collapse(st, false);
		snprintf(reply, cap, "OK collapsed\n");
		return;
	}
	if (strcmp(cmd, "expand-dock") == 0) {
		if (st->dock_mode == DOCK_MODE_OFF) {
			snprintf(reply, cap, "OK hidden\n");
			return;
		}
		if (st->dock_mode == DOCK_MODE_VERTICAL) {
			st->vdock.revealed = true;
			st->vdock.slide = 0.0f;
			ipc_wm_get_status(&st->wm);
			dock_refresh_windows(st);
			st->want_dock_redraw = true;
			snprintf(reply, cap, "OK vertical\n");
			return;
		}
		st->dock_expanded = true;
		st->dock_rearm_leave = false;
		dock_close_ctx_menu(st);
		ipc_wm_get_status(&st->wm);
		dock_refresh_windows(st);
		st->want_dock_redraw = true;
		snprintf(reply, cap, "OK expanded\n");
		return;
	}
	if (strcmp(cmd, "dock-reload") == 0) {
		desktop_apps_load(&st->apps);
		dock_reload_config(st);
		if (st->active_view == VIEW_APP_MENU || st->active_view == VIEW_QUICK_SETTINGS)
			st->want_redraw = true;
		snprintf(reply, cap, "OK mode=%s hidden=%d pinned=%d\n",
		         dock_mode_name(st->dock_mode),
		         st->dock_hidden ? 1 : 0, st->dock_pinned_count);
		return;
	}
	if (strncmp(cmd, "dock-mode ", 10) == 0) {
		const char *arg = cmd + 10;
		if (strcmp(arg, "cycle") == 0) {
			dock_cycle_mode(st);
		} else {
			dock_mode_t m = DOCK_MODE_CORNER;
			if (!dock_mode_parse(arg, &m)) {
				snprintf(reply, cap, "ERR invalid_mode\n");
				return;
			}
			dock_set_mode(st, m);
		}
		snprintf(reply, cap, "OK mode=%s hidden=%d\n",
		         dock_mode_name(st->dock_mode), st->dock_hidden ? 1 : 0);
		return;
	}
	if (strcmp(cmd, "dock-hide") == 0) {
		dock_set_hidden(st, true);
		snprintf(reply, cap, "OK mode=off hidden=1\n");
		return;
	}
	if (strcmp(cmd, "dock-show") == 0) {
		dock_set_hidden(st, false);
		snprintf(reply, cap, "OK mode=%s hidden=0\n", dock_mode_name(st->dock_mode));
		return;
	}
	if (strcmp(cmd, "dock-toggle") == 0) {
		dock_set_hidden(st, !st->dock_hidden);
		snprintf(reply, cap, "OK mode=%s hidden=%d\n",
		         dock_mode_name(st->dock_mode), st->dock_hidden ? 1 : 0);
		return;
	}
	if (strncmp(cmd, "dock-pin ", 9) == 0) {
		char norm[64];
		if (!dock_normalize_app_id(&st->apps, cmd + 9, norm, sizeof(norm))) {
			snprintf(reply, cap, "ERR invalid_app\n");
			return;
		}
		if (dock_config_pin(&st->dock_cfg, norm)) {
			dock_config_save(&st->dock_cfg);
			dock_rebuild_entries(st);
			st->want_dock_redraw = true;
			if (st->active_view == VIEW_APP_MENU) st->want_redraw = true;
			snprintf(reply, cap, "OK pinned=%s count=%d\n", norm, st->dock_pinned_count);
		} else {
			snprintf(reply, cap, "OK unchanged count=%d\n", st->dock_pinned_count);
		}
		return;
	}
	if (strncmp(cmd, "dock-unpin ", 11) == 0) {
		char norm[64];
		if (!dock_normalize_app_id(&st->apps, cmd + 11, norm, sizeof(norm))) {
			snprintf(reply, cap, "ERR invalid_app\n");
			return;
		}
		if (dock_config_unpin(&st->dock_cfg, norm)) {
			dock_config_save(&st->dock_cfg);
			dock_rebuild_entries(st);
			st->want_dock_redraw = true;
			if (st->active_view == VIEW_APP_MENU) st->want_redraw = true;
			snprintf(reply, cap, "OK unpinned=%s count=%d\n", norm, st->dock_pinned_count);
		} else {
			snprintf(reply, cap, "OK not_pinned count=%d\n", st->dock_pinned_count);
		}
		return;
	}
	if (strncmp(cmd, "dock-scroll ", 12) == 0) {
		int delta = atoi(cmd + 12);
		dock_pointer_scroll(st, delta);
		snprintf(reply, cap, "OK scroll=%d count=%d\n",
		         st->dock_mode == DOCK_MODE_VERTICAL ? st->vdock.scroll_px : st->dock_scroll,
		         st->dock_entry_count);
		return;
	}
	if (strcmp(cmd, "dock-list") == 0) {
		int off = snprintf(reply, cap, "OK mode=%s hidden=%d pinned=",
		                   dock_mode_name(st->dock_mode), st->dock_hidden ? 1 : 0);
		for (int i = 0; i < st->dock_cfg.pinned_count && off > 0 && (size_t)off + 4 < cap; i++) {
			off += snprintf(reply + off, cap - (size_t)off, "%s%s",
			                i > 0 ? "," : "", st->dock_cfg.pinned[i]);
		}
		if (off > 0 && (size_t)off + 2 < cap)
			snprintf(reply + off, cap - (size_t)off, "\n");
		return;
	}
	if (strcmp(cmd, "quit") == 0) {
		if (should_quit) *should_quit = true;
		snprintf(reply, cap, "OK\n");
		return;
	}
	if (strcmp(cmd, "notif-reload") == 0) {
		/* history/DND changed on disk (CLI --notif-* or another process) */
		shell_notif_reload(st);
		if (st->active_view == VIEW_NOTIFICATIONS || st->active_view == VIEW_QUICK_SETTINGS)
			st->want_redraw = true;
		snprintf(reply, cap, "OK\n");
		return;
	}
	if (strcmp(cmd, "notif-status") == 0) {
		shell_notif_reload(st);
		snprintf(reply, cap, "OK unread=%d dnd=%d total=%d capture=%s\n",
		         st->notif.unread, st->notif.dnd ? 1 : 0, st->notif.count,
		         notifd_mode_name(st->notifd.mode));
		return;
	}

	const char *target = cmd;
	bool is_toggle = true;
	if (strncmp(cmd, "toggle ", 7) == 0) {
		target = cmd + 7;
		is_toggle = true;
	} else if (strncmp(cmd, "show ", 5) == 0) {
		target = cmd + 5;
		is_toggle = false;
	}

	/* Optional anchor after the view name: "toggle notifications 412" */
	char vname[64];
	int anchor_x = -1;
	{
		size_t vl = strcspn(target, " ");
		if (vl >= sizeof(vname)) vl = sizeof(vname) - 1;
		memcpy(vname, target, vl);
		vname[vl] = '\0';
		if (target[vl] == ' ') {
			char *end = NULL;
			long ax = strtol(target + vl + 1, &end, 10);
			if (end && end != target + vl + 1 && ax >= 0 && ax < 100000)
				anchor_x = (int)ax;
		}
		target = vname;
	}

	shell_view_t v = shell_parse_view_name(target);
	if (v == VIEW_NONE) {
		snprintf(reply, cap, "ERR unknown command\n");
		return;
	}
	if (v == VIEW_NOTIFICATIONS)
		st->notif_anchor_x = anchor_x;

	if (is_toggle && st->active_view == v) {
		st->want_dismiss = true;
	} else if (is_toggle && st->active_view == VIEW_NONE) {
		/* Debounce ~140ms: if clicking a top-bar pill just dismissed this exact view
		 * via outside-click, do NOT immediately re-open it on the racing IPC toggle. */
		uint64_t now = shell_now_ms();
		if (v == st->last_outside_dismiss_view &&
		    st->last_outside_dismiss_ms > 0 &&
		    now >= st->last_outside_dismiss_ms &&
		    (now - st->last_outside_dismiss_ms) < 140ULL) {
			st->last_outside_dismiss_view = VIEW_NONE;
			st->last_outside_dismiss_ms = 0;
			snprintf(reply, cap, "OK none\n");
			return;
		}
		shell_state_open_view(st, v);
	} else {
		shell_state_open_view(st, v);
	}
	snprintf(reply, cap, "OK %s\n", shell_view_to_name(st->active_view));
}

static void refilter_apps(shell_state_t *st)
{
	st->filtered_count = desktop_apps_filter(&st->apps, st->search,
	                                         st->filtered, MAX_DESKTOP_APPS);
	if (st->app_selected >= st->filtered_count)
		st->app_selected = st->filtered_count > 0 ? st->filtered_count - 1 : 0;
	if (st->app_selected < 0) st->app_selected = 0;
	int max_rows = (st->filtered_count + 1) / 2;
	if (st->app_scroll > max_rows - 4) st->app_scroll = max_rows - 4;
	if (st->app_scroll < 0) st->app_scroll = 0;
}

static void refilter_wallpapers(shell_state_t *st)
{
	st->wall_filtered_count = wallpaper_list_filter(&st->wallpapers, st->wall_search,
	                                                st->wall_filtered, MAX_WALLPAPERS);
	if (st->wall_selected >= st->wall_filtered_count)
		st->wall_selected = st->wall_filtered_count > 0 ? st->wall_filtered_count - 1 : 0;
	if (st->wall_selected < 0) st->wall_selected = 0;
	int max_rows = (st->wall_filtered_count + 1) / 2;
	if (st->wall_scroll > max_rows - 3) st->wall_scroll = max_rows - 3;
	if (st->wall_scroll < 0) st->wall_scroll = 0;
}

void shell_state_init(shell_state_t *st)
{
	memset(st, 0, sizeof(*st));
	st->dock_hover_idx = -1;
	st->dock_ctx_item_idx = -1;
	st->dock_ctx_hover = -1;
	st->vdock.hover_idx = -1;
	st->vdock.pressed_idx = -1;
	st->vdock.revealed = true;
	st->hover_x = -1;
	st->hover_y = -1;
	st->hover_id = -1;
	st->qs_focus = -1;
	st->notif_anchor_x = -1;
	notif_store_init(&st->notif);
	cal_set_today(st);
	desktop_apps_load(&st->apps);
	refilter_apps(st);
	ipc_wm_get_status(&st->wm);
	ipc_wm_list_windows(&st->wm_wins);
	dock_reload_config(st);
	st->want_dock_redraw = false;
	ipc_quick_state_refresh(&st->qs, &st->wm);
	shell_notif_reload(st);
	snprintf(st->qs.dnd_sub, sizeof(st->qs.dnd_sub), "%s",
	         st->qs.dnd_on ? "Silenced" : "Alerts on");
	ipc_get_current_wallpaper(&st->wm, st->active_wallpaper, sizeof(st->active_wallpaper));
}

void shell_state_fini(shell_state_t *st)
{
	if (!st) return;
	shell_notif_stop(st);
	wallpaper_list_free(&st->wallpapers);
	dock_icon_cache_clear();
}

static void sync_qs_audio_and_dnd(shell_state_t *st)
{
	audio_refresh(&st->audio);
	int def_out = audio_default_index(&st->audio, AUDIO_OUTPUT);
	if (def_out >= 0) {
		int v = st->audio.sinks[def_out].vol_pct;
		if (v < 0) v = 0;
		if (v > 100) v = 100;
		st->qs.vol_pct = v;
		st->qs.vol_muted = st->audio.sinks[def_out].muted;
	}
	/* Read persisted DND state if present, else fall back to makoctl */
	notif_paths_t np;
	notif_paths_get(&np);
	if (access(np.state, R_OK) == 0) {
		shell_notif_reload(st);
		st->qs.dnd_on = st->notif.dnd;
	} else {
		st->notif.dnd = st->qs.dnd_on;
	}
	snprintf(st->qs.dnd_sub, sizeof(st->qs.dnd_sub), "%s",
	         st->qs.dnd_on ? "Silenced" : "Alerts on");
}

void shell_state_refresh(shell_state_t *st)
{
	ipc_wm_get_status(&st->wm);
	if (st->active_view == VIEW_QUICK_SETTINGS) {
		ipc_quick_state_refresh(&st->qs, &st->wm);
		sync_qs_audio_and_dnd(st);
	} else if (st->active_view == VIEW_NOTIFICATIONS) {
		shell_notif_reload(st);
	}
	ipc_get_current_wallpaper(&st->wm, st->active_wallpaper, sizeof(st->active_wallpaper));
}

void shell_state_open_view(shell_state_t *st, shell_view_t view)
{
	st->active_view = view;
	st->want_dismiss = false;
	st->want_redraw = true;
	st->hover_x = -1;
	st->hover_y = -1;
	st->hover_id = -1;
	st->dragging_vol = false;
	st->dragging_bright = false;
	st->dragging_mic = false;
	st->view_opened_ms = shell_now_ms();

	ipc_wm_get_status(&st->wm);
	ipc_get_current_wallpaper(&st->wm, st->active_wallpaper, sizeof(st->active_wallpaper));

	if (view == VIEW_APP_MENU) {
		st->search[0] = '\0';
		st->app_scroll = 0;
		st->app_selected = 0;
		desktop_apps_load(&st->apps);
		refilter_apps(st);
		if (!st->qs.kernel_rel[0]) {
			struct utsname uts;
			if (uname(&uts) == 0) {
				snprintf(st->qs.kernel_rel, sizeof(st->qs.kernel_rel),
				         "%s %s", uts.sysname, uts.release);
			} else {
				snprintf(st->qs.kernel_rel, sizeof(st->qs.kernel_rel),
				         "Linux curve");
			}
		}
	} else if (view == VIEW_WINDOW_MENU) {
		st->win_selected = 0;
	} else if (view == VIEW_CALENDAR) {
		cal_set_today(st);
	} else if (view == VIEW_QUICK_SETTINGS) {
		st->qs_expand = QS_EXPAND_NONE;
		st->qs_scroll = 0;
		st->qs_focus = -1;
		ipc_quick_state_refresh(&st->qs, &st->wm);
		sync_qs_audio_and_dnd(st);
	} else if (view == VIEW_NOTIFICATIONS) {
		shell_notif_on_open(st);
	} else if (view == VIEW_WALLPAPER) {
		st->wall_search[0] = '\0';
		st->wall_scroll = 0;
		st->wall_selected = 0;
		wallpaper_list_load(&st->wallpapers);
		refilter_wallpapers(st);
		/* Pre-select current active wallpaper if visible */
		for (int i = 0; i < st->wall_filtered_count; i++) {
			const wallpaper_item_t *it = &st->wallpapers.items[st->wall_filtered[i]];
			if (wallpaper_item_is_active(it, st->active_wallpaper)) {
				st->wall_selected = i;
				int row = i / 2;
				if (row >= 3) st->wall_scroll = row - 2;
				break;
			}
		}
	}
}

const curve_theme_t *shell_state_theme(const shell_state_t *st)
{
	bool light = st->theme_override ? st->theme_override_light : st->wm.theme_light;
	return curve_theme_get(light);
}

/* ---------- Popover Card Geometry (Zero Shadow Margins) ---------- */

#define APP_MENU_W     340
#define APP_MENU_H     348
#define WIN_MENU_W     184
#define WIN_MENU_H     214
#define CAL_MENU_W     288
#define CAL_MENU_H     316
#define QS_MENU_W      300
#define QS_MENU_H      402
#define WALL_MENU_W    356
#define WALL_MENU_H    404

/* Quick Settings slider, wallpaper & 3-mode dock cycle tile constants */
#define SLIDER_X       42
#define SLIDER_W      208
#define QS_WALL_Y     248
#define QS_WALL_H      36
#define QS_DOCK_Y     292
#define QS_DOCK_H      52
#define QS_DIV_Y      352
#define VOL_ROW_Y     360
#define MIC_ROW_Y     410

static int qs_bright_row_y(const shell_state_t *st)
{
	return audio_has_mic(&st->audio) ? 460 : 410;
}

static int qs_audio_y(const shell_state_t *st)
{
	return qs_bright_row_y(st) + 52;
}

static int qs_content_height(const shell_state_t *st)
{
	int base = qs_bright_row_y(st) + 52;
	int ah = qs_audio_height(st);
	return ah > 0 ? base + ah + 10 : base;
}

void view_card_rect(shell_state_t *st, int out_w, int out_h,
                    int *x, int *y, int *w, int *h)
{
	int bar_h = st->wm.bar_height > 0 ? st->wm.bar_height : 38;
	int top_y = bar_h + 8;
	int max_h = out_h > 0 ? out_h - top_y - 8 : 100000;
	if (max_h < 180) max_h = 180;
	int cw = 300, ch = 300, cx = 10;

	switch (st->active_view) {
	case VIEW_APP_MENU:
		cw = APP_MENU_W;
		ch = APP_MENU_H;
		cx = 10;
		break;
	case VIEW_WINDOW_MENU:
		cw = WIN_MENU_W;
		ch = WIN_MENU_H;
		cx = 216;
		break;
	case VIEW_CALENDAR:
		cw = CAL_MENU_W;
		ch = CAL_MENU_H;
		cx = (out_w - cw) / 2;
		break;
	case VIEW_QUICK_SETTINGS: {
		int content_h = qs_content_height(st);
		cw = QS_MENU_W;
		ch = content_h > max_h ? max_h : content_h;
		cx = out_w - cw - 10;
		int max_scroll = content_h - ch;
		if (max_scroll < 0) max_scroll = 0;
		if (st->qs_scroll > max_scroll) st->qs_scroll = max_scroll;
		if (st->qs_scroll < 0) st->qs_scroll = 0;
		break;
	}
	case VIEW_WALLPAPER:
		cw = WALL_MENU_W;
		ch = WALL_MENU_H;
		cx = (out_w - cw) / 2;
		break;
	case VIEW_NOTIFICATIONS:
		cw = NOTIF_MENU_W;
		ch = notif_card_height(st, out_h);
		cx = st->notif_anchor_x >= 0 ? st->notif_anchor_x : 216;
		break;
	default:
		cw = 0;
		ch = 0;
		cx = 0;
		break;
	}

	if (cx < 8) cx = 8;
	if (out_w > 0 && cx + cw > out_w - 8) cx = out_w - cw - 8;
	if (cx < 8) cx = 8;
	if (out_h > 0 && top_y + ch > out_h - 8) top_y = out_h - ch - 8;
	if (top_y < 4) top_y = 4;

	st->view_h = ch;
	if (x) *x = cx;
	if (y) *y = top_y;
	if (w) *w = cw;
	if (h) *h = ch;
}

static bool pt_in(int px, int py, int x, int y, int w, int h)
{
	return px >= x && px < x + w && py >= y && py < y + h;
}

static int win_row_y(int idx)
{
	if (idx < 4) return 34 + idx * 32;
	return 172;
}

/* ---------- Discrete Hover ID Hit-Testing (Zero Redraw on Inert Motion) ---------- */

int view_compute_hover_id(const shell_state_t *st, int rx, int ry)
{
	if (!st || rx < 0 || ry < 0)
		return -1;

	switch (st->active_view) {
	case VIEW_APP_MENU: {
		int gx = 12, gy = 56, col_gap = 8, row_gap = 8;
		int card_w = (APP_MENU_W - 24 - col_gap) / 2;
		int card_h = 52;
		int start_idx = st->app_scroll * 2;
		for (int slot = 0; slot < 8; slot++) {
			if (start_idx + slot >= st->filtered_count) break;
			int cx = gx + (slot % 2) * (card_w + col_gap);
			int cy = gy + (slot / 2) * (card_h + row_gap);
			int pin_x = cx + card_w - 25;
			int pin_y = cy + 5;
			if (pt_in(rx, ry, pin_x, pin_y, 21, 21))
				return 300 + slot;
			if (pt_in(rx, ry, cx, cy, card_w, card_h))
				return 100 + slot;
		}
		int fy = APP_MENU_H - 44;
		int cmd_w = 94, wall_w = 88, bh = 26;
		int cmd_x = APP_MENU_W - 12 - cmd_w;
		int wall_x = cmd_x - 6 - wall_w;
		int by = fy + 9;
		if (pt_in(rx, ry, wall_x, by, wall_w, bh)) return 201;
		if (pt_in(rx, ry, cmd_x, by, cmd_w, bh)) return 202;
		return -1;
	}
	case VIEW_WINDOW_MENU: {
		for (int i = 0; i < 5; i++) {
			if (pt_in(rx, ry, 8, win_row_y(i), WIN_MENU_W - 16, 30))
				return 100 + i;
		}
		return -1;
	}
	case VIEW_CALENDAR: {
		if (pt_in(rx, ry, 168, 12, 24, 24)) return 201;
		if (pt_in(rx, ry, 196, 12, 50, 24)) return 202;
		if (pt_in(rx, ry, 250, 12, 24, 24)) return 203;
		int gx = 14, grid_y = 72, cw = 36, ch = 30, gap = 2;
		for (int cell = 0; cell < 42; cell++) {
			int cx = gx + (cell % 7) * (cw + gap);
			int cy = grid_y + (cell / 7) * (ch + gap);
			if (pt_in(rx, ry, cx, cy, cw, ch))
				return 100 + cell;
		}
		return -1;
	}
	case VIEW_QUICK_SETTINGS: {
		int cy = ry + st->qs_scroll;
		int ux = 12, uy = 12, uw = QS_MENU_W - 24;
		for (int i = 0; i < 5; i++) {
			int bx = ux + uw - 8 - (5 - i) * 29 + 2;
			int by = uy + 8;
			if (pt_in(rx, cy, bx, by, 26, 26))
				return 300 + i;
		}
		int gx = 12, gy = 66, tw = 134, th = 52, gap = 8;
		for (int i = 0; i < 6; i++) {
			int tx = gx + (i % 2) * (tw + gap);
			int ty = gy + (i / 2) * (th + gap);
			if (pt_in(rx, cy, tx, ty, tw, th))
				return 100 + i;
		}
		if (pt_in(rx, cy, 12, QS_WALL_Y, QS_MENU_W - 24, QS_WALL_H))
			return 250;
		if (pt_in(rx, cy, 12, QS_DOCK_Y, QS_MENU_W - 24, QS_DOCK_H))
			return 251;
		if (pt_in(rx, cy, 12, VOL_ROW_Y + 18, 24, 24))
			return 401;
		if (audio_has_mic(&st->audio) && pt_in(rx, cy, 12, MIC_ROW_Y + 18, 24, 24))
			return 403;
		if (pt_in(rx, cy, 12, qs_bright_row_y(st) + 18, 24, 24))
			return 402;
		return qs_audio_hit(st, rx, cy, qs_audio_y(st), QS_MENU_W);
	}
	case VIEW_NOTIFICATIONS:
		return notif_hover_id(st, rx, ry, st->view_h);
	case VIEW_WALLPAPER: {
		/* Refresh button in search header */
		if (pt_in(rx, ry, WALL_MENU_W - 12 - 34, 12, 34, 34))
			return 201;
		int gx = 12, gy = 56, col_gap = 10, row_gap = 8;
		int card_w = (WALL_MENU_W - 24 - col_gap) / 2; /* 161px */
		int card_h = 96;
		int start_idx = st->wall_scroll * 2;
		for (int slot = 0; slot < 6; slot++) {
			if (start_idx + slot >= st->wall_filtered_count) break;
			int cx = gx + (slot % 2) * (card_w + col_gap);
			int cy = gy + (slot / 2) * (card_h + row_gap);
			if (pt_in(rx, ry, cx, cy, card_w, card_h))
				return 100 + slot;
		}
		return -1;
	}
	default:
		return -1;
	}
}

/* ---------- 1. App Menu Popover (340 x 348, Zero Shadow) ---------- */

static void render_app_menu(const shell_state_t *st, ui_surface_t *s,
                            const ui_fonts_t *f, int ox, int oy)
{
	const curve_theme_t *t = shell_state_theme(st);

	/* Crisp rounded panel + 1px border, zero drop shadow */
	ui_fill_round_rect(s, (float)ox, (float)oy, APP_MENU_W, APP_MENU_H, 12.0f, t->bg_popover);
	ui_stroke_round_rect(s, (float)ox, (float)oy, APP_MENU_W, APP_MENU_H, 12.0f, 1.0f, t->border);

	/* Search input well */
	int sx = ox + 12, sy = oy + 12, sw = APP_MENU_W - 24, sh = 34;
	ui_fill_round_rect(s, (float)sx, (float)sy, (float)sw, (float)sh, 8.0f, t->bg_input);
	ui_stroke_round_rect(s, (float)sx, (float)sy, (float)sw, (float)sh, 8.0f, 1.0f,
	                     st->search[0] ? t->accent_border : t->border);
	ui_draw_glyph_centered(s, f->icon, (float)(sx + 17), (float)(sy + sh / 2),
	                       t->text_muted, PB_SEARCH);

	int text_y = sy + sh / 2 + (f->sans->ascent - f->sans->descent) / 2;
	if (st->search[0]) {
		int tw = ui_draw_text_ellipsize(s, f->sans, sx + 32, text_y, sw - 44,
		                                t->text_primary, st->search);
		ui_fill_rect(s, sx + 33 + tw, sy + 9, 2, 16, t->accent);
	} else {
		ui_draw_text(s, f->sans, sx + 32, text_y, t->text_muted, "Filter apps...");
		ui_fill_rect(s, sx + 31, sy + 9, 2, 16, t->accent);
	}

	/* 2-column grid of rounded 52px app cards (4 rows visible) */
	int gx = ox + 12, gy = oy + 56;
	int col_gap = 8, row_gap = 8;
	int card_w = (APP_MENU_W - 24 - col_gap) / 2; /* 154px */
	int card_h = 52;

	if (st->filtered_count == 0) {
		const char *msg = "No matching applications";
		int mw = ui_measure_text(f->sans, msg);
		ui_draw_text(s, f->sans, ox + (APP_MENU_W - mw) / 2, gy + 90,
		             t->text_muted, msg);
	} else {
		int start_idx = st->app_scroll * 2;
		for (int slot = 0; slot < 8; slot++) {
			int fi = start_idx + slot;
			if (fi >= st->filtered_count) break;
			const desktop_app_t *app = &st->apps.items[st->filtered[fi]];
			int col = slot % 2;
			int row = slot / 2;
			int cx = gx + col * (card_w + col_gap);
			int cy = gy + row * (card_h + row_gap);
			bool hovered = (st->hover_id == 100 + slot);
			bool pin_hov = (st->hover_id == 300 + slot);
			bool selected = (fi == st->app_selected);
			bool pinned = dock_config_is_pinned(&st->dock_cfg, app->id);

			uint32_t bg = (hovered || pin_hov || selected) ? t->bg_surface_hover : t->bg_surface;
			uint32_t bd = selected ? t->accent_border : t->border;
			ui_fill_round_rect(s, (float)cx, (float)cy, (float)card_w, (float)card_h, 9.0f, bg);
			ui_stroke_round_rect(s, (float)cx, (float)cy, (float)card_w, (float)card_h, 9.0f, 1.0f, bd);

			/* Pebble icon badge */
			int bx = cx + 9, by = cy + 10, bs = 32;
			ui_fill_round_rect(s, (float)bx, (float)by, (float)bs, (float)bs, 7.0f,
			                   selected ? t->accent_soft : t->bg_input);
			ui_draw_glyph_centered(s, f->icon, (float)(bx + bs / 2), (float)(by + bs / 2),
			                       selected ? t->accent : t->text_primary, app->glyph);

			/* Pin / Unpin toggle button in top-right of card */
			int pin_x = cx + card_w - 25, pin_y = cy + 5, pin_s = 21;
			if (pinned || pin_hov) {
				ui_fill_round_rect(s, (float)pin_x, (float)pin_y, (float)pin_s, (float)pin_s, 6.0f,
				                   pinned ? t->accent_soft : t->bg_input);
			}
			if (pin_hov) {
				ui_stroke_round_rect(s, (float)pin_x, (float)pin_y, (float)pin_s, (float)pin_s,
				                     6.0f, 1.0f, pinned ? t->accent_border : t->border);
			}
			uint32_t pin_fg = pinned ? t->accent : (pin_hov ? t->text_primary : t->text_muted);
			ui_draw_glyph_centered(s, f->icon,
			                       (float)pin_x + (float)pin_s * 0.5f,
			                       (float)pin_y + (float)pin_s * 0.5f,
			                       pin_fg, PB_WIN_PIN);

			/* Name + subtitle (leave room for pin icon on top row) */
			int tx = bx + bs + 8;
			int max_title_w = pin_x - tx - 3;
			int max_sub_w = cx + card_w - tx - 7;
			ui_draw_text_ellipsize(s, f->sans_bold, tx, cy + 23, max_title_w,
			                       t->text_primary, app->name);
			ui_draw_text_ellipsize(s, f->sans_sm, tx, cy + 39, max_sub_w,
			                       t->text_secondary, app->comment);
		}
	}

	/* Footer divider + uname -r + "Wallpapers" + "Commands" buttons */
	int fy = oy + APP_MENU_H - 44;
	ui_fill_rect(s, ox + 12, fy, APP_MENU_W - 24, 1, t->border);

	int cmd_w = 94, wall_w = 88, bh = 26;
	int cmd_x = ox + APP_MENU_W - 12 - cmd_w;
	int wall_x = cmd_x - 6 - wall_w;
	int by = fy + 9;

	int ftext_y = fy + 27;
	ui_draw_text_ellipsize(s, f->mono, ox + 14, ftext_y, wall_x - (ox + 20),
	                       t->text_muted, st->qs.kernel_rel);

	bool wall_hov = (st->hover_id == 201);
	ui_fill_round_rect(s, (float)wall_x, (float)by, (float)wall_w, (float)bh, 7.0f,
	                   wall_hov ? t->accent : t->bg_surface);
	ui_stroke_round_rect(s, (float)wall_x, (float)by, (float)wall_w, (float)bh, 7.0f, 1.0f,
	                     wall_hov ? t->accent : t->border);
	ui_draw_glyph_centered(s, f->icon, (float)(wall_x + 14), (float)(by + bh / 2),
	                       wall_hov ? t->on_accent : t->text_primary, PB_APP_IMAGE);
	ui_draw_text(s, f->sans_sm, wall_x + 25, by + 17,
	             wall_hov ? t->on_accent : t->text_primary, "Wallpaper");

	bool btn_hov = (st->hover_id == 202);
	ui_fill_round_rect(s, (float)cmd_x, (float)by, (float)cmd_w, (float)bh, 7.0f,
	                   btn_hov ? t->accent : t->bg_surface);
	ui_stroke_round_rect(s, (float)cmd_x, (float)by, (float)cmd_w, (float)bh, 7.0f, 1.0f,
	                     btn_hov ? t->accent : t->border);
	const char *lbl = "All Commands";
	int lw = ui_measure_text(f->sans_sm, lbl);
	ui_draw_text(s, f->sans_sm, cmd_x + (cmd_w - lw) / 2, by + 17,
	             btn_hov ? t->on_accent : t->text_primary, lbl);
}

static void app_menu_toggle_pin(shell_state_t *st, const desktop_app_t *app)
{
	if (!st || !app || !app->id[0]) return;
	bool now_pinned = false;
	if (dock_config_toggle_pin(&st->dock_cfg, app->id, &now_pinned)) {
		dock_config_save(&st->dock_cfg);
		dock_rebuild_entries(st);
		st->want_redraw = true;
		st->want_dock_redraw = true;
	}
}

static void click_app_menu(shell_state_t *st, int rx, int ry, uint32_t button)
{
	if (button != BTN_CODE_LEFT && button != BTN_CODE_RIGHT) return;

	int gx = 12, gy = 56, col_gap = 8, row_gap = 8;
	int card_w = (APP_MENU_W - 24 - col_gap) / 2;
	int card_h = 52;
	int start_idx = st->app_scroll * 2;
	for (int slot = 0; slot < 8; slot++) {
		int fi = start_idx + slot;
		if (fi >= st->filtered_count) break;
		int cx = gx + (slot % 2) * (card_w + col_gap);
		int cy = gy + (slot / 2) * (card_h + row_gap);
		if (pt_in(rx, ry, cx, cy, card_w, card_h)) {
			const desktop_app_t *app = &st->apps.items[st->filtered[fi]];
			int pin_x = cx + card_w - 25;
			int pin_y = cy + 5;
			if (button == BTN_CODE_RIGHT || pt_in(rx, ry, pin_x, pin_y, 21, 21)) {
				app_menu_toggle_pin(st, app);
				return;
			}
			if (strcmp(app->id, "curve-wallpaper") == 0) {
				st->want_open_view = VIEW_WALLPAPER;
				return;
			}
			if (strcmp(app->id, "settings") == 0) {
				st->want_open_view = VIEW_QUICK_SETTINGS;
				return;
			}
			ipc_spawn_cmd(app->exec_cmd);
			st->want_dismiss = true;
			return;
		}
	}

	if (button != BTN_CODE_LEFT) return;

	int fy = APP_MENU_H - 44;
	int cmd_w = 94, wall_w = 88, bh = 26;
	int cmd_x = APP_MENU_W - 12 - cmd_w;
	int wall_x = cmd_x - 6 - wall_w;
	int by = fy + 9;
	if (pt_in(rx, ry, wall_x, by, wall_w, bh)) {
		st->want_open_view = VIEW_WALLPAPER;
		return;
	}
	if (pt_in(rx, ry, cmd_x, by, cmd_w, bh)) {
		ipc_spawn_cmd("curve-palette");
		st->want_dismiss = true;
	}
}

/* ---------- 2. Window Actions Dropdown (184 x 214, Zero Shadow) ---------- */

typedef struct win_action_row {
	const char *label;
	const char *hint;
	uint32_t glyph;
	bool danger;
} win_action_row_t;

static void get_win_rows(const shell_state_t *st, win_action_row_t rows[5])
{
	rows[0] = (win_action_row_t){
		st->wm.focused_maximized ? "Restore" : "Maximize",
		"Alt+F",
		st->wm.focused_maximized ? PB_WIN_RESTORE : PB_WIN_MAXIMIZE,
		false
	};
	rows[1] = (win_action_row_t){ "Minimize", "", PB_WIN_MINIMIZE, false };
	rows[2] = (win_action_row_t){ "Full Screen", "Alt+S+F", PB_WIN_FULLSCREEN, false };
	rows[3] = (win_action_row_t){ "Float / Resize", "", PB_WIN_FLOATING, false };
	rows[4] = (win_action_row_t){ "Close", "Alt+Q", PB_WIN_CLOSE, true };
}

static void exec_win_action(shell_state_t *st, int idx)
{
	switch (idx) {
	case 0: ipc_wm_send_cmd("maximize toggle", NULL, 0); break;
	case 1: ipc_wm_send_cmd("minimize toggle", NULL, 0); break;
	case 2: ipc_wm_send_cmd("fullscreen toggle", NULL, 0); break;
	case 3: ipc_wm_send_cmd("float-resize", NULL, 0); break;
	case 4: ipc_wm_send_cmd("close", NULL, 0); break;
	default: break;
	}
	st->want_dismiss = true;
}

static void render_window_menu(const shell_state_t *st, ui_surface_t *s,
                               const ui_fonts_t *f, int ox, int oy)
{
	const curve_theme_t *t = shell_state_theme(st);
	ui_fill_round_rect(s, (float)ox, (float)oy, WIN_MENU_W, WIN_MENU_H, 12.0f, t->bg_popover);
	ui_stroke_round_rect(s, (float)ox, (float)oy, WIN_MENU_W, WIN_MENU_H, 12.0f, 1.0f, t->border);

	/* Focused app header */
	const char *app_name = st->wm.focused_app[0] ? st->wm.focused_app : "Desktop";
	ui_draw_text_ellipsize(s, f->sans_sm, ox + 14, oy + 21, WIN_MENU_W - 28,
	                       t->text_muted, app_name);
	ui_fill_rect(s, ox + 10, oy + 28, WIN_MENU_W - 20, 1, t->border);

	win_action_row_t rows[5];
	get_win_rows(st, rows);

	for (int i = 0; i < 5; i++) {
		if (i == 4) {
			ui_fill_rect(s, ox + 10, oy + 166, WIN_MENU_W - 20, 1, t->border);
		}
		int ry = oy + win_row_y(i);
		int rx = ox + 8;
		int rw = WIN_MENU_W - 16;
		int rh = 30;
		bool hovered = (st->hover_id == 100 + i);
		bool active = hovered || (st->hover_id < 0 && st->win_selected == i);

		if (active) {
			uint32_t bg = rows[i].danger ? t->accent : t->bg_surface_hover;
			ui_fill_round_rect(s, (float)rx, (float)ry, (float)rw, (float)rh, 7.0f, bg);
		}

		uint32_t fg = (active && rows[i].danger) ? t->on_accent :
		              (rows[i].danger ? t->accent : t->text_primary);
		uint32_t hfg = (active && rows[i].danger) ? t->on_accent : t->text_muted;

		ui_draw_glyph_centered(s, f->icon, (float)(rx + 15), (float)(ry + rh / 2), fg, rows[i].glyph);
		int ty = ry + rh / 2 + (f->sans->ascent - f->sans->descent) / 2;
		ui_draw_text(s, f->sans, rx + 29, ty, fg, rows[i].label);

		if (rows[i].hint[0]) {
			int hw = ui_measure_text(f->mono, rows[i].hint);
			ui_draw_text(s, f->mono, rx + rw - hw - 8, ty, hfg, rows[i].hint);
		}
	}
}

static void click_window_menu(shell_state_t *st, int rx, int ry, uint32_t button)
{
	if (button != BTN_CODE_LEFT) return;
	for (int i = 0; i < 5; i++) {
		if (pt_in(rx, ry, 8, win_row_y(i), WIN_MENU_W - 16, 30)) {
			exec_win_action(st, i);
			return;
		}
	}
}

/* ---------- 3. Calendar Popover (288 x 316, Zero Shadow) ---------- */

static const char *MONTH_NAMES[12] = {
	"January", "February", "March", "April", "May", "June",
	"July", "August", "September", "October", "November", "December"
};
static const char *MONTH_SHORT[12] = {
	"Jan", "Feb", "Mar", "Apr", "May", "Jun",
	"Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
};
static const char *DAY_SHORT[7] = { "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun" };
static const char *DAY_HDR[7]   = { "Mo", "Tu", "We", "Th", "Fr", "Sa", "Su" };

static void cal_prev_month(shell_state_t *st)
{
	st->cal_month--;
	if (st->cal_month < 1) {
		st->cal_month = 12;
		st->cal_year--;
	}
	st->want_redraw = true;
}

static void cal_next_month(shell_state_t *st)
{
	st->cal_month++;
	if (st->cal_month > 12) {
		st->cal_month = 1;
		st->cal_year++;
	}
	st->want_redraw = true;
}

static void render_calendar(const shell_state_t *st, ui_surface_t *s,
                            const ui_fonts_t *f, int ox, int oy)
{
	const curve_theme_t *t = shell_state_theme(st);
	ui_fill_round_rect(s, (float)ox, (float)oy, CAL_MENU_W, CAL_MENU_H, 12.0f, t->bg_popover);
	ui_stroke_round_rect(s, (float)ox, (float)oy, CAL_MENU_W, CAL_MENU_H, 12.0f, 1.0f, t->border);

	/* Header: Month Year + Prev / Today / Next */
	char hdr[64];
	snprintf(hdr, sizeof(hdr), "%s %d", MONTH_NAMES[st->cal_month - 1], st->cal_year);
	ui_draw_text(s, f->sans_bold, ox + 14, oy + 29, t->text_primary, hdr);

	int btn_y = oy + 12;
	int prev_x = ox + 168, prev_w = 24;
	int tod_x  = ox + 196, tod_w  = 50;
	int next_x = ox + 250, next_w = 24;
	int btn_h  = 24;

	bool h_prev = (st->hover_id == 201);
	bool h_tod  = (st->hover_id == 202);
	bool h_next = (st->hover_id == 203);

	ui_fill_round_rect(s, (float)prev_x, (float)btn_y, (float)prev_w, (float)btn_h, 6.0f,
	                   h_prev ? t->bg_surface_hover : t->bg_surface);
	ui_stroke_round_rect(s, (float)prev_x, (float)btn_y, (float)prev_w, (float)btn_h, 6.0f, 1.0f, t->border);
	ui_draw_glyph_centered(s, f->icon, (float)(prev_x + prev_w / 2), (float)(btn_y + btn_h / 2),
	                       t->text_primary, PB_CHEVRON_LEFT);

	ui_fill_round_rect(s, (float)tod_x, (float)btn_y, (float)tod_w, (float)btn_h, 6.0f,
	                   h_tod ? t->accent : t->bg_surface);
	ui_stroke_round_rect(s, (float)tod_x, (float)btn_y, (float)tod_w, (float)btn_h, 6.0f, 1.0f,
	                     h_tod ? t->accent : t->border);
	int tw = ui_measure_text(f->sans_sm, "Today");
	ui_draw_text(s, f->sans_sm, tod_x + (tod_w - tw) / 2, btn_y + 16,
	             h_tod ? t->on_accent : t->text_primary, "Today");

	ui_fill_round_rect(s, (float)next_x, (float)btn_y, (float)next_w, (float)btn_h, 6.0f,
	                   h_next ? t->bg_surface_hover : t->bg_surface);
	ui_stroke_round_rect(s, (float)next_x, (float)btn_y, (float)next_w, (float)btn_h, 6.0f, 1.0f, t->border);
	ui_draw_glyph_centered(s, f->icon, (float)(next_x + next_w / 2), (float)(btn_y + btn_h / 2),
	                       t->text_primary, PB_CHEVRON_RIGHT);

	/* Weekday headers (Mon..Sun) */
	int gx = ox + 14, gy = oy + 52;
	int cw = 36, ch = 30, gap = 2;
	for (int col = 0; col < 7; col++) {
		int cx = gx + col * (cw + gap);
		int dw = ui_measure_text(f->sans_sm, DAY_HDR[col]);
		ui_draw_text(s, f->sans_sm, cx + (cw - dw) / 2, gy + 12,
		             t->text_muted, DAY_HDR[col]);
	}

	/* 6x7 day grid */
	int first = cal_first_weekday_mon(st->cal_year, st->cal_month);
	int dim = cal_days_in_month(st->cal_year, st->cal_month);
	int pm = st->cal_month - 1, py = st->cal_year;
	if (pm < 1) { pm = 12; py--; }
	int prev_dim = cal_days_in_month(py, pm);
	int nm = st->cal_month + 1, ny = st->cal_year;
	if (nm > 12) { nm = 1; ny++; }

	int grid_y = gy + 20;
	for (int cell = 0; cell < 42; cell++) {
		int col = cell % 7;
		int row = cell / 7;
		int cx = gx + col * (cw + gap);
		int cy = grid_y + row * (ch + gap);

		int y, m, d;
		bool cur_month = false;
		if (cell < first) {
			y = py; m = pm; d = prev_dim - first + 1 + cell;
		} else if (cell < first + dim) {
			y = st->cal_year; m = st->cal_month; d = cell - first + 1;
			cur_month = true;
		} else {
			y = ny; m = nm; d = cell - first - dim + 1;
		}

		bool is_today = (y == st->today_year && m == st->today_month && d == st->today_day);
		bool is_sel   = (y == st->cal_sel_year && m == st->cal_sel_month && d == st->cal_sel_day);
		bool hovered  = (st->hover_id == 100 + cell);

		if (is_today) {
			ui_fill_round_rect(s, (float)cx, (float)cy, (float)cw, (float)ch, 7.0f, t->accent);
		} else if (is_sel) {
			ui_fill_round_rect(s, (float)cx, (float)cy, (float)cw, (float)ch, 7.0f, t->accent_soft);
			ui_stroke_round_rect(s, (float)cx, (float)cy, (float)cw, (float)ch, 7.0f, 1.0f, t->accent_border);
		} else if (hovered) {
			ui_fill_round_rect(s, (float)cx, (float)cy, (float)cw, (float)ch, 7.0f, t->bg_surface_hover);
		}

		char dbuf[8];
		snprintf(dbuf, sizeof(dbuf), "%d", d);
		struct fcft_font *df = is_today ? f->sans_bold : f->sans;
		uint32_t fg = is_today ? t->on_accent :
		              (cur_month ? t->text_primary : t->text_muted);
		int numw = ui_measure_text(df, dbuf);
		int ty = cy + ch / 2 + (df->ascent - df->descent) / 2;
		ui_draw_text(s, df, cx + (cw - numw) / 2, ty, fg, dbuf);
	}

	/* Footer: full selected date + TZ/UTC offset */
	int foot_y = oy + CAL_MENU_H - 36;
	ui_fill_rect(s, ox + 14, foot_y, CAL_MENU_W - 28, 1, t->border);

	int wd = cal_weekday_mon(st->cal_sel_year, st->cal_sel_month, st->cal_sel_day);
	char full_date[64];
	snprintf(full_date, sizeof(full_date), "%s, %d %s %d",
	         DAY_SHORT[wd], st->cal_sel_day,
	         MONTH_SHORT[st->cal_sel_month - 1], st->cal_sel_year);
	ui_draw_text(s, f->sans_sm, ox + 14, foot_y + 22, t->text_primary, full_date);

	int bzw = ui_measure_text(f->mono, st->tz_label);
	ui_draw_text(s, f->mono, ox + CAL_MENU_W - 14 - bzw, foot_y + 22,
	             t->text_muted, st->tz_label);
}

static void click_calendar(shell_state_t *st, int rx, int ry, uint32_t button)
{
	if (button != BTN_CODE_LEFT) return;

	if (pt_in(rx, ry, 168, 12, 24, 24)) { cal_prev_month(st); return; }
	if (pt_in(rx, ry, 196, 12, 50, 24)) {
		cal_set_today(st);
		st->want_redraw = true;
		return;
	}
	if (pt_in(rx, ry, 250, 12, 24, 24)) { cal_next_month(st); return; }

	int gx = 14, grid_y = 72, cw = 36, ch = 30, gap = 2;
	int first = cal_first_weekday_mon(st->cal_year, st->cal_month);
	int dim = cal_days_in_month(st->cal_year, st->cal_month);
	int pm = st->cal_month - 1, py = st->cal_year;
	if (pm < 1) { pm = 12; py--; }
	int prev_dim = cal_days_in_month(py, pm);
	int nm = st->cal_month + 1, ny = st->cal_year;
	if (nm > 12) { nm = 1; ny++; }

	for (int cell = 0; cell < 42; cell++) {
		int cx = gx + (cell % 7) * (cw + gap);
		int cy = grid_y + (cell / 7) * (ch + gap);
		if (pt_in(rx, ry, cx, cy, cw, ch)) {
			if (cell < first) {
				st->cal_sel_year = py; st->cal_sel_month = pm;
				st->cal_sel_day = prev_dim - first + 1 + cell;
			} else if (cell < first + dim) {
				st->cal_sel_year = st->cal_year; st->cal_sel_month = st->cal_month;
				st->cal_sel_day = cell - first + 1;
			} else {
				st->cal_sel_year = ny; st->cal_sel_month = nm;
				st->cal_sel_day = cell - first - dim + 1;
			}
			st->want_redraw = true;
			return;
		}
	}
}

/* ---------- 4. Quick Settings / Control Center (300 x 402, Zero Shadow) ---------- */

static const struct {
	const char *action;
	uint32_t glyph;
	bool danger;
} POWER_BTNS[5] = {
	{ "lock",     PB_LOCK,    false },
	{ "suspend",  PB_SUSPEND, false },
	{ "logout",   PB_LOGOUT,  false },
	{ "reboot",   PB_REBOOT,  false },
	{ "poweroff", PB_POWER,   true  },
};

static void draw_slider_row(const shell_state_t *st, ui_surface_t *s, const ui_fonts_t *f,
                            int ox, int oy, int row_y, uint32_t icon_cp, bool icon_accent,
                            int icon_hover_id, const char *label, int pct, bool muted)
{
	const curve_theme_t *t = shell_state_theme(st);
	int ry = oy + row_y;

	/* Header label + percentage */
	ui_draw_text(s, f->sans_sm, ox + 14, ry + 11, t->text_secondary, label);
	char pbuf[16];
	if (muted)
		snprintf(pbuf, sizeof(pbuf), "Muted");
	else
		snprintf(pbuf, sizeof(pbuf), "%d%%", pct);
	int pw = ui_measure_text(f->mono, pbuf);
	ui_draw_text(s, f->mono, ox + QS_MENU_W - 14 - pw, ry + 11,
	             muted ? t->text_muted : t->text_primary, pbuf);

	/* Icon button: 4-Color Semantic Rule -> Active = WHITE (text_primary), Muted = GREY (text_muted) */
	(void)icon_accent;
	int ix = ox + 12, iy = ry + 18;
	bool ihov = (st->hover_id == icon_hover_id);
	bool ifoc = (st->qs_focus == icon_hover_id);
	ui_fill_circle(s, (float)(ix + 12), (float)(iy + 12), 12.0f,
	               ihov ? t->bg_surface_hover : t->bg_surface);
	if (ifoc) {
		ui_stroke_circle(s, (float)(ix + 12), (float)(iy + 12), 12.0f, 1.5f, t->accent_border);
	}
	ui_draw_glyph_centered(s, f->icon, (float)(ix + 12), (float)(iy + 12),
	                       muted ? t->text_muted : t->text_primary, icon_cp);

	/* Track */
	int tx = ox + SLIDER_X;
	int ty = ry + 27;
	int tw = SLIDER_W + 34;
	int th = 6;
	ui_fill_round_rect(s, (float)tx, (float)ty, (float)tw, (float)th, 3.0f, t->bg_surface);

	int draw_pct = pct < 0 ? 0 : (pct > 100 ? 100 : pct);
	int fill_w = (tw * draw_pct) / 100;
	if (fill_w < 6 && draw_pct > 0) fill_w = 6;
	if (fill_w > 0) {
		ui_fill_round_rect(s, (float)tx, (float)ty, (float)fill_w, (float)th, 3.0f,
		                   muted ? t->text_muted : t->accent);
	}

	/* Knob */
	float kx = (float)tx + (float)tw * ((float)draw_pct / 100.0f);
	float ky = (float)ty + 3.0f;
	ui_fill_circle(s, kx, ky, 7.0f, muted ? t->text_muted : t->accent);
	ui_fill_circle(s, kx, ky, 3.0f, t->on_accent);
}

static const char *basename_only(const char *path)
{
	if (!path || !*path) return "Choose picture";
	const char *slash = strrchr(path, '/');
	return (slash && slash[1]) ? slash + 1 : path;
}

static void render_quick_settings_body(const shell_state_t *st, ui_surface_t *s,
                                       const ui_fonts_t *f, int ox, int oy)
{
	const curve_theme_t *t = shell_state_theme(st);

	/* Top User Session Pill (full pill radius) */
	int ux = ox + 12, uy = oy + 12, uw = QS_MENU_W - 24, uh = 42;
	ui_fill_round_rect(s, (float)ux, (float)uy, (float)uw, (float)uh, 21.0f, t->bg_surface);
	ui_stroke_round_rect(s, (float)ux, (float)uy, (float)uw, (float)uh, 21.0f, 1.0f, t->border);

	/* Circular #EA8383 initial avatar + username */
	float av_cx = (float)(ux + 21), av_cy = (float)(uy + 21);
	ui_fill_circle(s, av_cx, av_cy, 14.0f, t->accent);
	char init_s[2] = { (char)toupper((unsigned char)(st->qs.username[0] ? st->qs.username[0] : 'C')), '\0' };
	int iw = ui_measure_text(f->sans_bold, init_s);
	int iy_base = uy + 21 + (f->sans_bold->ascent - f->sans_bold->descent) / 2;
	ui_draw_text(s, f->sans_bold, (int)av_cx - iw / 2, iy_base, t->on_accent, init_s);

	ui_draw_text_ellipsize(s, f->sans_bold, ux + 41, iy_base, 80,
	                       t->text_primary, st->qs.username);

	/* 5 circular power buttons on right */
	for (int i = 0; i < 5; i++) {
		int bx = ux + uw - 8 - (5 - i) * 29 + 2;
		int by = uy + 8;
		bool hov = (st->hover_id == 300 + i);
		uint32_t bg = (hov && POWER_BTNS[i].danger) ? t->accent :
		              (hov ? t->bg_surface_hover : t->bg_input);
		uint32_t fg = (hov && POWER_BTNS[i].danger) ? t->on_accent :
		              (POWER_BTNS[i].danger ? t->accent : t->text_primary);
		ui_fill_circle(s, (float)(bx + 13), (float)(by + 13), 12.5f, bg);
		ui_stroke_circle(s, (float)(bx + 13), (float)(by + 13), 12.5f, 1.0f,
		                 hov ? t->accent_border : t->border);
		ui_draw_glyph_centered(s, f->icon, (float)(bx + 13), (float)(by + 13), fg, POWER_BTNS[i].glyph);
	}

	/* 2x3 Quick Toggle Tile Grid */
	bool is_tiled = (strcmp(st->wm.layout, "floating") != 0);
	const char *layout_sub = "Master-Stack";
	uint32_t layout_glyph = PB_LAYOUT_MASTER;
	if (strcmp(st->wm.layout, "gapless") == 0) {
		layout_sub = "Gapless";
		layout_glyph = PB_LAYOUT_GRID;
	} else if (strcmp(st->wm.layout, "floating") == 0) {
		layout_sub = "Floating";
		layout_glyph = PB_WIN_FLOATING;
	}

	struct {
		const char *title;
		const char *sub;
		uint32_t glyph;
		bool active;
	} tiles[6] = {
		{ "Wi-Fi",     st->qs.wifi_sub, st->qs.wifi_on ? PB_WIFI_4 : PB_WIFI_OFF, st->qs.wifi_on },
		{ "Bluetooth", st->qs.bt_sub,   st->qs.bt_on ? PB_BLUETOOTH : PB_BLUETOOTH_OFF, st->qs.bt_on },
		{ "Firewall",  st->qs.fw_sub,   PB_SHIELD, st->qs.fw_on },
		{ "Quiet",     st->qs.dnd_sub,  st->qs.dnd_on ? PB_BELL_OFF : PB_BELL, st->qs.dnd_on },
		{ "Auto-Tile", layout_sub,      layout_glyph, is_tiled },
		{ "Theme",     t->is_light ? "Daylight" : "Matte Dark",
		               t->is_light ? PB_LIGHT_MODE : PB_DARK_MODE, t->is_light },
	};

	int gx = ox + 12, gy = oy + 66;
	int tw = 134, th = 52, gap = 8;
	for (int i = 0; i < 6; i++) {
		int col = i % 2;
		int row = i / 2;
		int tx = gx + col * (tw + gap);
		int ty = gy + row * (th + gap);
		bool hov = (st->hover_id == 100 + i);

		uint32_t bg = tiles[i].active ? (hov ? t->accent_hover : t->accent) :
		              (hov ? t->bg_surface_hover : t->bg_surface);
		uint32_t bd = tiles[i].active ? t->accent : t->border;
		/* 4-Color Semantic Rule:
		 *   - Active solid-pink tile: foreground icon & text = BLACK/on_accent
		 *   - Inactive/off tile: icon = GREY (text_secondary), title = WHITE, sub = GREY
		 */
		uint32_t ic_fg = tiles[i].active ? t->on_accent : t->text_secondary;
		uint32_t fg1 = tiles[i].active ? t->on_accent : t->text_primary;
		uint32_t fg2 = tiles[i].active ? t->on_accent : t->text_muted;

		ui_fill_round_rect(s, (float)tx, (float)ty, (float)tw, (float)th, 10.0f, bg);
		ui_stroke_round_rect(s, (float)tx, (float)ty, (float)tw, (float)th, 10.0f, 1.0f, bd);

		ui_draw_glyph_centered(s, f->icon_lg, (float)(tx + 22), (float)(ty + th / 2),
		                       ic_fg, tiles[i].glyph);
		ui_draw_text_ellipsize(s, f->sans_bold, tx + 40, ty + 23, tw - 46, fg1, tiles[i].title);
		ui_draw_text_ellipsize(s, f->sans_sm,   tx + 40, ty + 39, tw - 46, fg2, tiles[i].sub);
	}

	/* Wallpaper Picker launcher card */
	{
		int wx = ox + 12, wy = oy + QS_WALL_Y, ww = QS_MENU_W - 24, wh = QS_WALL_H;
		bool whov = (st->hover_id == 250);
		ui_fill_round_rect(s, (float)wx, (float)wy, (float)ww, (float)wh, 9.0f,
		                   whov ? t->bg_surface_hover : t->bg_surface);
		ui_stroke_round_rect(s, (float)wx, (float)wy, (float)ww, (float)wh, 9.0f, 1.0f,
		                     whov ? t->accent_border : t->border);
		ui_draw_glyph_centered(s, f->icon, (float)(wx + 18), (float)(wy + wh / 2),
		                       whov ? t->text_primary : t->text_secondary, PB_APP_IMAGE);
		int wty = wy + wh / 2 + (f->sans_bold->ascent - f->sans_bold->descent) / 2;
		ui_draw_text(s, f->sans_bold, wx + 34, wty, t->text_primary, "Wallpaper");

		const char *wname = basename_only(st->active_wallpaper);
		ui_draw_text_ellipsize(s, f->sans_sm, wx + 114, wty, ww - 140,
		                       t->text_secondary, wname);
		ui_draw_glyph_centered(s, f->icon, (float)(wx + ww - 14), (float)(wy + wh / 2),
		                       t->text_muted, PB_CHEVRON_RIGHT);
	}

	/* 3-Mode Dock Cycle Tile (styled like Auto-Tile: Corner -> Vertical -> Off -> Corner) */
	{
		int dx = ox + 12, dy = oy + QS_DOCK_Y, dw = QS_MENU_W - 24, dh = QS_DOCK_H;
		bool dhov = (st->hover_id == 251);
		bool dfoc = (st->qs_focus == 251);
		bool active = (st->dock_mode != DOCK_MODE_OFF);

		uint32_t dglyph = PB_APP_GRID;
		const char *dsub = "Corner";
		if (st->dock_mode == DOCK_MODE_VERTICAL) {
			dglyph = PB_LAYOUT_MASTER;
			dsub = "Vertical";
		} else if (st->dock_mode == DOCK_MODE_OFF) {
			dglyph = PB_EYE_OFF;
			dsub = "Off";
		}

		/* Exact 4-Color Semantic Rule matching Auto-Tile */
		uint32_t bg = active ? (dhov ? t->accent_hover : t->accent) :
		              (dhov ? t->bg_surface_hover : t->bg_surface);
		uint32_t bd = active ? t->accent : (dfoc ? t->accent_border : t->border);
		uint32_t ic_fg = active ? t->on_accent : t->text_secondary;
		uint32_t fg1 = active ? t->on_accent : t->text_primary;
		uint32_t fg2 = active ? t->on_accent : t->text_muted;

		ui_fill_round_rect(s, (float)dx, (float)dy, (float)dw, (float)dh, 10.0f, bg);
		ui_stroke_round_rect(s, (float)dx, (float)dy, (float)dw, (float)dh, 10.0f,
		                     dfoc ? 1.5f : 1.0f, bd);

		ui_draw_glyph_centered(s, f->icon_lg, (float)(dx + 22), (float)(dy + dh / 2),
		                       ic_fg, dglyph);
		ui_draw_text_ellipsize(s, f->sans_bold, dx + 42, dy + 23, dw - 108, fg1, "Dock");
		ui_draw_text_ellipsize(s, f->sans_sm,   dx + 42, dy + 39, dw - 108, fg2, dsub);

		/* Crisp 3-mode cycle progress pills on the right (Corner / Vertical / Off) */
		int cur_idx = (st->dock_mode == DOCK_MODE_CORNER) ? 0 :
		              (st->dock_mode == DOCK_MODE_VERTICAL ? 1 : 2);
		int px = dx + dw - 44;
		int py = dy + dh / 2 - 2;
		uint32_t pip_on = active ? t->on_accent : t->text_secondary;
		uint32_t pip_dim = active ? ((t->on_accent & 0x00FFFFFFu) | 0x55000000u)
		                          : ((t->text_muted & 0x00FFFFFFu) | 0x66000000u);
		for (int m = 0; m < 3; m++) {
			int pw = (m == cur_idx) ? 14 : 5;
			ui_fill_round_rect(s, (float)px, (float)py, (float)pw, 5.0f, 2.5f,
			                   (m == cur_idx) ? pip_on : pip_dim);
			px += pw + 4;
		}
	}

	/* Divider above sliders */
	ui_fill_rect(s, ox + 12, oy + QS_DIV_Y, QS_MENU_W - 24, 1, t->border);

	/* Speaker Volume slider */
	uint32_t vol_ic = st->qs.vol_muted ? PB_VOLUME_MUTE :
	                  (st->qs.vol_pct >= 66 ? PB_VOLUME_HIGH :
	                   (st->qs.vol_pct >= 30 ? PB_VOLUME_MED : PB_VOLUME_LOW));
	draw_slider_row(st, s, f, ox, oy, VOL_ROW_Y, vol_ic, !st->qs.vol_muted,
	                401, "Volume", st->qs.vol_pct, st->qs.vol_muted);

	/* Microphone Volume slider (auto-shown whenever >= 1 real input source exists) */
	if (audio_has_mic(&st->audio)) {
		int def_in = audio_default_index(&st->audio, AUDIO_INPUT);
		int mic_pct = def_in >= 0 ? st->audio.sources[def_in].vol_pct : 0;
		bool mic_muted = def_in >= 0 ? st->audio.sources[def_in].muted : false;
		uint32_t mic_ic = mic_muted ? PB_MIC_MUTE : PB_MIC;
		draw_slider_row(st, s, f, ox, oy, MIC_ROW_Y, mic_ic, !mic_muted,
		                403, "Microphone", mic_pct, mic_muted);
	}

	/* Monitor Brightness slider — ALWAYS labeled "Brightness", NEVER scrim! */
	uint32_t br_ic = st->qs.bright_pct >= 66 ? PB_BRIGHTNESS_HIGH :
	                 (st->qs.bright_pct >= 35 ? PB_BRIGHTNESS_MED : PB_BRIGHTNESS_LOW);
	draw_slider_row(st, s, f, ox, oy, qs_bright_row_y(st), br_ic, true,
	                402, "Brightness", st->qs.bright_pct, false);

	/* Speaker & Microphone device / profile switcher */
	qs_audio_render(st, s, f, ox, oy, qs_audio_y(st), QS_MENU_W);
}

static bool qs_in_rounded_interior(int x, int y, int w, int h)
{
	const float r = 11.2f;
	if (x < 1 || x >= w - 1 || y < 1 || y >= h - 1) return false;
	if (y >= 12 && y < h - 12) return true;
	float dx = 0.0f, dy = 0.0f;
	if (x < 12) dx = 11.5f - (float)x;
	else if (x >= w - 12) dx = (float)x - ((float)w - 12.5f);
	if (y < 12) dy = 11.5f - (float)y;
	else if (y >= h - 12) dy = (float)y - ((float)h - 12.5f);
	return (dx * dx + dy * dy) <= (r * r);
}

static void render_quick_settings(const shell_state_t *st, ui_surface_t *s,
                                  const ui_fonts_t *f, int ox, int oy)
{
	const curve_theme_t *t = shell_state_theme(st);
	int content_h = qs_content_height(st);
	int card_h = (st->view_h > 0 && st->view_h < content_h) ? st->view_h : content_h;

	ui_fill_round_rect(s, (float)ox, (float)oy, QS_MENU_W, (float)card_h, 12.0f, t->bg_popover);

	if (content_h <= card_h && st->qs_scroll == 0) {
		render_quick_settings_body(st, s, f, ox, oy);
	} else {
		uint32_t *buf = calloc((size_t)QS_MENU_W * (size_t)content_h, sizeof(uint32_t));
		ui_surface_t tmp;
		if (buf && ui_surface_init(&tmp, buf, QS_MENU_W, content_h)) {
			ui_clear(&tmp, t->bg_popover);
			render_quick_settings_body(st, &tmp, f, 0, 0);
			int scroll = st->qs_scroll;
			if (scroll < 0) scroll = 0;
			if (scroll > content_h - card_h) scroll = content_h - card_h;
			for (int y = 0; y < card_h; y++) {
				int sy = y + scroll;
				int dy = oy + y;
				if (sy < 0 || sy >= content_h || dy < 0 || dy >= s->height) continue;
				const uint32_t *srow = buf + (size_t)sy * (size_t)QS_MENU_W;
				uint32_t *drow = s->pixels + (size_t)dy * (size_t)s->width;
				for (int x = 0; x < QS_MENU_W; x++) {
					int dx = ox + x;
					if (dx < 0 || dx >= s->width) continue;
					if (qs_in_rounded_interior(x, y, QS_MENU_W, card_h))
						drow[dx] = srow[x];
				}
			}
			ui_surface_fini(&tmp);
		}
		free(buf);

		/* Crisp vertical scrollbar indicator */
		if (content_h > card_h) {
			int track_y = oy + 14;
			int track_h = card_h - 28;
			int thumb_h = (track_h * card_h) / content_h;
			if (thumb_h < 20) thumb_h = 20;
			int max_s = content_h - card_h;
			int thumb_y = track_y + ((track_h - thumb_h) * st->qs_scroll) / (max_s > 0 ? max_s : 1);
			ui_fill_round_rect(s, (float)(ox + QS_MENU_W - 6), (float)thumb_y,
			                   3.0f, (float)thumb_h, 1.5f, t->text_muted);
		}
	}

	ui_stroke_round_rect(s, (float)ox, (float)oy, QS_MENU_W, (float)card_h, 12.0f, 1.0f, t->border);
}

static int slider_pct_from_x(int rx, int min_pct)
{
	int tw = SLIDER_W + 34;
	int pct = ((rx - SLIDER_X) * 100) / tw;
	if (pct < min_pct) pct = min_pct;
	if (pct > 100) pct = 100;
	return pct;
}

static void click_quick_settings(shell_state_t *st, int rx, int ry, uint32_t button, bool pressed)
{
	if (!pressed) {
		st->dragging_vol = false;
		st->dragging_bright = false;
		st->dragging_mic = false;
		return;
	}

	int cy = ry + st->qs_scroll;

	/* Top power buttons */
	if (button == BTN_CODE_LEFT) {
		int ux = 12, uy = 12, uw = QS_MENU_W - 24;
		for (int i = 0; i < 5; i++) {
			int bx = ux + uw - 8 - (5 - i) * 29 + 2;
			int by = uy + 8;
			if (pt_in(rx, cy, bx, by, 26, 26)) {
				ipc_run_logout(POWER_BTNS[i].action);
				st->want_dismiss = true;
				return;
			}
		}
	}

	/* 2x3 Quick Toggle Tiles */
	int gx = 12, gy = 66, tw = 134, th = 52, gap = 8;
	for (int i = 0; i < 6; i++) {
		int tx = gx + (i % 2) * (tw + gap);
		int ty = gy + (i / 2) * (th + gap);
		if (pt_in(rx, cy, tx, ty, tw, th)) {
			if (i == 0) { /* Wi-Fi */
				if (button == BTN_CODE_RIGHT) {
					ipc_spawn_terminal_tool("netui");
					st->want_dismiss = true;
				} else {
					ipc_toggle_wifi(&st->qs);
					st->want_redraw = true;
				}
			} else if (i == 1) { /* Bluetooth */
				if (button == BTN_CODE_RIGHT) {
					ipc_spawn_terminal_tool("bttui");
					st->want_dismiss = true;
				} else {
					ipc_toggle_bt(&st->qs);
					st->want_redraw = true;
				}
			} else if (i == 2) { /* Firewall */
				if (button == BTN_CODE_RIGHT) {
					ipc_spawn_terminal_tool("netui firewall");
					st->want_dismiss = true;
				} else {
					ipc_toggle_firewall(&st->qs);
					st->want_redraw = true;
				}
			} else if (i == 3) { /* Quiet/DND (synced with Notification Center & bar pill) */
				notif_apply(NOTIF_OP_DND_TOGGLE, 0, &st->notif);
				st->qs.dnd_on = st->notif.dnd;
				snprintf(st->qs.dnd_sub, sizeof(st->qs.dnd_sub), "%s",
				         st->qs.dnd_on ? "Silenced" : "Alerts on");
				if (st->toast_visible && st->notif.dnd) {
					st->toast_visible = false;
					st->want_toast_redraw = true;
				}
				st->want_redraw = true;
			} else if (i == 4) { /* Auto-Tile */
				ipc_wm_send_cmd("layout cycle", NULL, 0);
				if (!ipc_wm_get_status(&st->wm)) {
					if (strcmp(st->wm.layout, "master-stack") == 0)
						strcpy(st->wm.layout, "gapless");
					else if (strcmp(st->wm.layout, "gapless") == 0)
						strcpy(st->wm.layout, "floating");
					else
						strcpy(st->wm.layout, "master-stack");
				}
				st->want_redraw = true;
			} else if (i == 5) { /* Unified Live Theme Switcher (/usr/bin/curve-theme toggle) */
				ipc_toggle_theme(&st->wm);
				st->theme_override = false;
				st->want_redraw = true;
				st->want_dock_redraw = true;
			}
			return;
		}
	}

	if (button != BTN_CODE_LEFT) return;

	/* Wallpaper Picker card */
	if (pt_in(rx, cy, 12, QS_WALL_Y, QS_MENU_W - 24, QS_WALL_H)) {
		st->want_open_view = VIEW_WALLPAPER;
		return;
	}

	/* 3-Mode Dock Cycle Tile (Corner -> Vertical -> Off -> Corner) */
	if (pt_in(rx, cy, 12, QS_DOCK_Y, QS_MENU_W - 24, QS_DOCK_H)) {
		dock_cycle_mode(st);
		return;
	}

	/* Speaker Volume mute icon */
	if (pt_in(rx, cy, 10, VOL_ROW_Y + 14, 28, 30)) {
		ipc_toggle_mute(&st->qs);
		st->want_redraw = true;
		return;
	}
	/* Speaker Volume slider track */
	if (pt_in(rx, cy, SLIDER_X - 6, VOL_ROW_Y + 14, SLIDER_W + 46, 30)) {
		st->dragging_vol = true;
		ipc_set_volume(&st->qs, slider_pct_from_x(rx, 0));
		st->want_redraw = true;
		return;
	}

	/* Microphone mute icon & slider (only when >= 1 real mic exists) */
	if (audio_has_mic(&st->audio)) {
		if (pt_in(rx, cy, 10, MIC_ROW_Y + 14, 28, 30)) {
			audio_toggle_source_mute(&st->audio);
			st->want_redraw = true;
			return;
		}
		if (pt_in(rx, cy, SLIDER_X - 6, MIC_ROW_Y + 14, SLIDER_W + 46, 30)) {
			st->dragging_mic = true;
			audio_set_source_volume(&st->audio, slider_pct_from_x(rx, 0));
			st->want_redraw = true;
			return;
		}
	}

	/* Monitor Brightness slider track */
	int by = qs_bright_row_y(st);
	if (pt_in(rx, cy, SLIDER_X - 6, by + 14, SLIDER_W + 46, 30)) {
		st->dragging_bright = true;
		ipc_set_brightness(&st->qs, &st->wm, slider_pct_from_x(rx, 5));
		st->want_redraw = true;
		return;
	}

	/* Speaker / Microphone device & profile switcher */
	int aid = qs_audio_hit(st, rx, cy, qs_audio_y(st), QS_MENU_W);
	if (aid >= 0) {
		st->qs_focus = aid;
		qs_audio_activate(st, aid);
		return;
	}
}

/* ---------- 5. Wallpaper Picker Shell Menu (356 x 404, Zero Shadow) ---------- */

static void apply_selected_wallpaper(shell_state_t *st, int filtered_idx)
{
	if (filtered_idx < 0 || filtered_idx >= st->wall_filtered_count)
		return;
	const wallpaper_item_t *it = &st->wallpapers.items[st->wall_filtered[filtered_idx]];
	snprintf(st->active_wallpaper, sizeof(st->active_wallpaper), "%s", it->path);
	ipc_apply_wallpaper(&st->wm, it->path);
	st->wall_selected = filtered_idx;
	st->want_redraw = true;
	st->want_dock_redraw = true;
}

static void render_wallpaper_menu(shell_state_t *st, ui_surface_t *s,
                                  const ui_fonts_t *f, int ox, int oy)
{
	const curve_theme_t *t = shell_state_theme(st);

	/* Crisp rounded panel + 1px border, zero drop shadow */
	ui_fill_round_rect(s, (float)ox, (float)oy, WALL_MENU_W, WALL_MENU_H, 12.0f, t->bg_popover);
	ui_stroke_round_rect(s, (float)ox, (float)oy, WALL_MENU_W, WALL_MENU_H, 12.0f, 1.0f, t->border);

	/* Search input well + rescan button */
	int rbtn_w = 34, rbtn_h = 34;
	int rbtn_x = ox + WALL_MENU_W - 12 - rbtn_w;
	int rbtn_y = oy + 12;

	int sx = ox + 12, sy = oy + 12, sw = WALL_MENU_W - 24 - rbtn_w - 6, sh = 34;
	ui_fill_round_rect(s, (float)sx, (float)sy, (float)sw, (float)sh, 8.0f, t->bg_input);
	ui_stroke_round_rect(s, (float)sx, (float)sy, (float)sw, (float)sh, 8.0f, 1.0f,
	                     st->wall_search[0] ? t->accent_border : t->border);
	ui_draw_glyph_centered(s, f->icon, (float)(sx + 17), (float)(sy + sh / 2),
	                       t->text_muted, PB_SEARCH);

	int text_y = sy + sh / 2 + (f->sans->ascent - f->sans->descent) / 2;
	if (st->wall_search[0]) {
		int tw = ui_draw_text_ellipsize(s, f->sans, sx + 32, text_y, sw - 44,
		                                t->text_primary, st->wall_search);
		ui_fill_rect(s, sx + 33 + tw, sy + 9, 2, 16, t->accent);
	} else {
		ui_draw_text(s, f->sans, sx + 32, text_y, t->text_muted, "Filter wallpapers...");
		ui_fill_rect(s, sx + 31, sy + 9, 2, 16, t->accent);
	}

	bool rhov = (st->hover_id == 201);
	ui_fill_round_rect(s, (float)rbtn_x, (float)rbtn_y, (float)rbtn_w, (float)rbtn_h, 8.0f,
	                   rhov ? t->bg_surface_hover : t->bg_surface);
	ui_stroke_round_rect(s, (float)rbtn_x, (float)rbtn_y, (float)rbtn_w, (float)rbtn_h, 8.0f, 1.0f,
	                     rhov ? t->accent_border : t->border);
	ui_draw_glyph_centered(s, f->icon, (float)(rbtn_x + rbtn_w / 2), (float)(rbtn_y + rbtn_h / 2),
	                       t->text_primary, PB_REFRESH);

	/* 2x3 scrollable thumbnail card grid */
	int gx = ox + 12, gy = oy + 56;
	int col_gap = 10, row_gap = 8;
	int card_w = (WALL_MENU_W - 24 - col_gap) / 2; /* 161px */
	int card_h = 96;

	if (st->wall_filtered_count == 0) {
		ui_draw_glyph_centered(s, f->icon_lg, (float)(ox + WALL_MENU_W / 2), (float)(gy + 110),
		                       t->text_muted, PB_APP_IMAGE);
		const char *msg = st->wallpapers.count == 0
			? "No wallpapers found yet"
			: "No matching wallpapers";
		int mw = ui_measure_text(f->sans_bold, msg);
		ui_draw_text(s, f->sans_bold, ox + (WALL_MENU_W - mw) / 2, gy + 138,
		             t->text_primary, msg);
		const char *sub = "Place images in ~/Pictures/Wallpapers/";
		int smw = ui_measure_text(f->sans_sm, sub);
		ui_draw_text(s, f->sans_sm, ox + (WALL_MENU_W - smw) / 2, gy + 158,
		             t->text_secondary, sub);
	} else {
		int start_idx = st->wall_scroll * 2;
		for (int slot = 0; slot < 6; slot++) {
			int fi = start_idx + slot;
			if (fi >= st->wall_filtered_count) break;
			wallpaper_item_t *it = &st->wallpapers.items[st->wall_filtered[fi]];
			int col = slot % 2;
			int row = slot / 2;
			int cx = gx + col * (card_w + col_gap);
			int cy = gy + row * (card_h + row_gap);

			bool hovered = (st->hover_id == 100 + slot);
			bool selected = (fi == st->wall_selected);
			bool is_active = wallpaper_item_is_active(it, st->active_wallpaper);

			uint32_t bg = (hovered || selected) ? t->bg_surface_hover : t->bg_surface;
			ui_fill_round_rect(s, (float)cx, (float)cy, (float)card_w, (float)card_h, 9.0f, bg);

			/* Thumbnail preview area (151 x 66) */
			int tx = cx + 5, ty = cy + 5, tw = card_w - 10, th = 66;
			if (wallpaper_ensure_thumb(it) && it->thumb_rgb) {
				ui_blit_round_rgb(s, tx, ty, tw, th, 6.0f,
				                  it->thumb_rgb, WALL_THUMB_W, WALL_THUMB_H);
			} else {
				ui_fill_round_rect(s, (float)tx, (float)ty, (float)tw, (float)th, 6.0f, t->bg_input);
				ui_draw_glyph_centered(s, f->icon_lg, (float)(tx + tw / 2), (float)(ty + th / 2),
				                       t->text_muted, PB_APP_IMAGE);
			}

			/* Active checkmark pill badge in top-right of thumbnail */
			if (is_active) {
				float bcx = (float)(tx + tw - 12);
				float bcy = (float)(ty + 12);
				ui_fill_circle(s, bcx, bcy, 9.0f, t->accent);
				ui_draw_glyph_centered(s, f->icon, bcx, bcy, t->on_accent, PB_CHECK);
			}

			/* Subfolder / filename label */
			char lbl[200];
			if (it->folder[0] && strcasecmp(it->folder, "Pictures") != 0)
				snprintf(lbl, sizeof(lbl), "%s / %s", it->folder, it->title);
			else
				snprintf(lbl, sizeof(lbl), "%s", it->title);
			ui_draw_text_ellipsize(s, is_active ? f->sans_bold : f->sans_sm,
			                       cx + 8, cy + 87, card_w - 16,
			                       is_active ? t->accent : t->text_primary, lbl);

			/* Crisp 2px #EA8383 border on active wallpaper; 1px border otherwise */
			if (is_active) {
				ui_stroke_round_rect(s, (float)cx, (float)cy, (float)card_w, (float)card_h,
				                     9.0f, 2.0f, t->accent);
			} else {
				ui_stroke_round_rect(s, (float)cx, (float)cy, (float)card_w, (float)card_h,
				                     9.0f, 1.0f, selected ? t->accent_border : t->border);
			}
		}
	}

	/* Footer divider + subtle ~/Pictures/Wallpapers/ hint & item counter */
	int fy = oy + WALL_MENU_H - 36;
	ui_fill_rect(s, ox + 12, fy, WALL_MENU_W - 24, 1, t->border);

	ui_draw_glyph_centered(s, f->icon, (float)(ox + 21), (float)(fy + 18),
	                       t->text_secondary, PB_FOLDER);
	if (st->wallpapers.user_count == 0) {
		ui_draw_text_ellipsize(s, f->sans_sm, ox + 33, fy + 22, WALL_MENU_W - 96,
		                       t->text_secondary, "Add pictures in ~/Pictures/Wallpapers/");
	} else {
		ui_draw_text_ellipsize(s, f->sans_sm, ox + 33, fy + 22, WALL_MENU_W - 96,
		                       t->text_secondary, "~/Pictures/Wallpapers/");
	}

	char cbuf[32];
	snprintf(cbuf, sizeof(cbuf), "%d/%d", st->wall_filtered_count, st->wallpapers.count);
	int cw = ui_measure_text(f->mono, cbuf);
	ui_draw_text(s, f->mono, ox + WALL_MENU_W - 14 - cw, fy + 22, t->text_muted, cbuf);
}

static void click_wallpaper_menu(shell_state_t *st, int rx, int ry, uint32_t button)
{
	if (button != BTN_CODE_LEFT) return;

	/* Refresh / rescan button */
	if (pt_in(rx, ry, WALL_MENU_W - 12 - 34, 12, 34, 34)) {
		wallpaper_list_load(&st->wallpapers);
		refilter_wallpapers(st);
		st->want_redraw = true;
		return;
	}

	int gx = 12, gy = 56, col_gap = 10, row_gap = 8;
	int card_w = (WALL_MENU_W - 24 - col_gap) / 2;
	int card_h = 96;
	int start_idx = st->wall_scroll * 2;
	for (int slot = 0; slot < 6; slot++) {
		int fi = start_idx + slot;
		if (fi >= st->wall_filtered_count) break;
		int cx = gx + (slot % 2) * (card_w + col_gap);
		int cy = gy + (slot / 2) * (card_h + row_gap);
		if (pt_in(rx, ry, cx, cy, card_w, card_h)) {
			apply_selected_wallpaper(st, fi);
			return;
		}
	}
}

/* ---------- Public Popover Dispatch ---------- */

void view_render_popover(shell_state_t *st, ui_surface_t *s,
                         const ui_fonts_t *fonts, int card_x, int card_y)
{
	switch (st->active_view) {
	case VIEW_APP_MENU:       render_app_menu(st, s, fonts, card_x, card_y); break;
	case VIEW_WINDOW_MENU:    render_window_menu(st, s, fonts, card_x, card_y); break;
	case VIEW_CALENDAR:       render_calendar(st, s, fonts, card_x, card_y); break;
	case VIEW_QUICK_SETTINGS: render_quick_settings(st, s, fonts, card_x, card_y); break;
	case VIEW_WALLPAPER:      render_wallpaper_menu(st, s, fonts, card_x, card_y); break;
	case VIEW_NOTIFICATIONS:  notif_render(st, s, fonts, card_x, card_y, st->view_h); break;
	default: break;
	}
}

void view_pointer_move(shell_state_t *st, int rel_x, int rel_y)
{
	st->hover_x = rel_x;
	st->hover_y = rel_y;
	bool changed = false;

	if (st->active_view == VIEW_QUICK_SETTINGS) {
		if (st->dragging_vol) {
			int np = slider_pct_from_x(rel_x, 0);
			if (np != st->qs.vol_pct || st->qs.vol_muted) {
				ipc_set_volume(&st->qs, np);
				changed = true;
			}
		} else if (st->dragging_mic) {
			int np = slider_pct_from_x(rel_x, 0);
			int di = audio_default_index(&st->audio, AUDIO_INPUT);
			if (di >= 0 && (np != st->audio.sources[di].vol_pct || st->audio.sources[di].muted)) {
				audio_set_source_volume(&st->audio, np);
				changed = true;
			}
		} else if (st->dragging_bright) {
			int np = slider_pct_from_x(rel_x, 5);
			if (np != st->qs.bright_pct) {
				ipc_set_brightness(&st->qs, &st->wm, np);
				changed = true;
			}
		}
	}

	int new_hid = view_compute_hover_id(st, rel_x, rel_y);
	if (new_hid != st->hover_id) {
		st->hover_id = new_hid;
		changed = true;
	}

	if (changed)
		st->want_redraw = true;
}

void view_pointer_button(shell_state_t *st, int rel_x, int rel_y,
                         uint32_t button, bool pressed)
{
	st->hover_x = rel_x;
	st->hover_y = rel_y;
	st->hover_id = view_compute_hover_id(st, rel_x, rel_y);

	if (st->active_view == VIEW_QUICK_SETTINGS) {
		click_quick_settings(st, rel_x, rel_y, button, pressed);
		return;
	}
	if (!pressed) return;
	switch (st->active_view) {
	case VIEW_APP_MENU:      click_app_menu(st, rel_x, rel_y, button); break;
	case VIEW_WINDOW_MENU:   click_window_menu(st, rel_x, rel_y, button); break;
	case VIEW_CALENDAR:      click_calendar(st, rel_x, rel_y, button); break;
	case VIEW_WALLPAPER:     click_wallpaper_menu(st, rel_x, rel_y, button); break;
	case VIEW_NOTIFICATIONS: notif_click(st, rel_x, rel_y, button, st->view_h); break;
	default: break;
	}
}

void view_pointer_scroll(shell_state_t *st, int delta_steps)
{
	if (delta_steps == 0) return;
	if (st->active_view == VIEW_APP_MENU) {
		int max_rows = (st->filtered_count + 1) / 2;
		int prev = st->app_scroll;
		st->app_scroll += delta_steps;
		if (st->app_scroll > max_rows - 4) st->app_scroll = max_rows - 4;
		if (st->app_scroll < 0) st->app_scroll = 0;
		if (st->app_scroll != prev) st->want_redraw = true;
	} else if (st->active_view == VIEW_WALLPAPER) {
		int max_rows = (st->wall_filtered_count + 1) / 2;
		int prev = st->wall_scroll;
		st->wall_scroll += delta_steps;
		if (st->wall_scroll > max_rows - 3) st->wall_scroll = max_rows - 3;
		if (st->wall_scroll < 0) st->wall_scroll = 0;
		if (st->wall_scroll != prev) st->want_redraw = true;
	} else if (st->active_view == VIEW_CALENDAR) {
		if (delta_steps > 0) cal_next_month(st);
		else cal_prev_month(st);
	} else if (st->active_view == VIEW_NOTIFICATIONS) {
		notif_scroll(st, delta_steps);
	} else if (st->active_view == VIEW_QUICK_SETTINGS) {
		int cy = st->hover_y >= 0 ? (st->hover_y + st->qs_scroll) : -1;
		int step = -delta_steps * 5;
		if (cy >= VOL_ROW_Y && cy < VOL_ROW_Y + 48) {
			ipc_set_volume(&st->qs, st->qs.vol_pct + step);
			st->want_redraw = true;
			return;
		}
		if (audio_has_mic(&st->audio) && cy >= MIC_ROW_Y && cy < MIC_ROW_Y + 48) {
			int di = audio_default_index(&st->audio, AUDIO_INPUT);
			int cur = di >= 0 ? st->audio.sources[di].vol_pct : 0;
			int np = cur + step;
			if (np < 0) np = 0;
			if (np > 100) np = 100;
			audio_set_source_volume(&st->audio, np);
			st->want_redraw = true;
			return;
		}
		int by = qs_bright_row_y(st);
		if (cy >= by && cy < by + 48) {
			ipc_set_brightness(&st->qs, &st->wm, st->qs.bright_pct + step);
			st->want_redraw = true;
			return;
		}
		int content_h = qs_content_height(st);
		int view_h = st->view_h > 0 ? st->view_h : content_h;
		int max_s = content_h - view_h;
		if (max_s > 0) {
			int prev = st->qs_scroll;
			st->qs_scroll += delta_steps * 36;
			if (st->qs_scroll < 0) st->qs_scroll = 0;
			if (st->qs_scroll > max_s) st->qs_scroll = max_s;
			if (st->qs_scroll != prev) st->want_redraw = true;
		}
	}
}

static void qs_scroll_focus_into_view(shell_state_t *st)
{
	int y = 0, h = 44;
	if (st->qs_focus == 251) { y = QS_DOCK_Y; h = QS_DOCK_H; }
	else if (st->qs_focus == 401) { y = VOL_ROW_Y; h = 48; }
	else if (st->qs_focus == 403) { y = MIC_ROW_Y; h = 48; }
	else if (st->qs_focus == 402) { y = qs_bright_row_y(st); h = 48; }
	else if (!qs_audio_item_span(st, st->qs_focus, qs_audio_y(st), &y, &h)) return;

	int content_h = qs_content_height(st);
	int view_h = st->view_h > 0 ? st->view_h : content_h;
	int max_s = content_h - view_h;
	if (max_s <= 0) {
		st->qs_scroll = 0;
		return;
	}
	if (y - 12 < st->qs_scroll) st->qs_scroll = y - 12;
	if (y + h + 12 > st->qs_scroll + view_h) st->qs_scroll = y + h + 12 - view_h;
	if (st->qs_scroll < 0) st->qs_scroll = 0;
	if (st->qs_scroll > max_s) st->qs_scroll = max_s;
}

void view_key_event(shell_state_t *st, uint32_t keysym, const char *utf8)
{
	if (st->active_view == VIEW_NONE && st->dock_expanded) {
		dock_key_event(st, keysym);
		return;
	}
	if (keysym == XKB_KEY_Escape) {
		st->want_dismiss = true;
		return;
	}

	if (st->active_view == VIEW_APP_MENU) {
		if (keysym == XKB_KEY_Return || keysym == XKB_KEY_KP_Enter) {
			if (st->filtered_count > 0 && st->app_selected < st->filtered_count) {
				const desktop_app_t *app = &st->apps.items[st->filtered[st->app_selected]];
				if (strcmp(app->id, "curve-wallpaper") == 0) {
					st->want_open_view = VIEW_WALLPAPER;
					return;
				}
				if (strcmp(app->id, "settings") == 0) {
					st->want_open_view = VIEW_QUICK_SETTINGS;
					return;
				}
				ipc_spawn_cmd(app->exec_cmd);
				st->want_dismiss = true;
			}
			return;
		}
		if (keysym == XKB_KEY_BackSpace) {
			size_t n = strlen(st->search);
			if (n > 0) {
				while (n > 0 && ((unsigned char)st->search[n - 1] & 0xC0) == 0x80) n--;
				if (n > 0) n--;
				st->search[n] = '\0';
				st->app_selected = 0;
				st->app_scroll = 0;
				refilter_apps(st);
				st->want_redraw = true;
			}
			return;
		}
		if (keysym == XKB_KEY_Right && st->app_selected + 1 < st->filtered_count) {
			st->app_selected++;
		} else if (keysym == XKB_KEY_Left && st->app_selected > 0) {
			st->app_selected--;
		} else if (keysym == XKB_KEY_Down && st->app_selected + 2 < st->filtered_count) {
			st->app_selected += 2;
		} else if (keysym == XKB_KEY_Up && st->app_selected >= 2) {
			st->app_selected -= 2;
		} else if (utf8 && (unsigned char)utf8[0] >= 0x20 && utf8[0] != 0x7F) {
			size_t cur = strlen(st->search);
			size_t add = strlen(utf8);
			if (cur + add < sizeof(st->search) - 1) {
				memcpy(st->search + cur, utf8, add + 1);
				st->app_selected = 0;
				st->app_scroll = 0;
				refilter_apps(st);
			}
		} else {
			return;
		}
		int row = st->app_selected / 2;
		if (row < st->app_scroll) st->app_scroll = row;
		if (row >= st->app_scroll + 4) st->app_scroll = row - 3;
		st->want_redraw = true;
		return;
	}

	if (st->active_view == VIEW_WALLPAPER) {
		if (keysym == XKB_KEY_Return || keysym == XKB_KEY_KP_Enter) {
			if (st->wall_filtered_count > 0 && st->wall_selected < st->wall_filtered_count) {
				apply_selected_wallpaper(st, st->wall_selected);
			}
			return;
		}
		if (keysym == XKB_KEY_BackSpace) {
			size_t n = strlen(st->wall_search);
			if (n > 0) {
				while (n > 0 && ((unsigned char)st->wall_search[n - 1] & 0xC0) == 0x80) n--;
				if (n > 0) n--;
				st->wall_search[n] = '\0';
				st->wall_selected = 0;
				st->wall_scroll = 0;
				refilter_wallpapers(st);
				st->want_redraw = true;
			}
			return;
		}
		if (keysym == XKB_KEY_Right && st->wall_selected + 1 < st->wall_filtered_count) {
			st->wall_selected++;
		} else if (keysym == XKB_KEY_Left && st->wall_selected > 0) {
			st->wall_selected--;
		} else if (keysym == XKB_KEY_Down && st->wall_selected + 2 < st->wall_filtered_count) {
			st->wall_selected += 2;
		} else if (keysym == XKB_KEY_Up && st->wall_selected >= 2) {
			st->wall_selected -= 2;
		} else if (utf8 && (unsigned char)utf8[0] >= 0x20 && utf8[0] != 0x7F) {
			size_t cur = strlen(st->wall_search);
			size_t add = strlen(utf8);
			if (cur + add < sizeof(st->wall_search) - 1) {
				memcpy(st->wall_search + cur, utf8, add + 1);
				st->wall_selected = 0;
				st->wall_scroll = 0;
				refilter_wallpapers(st);
			}
		} else {
			return;
		}
		int row = st->wall_selected / 2;
		if (row < st->wall_scroll) st->wall_scroll = row;
		if (row >= st->wall_scroll + 3) st->wall_scroll = row - 2;
		st->want_redraw = true;
		return;
	}

	if (st->active_view == VIEW_WINDOW_MENU) {
		if (keysym == XKB_KEY_Down) {
			st->win_selected = (st->win_selected + 1) % 5;
			st->want_redraw = true;
		} else if (keysym == XKB_KEY_Up) {
			st->win_selected = (st->win_selected + 4) % 5;
			st->want_redraw = true;
		} else if (keysym == XKB_KEY_Return || keysym == XKB_KEY_KP_Enter) {
			exec_win_action(st, st->win_selected);
		}
		return;
	}

	if (st->active_view == VIEW_CALENDAR) {
		if (keysym == XKB_KEY_Left) cal_prev_month(st);
		else if (keysym == XKB_KEY_Right) cal_next_month(st);
		else if (keysym == XKB_KEY_t || keysym == XKB_KEY_T) {
			cal_set_today(st);
			st->want_redraw = true;
		}
		return;
	}

	if (st->active_view == VIEW_NOTIFICATIONS) {
		notif_key(st, keysym);
		return;
	}

	if (st->active_view == VIEW_QUICK_SETTINGS) {
		if ((keysym == XKB_KEY_m || keysym == XKB_KEY_M) && audio_has_mic(&st->audio)) {
			audio_toggle_source_mute(&st->audio);
			st->want_redraw = true;
			return;
		}
		int ids[96];
		int n = 0;
		ids[n++] = 251;
		ids[n++] = 401;
		if (audio_has_mic(&st->audio)) ids[n++] = 403;
		ids[n++] = 402;
		n += qs_audio_focus_ids(st, ids + n, (int)(sizeof(ids) / sizeof(ids[0])) - n);

		if (keysym == XKB_KEY_Down || keysym == XKB_KEY_Tab ||
		    keysym == XKB_KEY_Up || keysym == XKB_KEY_ISO_Left_Tab) {
			bool back = (keysym == XKB_KEY_Up || keysym == XKB_KEY_ISO_Left_Tab);
			int idx = -1;
			for (int i = 0; i < n; i++) {
				if (ids[i] == st->qs_focus) { idx = i; break; }
			}
			if (idx < 0) idx = back ? n - 1 : 0;
			else idx = back ? (idx + n - 1) % n : (idx + 1) % n;
			st->qs_focus = ids[idx];
			qs_scroll_focus_into_view(st);
			st->want_redraw = true;
			return;
		}
		if (keysym == XKB_KEY_Left || keysym == XKB_KEY_Right) {
			int d = (keysym == XKB_KEY_Right) ? 5 : -5;
			if (st->qs_focus == 401) {
				ipc_set_volume(&st->qs, st->qs.vol_pct + d);
				st->want_redraw = true;
			} else if (st->qs_focus == 403 && audio_has_mic(&st->audio)) {
				int di = audio_default_index(&st->audio, AUDIO_INPUT);
				int np = (di >= 0 ? st->audio.sources[di].vol_pct : 0) + d;
				if (np < 0) np = 0;
				if (np > 100) np = 100;
				audio_set_source_volume(&st->audio, np);
				st->want_redraw = true;
			} else if (st->qs_focus == 402) {
				ipc_set_brightness(&st->qs, &st->wm, st->qs.bright_pct + d);
				st->want_redraw = true;
			}
			return;
		}
		if (keysym == XKB_KEY_Return || keysym == XKB_KEY_KP_Enter || keysym == XKB_KEY_space) {
			if (st->qs_focus == 251) {
				dock_cycle_mode(st);
			} else if (st->qs_focus == 401) {
				ipc_toggle_mute(&st->qs);
				st->want_redraw = true;
			} else if (st->qs_focus == 403 && audio_has_mic(&st->audio)) {
				audio_toggle_source_mute(&st->audio);
				st->want_redraw = true;
			} else if (st->qs_focus >= QS_ID_OUT_SELECT) {
				qs_audio_activate(st, st->qs_focus);
				qs_scroll_focus_into_view(st);
			}
		}
	}
}

/* ---------- 6. Bottom-Right Quarter-Circle Corner Dock ---------- */

/* Compute subtle cursor-tracking target offset (dx, dy) from resting dot center.
 * Vector is anchored at the active monitor's bottom-right corner so:
 *   - Top-left cursor     -> shifts subtly up-left   (dx < 0, dy < 0)
 *   - Bottom-left cursor  -> shifts subtly left      (dx < 0, dy ~ 0)
 *   - Top-right cursor    -> shifts subtly up        (dx ~ 0, dy < 0)
 *   - Cursor on corner    -> settles cleanly at rest (dx = 0, dy = 0)
 * Magnitude saturates smoothly and is strictly clamped within DOCK_DOT_MAX_SHIFT
 * and well inside the R=48px quarter-circle border arc. */
void dock_compute_dot_target(float cursor_x, float cursor_y,
                             float out_x, float out_y,
                             float out_w, float out_h,
                             float *out_dx, float *out_dy)
{
	float dx = 0.0f, dy = 0.0f;
	if (out_w > 0.0f && out_h > 0.0f) {
		float corner_x = out_x + out_w;
		float corner_y = out_y + out_h;
		float vx = cursor_x - corner_x;
		float vy = cursor_y - corner_y;
		float dist = hypotf(vx, vy);
		if (dist > 2.0f) {
			float mag = DOCK_DOT_MAX_SHIFT * (dist / (dist + 140.0f));
			if (mag > DOCK_DOT_MAX_SHIFT)
				mag = DOCK_DOT_MAX_SHIFT;
			dx = (vx / dist) * mag;
			dy = (vy / dist) * mag;
		}
	}

	/* Safety clamp so the coral dot never clips the curved arc or screen edges */
	float len = hypotf(dx, dy);
	if (len > DOCK_DOT_MAX_SHIFT && len > 0.0001f) {
		dx = (dx / len) * DOCK_DOT_MAX_SHIFT;
		dy = (dy / len) * DOCK_DOT_MAX_SHIFT;
	}
	float max_edge = DOCK_DOT_REST_OFFSET - DOCK_DOT_RADIUS - 4.0f;
	if (dx > max_edge) dx = max_edge;
	if (dy > max_edge) dy = max_edge;
	/* Ensure distance from bottom-right corner (0,0) stays strictly inside arc */
	float rel_x = -DOCK_DOT_REST_OFFSET + dx;
	float rel_y = -DOCK_DOT_REST_OFFSET + dy;
	float max_r = DOCK_COLLAPSED_RADIUS - DOCK_DOT_RADIUS - 3.0f;
	float r_now = hypotf(rel_x, rel_y);
	if (r_now > max_r && r_now > 0.0001f) {
		float scale = max_r / r_now;
		rel_x *= scale;
		rel_y *= scale;
		dx = rel_x + DOCK_DOT_REST_OFFSET;
		dy = rel_y + DOCK_DOT_REST_OFFSET;
	}

	if (out_dx) *out_dx = dx;
	if (out_dy) *out_dy = dy;
}

void dock_update_cursor_global(shell_state_t *st, float cursor_x, float cursor_y,
                               float out_x, float out_y, float out_w, float out_h)
{
	if (!st) return;
	dock_compute_dot_target(cursor_x, cursor_y, out_x, out_y, out_w, out_h,
	                        &st->dock_dot_target_dx, &st->dock_dot_target_dy);
}

bool dock_dot_step(shell_state_t *st, float alpha)
{
	if (!st || st->dock_hidden || st->dock_expanded)
		return false;
	if (alpha < 0.05f) alpha = 0.05f;
	if (alpha > 1.0f) alpha = 1.0f;

	float diff_x = st->dock_dot_target_dx - st->dock_dot_dx;
	float diff_y = st->dock_dot_target_dy - st->dock_dot_dy;
	if (hypotf(diff_x, diff_y) < 0.08f) {
		st->dock_dot_dx = st->dock_dot_target_dx;
		st->dock_dot_dy = st->dock_dot_target_dy;
	} else {
		st->dock_dot_dx += diff_x * alpha;
		st->dock_dot_dy += diff_y * alpha;
	}

	float ddx = st->dock_dot_dx - st->dock_dot_drawn_dx;
	float ddy = st->dock_dot_dy - st->dock_dot_drawn_dy;
	if (!st->dock_dot_has_drawn || hypotf(ddx, ddy) >= DOCK_DOT_REDRAW_EPS) {
		st->want_dock_redraw = true;
		return true;
	}
	return false;
}

void dock_mark_dot_drawn(shell_state_t *st)
{
	if (!st) return;
	st->dock_dot_drawn_dx = st->dock_dot_dx;
	st->dock_dot_drawn_dy = st->dock_dot_dy;
	st->dock_dot_has_drawn = true;
}

int dock_visible_count(const shell_state_t *st)
{
	if (!st) return 0;
	int n = st->dock_entry_count > 0 ? st->dock_entry_count : st->dock_item_count;
	if (n <= 0) return 0;
	return n < DOCK_VISIBLE_SLOTS ? n : DOCK_VISIBLE_SLOTS;
}

int dock_item_for_slot(const shell_state_t *st, int slot)
{
	if (!st) return -1;
	int n = st->dock_entry_count > 0 ? st->dock_entry_count : st->dock_item_count;
	if (n <= 0) return -1;
	int vis = dock_visible_count(st);
	if (slot < 0 || slot >= vis)
		return -1;
	if (n <= DOCK_VISIBLE_SLOTS)
		return slot;
	int idx = (st->dock_scroll + slot) % n;
	if (idx < 0)
		idx += n;
	return idx;
}

void dock_expanded_geometry(const shell_state_t *st, int *out_w, int *out_h,
                            float *out_fan_r, float *out_orbit_r)
{
	(void)st;
	/* STRICTLY FIXED compact revolver-magazine geometry regardless of pinned count! */
	if (out_w) *out_w = DOCK_EXPANDED_SIZE;
	if (out_h) *out_h = DOCK_EXPANDED_SIZE;
	if (out_fan_r) *out_fan_r = DOCK_EXPANDED_RADIUS;
	if (out_orbit_r) *out_orbit_r = DOCK_ORBIT_RADIUS;
}

/* Compute fixed orb center (ox, oy) and orb radius for visible revolver slot (0..vis-1)
 * along the fixed r=104px Q2 arc inside the fixed 164x164 (R=152px) fan.
 * Mathematical Q2 spans 90..180 deg (90=up, 180=left); in screen coords:
 * x = bw + r * cos(rad), y = bh - r * sin(rad).
 * Slot 0 is leftmost (largest angle), slot vis-1 is topmost (smallest angle),
 * matching ae3f158 spacing (169.0, 146.5, 123.5, 101.0) so "Move Left" visually
 * moves counter-clockwise/left and "Move Right" moves up/right! */
static void dock_orb_pos(int slot, int vis_count, int bw, int bh,
                         float *ox, float *oy, float *out_r)
{
	static const float ANG1[1] = { 135.0f };
	static const float ANG2[2] = { 146.5f, 123.5f };
	static const float ANG3[3] = { 158.0f, 135.0f, 112.0f };
	static const float ANG4[4] = { 169.0f, 146.5f, 123.5f, 101.0f };

	if (vis_count < 1) vis_count = 1;
	if (vis_count > DOCK_VISIBLE_SLOTS) vis_count = DOCK_VISIBLE_SLOTS;
	if (slot < 0) slot = 0;
	if (slot >= vis_count) slot = vis_count - 1;

	float deg = 135.0f;
	switch (vis_count) {
	case 1: deg = ANG1[slot]; break;
	case 2: deg = ANG2[slot]; break;
	case 3: deg = ANG3[slot]; break;
	default: deg = ANG4[slot]; break;
	}

	float rad = deg * (float)M_PI / 180.0f;
	float r = DOCK_ORBIT_RADIUS;
	if (ox) *ox = (float)bw + r * cosf(rad);
	if (oy) *oy = (float)bh - r * sinf(rad);
	if (out_r) *out_r = DOCK_ORB_RADIUS;
}

void dock_orb_position(const shell_state_t *st, int slot, int buf_w, int buf_h,
                       float *ox, float *oy, float *out_r)
{
	int vis = dock_visible_count(st);
	dock_orb_pos(slot, vis > 0 ? vis : 1, buf_w, buf_h, ox, oy, out_r);
}

bool dock_point_in_ctx_menu(const shell_state_t *st, int x, int y)
{
	if (!st || !st->dock_ctx.open) return false;
	return dock_ctx_point_in(&st->dock_ctx, x, y);
}

int dock_ctx_hit_row(const shell_state_t *st, int x, int y)
{
	if (!st || !st->dock_ctx.open) return -1;
	return dock_ctx_hit_test(&st->dock_ctx, x, y);
}

static void dock_open_ctx_menu(shell_state_t *st, int item_idx, int click_x, int click_y,
                               int buf_w, int buf_h)
{
	if (!st || item_idx < 0 || item_idx >= st->dock_entry_count) return;
	dock_build_ctx_menu(&st->dock_ctx, &st->dock_entries[item_idx], item_idx,
	                    st->dock_pinned_count, st->dock_mode,
	                    click_x, click_y, buf_w, buf_h);
	sync_legacy_ctx_fields(st);
	st->want_dock_redraw = true;
}

static void dock_close_ctx_menu(shell_state_t *st)
{
	if (!st) return;
	if (st->dock_ctx.open || st->dock_ctx_open) {
		st->dock_ctx.open = false;
		st->dock_ctx.entry_idx = -1;
		st->dock_ctx.hover_row = -1;
		sync_legacy_ctx_fields(st);
		st->want_dock_redraw = true;
	}
}

void dock_execute_entry_click(shell_state_t *st, int entry_idx, uint32_t button)
{
	if (!st || entry_idx < 0 || entry_idx >= st->dock_entry_count) return;
	const dock_entry_t *e = &st->dock_entries[entry_idx];
	dock_click_plan_t plan;
	dock_decide_click_action(e, st->wm.ws, button, &plan);

	switch (plan.action) {
	case DOCK_ACT_OPEN_VIEW:
		st->want_open_view = (shell_view_t)plan.open_view;
		break;
	case DOCK_ACT_LAUNCH:
		if (plan.cmd[0]) {
			ipc_spawn_cmd(plan.cmd);
			if (plan.start_bounce && plan.app_id[0]) {
				snprintf(st->vdock.bounce_app, sizeof(st->vdock.bounce_app), "%s", plan.app_id);
				st->vdock.bounce_start_ms = shell_now_ms();
				st->want_dock_redraw = true;
			}
		}
		break;
	case DOCK_ACT_FOCUS_WIN:
		if (!ipc_wm_focus_window(plan.target_win_id) && e->cmd[0]) {
			ipc_spawn_cmd(e->cmd);
		}
		break;
	case DOCK_ACT_FOCUS_APP: {
		char cmd[96];
		snprintf(cmd, sizeof(cmd), "focus app %s", plan.app_id);
		if (!ipc_wm_send_cmd(cmd, NULL, 0) && plan.cmd[0])
			ipc_spawn_cmd(plan.cmd);
		break;
	}
	case DOCK_ACT_MINIMIZE_WIN:
		(void)ipc_wm_minimize_window(plan.target_win_id, "toggle");
		break;
	default:
		break;
	}
}

void dock_execute_ctx_row(shell_state_t *st, int row_idx)
{
	if (!st || !st->dock_ctx.open) return;
	if (row_idx < 0 || row_idx >= st->dock_ctx.row_count) return;
	const dock_ctx_row_t *r = &st->dock_ctx.rows[row_idx];
	if (!r->enabled) return;

	int idx = st->dock_ctx.entry_idx;
	dock_ctx_action_t act = r->action;
	const dock_entry_t *e = (idx >= 0 && idx < st->dock_entry_count) ? &st->dock_entries[idx] : NULL;

	switch (act) {
	case DOCK_CTX_LAUNCH:
		if (e) {
			if (e->open_view != VIEW_NONE) {
				st->want_open_view = (shell_view_t)e->open_view;
			} else if (e->cmd[0]) {
				ipc_spawn_cmd(e->cmd);
				snprintf(st->vdock.bounce_app, sizeof(st->vdock.bounce_app), "%s", e->id);
				st->vdock.bounce_start_ms = shell_now_ms();
			}
		}
		dock_close_ctx_menu(st);
		if (st->dock_mode == DOCK_MODE_CORNER) dock_collapse(st, false);
		break;
	case DOCK_CTX_FOCUS:
		if (e) {
			if (e->focused && e->win_count > 1) {
				dock_execute_entry_click(st, idx, BTN_CODE_LEFT);
			} else if (e->win_count > 0 && e->win_ids[0] != 0) {
				ipc_wm_focus_window(e->win_ids[0]);
			} else {
				char cmd[96];
				snprintf(cmd, sizeof(cmd), "focus app %s", e->id);
				ipc_wm_send_cmd(cmd, NULL, 0);
			}
		}
		dock_close_ctx_menu(st);
		if (st->dock_mode == DOCK_MODE_CORNER) dock_collapse(st, false);
		break;
	case DOCK_CTX_CLOSE:
		if (e && e->win_count > 0) {
			uint64_t wid = e->focused_win_id ? e->focused_win_id : e->win_ids[0];
			if (wid != 0) ipc_wm_close_window(wid);
		}
		dock_close_ctx_menu(st);
		break;
	case DOCK_CTX_MOVE_PREV:
		if (e && e->pinned && e->pin_index > 0) {
			if (dock_config_move(&st->dock_cfg, e->pin_index, -1)) {
				dock_config_save(&st->dock_cfg);
				dock_rebuild_entries(st);
			}
		}
		dock_close_ctx_menu(st);
		break;
	case DOCK_CTX_MOVE_NEXT:
		if (e && e->pinned && e->pin_index >= 0 && e->pin_index + 1 < st->dock_pinned_count) {
			if (dock_config_move(&st->dock_cfg, e->pin_index, +1)) {
				dock_config_save(&st->dock_cfg);
				dock_rebuild_entries(st);
			}
		}
		dock_close_ctx_menu(st);
		break;
	case DOCK_CTX_PIN:
		if (e && !e->pinned) {
			if (dock_config_pin(&st->dock_cfg, e->id)) {
				dock_config_save(&st->dock_cfg);
				dock_rebuild_entries(st);
				if (st->active_view == VIEW_APP_MENU) st->want_redraw = true;
			}
		}
		dock_close_ctx_menu(st);
		break;
	case DOCK_CTX_UNPIN:
		if (e && e->pinned) {
			if (dock_config_unpin(&st->dock_cfg, e->id)) {
				dock_config_save(&st->dock_cfg);
				dock_rebuild_entries(st);
				if (st->active_view == VIEW_APP_MENU) st->want_redraw = true;
			}
		}
		dock_close_ctx_menu(st);
		break;
	case DOCK_CTX_MODE_CORNER:
		dock_set_mode(st, DOCK_MODE_CORNER);
		break;
	case DOCK_CTX_MODE_VERTICAL:
		dock_set_mode(st, DOCK_MODE_VERTICAL);
		break;
	case DOCK_CTX_MODE_OFF:
		dock_set_mode(st, DOCK_MODE_OFF);
		break;
	default:
		dock_close_ctx_menu(st);
		break;
	}
}

/* Draw subtle inner-arc revolver chamber pips at r=64px when more apps exist
 * than fit in the fixed DOCK_VISIBLE_SLOTS (4) chamber window. */
static void dock_render_revolver_pips(const shell_state_t *st, ui_surface_t *s,
                                      const curve_theme_t *t)
{
	int count = st->dock_entry_count;
	if (count <= DOCK_VISIBLE_SLOTS)
		return;

	float cx = (float)s->width;
	float cy = (float)s->height;
	float r_ind = 64.0f;
	float ang_start = 166.0f;
	float ang_end = 104.0f;
	int scroll = st->dock_scroll % count;
	if (scroll < 0) scroll += count;

	int pip_count = (count <= 16) ? count : 16;
	for (int p = 0; p < pip_count; p++) {
		float frac = (pip_count > 1) ? ((float)p / (float)(pip_count - 1)) : 0.5f;
		float deg = ang_start - (ang_start - ang_end) * frac;
		float rad = deg * (float)M_PI / 180.0f;
		float px = cx + r_ind * cosf(rad);
		float py = cy - r_ind * sinf(rad);

		bool is_lead = false;
		bool in_win = false;
		if (count <= 16) {
			int dist = (p - scroll + count) % count;
			is_lead = (dist == 0);
			in_win = (dist < DOCK_VISIBLE_SLOTS);
		} else {
			int lead_pip = (scroll * pip_count) / count;
			is_lead = (p == lead_pip);
			for (int k = 0; k < DOCK_VISIBLE_SLOTS; k++) {
				int item = (scroll + k) % count;
				int mapped = (item * pip_count) / count;
				if (mapped == p) {
					in_win = true;
					break;
				}
			}
		}

		float pr = is_lead ? 2.4f : (in_win ? 1.9f : 1.35f);
		uint32_t col = in_win ? t->accent : t->text_muted;
		ui_fill_circle(s, px, py, pr, col);
	}
}

void dock_render(const shell_state_t *st, ui_surface_t *s, const ui_fonts_t *f)
{
	if (!st || !s) return;
	if (st->dock_mode == DOCK_MODE_VERTICAL) {
		vdock_render(st, s, f);
		return;
	}

	const curve_theme_t *t = shell_state_theme(st);
	float cx = (float)s->width;
	float cy = (float)s->height;

	ui_clear(s, 0x00000000u);

	if (st->dock_mode == DOCK_MODE_OFF || st->dock_hidden)
		return;

	if (!st->dock_expanded) {
		/* Collapsed quarter-circle corner dock tucked flush against bottom-right screen edge */
		ui_fill_sector_q2(s, cx, cy, DOCK_COLLAPSED_RADIUS, t->bg_surface);
		ui_stroke_arc_q2(s, cx, cy, DOCK_COLLAPSED_RADIUS - 0.5f, 1.0f, t->border, false);
		float dot_x = cx - DOCK_DOT_REST_OFFSET + st->dock_dot_dx;
		float dot_y = cy - DOCK_DOT_REST_OFFSET + st->dock_dot_dy;
		ui_fill_circle(s, dot_x, dot_y, DOCK_DOT_RADIUS, t->accent);
		return;
	}

	/* Expanded state: STRICT FIXED 152px translucent Q2 revolver-magazine radial fan */
	ui_fill_sector_q2(s, cx, cy, DOCK_EXPANDED_RADIUS, t->bg_shell);
	ui_stroke_arc_q2(s, cx, cy, DOCK_EXPANDED_RADIUS - 0.6f, 1.2f, t->border, false);

	/* Dashed orbital guide ring at r=104px */
	ui_stroke_arc_q2(s, cx, cy, DOCK_ORBIT_RADIUS, 1.4f, t->accent_border, true);

	/* Inner quarter-hub seamlessly matching collapsed quarter-circle (R=48px) */
	ui_fill_sector_q2(s, cx, cy, DOCK_COLLAPSED_RADIUS, t->bg_surface);
	ui_stroke_arc_q2(s, cx, cy, DOCK_COLLAPSED_RADIUS - 0.5f, 1.0f, t->border, false);
	ui_fill_circle(s, cx - DOCK_DOT_REST_OFFSET, cy - DOCK_DOT_REST_OFFSET,
	               DOCK_DOT_RADIUS, t->accent);

	/* Subtle inner-arc revolver chamber indicator when entry_count > DOCK_VISIBLE_SLOTS */
	dock_render_revolver_pips(st, s, t);

	int count = st->dock_entry_count;
	int vis = dock_visible_count(st);

	if (count == 0 && f && f->sans_sm) {
		const char *l1 = "Pin apps";
		const char *l2 = "in App Menu";
		int w1 = ui_measure_text(f->sans_sm, l1);
		int w2 = ui_measure_text(f->sans_sm, l2);
		ui_draw_text(s, f->sans_sm, s->width - w1 - 24, s->height - 102,
		             t->text_muted, l1);
		ui_draw_text(s, f->sans_sm, s->width - w2 - 14, s->height - 86,
		             t->text_muted, l2);
	}

	/* Fixed-size chamber orbs (at most DOCK_VISIBLE_SLOTS = 4) rotating via dock_scroll.
	 * Draw hovered orb second so smooth hover pop renders crisply above neighbors! */
	for (int pass = 0; pass < 2; pass++) {
		for (int slot = 0; slot < vis; slot++) {
			int idx = dock_item_for_slot(st, slot);
			if (idx < 0 || idx >= count)
				continue;
			const dock_entry_t *e = &st->dock_entries[idx];
			bool hovered = (!st->dock_ctx.open && st->dock_hover_idx == idx) ||
			               (st->dock_ctx.open && st->dock_ctx.entry_idx == idx);
			if ((pass == 0 && hovered) || (pass == 1 && !hovered))
				continue;

			float ox = 0.0f, oy = 0.0f, orb_r = DOCK_ORB_RADIUS;
			dock_orb_pos(slot, vis, s->width, s->height, &ox, &oy, &orb_r);

			/* Smooth hover pop magnification inside the fixed 164x164 revolver fan */
			float draw_r = hovered ? (orb_r + 2.2f) : orb_r;
			bool focused = e->focused ||
			               (e->open_view == VIEW_NONE && st->wm.focused_app[0] &&
			                dock_app_id_matches(st->wm.focused_app, e->id));
			bool running = e->running || focused ||
			               (e->open_view == VIEW_NONE && ipc_wm_app_is_running(&st->wm, e->id));

			const dock_icon_bitmap_t *bmp = dock_icon_get(e->icon_name, e->id);

			uint32_t bg = (bmp && bmp->pixels)
			                  ? (hovered ? t->bg_surface_hover : t->bg_surface)
			                  : (hovered ? t->accent : t->bg_surface);
			uint32_t fg = hovered ? t->on_accent : t->text_primary;
			uint32_t ring = (focused || hovered) ? t->accent : t->border;

			ui_fill_circle(s, ox, oy, draw_r, bg);
			ui_stroke_circle(s, ox, oy, draw_r, (focused || hovered) ? 2.0f : 1.0f, ring);

			if (bmp && bmp->pixels) {
				int isz = hovered ? 24 : 20;
				int ix = (int)roundf(ox - (float)isz * 0.5f);
				int iy = (int)roundf(oy - (float)isz * 0.5f);
				ui_blit_rgba_scaled(s, ix, iy, isz, isz, bmp->pixels, bmp->width, bmp->height,
				                    1.0f, 0, 0);
			} else if (f && f->icon) {
				ui_draw_glyph_centered(s, f->icon, ox, oy, fg, e->glyph ? e->glyph : PB_APP_GRID);
			}

			/* Crisp #EA8383 coral running/focused indicator dot inward toward hub */
			if (running) {
				float dx = cx - ox, dy = cy - oy;
				float len = sqrtf(dx * dx + dy * dy);
				if (len > 1.0f) {
					float dot_x = ox + (dx / len) * (orb_r + 7.5f);
					float dot_y = oy + (dy / len) * (orb_r + 7.5f);
					if (focused) {
						/* Bright focused #EA8383 coral indicator with subtle highlight core */
						ui_fill_circle(s, dot_x, dot_y, 3.2f, t->accent);
						ui_fill_circle(s, dot_x, dot_y, 1.2f, t->text_primary);
					} else {
						/* Standard running #EA8383 coral indicator dot */
						ui_fill_circle(s, dot_x, dot_y, 2.4f, t->accent);
					}
				}
			}
		}
	}

	/* Compact Matte-Dark tooltip pill for hovered orb (hidden while context menu is open) */
	if (!st->dock_ctx.open && f && f->sans_sm &&
	    st->dock_hover_idx >= 0 && st->dock_hover_idx < count) {
		const dock_entry_t *he = &st->dock_entries[st->dock_hover_idx];
		char lbl[80];
		if (he->running && he->win_count > 1)
			snprintf(lbl, sizeof(lbl), "%s (%d)", he->label, he->win_count);
		else
			snprintf(lbl, sizeof(lbl), "%s", he->label);
		int lw = ui_measure_text(f->sans_sm, lbl);
		int pw = lw + 16;
		int ph = 22;
		int px = 4;
		int py = 4;
		if (pw > s->width - 8) pw = s->width - 8;
		ui_fill_round_rect(s, (float)px, (float)py, (float)pw, (float)ph, 7.0f, t->bg_popover);
		ui_stroke_round_rect(s, (float)px, (float)py, (float)pw, (float)ph, 7.0f, 1.0f, t->accent_border);
		ui_draw_text_ellipsize(s, f->sans_sm, px + 8, py + 15, pw - 16, t->text_primary, lbl);
	}

	/* Compact Matte-Dark right-click context menu */
	if (st->dock_ctx.open && f) {
		dock_ctx_render(&st->dock_ctx, s, f, t);
	}
}

bool dock_hit_orb(const shell_state_t *st, int x, int y, int buf_w, int buf_h, int *out_slot)
{
	if (!st) {
		if (out_slot) *out_slot = -1;
		return false;
	}
	int vis = dock_visible_count(st);
	for (int slot = 0; slot < vis; slot++) {
		float ox = 0.0f, oy = 0.0f, orb_r = DOCK_ORB_RADIUS;
		dock_orb_pos(slot, vis, buf_w, buf_h, &ox, &oy, &orb_r);
		float hit_r = orb_r + 2.5f;
		float odx = (float)x - ox;
		float ody = (float)y - oy;
		if (odx * odx + ody * ody <= hit_r * hit_r) {
			if (out_slot) *out_slot = slot;
			return true;
		}
	}
	if (out_slot) *out_slot = -1;
	return false;
}

void dock_collapse(shell_state_t *st, bool require_leave_rearm)
{
	if (!st) return;
	if (st->dock_mode == DOCK_MODE_VERTICAL) {
		if (st->dock_ctx.open) dock_close_ctx_menu(st);
		st->vdock.hovered = false;
		st->vdock.hover_idx = -1;
		st->vdock.pressed = false;
		st->vdock.pressed_idx = -1;
		if (st->vdock.wants_hide) {
			st->vdock.revealed = false;
		}
		st->want_dock_redraw = true;
		return;
	}
	if (require_leave_rearm)
		st->dock_rearm_leave = true;
	if (st->dock_expanded || st->dock_hover_idx != -1 || st->dock_ctx.open) {
		st->dock_expanded = false;
		st->dock_hover_idx = -1;
		dock_close_ctx_menu(st);
		st->dock_dot_has_drawn = false;
		st->want_dock_redraw = true;
	}
}

static void vdock_pointer_move_impl(shell_state_t *st, int x, int y, int buf_w, int buf_h)
{
	vdock_state_t *vd = &st->vdock;
	uint64_t now = shell_now_ms();

	if (st->dock_ctx.open) {
		int row = dock_ctx_hit_test(&st->dock_ctx, x, y);
		if (row != st->dock_ctx.hover_row) {
			st->dock_ctx.hover_row = row;
			sync_legacy_ctx_fields(st);
			st->want_dock_redraw = true;
		}
		vd->hovered = true;
		vd->revealed = true;
		vd->leave_ms = 0;
		return;
	}

	/* Hot-edge reveal immediately when cursor touches right edge while tucked */
	if (vd->wants_hide && !vd->revealed) {
		if (x >= buf_w - VDOCK_HOT_EDGE_W - 2) {
			vd->revealed = true;
			vd->hovered = true;
			vd->leave_ms = 0;
			vd->ptr_y = (float)y;
			ipc_wm_get_status(&st->wm);
			dock_refresh_windows(st);
			st->want_dock_redraw = true;
		}
		return;
	}

	vdock_layout_t lay;
	vdock_compute_layout(st->dock_entries, st->dock_entry_count, st->dock_pinned_count,
	                     vd, buf_w, buf_h, now, &lay);

	int active_x0 = lay.pill_x - (int)roundf(VDOCK_ICON_BASE * (VDOCK_MAX_MAG - 1.0f)) - 12;
	bool in_band = (x >= active_x0 && x <= buf_w &&
	                y >= lay.pill_y - 12 && y <= lay.pill_y + lay.pill_h + 12);

	if (in_band) {
		bool was_hov = vd->hovered;
		vd->hovered = true;
		vd->revealed = true;
		vd->leave_ms = 0;
		if (!was_hov || fabsf(vd->ptr_y - (float)y) >= 1.0f) {
			vd->ptr_y = (float)y;
			st->want_dock_redraw = true;
		}
		int hit = vdock_hit_entry(st, x, y, buf_w, buf_h);
		if (hit != vd->hover_idx) {
			vd->hover_idx = hit;
			vd->hover_since_ms = (hit >= 0) ? now : 0;
			st->want_dock_redraw = true;
		}
	} else {
		if (vd->hovered || vd->hover_idx != -1) {
			vd->hovered = false;
			vd->hover_idx = -1;
			vd->hover_since_ms = 0;
			if (vd->wants_hide && vd->leave_ms == 0)
				vd->leave_ms = now;
			st->want_dock_redraw = true;
		}
	}
}

void dock_pointer_move(shell_state_t *st, int x, int y, int buf_w, int buf_h)
{
	if (!st || st->dock_mode == DOCK_MODE_OFF || st->dock_hidden) return;
	st->dock_ptr_x = x;
	st->dock_ptr_y = y;

	if (st->dock_mode == DOCK_MODE_VERTICAL) {
		vdock_pointer_move_impl(st, x, y, buf_w, buf_h);
		return;
	}

	float dx = (float)buf_w - (float)x;
	float dy = (float)buf_h - (float)y;
	float dist = sqrtf(dx * dx + dy * dy);

	if (dx < 0.0f || dy < 0.0f || dist > (DOCK_COLLAPSED_RADIUS + 4.0f)) {
		st->dock_rearm_leave = false;
	}

	if (!st->dock_expanded) {
		if (st->dock_rearm_leave)
			return;
		if (dx >= 0.0f && dy >= 0.0f && dist <= DOCK_COLLAPSED_RADIUS) {
			st->dock_expanded = true;
			dock_close_ctx_menu(st);
			ipc_wm_get_status(&st->wm);
			dock_refresh_windows(st);
			st->want_dock_redraw = true;
		}
		return;
	}

	if (st->dock_ctx.open) {
		int row = dock_ctx_hit_test(&st->dock_ctx, x, y);
		if (row != st->dock_ctx.hover_row) {
			st->dock_ctx.hover_row = row;
			sync_legacy_ctx_fields(st);
			st->want_dock_redraw = true;
		}
		if (!dock_ctx_point_in(&st->dock_ctx, x, y) &&
		    (dx < 0.0f || dy < 0.0f || dist > (DOCK_EXPANDED_RADIUS + 14.0f))) {
			dock_collapse(st, false);
		}
		return;
	}

	if (dx < 0.0f || dy < 0.0f || dist > (DOCK_EXPANDED_RADIUS + 14.0f)) {
		dock_collapse(st, false);
		return;
	}

	int slot = -1;
	int new_hover = -1;
	if (dock_hit_orb(st, x, y, buf_w, buf_h, &slot) && slot >= 0) {
		new_hover = dock_item_for_slot(st, slot);
	}
	if (new_hover != st->dock_hover_idx) {
		st->dock_hover_idx = new_hover;
		st->want_dock_redraw = true;
	}
}

void dock_pointer_leave(shell_state_t *st)
{
	if (!st) return;
	if (st->dock_mode == DOCK_MODE_VERTICAL) {
		if (st->dock_ctx.open) return; /* Stay open while context menu is open */
		st->vdock.hovered = false;
		st->vdock.hover_idx = -1;
		st->vdock.hover_since_ms = 0;
		st->vdock.pressed = false;
		st->vdock.pressed_idx = -1;
		if (st->vdock.wants_hide && st->vdock.leave_ms == 0)
			st->vdock.leave_ms = shell_now_ms();
		st->want_dock_redraw = true;
		return;
	}
	st->dock_rearm_leave = false;
	dock_collapse(st, false);
}

static void vdock_pointer_button_impl(shell_state_t *st, int x, int y, int buf_w, int buf_h,
                                      uint32_t button, bool pressed)
{
	if (!pressed) {
		if (st->vdock.pressed) {
			st->vdock.pressed = false;
			st->vdock.pressed_idx = -1;
			st->want_dock_redraw = true;
		}
		return;
	}

	if (st->dock_ctx.open) {
		if (dock_ctx_point_in(&st->dock_ctx, x, y)) {
			if (button == BTN_CODE_LEFT) {
				int row = dock_ctx_hit_test(&st->dock_ctx, x, y);
				if (row >= 0)
					dock_execute_ctx_row(st, row);
			}
			return;
		}
		dock_close_ctx_menu(st);
		if (button == BTN_CODE_RIGHT) {
			int hit = vdock_hit_entry(st, x, y, buf_w, buf_h);
			if (hit >= 0) {
				dock_open_ctx_menu(st, hit, x, y, buf_w, buf_h);
			}
		}
		return;
	}

	int hit = vdock_hit_entry(st, x, y, buf_w, buf_h);
	if (hit >= 0 && hit < st->dock_entry_count) {
		if (button == BTN_CODE_RIGHT) {
			dock_open_ctx_menu(st, hit, x, y, buf_w, buf_h);
			return;
		}
		st->vdock.pressed = true;
		st->vdock.pressed_idx = hit;
		dock_execute_entry_click(st, hit, button);
		st->want_dock_redraw = true;
		return;
	}
}

void dock_pointer_button(shell_state_t *st, int x, int y, int buf_w, int buf_h,
                         uint32_t button, bool pressed)
{
	if (!st || st->dock_mode == DOCK_MODE_OFF || st->dock_hidden) return;

	if (st->dock_mode == DOCK_MODE_VERTICAL) {
		vdock_pointer_button_impl(st, x, y, buf_w, buf_h, button, pressed);
		return;
	}

	if (!pressed) return;

	if (!st->dock_expanded) {
		/* Clicking anywhere inside the collapsed quarter-circle expands the dock */
		float dx = (float)buf_w - (float)x;
		float dy = (float)buf_h - (float)y;
		if (button == BTN_CODE_LEFT && dx >= 0.0f && dy >= 0.0f &&
		    (dx * dx + dy * dy) <= (DOCK_COLLAPSED_RADIUS + 1.0f) * (DOCK_COLLAPSED_RADIUS + 1.0f)) {
			st->dock_rearm_leave = false;
			st->dock_expanded = true;
			dock_close_ctx_menu(st);
			ipc_wm_get_status(&st->wm);
			dock_refresh_windows(st);
			st->want_dock_redraw = true;
		}
		return;
	}

	/* Handle active right-click context menu first */
	if (st->dock_ctx.open) {
		if (dock_ctx_point_in(&st->dock_ctx, x, y)) {
			if (button == BTN_CODE_LEFT) {
				int row = dock_ctx_hit_test(&st->dock_ctx, x, y);
				if (row >= 0)
					dock_execute_ctx_row(st, row);
			}
			return;
		}
		dock_close_ctx_menu(st);
		/* If user right-clicked a different orb, open its menu immediately */
		if (button == BTN_CODE_RIGHT) {
			int slot = -1;
			if (dock_hit_orb(st, x, y, buf_w, buf_h, &slot) && slot >= 0) {
				int idx = dock_item_for_slot(st, slot);
				if (idx >= 0 && idx < st->dock_entry_count) {
					dock_open_ctx_menu(st, idx, x, y, buf_w, buf_h);
					return;
				}
			}
		}
		return;
	}

	int slot = -1;
	if (dock_hit_orb(st, x, y, buf_w, buf_h, &slot) && slot >= 0) {
		int idx = dock_item_for_slot(st, slot);
		if (idx >= 0 && idx < st->dock_entry_count) {
			if (button == BTN_CODE_RIGHT) {
				dock_open_ctx_menu(st, idx, x, y, buf_w, buf_h);
				return;
			}
			dock_execute_entry_click(st, idx, button);
			dock_collapse(st, false);
			return;
		}
	}

	/* Clicking ANYWHERE except the circular app icon orbs collapses the dock */
	float dx = (float)buf_w - (float)x;
	float dy = (float)buf_h - (float)y;
	bool near_corner = (dx >= 0.0f && dy >= 0.0f &&
	                    (dx * dx + dy * dy) <= (DOCK_COLLAPSED_RADIUS + 4.0f) * (DOCK_COLLAPSED_RADIUS + 4.0f));
	dock_collapse(st, near_corner);
}

void dock_pointer_scroll(shell_state_t *st, int delta_steps)
{
	if (!st || st->dock_mode == DOCK_MODE_OFF || st->dock_hidden || delta_steps == 0)
		return;

	if (st->dock_mode == DOCK_MODE_VERTICAL) {
		if (st->dock_ctx.open) dock_close_ctx_menu(st);
		int sh = vdock_desired_surface_height(st->dock_entry_count, st->dock_pinned_count,
		                                      st->vdock.out_h, st->vdock.bar_h);
		vdock_layout_t lay;
		vdock_compute_layout(st->dock_entries, st->dock_entry_count, st->dock_pinned_count,
		                     &st->vdock, VDOCK_SURF_W, sh, shell_now_ms(), &lay);
		int prev = st->vdock.scroll_px;
		st->vdock.scroll_px += delta_steps * 36;
		if (st->vdock.scroll_px < 0) st->vdock.scroll_px = 0;
		if (st->vdock.scroll_px > lay.max_scroll) st->vdock.scroll_px = lay.max_scroll;
		if (st->vdock.scroll_px != prev)
			st->want_dock_redraw = true;
		return;
	}

	if (!st->dock_expanded)
		return;
	if (st->dock_ctx.open)
		dock_close_ctx_menu(st);
	if (st->dock_entry_count <= DOCK_VISIBLE_SLOTS)
		return;

	st->dock_scroll = (st->dock_scroll + delta_steps) % st->dock_entry_count;
	if (st->dock_scroll < 0)
		st->dock_scroll += st->dock_entry_count;
	st->dock_orbit = (float)st->dock_scroll;

	/* Update hovered item & tooltip immediately if pointer rests over a chamber orb */
	int slot = -1;
	if (dock_hit_orb(st, st->dock_ptr_x, st->dock_ptr_y,
	                 DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE, &slot) && slot >= 0) {
		st->dock_hover_idx = dock_item_for_slot(st, slot);
	} else {
		st->dock_hover_idx = -1;
	}
	st->want_dock_redraw = true;
}

bool dock_key_event(shell_state_t *st, uint32_t keysym)
{
	if (!st || st->dock_mode == DOCK_MODE_OFF || st->dock_hidden)
		return false;

	if (st->dock_mode == DOCK_MODE_VERTICAL) {
		if (keysym == XKB_KEY_Escape && st->dock_ctx.open) {
			dock_close_ctx_menu(st);
			return true;
		}
		if (keysym == XKB_KEY_Up) {
			dock_pointer_scroll(st, -1);
			return true;
		}
		if (keysym == XKB_KEY_Down) {
			dock_pointer_scroll(st, +1);
			return true;
		}
		return false;
	}

	if (!st->dock_expanded)
		return false;

	if (keysym == XKB_KEY_Escape) {
		if (st->dock_ctx.open)
			dock_close_ctx_menu(st);
		else
			dock_collapse(st, false);
		return true;
	}
	if (keysym == XKB_KEY_Left || keysym == XKB_KEY_Up) {
		dock_pointer_scroll(st, -1);
		return true;
	}
	if (keysym == XKB_KEY_Right || keysym == XKB_KEY_Down) {
		dock_pointer_scroll(st, +1);
		return true;
	}
	return false;
}
