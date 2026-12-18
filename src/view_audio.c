/* SPDX-License-Identifier: 0BSD */
/*
 * view_audio.c - Speaker / microphone device and sound-profile selectors at
 * the bottom of the Quick Settings panel.
 *
 * Collapsed, the section is two selector rows:
 *
 *   [spk] Elgato Wave 3 Analog Stereo                 v
 *         Output - Analog Stereo Output + Mono Input
 *   [mic] NYK NEMESIS Analog Stereo                   v
 *         Input - Analog Stereo Input
 *
 * Clicking a selector (or Enter on it) expands an inline list below it with
 * a DEVICE group (every sink/source plus sleeping cards such as an
 * "HD-Audio Generic" whose profile is Off) and a PROFILE group (profiles of
 * the card behind the current default device).  Only one selector is
 * expanded at a time; the panel grows and scrolls as needed (views.c).
 *
 * Every row is produced by build_layout(), and rendering, hit-testing and
 * keyboard focus all walk that same row list, so hitboxes always match what
 * is drawn.
 */
#include "views.h"
#include "pebble.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#define SEL_H    44
#define SEL_GAP   6
#define GROUP_H  22
#define OPT_H    28
#define TOP_PAD   9
#define MAX_OPTS (AUDIO_MAX_DEVICES + AUDIO_MAX_CARDS + AUDIO_MAX_PROFILES)
#define MAX_ROWS (2 + 4 + 2 * MAX_OPTS)

typedef enum { AO_DEVICE, AO_SLEEPING, AO_PROFILE } ao_kind_t;

typedef struct aopt {
	ao_kind_t kind;
	int dev;      /* AO_DEVICE: index into sinks[]/sources[] */
	int card;     /* AO_SLEEPING / AO_PROFILE: index into cards[] */
	int profile;  /* AO_PROFILE: index into cards[card].profiles[] */
} aopt_t;

typedef enum { AR_SELECT, AR_GROUP, AR_OPT } ar_kind_t;

typedef struct arow {
	ar_kind_t kind;
	audio_dir_t dir;
	int opt;      /* AR_OPT: index into layout opts[dir][] */
	int y, h;     /* relative to section origin y0 */
	int id;       /* hover/focus id, -1 for group labels */
	const char *group;
} arow_t;

typedef struct alayout {
	aopt_t opts[2][MAX_OPTS];
	int nopt[2];
	int ndev_group[2]; /* options in the DEVICE group (devices + sleeping cards) */
	bool show[2];
	arow_t rows[MAX_ROWS];
	int nrows;
	int height;
} alayout_t;

static const audio_device_t *dev_list(const audio_state_t *as, audio_dir_t dir, int *count)
{
	*count = dir == AUDIO_OUTPUT ? as->sink_count : as->source_count;
	return dir == AUDIO_OUTPUT ? as->sinks : as->sources;
}

static void build_opts(const audio_state_t *as, audio_dir_t dir, alayout_t *L)
{
	int n = 0, count = 0;
	dev_list(as, dir, &count);
	for (int i = 0; i < count && n < MAX_OPTS; i++)
		L->opts[dir][n++] = (aopt_t){ AO_DEVICE, i, -1, -1 };

	int sleeping[AUDIO_MAX_CARDS];
	int ns = audio_sleeping_cards(as, dir, sleeping, AUDIO_MAX_CARDS);
	for (int i = 0; i < ns && n < MAX_OPTS; i++)
		L->opts[dir][n++] = (aopt_t){ AO_SLEEPING, -1, sleeping[i], -1 };
	L->ndev_group[dir] = n;

	int def = audio_default_index(as, dir);
	const audio_device_t *list = dev_list(as, dir, &count);
	if (as->have_pactl && def >= 0 && list[def].card >= 0) {
		int ci = list[def].card;
		const audio_card_t *c = &as->cards[ci];
		for (int p = 0; p < c->profile_count && n < MAX_OPTS; p++) {
			if (audio_profile_matches(&c->profiles[p], dir))
				L->opts[dir][n++] = (aopt_t){ AO_PROFILE, -1, ci, p };
		}
	}
	L->nopt[dir] = n;
	L->show[dir] = L->ndev_group[dir] > 0;
}

static void push_row(alayout_t *L, arow_t r)
{
	if (L->nrows < MAX_ROWS) L->rows[L->nrows++] = r;
}

static void build_layout(const shell_state_t *st, alayout_t *L)
{
	memset(L, 0, sizeof(*L));
	const audio_state_t *as = &st->audio;
	build_opts(as, AUDIO_OUTPUT, L);
	build_opts(as, AUDIO_INPUT, L);
	if (!L->show[AUDIO_OUTPUT] && !L->show[AUDIO_INPUT]) return;

	int y = TOP_PAD;
	for (int d = 0; d < 2; d++) {
		audio_dir_t dir = (audio_dir_t)d;
		if (!L->show[dir]) continue;
		if (y > TOP_PAD) y += SEL_GAP;
		push_row(L, (arow_t){ AR_SELECT, dir, -1, y, SEL_H,
		                      dir == AUDIO_OUTPUT ? QS_ID_OUT_SELECT : QS_ID_IN_SELECT, NULL });
		y += SEL_H;

		bool expanded = (dir == AUDIO_OUTPUT && st->qs_expand == QS_EXPAND_OUTPUT) ||
		                (dir == AUDIO_INPUT && st->qs_expand == QS_EXPAND_INPUT);
		if (!expanded) continue;
		int base = dir == AUDIO_OUTPUT ? QS_ID_OUT_OPT : QS_ID_IN_OPT;
		y += 4;
		for (int i = 0; i < L->nopt[dir]; i++) {
			if (i == 0) {
				push_row(L, (arow_t){ AR_GROUP, dir, -1, y, GROUP_H, -1, "DEVICE" });
				y += GROUP_H;
			}
			if (i == L->ndev_group[dir]) {
				push_row(L, (arow_t){ AR_GROUP, dir, -1, y, GROUP_H, -1, "PROFILE" });
				y += GROUP_H;
			}
			push_row(L, (arow_t){ AR_OPT, dir, i, y, OPT_H, base + i, NULL });
			y += OPT_H;
		}
		y += 2;
	}
	L->height = y + 2;
}

int qs_audio_height(const shell_state_t *st)
{
	alayout_t L;
	build_layout(st, &L);
	return L.height;
}

/* ---------- labels ---------- */

static bool ci_has(const char *hay, const char *needle)
{
	size_t n = strlen(needle);
	for (const char *p = hay; *p; p++) {
		size_t i = 0;
		while (i < n && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
			i++;
		if (i == n) return true;
	}
	return false;
}

static const char *profile_desc(const audio_card_t *c, const char *name)
{
	for (int i = 0; i < c->profile_count; i++) {
		if (strcmp(c->profiles[i].name, name) == 0)
			return c->profiles[i].desc[0] ? c->profiles[i].desc : c->profiles[i].name;
	}
	return name;
}

static void selector_text(const audio_state_t *as, audio_dir_t dir,
                          const char **title, char *sub, size_t subcap, uint32_t *glyph)
{
	int count = 0;
	const audio_device_t *list = dev_list(as, dir, &count);
	int def = audio_default_index(as, dir);
	const char *kind = dir == AUDIO_OUTPUT ? "Output" : "Input";
	*glyph = dir == AUDIO_OUTPUT ? PB_SPEAKER : PB_MIC;
	if (def < 0) {
		*title = dir == AUDIO_OUTPUT ? "No output device" : "No active microphone";
		snprintf(sub, subcap, "%s - choose a device", kind);
		return;
	}
	const audio_device_t *d = &list[def];
	*title = audio_device_label(d);
	if (dir == AUDIO_OUTPUT && (ci_has(d->desc, "headphone") || ci_has(d->desc, "headset")))
		*glyph = PB_HEADPHONES;
	if (d->card >= 0 && as->cards[d->card].active[0])
		snprintf(sub, subcap, "%s - %s", kind, profile_desc(&as->cards[d->card], as->cards[d->card].active));
	else
		snprintf(sub, subcap, "%s", kind);
}

/* Label, right-hand tag and "active" flag of an option */
static void option_text(const audio_state_t *as, audio_dir_t dir, const aopt_t *o,
                        const char **label, const char **tag, bool *active)
{
	int count = 0;
	const audio_device_t *list = dev_list(as, dir, &count);
	*tag = "";
	*active = false;
	switch (o->kind) {
	case AO_DEVICE:
		*label = audio_device_label(&list[o->dev]);
		*active = list[o->dev].is_default;
		if (dir == AUDIO_INPUT && list[o->dev].muted) *tag = "Muted";
		break;
	case AO_SLEEPING: {
		const audio_card_t *c = &as->cards[o->card];
		*label = c->desc[0] ? c->desc : c->name;
		*tag = "Off";
		break;
	}
	case AO_PROFILE: {
		const audio_card_t *c = &as->cards[o->card];
		const audio_profile_t *p = &c->profiles[o->profile];
		*label = p->desc[0] ? p->desc : p->name;
		*active = strcmp(c->active, p->name) == 0;
		if (!p->available) *tag = "Unplugged";
		break;
	}
	}
}

/* ---------- rendering ---------- */

void qs_audio_render(const shell_state_t *st, ui_surface_t *s, const ui_fonts_t *f,
                     int ox, int oy, int y0, int card_w)
{
	alayout_t L;
	build_layout(st, &L);
	if (L.height <= 0) return;
	const curve_theme_t *t = shell_state_theme(st);
	const audio_state_t *as = &st->audio;

	ui_fill_rect(s, ox + 12, oy + y0, card_w - 24, 1, t->border);

	for (int i = 0; i < L.nrows; i++) {
		const arow_t *r = &L.rows[i];
		int ry = oy + y0 + r->y;
		bool hov = r->id >= 0 && st->hover_id == r->id;
		bool foc = r->id >= 0 && st->qs_focus == r->id;

		if (r->kind == AR_SELECT) {
			bool expanded = (r->dir == AUDIO_OUTPUT && st->qs_expand == QS_EXPAND_OUTPUT) ||
			                (r->dir == AUDIO_INPUT && st->qs_expand == QS_EXPAND_INPUT);
			int x = ox + 12, w = card_w - 24;
			ui_fill_round_rect(s, (float)x, (float)ry, (float)w, (float)r->h, 10.0f,
			                   hov ? t->bg_surface_hover : t->bg_surface);
			ui_stroke_round_rect(s, (float)x, (float)ry, (float)w, (float)r->h, 10.0f,
			                     foc ? 2.0f : 1.0f,
			                     (foc || expanded) ? t->accent_border : t->border);
			const char *title;
			char sub[192];
			uint32_t glyph;
			selector_text(as, r->dir, &title, sub, sizeof(sub), &glyph);
			ui_fill_circle(s, (float)(x + 22), (float)(ry + 22), 14.0f, t->bg_input);
			ui_draw_glyph_centered(s, f->icon, (float)(x + 22), (float)(ry + 22),
			                       t->text_primary, glyph);
			ui_draw_text_ellipsize(s, f->sans_bold, x + 44, ry + 19, w - 44 - 30,
			                       t->text_primary, title);
			ui_draw_text_ellipsize(s, f->sans_sm, x + 44, ry + 35, w - 44 - 30,
			                       t->text_muted, sub);
			ui_draw_glyph_centered(s, f->icon, (float)(x + w - 16), (float)(ry + 22),
			                       expanded ? t->accent : t->text_muted,
			                       expanded ? PB_CHEVRON_UP : PB_CHEVRON_DOWN);
		} else if (r->kind == AR_GROUP) {
			ui_draw_text(s, f->sans_sm, ox + 20, ry + 15, t->text_muted, r->group);
		} else {
			const aopt_t *o = &L.opts[r->dir][r->opt];
			const char *label, *tag;
			bool active;
			option_text(as, r->dir, o, &label, &tag, &active);
			int x = ox + 16, w = card_w - 32;
			if (hov || foc)
				ui_fill_round_rect(s, (float)x, (float)(ry + 1), (float)w, (float)(r->h - 2), 7.0f,
				                   t->bg_surface_hover);
			if (foc)
				ui_stroke_round_rect(s, (float)x, (float)(ry + 1), (float)w, (float)(r->h - 2), 7.0f,
				                     1.0f, t->accent_border);
			if (active)
				ui_draw_glyph_centered(s, f->icon, (float)(x + 13), (float)(ry + r->h / 2),
				                       t->accent, PB_CHECK);
			int tag_w = tag[0] ? ui_measure_text(f->sans_sm, tag) : 0;
			if (tag[0])
				ui_draw_text(s, f->sans_sm, x + w - 10 - tag_w, ry + 18, t->text_muted, tag);
			ui_draw_text_ellipsize(s, active ? f->sans_bold : f->sans, x + 28, ry + 18,
			                       w - 28 - (tag_w ? tag_w + 18 : 10),
			                       active ? t->text_primary : t->text_secondary, label);
		}
	}
}

/* ---------- hit testing & actions ---------- */

int qs_audio_hit(const shell_state_t *st, int rx, int ry, int y0, int card_w)
{
	alayout_t L;
	build_layout(st, &L);
	int y = ry - y0;
	for (int i = 0; i < L.nrows; i++) {
		const arow_t *r = &L.rows[i];
		if (r->id < 0) continue;
		int x0 = r->kind == AR_SELECT ? 12 : 16;
		int w = card_w - 2 * x0;
		if (rx >= x0 && rx < x0 + w && y >= r->y && y < r->y + r->h)
			return r->id;
	}
	return -1;
}

static bool find_row(const alayout_t *L, int id, const arow_t **out)
{
	for (int i = 0; i < L->nrows; i++) {
		if (L->rows[i].id == id) {
			*out = &L->rows[i];
			return true;
		}
	}
	return false;
}

bool qs_audio_activate(shell_state_t *st, int id)
{
	if (id == QS_ID_OUT_SELECT) {
		st->qs_expand = st->qs_expand == QS_EXPAND_OUTPUT ? QS_EXPAND_NONE : QS_EXPAND_OUTPUT;
		st->want_redraw = true;
		return true;
	}
	if (id == QS_ID_IN_SELECT) {
		st->qs_expand = st->qs_expand == QS_EXPAND_INPUT ? QS_EXPAND_NONE : QS_EXPAND_INPUT;
		st->want_redraw = true;
		return true;
	}

	alayout_t L;
	build_layout(st, &L);
	const arow_t *r = NULL;
	if (!find_row(&L, id, &r) || r->kind != AR_OPT) return false;
	const aopt_t o = L.opts[r->dir][r->opt];
	audio_state_t *as = &st->audio;

	switch (o.kind) {
	case AO_DEVICE:
		audio_select_device(as, r->dir, o.dev);
		audio_refresh(as);
		break;
	case AO_SLEEPING: {
		/* Wake the card with its best profile, then make its device default */
		int best = audio_card_best_profile(&as->cards[o.card], r->dir);
		if (best >= 0) audio_set_card_profile(as, o.card, best, r->dir);
		break;
	}
	case AO_PROFILE:
		audio_set_card_profile(as, o.card, o.profile, r->dir);
		break;
	}
	/* speaker volume shown in the slider belongs to the (new) default sink */
	if (r->dir == AUDIO_OUTPUT) {
		int def = audio_default_index(as, AUDIO_OUTPUT);
		if (def >= 0) {
			st->qs.vol_pct = as->sinks[def].vol_pct > 100 ? 100 : as->sinks[def].vol_pct;
			st->qs.vol_muted = as->sinks[def].muted;
		}
	}
	st->want_redraw = true;
	return true;
}

int qs_audio_focus_ids(const shell_state_t *st, int *ids, int cap)
{
	alayout_t L;
	build_layout(st, &L);
	int n = 0;
	for (int i = 0; i < L.nrows && n < cap; i++) {
		if (L.rows[i].id >= 0) ids[n++] = L.rows[i].id;
	}
	return n;
}

bool qs_audio_item_span(const shell_state_t *st, int id, int y0, int *y, int *h)
{
	alayout_t L;
	build_layout(st, &L);
	const arow_t *r = NULL;
	if (!find_row(&L, id, &r)) return false;
	*y = y0 + r->y;
	*h = r->h;
	return true;
}
