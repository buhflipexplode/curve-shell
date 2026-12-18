/* SPDX-License-Identifier: 0BSD */
#ifndef CURVE_SHELL_IPC_H
#define CURVE_SHELL_IPC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct wm_status {
	bool connected;
	char backend[16];       /* "wayland" or "x11" */
	int ws;                 /* 1..10 */
	uint32_t ws_occupied;   /* bitmask */
	char layout[24];        /* "master-stack", "gapless", "floating" */
	bool theme_light;       /* theme=light -> true, dark -> false */
	int brightness;         /* 5..100 real output/gamma brightness */
	int scrim;              /* 0..100 */
	char wallpaper[512];    /* current wallpaper absolute path */
	int bar_height;         /* default 38 */
	bool bar_visible;
	uint64_t focused_id;
	char focused_app[64];
	char focused_title[128];
	bool focused_maximized;
	bool focused_fullscreen;
	bool focused_floating;
	bool focused_minimized;
	int window_count;
	char apps_running[512]; /* comma-separated unique app_ids */

	/* Multi-monitor output state */
	int output_count;
	char active_output[64];
	bool has_active_output_geom;
	int active_out_x;
	int active_out_y;
	int active_out_w;
	int active_out_h;
} wm_status_t;

typedef struct quick_state {
	bool wifi_on;
	bool wifi_avail;
	char wifi_sub[48];      /* SSID, "On", "Off", "Unavailable" */

	bool bt_on;
	bool bt_avail;
	char bt_sub[48];        /* "On", "Off", "Unavailable" */

	bool fw_on;
	bool fw_avail;
	char fw_sub[48];        /* "Active", "Off", "N/A" */

	bool dnd_on;
	char dnd_sub[32];       /* "Silenced" or "Alerts on" */

	int vol_pct;            /* 0..100 */
	bool vol_muted;

	int bright_pct;         /* 5..100 */
	bool bright_hw;         /* true if hw backlight, false if scrim fallback */

	char username[64];
	char kernel_rel[96];
} quick_state_t;

#define WM_MAX_WINDOWS 128

typedef struct wm_window {
	uint64_t id;
	int ws;
	bool focused;
	bool minimized;
	bool maximized;
	bool fullscreen;
	bool floating;
	int x;
	int y;
	int w;
	int h;
	char app_id[64];
	char title[128];
} wm_window_t;

typedef struct wm_window_list {
	wm_window_t items[WM_MAX_WINDOWS];
	int count;
} wm_window_list_t;

/* CurveWM UNIX socket IPC (matching shell-wm contract #475) */
bool ipc_find_wm_socket(char *out, size_t cap);
void ipc_wm_status_parse(const char *kv_text, wm_status_t *st);
bool ipc_wm_get_status(wm_status_t *st);
void ipc_wm_windows_parse(const char *kv_text, wm_window_list_t *out);
bool ipc_wm_list_windows(wm_window_list_t *out);
bool ipc_wm_focus_window(uint64_t id);
bool ipc_wm_minimize_window(uint64_t id, const char *mode);
bool ipc_wm_close_window(uint64_t id);
bool ipc_wm_parse_cursor_pos(const char *reply, int *out_x, int *out_y,
                             int *out_ox, int *out_oy, int *out_ow, int *out_oh);
bool ipc_wm_get_cursor_pos(int *out_x, int *out_y,
                           int *out_ox, int *out_oy, int *out_ow, int *out_oh);
bool ipc_wm_send_cmd(const char *cmd, char *reply, size_t reply_cap);
bool ipc_wm_app_is_running(const wm_status_t *st, const char *app_id);
int  ipc_wm_subscribe(void);
bool ipc_wm_parse_json_push(const char *json, int *out_ws,
                            bool *has_theme, bool *out_theme_light);

/* curve-shell daemon UNIX socket ($XDG_RUNTIME_DIR/curve-shell.sock) */
void ipc_shell_socket_path(char *out, size_t cap);
int  ipc_shell_listen(void);
bool ipc_shell_send(const char *msg, char *reply, size_t reply_cap);

/* System state queries & actions */
void ipc_quick_state_refresh(quick_state_t *qs, const wm_status_t *wm);
void ipc_spawn_cmd(const char *shell_cmd);
void ipc_spawn_terminal_tool(const char *tool_cmd);
void ipc_run_hotkey(const char *arg1, const char *arg2);
void ipc_run_logout(const char *action);
void ipc_toggle_wifi(quick_state_t *qs);
void ipc_toggle_bt(quick_state_t *qs);
void ipc_toggle_firewall(quick_state_t *qs);
void ipc_toggle_dnd(quick_state_t *qs);
void ipc_set_volume(quick_state_t *qs, int pct);
void ipc_toggle_mute(quick_state_t *qs);
void ipc_set_brightness(quick_state_t *qs, wm_status_t *wm, int pct);
void ipc_toggle_theme(wm_status_t *wm);
bool ipc_get_current_wallpaper(const wm_status_t *wm, char *out, size_t cap);
bool ipc_apply_wallpaper(wm_status_t *wm, const char *path);

#endif /* CURVE_SHELL_IPC_H */
