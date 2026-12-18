/* SPDX-License-Identifier: 0BSD */
#ifndef CURVE_SHELL_DESKTOP_APPS_H
#define CURVE_SHELL_DESKTOP_APPS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MAX_DESKTOP_APPS 128

typedef struct desktop_app {
	char id[64];          /* desktop file basename without .desktop */
	char name[64];        /* display name */
	char comment[96];     /* short description */
	char exec_cmd[256];   /* cleaned shell command */
	char categories[128];
	char icon_name[64];   /* .desktop Icon= name (for Frost/hicolor resolution) */
	uint32_t glyph;       /* Pebble codepoint */
	bool terminal;
} desktop_app_t;

typedef struct desktop_app_list {
	desktop_app_t items[MAX_DESKTOP_APPS];
	int count;
} desktop_app_list_t;

/* Scan /usr/share/applications and ~/.local/share/applications + fallbacks */
void desktop_apps_load(desktop_app_list_t *list);

/* Scan a specific directory (also useful for unit testing) */
void desktop_apps_scan_dir(desktop_app_list_t *list, const char *dir_path, bool override_existing);

/* Ensure core fallback apps exist if missing */
void desktop_apps_add_fallbacks(desktop_app_list_t *list);

/* Filter apps matching case-insensitive substring query; returns count written */
int desktop_apps_filter(const desktop_app_list_t *list, const char *query,
                        int *out_indices, int max_out);

/* Map app metadata to Pebble glyph */
uint32_t desktop_app_pick_glyph(const char *name, const char *icon, const char *cats);

/* Clean .desktop Exec= field codes (%f %F %u %U %i %c %k) */
void desktop_exec_clean(const char *raw, char *out, size_t cap);

#endif /* CURVE_SHELL_DESKTOP_APPS_H */
