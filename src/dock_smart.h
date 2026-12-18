/* SPDX-License-Identifier: 0BSD */
#ifndef CURVE_SHELL_DOCK_SMART_H
#define CURVE_SHELL_DOCK_SMART_H

#include "desktop_apps.h"
#include "dock_config.h"
#include "ipc.h"
#include "theme.h"
#include "ui_draw.h"

#include <stdbool.h>
#include <stdint.h>

#define DOCK_MAX_ENTRIES      96
#define DOCK_MAX_APP_WINS     16
#define DOCK_CTX_MAX_ROWS      8

/* Right-edge vertical dock geometry constants (adapted for Curve Matte-Dark) */
#define VDOCK_SURF_W         256  /* wide enough for 58px pill + mag overhang + tooltip/ctx menu */
#define VDOCK_ICON_BASE       40.0f
#define VDOCK_ICON_GAP         6.0f
#define VDOCK_MAX_MAG          1.50f
#define VDOCK_MAG_RADIUS     115.0f /* (40 + 6) * 2.5 => ~2-3 neighbors each side */
#define VDOCK_PAD_LEFT         8
#define VDOCK_PAD_RIGHT       12  /* right pad holds crisp #EA8383 running/focused indicator */
#define VDOCK_PAD_Y           10
#define VDOCK_PILL_W          60  /* 8 + 40 + 12 */
#define VDOCK_EDGE_MARGIN      6  /* floating gap from right screen edge */
#define VDOCK_SEP_H           11  /* horizontal divider slot between pinned & running */
#define VDOCK_HOT_EDGE_W       4  /* tucked right-edge reveal trigger strip */
#define VDOCK_CTX_W          156
#define VDOCK_CTX_ROW_H       25
#define VDOCK_HIDE_DELAY_MS  450ULL
#define VDOCK_TOOLTIP_DWELL_MS 80ULL

typedef struct dock_entry {
	char id[64];
	char label[64];
	char cmd[256];
	char icon_name[64];
	uint32_t glyph;
	int open_view;          /* shell_view_t (0 = VIEW_NONE) */

	bool pinned;
	int  pin_index;         /* index in dock_config_t.pinned[], or -1 if unpinned */

	bool running;
	bool focused;
	int  win_count;
	uint64_t win_ids[DOCK_MAX_APP_WINS];
	int      win_ws[DOCK_MAX_APP_WINS];
	bool     win_min[DOCK_MAX_APP_WINS];
	uint64_t focused_win_id;
} dock_entry_t;

typedef enum dock_click_action {
	DOCK_ACT_NONE = 0,
	DOCK_ACT_OPEN_VIEW,
	DOCK_ACT_LAUNCH,
	DOCK_ACT_FOCUS_WIN,
	DOCK_ACT_FOCUS_APP,
	DOCK_ACT_MINIMIZE_WIN,
} dock_click_action_t;

typedef struct dock_click_plan {
	dock_click_action_t action;
	uint64_t target_win_id;
	int open_view;
	char cmd[256];
	char app_id[64];
	bool start_bounce;
} dock_click_plan_t;

typedef enum dock_ctx_action {
	DOCK_CTX_NONE = 0,
	DOCK_CTX_LAUNCH,
	DOCK_CTX_FOCUS,
	DOCK_CTX_CLOSE,
	DOCK_CTX_MOVE_PREV,     /* Move Up (vertical) / Move Left (corner) */
	DOCK_CTX_MOVE_NEXT,     /* Move Down (vertical) / Move Right (corner) */
	DOCK_CTX_PIN,
	DOCK_CTX_UNPIN,
	DOCK_CTX_MODE_CORNER,
	DOCK_CTX_MODE_VERTICAL,
	DOCK_CTX_MODE_OFF,
} dock_ctx_action_t;

typedef struct dock_ctx_row {
	dock_ctx_action_t action;
	char label[32];
	uint32_t glyph;
	bool enabled;
	bool accent;
	bool sep_before;
} dock_ctx_row_t;

typedef struct dock_ctx_menu {
	bool open;
	int  entry_idx;
	int  x;
	int  y;
	int  w;
	int  h;
	int  row_h;
	int  hover_row;
	int  row_count;
	dock_ctx_row_t rows[DOCK_CTX_MAX_ROWS];
} dock_ctx_menu_t;

typedef struct vdock_slot_geom {
	float x, y, size;       /* drawn icon square (anchored to right edge of pill) */
	float cy;               /* icon vertical center */
	float scale;            /* magnification scale [1.0 .. VDOCK_MAX_MAG] */
} vdock_slot_geom_t;

typedef struct vdock_layout {
	int surf_w;
	int surf_h;
	int pill_x;             /* left edge of vertical pill in surface coords */
	int pill_y;             /* top edge of vertical pill in surface coords */
	int pill_w;
	int pill_h;
	int clip_y0;            /* scrollable content clip bounds inside pill */
	int clip_y1;
	int content_h;          /* total unclipped height of all icons + divider */
	int max_scroll;
	bool has_divider;
	int divider_y;
	bool can_scroll_up;
	bool can_scroll_down;
	vdock_slot_geom_t slots[DOCK_MAX_ENTRIES];
} vdock_layout_t;

typedef struct vdock_state {
	int  out_w;
	int  out_h;
	int  bar_h;
	bool wants_hide;        /* true when a non-minimized window overlaps right edge */
	bool hovered;
	bool revealed;
	uint64_t leave_ms;
	float slide;            /* 0.0 = visible, 1.0 = tucked off right edge */
	float mag_strength;     /* 0.0 = rest, 1.0 = full hover wave */
	float ptr_y;            /* pointer y in surface coordinates */
	int   hover_idx;
	uint64_t hover_since_ms;
	int   scroll_px;
	bool  pressed;
	int   pressed_idx;
	char  bounce_app[64];
	uint64_t bounce_start_ms;
	uint64_t last_tick_ms;
} vdock_state_t;

/* Pure helpers (unit-tested) */
bool  dock_app_id_matches(const char *a, const char *b);
float dock_mag_scale(float dist, float radius, float max_scale, float strength);
float dock_bounce_offset(uint64_t start_ms, uint64_t now_ms, float icon_size);
bool  dock_check_right_edge_overlap(const wm_window_list_t *wins, int active_ws,
                                    int out_x, int out_y, int out_w, int out_h,
                                    int bar_h, int dock_zone_w);
int   dock_build_entries(const dock_config_t *cfg, const desktop_app_list_t *apps,
                         const wm_window_list_t *wins, const wm_status_t *wm,
                         dock_entry_t *out, int max_out, int *out_pinned_count);
void  dock_decide_click_action(const dock_entry_t *entry, int active_ws,
                               uint32_t button, dock_click_plan_t *plan);
void  dock_build_ctx_menu(dock_ctx_menu_t *menu, const dock_entry_t *entry,
                          int entry_idx, int pinned_count, dock_mode_t mode,
                          int click_x, int click_y, int buf_w, int buf_h);
bool  dock_ctx_point_in(const dock_ctx_menu_t *menu, int x, int y);
int   dock_ctx_hit_test(const dock_ctx_menu_t *menu, int x, int y);
void  dock_ctx_render(const dock_ctx_menu_t *menu, ui_surface_t *s,
                      const ui_fonts_t *f, const curve_theme_t *t);

void  vdock_compute_layout(const dock_entry_t *entries, int count, int pinned_count,
                           const vdock_state_t *vd, int surf_w, int surf_h,
                           uint64_t now_ms, vdock_layout_t *out);
int   vdock_desired_surface_height(int entry_count, int pinned_count, int out_h, int bar_h);
bool  vdock_is_tucked(const vdock_state_t *vd, bool ctx_open);

#endif /* CURVE_SHELL_DOCK_SMART_H */
