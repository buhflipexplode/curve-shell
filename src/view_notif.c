/* SPDX-License-Identifier: 0BSD */
/*
 * view_notif.c - Notification Center popover (VIEW_NOTIFICATIONS), the
 * X11 toast, and the glue between notif_dbus (capture) and notif (history).
 *
 * Layout of the 360px Notification Center card:
 *
 *   +--------------------------------------------------+
 *   | Notifications  3              [bell DND] [trash] |  header (52px)
 *   |--------------------------------------------------|
 *   | +----------------------------------------------+ |
 *   | | firefox                          09:41   (x) | |  one card per
 *   | | Download complete                            | |  notification,
 *   | | report.pdf finished downloading and is ...   | |  newest first
 *   | +----------------------------------------------+ |
 *   +--------------------------------------------------+
 */
#include "views.h"
#include "pebble.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#define BTN_LEFT 1u

#define NC_HEADER_H   52
#define NC_LIST_Y     60
#define NC_CARD_H     78
#define NC_CARD_GAP    8
#define NC_MAX_VIS     5
#define NC_EMPTY_H   156

#define NC_ID_DND    801
#define NC_ID_CLEAR  802
#define NC_ID_CARD   900 /* + visible slot */
#define NC_ID_CLOSE  950 /* + visible slot */

#define TOAST_H       78

static bool pt_in(int px, int py, int x, int y, int w, int h)
{
	return px >= x && px < x + w && py >= y && py < y + h;
}

/* ---------- capture glue ---------- */

static int toast_timeout_ms(const notifd_msg_t *m)
{
	if (m->expire_ms > 0) {
		int t = m->expire_ms;
		if (t < 1500) t = 1500;
		if (t > 15000) t = 15000;
		return t;
	}
	if (m->expire_ms == 0) return 0;            /* "never": stays until clicked */
	return m->urgency >= 2 ? 10000 : 5000;
}

static void show_toast(shell_state_t *st, const notif_item_t *it, const notifd_msg_t *m)
{
	if (st->notifd.mode != NOTIFD_SERVER || st->notif.dnd)
		return;
	st->toast = *it;
	st->toast_visible = true;
	int ms = toast_timeout_ms(m);
	st->toast_until_ms = ms > 0 ? shell_now_ms() + (uint64_t)ms : 0;
	st->want_toast_redraw = true;
}

static uint32_t on_notify(void *ud, const notifd_msg_t *m)
{
	shell_state_t *st = ud;
	int64_t now = (int64_t)time(NULL);
	notif_paths_t p;
	notif_paths_get(&p);

	if (m->transient) {
		/* Shown (server mode) but never stored in history */
		notif_load(&p, &st->notif);
		notif_store_t tmp;
		notif_store_init(&tmp);
		notif_store_add(&tmp, m->app, m->summary, m->body, m->urgency, "", 0, now);
		tmp.items[0].id = ++st->notifd.fallback_id;
		show_toast(st, &tmp.items[0], m);
		return tmp.items[0].id;
	}

	int lk = notif_lock(&p);
	notif_load(&p, &st->notif);
	uint32_t id = notif_store_add(&st->notif, m->app, m->summary, m->body,
	                              m->urgency, m->tag, m->replaces_id, now);
	if (st->active_view == VIEW_NOTIFICATIONS)
		st->notif.unread = 0; /* the user is looking at it right now */
	notif_save(&p, &st->notif);
	notif_unlock(lk);
	notif_poke_wm();

	const notif_item_t *it = notif_store_find(&st->notif, id);
	if (it) show_toast(st, it, m);
	if (st->active_view == VIEW_NOTIFICATIONS)
		st->want_redraw = true;
	return id;
}

static void on_close(void *ud, uint32_t id)
{
	shell_state_t *st = ud;
	if (st->toast_visible && st->toast.id == id) {
		st->toast_visible = false;
		st->want_toast_redraw = true;
	}
}

void shell_notif_start(shell_state_t *st, bool own_name)
{
	shell_notif_reload(st);
	if (notifd_start(&st->notifd, own_name, on_notify, on_close, st))
		fprintf(stderr, "curve-shell: notification capture: %s\n",
		        notifd_mode_name(st->notifd.mode));
	else
		fprintf(stderr, "curve-shell: notification capture unavailable (no session bus)\n");
}

int shell_notif_fd(const shell_state_t *st)
{
	return notifd_fd(&st->notifd);
}

void shell_notif_dispatch(shell_state_t *st)
{
	notifd_dispatch(&st->notifd);
}

void shell_notif_reload(shell_state_t *st)
{
	notif_paths_t p;
	notif_paths_get(&p);
	notif_load(&p, &st->notif);
	st->qs.dnd_on = st->notif.dnd;
	if (st->toast_visible && st->notif.dnd) {
		st->toast_visible = false;
		st->want_toast_redraw = true;
	}
	int max_sel = st->notif.count - 1;
	if (st->notif_sel > max_sel) st->notif_sel = max_sel < 0 ? 0 : max_sel;
	if (st->notif_scroll > st->notif_sel) st->notif_scroll = st->notif_sel;
}

void shell_notif_on_open(shell_state_t *st)
{
	notif_apply(NOTIF_OP_MARK_READ, 0, &st->notif);
	st->notif_scroll = 0;
	st->notif_sel = 0;
}

bool shell_notif_tick(shell_state_t *st)
{
	if (!st->toast_visible || st->toast_until_ms == 0)
		return false;
	if (shell_now_ms() < st->toast_until_ms)
		return false;
	st->toast_visible = false;
	st->want_toast_redraw = true;
	notifd_emit_closed(&st->notifd, st->toast.id, 1);
	return true;
}

void shell_notif_stop(shell_state_t *st)
{
	notifd_stop(&st->notifd);
}

/* ---------- geometry ---------- */

static int visible_slots(const shell_state_t *st, int card_h)
{
	if (st->notif.count == 0) return 0;
	int vis = (card_h - NC_LIST_Y - 4) / (NC_CARD_H + NC_CARD_GAP);
	if (vis < 1) vis = 1;
	if (vis > st->notif.count) vis = st->notif.count;
	return vis;
}

int notif_card_height(const shell_state_t *st, int out_h)
{
	if (st->notif.count == 0) return NC_EMPTY_H;
	int vis = st->notif.count < NC_MAX_VIS ? st->notif.count : NC_MAX_VIS;
	int bar_h = st->wm.bar_height > 0 ? st->wm.bar_height : 38;
	int max_h = out_h > 0 ? out_h - (bar_h + 8) - 8 : 100000;
	int h = NC_LIST_Y + vis * (NC_CARD_H + NC_CARD_GAP) + 4;
	while (h > max_h && vis > 1) {
		vis--;
		h = NC_LIST_Y + vis * (NC_CARD_H + NC_CARD_GAP) + 4;
	}
	return h;
}

/* display slot (0 = newest visible) -> item */
static const notif_item_t *slot_item(const shell_state_t *st, int slot)
{
	int disp = st->notif_scroll + slot;
	if (disp < 0 || disp >= st->notif.count) return NULL;
	return &st->notif.items[st->notif.count - 1 - disp];
}

static void card_rect(int slot, int *x, int *y, int *w, int *h)
{
	*x = 12;
	*y = NC_LIST_Y + slot * (NC_CARD_H + NC_CARD_GAP);
	*w = NOTIF_MENU_W - 24;
	*h = NC_CARD_H;
}

static void header_buttons(int *dnd_x, int *clear_x, int *by, int *dnd_w, int *bw, int *bh)
{
	*bw = 34;
	*bh = 26;
	*dnd_w = 66;
	*by = 13;
	*clear_x = NOTIF_MENU_W - 12 - *bw;
	*dnd_x = *clear_x - 6 - *dnd_w;
}

/* ---------- rendering ---------- */

/* Split text into a first line that fits max_w (breaking at a space when
 * possible) and the remainder. */
static void wrap_first_line(struct fcft_font *font, const char *text, int max_w,
                            char *line1, size_t cap1, const char **rest)
{
	size_t len = strlen(text);
	size_t best = 0, last_space = 0;
	char tmp[512];
	for (size_t i = 1; i <= len && i < sizeof(tmp); i++) {
		if (i < len && ((unsigned char)text[i] & 0xC0) == 0x80) continue; /* mid UTF-8 */
		memcpy(tmp, text, i);
		tmp[i] = '\0';
		if (ui_measure_text(font, tmp) > max_w) break;
		best = i;
		if (i < len && text[i] == ' ') last_space = i;
	}
	size_t cut = best;
	if (best < len && last_space > 0) cut = last_space;
	if (cut >= cap1) cut = cap1 - 1;
	memcpy(line1, text, cut);
	line1[cut] = '\0';
	const char *r = text + cut;
	while (*r == ' ') r++;
	*rest = r;
}

static void draw_card(const shell_state_t *st, ui_surface_t *s, const ui_fonts_t *f,
                      const curve_theme_t *t, const notif_item_t *it,
                      int x, int y, int w, int h, bool hov, bool close_hov,
                      bool selected, int64_t now)
{
	ui_fill_round_rect(s, (float)x, (float)y, (float)w, (float)h, 10.0f,
	                   hov ? t->bg_surface_hover : t->bg_surface);
	ui_stroke_round_rect(s, (float)x, (float)y, (float)w, (float)h, 10.0f, 1.0f,
	                     selected ? t->accent_border : t->border);
	if (it->urgency >= 2)
		ui_fill_round_rect(s, (float)(x + 1), (float)(y + 10), 3.0f, (float)(h - 20), 1.5f, t->accent);

	int px = x + 12, inner = w - 24;

	/* Dismiss button (top-right) */
	float bcx = (float)(x + w - 17), bcy = (float)(y + 15);
	if (close_hov) ui_fill_circle(s, bcx, bcy, 10.0f, t->accent);
	ui_draw_glyph_centered(s, f->icon, bcx, bcy,
	                       close_hov ? t->on_accent : t->text_muted, PB_WIN_CLOSE);

	/* App name + time */
	char tl[24];
	notif_time_label(it->time, now, tl, sizeof(tl));
	int tw = ui_measure_text(f->mono, tl);
	int time_x = x + w - 32 - tw;
	ui_draw_text(s, f->mono, time_x, y + 19, t->text_muted, tl);
	ui_draw_text_ellipsize(s, f->sans_sm, px, y + 19, time_x - px - 8, t->text_muted, it->app);

	/* Summary */
	const char *summary = it->summary[0] ? it->summary : it->app;
	ui_draw_text_ellipsize(s, f->sans_bold, px, y + 39, inner, t->text_primary, summary);

	/* Body: up to two wrapped lines */
	if (it->body[0]) {
		char l1[512];
		const char *rest = "";
		wrap_first_line(f->sans_sm, it->body, inner, l1, sizeof(l1), &rest);
		ui_draw_text(s, f->sans_sm, px, y + 56, t->text_secondary, l1);
		if (*rest)
			ui_draw_text_ellipsize(s, f->sans_sm, px, y + 70, inner, t->text_secondary, rest);
	}
	(void)st;
}

void notif_render(const shell_state_t *st, ui_surface_t *s, const ui_fonts_t *f,
                  int ox, int oy, int card_h)
{
	const curve_theme_t *t = shell_state_theme(st);
	int W = NOTIF_MENU_W, H = card_h > 0 ? card_h : NC_EMPTY_H;
	ui_fill_round_rect(s, (float)ox, (float)oy, (float)W, (float)H, 12.0f, t->bg_popover);
	ui_stroke_round_rect(s, (float)ox, (float)oy, (float)W, (float)H, 12.0f, 1.0f, t->border);

	/* Header: title + count, DND pill, Clear all */
	ui_draw_text(s, f->sans_bold, ox + 16, oy + 31, t->text_primary, "Notifications");
	if (st->notif.count > 0) {
		char cnt[16];
		snprintf(cnt, sizeof(cnt), "%d", st->notif.count);
		int tw = ui_measure_text(f->sans_bold, "Notifications");
		ui_draw_text(s, f->mono, ox + 16 + tw + 8, oy + 31, t->text_muted, cnt);
	}

	int dnd_x, clear_x, by, dnd_w, bw, bh;
	header_buttons(&dnd_x, &clear_x, &by, &dnd_w, &bw, &bh);
	{
		bool on = st->notif.dnd, hov = (st->hover_id == NC_ID_DND);
		uint32_t bg = on ? (hov ? t->accent_hover : t->accent) : (hov ? t->bg_surface_hover : t->bg_surface);
		uint32_t fg = on ? t->on_accent : t->text_secondary;
		ui_fill_round_rect(s, (float)(ox + dnd_x), (float)(oy + by), (float)dnd_w, (float)bh, 13.0f, bg);
		ui_stroke_round_rect(s, (float)(ox + dnd_x), (float)(oy + by), (float)dnd_w, (float)bh, 13.0f, 1.0f,
		                     on ? t->accent : t->border);
		ui_draw_glyph_centered(s, f->icon, (float)(ox + dnd_x + 16), (float)(oy + by + bh / 2),
		                       fg, on ? PB_BELL_OFF : PB_BELL);
		ui_draw_text(s, f->sans_bold, ox + dnd_x + 29, oy + by + 17, on ? t->on_accent : t->text_primary, "DND");
	}
	{
		bool hov = (st->hover_id == NC_ID_CLEAR), any = st->notif.count > 0;
		ui_fill_round_rect(s, (float)(ox + clear_x), (float)(oy + by), (float)bw, (float)bh, 13.0f,
		                   hov && any ? t->accent : t->bg_surface);
		ui_stroke_round_rect(s, (float)(ox + clear_x), (float)(oy + by), (float)bw, (float)bh, 13.0f, 1.0f,
		                     hov && any ? t->accent : t->border);
		ui_draw_glyph_centered(s, f->icon, (float)(ox + clear_x + bw / 2), (float)(oy + by + bh / 2),
		                       hov && any ? t->on_accent : (any ? t->text_primary : t->text_muted), PB_TRASH);
	}
	ui_fill_rect(s, ox + 12, oy + NC_HEADER_H, W - 24, 1, t->border);

	if (st->notif.count == 0) {
		float cx = (float)(ox + W / 2);
		ui_draw_glyph_centered(s, f->icon_lg, cx, (float)(oy + 92), t->text_muted,
		                       st->notif.dnd ? PB_BELL_OFF : PB_BELL);
		const char *msg = st->notif.dnd ? "Do Not Disturb is on" : "No notifications";
		int mw = ui_measure_text(f->sans, msg);
		ui_draw_text(s, f->sans, (int)cx - mw / 2, oy + 128, t->text_secondary, msg);
		return;
	}

	int64_t now = (int64_t)time(NULL);
	int vis = visible_slots(st, H);
	for (int slot = 0; slot < vis; slot++) {
		const notif_item_t *it = slot_item(st, slot);
		if (!it) break;
		int x, y, w, h;
		card_rect(slot, &x, &y, &w, &h);
		bool close_hov = (st->hover_id == NC_ID_CLOSE + slot);
		bool hov = close_hov || (st->hover_id == NC_ID_CARD + slot);
		bool sel = (st->notif_scroll + slot == st->notif_sel);
		draw_card(st, s, f, t, it, ox + x, oy + y, w, h, hov, close_hov, sel, now);
	}

	/* Scroll indicator when history is longer than the visible list */
	if (st->notif.count > vis) {
		int track_y = oy + NC_LIST_Y, track_h = vis * (NC_CARD_H + NC_CARD_GAP) - NC_CARD_GAP;
		int thumb_h = track_h * vis / st->notif.count;
		if (thumb_h < 16) thumb_h = 16;
		int max_scroll = st->notif.count - vis;
		int thumb_y = track_y + (track_h - thumb_h) * st->notif_scroll / (max_scroll > 0 ? max_scroll : 1);
		ui_fill_round_rect(s, (float)(ox + W - 6), (float)thumb_y, 3.0f, (float)thumb_h, 1.5f, t->text_muted);
	}
}

/* ---------- input ---------- */

int notif_hover_id(const shell_state_t *st, int rx, int ry, int card_h)
{
	int dnd_x, clear_x, by, dnd_w, bw, bh;
	header_buttons(&dnd_x, &clear_x, &by, &dnd_w, &bw, &bh);
	if (pt_in(rx, ry, dnd_x, by, dnd_w, bh)) return NC_ID_DND;
	if (pt_in(rx, ry, clear_x, by, bw, bh)) return NC_ID_CLEAR;
	int vis = visible_slots(st, card_h);
	for (int slot = 0; slot < vis; slot++) {
		int x, y, w, h;
		card_rect(slot, &x, &y, &w, &h);
		if (pt_in(rx, ry, x + w - 30, y + 3, 26, 24)) return NC_ID_CLOSE + slot;
		if (pt_in(rx, ry, x, y, w, h)) return NC_ID_CARD + slot;
	}
	return -1;
}

static void clamp_scroll(shell_state_t *st)
{
	int vis = visible_slots(st, st->view_h);
	int max_scroll = st->notif.count - (vis > 0 ? vis : 1);
	if (max_scroll < 0) max_scroll = 0;
	if (st->notif_sel >= st->notif.count) st->notif_sel = st->notif.count - 1;
	if (st->notif_sel < 0) st->notif_sel = 0;
	if (st->notif_scroll > max_scroll) st->notif_scroll = max_scroll;
	if (st->notif_scroll < 0) st->notif_scroll = 0;
}

static void after_change(shell_state_t *st)
{
	st->qs.dnd_on = st->notif.dnd;
	snprintf(st->qs.dnd_sub, sizeof(st->qs.dnd_sub), "%s", st->notif.dnd ? "Silenced" : "Alerts on");
	if (st->toast_visible && st->notif.dnd) {
		st->toast_visible = false;
		st->want_toast_redraw = true;
	}
	clamp_scroll(st);
	st->want_redraw = true;
}

static void dismiss_display_index(shell_state_t *st, int disp)
{
	if (disp < 0 || disp >= st->notif.count) return;
	uint32_t id = st->notif.items[st->notif.count - 1 - disp].id;
	notif_apply(NOTIF_OP_DISMISS, id, &st->notif);
	notifd_emit_closed(&st->notifd, id, 2);
	if (st->toast_visible && st->toast.id == id) {
		st->toast_visible = false;
		st->want_toast_redraw = true;
	}
	after_change(st);
}

void notif_click(shell_state_t *st, int rx, int ry, uint32_t button, int card_h)
{
	if (button != BTN_LEFT) return;
	int id = notif_hover_id(st, rx, ry, card_h);
	if (id == NC_ID_DND) {
		notif_apply(NOTIF_OP_DND_TOGGLE, 0, &st->notif);
		after_change(st);
	} else if (id == NC_ID_CLEAR) {
		if (st->notif.count > 0) {
			notif_apply(NOTIF_OP_CLEAR, 0, &st->notif);
			after_change(st);
		}
	} else if (id >= NC_ID_CLOSE && id < NC_ID_CLOSE + NC_MAX_VIS * 4) {
		dismiss_display_index(st, st->notif_scroll + (id - NC_ID_CLOSE));
	} else if (id >= NC_ID_CARD && id < NC_ID_CLOSE) {
		st->notif_sel = st->notif_scroll + (id - NC_ID_CARD);
		st->want_redraw = true;
	}
}

void notif_scroll(shell_state_t *st, int delta_steps)
{
	int prev = st->notif_scroll;
	st->notif_scroll += delta_steps;
	clamp_scroll(st);
	if (st->notif_scroll != prev) st->want_redraw = true;
}

void notif_key(shell_state_t *st, uint32_t keysym)
{
	int vis = visible_slots(st, st->view_h);
	switch (keysym) {
	case XKB_KEY_Down:
		if (st->notif_sel + 1 < st->notif.count) st->notif_sel++;
		break;
	case XKB_KEY_Up:
		if (st->notif_sel > 0) st->notif_sel--;
		break;
	case XKB_KEY_Delete:
	case XKB_KEY_BackSpace:
		dismiss_display_index(st, st->notif_sel);
		break;
	case XKB_KEY_d:
	case XKB_KEY_D:
		notif_apply(NOTIF_OP_DND_TOGGLE, 0, &st->notif);
		after_change(st);
		break;
	case XKB_KEY_c:
	case XKB_KEY_C:
		notif_apply(NOTIF_OP_CLEAR, 0, &st->notif);
		after_change(st);
		break;
	default:
		return;
	}
	/* keep the selection visible */
	if (vis > 0) {
		if (st->notif_sel < st->notif_scroll) st->notif_scroll = st->notif_sel;
		if (st->notif_sel >= st->notif_scroll + vis) st->notif_scroll = st->notif_sel - vis + 1;
	}
	clamp_scroll(st);
	st->want_redraw = true;
}

/* ---------- toast (X11 server mode) ---------- */

int toast_height(const shell_state_t *st)
{
	(void)st;
	return TOAST_H;
}

void toast_render(const shell_state_t *st, ui_surface_t *s, const ui_fonts_t *f)
{
	const curve_theme_t *t = shell_state_theme(st);
	const notif_item_t *it = &st->toast;
	int W = TOAST_W, H = TOAST_H;
	ui_clear(s, 0x00000000u);
	ui_fill_round_rect(s, 0.0f, 0.0f, (float)W, (float)H, 10.0f, t->bg_popover);
	ui_stroke_round_rect(s, 1.0f, 1.0f, (float)(W - 2), (float)(H - 2), 9.0f, 2.0f, t->accent);

	ui_fill_circle(s, 30.0f, (float)(H / 2), 15.0f, t->accent);
	ui_draw_glyph_centered(s, f->icon, 30.0f, (float)(H / 2), t->on_accent, PB_BELL);

	int px = 56, inner = W - px - 14;
	char tl[24];
	notif_time_label(it->time, (int64_t)time(NULL), tl, sizeof(tl));
	int tw = ui_measure_text(f->mono, tl);
	ui_draw_text(s, f->mono, W - 14 - tw, 22, t->text_muted, tl);
	ui_draw_text_ellipsize(s, f->sans_sm, px, 22, inner - tw - 8, t->text_muted, it->app);
	ui_draw_text_ellipsize(s, f->sans_bold, px, 42, inner, t->text_primary,
	                       it->summary[0] ? it->summary : it->app);
	if (it->body[0])
		ui_draw_text_ellipsize(s, f->sans_sm, px, 60, inner, t->text_secondary, it->body);
}

void toast_click(shell_state_t *st)
{
	if (!st->toast_visible) return;
	st->toast_visible = false;
	st->want_toast_redraw = true;
	notifd_emit_closed(&st->notifd, st->toast.id, 2);
}
