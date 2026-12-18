/* SPDX-License-Identifier: 0BSD */
#include "dock_smart.h"
#include "dock_icons.h"
#include "pebble.h"
#include "views.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static void safe_copy(char *dst, size_t cap, const char *src)
{
	if (!dst || cap == 0) return;
	if (!src) {
		dst[0] = '\0';
		return;
	}
	size_t n = strlen(src);
	if (n >= cap) n = cap - 1;
	memcpy(dst, src, n);
	dst[n] = '\0';
}

static const char *id_leaf(const char *s)
{
	if (!s) return "";
	const char *dot = strrchr(s, '.');
	return (dot && dot[1]) ? (dot + 1) : s;
}

bool dock_app_id_matches(const char *a, const char *b)
{
	if (!a || !b || !*a || !*b) return false;
	if (strcasecmp(a, b) == 0) return true;
	const char *la = id_leaf(a);
	const char *lb = id_leaf(b);
	if (la[0] && lb[0] && strcasecmp(la, lb) == 0)
		return true;
	/* Match common browser/terminal aliases */
	if ((strcasecmp(a, "firefox") == 0 && (strcasecmp(b, "navigator") == 0 || strcasecmp(lb, "firefox") == 0)) ||
	    (strcasecmp(b, "firefox") == 0 && (strcasecmp(a, "navigator") == 0 || strcasecmp(la, "firefox") == 0)))
		return true;
	if ((strcasecmp(a, "foot") == 0 && strcasecmp(b, "footclient") == 0) ||
	    (strcasecmp(b, "foot") == 0 && strcasecmp(a, "footclient") == 0))
		return true;
	return false;
}

float dock_mag_scale(float dist, float radius, float max_scale, float strength)
{
	if (strength <= 0.001f || max_scale <= 1.0f || radius <= 0.001f)
		return 1.0f;
	if (dist < 0.0f) dist = -dist;
	if (dist >= radius)
		return 1.0f;
	if (strength > 1.0f) strength = 1.0f;
	float f = 0.5f * (1.0f + cosf((float)M_PI * dist / radius));
	return 1.0f + (max_scale - 1.0f) * f * strength;
}

static float ease_out_cubic(float t)
{
	if (t <= 0.0f) return 0.0f;
	if (t >= 1.0f) return 1.0f;
	float inv = 1.0f - t;
	return 1.0f - inv * inv * inv;
}

static float ease_in_cubic(float t)
{
	if (t <= 0.0f) return 0.0f;
	if (t >= 1.0f) return 1.0f;
	return t * t * t;
}

float dock_bounce_offset(uint64_t start_ms, uint64_t now_ms, float icon_size)
{
	if (start_ms == 0 || now_ms < start_ms)
		return 0.0f;
	uint64_t elapsed = now_ms - start_ms;
	if (elapsed >= 6000ULL)
		return 0.0f;

	/* Repeating 560ms bounce cycle (280ms OutCubic lift, 280ms InCubic drop) */
	uint64_t phase = elapsed % 560ULL;
	float amp = icon_size * 0.36f;
	if (phase < 280ULL) {
		return amp * ease_out_cubic((float)phase / 280.0f);
	}
	return amp * (1.0f - ease_in_cubic((float)(phase - 280ULL) / 280.0f));
}

bool dock_check_right_edge_overlap(const wm_window_list_t *wins, int active_ws,
                                   int out_x, int out_y, int out_w, int out_h,
                                   int bar_h, int dock_zone_w)
{
	if (!wins || wins->count <= 0 || out_w <= 0 || out_h <= 0)
		return false;
	int zone_x0 = out_x + out_w - dock_zone_w;
	int zone_x1 = out_x + out_w;
	int zone_y0 = out_y + (bar_h > 0 ? bar_h : 38);
	int zone_y1 = out_y + out_h;

	for (int i = 0; i < wins->count; i++) {
		const wm_window_t *w = &wins->items[i];
		if (w->minimized) continue;
		if (active_ws >= 1 && w->ws != active_ws) continue;
		if (w->fullscreen || w->maximized)
			return true;
		if (w->w <= 0 || w->h <= 0) continue;
		int wx0 = w->x;
		int wy0 = w->y;
		int wx1 = w->x + w->w;
		int wy1 = w->y + w->h;
		if (wx1 > zone_x0 && wx0 < zone_x1 && wy1 > zone_y0 && wy0 < zone_y1)
			return true;
	}
	return false;
}

static const desktop_app_t *find_desktop_app_for_id(const desktop_app_list_t *apps, const char *app_id)
{
	if (!apps || !app_id || !*app_id) return NULL;
	for (int i = 0; i < apps->count; i++) {
		if (strcasecmp(apps->items[i].id, app_id) == 0)
			return &apps->items[i];
	}
	for (int i = 0; i < apps->count; i++) {
		if (dock_app_id_matches(apps->items[i].id, app_id))
			return &apps->items[i];
	}
	for (int i = 0; i < apps->count; i++) {
		if (strcasecmp(apps->items[i].name, app_id) == 0)
			return &apps->items[i];
	}
	return NULL;
}

static void make_pretty_label(const char *app_id, char *out, size_t cap)
{
	const char *leaf = id_leaf(app_id);
	if (!leaf || !*leaf) leaf = app_id ? app_id : "App";
	safe_copy(out, cap, leaf);
	if (out[0] && islower((unsigned char)out[0]))
		out[0] = (char)toupper((unsigned char)out[0]);
}

int dock_build_entries(const dock_config_t *cfg, const desktop_app_list_t *apps,
                       const wm_window_list_t *wins, const wm_status_t *wm,
                       dock_entry_t *out, int max_out, int *out_pinned_count)
{
	if (!out || max_out <= 0) {
		if (out_pinned_count) *out_pinned_count = 0;
		return 0;
	}

	dock_resolved_item_t resolved[DOCK_MAX_PINNED];
	int pin_n = cfg ? dock_resolve_items(cfg, apps, resolved, DOCK_MAX_PINNED) : 0;
	if (pin_n > max_out) pin_n = max_out;

	int count = 0;
	for (int i = 0; i < pin_n; i++) {
		dock_entry_t *e = &out[count++];
		memset(e, 0, sizeof(*e));
		safe_copy(e->id, sizeof(e->id), resolved[i].id);
		safe_copy(e->label, sizeof(e->label), resolved[i].label);
		safe_copy(e->cmd, sizeof(e->cmd), resolved[i].cmd);
		safe_copy(e->icon_name, sizeof(e->icon_name), resolved[i].icon_name);
		e->glyph = resolved[i].glyph;
		e->open_view = resolved[i].open_view;
		e->pinned = true;
		e->pin_index = i;
	}
	if (out_pinned_count) *out_pinned_count = count;

	/* Merge live window list (preferred: exact per-window ids, focus, workspaces) */
	if (wins && wins->count > 0) {
		for (int i = 0; i < wins->count; i++) {
			const wm_window_t *w = &wins->items[i];
			if (!w->app_id[0]) continue;

			int match = -1;
			for (int j = 0; j < count; j++) {
				if (out[j].open_view != VIEW_NONE) continue;
				if (dock_app_id_matches(out[j].id, w->app_id) ||
				    (out[j].icon_name[0] && dock_app_id_matches(out[j].icon_name, w->app_id))) {
					match = j;
					break;
				}
			}

			if (match < 0 && count < max_out) {
				match = count++;
				dock_entry_t *e = &out[match];
				memset(e, 0, sizeof(*e));
				e->pinned = false;
				e->pin_index = -1;

				const desktop_app_t *da = find_desktop_app_for_id(apps, w->app_id);
				if (da) {
					safe_copy(e->id, sizeof(e->id), da->id);
					safe_copy(e->label, sizeof(e->label), da->name);
					safe_copy(e->cmd, sizeof(e->cmd), da->exec_cmd);
					safe_copy(e->icon_name, sizeof(e->icon_name), da->icon_name);
					e->glyph = da->glyph ? da->glyph : PB_APP_GRID;
				} else {
					safe_copy(e->id, sizeof(e->id), w->app_id);
					make_pretty_label(w->app_id, e->label, sizeof(e->label));
					safe_copy(e->cmd, sizeof(e->cmd), w->app_id);
					safe_copy(e->icon_name, sizeof(e->icon_name), w->app_id);
					e->glyph = desktop_app_pick_glyph(w->app_id, w->app_id, "");
				}
			}

			if (match >= 0) {
				dock_entry_t *e = &out[match];
				e->running = true;
				if (w->focused) {
					e->focused = true;
					e->focused_win_id = w->id;
				}
				if (e->win_count < DOCK_MAX_APP_WINS) {
					e->win_ids[e->win_count] = w->id;
					e->win_ws[e->win_count] = w->ws;
					e->win_min[e->win_count] = w->minimized;
					e->win_count++;
				}
			}
		}
	} else if (wm && wm->apps_running[0]) {
		/* Fallback when running against older curvewm without list-windows */
		const char *p = wm->apps_running;
		while (*p) {
			while (*p == ',' || *p == ' ') p++;
			const char *end = p;
			while (*end && *end != ',') end++;
			size_t tlen = (size_t)(end - p);
			while (tlen > 0 && p[tlen - 1] == ' ') tlen--;
			if (tlen > 0) {
				char aid[64];
				if (tlen >= sizeof(aid)) tlen = sizeof(aid) - 1;
				memcpy(aid, p, tlen);
				aid[tlen] = '\0';

				int match = -1;
				for (int j = 0; j < count; j++) {
					if (out[j].open_view != VIEW_NONE) continue;
					if (dock_app_id_matches(out[j].id, aid)) {
						match = j;
						break;
					}
				}
				if (match < 0 && count < max_out) {
					match = count++;
					dock_entry_t *e = &out[match];
					memset(e, 0, sizeof(*e));
					e->pinned = false;
					e->pin_index = -1;
					const desktop_app_t *da = find_desktop_app_for_id(apps, aid);
					if (da) {
						safe_copy(e->id, sizeof(e->id), da->id);
						safe_copy(e->label, sizeof(e->label), da->name);
						safe_copy(e->cmd, sizeof(e->cmd), da->exec_cmd);
						safe_copy(e->icon_name, sizeof(e->icon_name), da->icon_name);
						e->glyph = da->glyph ? da->glyph : PB_APP_GRID;
					} else {
						safe_copy(e->id, sizeof(e->id), aid);
						make_pretty_label(aid, e->label, sizeof(e->label));
						safe_copy(e->cmd, sizeof(e->cmd), aid);
						safe_copy(e->icon_name, sizeof(e->icon_name), aid);
						e->glyph = desktop_app_pick_glyph(aid, aid, "");
					}
				}
				if (match >= 0) {
					out[match].running = true;
					if (wm->focused_app[0] && dock_app_id_matches(out[match].id, wm->focused_app)) {
						out[match].focused = true;
						out[match].focused_win_id = wm->focused_id;
					}
				}
			}
			p = end;
		}
	}

	return count;
}

void dock_decide_click_action(const dock_entry_t *entry, int active_ws,
                              uint32_t button, dock_click_plan_t *plan)
{
	if (!plan) return;
	memset(plan, 0, sizeof(*plan));
	if (!entry) return;

	if (entry->open_view != VIEW_NONE) {
		plan->action = DOCK_ACT_OPEN_VIEW;
		plan->open_view = entry->open_view;
		return;
	}

	/* Middle click ALWAYS launches a new instance */
	if (button == 2u) {
		if (entry->cmd[0]) {
			plan->action = DOCK_ACT_LAUNCH;
			safe_copy(plan->cmd, sizeof(plan->cmd), entry->cmd);
			safe_copy(plan->app_id, sizeof(plan->app_id), entry->id);
			plan->start_bounce = true;
		}
		return;
	}

	if (button != 1u) return;

	/* Left click: not running -> launch + bounce */
	if (!entry->running) {
		if (entry->cmd[0]) {
			plan->action = DOCK_ACT_LAUNCH;
			safe_copy(plan->cmd, sizeof(plan->cmd), entry->cmd);
			safe_copy(plan->app_id, sizeof(plan->app_id), entry->id);
			plan->start_bounce = true;
		}
		return;
	}

	/* Left click: running & already focused */
	if (entry->focused) {
		if (entry->win_count > 1) {
			/* Cycle to next window of this app */
			int cur = 0;
			for (int i = 0; i < entry->win_count; i++) {
				if (entry->win_ids[i] == entry->focused_win_id) {
					cur = i;
					break;
				}
			}
			int next = (cur + 1) % entry->win_count;
			plan->action = DOCK_ACT_FOCUS_WIN;
			plan->target_win_id = entry->win_ids[next];
			return;
		}
		if (entry->win_count == 1 && entry->win_ids[0] != 0) {
			plan->action = DOCK_ACT_MINIMIZE_WIN;
			plan->target_win_id = entry->win_ids[0];
			return;
		}
		if (entry->focused_win_id != 0) {
			plan->action = DOCK_ACT_MINIMIZE_WIN;
			plan->target_win_id = entry->focused_win_id;
			return;
		}
	}

	/* Left click: running & not focused -> prefer non-minimized on active_ws, else first window */
	if (entry->win_count > 0) {
		uint64_t best = entry->win_ids[0];
		for (int i = 0; i < entry->win_count; i++) {
			if (entry->win_ws[i] == active_ws && !entry->win_min[i]) {
				best = entry->win_ids[i];
				break;
			}
		}
		plan->action = DOCK_ACT_FOCUS_WIN;
		plan->target_win_id = best;
		return;
	}

	/* Fallback when curvewm only reported apps_running without window IDs */
	plan->action = DOCK_ACT_FOCUS_APP;
	safe_copy(plan->app_id, sizeof(plan->app_id), entry->id);
	safe_copy(plan->cmd, sizeof(plan->cmd), entry->cmd);
}

static void add_ctx_row(dock_ctx_menu_t *m, dock_ctx_action_t act, const char *label,
                        uint32_t glyph, bool enabled, bool accent, bool sep_before)
{
	if (m->row_count >= DOCK_CTX_MAX_ROWS) return;
	dock_ctx_row_t *r = &m->rows[m->row_count++];
	memset(r, 0, sizeof(*r));
	r->action = act;
	safe_copy(r->label, sizeof(r->label), label);
	r->glyph = glyph;
	r->enabled = enabled;
	r->accent = accent;
	r->sep_before = sep_before;
}

void dock_build_ctx_menu(dock_ctx_menu_t *menu, const dock_entry_t *entry,
                         int entry_idx, int pinned_count, dock_mode_t mode,
                         int click_x, int click_y, int buf_w, int buf_h)
{
	if (!menu || !entry) return;
	memset(menu, 0, sizeof(*menu));
	menu->open = true;
	menu->entry_idx = entry_idx;
	menu->hover_row = -1;

	bool is_corner = (mode == DOCK_MODE_CORNER);

	if (entry->running) {
		add_ctx_row(menu, DOCK_CTX_FOCUS,
		            (entry->focused && entry->win_count > 1) ? "Next Window" : "Focus Window",
		            PB_EYE, true, false, false);
		if (entry->cmd[0]) {
			add_ctx_row(menu, DOCK_CTX_LAUNCH, "New Window", PB_PLUS, true, false, false);
		}
		add_ctx_row(menu, DOCK_CTX_CLOSE, "Close Window", PB_WIN_CLOSE,
		            entry->win_count > 0, true, false);
	} else {
		add_ctx_row(menu, DOCK_CTX_LAUNCH, "Launch", PB_PLAY,
		            entry->cmd[0] != '\0' || entry->open_view != VIEW_NONE, false, false);
	}

	if (entry->pinned) {
		bool can_prev = (entry->pin_index > 0);
		bool can_next = (entry->pin_index >= 0 && entry->pin_index + 1 < pinned_count);
		if (!is_corner || !entry->running) {
			add_ctx_row(menu, DOCK_CTX_MOVE_PREV, is_corner ? "Move Left" : "Move Up",
			            is_corner ? PB_CHEVRON_LEFT : PB_CHEVRON_UP,
			            can_prev, false, true);
			add_ctx_row(menu, DOCK_CTX_MOVE_NEXT, is_corner ? "Move Right" : "Move Down",
			            is_corner ? PB_CHEVRON_RIGHT : PB_CHEVRON_DOWN,
			            can_next, false, false);
			add_ctx_row(menu, DOCK_CTX_UNPIN, is_corner ? "Unpin" : "Unpin from Dock",
			            PB_WIN_PIN, true, true, false);
		} else {
			/* Keep compact height strictly inside 164x164 corner dock when running */
			add_ctx_row(menu, DOCK_CTX_MOVE_PREV, "Move Left", PB_CHEVRON_LEFT,
			            can_prev, false, true);
			add_ctx_row(menu, DOCK_CTX_MOVE_NEXT, "Move Right", PB_CHEVRON_RIGHT,
			            can_next, false, false);
			add_ctx_row(menu, DOCK_CTX_UNPIN, "Unpin", PB_WIN_PIN, true, true, false);
		}
	} else {
		add_ctx_row(menu, DOCK_CTX_PIN, "Pin to Dock", PB_WIN_PIN, true, true, true);
	}

	if (is_corner) {
		/* Keep mode switch clean inside fixed 164x164 corner dock */
		if (menu->row_count < 7) {
			add_ctx_row(menu, DOCK_CTX_MODE_VERTICAL, "Vertical Dock",
			            PB_LAYOUT_MASTER, true, false, true);
		}
		if (menu->row_count < 8) {
			add_ctx_row(menu, DOCK_CTX_MODE_OFF, "Turn Dock Off",
			            PB_EYE_OFF, true, false, false);
		}
	} else {
		add_ctx_row(menu, DOCK_CTX_MODE_CORNER, "Corner Dock",
		            PB_APP_GRID, true, false, true);
		add_ctx_row(menu, DOCK_CTX_MODE_OFF, "Turn Dock Off",
		            PB_EYE_OFF, true, false, false);
	}

	menu->w = is_corner ? 148 : VDOCK_CTX_W;
	int sep_cnt = 0;
	for (int i = 0; i < menu->row_count; i++)
		if (menu->rows[i].sep_before) sep_cnt++;

	if (is_corner) {
		/* Guarantee menu strictly fits inside 164x164 corner dock! */
		menu->row_h = (menu->row_count >= 7) ? 18 : 20;
	} else {
		menu->row_h = VDOCK_CTX_ROW_H;
	}
	menu->h = 8 + menu->row_count * menu->row_h + sep_cnt * 5;
	if (menu->h > buf_h - 8 && buf_h > 40)
		menu->h = buf_h - 8;

	int mx, my;
	if (is_corner) {
		mx = click_x - menu->w / 2;
		my = click_y - menu->h / 2;
	} else {
		/* Float cleanly to the LEFT of the right-edge vertical dock pill */
		mx = buf_w - VDOCK_EDGE_MARGIN - VDOCK_PILL_W - 10 - menu->w;
		my = click_y - menu->h / 2;
	}
	if (mx < 4) mx = 4;
	if (my < 4) my = 4;
	if (mx + menu->w > buf_w - 4) mx = buf_w - menu->w - 4;
	if (my + menu->h > buf_h - 4) my = buf_h - menu->h - 4;
	if (mx < 4) mx = 4;
	if (my < 4) my = 4;

	menu->x = mx;
	menu->y = my;
}

static int ctx_row_top_y(const dock_ctx_menu_t *menu, int row_idx)
{
	int y = 4;
	for (int i = 0; i <= row_idx && i < menu->row_count; i++) {
		if (menu->rows[i].sep_before) y += 5;
		if (i < row_idx) y += menu->row_h;
	}
	return y;
}

bool dock_ctx_point_in(const dock_ctx_menu_t *menu, int x, int y)
{
	if (!menu || !menu->open) return false;
	return x >= menu->x && x < menu->x + menu->w &&
	       y >= menu->y && y < menu->y + menu->h;
}

int dock_ctx_hit_test(const dock_ctx_menu_t *menu, int x, int y)
{
	if (!dock_ctx_point_in(menu, x, y)) return -1;
	int rx = x - menu->x;
	int ry = y - menu->y;
	for (int i = 0; i < menu->row_count; i++) {
		int top = ctx_row_top_y(menu, i);
		if (rx >= 4 && rx < menu->w - 4 && ry >= top && ry < top + menu->row_h)
			return i;
	}
	return -1;
}

void dock_ctx_render(const dock_ctx_menu_t *menu, ui_surface_t *s,
                     const ui_fonts_t *f, const curve_theme_t *t)
{
	if (!menu || !menu->open || !s || !f || !t) return;

	ui_fill_round_rect(s, (float)menu->x, (float)menu->y, (float)menu->w, (float)menu->h,
	                   9.0f, t->bg_popover);
	ui_stroke_round_rect(s, (float)menu->x, (float)menu->y, (float)menu->w, (float)menu->h,
	                     9.0f, 1.0f, t->accent_border);

	for (int i = 0; i < menu->row_count; i++) {
		const dock_ctx_row_t *row = &menu->rows[i];
		int top = ctx_row_top_y(menu, i);
		if (row->sep_before) {
			ui_fill_rect(s, menu->x + 8, menu->y + top - 3, menu->w - 16, 1, t->border);
		}
		int rx = menu->x + 4;
		int ry = menu->y + top;
		int rw = menu->w - 8;
		int rh = menu->row_h;

		bool hov = (menu->hover_row == i && row->enabled);
		if (hov) {
			ui_fill_round_rect(s, (float)rx, (float)ry, (float)rw, (float)rh, 6.0f,
			                   row->accent ? t->accent : t->bg_surface_hover);
		}

		uint32_t fg;
		if (!row->enabled) fg = t->text_muted;
		else if (hov && row->accent) fg = t->on_accent;
		else if (row->accent) fg = t->accent;
		else fg = t->text_primary;

		if (f->icon) {
			ui_draw_glyph_centered(s, f->icon, (float)(rx + 12),
			                       (float)ry + (float)rh * 0.5f, fg, row->glyph);
		}
		if (f->sans_sm) {
			int ty = ry + rh / 2 + (f->sans_sm->ascent - f->sans_sm->descent) / 2;
			ui_draw_text_ellipsize(s, f->sans_sm, rx + 24, ty, rw - 28, fg, row->label);
		}
	}
}

/* ---------- Right-Edge Vertical Dock Layout, Rendering & Input ---------- */

bool vdock_is_tucked(const vdock_state_t *vd, bool ctx_open)
{
	if (!vd) return false;
	return vd->wants_hide && !vd->hovered && !vd->revealed && !ctx_open;
}

int vdock_desired_surface_height(int entry_count, int pinned_count, int out_h, int bar_h)
{
	int oh = out_h > 0 ? out_h : 720;
	int bh = bar_h > 0 ? bar_h : 38;
	int max_h = oh - bh - 24;
	if (max_h < 180) max_h = 180;

	int n = entry_count > 0 ? entry_count : 1;
	bool has_div = (pinned_count > 0 && entry_count > pinned_count);
	int base_h = VDOCK_PAD_Y * 2 + n * (int)VDOCK_ICON_BASE + (n > 1 ? (n - 1) * (int)VDOCK_ICON_GAP : 0) +
	             (has_div ? VDOCK_SEP_H : 0);
	/* Extra vertical headroom so magnification wave and context menu never clip */
	int want_h = base_h + 76;
	if (want_h < 220) want_h = 220;
	if (want_h > max_h) want_h = max_h;
	return want_h;
}

void vdock_compute_layout(const dock_entry_t *entries, int count, int pinned_count,
                          const vdock_state_t *vd, int surf_w, int surf_h,
                          uint64_t now_ms, vdock_layout_t *out)
{
	if (!out) return;
	memset(out, 0, sizeof(*out));
	out->surf_w = surf_w;
	out->surf_h = surf_h;
	out->pill_w = VDOCK_PILL_W;

	float slide = vd ? vd->slide : 0.0f;
	if (slide < 0.0f) slide = 0.0f;
	if (slide > 1.0f) slide = 1.0f;
	int slide_dx = (int)roundf(slide * (float)(VDOCK_PILL_W + VDOCK_EDGE_MARGIN + 8));

	out->pill_x = surf_w - VDOCK_EDGE_MARGIN - VDOCK_PILL_W + slide_dx;
	out->has_divider = (pinned_count > 0 && count > pinned_count);

	int max_pill_h = surf_h - 12;
	if (max_pill_h < 72) max_pill_h = 72;

	/* First pass: compute rest centers to evaluate raised-cosine wave cleanly */
	int rest_h = VDOCK_PAD_Y * 2 +
	             (count > 0 ? count * (int)VDOCK_ICON_BASE + (count - 1) * (int)VDOCK_ICON_GAP : (int)VDOCK_ICON_BASE) +
	             (out->has_divider ? VDOCK_SEP_H : 0);
	int rest_pill_h = rest_h < max_pill_h ? rest_h : max_pill_h;
	int rest_pill_y = (surf_h - rest_pill_h) / 2;
	int rest_scroll = vd ? vd->scroll_px : 0;
	int rest_max_scroll = rest_h > rest_pill_h ? (rest_h - rest_pill_h) : 0;
	if (rest_scroll < 0) rest_scroll = 0;
	if (rest_scroll > rest_max_scroll) rest_scroll = rest_max_scroll;

	float scales[DOCK_MAX_ENTRIES];
	float mag_str = (vd && vd->mag_strength > 0.001f) ? vd->mag_strength : 0.0f;
	float ptr_y = vd ? vd->ptr_y : -1000.0f;

	float ry = (float)(rest_pill_y + VDOCK_PAD_Y - rest_scroll);
	float total_scaled = (float)(VDOCK_PAD_Y * 2);
	if (out->has_divider) total_scaled += (float)VDOCK_SEP_H;

	for (int i = 0; i < count; i++) {
		if (out->has_divider && i == pinned_count)
			ry += (float)VDOCK_SEP_H;
		float rest_cy = ry + VDOCK_ICON_BASE * 0.5f;
		float dist = fabsf(ptr_y - rest_cy);
		scales[i] = dock_mag_scale(dist, VDOCK_MAG_RADIUS, VDOCK_MAX_MAG, mag_str);
		total_scaled += VDOCK_ICON_BASE * scales[i];
		if (i + 1 < count) total_scaled += VDOCK_ICON_GAP;
		ry += VDOCK_ICON_BASE + VDOCK_ICON_GAP;
	}
	if (count == 0) total_scaled = (float)(VDOCK_PAD_Y * 2 + (int)VDOCK_ICON_BASE);

	out->content_h = (int)roundf(total_scaled);
	out->pill_h = out->content_h < max_pill_h ? out->content_h : max_pill_h;
	out->pill_y = (surf_h - out->pill_h) / 2;
	out->clip_y0 = out->pill_y + 4;
	out->clip_y1 = out->pill_y + out->pill_h - 4;
	out->max_scroll = out->content_h > out->pill_h ? (out->content_h - out->pill_h) : 0;

	int scroll = vd ? vd->scroll_px : 0;
	if (scroll < 0) scroll = 0;
	if (scroll > out->max_scroll) scroll = out->max_scroll;
	out->can_scroll_up = (scroll > 0);
	out->can_scroll_down = (scroll < out->max_scroll);

	/* Second pass: place scaled icons anchored to right edge of pill (expanding smoothly LEFT) */
	float icon_right_x = (float)(out->pill_x + out->pill_w - VDOCK_PAD_RIGHT);
	float cur_y = (float)(out->pill_y + VDOCK_PAD_Y - scroll);

	for (int i = 0; i < count; i++) {
		if (out->has_divider && i == pinned_count) {
			out->divider_y = (int)roundf(cur_y + (float)VDOCK_SEP_H * 0.5f - VDOCK_ICON_GAP * 0.5f);
			cur_y += (float)VDOCK_SEP_H;
		}
		float sz = roundf(VDOCK_ICON_BASE * scales[i]);
		float bounce_dx = 0.0f;
		if (vd && vd->bounce_app[0] && entries &&
		    dock_app_id_matches(entries[i].id, vd->bounce_app)) {
			bounce_dx = dock_bounce_offset(vd->bounce_start_ms, now_ms, VDOCK_ICON_BASE);
		}
		out->slots[i].scale = scales[i];
		out->slots[i].size = sz;
		out->slots[i].x = roundf(icon_right_x - sz - bounce_dx);
		out->slots[i].y = roundf(cur_y);
		out->slots[i].cy = out->slots[i].y + sz * 0.5f;
		cur_y += sz + VDOCK_ICON_GAP;
	}
}

void dock_draw_entry_icon(const dock_entry_t *entry, ui_surface_t *s,
                          const ui_fonts_t *f, const curve_theme_t *t,
                          int ix, int iy, int sz, bool hovered, bool pressed,
                          int clip_y0, int clip_y1)
{
	if (!entry || !s || !t) return;
	const dock_icon_bitmap_t *bmp = dock_icon_get(entry->icon_name, entry->id);
	float opacity = pressed ? 0.72f : 1.0f;

	if (bmp && bmp->pixels) {
		/* Highlight backdrop only when selected as context-menu target; during normal
		 * parabolic hover let the magnified PNG icon shine cleanly without a square box! */
		if (hovered && pressed) {
			ui_fill_round_rect(s, (float)(ix - 2), (float)(iy - 2),
			                   (float)(sz + 4), (float)(sz + 4), 10.0f, t->accent_soft);
			ui_stroke_round_rect(s, (float)(ix - 2), (float)(iy - 2),
			                     (float)(sz + 4), (float)(sz + 4), 10.0f, 1.2f, t->accent_border);
		}
		ui_blit_rgba_scaled(s, ix, iy, sz, sz, bmp->pixels, bmp->width, bmp->height,
		                    opacity, clip_y0, clip_y1);
	} else {
		/* Crisp Pebble glyph inside Matte-Dark rounded tile */
		uint32_t bg = hovered ? t->accent : t->bg_surface;
		uint32_t fg = hovered ? t->on_accent : t->text_primary;
		uint32_t bd = hovered ? t->accent : t->border;
		float rad = (float)sz * 0.26f;
		ui_fill_round_rect(s, (float)ix, (float)iy, (float)sz, (float)sz, rad, bg);
		ui_stroke_round_rect(s, (float)ix, (float)iy, (float)sz, (float)sz, rad, 1.0f, bd);
		if (f && (f->icon_lg || f->icon)) {
			struct fcft_font *icf = (sz >= 44 && f->icon_lg) ? f->icon_lg : f->icon;
			ui_draw_glyph_centered(s, icf, (float)ix + (float)sz * 0.5f,
			                       (float)iy + (float)sz * 0.5f, fg,
			                       entry->glyph ? entry->glyph : PB_APP_GRID);
		}
	}
}

void vdock_render(const shell_state_t *st, ui_surface_t *s, const ui_fonts_t *f)
{
	if (!st || !s) return;
	const curve_theme_t *t = shell_state_theme(st);
	ui_clear(s, 0x00000000u);

	if (st->dock_mode != DOCK_MODE_VERTICAL)
		return;

	uint64_t now = shell_now_ms();
	vdock_layout_t lay;
	vdock_compute_layout(st->dock_entries, st->dock_entry_count, st->dock_pinned_count,
	                     &st->vdock, s->width, s->height, now, &lay);

	/* Draw Matte-Dark right-edge pill container */
	ui_fill_round_rect(s, (float)lay.pill_x, (float)lay.pill_y,
	                   (float)lay.pill_w, (float)lay.pill_h, 16.0f, t->bg_shell);
	ui_stroke_round_rect(s, (float)lay.pill_x, (float)lay.pill_y,
	                     (float)lay.pill_w, (float)lay.pill_h, 16.0f, 1.0f, t->border);

	/* Subtle inner top-to-bottom accent edge highlight on right border */
	if (st->vdock.slide >= 0.85f) {
		/* When tucked, render a tiny 3px coral peek bar at right edge */
		ui_fill_round_rect(s, (float)(s->width - 3), (float)(s->height / 2 - 22),
		                   3.0f, 44.0f, 1.5f, t->accent_border);
		return;
	}

	/* Horizontal hairline divider between pinned apps and running unpinned apps */
	if (lay.has_divider && lay.divider_y > lay.clip_y0 && lay.divider_y < lay.clip_y1) {
		ui_fill_rect(s, lay.pill_x + 11, lay.divider_y, lay.pill_w - 22, 1, t->border);
	}

	/* Render icons (draw non-hovered first, then hovered icon on top so magnified icon overlaps cleanly!) */
	int hov_idx = st->dock_ctx.open ? st->dock_ctx.entry_idx : st->vdock.hover_idx;
	for (int pass = 0; pass < 2; pass++) {
		for (int i = 0; i < st->dock_entry_count; i++) {
			bool is_hov = (i == hov_idx);
			if ((pass == 0 && is_hov) || (pass == 1 && !is_hov))
				continue;
			const vdock_slot_geom_t *sg = &lay.slots[i];
			int iy = (int)sg->y;
			int sz = (int)sg->size;
			if (iy + sz < lay.clip_y0 || iy > lay.clip_y1)
				continue;

			const dock_entry_t *e = &st->dock_entries[i];
			bool is_ctx_target = (st->dock_ctx.open && st->dock_ctx.entry_idx == i);
			bool is_pressed = (st->vdock.pressed && st->vdock.pressed_idx == i) || is_ctx_target;
			dock_draw_entry_icon(e, s, f, t, (int)sg->x, iy, sz,
			                     is_hov, is_pressed, lay.clip_y0, lay.clip_y1);

			/* Crisp #EA8383 coral indicator on the right edge of every running app */
			if (e->running) {
				float dot_x = (float)(lay.pill_x + lay.pill_w - 5);
				float dot_cy = sg->cy;
				if (dot_cy >= (float)lay.clip_y0 && dot_cy <= (float)lay.clip_y1) {
					if (e->focused) {
						/* Bright elongated #EA8383 pill dot when focused */
						ui_fill_round_rect(s, dot_x - 1.5f, dot_cy - 6.0f,
						                   3.0f, 12.0f, 1.5f, t->accent);
					} else {
						/* Standard #EA8383 coral dot when running on any workspace */
						ui_fill_circle(s, dot_x, dot_cy, 2.3f, t->accent);
					}
				}
			}
		}
	}

	/* Subtle top/bottom scroll indicator cues when icon list overflows screen height */
	if (lay.can_scroll_up && f && f->icon) {
		ui_fill_round_rect(s, (float)(lay.pill_x + 12), (float)(lay.pill_y + 2),
		                   (float)(lay.pill_w - 24), 10.0f, 4.0f, t->bg_popover);
		ui_fill_round_rect(s, (float)(lay.pill_x + lay.pill_w / 2 - 8), (float)(lay.pill_y + 5),
		                   16.0f, 2.5f, 1.2f, t->accent);
	}
	if (lay.can_scroll_down && f && f->icon) {
		ui_fill_round_rect(s, (float)(lay.pill_x + 12), (float)(lay.pill_y + lay.pill_h - 12),
		                   (float)(lay.pill_w - 24), 10.0f, 4.0f, t->bg_popover);
		ui_fill_round_rect(s, (float)(lay.pill_x + lay.pill_w / 2 - 8), (float)(lay.pill_y + lay.pill_h - 8),
		                   16.0f, 2.5f, 1.2f, t->accent);
	}

	/* Crisp Matte-Dark hover tooltip pill floating to the LEFT of the hovered icon */
	if (!st->dock_ctx.open && !st->vdock.pressed && f && f->sans_sm &&
	    st->vdock.hover_idx >= 0 && st->vdock.hover_idx < st->dock_entry_count) {
		bool dwell_ok = (st->vdock.hover_since_ms == 0) ||
		                (now >= st->vdock.hover_since_ms &&
		                 (now - st->vdock.hover_since_ms) >= VDOCK_TOOLTIP_DWELL_MS);
		if (dwell_ok) {
			const dock_entry_t *he = &st->dock_entries[st->vdock.hover_idx];
			const vdock_slot_geom_t *sg = &lay.slots[st->vdock.hover_idx];
			char tlabel[80];
			if (he->running && he->win_count > 1)
				snprintf(tlabel, sizeof(tlabel), "%s (%d)", he->label, he->win_count);
			else
				safe_copy(tlabel, sizeof(tlabel), he->label);

			int lw = ui_measure_text(f->sans_sm, tlabel);
			int pw = lw + 18;
			int ph = 24;
			int max_pw = (int)sg->x - 16;
			if (max_pw < 48) max_pw = 48;
			if (pw > max_pw) pw = max_pw;

			int px = (int)sg->x - 12 - pw;
			int py = (int)roundf(sg->cy) - ph / 2;
			if (px < 4) px = 4;
			if (py < 4) py = 4;
			if (py + ph > s->height - 4) py = s->height - ph - 4;

			ui_fill_round_rect(s, (float)px, (float)py, (float)pw, (float)ph, 8.0f, t->bg_popover);
			ui_stroke_round_rect(s, (float)px, (float)py, (float)pw, (float)ph, 8.0f, 1.0f, t->accent_border);
			/* Subtle right-pointing accent dot notch toward the hovered icon */
			ui_fill_circle(s, (float)(px + pw + 3), (float)(py + ph / 2), 2.2f, t->accent);

			int ty = py + ph / 2 + (f->sans_sm->ascent - f->sans_sm->descent) / 2;
			ui_draw_text_ellipsize(s, f->sans_sm, px + 9, ty, pw - 18, t->text_primary, tlabel);
		}
	}

	/* Compact Matte-Dark right-click context menu */
	if (st->dock_ctx.open) {
		dock_ctx_render(&st->dock_ctx, s, f, t);
	}
}

int vdock_hit_entry(const shell_state_t *st, int x, int y, int buf_w, int buf_h)
{
	if (!st || st->dock_entry_count <= 0) return -1;
	vdock_layout_t lay;
	vdock_compute_layout(st->dock_entries, st->dock_entry_count, st->dock_pinned_count,
	                     &st->vdock, buf_w, buf_h, shell_now_ms(), &lay);

	/* Check horizontal band covering pill + magnified overhang */
	int hit_x0 = lay.pill_x - (int)roundf(VDOCK_ICON_BASE * (VDOCK_MAX_MAG - 1.0f)) - 8;
	int hit_x1 = buf_w;
	if (x < hit_x0 || x > hit_x1 || y < lay.pill_y || y > lay.pill_y + lay.pill_h)
		return -1;

	for (int i = 0; i < st->dock_entry_count; i++) {
		const vdock_slot_geom_t *sg = &lay.slots[i];
		if (y >= (int)sg->y - 3 && y <= (int)(sg->y + sg->size) + 3 &&
		    x >= (int)sg->x - 6 && x <= lay.pill_x + lay.pill_w + VDOCK_EDGE_MARGIN) {
			return i;
		}
	}
	return -1;
}

bool vdock_tick(shell_state_t *st, uint64_t now_ms)
{
	if (!st || st->dock_mode != DOCK_MODE_VERTICAL)
		return false;

	vdock_state_t *vd = &st->vdock;
	if (vd->last_tick_ms == 0) vd->last_tick_ms = now_ms;
	float dt = (now_ms > vd->last_tick_ms) ? ((float)(now_ms - vd->last_tick_ms) / 1000.0f) : 0.016f;
	if (dt > 0.1f) dt = 0.1f;
	vd->last_tick_ms = now_ms;

	bool dirty = false;

	/* Delayed auto-hide after pointer leave (450ms) */
	if (vd->wants_hide && !vd->hovered && !st->dock_ctx.open && vd->revealed) {
		if (vd->leave_ms == 0) {
			vd->leave_ms = now_ms;
		} else if (now_ms >= vd->leave_ms && (now_ms - vd->leave_ms) >= VDOCK_HIDE_DELAY_MS) {
			vd->revealed = false;
			dirty = true;
		}
	} else {
		vd->leave_ms = 0;
	}

	/* Slide animation (0.0 = visible, 1.0 = tucked off right edge, ~220ms) */
	float target_slide = vdock_is_tucked(vd, st->dock_ctx.open) ? 1.0f : 0.0f;
	if (fabsf(vd->slide - target_slide) > 0.005f) {
		float step = dt / 0.22f;
		if (vd->slide < target_slide) {
			vd->slide += step;
			if (vd->slide > target_slide) vd->slide = target_slide;
		} else {
			vd->slide -= step;
			if (vd->slide < target_slide) vd->slide = target_slide;
		}
		dirty = true;
	} else if (vd->slide != target_slide) {
		vd->slide = target_slide;
		dirty = true;
	}

	/* Parabolic hover magnification strength ease (0 <-> 1 over ~140ms) */
	float target_mag = (vd->hovered && !st->dock_ctx.open && vd->slide < 0.2f) ? 1.0f : 0.0f;
	if (fabsf(vd->mag_strength - target_mag) > 0.005f) {
		float step = dt / 0.14f;
		if (vd->mag_strength < target_mag) {
			vd->mag_strength += step;
			if (vd->mag_strength > target_mag) vd->mag_strength = target_mag;
		} else {
			vd->mag_strength -= step;
			if (vd->mag_strength < target_mag) vd->mag_strength = target_mag;
		}
		dirty = true;
	} else if (vd->mag_strength != target_mag) {
		vd->mag_strength = target_mag;
		dirty = true;
	}

	/* Stop launch bounce once the app starts running or after 6s timeout */
	if (vd->bounce_app[0]) {
		bool now_running = false;
		for (int i = 0; i < st->dock_entry_count; i++) {
			if (st->dock_entries[i].running &&
			    dock_app_id_matches(st->dock_entries[i].id, vd->bounce_app)) {
				now_running = true;
				break;
			}
		}
		if (now_running || (now_ms >= vd->bounce_start_ms && (now_ms - vd->bounce_start_ms) >= 6000ULL)) {
			vd->bounce_app[0] = '\0';
			vd->bounce_start_ms = 0;
			dirty = true;
		} else {
			dirty = true;
		}
	}

	/* Trigger redraw when hover tooltip dwell threshold is crossed */
	if (vd->hover_idx >= 0 && vd->hover_since_ms > 0 && !st->dock_ctx.open &&
	    now_ms >= vd->hover_since_ms &&
	    (now_ms - vd->hover_since_ms) >= VDOCK_TOOLTIP_DWELL_MS &&
	    (now_ms - vd->hover_since_ms) < VDOCK_TOOLTIP_DWELL_MS + 60ULL) {
		dirty = true;
	}

	if (dirty)
		st->want_dock_redraw = true;
	return dirty;
}
