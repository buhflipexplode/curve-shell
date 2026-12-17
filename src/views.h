/* SPDX-License-Identifier: 0BSD */
#ifndef CURVE_SHELL_VIEWS_H
#define CURVE_SHELL_VIEWS_H

#include "desktop_apps.h"
#include "ipc.h"
#include "theme.h"
#include "ui_draw.h"

#include <stdbool.h>
#include <stdint.h>

typedef enum shell_view {
	VIEW_NONE = 0,
	VIEW_APP_MENU,
	VIEW_WINDOW_MENU,
	VIEW_CALENDAR,
	VIEW_QUICK_SETTINGS,
} shell_view_t;

typedef struct dock_item {
	const char *id;
	const char *label;
	const char *cmd;      /* NULL for internal quick-settings trigger */
	uint32_t glyph;
	bool open_quick_settings;
} dock_item_t;

#define DOCK_ITEM_COUNT 8

typedef struct shell_state {
	shell_view_t active_view;
	bool theme_override;
	bool theme_override_light;

	wm_status_t wm;
	quick_state_t qs;
	desktop_app_list_t apps;

	/* App Menu state */
	char search[64];
	int filtered[MAX_DESKTOP_APPS];
	int filtered_count;
	int app_scroll;      /* row offset */
	int app_selected;    /* index in filtered[] */

	/* Window Menu state */
	int win_selected;    /* 0..4 */

	/* Calendar state */
	int cal_year;
	int cal_month;       /* 1..12 */
	int cal_sel_year;
	int cal_sel_month;
	int cal_sel_day;
	int today_year;
	int today_month;
	int today_day;
	char tz_label[32];

	/* Pointer interaction */
	int hover_x;
	int hover_y;
	bool dragging_vol;
	bool dragging_bright;

	/* Radial Corner Dock state */
	bool dock_expanded;
	int dock_hover_idx;  /* -1 or 0..DOCK_ITEM_COUNT-1 */
	float dock_orbit;    /* rotational index offset, rotated by mouse wheel */
	int dock_ptr_x;
	int dock_ptr_y;

	/* Output request flags from view actions */
	bool want_dismiss;
	bool want_redraw;
	bool want_dock_redraw;
	shell_view_t want_open_view;
} shell_state_t;

/* Pure calendar helpers (unit-tested) */
int cal_days_in_month(int year, int month);
int cal_first_weekday_mon(int year, int month); /* 0=Mon .. 6=Sun */

/* Lifecycle & state refresh */
shell_view_t shell_parse_view_name(const char *name);
const char *shell_view_to_name(shell_view_t v);
void shell_state_init(shell_state_t *st);
void shell_state_open_view(shell_state_t *st, shell_view_t view);
void shell_state_refresh(shell_state_t *st);
const curve_theme_t *shell_state_theme(const shell_state_t *st);

/* Card geometry for active popover within an output of (out_w, out_h) */
void view_card_rect(const shell_state_t *st, int out_w, int out_h,
                    int *x, int *y, int *w, int *h);

/* Render active popover into surface (positioned at card_x, card_y) */
void view_render_popover(const shell_state_t *st, ui_surface_t *s,
                         const ui_fonts_t *fonts, int card_x, int card_y);

/* Pointer & keyboard events for active popover (coords relative to card origin) */
void view_pointer_move(shell_state_t *st, int rel_x, int rel_y);
void view_pointer_button(shell_state_t *st, int rel_x, int rel_y,
                         uint32_t button, bool pressed);
void view_pointer_scroll(shell_state_t *st, int delta_steps);
void view_key_event(shell_state_t *st, uint32_t keysym, const char *utf8);

/* Radial Corner Dock rendering & input */
#define DOCK_COLLAPSED_SIZE  76
#define DOCK_EXPANDED_SIZE  176

void dock_render(const shell_state_t *st, ui_surface_t *s, const ui_fonts_t *fonts);
void dock_pointer_move(shell_state_t *st, int x, int y, int buf_w, int buf_h);
void dock_pointer_leave(shell_state_t *st);
void dock_pointer_button(shell_state_t *st, int x, int y, int buf_w, int buf_h,
                         uint32_t button, bool pressed);
void dock_pointer_scroll(shell_state_t *st, int delta_steps);

#endif /* CURVE_SHELL_VIEWS_H */
