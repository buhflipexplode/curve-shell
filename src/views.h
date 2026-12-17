/* SPDX-License-Identifier: 0BSD */
#ifndef CURVE_SHELL_VIEWS_H
#define CURVE_SHELL_VIEWS_H

#include "desktop_apps.h"
#include "ipc.h"
#include "theme.h"
#include "ui_draw.h"
#include "wallpapers.h"

#include <stdbool.h>
#include <stdint.h>

typedef enum shell_view {
	VIEW_NONE = 0,
	VIEW_APP_MENU,
	VIEW_WINDOW_MENU,
	VIEW_CALENDAR,
	VIEW_QUICK_SETTINGS,
	VIEW_WALLPAPER,
} shell_view_t;

typedef struct dock_item {
	const char *id;
	const char *label;
	const char *cmd;      /* NULL for internal shell view trigger */
	uint32_t glyph;
	shell_view_t open_view;
} dock_item_t;

#define DOCK_ITEM_COUNT 9

typedef struct shell_state {
	shell_view_t active_view;
	bool theme_override;
	bool theme_override_light;

	wm_status_t wm;
	quick_state_t qs;
	desktop_app_list_t apps;
	wallpaper_list_t wallpapers;

	/* App Menu state */
	char search[64];
	int filtered[MAX_DESKTOP_APPS];
	int filtered_count;
	int app_scroll;      /* row offset */
	int app_selected;    /* index in filtered[] */

	/* Wallpaper Picker state */
	char wall_search[64];
	int wall_filtered[MAX_WALLPAPERS];
	int wall_filtered_count;
	int wall_scroll;     /* row offset (2 items per row, 3 rows visible) */
	int wall_selected;   /* index in wall_filtered[] */
	char active_wallpaper[512];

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

	/* Pointer interaction & discrete hover dirty tracking */
	int hover_x;
	int hover_y;
	int hover_id;
	bool dragging_vol;
	bool dragging_bright;

	/* Monotonic timestamps (ms) for outside-click / top-bar toggle debounce */
	uint64_t view_opened_ms;
	uint64_t last_outside_dismiss_ms;
	shell_view_t last_outside_dismiss_view;

	/* Radial Corner Dock state */
	bool dock_expanded;
	bool dock_rearm_leave; /* wait for pointer to leave 28px corner after click-to-collapse */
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

/* Monotonic clock helper in milliseconds */
uint64_t shell_now_ms(void);

/* Lifecycle & state refresh */
shell_view_t shell_parse_view_name(const char *name);
const char *shell_view_to_name(shell_view_t v);
bool view_needs_text_input(shell_view_t v);
void shell_state_init(shell_state_t *st);
void shell_state_fini(shell_state_t *st);
void shell_state_open_view(shell_state_t *st, shell_view_t view);
void shell_state_refresh(shell_state_t *st);
bool shell_notify_outside_dismiss(shell_state_t *st);
void shell_on_wm_ws_update(shell_state_t *st, int new_ws,
                           bool has_theme, bool theme_light);
bool shell_handle_global_shortcut(shell_state_t *st, uint32_t keysym,
                                  uint8_t keycode, bool mod_alt,
                                  bool mod_ctrl, bool mod_shift,
                                  bool is_x11, bool dry_run);
const curve_theme_t *shell_state_theme(const shell_state_t *st);

/* Card geometry for active popover within an output of (out_w, out_h) */
void view_card_rect(const shell_state_t *st, int out_w, int out_h,
                    int *x, int *y, int *w, int *h);

/* Discrete hovered widget identifier (-1 if over inert background) */
int view_compute_hover_id(const shell_state_t *st, int rel_x, int rel_y);

/* Render active popover into surface (positioned at card_x, card_y) */
void view_render_popover(shell_state_t *st, ui_surface_t *s,
                         const ui_fonts_t *fonts, int card_x, int card_y);

/* Pointer & keyboard events for active popover (coords relative to card origin) */
void view_pointer_move(shell_state_t *st, int rel_x, int rel_y);
void view_pointer_button(shell_state_t *st, int rel_x, int rel_y,
                         uint32_t button, bool pressed);
void view_pointer_scroll(shell_state_t *st, int delta_steps);
void view_key_event(shell_state_t *st, uint32_t keysym, const char *utf8);

/* Radial Corner Dock rendering & input
 * Collapsed: 30x30 corner box containing complete 20px mini-hub circle + #EA8383 dot (5px margin).
 * Expanded:  164x164 box containing 152px Quadrant-2 radial fan. */
#define DOCK_COLLAPSED_SIZE  30
#define DOCK_EXPANDED_SIZE  164

void dock_render(const shell_state_t *st, ui_surface_t *s, const ui_fonts_t *fonts);
bool dock_hit_orb(const shell_state_t *st, int x, int y, int buf_w, int buf_h, int *out_slot);
void dock_collapse(shell_state_t *st, bool require_leave_rearm);
void dock_pointer_move(shell_state_t *st, int x, int y, int buf_w, int buf_h);
void dock_pointer_leave(shell_state_t *st);
void dock_pointer_button(shell_state_t *st, int x, int y, int buf_w, int buf_h,
                         uint32_t button, bool pressed);
void dock_pointer_scroll(shell_state_t *st, int delta_steps);

#endif /* CURVE_SHELL_VIEWS_H */
