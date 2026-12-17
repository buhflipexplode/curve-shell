/* SPDX-License-Identifier: 0BSD */
#include "views.h"
#include "backend.h"
#include "pebble.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* Linux input button codes (BTN_LEFT=272, BTN_RIGHT=273, BTN_MIDDLE=274) */
#define BTN_CODE_LEFT   1u
#define BTN_CODE_MIDDLE 2u
#define BTN_CODE_RIGHT  3u

static const dock_item_t DOCK_ITEMS[DOCK_ITEM_COUNT] = {
	{ "foot",     "Terminal", "foot",          PB_APP_TERMINAL, false },
	{ "firefox",  "Browser",  "firefox",       PB_APP_BROWSER,  false },
	{ "thunar",   "Files",    "thunar",        PB_APP_FILES,    false },
	{ "htop",     "Monitor",  "foot -e htop",  PB_ACTIVITY,     false },
	{ "palette",  "Palette",  "curve-palette", PB_SEARCH,       false },
	{ "netui",    "NetUI",    "foot -e netui", PB_WIFI_4,       false },
	{ "bttui",    "BTTUI",    "foot -e bttui", PB_BLUETOOTH,    false },
	{ "settings", "Settings", NULL,            PB_SETTINGS,     true  },
};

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
	return VIEW_NONE;
}

const char *shell_view_to_name(shell_view_t v)
{
	switch (v) {
	case VIEW_APP_MENU:       return "app-menu";
	case VIEW_WINDOW_MENU:    return "window-menu";
	case VIEW_CALENDAR:       return "calendar";
	case VIEW_QUICK_SETTINGS: return "quick-settings";
	default:                  return "none";
	}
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
		snprintf(reply, cap, "OK view=%s dock=%s\n",
		         shell_view_to_name(st->active_view),
		         st->dock_expanded ? "expanded" : "collapsed");
		return;
	}
	if (strcmp(cmd, "hide") == 0) {
		st->want_dismiss = true;
		snprintf(reply, cap, "OK\n");
		return;
	}
	if (strcmp(cmd, "quit") == 0) {
		if (should_quit) *should_quit = true;
		snprintf(reply, cap, "OK\n");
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

	shell_view_t v = shell_parse_view_name(target);
	if (v == VIEW_NONE) {
		snprintf(reply, cap, "ERR unknown command\n");
		return;
	}

	if (is_toggle && st->active_view == v) {
		st->want_dismiss = true;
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

void shell_state_init(shell_state_t *st)
{
	memset(st, 0, sizeof(*st));
	st->dock_hover_idx = -1;
	st->hover_x = -1;
	st->hover_y = -1;
	cal_set_today(st);
	desktop_apps_load(&st->apps);
	refilter_apps(st);
	ipc_wm_get_status(&st->wm);
	ipc_quick_state_refresh(&st->qs, &st->wm);
}

void shell_state_refresh(shell_state_t *st)
{
	ipc_wm_get_status(&st->wm);
	if (st->active_view == VIEW_QUICK_SETTINGS || st->active_view == VIEW_APP_MENU)
		ipc_quick_state_refresh(&st->qs, &st->wm);
}

void shell_state_open_view(shell_state_t *st, shell_view_t view)
{
	st->active_view = view;
	st->want_dismiss = false;
	st->want_redraw = true;
	st->hover_x = -1;
	st->hover_y = -1;
	st->dragging_vol = false;
	st->dragging_bright = false;

	ipc_wm_get_status(&st->wm);
	if (view == VIEW_APP_MENU) {
		st->search[0] = '\0';
		st->app_scroll = 0;
		st->app_selected = 0;
		desktop_apps_load(&st->apps);
		refilter_apps(st);
		ipc_quick_state_refresh(&st->qs, &st->wm);
	} else if (view == VIEW_WINDOW_MENU) {
		st->win_selected = 0;
	} else if (view == VIEW_CALENDAR) {
		cal_set_today(st);
	} else if (view == VIEW_QUICK_SETTINGS) {
		ipc_quick_state_refresh(&st->qs, &st->wm);
	}
}

const curve_theme_t *shell_state_theme(const shell_state_t *st)
{
	bool light = st->theme_override ? st->theme_override_light : st->wm.theme_light;
	return curve_theme_get(light);
}

/* ---------- Popover Card Geometry ---------- */

#define APP_MENU_W     340
#define APP_MENU_H     348
#define WIN_MENU_W     184
#define WIN_MENU_H     214
#define CAL_MENU_W     288
#define CAL_MENU_H     316
#define QS_MENU_W      300
#define QS_MENU_H      360

void view_card_rect(const shell_state_t *st, int out_w, int out_h,
                    int *x, int *y, int *w, int *h)
{
	int bar_h = st->wm.bar_height > 0 ? st->wm.bar_height : 38;
	int top_y = bar_h + 8;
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
	case VIEW_QUICK_SETTINGS:
		cw = QS_MENU_W;
		ch = QS_MENU_H;
		cx = out_w - cw - 10;
		break;
	default:
		cw = 0;
		ch = 0;
		cx = 0;
		break;
	}

	if (cx < 8) cx = 8;
	if (out_w > 0 && cx + cw > out_w - 8) cx = out_w - cw - 8;
	if (out_h > 0 && top_y + ch > out_h - 8) top_y = out_h - ch - 8;
	if (top_y < 4) top_y = 4;

	if (x) *x = cx;
	if (y) *y = top_y;
	if (w) *w = cw;
	if (h) *h = ch;
}

static bool pt_in(int px, int py, int x, int y, int w, int h)
{
	return px >= x && px < x + w && py >= y && py < y + h;
}

/* ---------- 1. App Menu Popover (340 x 348) ---------- */

static void render_app_menu(const shell_state_t *st, ui_surface_t *s,
                            const ui_fonts_t *f, int ox, int oy)
{
	const curve_theme_t *t = shell_state_theme(st);

	/* Card backdrop + shadow + border */
	ui_draw_shadow_round_rect(s, (float)ox, (float)oy, APP_MENU_W, APP_MENU_H, 12.0f, 10, t->shadow);
	ui_fill_round_rect(s, (float)ox, (float)oy, APP_MENU_W, APP_MENU_H, 12.0f, t->bg_popover);
	ui_stroke_round_rect(s, (float)ox, (float)oy, APP_MENU_W, APP_MENU_H, 12.0f, 1.0f, t->border);

	/* Search input well */
	int sx = ox + 12, sy = oy + 12, sw = APP_MENU_W - 24, sh = 34;
	ui_fill_round_rect(s, (float)sx, (float)sy, (float)sw, (float)sh, 8.0f, t->bg_input);
	ui_stroke_round_rect(s, (float)sx, (float)sy, (float)sw, (float)sh, 8.0f, 1.0f,
	                     st->search[0] ? t->accent_border : t->border);
	ui_draw_glyph_centered(s, f->icon, (float)(sx + 17), (float)(sy + sh / 2),
	                       st->search[0] ? t->accent : t->text_muted, PB_SEARCH);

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
			bool hovered = pt_in(st->hover_x, st->hover_y, cx - ox, cy - oy, card_w, card_h);
			bool selected = (fi == st->app_selected);

			uint32_t bg = (hovered || selected) ? t->bg_surface_hover : t->bg_surface;
			uint32_t bd = selected ? t->accent_border : t->border;
			ui_fill_round_rect(s, (float)cx, (float)cy, (float)card_w, (float)card_h, 9.0f, bg);
			ui_stroke_round_rect(s, (float)cx, (float)cy, (float)card_w, (float)card_h, 9.0f, 1.0f, bd);

			/* Pebble icon badge */
			int bx = cx + 9, by = cy + 10, bs = 32;
			ui_fill_round_rect(s, (float)bx, (float)by, (float)bs, (float)bs, 7.0f,
			                   selected ? t->accent_soft : t->bg_input);
			ui_draw_glyph_centered(s, f->icon, (float)(bx + bs / 2), (float)(by + bs / 2),
			                       selected ? t->accent : t->text_primary, app->glyph);

			/* Name + subtitle */
			int tx = bx + bs + 8;
			int max_tw = cx + card_w - tx - 7;
			ui_draw_text_ellipsize(s, f->sans_bold, tx, cy + 23, max_tw,
			                       t->text_primary, app->name);
			ui_draw_text_ellipsize(s, f->sans_sm, tx, cy + 39, max_tw,
			                       t->text_secondary, app->comment);
		}
	}

	/* Footer divider + uname -r + "All Commands" button */
	int fy = oy + APP_MENU_H - 44;
	ui_fill_rect(s, ox + 12, fy, APP_MENU_W - 24, 1, t->border);

	int ftext_y = fy + 27;
	ui_draw_text_ellipsize(s, f->mono, ox + 14, ftext_y, 190,
	                       t->text_muted, st->qs.kernel_rel);

	int bw = 104, bh = 26;
	int bx = ox + APP_MENU_W - 12 - bw;
	int by = fy + 9;
	bool btn_hov = pt_in(st->hover_x, st->hover_y, bx - ox, by - oy, bw, bh);
	ui_fill_round_rect(s, (float)bx, (float)by, (float)bw, (float)bh, 7.0f,
	                   btn_hov ? t->accent : t->bg_surface);
	ui_stroke_round_rect(s, (float)bx, (float)by, (float)bw, (float)bh, 7.0f, 1.0f,
	                     btn_hov ? t->accent : t->border);
	const char *lbl = "All Commands";
	int lw = ui_measure_text(f->sans_sm, lbl);
	ui_draw_text(s, f->sans_sm, bx + (bw - lw) / 2, by + 17,
	             btn_hov ? t->on_accent : t->text_primary, lbl);
}

static void click_app_menu(shell_state_t *st, int rx, int ry, uint32_t button)
{
	if (button != BTN_CODE_LEFT) return;

	/* Grid cards */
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
			ipc_spawn_cmd(app->exec_cmd);
			st->want_dismiss = true;
			return;
		}
	}

	/* "All Commands" footer button */
	int fy = APP_MENU_H - 44;
	int bw = 104, bh = 26;
	int bx = APP_MENU_W - 12 - bw;
	int by = fy + 9;
	if (pt_in(rx, ry, bx, by, bw, bh)) {
		ipc_spawn_cmd("curve-palette");
		st->want_dismiss = true;
	}
}

/* ---------- 2. Window Actions Dropdown (184 x 214) ---------- */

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

static int win_row_y(int idx)
{
	/* Header takes 32px; rows 0..3 are 32px each + 2px gap; divider at 166; row 4 at 174 */
	if (idx < 4) return 34 + idx * 32;
	return 172;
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
	ui_draw_shadow_round_rect(s, (float)ox, (float)oy, WIN_MENU_W, WIN_MENU_H, 12.0f, 10, t->shadow);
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
		bool hovered = pt_in(st->hover_x, st->hover_y, rx - ox, ry - oy, rw, rh);
		bool active = hovered || (st->hover_x < 0 && st->win_selected == i);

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

/* ---------- 3. Calendar Popover (288 x 316) ---------- */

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
	ui_draw_shadow_round_rect(s, (float)ox, (float)oy, CAL_MENU_W, CAL_MENU_H, 12.0f, 10, t->shadow);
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

	bool h_prev = pt_in(st->hover_x, st->hover_y, prev_x - ox, btn_y - oy, prev_w, btn_h);
	bool h_tod  = pt_in(st->hover_x, st->hover_y, tod_x - ox,  btn_y - oy, tod_w,  btn_h);
	bool h_next = pt_in(st->hover_x, st->hover_y, next_x - ox, btn_y - oy, next_w, btn_h);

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
		bool hovered  = pt_in(st->hover_x, st->hover_y, cx - ox, cy - oy, cw, ch);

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

/* ---------- 4. Quick Settings / Control Center (300 x 360) ---------- */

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

/* Slider track geometry relative to card origin */
#define SLIDER_X       42
#define SLIDER_W      208
#define VOL_ROW_Y     256
#define BRIGHT_ROW_Y  306

static void draw_slider_row(const shell_state_t *st, ui_surface_t *s, const ui_fonts_t *f,
                            int ox, int oy, int row_y, uint32_t icon_cp, bool icon_accent,
                            const char *label, int pct, bool muted)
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

	/* Icon button */
	int ix = ox + 12, iy = ry + 18, isz = 24;
	bool ihov = pt_in(st->hover_x, st->hover_y, ix - ox, iy - oy, isz, isz);
	ui_fill_circle(s, (float)(ix + 12), (float)(iy + 12), 12.0f,
	               ihov ? t->bg_surface_hover : t->bg_surface);
	ui_draw_glyph_centered(s, f->icon, (float)(ix + 12), (float)(iy + 12),
	                       icon_accent ? t->accent : t->text_primary, icon_cp);

	/* Track */
	int tx = ox + SLIDER_X;
	int ty = ry + 27;
	int tw = SLIDER_W + 34;
	int th = 6;
	ui_fill_round_rect(s, (float)tx, (float)ty, (float)tw, (float)th, 3.0f, t->bg_surface);

	int fill_w = (tw * pct) / 100;
	if (fill_w < 6 && pct > 0) fill_w = 6;
	if (fill_w > 0) {
		ui_fill_round_rect(s, (float)tx, (float)ty, (float)fill_w, (float)th, 3.0f,
		                   muted ? t->text_muted : t->accent);
	}

	/* Knob */
	float kx = (float)tx + (float)tw * ((float)pct / 100.0f);
	float ky = (float)ty + 3.0f;
	ui_fill_circle(s, kx, ky, 7.0f, muted ? t->text_muted : t->accent);
	ui_fill_circle(s, kx, ky, 3.0f, t->on_accent);
}

static void render_quick_settings(const shell_state_t *st, ui_surface_t *s,
                                  const ui_fonts_t *f, int ox, int oy)
{
	const curve_theme_t *t = shell_state_theme(st);
	ui_draw_shadow_round_rect(s, (float)ox, (float)oy, QS_MENU_W, QS_MENU_H, 12.0f, 10, t->shadow);
	ui_fill_round_rect(s, (float)ox, (float)oy, QS_MENU_W, QS_MENU_H, 12.0f, t->bg_popover);
	ui_stroke_round_rect(s, (float)ox, (float)oy, QS_MENU_W, QS_MENU_H, 12.0f, 1.0f, t->border);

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
		bool hov = pt_in(st->hover_x, st->hover_y, bx - ox, by - oy, 26, 26);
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
		bool hov = pt_in(st->hover_x, st->hover_y, tx - ox, ty - oy, tw, th);

		uint32_t bg = tiles[i].active ? (hov ? t->accent_hover : t->accent) :
		              (hov ? t->bg_surface_hover : t->bg_surface);
		uint32_t bd = tiles[i].active ? t->accent : t->border;
		uint32_t fg1 = tiles[i].active ? t->on_accent : t->text_primary;
		uint32_t fg2 = tiles[i].active ? t->on_accent : t->text_secondary;

		ui_fill_round_rect(s, (float)tx, (float)ty, (float)tw, (float)th, 10.0f, bg);
		ui_stroke_round_rect(s, (float)tx, (float)ty, (float)tw, (float)th, 10.0f, 1.0f, bd);

		ui_draw_glyph_centered(s, f->icon_lg, (float)(tx + 22), (float)(ty + th / 2),
		                       fg1, tiles[i].glyph);
		ui_draw_text_ellipsize(s, f->sans_bold, tx + 40, ty + 23, tw - 46, fg1, tiles[i].title);
		ui_draw_text_ellipsize(s, f->sans_sm,   tx + 40, ty + 39, tw - 46, fg2, tiles[i].sub);
	}

	/* Divider above sliders */
	ui_fill_rect(s, ox + 12, oy + 244, QS_MENU_W - 24, 1, t->border);

	/* Volume slider */
	uint32_t vol_ic = st->qs.vol_muted ? PB_VOLUME_MUTE :
	                  (st->qs.vol_pct >= 66 ? PB_VOLUME_HIGH :
	                   (st->qs.vol_pct >= 30 ? PB_VOLUME_MED : PB_VOLUME_LOW));
	draw_slider_row(st, s, f, ox, oy, VOL_ROW_Y, vol_ic, !st->qs.vol_muted,
	                "Volume", st->qs.vol_pct, st->qs.vol_muted);

	/* Brightness slider */
	uint32_t br_ic = st->qs.bright_pct >= 66 ? PB_BRIGHTNESS_HIGH :
	                 (st->qs.bright_pct >= 35 ? PB_BRIGHTNESS_MED : PB_BRIGHTNESS_LOW);
	draw_slider_row(st, s, f, ox, oy, BRIGHT_ROW_Y, br_ic, true,
	                st->qs.bright_hw ? "Brightness" : "Brightness (Scrim)",
	                st->qs.bright_pct, false);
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
		return;
	}

	/* Top power buttons */
	if (button == BTN_CODE_LEFT) {
		int ux = 12, uy = 12, uw = QS_MENU_W - 24;
		for (int i = 0; i < 5; i++) {
			int bx = ux + uw - 8 - (5 - i) * 29 + 2;
			int by = uy + 8;
			if (pt_in(rx, ry, bx, by, 26, 26)) {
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
		if (pt_in(rx, ry, tx, ty, tw, th)) {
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
			} else if (i == 3) { /* Quiet/DND */
				ipc_toggle_dnd(&st->qs);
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
			} else if (i == 5) { /* Theme */
				ipc_wm_send_cmd("theme toggle", NULL, 0);
				if (!ipc_wm_get_status(&st->wm))
					st->wm.theme_light = !st->wm.theme_light;
				st->theme_override = false;
				st->want_redraw = true;
				st->want_dock_redraw = true;
			}
			return;
		}
	}

	if (button != BTN_CODE_LEFT) return;

	/* Volume mute icon */
	if (pt_in(rx, ry, 10, VOL_ROW_Y + 14, 28, 30)) {
		ipc_toggle_mute(&st->qs);
		st->want_redraw = true;
		return;
	}
	/* Volume slider track */
	if (pt_in(rx, ry, SLIDER_X - 6, VOL_ROW_Y + 14, SLIDER_W + 46, 30)) {
		st->dragging_vol = true;
		ipc_set_volume(&st->qs, slider_pct_from_x(rx, 0));
		st->want_redraw = true;
		return;
	}
	/* Brightness slider track */
	if (pt_in(rx, ry, SLIDER_X - 6, BRIGHT_ROW_Y + 14, SLIDER_W + 46, 30)) {
		st->dragging_bright = true;
		ipc_set_brightness(&st->qs, &st->wm, slider_pct_from_x(rx, 5));
		st->want_redraw = true;
		return;
	}
}

/* ---------- Public Popover Dispatch ---------- */

void view_render_popover(const shell_state_t *st, ui_surface_t *s,
                         const ui_fonts_t *fonts, int card_x, int card_y)
{
	switch (st->active_view) {
	case VIEW_APP_MENU:       render_app_menu(st, s, fonts, card_x, card_y); break;
	case VIEW_WINDOW_MENU:    render_window_menu(st, s, fonts, card_x, card_y); break;
	case VIEW_CALENDAR:       render_calendar(st, s, fonts, card_x, card_y); break;
	case VIEW_QUICK_SETTINGS: render_quick_settings(st, s, fonts, card_x, card_y); break;
	default: break;
	}
}

void view_pointer_move(shell_state_t *st, int rel_x, int rel_y)
{
	st->hover_x = rel_x;
	st->hover_y = rel_y;
	if (st->active_view == VIEW_QUICK_SETTINGS) {
		if (st->dragging_vol) {
			ipc_set_volume(&st->qs, slider_pct_from_x(rel_x, 0));
		} else if (st->dragging_bright) {
			ipc_set_brightness(&st->qs, &st->wm, slider_pct_from_x(rel_x, 5));
		}
	}
	st->want_redraw = true;
}

void view_pointer_button(shell_state_t *st, int rel_x, int rel_y,
                         uint32_t button, bool pressed)
{
	st->hover_x = rel_x;
	st->hover_y = rel_y;
	if (st->active_view == VIEW_QUICK_SETTINGS) {
		click_quick_settings(st, rel_x, rel_y, button, pressed);
		return;
	}
	if (!pressed) return;
	switch (st->active_view) {
	case VIEW_APP_MENU:    click_app_menu(st, rel_x, rel_y, button); break;
	case VIEW_WINDOW_MENU: click_window_menu(st, rel_x, rel_y, button); break;
	case VIEW_CALENDAR:    click_calendar(st, rel_x, rel_y, button); break;
	default: break;
	}
}

void view_pointer_scroll(shell_state_t *st, int delta_steps)
{
	if (delta_steps == 0) return;
	if (st->active_view == VIEW_APP_MENU) {
		int max_rows = (st->filtered_count + 1) / 2;
		st->app_scroll += delta_steps;
		if (st->app_scroll > max_rows - 4) st->app_scroll = max_rows - 4;
		if (st->app_scroll < 0) st->app_scroll = 0;
		st->want_redraw = true;
	} else if (st->active_view == VIEW_CALENDAR) {
		if (delta_steps > 0) cal_next_month(st);
		else cal_prev_month(st);
	}
}

void view_key_event(shell_state_t *st, uint32_t keysym, const char *utf8)
{
	if (keysym == XKB_KEY_Escape) {
		st->want_dismiss = true;
		return;
	}

	if (st->active_view == VIEW_APP_MENU) {
		if (keysym == XKB_KEY_Return || keysym == XKB_KEY_KP_Enter) {
			if (st->filtered_count > 0 && st->app_selected < st->filtered_count) {
				const desktop_app_t *app = &st->apps.items[st->filtered[st->app_selected]];
				ipc_spawn_cmd(app->exec_cmd);
				st->want_dismiss = true;
			}
			return;
		}
		if (keysym == XKB_KEY_BackSpace) {
			size_t n = strlen(st->search);
			if (n > 0) {
				/* Strip one UTF-8 character */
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
	}
}

/* ---------- 5. Bottom-Right Radial Hot-Corner Dock ---------- */

/* Compute orb center (ox, oy) for visible slot s (0..3) in buffer of size (bw, bh).
 * Mathematical Q2 spans 92..178 degrees (90=up, 180=left); in screen coords:
 * x = cx + r * cos(deg), y = cy - r * sin(deg). */
static void dock_orb_pos(int slot, int bw, int bh, float *ox, float *oy)
{
	static const float ANGLES[4] = { 101.0f, 123.5f, 146.5f, 169.0f };
	float rad = ANGLES[slot] * (float)M_PI / 180.0f;
	float r = 104.0f;
	*ox = (float)bw + r * cosf(rad);
	*oy = (float)bh - r * sinf(rad);
}

static int dock_item_for_slot(const shell_state_t *st, int slot)
{
	int base = (int)floorf(st->dock_orbit);
	int idx = (base + slot) % DOCK_ITEM_COUNT;
	if (idx < 0) idx += DOCK_ITEM_COUNT;
	return idx;
}

void dock_render(const shell_state_t *st, ui_surface_t *s, const ui_fonts_t *f)
{
	const curve_theme_t *t = shell_state_theme(st);
	float cx = (float)s->width;
	float cy = (float)s->height;

	ui_clear(s, 0x00000000u);

	if (!st->dock_expanded) {
		/* Collapsed state: ONLY an 18x18px 2px #EA8383 quarter-arc cue in bottom-right */
		ui_stroke_arc_q2(s, cx, cy, 16.0f, 2.2f, t->accent, false);
		return;
	}

	/* Expanded state: 152x152px translucent Q2 quarter-circle fan */
	ui_fill_sector_q2(s, cx, cy, 152.0f, t->bg_shell);
	ui_stroke_arc_q2(s, cx, cy, 151.5f, 1.2f, t->border, false);

	/* Dashed orbital guide ring at r=104px */
	ui_stroke_arc_q2(s, cx, cy, 104.0f, 1.4f, t->accent_border, true);

	/* 44x44px inner quarter-hub with 6px coral dot */
	ui_fill_sector_q2(s, cx, cy, 44.0f, t->bg_surface);
	ui_stroke_arc_q2(s, cx, cy, 43.5f, 1.0f, t->border, false);
	ui_fill_circle(s, cx - 16.0f, cy - 16.0f, 4.0f, t->accent);

	/* 4 circular 34x34px Pebble app/command orb buttons along 92..178 deg */
	for (int slot = 0; slot < 4; slot++) {
		int idx = dock_item_for_slot(st, slot);
		const dock_item_t *it = &DOCK_ITEMS[idx];
		float ox, oy;
		dock_orb_pos(slot, s->width, s->height, &ox, &oy);

		bool hovered = (st->dock_hover_idx == idx);
		bool focused = (st->wm.focused_app[0] && strcasecmp(st->wm.focused_app, it->id) == 0);
		bool running = focused || ipc_wm_app_is_running(&st->wm, it->id);

		uint32_t bg = hovered ? t->accent : t->bg_surface;
		uint32_t fg = hovered ? t->on_accent : (focused ? t->accent : t->text_primary);
		uint32_t ring = focused ? t->accent : (hovered ? t->accent : t->border);

		ui_fill_circle(s, ox, oy, 17.0f, bg);
		ui_stroke_circle(s, ox, oy, 17.0f, focused ? 2.0f : 1.0f, ring);
		ui_draw_glyph_centered(s, f->icon, ox, oy, fg, it->glyph);

		/* Running/focused dot indicator slightly inward toward hub */
		if (running) {
			float dx = cx - ox, dy = cy - oy;
			float len = sqrtf(dx * dx + dy * dy);
			if (len > 1.0f) {
				float dot_x = ox + (dx / len) * 23.0f;
				float dot_y = oy + (dy / len) * 23.0f;
				ui_fill_circle(s, dot_x, dot_y, 2.8f, focused ? t->accent : t->text_secondary);
			}
		}
	}

	/* Compact tooltip pill for hovered orb */
	if (st->dock_hover_idx >= 0 && st->dock_hover_idx < DOCK_ITEM_COUNT) {
		const char *lbl = DOCK_ITEMS[st->dock_hover_idx].label;
		int lw = ui_measure_text(f->sans_sm, lbl);
		int pw = lw + 16;
		int ph = 22;
		int px = 6;
		int py = 6;
		ui_fill_round_rect(s, (float)px, (float)py, (float)pw, (float)ph, 7.0f, t->bg_popover);
		ui_stroke_round_rect(s, (float)px, (float)py, (float)pw, (float)ph, 7.0f, 1.0f, t->accent_border);
		ui_draw_text(s, f->sans_sm, px + 8, py + 15, t->text_primary, lbl);
	}
}

void dock_pointer_move(shell_state_t *st, int x, int y, int buf_w, int buf_h)
{
	st->dock_ptr_x = x;
	st->dock_ptr_y = y;

	float dx = (float)buf_w - (float)x;
	float dy = (float)buf_h - (float)y;
	float dist = sqrtf(dx * dx + dy * dy);

	if (!st->dock_expanded) {
		if (dist <= 76.0f) {
			st->dock_expanded = true;
			ipc_wm_get_status(&st->wm);
			st->want_dock_redraw = true;
		}
		return;
	}

	if (dist > 162.0f) {
		st->dock_expanded = false;
		st->dock_hover_idx = -1;
		st->want_dock_redraw = true;
		return;
	}

	int new_hover = -1;
	for (int slot = 0; slot < 4; slot++) {
		float ox, oy;
		dock_orb_pos(slot, buf_w, buf_h, &ox, &oy);
		float odx = (float)x - ox;
		float ody = (float)y - oy;
		if (odx * odx + ody * ody <= 19.0f * 19.0f) {
			new_hover = dock_item_for_slot(st, slot);
			break;
		}
	}
	if (new_hover != st->dock_hover_idx) {
		st->dock_hover_idx = new_hover;
		st->want_dock_redraw = true;
	}
}

void dock_pointer_leave(shell_state_t *st)
{
	if (st->dock_expanded || st->dock_hover_idx != -1) {
		st->dock_expanded = false;
		st->dock_hover_idx = -1;
		st->want_dock_redraw = true;
	}
}

void dock_pointer_button(shell_state_t *st, int x, int y, int buf_w, int buf_h,
                         uint32_t button, bool pressed)
{
	if (!pressed || !st->dock_expanded) return;

	for (int slot = 0; slot < 4; slot++) {
		float ox, oy;
		dock_orb_pos(slot, buf_w, buf_h, &ox, &oy);
		float odx = (float)x - ox;
		float ody = (float)y - oy;
		if (odx * odx + ody * ody <= 19.0f * 19.0f) {
			int idx = dock_item_for_slot(st, slot);
			const dock_item_t *it = &DOCK_ITEMS[idx];
			if (it->open_quick_settings) {
				st->want_open_view = VIEW_QUICK_SETTINGS;
			} else if (button == BTN_CODE_LEFT && ipc_wm_app_is_running(&st->wm, it->id)) {
				char cmd[96];
				snprintf(cmd, sizeof(cmd), "focus app %s", it->id);
				if (!ipc_wm_send_cmd(cmd, NULL, 0) && it->cmd)
					ipc_spawn_cmd(it->cmd);
			} else if (it->cmd) {
				ipc_spawn_cmd(it->cmd);
			}
			st->dock_expanded = false;
			st->dock_hover_idx = -1;
			st->want_dock_redraw = true;
			return;
		}
	}
}

void dock_pointer_scroll(shell_state_t *st, int delta_steps)
{
	if (!st->dock_expanded || delta_steps == 0) return;
	st->dock_orbit += (float)delta_steps;
	while (st->dock_orbit < 0.0f) st->dock_orbit += (float)DOCK_ITEM_COUNT;
	while (st->dock_orbit >= (float)DOCK_ITEM_COUNT) st->dock_orbit -= (float)DOCK_ITEM_COUNT;
	st->want_dock_redraw = true;
}
