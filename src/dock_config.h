/* SPDX-License-Identifier: 0BSD */
#ifndef CURVE_SHELL_DOCK_CONFIG_H
#define CURVE_SHELL_DOCK_CONFIG_H

#include "desktop_apps.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DOCK_MAX_PINNED 64

typedef enum dock_mode {
	DOCK_MODE_CORNER   = 0,
	DOCK_MODE_VERTICAL = 1,
	DOCK_MODE_OFF      = 2,
} dock_mode_t;

typedef struct dock_config {
	dock_mode_t dock_mode;
	dock_mode_t last_active_mode; /* remembers Corner vs Vertical across Off toggle */
	bool dock_hidden;             /* always synchronized: dock_mode == DOCK_MODE_OFF */
	char pinned[DOCK_MAX_PINNED][64];
	int  pinned_count;
} dock_config_t;

const char *dock_mode_name(dock_mode_t mode);
const char *dock_mode_label(dock_mode_t mode);
bool        dock_mode_parse(const char *str, dock_mode_t *out);
dock_mode_t dock_mode_next(dock_mode_t mode);
void        dock_config_set_mode(dock_config_t *cfg, dock_mode_t mode);

typedef struct dock_resolved_item {
	char id[64];
	char label[64];
	char cmd[256];      /* empty for internal shell view trigger */
	char icon_name[64];
	uint32_t glyph;
	int open_view;      /* shell_view_t (0 = VIEW_NONE) */
} dock_resolved_item_t;

/* Config file path: $HOME/.config/curve/dock.conf */
void dock_config_path(char *out, size_t cap);

/* Populate default Curve Linux dock config (5 sensible apps, dock visible) */
void dock_config_defaults(dock_config_t *cfg);

/* Pure parse/format helpers (unit-tested) */
bool dock_config_parse(const char *text, dock_config_t *cfg);
int  dock_config_format(const dock_config_t *cfg, char *out, size_t cap);

/* Persistent load/save (~/.config/curve/dock.conf, atomic rename on save) */
bool dock_config_load(dock_config_t *cfg);
bool dock_config_save(const dock_config_t *cfg);

/* Pin list queries & mutations */
int  dock_config_find(const dock_config_t *cfg, const char *app_id);
bool dock_config_is_pinned(const dock_config_t *cfg, const char *app_id);
bool dock_config_pin(dock_config_t *cfg, const char *app_id);
bool dock_config_unpin(dock_config_t *cfg, const char *app_id);
bool dock_config_toggle_pin(dock_config_t *cfg, const char *app_id, bool *out_now_pinned);
bool dock_config_move(dock_config_t *cfg, int idx, int delta);

/* Normalize user-supplied app id or display name against installed desktop apps */
bool dock_normalize_app_id(const desktop_app_list_t *apps, const char *input,
                           char *out, size_t cap);

/* Resolve pinned app IDs into renderable/launchable dock items */
int dock_resolve_items(const dock_config_t *cfg, const desktop_app_list_t *apps,
                       dock_resolved_item_t *out, int max_out);

#endif /* CURVE_SHELL_DOCK_CONFIG_H */
