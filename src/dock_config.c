/* SPDX-License-Identifier: 0BSD */
#include "dock_config.h"
#include "pebble.h"
#include "views.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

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

static bool sanitize_id(const char *raw, char *out, size_t cap)
{
	if (!raw || !out || cap < 2) return false;
	while (*raw && isspace((unsigned char)*raw)) raw++;
	size_t len = strlen(raw);
	while (len > 0 && isspace((unsigned char)raw[len - 1])) len--;
	if (len == 0) return false;

	size_t w = 0;
	for (size_t i = 0; i < len && w + 1 < cap; i++) {
		unsigned char c = (unsigned char)raw[i];
		if (c == ',' || c == '\n' || c == '\r' || c == '\t' || c < 0x20)
			continue;
		out[w++] = (char)c;
	}
	while (w > 0 && out[w - 1] == ' ') w--;
	out[w] = '\0';
	return w > 0;
}

void dock_config_path(char *out, size_t cap)
{
	if (!out || cap == 0) return;
	const char *env = getenv("CURVE_DOCK_CONF");
	if (env && *env) {
		safe_copy(out, cap, env);
		return;
	}
	const char *home = getenv("HOME");
	if (home && *home) {
		snprintf(out, cap, "%s/.config/curve/dock.conf", home);
	} else {
		snprintf(out, cap, "/tmp/curve-dock-%u.conf", (unsigned)getuid());
	}
}

const char *dock_mode_name(dock_mode_t mode)
{
	switch (mode) {
	case DOCK_MODE_VERTICAL: return "vertical";
	case DOCK_MODE_OFF:      return "off";
	case DOCK_MODE_CORNER:
	default:                 return "corner";
	}
}

const char *dock_mode_label(dock_mode_t mode)
{
	switch (mode) {
	case DOCK_MODE_VERTICAL: return "Vertical";
	case DOCK_MODE_OFF:      return "Off";
	case DOCK_MODE_CORNER:
	default:                 return "Corner";
	}
}

bool dock_mode_parse(const char *str, dock_mode_t *out)
{
	if (!str || !*str) return false;
	if (strcasecmp(str, "corner") == 0 || strcasecmp(str, "radial") == 0) {
		if (out) *out = DOCK_MODE_CORNER;
		return true;
	}
	if (strcasecmp(str, "vertical") == 0 || strcasecmp(str, "right") == 0 ||
	    strcasecmp(str, "side") == 0) {
		if (out) *out = DOCK_MODE_VERTICAL;
		return true;
	}
	if (strcasecmp(str, "off") == 0 || strcasecmp(str, "hidden") == 0 ||
	    strcasecmp(str, "none") == 0) {
		if (out) *out = DOCK_MODE_OFF;
		return true;
	}
	return false;
}

dock_mode_t dock_mode_next(dock_mode_t mode)
{
	switch (mode) {
	case DOCK_MODE_CORNER:   return DOCK_MODE_VERTICAL;
	case DOCK_MODE_VERTICAL: return DOCK_MODE_OFF;
	case DOCK_MODE_OFF:
	default:                 return DOCK_MODE_CORNER;
	}
}

void dock_config_set_mode(dock_config_t *cfg, dock_mode_t mode)
{
	if (!cfg) return;
	if (mode != DOCK_MODE_CORNER && mode != DOCK_MODE_VERTICAL && mode != DOCK_MODE_OFF)
		mode = DOCK_MODE_CORNER;
	if (mode != DOCK_MODE_OFF)
		cfg->last_active_mode = mode;
	else if (cfg->last_active_mode != DOCK_MODE_CORNER &&
	         cfg->last_active_mode != DOCK_MODE_VERTICAL)
		cfg->last_active_mode = DOCK_MODE_CORNER;
	cfg->dock_mode = mode;
	cfg->dock_hidden = (mode == DOCK_MODE_OFF);
}

void dock_config_defaults(dock_config_t *cfg)
{
	if (!cfg) return;
	memset(cfg, 0, sizeof(*cfg));
	cfg->dock_mode = DOCK_MODE_CORNER;
	cfg->last_active_mode = DOCK_MODE_CORNER;
	cfg->dock_hidden = false;
	static const char *DEFAULTS[5] = {
		"foot", "firefox", "thunar", "ee", "settings"
	};
	for (int i = 0; i < 5 && i < DOCK_MAX_PINNED; i++) {
		safe_copy(cfg->pinned[cfg->pinned_count++], 64, DEFAULTS[i]);
	}
}

int dock_config_find(const dock_config_t *cfg, const char *app_id)
{
	if (!cfg || !app_id || !*app_id) return -1;
	for (int i = 0; i < cfg->pinned_count; i++) {
		if (strcasecmp(cfg->pinned[i], app_id) == 0)
			return i;
	}
	return -1;
}

bool dock_config_is_pinned(const dock_config_t *cfg, const char *app_id)
{
	return dock_config_find(cfg, app_id) >= 0;
}

bool dock_config_pin(dock_config_t *cfg, const char *app_id)
{
	if (!cfg || !app_id) return false;
	char clean[64];
	if (!sanitize_id(app_id, clean, sizeof(clean)))
		return false;
	if (dock_config_find(cfg, clean) >= 0)
		return false;
	if (cfg->pinned_count >= DOCK_MAX_PINNED)
		return false;
	safe_copy(cfg->pinned[cfg->pinned_count++], 64, clean);
	return true;
}

bool dock_config_unpin(dock_config_t *cfg, const char *app_id)
{
	if (!cfg || !app_id) return false;
	int idx = dock_config_find(cfg, app_id);
	if (idx < 0) return false;
	for (int i = idx; i + 1 < cfg->pinned_count; i++) {
		memcpy(cfg->pinned[i], cfg->pinned[i + 1], sizeof(cfg->pinned[i]));
	}
	cfg->pinned_count--;
	if (cfg->pinned_count >= 0 && cfg->pinned_count < DOCK_MAX_PINNED)
		cfg->pinned[cfg->pinned_count][0] = '\0';
	return true;
}

bool dock_config_toggle_pin(dock_config_t *cfg, const char *app_id, bool *out_now_pinned)
{
	if (!cfg || !app_id) return false;
	if (dock_config_is_pinned(cfg, app_id)) {
		bool ok = dock_config_unpin(cfg, app_id);
		if (out_now_pinned) *out_now_pinned = false;
		return ok;
	}
	bool ok = dock_config_pin(cfg, app_id);
	if (out_now_pinned) *out_now_pinned = ok;
	return ok;
}

bool dock_config_move(dock_config_t *cfg, int idx, int delta)
{
	if (!cfg || idx < 0 || idx >= cfg->pinned_count) return false;
	int target = idx + delta;
	if (target < 0 || target >= cfg->pinned_count || target == idx)
		return false;
	char tmp[64];
	memcpy(tmp, cfg->pinned[idx], sizeof(tmp));
	memcpy(cfg->pinned[idx], cfg->pinned[target], sizeof(cfg->pinned[idx]));
	memcpy(cfg->pinned[target], tmp, sizeof(cfg->pinned[target]));
	return true;
}

bool dock_config_parse(const char *text, dock_config_t *cfg)
{
	if (!cfg) return false;
	memset(cfg, 0, sizeof(*cfg));
	if (!text) {
		dock_config_defaults(cfg);
		return false;
	}

	bool saw_pinned_key = false;
	bool saw_mode_key = false;
	cfg->dock_mode = DOCK_MODE_CORNER;
	cfg->last_active_mode = DOCK_MODE_CORNER;
	cfg->dock_hidden = false;

	const char *p = text;
	while (*p) {
		const char *nl = strchr(p, '\n');
		size_t len = nl ? (size_t)(nl - p) : strlen(p);
		if (len > 0 && p[len - 1] == '\r') len--;

		char line[8192];
		if (len >= sizeof(line)) len = sizeof(line) - 1;
		memcpy(line, p, len);
		line[len] = '\0';

		char *s = line;
		while (*s && isspace((unsigned char)*s)) s++;
		if (*s && *s != '#' && *s != ';' && *s != '[') {
			char *eq = strchr(s, '=');
			if (eq) {
				*eq = '\0';
				char *k = s;
				char *kend = eq;
				while (kend > k && isspace((unsigned char)kend[-1])) *--kend = '\0';
				char *v = eq + 1;
				while (*v && isspace((unsigned char)*v)) v++;
				size_t vlen = strlen(v);
				while (vlen > 0 && isspace((unsigned char)v[vlen - 1])) v[--vlen] = '\0';

				if (strcmp(k, "dock_mode") == 0 || strcmp(k, "mode") == 0) {
					dock_mode_t m = DOCK_MODE_CORNER;
					if (dock_mode_parse(v, &m)) {
						saw_mode_key = true;
						dock_config_set_mode(cfg, m);
					}
				} else if (strcmp(k, "dock_hidden") == 0 || strcmp(k, "hidden") == 0) {
					bool hid = (strcmp(v, "1") == 0 ||
					            strcasecmp(v, "true") == 0 ||
					            strcasecmp(v, "yes") == 0);
					if (!saw_mode_key) {
						dock_config_set_mode(cfg, hid ? DOCK_MODE_OFF : DOCK_MODE_CORNER);
					}
				} else if (strcmp(k, "pinned") == 0) {
					saw_pinned_key = true;
					cfg->pinned_count = 0;
					char *tok = v;
					while (*tok) {
						char *comma = strchr(tok, ',');
						if (comma) *comma = '\0';
						dock_config_pin(cfg, tok);
						if (!comma) break;
						tok = comma + 1;
					}
				} else if (strcmp(k, "pin") == 0) {
					saw_pinned_key = true;
					dock_config_pin(cfg, v);
				}
			}
		}

		if (!nl) break;
		p = nl + 1;
	}

	if (!saw_pinned_key) {
		dock_mode_t mode = cfg->dock_mode;
		dock_mode_t last_active = cfg->last_active_mode;
		dock_config_defaults(cfg);
		cfg->last_active_mode = last_active;
		dock_config_set_mode(cfg, mode);
	}
	return true;
}

int dock_config_format(const dock_config_t *cfg, char *out, size_t cap)
{
	if (!cfg || !out || cap == 0) return 0;
	dock_mode_t eff_mode = cfg->dock_hidden ? DOCK_MODE_OFF : cfg->dock_mode;
	int off = snprintf(out, cap,
		"# Curve Shell Dock Configuration\n"
		"dock_mode=%s\n"
		"dock_hidden=%d\n"
		"pinned=",
		dock_mode_name(eff_mode),
		eff_mode == DOCK_MODE_OFF ? 1 : 0);
	if (off < 0 || (size_t)off >= cap) return (int)cap - 1;

	for (int i = 0; i < cfg->pinned_count; i++) {
		int n = snprintf(out + off, cap - (size_t)off, "%s%s",
			i > 0 ? "," : "", cfg->pinned[i]);
		if (n < 0 || (size_t)(off + n) >= cap) break;
		off += n;
	}
	int n = snprintf(out + off, cap - (size_t)off, "\n");
	if (n > 0 && (size_t)(off + n) < cap) off += n;
	return off;
}

bool dock_config_load(dock_config_t *cfg)
{
	if (!cfg) return false;
	char path[512];
	dock_config_path(path, sizeof(path));

	FILE *fp = fopen(path, "r");
	if (!fp) {
		dock_config_defaults(cfg);
		return false;
	}

	char buf[16384];
	size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
	fclose(fp);
	buf[n] = '\0';
	return dock_config_parse(buf, cfg);
}

static void mkdir_parents(const char *file_path)
{
	char tmp[512];
	safe_copy(tmp, sizeof(tmp), file_path);
	for (char *p = tmp + 1; *p; p++) {
		if (*p == '/') {
			*p = '\0';
			(void)mkdir(tmp, 0755);
			*p = '/';
		}
	}
}

bool dock_config_save(const dock_config_t *cfg)
{
	if (!cfg) return false;
	char path[512];
	dock_config_path(path, sizeof(path));
	mkdir_parents(path);

	char tmp_path[544];
	snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%ld", path, (long)getpid());

	char content[8192];
	int len = dock_config_format(cfg, content, sizeof(content));
	if (len <= 0) return false;

	FILE *fp = fopen(tmp_path, "w");
	if (!fp) return false;
	size_t wr = fwrite(content, 1, (size_t)len, fp);
	int fl = fflush(fp);
	int cl = fclose(fp);
	if (wr != (size_t)len || fl != 0 || cl != 0) {
		unlink(tmp_path);
		return false;
	}
	if (rename(tmp_path, path) != 0) {
		unlink(tmp_path);
		return false;
	}
	return true;
}

bool dock_normalize_app_id(const desktop_app_list_t *apps, const char *input,
                           char *out, size_t cap)
{
	if (!input || !out || cap < 2) return false;
	char clean[64];
	if (!sanitize_id(input, clean, sizeof(clean)))
		return false;

	/* Strip optional .desktop suffix */
	size_t clen = strlen(clean);
	if (clen > 8 && strcasecmp(clean + clen - 8, ".desktop") == 0) {
		clean[clen - 8] = '\0';
	}

	/* Builtin friendly aliases */
	if (strcasecmp(clean, "quick-settings") == 0 || strcasecmp(clean, "control-center") == 0) {
		safe_copy(out, cap, "settings");
		return true;
	}
	if (strcasecmp(clean, "curve-wallpaper") == 0 || strcasecmp(clean, "wallpapers") == 0) {
		safe_copy(out, cap, "wallpaper");
		return true;
	}

	if (apps) {
		/* Prefer exact ID match */
		for (int i = 0; i < apps->count; i++) {
			if (strcasecmp(apps->items[i].id, clean) == 0) {
				safe_copy(out, cap, apps->items[i].id);
				return true;
			}
		}
		/* Fallback: match display Name (e.g. "Easy Editor" -> "ee") */
		for (int i = 0; i < apps->count; i++) {
			if (strcasecmp(apps->items[i].name, clean) == 0) {
				safe_copy(out, cap, apps->items[i].id);
				return true;
			}
		}
	}

	safe_copy(out, cap, clean);
	return true;
}

typedef struct dock_builtin_entry {
	const char *id;
	const char *label;
	const char *cmd;
	const char *icon_name;
	uint32_t glyph;
	int open_view;
} dock_builtin_entry_t;

static const dock_builtin_entry_t DOCK_BUILTINS[] = {
	{ "settings",        "Settings",      "",              "preferences-system", PB_SETTINGS,     VIEW_QUICK_SETTINGS },
	{ "wallpaper",       "Wallpaper",     "",              "preferences-desktop-wallpaper", PB_APP_IMAGE, VIEW_WALLPAPER },
	{ "curve-wallpaper", "Wallpaper",     "",              "preferences-desktop-wallpaper", PB_APP_IMAGE, VIEW_WALLPAPER },
	{ "calendar",        "Calendar",      "",              "office-calendar",    PB_CALENDAR,     VIEW_CALENDAR },
	{ "notifications",   "Notifications", "",              "notifications",      PB_BELL,         VIEW_NOTIFICATIONS },
	{ "app-menu",        "Apps",          "",              "view-app-grid",      PB_APP_GRID,     VIEW_APP_MENU },
	{ "foot",            "Terminal",      "foot",          "foot",               PB_APP_TERMINAL, VIEW_NONE },
	{ "firefox",         "Firefox",       "firefox",       "firefox",            PB_APP_BROWSER,  VIEW_NONE },
	{ "thunar",          "Files",         "thunar",        "org.xfce.thunar",    PB_APP_FILES,    VIEW_NONE },
	{ "ee",              "Easy Editor",   "foot -e ee",    "accessories-text-editor", PB_APP_TEXT, VIEW_NONE },
	{ "htop",            "Monitor",       "foot -e htop",  "htop",               PB_ACTIVITY,     VIEW_NONE },
	{ "palette",         "Palette",       "curve-palette", "system-search",      PB_SEARCH,       VIEW_NONE },
	{ "netui",           "NetUI",         "foot -e netui", "network-wireless",   PB_WIFI_4,       VIEW_NONE },
	{ "bttui",           "BTTUI",         "foot -e bttui", "bluetooth",          PB_BLUETOOTH,    VIEW_NONE },
};

static const dock_builtin_entry_t *find_builtin(const char *id)
{
	for (size_t i = 0; i < sizeof(DOCK_BUILTINS) / sizeof(DOCK_BUILTINS[0]); i++) {
		if (strcasecmp(DOCK_BUILTINS[i].id, id) == 0)
			return &DOCK_BUILTINS[i];
	}
	return NULL;
}

int dock_resolve_items(const dock_config_t *cfg, const desktop_app_list_t *apps,
                       dock_resolved_item_t *out, int max_out)
{
	if (!cfg || !out || max_out <= 0) return 0;
	int count = 0;

	for (int i = 0; i < cfg->pinned_count && count < max_out; i++) {
		const char *id = cfg->pinned[i];
		if (!id[0]) continue;
		dock_resolved_item_t *dst = &out[count++];
		memset(dst, 0, sizeof(*dst));

		const dock_builtin_entry_t *bi = find_builtin(id);
		if (bi && bi->open_view != VIEW_NONE) {
			safe_copy(dst->id, sizeof(dst->id), bi->id);
			safe_copy(dst->label, sizeof(dst->label), bi->label);
			safe_copy(dst->cmd, sizeof(dst->cmd), bi->cmd);
			safe_copy(dst->icon_name, sizeof(dst->icon_name), bi->icon_name);
			dst->glyph = bi->glyph;
			dst->open_view = bi->open_view;
			continue;
		}

		const desktop_app_t *found = NULL;
		if (apps) {
			for (int j = 0; j < apps->count; j++) {
				if (strcasecmp(apps->items[j].id, id) == 0) {
					found = &apps->items[j];
					break;
				}
			}
			if (!found) {
				for (int j = 0; j < apps->count; j++) {
					if (strcasecmp(apps->items[j].name, id) == 0) {
						found = &apps->items[j];
						break;
					}
				}
			}
		}

		if (found) {
			safe_copy(dst->id, sizeof(dst->id), found->id);
			safe_copy(dst->label, sizeof(dst->label), found->name);
			safe_copy(dst->cmd, sizeof(dst->cmd), found->exec_cmd);
			safe_copy(dst->icon_name, sizeof(dst->icon_name), found->icon_name);
			dst->glyph = found->glyph ? found->glyph : PB_APP_GRID;
			dst->open_view = (strcasecmp(found->id, "curve-wallpaper") == 0) ? VIEW_WALLPAPER :
			                 (strcasecmp(found->id, "settings") == 0) ? VIEW_QUICK_SETTINGS : VIEW_NONE;
		} else if (bi) {
			safe_copy(dst->id, sizeof(dst->id), bi->id);
			safe_copy(dst->label, sizeof(dst->label), bi->label);
			safe_copy(dst->cmd, sizeof(dst->cmd), bi->cmd);
			safe_copy(dst->icon_name, sizeof(dst->icon_name), bi->icon_name);
			dst->glyph = bi->glyph;
			dst->open_view = bi->open_view;
		} else {
			safe_copy(dst->id, sizeof(dst->id), id);
			safe_copy(dst->label, sizeof(dst->label), id);
			safe_copy(dst->cmd, sizeof(dst->cmd), id);
			safe_copy(dst->icon_name, sizeof(dst->icon_name), id);
			dst->glyph = desktop_app_pick_glyph(id, id, "");
			dst->open_view = VIEW_NONE;
		}
	}

	return count;
}
