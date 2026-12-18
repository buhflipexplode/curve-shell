/* SPDX-License-Identifier: 0BSD */
#include "desktop_apps.h"
#include "pebble.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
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

static bool ci_contains(const char *hay, const char *needle)
{
	if (!needle || !*needle) return true;
	if (!hay || !*hay) return false;
	size_t nlen = strlen(needle);
	for (const char *p = hay; *p; p++) {
		if (strncasecmp(p, needle, nlen) == 0)
			return true;
	}
	return false;
}

uint32_t desktop_app_pick_glyph(const char *name, const char *icon, const char *cats)
{
	if (ci_contains(name, "terminal") || ci_contains(name, "foot") ||
	    ci_contains(name, "alacritty") || ci_contains(name, "kitty") ||
	    (name && strcasecmp(name, "st") == 0) || ci_contains(icon, "terminal") ||
	    ci_contains(cats, "TerminalEmulator"))
		return PB_APP_TERMINAL;
	if (ci_contains(name, "firefox") || ci_contains(name, "browser") ||
	    ci_contains(name, "chromium") || ci_contains(name, "web") ||
	    ci_contains(cats, "WebBrowser"))
		return PB_APP_BROWSER;
	if (ci_contains(name, "file") || ci_contains(name, "thunar") ||
	    ci_contains(name, "pcmanfm") || ci_contains(cats, "FileManager"))
		return PB_APP_FILES;
	if (ci_contains(name, "netui") || ci_contains(name, "network") ||
	    ci_contains(name, "wifi"))
		return PB_WIFI_4;
	if (ci_contains(name, "bttui") || ci_contains(name, "bluetooth"))
		return PB_BLUETOOTH;
	if (ci_contains(name, "monitor") || ci_contains(name, "htop") ||
	    ci_contains(name, "btop") || ci_contains(cats, "Monitor"))
		return PB_ACTIVITY;
	if (ci_contains(name, "discord") || ci_contains(name, "telegram") ||
	    ci_contains(name, "chat") || ci_contains(name, "slack") ||
	    ci_contains(cats, "InstantMessaging"))
		return PB_APP_CHAT;
	if (ci_contains(name, "spotify") || ci_contains(name, "music") ||
	    ci_contains(cats, "Music"))
		return PB_MUSIC;
	if (ci_contains(name, "obs") || ci_contains(name, "video") ||
	    ci_contains(name, "mpv") || ci_contains(name, "vlc") ||
	    ci_contains(cats, "Video"))
		return PB_APP_VIDEO;
	if (ci_contains(name, "steam") || ci_contains(name, "game") ||
	    ci_contains(cats, "Game"))
		return PB_APP_STORE;
	if (ci_contains(name, "qemu") || ci_contains(name, "docker") ||
	    ci_contains(name, "podman") || ci_contains(name, "virt"))
		return PB_APP_CONTAINER;
	if (ci_contains(name, "mail") || ci_contains(name, "thunderbird") ||
	    ci_contains(cats, "Email"))
		return PB_APP_MAIL;
	if (ci_contains(name, "code") || ci_contains(name, "vim") ||
	    ci_contains(name, "neovim") || ci_contains(cats, "Development"))
		return PB_APP_CODE;
	if (ci_contains(name, "easy") || ci_contains(name, "edit") ||
	    ci_contains(name, "note") || ci_contains(name, "text") ||
	    (name && strcasecmp(name, "ee") == 0) || ci_contains(cats, "TextEditor"))
		return PB_APP_TEXT;
	if (ci_contains(name, "audio") || ci_contains(cats, "AudioVideo"))
		return PB_APP_MULTIMEDIA;
	if (ci_contains(name, "wallpaper") || ci_contains(name, "background") ||
	    ci_contains(icon, "wallpaper") || ci_contains(icon, "image") ||
	    ci_contains(name, "feh") || ci_contains(name, "imv"))
		return PB_APP_IMAGE;
	if (ci_contains(name, "gimp") || ci_contains(cats, "Graphics"))
		return PB_APP_GRAPHICS;
	if (ci_contains(name, "office") || ci_contains(cats, "Office"))
		return PB_APP_OFFICE;
	if (ci_contains(name, "logout") || ci_contains(name, "power"))
		return PB_POWER;
	if (ci_contains(name, "setting") || ci_contains(cats, "Settings"))
		return PB_SETTINGS;
	if (ci_contains(cats, "Utility"))
		return PB_APP_UTILITIES;
	return PB_APP_GRID;
}

void desktop_exec_clean(const char *raw, char *out, size_t cap)
{
	if (!out || cap == 0) return;
	out[0] = '\0';
	if (!raw) return;

	size_t w = 0;
	for (const char *p = raw; *p && w + 1 < cap; p++) {
		if (*p == '%' && p[1]) {
			if (p[1] == '%') {
				out[w++] = '%';
			}
			p++; /* skip field code letter */
			continue;
		}
		out[w++] = *p;
	}
	while (w > 0 && isspace((unsigned char)out[w - 1])) w--;
	out[w] = '\0';
}

static int find_app_by_id(const desktop_app_list_t *list, const char *id)
{
	for (int i = 0; i < list->count; i++) {
		if (strcasecmp(list->items[i].id, id) == 0)
			return i;
	}
	return -1;
}

static bool parse_desktop_file(const char *path, const char *id, desktop_app_t *app)
{
	FILE *fp = fopen(path, "r");
	if (!fp) return false;

	memset(app, 0, sizeof(*app));
	safe_copy(app->id, sizeof(app->id), id);

	char line[512];
	char icon[64] = "";
	char generic[96] = "";
	char raw_exec[256] = "";
	bool in_entry = false;
	bool no_display = false;
	bool hidden = false;
	bool is_app = true;

	while (fgets(line, sizeof(line), fp)) {
		size_t n = strlen(line);
		while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r'))
			line[--n] = '\0';
		if (line[0] == '#' || line[0] == '\0') continue;

		if (line[0] == '[') {
			in_entry = (strcmp(line, "[Desktop Entry]") == 0);
			continue;
		}
		if (!in_entry) continue;

		char *eq = strchr(line, '=');
		if (!eq) continue;
		*eq = '\0';
		const char *k = line;
		const char *v = eq + 1;

		if (strcmp(k, "Type") == 0) {
			is_app = (strcmp(v, "Application") == 0);
		} else if (strcmp(k, "Name") == 0) {
			safe_copy(app->name, sizeof(app->name), v);
		} else if (strcmp(k, "Comment") == 0) {
			safe_copy(app->comment, sizeof(app->comment), v);
		} else if (strcmp(k, "GenericName") == 0) {
			safe_copy(generic, sizeof(generic), v);
		} else if (strcmp(k, "Exec") == 0) {
			safe_copy(raw_exec, sizeof(raw_exec), v);
		} else if (strcmp(k, "Icon") == 0) {
			safe_copy(icon, sizeof(icon), v);
		} else if (strcmp(k, "Categories") == 0) {
			safe_copy(app->categories, sizeof(app->categories), v);
		} else if (strcmp(k, "NoDisplay") == 0) {
			no_display = (strcasecmp(v, "true") == 0);
		} else if (strcmp(k, "Hidden") == 0) {
			hidden = (strcasecmp(v, "true") == 0);
		} else if (strcmp(k, "Terminal") == 0) {
			app->terminal = (strcasecmp(v, "true") == 0);
		}
	}
	fclose(fp);

	if (!is_app || no_display || hidden || !app->name[0] || !raw_exec[0])
		return false;

	char cleaned[256];
	desktop_exec_clean(raw_exec, cleaned, sizeof(cleaned));
	if (!cleaned[0]) return false;

	if (app->terminal) {
		const char *term = (getenv("WAYLAND_DISPLAY") != NULL ||
		                    access("/usr/bin/foot", X_OK) == 0) ? "foot -e" : "st -e";
		snprintf(app->exec_cmd, sizeof(app->exec_cmd), "%s %s", term, cleaned);
	} else {
		safe_copy(app->exec_cmd, sizeof(app->exec_cmd), cleaned);
	}

	if (!app->comment[0]) {
		safe_copy(app->comment, sizeof(app->comment),
		          generic[0] ? generic : "Application");
	}
	safe_copy(app->icon_name, sizeof(app->icon_name), icon);
	app->glyph = desktop_app_pick_glyph(app->name, icon, app->categories);
	return true;
}

void desktop_apps_scan_dir(desktop_app_list_t *list, const char *dir_path, bool override_existing)
{
	if (!list || !dir_path || !*dir_path) return;
	DIR *d = opendir(dir_path);
	if (!d) return;

	struct dirent *ent;
	while ((ent = readdir(d)) != NULL) {
		const char *fn = ent->d_name;
		size_t flen = strlen(fn);
		if (flen <= 8 || strcmp(fn + flen - 8, ".desktop") != 0)
			continue;

		char id[64];
		size_t idlen = flen - 8;
		if (idlen >= sizeof(id)) idlen = sizeof(id) - 1;
		memcpy(id, fn, idlen);
		id[idlen] = '\0';

		char full[512];
		snprintf(full, sizeof(full), "%s/%s", dir_path, fn);

		desktop_app_t parsed;
		if (!parse_desktop_file(full, id, &parsed))
			continue;

		int idx = find_app_by_id(list, id);
		if (idx >= 0) {
			if (override_existing) list->items[idx] = parsed;
		} else if (list->count < MAX_DESKTOP_APPS) {
			list->items[list->count++] = parsed;
		}
	}
	closedir(d);
}

static int cmp_apps(const void *a, const void *b)
{
	const desktop_app_t *aa = (const desktop_app_t *)a;
	const desktop_app_t *bb = (const desktop_app_t *)b;
	return strcasecmp(aa->name, bb->name);
}

void desktop_apps_add_fallbacks(desktop_app_list_t *list)
{
	static const struct {
		const char *id;
		const char *name;
		const char *comment;
		const char *exec_cmd;
		const char *cats;
		uint32_t glyph;
	} fallbacks[] = {
		{ "foot", "Terminal", "Wayland terminal", "foot", "System;TerminalEmulator;", PB_APP_TERMINAL },
		{ "firefox", "Firefox", "Web browser", "firefox", "Network;WebBrowser;", PB_APP_BROWSER },
		{ "thunar", "Files", "File manager", "thunar", "System;FileManager;", PB_APP_FILES },
		{ "ee", "Easy Editor", "Simple text editor", "foot -e ee", "Utility;TextEditor;", PB_APP_TEXT },
		{ "netui", "Network", "Wi-Fi & firewall TUI", "foot -e netui", "Network;Settings;", PB_WIFI_4 },
		{ "bttui", "Bluetooth", "Bluetooth manager", "foot -e bttui", "Network;Settings;", PB_BLUETOOTH },
		{ "htop", "System Monitor", "CPU & memory", "foot -e htop", "System;Monitor;", PB_ACTIVITY },
		{ "settings", "Settings", "Control center & dock", "curve-shell --quick-settings", "Settings;", PB_SETTINGS },
		{ "curve-wallpaper", "Wallpapers", "Desktop picture picker", "curve-shell --wallpaper", "Settings;DesktopSettings;", PB_APP_IMAGE },
	};

	for (size_t i = 0; i < sizeof(fallbacks) / sizeof(fallbacks[0]); i++) {
		if (find_app_by_id(list, fallbacks[i].id) >= 0)
			continue;
		if (list->count >= MAX_DESKTOP_APPS) break;
		desktop_app_t *a = &list->items[list->count++];
		memset(a, 0, sizeof(*a));
		safe_copy(a->id, sizeof(a->id), fallbacks[i].id);
		safe_copy(a->name, sizeof(a->name), fallbacks[i].name);
		safe_copy(a->comment, sizeof(a->comment), fallbacks[i].comment);
		safe_copy(a->exec_cmd, sizeof(a->exec_cmd), fallbacks[i].exec_cmd);
		safe_copy(a->categories, sizeof(a->categories), fallbacks[i].cats);
		a->glyph = fallbacks[i].glyph;
	}
}

void desktop_apps_load(desktop_app_list_t *list)
{
	memset(list, 0, sizeof(*list));
	desktop_apps_scan_dir(list, "/usr/share/applications", false);
	desktop_apps_scan_dir(list, "/usr/local/share/applications", false);

	const char *home = getenv("HOME");
	if (home && *home) {
		char udir[384];
		snprintf(udir, sizeof(udir), "%s/.local/share/applications", home);
		desktop_apps_scan_dir(list, udir, true);
	}

	desktop_apps_add_fallbacks(list);
	if (list->count > 1)
		qsort(list->items, (size_t)list->count, sizeof(desktop_app_t), cmp_apps);
}

int desktop_apps_filter(const desktop_app_list_t *list, const char *query,
                        int *out_indices, int max_out)
{
	if (!list || !out_indices || max_out <= 0) return 0;
	int n = 0;
	for (int i = 0; i < list->count && n < max_out; i++) {
		const desktop_app_t *a = &list->items[i];
		if (!query || !*query ||
		    ci_contains(a->name, query) ||
		    ci_contains(a->comment, query) ||
		    ci_contains(a->id, query) ||
		    ci_contains(a->categories, query)) {
			out_indices[n++] = i;
		}
	}
	return n;
}
