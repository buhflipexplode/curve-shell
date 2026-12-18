/* SPDX-License-Identifier: 0BSD */
#ifndef CURVE_SHELL_VIEWS_H
#define CURVE_SHELL_VIEWS_H

#include "audio.h"
#include "desktop_apps.h"
#include "dock_config.h"
#include "dock_smart.h"
#include "ipc.h"
#include "notif.h"
#include "notif_dbus.h"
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
	VIEW_NOTIFICATIONS,
} shell_view_t;

/* Legacy compatibility constant */
#define DOCK_ITEM_COUNT DOCK_MAX_PINNED

typedef struct shell_state {
	shell_view_t active_view;
	bool theme_override;
	bool theme_override_light;

	wm_status_t wm;
	wm_window_list_t wm_wins;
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
	bool dragging_mic;

	/* Quick Settings: audio devices/profiles, expansion, scrolling, keyboard focus */
	audio_state_t audio;
	int qs_expand;       /* QS_EXPAND_NONE / QS_EXPAND_OUTPUT / QS_EXPAND_INPUT */
	int qs_scroll;       /* px scrolled when content is taller than the output */
	int view_h;          /* visible card height last computed by view_card_rect */
	int qs_focus;        /* keyboard-focused QS item id, -1 none */

	/* Notification Center + toast */
	notif_store_t notif;
	int notif_scroll;    /* index of first visible card */
	int notif_anchor_x;  /* pill left edge from curvewm, -1 = default */
	notifd_t notifd;
	int notif_sel;       /* keyboard-selected card (display index, newest = 0) */
	notif_item_t toast;  /* notification shown as a toast (X11 server mode) */
	bool toast_visible;
	uint64_t toast_until_ms; /* 0 = until clicked */
	bool want_toast_redraw;

	/* Monotonic timestamps (ms) for outside-click / top-bar toggle debounce */
	uint64_t view_opened_ms;
	uint64_t last_outside_dismiss_ms;
	shell_view_t last_outside_dismiss_view;

	/* Unified 3-Mode Dock state (Corner Revolver + Right-Edge Vertical + Off) */
	dock_config_t dock_cfg;
	dock_mode_t dock_mode;
	dock_resolved_item_t dock_items[DOCK_MAX_PINNED];
	int dock_item_count;   /* tracks dock_entry_count for revolver compat */
	dock_entry_t dock_entries[DOCK_MAX_ENTRIES];
	int dock_entry_count;  /* pinned + running unpinned apps */
	int dock_pinned_count; /* count of leading pinned entries before divider */
	bool dock_hidden;      /* always == (dock_mode == DOCK_MODE_OFF) */
	bool dock_expanded;
	bool dock_rearm_leave; /* wait for pointer to leave corner after click-to-collapse */
	int dock_hover_idx;    /* -1 or 0..dock_entry_count-1 */
	int dock_scroll;       /* revolver cylinder rotation offset (0..dock_entry_count-1) */
	float dock_orbit;      /* mirrored float rotation offset */
	int dock_ptr_x;
	int dock_ptr_y;

	/* Subtle cursor-tracking coral dot inside collapsed quarter-circle */
	float dock_dot_dx;
	float dock_dot_dy;
	float dock_dot_target_dx;
	float dock_dot_target_dy;
	float dock_dot_drawn_dx;
	float dock_dot_drawn_dy;
	bool  dock_dot_has_drawn;

	/* Unified right-click context menu (Corner & Vertical modes) */
	dock_ctx_menu_t dock_ctx;
	bool dock_ctx_open;
	int  dock_ctx_item_idx; /* index in dock_entries[] */
	int  dock_ctx_x;
	int  dock_ctx_y;
	int  dock_ctx_hover;

	/* Right-edge Vertical Dock state */
	vdock_state_t vdock;

	/* Output request flags from view actions */
	bool want_dismiss;
	bool want_redraw;
	bool want_dock_redraw;
	shell_view_t want_open_view;
} shell_state_t;

/* Pure calendar helpers (unit-tested) */int cal_days_in_month(int year, int month);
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
void view_card_rect(shell_state_t *st, int out_w, int out_h,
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
 * Collapsed: 50x50 flush bottom-right quarter-circle (R=48px) with cursor-tracking #EA8383 dot.
 * Expanded:  STRICT FIXED 164x164 box containing 152px Quadrant-2 revolver-magazine radial fan
 *            showing at most DOCK_VISIBLE_SLOTS (4) fixed-size 34px orbs at r=104px, rotating
 *            cyclically through up to DOCK_MAX_PINNED (64) pinned apps via mouse wheel / keys,
 *            plus compact right-click Matte-Dark context menu. */
#define DOCK_COLLAPSED_SIZE    50
#define DOCK_COLLAPSED_RADIUS  48.0f
#define DOCK_DOT_RADIUS         4.5f
#define DOCK_DOT_REST_OFFSET   20.2f
#define DOCK_DOT_MAX_SHIFT      6.0f
#define DOCK_DOT_REDRAW_EPS     0.25f
#define DOCK_VISIBLE_SLOTS      4
#define DOCK_EXPANDED_SIZE    164
#define DOCK_EXPANDED_RADIUS  152.0f
#define DOCK_ORBIT_RADIUS     104.0f
#define DOCK_ORB_RADIUS        17.0f
#define DOCK_CTX_W            142
#define DOCK_CTX_H            118

void dock_reload_config(shell_state_t *st);
void dock_set_mode(shell_state_t *st, dock_mode_t mode);
void dock_cycle_mode(shell_state_t *st);
void dock_set_hidden(shell_state_t *st, bool hidden);
void dock_rebuild_entries(shell_state_t *st);
void dock_refresh_windows(shell_state_t *st);
void dock_execute_entry_click(shell_state_t *st, int entry_idx, uint32_t button);
void dock_execute_ctx_row(shell_state_t *st, int row_idx);
bool dock_needs_fast_tick(const shell_state_t *st);
void dock_draw_entry_icon(const dock_entry_t *entry, ui_surface_t *s,
                          const ui_fonts_t *f, const curve_theme_t *t,
                          int ix, int iy, int sz, bool hovered, bool pressed,
                          int clip_y0, int clip_y1);
void vdock_render(const shell_state_t *st, ui_surface_t *s, const ui_fonts_t *fonts);
int  vdock_hit_entry(const shell_state_t *st, int x, int y, int buf_w, int buf_h);
bool vdock_tick(shell_state_t *st, uint64_t now_ms);
int  dock_visible_count(const shell_state_t *st);
int  dock_item_for_slot(const shell_state_t *st, int slot);
void dock_orb_position(const shell_state_t *st, int slot, int buf_w, int buf_h,
                       float *ox, float *oy, float *out_r);
void dock_expanded_geometry(const shell_state_t *st, int *out_w, int *out_h,
                            float *out_fan_r, float *out_orbit_r);
void dock_compute_dot_target(float cursor_x, float cursor_y,
                             float out_x, float out_y,
                             float out_w, float out_h,
                             float *out_dx, float *out_dy);
void dock_update_cursor_global(shell_state_t *st, float cursor_x, float cursor_y,
                               float out_x, float out_y, float out_w, float out_h);
bool dock_dot_step(shell_state_t *st, float alpha);
void dock_mark_dot_drawn(shell_state_t *st);
bool dock_point_in_ctx_menu(const shell_state_t *st, int x, int y);
int  dock_ctx_hit_row(const shell_state_t *st, int x, int y);

void dock_render(const shell_state_t *st, ui_surface_t *s, const ui_fonts_t *fonts);
bool dock_hit_orb(const shell_state_t *st, int x, int y, int buf_w, int buf_h, int *out_slot);
void dock_collapse(shell_state_t *st, bool require_leave_rearm);
void dock_pointer_move(shell_state_t *st, int x, int y, int buf_w, int buf_h);
void dock_pointer_leave(shell_state_t *st);
void dock_pointer_button(shell_state_t *st, int x, int y, int buf_w, int buf_h,
                         uint32_t button, bool pressed);
void dock_pointer_scroll(shell_state_t *st, int delta_steps);
bool dock_key_event(shell_state_t *st, uint32_t keysym);

/* ---- Quick Settings audio section (view_audio.c) ---- */
#define QS_EXPAND_NONE   0
#define QS_EXPAND_OUTPUT 1
#define QS_EXPAND_INPUT  2

/* Hover / focus ids owned by the audio section */
#define QS_ID_OUT_SELECT  500
#define QS_ID_IN_SELECT   510
#define QS_ID_OUT_OPT     600 /* + option index */
#define QS_ID_IN_OPT      700 /* + option index */

int  qs_audio_height(const shell_state_t *st);
void qs_audio_render(const shell_state_t *st, ui_surface_t *s, const ui_fonts_t *f,
                     int ox, int oy, int y0, int card_w);
int  qs_audio_hit(const shell_state_t *st, int rx, int ry, int y0, int card_w);
bool qs_audio_activate(shell_state_t *st, int id);
/* Ordered focusable ids of the audio section; returns count */
int  qs_audio_focus_ids(const shell_state_t *st, int *ids, int cap);
/* Content-space y range of a focusable id (for scroll-into-view) */
bool qs_audio_item_span(const shell_state_t *st, int id, int y0, int *y, int *h);

/* ---- Notification Center + toast (view_notif.c) ---- */
#define NOTIF_MENU_W  360
#define TOAST_W       340

void shell_notif_start(shell_state_t *st, bool own_name);
int  shell_notif_fd(const shell_state_t *st);
void shell_notif_dispatch(shell_state_t *st);
void shell_notif_reload(shell_state_t *st);
void shell_notif_on_open(shell_state_t *st);
/* Hide an expired toast; returns true when the toast state changed. */
bool shell_notif_tick(shell_state_t *st);
void shell_notif_stop(shell_state_t *st);

int  notif_card_height(const shell_state_t *st, int out_h);
void notif_render(const shell_state_t *st, ui_surface_t *s, const ui_fonts_t *f,
                  int ox, int oy, int card_h);
int  notif_hover_id(const shell_state_t *st, int rx, int ry, int card_h);
void notif_click(shell_state_t *st, int rx, int ry, uint32_t button, int card_h);
void notif_scroll(shell_state_t *st, int delta_steps);
void notif_key(shell_state_t *st, uint32_t keysym);

int  toast_height(const shell_state_t *st);
void toast_render(const shell_state_t *st, ui_surface_t *s, const ui_fonts_t *f);
void toast_click(shell_state_t *st);

#endif /* CURVE_SHELL_VIEWS_H */
