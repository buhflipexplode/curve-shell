/* SPDX-License-Identifier: 0BSD */
#include "../src/backend.h"
#include "../src/desktop_apps.h"
#include "../src/dock_config.h"
#include "../src/dock_icons.h"
#include "../src/dock_smart.h"
#include "../src/ipc.h"
#include "../src/pebble.h"
#include "../src/theme.h"
#include "../src/ui_draw.h"
#include "../src/views.h"
#include "../src/wallpapers.h"
#include "../src/xcursor_file.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>

static void test_calendar_math(void)
{
	assert(cal_days_in_month(2024, 2) == 29);
	assert(cal_days_in_month(2026, 2) == 28);
	assert(cal_days_in_month(2000, 2) == 29);
	assert(cal_days_in_month(1900, 2) == 28);
	assert(cal_days_in_month(2026, 12) == 31);
	assert(cal_days_in_month(2026, 4) == 30);

	assert(cal_first_weekday_mon(2026, 12) == 1);
	assert(cal_first_weekday_mon(2025, 1) == 2);
	printf("PASS: test_calendar_math\n");
}

static void test_wm_status_parse_and_multimonitor(void)
{
	const char *sample =
		"backend=wayland\n"
		"ws=3\n"
		"ws_occupied=13\n"
		"layout=gapless\n"
		"theme=light\n"
		"brightness=74\n"
		"scrim=0\n"
		"wallpaper=/usr/share/backgrounds/curve/twilight-ridge.jpg\n"
		"bar_height=38\n"
		"bar_visible=1\n"
		"focused_id=99\n"
		"focused_app=foot\n"
		"focused_title=oksh - /home/user\n"
		"focused_maximized=1\n"
		"focused_fullscreen=0\n"
		"focused_floating=0\n"
		"focused_minimized=0\n"
		"window_count=4\n"
		"apps_running=foot,firefox,thunar\n"
		"output_count=2\n"
		"active_output=Virtual-2\n"
		"active_output_geom=1280,0,1280,800\n"
		"outputs=Virtual-1:0,0,1280,800:0;Virtual-2:1280,0,1280,800:1\n"
		"END\n";

	wm_status_t st;
	ipc_wm_status_parse(sample, &st);
	assert(strcmp(st.backend, "wayland") == 0);
	assert(st.ws == 3);
	assert(st.ws_occupied == 13u);
	assert(strcmp(st.layout, "gapless") == 0);
	assert(st.theme_light == true);
	assert(st.brightness == 74);
	assert(st.scrim == 0);
	assert(strcmp(st.wallpaper, "/usr/share/backgrounds/curve/twilight-ridge.jpg") == 0);
	assert(st.bar_height == 38);
	assert(st.focused_id == 99u);
	assert(strcmp(st.focused_app, "foot") == 0);
	assert(st.focused_maximized == true);
	assert(st.window_count == 4);
	assert(st.output_count == 2);
	assert(strcmp(st.active_output, "Virtual-2") == 0);
	assert(st.has_active_output_geom == true);
	assert(st.active_out_x == 1280);
	assert(st.active_out_y == 0);
	assert(st.active_out_w == 1280);
	assert(st.active_out_h == 800);
	assert(ipc_wm_app_is_running(&st, "foot") == true);
	assert(ipc_wm_app_is_running(&st, "Firefox") == true);
	assert(ipc_wm_app_is_running(&st, "thunar") == true);
	assert(ipc_wm_app_is_running(&st, "gimp") == false);

	/* Also verify outputs=... fallback parsing when active_output_geom line is omitted */
	const char *sample2 =
		"output_count=2\n"
		"outputs=HDMI-A-1:0,0,1920,1080:0;DP-1:1920,0,2560,1440:1\n"
		"END\n";
	ipc_wm_status_parse(sample2, &st);
	assert(strcmp(st.active_output, "DP-1") == 0);
	assert(st.has_active_output_geom == true);
	assert(st.active_out_x == 1920);
	assert(st.active_out_w == 2560);
	assert(st.active_out_h == 1440);
	printf("PASS: test_wm_status_parse_and_multimonitor\n");
}

static void test_desktop_parser_and_filter(void)
{
	char cleaned[128];
	desktop_exec_clean("firefox --new-window %u", cleaned, sizeof(cleaned));
	assert(strcmp(cleaned, "firefox --new-window") == 0);
	desktop_exec_clean("thunar %F", cleaned, sizeof(cleaned));
	assert(strcmp(cleaned, "thunar") == 0);

	char tmpdir[] = "/tmp/curve-shell-test-XXXXXX";
	assert(mkdtemp(tmpdir) != NULL);

	char p1[256], p2[256];
	snprintf(p1, sizeof(p1), "%s/demo-editor.desktop", tmpdir);
	snprintf(p2, sizeof(p2), "%s/hidden-tool.desktop", tmpdir);

	FILE *f1 = fopen(p1, "w");
	assert(f1 != NULL);
	fprintf(f1,
		"[Desktop Entry]\n"
		"Type=Application\n"
		"Name=Curve Notes\n"
		"Comment=Minimal text editor\n"
		"Exec=vis %%F\n"
		"Categories=Utility;TextEditor;\n");
	fclose(f1);

	FILE *f2 = fopen(p2, "w");
	assert(f2 != NULL);
	fprintf(f2,
		"[Desktop Entry]\n"
		"Type=Application\n"
		"Name=Hidden Utility\n"
		"Exec=true\n"
		"NoDisplay=true\n");
	fclose(f2);

	desktop_app_list_t list;
	memset(&list, 0, sizeof(list));
	desktop_apps_scan_dir(&list, tmpdir, false);
	assert(list.count == 1);
	assert(strcmp(list.items[0].name, "Curve Notes") == 0);
	assert(strcmp(list.items[0].exec_cmd, "vis") == 0);
	assert(list.items[0].glyph == PB_APP_TEXT);

	desktop_apps_add_fallbacks(&list);
	assert(list.count >= 8);

	int idx[32];
	int n = desktop_apps_filter(&list, "notes", idx, 32);
	assert(n == 1);
	assert(strcmp(list.items[idx[0]].name, "Curve Notes") == 0);

	n = desktop_apps_filter(&list, "wallpaper", idx, 32);
	assert(n >= 1);

	unlink(p1);
	unlink(p2);
	rmdir(tmpdir);
	printf("PASS: test_desktop_parser_and_filter\n");
}

static void test_ipc_commands_debounce_and_theme(void)
{
	shell_state_t st;
	shell_state_init(&st);
	assert(st.active_view == VIEW_NONE);

	char reply[128];
	bool quit = false;
	shell_handle_ipc_command(&st, "toggle calendar\n", reply, sizeof(reply), &quit);
	assert(st.active_view == VIEW_CALENDAR);
	assert(strncmp(reply, "OK calendar", 11) == 0);
	assert(!quit);

	shell_handle_ipc_command(&st, "toggle calendar\n", reply, sizeof(reply), &quit);
	assert(st.want_dismiss == true);

	/* Test Wallpaper view IPC command */
	st.want_dismiss = false;
	shell_handle_ipc_command(&st, "toggle wallpaper\n", reply, sizeof(reply), &quit);
	assert(st.active_view == VIEW_WALLPAPER);
	assert(strncmp(reply, "OK wallpaper", 12) == 0);

	/* Simulate top-bar pill click race: outside-click dismisses active view,
	 * followed <140ms later by racing IPC toggle for the SAME view -> must stay closed! */
	st.view_opened_ms = 0; /* simulate view opened >120ms ago */
	assert(shell_notify_outside_dismiss(&st) == true);
	assert(st.want_dismiss == true);
	st.want_dismiss = false;
	st.active_view = VIEW_NONE;

	shell_handle_ipc_command(&st, "toggle wallpaper\n", reply, sizeof(reply), &quit);
	assert(st.active_view == VIEW_NONE);
	assert(strncmp(reply, "OK none", 7) == 0);

	/* Clicking a DIFFERENT top-bar pill immediately after outside-dismiss MUST open it */
	shell_handle_ipc_command(&st, "toggle quick-settings\n", reply, sizeof(reply), &quit);
	assert(st.active_view == VIEW_QUICK_SETTINGS);

	shell_handle_ipc_command(&st, "quit\n", reply, sizeof(reply), &quit);
	assert(quit == true);

	const curve_theme_t *dark = curve_theme_get(false);
	assert(dark->text_primary == 0xFFF5ECEEu);
	assert(dark->text_secondary == 0xFF9E8E93u);
	assert(dark->text_muted == 0xFF6E5E63u);
	assert(dark->accent == 0xFFEA8383u);
	assert(dark->on_accent == 0xFF181416u);
	assert(dark->bg_surface == 0xFF211B1Eu);
	assert(dark->border == 0xFF32282Bu);
	assert(dark->shadow == 0x00000000u);

	const curve_theme_t *light = curve_theme_get(true);
	assert(light->text_primary == 0xFF181416u);
	assert(light->text_secondary == 0xFF5E5055u);
	assert(light->text_muted == 0xFF8C7D82u);
	assert(light->accent == 0xFFC85656u);
	assert(light->on_accent == 0xFFFFFFFFu);
	assert(light->border == 0xFFD9CDD1u);
	assert(light->shadow == 0x00000000u);

	shell_state_fini(&st);
	printf("PASS: test_ipc_commands_debounce_and_theme\n");
}

static void test_hover_motion_dirty_tracking(void)
{
	/* Item 14 regression guard: continuous cursor motion within a widget or inert background
	 * MUST NOT trigger redundant full-surface redraws! */
	shell_state_t st;
	shell_state_init(&st);
	shell_state_open_view(&st, VIEW_APP_MENU);
	st.want_redraw = false;

	/* Move 25 pixels across search box (inert hover_id == -1): 0 redraws */
	for (int x = 20; x < 120; x += 4) {
		view_pointer_move(&st, x, 24);
		assert(st.want_redraw == false);
	}

	/* Enter first app card (slot 0 at 12..166, 56..108): exactly 1 redraw */
	view_pointer_move(&st, 30, 70);
	assert(st.hover_id == 100);
	assert(st.want_redraw == true);
	st.want_redraw = false;

	/* Move 30+ continuous steps inside that SAME app card body: 0 redraws! */
	for (int x = 31; x < 136; x += 3) {
		view_pointer_move(&st, x, 75);
		assert(st.hover_id == 100);
		assert(st.want_redraw == false);
	}

	/* Cross onto the slot 0 Pin button (141..162, 61..82): 1 redraw */
	view_pointer_move(&st, 148, 70);
	assert(st.hover_id == 300);
	assert(st.want_redraw == true);
	st.want_redraw = false;

	/* Cross into second app card (slot 1 at 174..328, 56..108): 1 redraw */
	view_pointer_move(&st, 200, 75);
	assert(st.hover_id == 101);
	assert(st.want_redraw == true);

	shell_state_fini(&st);
	printf("PASS: test_hover_motion_dirty_tracking\n");
}

static void test_zero_shadow_and_collapsed_minihub_dock(void)
{
	uint32_t pix[128 * 128];
	memset(pix, 0, sizeof(pix));
	ui_surface_t s;
	assert(ui_surface_init(&s, pix, 128, 128));

	/* Verify ui_draw_shadow_round_rect draws strictly zero shadow pixels (Item 4) */
	ui_draw_shadow_round_rect(&s, 20.0f, 20.0f, 80.0f, 80.0f, 12.0f, 12, 0x88000000u);
	for (size_t i = 0; i < 128 * 128; i++)
		assert(pix[i] == 0x00000000u);

	ui_fill_round_rect(&s, 8.0f, 8.0f, 48.0f, 48.0f, 12.0f, 0xFFEA8383u);
	assert(pix[32 * 128 + 32] == 0xFFEA8383u);
	assert(pix[0] == 0x00000000u);
	ui_surface_fini(&s);

	/* Verify collapsed quarter-circle corner dock tucked flush against bottom-right edge
	 * with #EA8383 coral dot at resting visual center and transparent top-left exterior! */
	shell_state_t st;
	shell_state_init(&st);
	st.theme_override = true;
	st.theme_override_light = false;
	st.dock_hidden = false;
	st.dock_expanded = false;
	st.dock_dot_dx = 0.0f;
	st.dock_dot_dy = 0.0f;

	uint32_t dpix[DOCK_COLLAPSED_SIZE * DOCK_COLLAPSED_SIZE];
	memset(dpix, 0, sizeof(dpix));
	ui_surface_t ds;
	assert(ui_surface_init(&ds, dpix, DOCK_COLLAPSED_SIZE, DOCK_COLLAPSED_SIZE));
	dock_render(&st, &ds, NULL);

	/* Resting coral dot at (sz - 20.2, sz - 20.2) -> pixel (29, 29) must be solid #EA8383 */
	int cx = DOCK_COLLAPSED_SIZE - 21;
	int cy = DOCK_COLLAPSED_SIZE - 21;
	assert(dpix[cy * DOCK_COLLAPSED_SIZE + cx] == 0xFFEA8383u);

	/* Flush bottom-right corner pixel (sz - 1, sz - 1) must be solid Matte Dark #211B1E (zero floating gap!) */
	assert(dpix[DOCK_COLLAPSED_SIZE * DOCK_COLLAPSED_SIZE - 1] == 0xFF211B1Eu);

	/* Top-left exterior (0, 0) outside the R=48px arc must be 100% transparent */
	assert(dpix[0] == 0x00000000u);
	assert(dpix[5 * DOCK_COLLAPSED_SIZE + 5] == 0x00000000u);

	ui_surface_fini(&ds);
	shell_state_fini(&st);
	printf("PASS: test_zero_shadow_and_collapsed_quarter_dock\n");
}

static void test_recursive_wallpaper_scanner_and_thumbs(void)
{
	assert(wallpaper_has_supported_ext("forest.jpg") == true);
	assert(wallpaper_has_supported_ext("RIDGE.JPEG") == true);
	assert(wallpaper_has_supported_ext("ocean.PNG") == true);
	assert(wallpaper_has_supported_ext("sunset.webp") == true);
	assert(wallpaper_has_supported_ext("retro.bmp") == true);
	assert(wallpaper_has_supported_ext("sky.TGA") == true);
	assert(wallpaper_has_supported_ext("notes.txt") == false);

	char tmpdir[] = "/tmp/curve-wall-test-XXXXXX";
	assert(mkdtemp(tmpdir) != NULL);

	char subdir[300], nested[340], img1[384], img2[384], txt[384];
	snprintf(subdir, sizeof(subdir), "%s/Nature", tmpdir);
	snprintf(nested, sizeof(nested), "%s/Nature/Alpine", tmpdir);
	assert(mkdir(subdir, 0755) == 0);
	assert(mkdir(nested, 0755) == 0);

	snprintf(img1, sizeof(img1), "%s/twilight.png", subdir);
	snprintf(img2, sizeof(img2), "%s/peaks.PNG", nested);
	snprintf(txt, sizeof(txt), "%s/readme.txt", subdir);

	/* Write two real valid 16x16 PNG images via ui_surface_write_png */
	uint32_t raw[16 * 16];
	for (int i = 0; i < 16 * 16; i++) raw[i] = 0xFF3A5F7Du;
	ui_surface_t ps;
	assert(ui_surface_init(&ps, raw, 16, 16));
	assert(ui_surface_write_png(&ps, img1) == true);
	for (int i = 0; i < 16 * 16; i++) raw[i] = 0xFFEA8383u;
	assert(ui_surface_write_png(&ps, img2) == true);
	ui_surface_fini(&ps);

	FILE *ft = fopen(txt, "w");
	assert(ft != NULL);
	fprintf(ft, "ignore non-images\n");
	fclose(ft);

	wallpaper_list_t wlist;
	memset(&wlist, 0, sizeof(wlist));
	wallpaper_scan_dir(&wlist, tmpdir, "", false);
	assert(wlist.count == 2);
	assert(wlist.user_count == 2);

	/* Verify recursive subdirectory filter & stb_image thumbnail decoding */
	int fidx[16];
	int fn = wallpaper_list_filter(&wlist, "Alpine", fidx, 16);
	assert(fn == 1);
	wallpaper_item_t *alpine_it = &wlist.items[fidx[0]];
	assert(strcmp(alpine_it->title, "peaks") == 0);
	assert(strcmp(alpine_it->folder, "Nature/Alpine") == 0);
	assert(wallpaper_item_is_active(alpine_it, img2) == true);
	assert(wallpaper_ensure_thumb(alpine_it) == true);
	assert(alpine_it->thumb_rgb != NULL);
	assert((alpine_it->thumb_rgb[0] & 0x00FFFFFFu) == 0x00EA8383u);

	wallpaper_list_free(&wlist);
	unlink(img1);
	unlink(img2);
	unlink(txt);
	rmdir(nested);
	rmdir(subdir);
	rmdir(tmpdir);
	printf("PASS: test_recursive_wallpaper_scanner_and_thumbs\n");
}

static void test_dock_click_outside_orbs_collapses(void)
{
	char tmpdir[] = "/tmp/curve-shell-dock-XXXXXX";
	assert(mkdtemp(tmpdir) != NULL);
	char conf[300];
	snprintf(conf, sizeof(conf), "%s/dock.conf", tmpdir);
	setenv("CURVE_DOCK_CONF", conf, 1);

	shell_state_t st;
	shell_state_init(&st);
	st.dock_hidden = false;

	/* 1. Hover into bottom-right quarter-circle -> expands dock */
	assert(st.dock_expanded == false);
	dock_pointer_move(&st, DOCK_COLLAPSED_SIZE - 14, DOCK_COLLAPSED_SIZE - 14,
	                  DOCK_COLLAPSED_SIZE, DOCK_COLLAPSED_SIZE);
	assert(st.dock_expanded == true);

	/* 2. Click inner hub (not an orb) -> collapses immediately
	 *    AND stays collapsed during tiny pointer jitter near corner until pointer leaves >52px! */
	dock_pointer_button(&st, DOCK_EXPANDED_SIZE - 18, DOCK_EXPANDED_SIZE - 18,
	                    DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE, 1u, true);
	assert(st.dock_expanded == false);
	assert(st.dock_rearm_leave == true);

	dock_pointer_move(&st, DOCK_COLLAPSED_SIZE - 16, DOCK_COLLAPSED_SIZE - 16,
	                  DOCK_COLLAPSED_SIZE, DOCK_COLLAPSED_SIZE);
	assert(st.dock_expanded == false);

	/* Move >52px out of corner -> rearms hover expansion */
	dock_pointer_move(&st, -20, -20, DOCK_COLLAPSED_SIZE, DOCK_COLLAPSED_SIZE);
	assert(st.dock_rearm_leave == false);

	/* 3. Clicking the collapsed quarter-circle explicitly expands dock */
	dock_pointer_button(&st, DOCK_COLLAPSED_SIZE - 20, DOCK_COLLAPSED_SIZE - 20,
	                    DOCK_COLLAPSED_SIZE, DOCK_COLLAPSED_SIZE, 1u, true);
	assert(st.dock_expanded == true);

	/* 4. Click empty fan background between inner hub (R=48) and orbital ring (r=104) at 135 deg -> collapses! */
	assert(!dock_hit_orb(&st, DOCK_EXPANDED_SIZE - 50, DOCK_EXPANDED_SIZE - 50,
	                     DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE, NULL));
	dock_pointer_button(&st, DOCK_EXPANDED_SIZE - 50, DOCK_EXPANDED_SIZE - 50,
	                    DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE, 1u, true);
	assert(st.dock_expanded == false);

	/* 5. IPC expand-dock / collapse-dock commands */
	char reply[128];
	bool quit = false;
	shell_handle_ipc_command(&st, "expand-dock\n", reply, sizeof(reply), &quit);
	assert(st.dock_expanded == true);
	assert(strncmp(reply, "OK expanded", 11) == 0);

	shell_handle_ipc_command(&st, "collapse-dock\n", reply, sizeof(reply), &quit);
	assert(st.dock_expanded == false);
	assert(strncmp(reply, "OK collapsed", 12) == 0);

	/* 6. Rotate default 5-item revolver by +1 so "settings" (idx 4) sits in visible slot 3 (101 deg -> 144, 62),
	 *    click it -> opens Quick Settings AND collapses dock! */
	st.dock_expanded = true;
	dock_pointer_scroll(&st, 1);
	assert(dock_item_for_slot(&st, 3) == 4);
	int hit_slot = -1;
	assert(dock_hit_orb(&st, 144, 62, DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE, &hit_slot));
	assert(hit_slot == 3);
	dock_pointer_button(&st, 144, 62, DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE, 1u, true);
	assert(st.dock_expanded == false);
	assert(st.want_open_view == VIEW_QUICK_SETTINGS);

	/* 7. Moving pointer outside >166px radius collapses dock */
	st.dock_expanded = true;
	dock_pointer_move(&st, -20, -20, DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE);
	assert(st.dock_expanded == false);

	shell_state_fini(&st);
	unsetenv("CURVE_DOCK_CONF");
	unlink(conf);
	rmdir(tmpdir);
	printf("PASS: test_dock_click_outside_orbs_collapses\n");
}

static void test_ws_autoclose_shortcuts_and_xcursor(void)
{
	/* 1. Only search-box popovers grab X11 keyboard */
	assert(view_needs_text_input(VIEW_APP_MENU) == true);
	assert(view_needs_text_input(VIEW_WALLPAPER) == true);
	assert(view_needs_text_input(VIEW_CALENDAR) == false);
	assert(view_needs_text_input(VIEW_QUICK_SETTINGS) == false);
	assert(view_needs_text_input(VIEW_WINDOW_MENU) == false);
	assert(view_needs_text_input(VIEW_NONE) == false);

	/* 2. WM JSON status push parser + auto-close open popover & dock on workspace switch */
	int ws = 0;
	bool has_th = false, th_light = false;
	assert(ipc_wm_parse_json_push(
		"{\"backend\":\"wayland\",\"ws\":2,\"theme\":\"light\",\"window_count\":1}",
		&ws, &has_th, &th_light));
	assert(ws == 2 && has_th == true && th_light == true);

	shell_state_t st;
	shell_state_init(&st);
	shell_state_open_view(&st, VIEW_APP_MENU);
	st.wm.ws = 1;
	st.dock_expanded = true;
	st.want_dismiss = false;

	/* Same workspace update does NOT dismiss open menu */
	shell_on_wm_ws_update(&st, 1, false, false);
	assert(st.want_dismiss == false);
	assert(st.dock_expanded == true);

	/* Switching to Workspace 2 immediately dismisses open menu and collapses dock */
	shell_on_wm_ws_update(&st, 2, true, true);
	assert(st.wm.ws == 2);
	assert(st.wm.theme_light == true);
	assert(st.want_dismiss == true);
	assert(st.dock_expanded == false);

	/* 3. Global WM shortcut forwarding while App Menu / Wallpaper Picker holds keyboard */
	char tmpdir[] = "/tmp/curve-shell-ws-XXXXXX";
	assert(mkdtemp(tmpdir) != NULL);
	char sock_path[256];
	snprintf(sock_path, sizeof(sock_path), "%s/curvewm-x11.sock", tmpdir);

	int lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
	assert(lfd >= 0);
	struct sockaddr_un sa;
	memset(&sa, 0, sizeof(sa));
	sa.sun_family = AF_UNIX;
	snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", sock_path);
	assert(bind(lfd, (struct sockaddr *)&sa, sizeof(sa)) == 0);
	assert(listen(lfd, 4) == 0);

	shell_state_open_view(&st, VIEW_APP_MENU);
	st.want_dismiss = false;

	/* Alt+S inside App Menu transitions directly to Quick Settings without trapping */
	assert(shell_handle_global_shortcut(&st, XKB_KEY_s, 39, true, false, false, true, false));
	assert(st.want_open_view == VIEW_QUICK_SETTINGS);
	st.want_open_view = VIEW_NONE;

	/* Alt+M inside App Menu toggles it closed */
	assert(shell_handle_global_shortcut(&st, XKB_KEY_m, 58, true, false, false, true, false));
	assert(st.want_dismiss == true);
	st.want_dismiss = false;

	/* Dry-run check for Ctrl+K and Alt+Enter */
	assert(shell_handle_global_shortcut(&st, XKB_KEY_k, 45, false, true, false, true, true));
	assert(st.want_dismiss == true);
	st.want_dismiss = false;
	assert(shell_handle_global_shortcut(&st, XKB_KEY_Return, 36, true, false, false, true, true));
	assert(st.want_dismiss == true);
	st.want_dismiss = false;

	/* Fork tiny mock responder for ipc_wm_send_cmd("ws 2") when Alt+2 fires */
	setenv("CURVEWM_SOCK", sock_path, 1);
	fflush(stdout);
	pid_t cpid = fork();
	assert(cpid >= 0);
	if (cpid == 0) {
		for (int t = 0; t < 50; t++) {
			int afd = accept(lfd, NULL, NULL);
			if (afd >= 0) {
				char rbuf[64] = {0};
				ssize_t n = read(afd, rbuf, sizeof(rbuf) - 1);
				if (n > 0 && strncmp(rbuf, "ws 2", 4) == 0) {
					ssize_t wr = write(afd, "OK\n", 3);
					(void)wr;
					close(afd);
					_exit(0);
				}
				close(afd);
				_exit(2);
			}
			struct timespec ts = { 0, 5000000L };
			nanosleep(&ts, NULL);
		}
		_exit(1);
	}

	assert(shell_handle_global_shortcut(&st, XKB_KEY_2, 11, true, false, false, true, false));
	assert(st.want_dismiss == true);
	assert(st.wm.ws == 2);
	int wstatus = 0;
	waitpid(cpid, &wstatus, 0);
	assert(WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0);

	unsetenv("CURVEWM_SOCK");
	close(lfd);
	unlink(sock_path);
	rmdir(tmpdir);

	/* 4. Built-in Xcursor arrow fallback & parser sanity */
	for (int y = 0; y < 16; y++) {
		assert((CURVE_ARROW16_FILL[y] & CURVE_ARROW16_MASK[y]) == CURVE_ARROW16_FILL[y]);
	}
	assert(curve_xcur_theme_name_safe("Adwaita") == true);
	assert(curve_xcur_theme_name_safe("../bad") == false);

	shell_state_fini(&st);
	printf("PASS: test_ws_autoclose_shortcuts_and_xcursor\n");
}

static void test_filter_typing_backspace_and_search_status(void)
{
	char tmpdir[] = "/tmp/curve-shell-type-XXXXXX";
	assert(mkdtemp(tmpdir) != NULL);

	char p_ee[256];
	snprintf(p_ee, sizeof(p_ee), "%s/ee.desktop", tmpdir);
	FILE *f = fopen(p_ee, "w");
	assert(f != NULL);
	fprintf(f,
		"[Desktop Entry]\n"
		"Type=Application\n"
		"Name=Easy Editor\n"
		"Comment=Lightweight text editor\n"
		"Exec=ee\n"
		"Categories=Utility;TextEditor;\n");
	fclose(f);

	shell_state_t st;
	shell_state_init(&st);
	shell_state_open_view(&st, VIEW_APP_MENU);
	assert(st.qs.kernel_rel[0] != '\0');

	memset(&st.apps, 0, sizeof(st.apps));
	desktop_apps_scan_dir(&st.apps, tmpdir, false);
	desktop_apps_add_fallbacks(&st.apps);
	st.filtered_count = desktop_apps_filter(&st.apps, "", st.filtered, MAX_DESKTOP_APPS);
	assert(st.filtered_count >= 8);

	/* Type "easyz", then BackSpace -> "easy" -> filters uniquely to "Easy Editor" */
	view_key_event(&st, XKB_KEY_e, "e");
	view_key_event(&st, XKB_KEY_a, "a");
	view_key_event(&st, XKB_KEY_s, "s");
	view_key_event(&st, XKB_KEY_y, "y");
	view_key_event(&st, XKB_KEY_z, "z");
	assert(strcmp(st.search, "easyz") == 0);
	assert(st.filtered_count == 0);

	view_key_event(&st, XKB_KEY_BackSpace, "");
	assert(strcmp(st.search, "easy") == 0);
	assert(st.filtered_count == 1);
	assert(strcmp(st.apps.items[st.filtered[st.app_selected]].name, "Easy Editor") == 0);

	char reply[256];
	bool quit = false;
	shell_handle_ipc_command(&st, "search-status\n", reply, sizeof(reply), &quit);
	assert(strstr(reply, "view=app-menu") != NULL);
	assert(strstr(reply, "query=easy") != NULL);
	assert(strstr(reply, "count=1") != NULL);
	assert(strstr(reply, "selected=Easy Editor") != NULL);

	/* Escape dismisses cleanly */
	view_key_event(&st, XKB_KEY_Escape, "");
	assert(st.want_dismiss == true);

	shell_state_fini(&st);
	unlink(p_ee);
	rmdir(tmpdir);
	printf("PASS: test_filter_typing_backspace_and_search_status\n");
}

static int g_fake_audio_calls = 0;
static char g_last_audio_cmd[256];

static int fake_audio_runner(char *const argv[], char *out, size_t cap)
{
	g_fake_audio_calls++;
	g_last_audio_cmd[0] = '\0';
	for (int i = 0; argv[i]; i++) {
		size_t cur = strlen(g_last_audio_cmd);
		snprintf(g_last_audio_cmd + cur, sizeof(g_last_audio_cmd) - cur,
		         "%s%s", i > 0 ? " " : "", argv[i]);
	}
	if (out && cap) out[0] = '\0';
	return 0;
}

static void test_qs_mic_and_audio_switcher(void)
{
	shell_state_t st;
	shell_state_init(&st);
	audio_set_runner(fake_audio_runner);

	/* Case 1: 0 real mics -> compact card height without Microphone row (with 3-mode Dock tile) */
	memset(&st.audio, 0, sizeof(st.audio));
	st.active_view = VIEW_QUICK_SETTINGS;
	int x0, y0, w0, h0;
	view_card_rect(&st, 1280, 720, &x0, &y0, &w0, &h0);
	assert(w0 == 300);
	assert(h0 == 462); /* 410 + 52 with 52px 3-mode Dock tile and 0 audio devices */
	assert(!audio_has_mic(&st.audio));

	/* Case 2: 1 sink + 2 real mics + 2 cards (1 sleeping) -> mic slider + selectors */
	st.audio.have_pactl = true;
	st.audio.card_count = 2;
	snprintf(st.audio.cards[0].name, sizeof(st.audio.cards[0].name), "alsa_card.wave3");
	snprintf(st.audio.cards[0].desc, sizeof(st.audio.cards[0].desc), "Elgato Wave:3");
	snprintf(st.audio.cards[0].active, sizeof(st.audio.cards[0].active), "output:analog-stereo+input:mono-fallback");
	st.audio.cards[0].profile_count = 2;
	snprintf(st.audio.cards[0].profiles[0].name, sizeof(st.audio.cards[0].profiles[0].name), "output:analog-stereo+input:mono-fallback");
	snprintf(st.audio.cards[0].profiles[0].desc, sizeof(st.audio.cards[0].profiles[0].desc), "Analog Stereo + Mono Input");
	st.audio.cards[0].profiles[0].sinks = 1; st.audio.cards[0].profiles[0].sources = 1; st.audio.cards[0].profiles[0].available = true;
	snprintf(st.audio.cards[0].profiles[1].name, sizeof(st.audio.cards[0].profiles[1].name), "pro-audio");
	snprintf(st.audio.cards[0].profiles[1].desc, sizeof(st.audio.cards[0].profiles[1].desc), "Pro Audio");
	st.audio.cards[0].profiles[1].sinks = 1; st.audio.cards[0].profiles[1].sources = 1; st.audio.cards[0].profiles[1].available = true;

	snprintf(st.audio.cards[1].name, sizeof(st.audio.cards[1].name), "alsa_card.alc1220");
	snprintf(st.audio.cards[1].desc, sizeof(st.audio.cards[1].desc), "HD-Audio Generic");
	snprintf(st.audio.cards[1].active, sizeof(st.audio.cards[1].active), "off");
	st.audio.cards[1].profile_count = 1;
	snprintf(st.audio.cards[1].profiles[0].name, sizeof(st.audio.cards[1].profiles[0].name), "output:analog-stereo+input:analog-stereo");
	snprintf(st.audio.cards[1].profiles[0].desc, sizeof(st.audio.cards[1].profiles[0].desc), "Analog Stereo Duplex");
	st.audio.cards[1].profiles[0].sinks = 1; st.audio.cards[1].profiles[0].sources = 1; st.audio.cards[1].profiles[0].priority = 6565;

	st.audio.sink_count = 1;
	snprintf(st.audio.sinks[0].name, sizeof(st.audio.sinks[0].name), "alsa_output.wave3");
	snprintf(st.audio.sinks[0].desc, sizeof(st.audio.sinks[0].desc), "Elgato Wave 3 Analog Stereo");
	snprintf(st.audio.sinks[0].card_name, sizeof(st.audio.sinks[0].card_name), "alsa_card.wave3");
	st.audio.sinks[0].card = 0; st.audio.sinks[0].vol_pct = 50; st.audio.sinks[0].is_default = true;

	st.audio.source_count = 2;
	snprintf(st.audio.sources[0].name, sizeof(st.audio.sources[0].name), "alsa_input.nyk");
	snprintf(st.audio.sources[0].desc, sizeof(st.audio.sources[0].desc), "NYK NEMESIS Analog Stereo");
	st.audio.sources[0].card = -1; st.audio.sources[0].vol_pct = 80; st.audio.sources[0].is_default = true;
	snprintf(st.audio.sources[1].name, sizeof(st.audio.sources[1].name), "alsa_input.wave3");
	snprintf(st.audio.sources[1].desc, sizeof(st.audio.sources[1].desc), "Elgato Wave 3 Mono");
	st.audio.sources[1].card = 0; st.audio.sources[1].vol_pct = 100; st.audio.sources[1].muted = true;

	int x1, y1, w1, h1;
	view_card_rect(&st, 1280, 720, &x1, &y1, &w1, &h1);
	assert(audio_has_mic(&st.audio));
	assert(h1 > h0 + 100); /* mic slider + output/input selectors */

	/* Click mic mute button at (18, 410+24 = 434) */
	g_fake_audio_calls = 0;
	view_pointer_button(&st, 18, 434, 1, true);
	view_pointer_button(&st, 18, 434, 1, false);
	assert(g_fake_audio_calls > 0);
	assert(st.audio.sources[0].muted == true);
	assert(strstr(g_last_audio_cmd, "set-source-mute") != NULL);

	/* Scroll wheel on mic slider changes volume */
	st.hover_y = 434;
	view_pointer_scroll(&st, -1); /* up -> +5% */
	assert(st.audio.sources[0].vol_pct == 85);
	assert(strstr(g_last_audio_cmd, "set-source-volume") != NULL);

	/* Expand Output selector -> card height grows cleanly */
	assert(qs_audio_activate(&st, QS_ID_OUT_SELECT));
	assert(st.qs_expand == QS_EXPAND_OUTPUT);
	int h_exp = 0;
	view_card_rect(&st, 1280, 720, NULL, NULL, NULL, &h_exp);
	assert(h_exp > h1);

	/* Small viewport clamps card height and enables scroll */
	int h_small = 0;
	view_card_rect(&st, 1280, 500, NULL, NULL, NULL, &h_small);
	assert(h_small <= 500 - 46 - 8);
	st.hover_y = 100; /* outside sliders -> scrolls QS body */
	view_pointer_scroll(&st, 2);
	assert(st.qs_scroll > 0);

	/* Keyboard navigation focuses Corner Dock switch, sliders & audio controls */
	view_key_event(&st, XKB_KEY_Down, "");
	assert(st.qs_focus == 251);
	view_key_event(&st, XKB_KEY_Down, "");
	assert(st.qs_focus == 401);
	view_key_event(&st, XKB_KEY_Down, "");
	assert(st.qs_focus == 403);
	view_key_event(&st, XKB_KEY_Right, "");
	assert(st.audio.sources[0].vol_pct == 90);

	audio_set_runner(NULL);
	shell_state_fini(&st);
	printf("PASS: test_qs_mic_and_audio_switcher\n");
}

static void test_notifications_view_and_anchor(void)
{
	char tmpdir[] = "/tmp/p32-shell-notif-ui-XXXXXX";
	assert(mkdtemp(tmpdir) != NULL);
	setenv("XDG_RUNTIME_DIR", tmpdir, 1);
	setenv("CURVE_SHELL_MAKOCTL", "/bin/true", 1);

	notif_paths_t np;
	notif_paths_get(&np);
	notif_store_t seed;
	notif_store_init(&seed);
	notif_store_add(&seed, "App1", "First Alert", "Body one", 1, "", 0, 1700000100);
	notif_store_add(&seed, "App2", "Second Alert", "Body two", 2, "", 0, 1700000200);
	assert(notif_save(&np, &seed));

	shell_state_t st;
	shell_state_init(&st);
	char reply[128];
	bool quit = false;

	/* Open via IPC with anchor_x=412 -> marks unread=0 and anchors at x=412 */
	shell_handle_ipc_command(&st, "toggle notifications 412\n", reply, sizeof(reply), &quit);
	assert(st.active_view == VIEW_NOTIFICATIONS);
	assert(strncmp(reply, "OK notifications", 16) == 0);
	assert(st.notif.count == 2);
	assert(st.notif.unread == 0);

	int cx, cy, cw, ch;
	view_card_rect(&st, 1280, 720, &cx, &cy, &cw, &ch);
	assert(cx == 412 && cw == NOTIF_MENU_W && ch > 160);

	/* Anchor near right edge clamps cleanly within output */
	st.notif_anchor_x = 1200;
	view_card_rect(&st, 1280, 720, &cx, &cy, &cw, &ch);
	assert(cx + cw <= 1280 - 8);

	/* Keyboard 'd' toggles DND, Delete dismisses selected item, 'c' clears all */
	view_key_event(&st, XKB_KEY_d, "d");
	assert(st.notif.dnd == true);
	view_key_event(&st, XKB_KEY_Delete, "");
	assert(st.notif.count == 1);
	view_key_event(&st, XKB_KEY_c, "c");
	assert(st.notif.count == 0);

	shell_handle_ipc_command(&st, "notif-status\n", reply, sizeof(reply), &quit);
	assert(strstr(reply, "unread=0 dnd=1 total=0") != NULL);

	shell_state_fini(&st);
	unlink(np.tsv);
	unlink(np.state);
	unlink(np.lock);
	rmdir(tmpdir);
	printf("PASS: test_notifications_view_and_anchor\n");
}

static void test_dock_config_parse_save_pin_unpin_reorder_hide(void)
{
	char tmpdir[] = "/tmp/curve-shell-dcfg-XXXXXX";
	assert(mkdtemp(tmpdir) != NULL);
	char conf[300];
	snprintf(conf, sizeof(conf), "%s/dock.conf", tmpdir);
	setenv("CURVE_DOCK_CONF", conf, 1);

	/* 1. Missing file falls back cleanly to 5 sensible defaults */
	dock_config_t cfg;
	assert(dock_config_load(&cfg) == false);
	assert(cfg.dock_hidden == false);
	assert(cfg.pinned_count == 5);
	assert(strcmp(cfg.pinned[0], "foot") == 0);
	assert(strcmp(cfg.pinned[1], "firefox") == 0);
	assert(strcmp(cfg.pinned[2], "thunar") == 0);
	assert(strcmp(cfg.pinned[3], "ee") == 0);
	assert(strcmp(cfg.pinned[4], "settings") == 0);

	/* 2. Pin 15+ apps cleanly (up to DOCK_MAX_PINNED = 64), reject duplicates and 65th */
	assert(DOCK_MAX_PINNED == 64);
	assert(dock_config_pin(&cfg, "foot") == false);
	assert(dock_config_pin(&cfg, "htop") == true);
	assert(dock_config_pin(&cfg, "wallpaper") == true);
	assert(dock_config_pin(&cfg, "netui") == true);
	assert(cfg.pinned_count == 8);
	for (int i = 8; i < DOCK_MAX_PINNED; i++) {
		char appid[32];
		snprintf(appid, sizeof(appid), "custom-app-%02d", i);
		assert(dock_config_pin(&cfg, appid) == true);
	}
	assert(cfg.pinned_count == DOCK_MAX_PINNED);
	assert(dock_config_pin(&cfg, "overflow-app-65") == false);

	/* Save & reload all 64 pinned apps without buffer truncation */
	assert(dock_config_save(&cfg) == true);
	dock_config_t reloaded64;
	assert(dock_config_load(&reloaded64) == true);
	assert(reloaded64.pinned_count == DOCK_MAX_PINNED);
	assert(strcmp(reloaded64.pinned[63], "custom-app-63") == 0);

	/* Trim back to 8 for reorder/unpin check */
	for (int i = DOCK_MAX_PINNED - 1; i >= 8; i--) {
		char appid[32];
		snprintf(appid, sizeof(appid), "custom-app-%02d", i);
		assert(dock_config_unpin(&cfg, appid) == true);
	}
	assert(cfg.pinned_count == 8);

	/* 3. Reorder Move Left / Move Right and Unpin */
	assert(dock_config_move(&cfg, 0, -1) == false);
	assert(dock_config_move(&cfg, 1, -1) == true);
	assert(strcmp(cfg.pinned[0], "firefox") == 0);
	assert(strcmp(cfg.pinned[1], "foot") == 0);
	assert(dock_config_move(&cfg, 0, +1) == true);
	assert(strcmp(cfg.pinned[0], "foot") == 0);
	assert(dock_config_unpin(&cfg, "netui") == true);
	assert(cfg.pinned_count == 7);
	assert(!dock_config_is_pinned(&cfg, "netui"));

	/* 4. Persist dock_hidden=1 and reload cleanly */
	cfg.dock_hidden = true;
	assert(dock_config_save(&cfg) == true);

	dock_config_t reloaded;
	assert(dock_config_load(&reloaded) == true);
	assert(reloaded.dock_hidden == true);
	assert(reloaded.pinned_count == 7);
	assert(strcmp(reloaded.pinned[5], "htop") == 0);
	assert(strcmp(reloaded.pinned[6], "wallpaper") == 0);

	/* 5. Pure parse of custom INI + normalization */
	dock_config_t parsed;
	assert(dock_config_parse("# comment\ndock_hidden=0\npinned=foot, ee , settings\n", &parsed));
	assert(parsed.dock_hidden == false);
	assert(parsed.pinned_count == 3);
	assert(strcmp(parsed.pinned[1], "ee") == 0);

	desktop_app_list_t apps;
	memset(&apps, 0, sizeof(apps));
	desktop_apps_add_fallbacks(&apps);
	char norm[64];
	assert(dock_normalize_app_id(&apps, "Easy Editor", norm, sizeof(norm)));
	assert(strcmp(norm, "ee") == 0);
	assert(dock_normalize_app_id(&apps, "firefox.desktop", norm, sizeof(norm)));
	assert(strcmp(norm, "firefox") == 0);

	dock_resolved_item_t items[DOCK_MAX_PINNED];
	int n = dock_resolve_items(&parsed, &apps, items, DOCK_MAX_PINNED);
	assert(n == 3);
	assert(items[0].glyph == PB_APP_TERMINAL);
	assert(items[1].glyph == PB_APP_TEXT);
	assert(items[2].open_view == VIEW_QUICK_SETTINGS);

	unsetenv("CURVE_DOCK_CONF");
	unlink(conf);
	rmdir(tmpdir);
	printf("PASS: test_dock_config_parse_save_pin_unpin_reorder_hide\n");
}

static void test_dock_dot_tracking_math_and_idle_redraw(void)
{
	float dx = 0.0f, dy = 0.0f;

	/* 1. Cursor top-left (0, 0) -> shifts subtly up-left, strictly clamped within DOCK_DOT_MAX_SHIFT */
	dock_compute_dot_target(0.0f, 0.0f, 0.0f, 0.0f, 1280.0f, 720.0f, &dx, &dy);
	assert(dx < -3.0f && dy < -1.5f);
	assert(hypotf(dx, dy) <= DOCK_DOT_MAX_SHIFT + 0.01f);

	/* 2. Cursor bottom-left (0, 720) -> shifts purely left */
	dock_compute_dot_target(0.0f, 720.0f, 0.0f, 0.0f, 1280.0f, 720.0f, &dx, &dy);
	assert(dx < -4.0f && fabsf(dy) < 0.01f);

	/* 3. Cursor top-right (1280, 0) -> shifts purely up */
	dock_compute_dot_target(1280.0f, 0.0f, 0.0f, 0.0f, 1280.0f, 720.0f, &dx, &dy);
	assert(fabsf(dx) < 0.01f && dy < -4.0f);

	/* 4. Cursor directly on bottom-right corner (1280, 720) -> settles cleanly at (0, 0) */
	dock_compute_dot_target(1280.0f, 720.0f, 0.0f, 0.0f, 1280.0f, 720.0f, &dx, &dy);
	assert(fabsf(dx) < 0.01f && fabsf(dy) < 0.01f);

	/* 5. Extreme coords never clip outside quarter-circle arc or edges */
	dock_compute_dot_target(-5000.0f, -5000.0f, 0.0f, 0.0f, 1280.0f, 720.0f, &dx, &dy);
	float rel_x = -DOCK_DOT_REST_OFFSET + dx;
	float rel_y = -DOCK_DOT_REST_OFFSET + dy;
	assert(hypotf(rel_x, rel_y) + DOCK_DOT_RADIUS <= DOCK_COLLAPSED_RADIUS - 2.0f);

	/* 6. Smoothing converges and triggers ZERO redraws once stationary (< 0.25px delta) */
	shell_state_t st;
	shell_state_init(&st);
	st.dock_hidden = false;
	st.dock_expanded = false;
	dock_update_cursor_global(&st, 0.0f, 0.0f, 0.0f, 0.0f, 1280.0f, 720.0f);

	int redraws = 0;
	for (int i = 0; i < 40; i++) {
		if (dock_dot_step(&st, 0.28f)) {
			redraws++;
			dock_mark_dot_drawn(&st);
		}
	}
	assert(redraws > 0 && redraws < 25);
	/* Stationary cursor -> 0 additional redraws! */
	int idle_redraws = 0;
	for (int i = 0; i < 30; i++) {
		if (dock_dot_step(&st, 0.28f))
			idle_redraws++;
	}
	assert(idle_redraws == 0);

	/* 7. curvewm cursor-pos IPC reply parser */
	int cx = 0, cy = 0, ox = 0, oy = 0, ow = 0, oh = 0;
	assert(ipc_wm_parse_cursor_pos("OK x=120 y=450 ox=0 oy=0 ow=1920 oh=1080\n",
	                               &cx, &cy, &ox, &oy, &ow, &oh));
	assert(cx == 120 && cy == 450 && ox == 0 && oy == 0 && ow == 1920 && oh == 1080);
	assert(!ipc_wm_parse_cursor_pos("ERR unknown\n", &cx, &cy, &ox, &oy, &ow, &oh));

	shell_state_fini(&st);
	printf("PASS: test_dock_dot_tracking_math_and_idle_redraw\n");
}

static void test_app_menu_pin_and_dock_context_menu(void)
{
	char tmpdir[] = "/tmp/curve-shell-dgui-XXXXXX";
	assert(mkdtemp(tmpdir) != NULL);
	char conf[300];
	snprintf(conf, sizeof(conf), "%s/dock.conf", tmpdir);
	setenv("CURVE_DOCK_CONF", conf, 1);

	shell_state_t st;
	shell_state_init(&st);
	shell_state_open_view(&st, VIEW_APP_MENU);

	/* Use deterministic fallback apps sorted alphabetically */
	memset(&st.apps, 0, sizeof(st.apps));
	desktop_apps_add_fallbacks(&st.apps);
	st.filtered_count = desktop_apps_filter(&st.apps, "", st.filtered, MAX_DESKTOP_APPS);
	dock_config_defaults(&st.dock_cfg);
	st.dock_item_count = dock_resolve_items(&st.dock_cfg, &st.apps, st.dock_items, DOCK_MAX_PINNED);

	/* Slot 0 is at (12, 56), card_w=154 -> pin button at (12+154-25 = 141, 56+5 = 61) */
	const char *slot0_id = st.apps.items[st.filtered[0]].id;
	bool was_pinned = dock_config_is_pinned(&st.dock_cfg, slot0_id);
	assert(view_compute_hover_id(&st, 150, 70) == 300);

	/* Left-clicking the Pin button toggles pin/unpin without dismissing App Menu */
	st.want_dismiss = false;
	view_pointer_button(&st, 150, 70, 1u, true);
	assert(dock_config_is_pinned(&st.dock_cfg, slot0_id) == !was_pinned);
	assert(st.want_dismiss == false);

	/* Right-clicking anywhere on slot 0 card toggles it right back */
	view_pointer_button(&st, 40, 80, 3u, true);
	assert(dock_config_is_pinned(&st.dock_cfg, slot0_id) == was_pinned);
	assert(st.want_dismiss == false);

	/* Quick Settings 3-mode Dock cycle tile at y=292..344: Corner -> Vertical -> Off -> Corner */
	shell_state_open_view(&st, VIEW_QUICK_SETTINGS);
	assert(st.dock_mode == DOCK_MODE_CORNER);
	assert(st.dock_hidden == false);
	assert(view_compute_hover_id(&st, 150, 315) == 251);
	view_pointer_button(&st, 150, 315, 1u, true);
	assert(st.dock_mode == DOCK_MODE_VERTICAL);
	assert(st.dock_hidden == false);
	view_pointer_button(&st, 150, 315, 1u, true);
	assert(st.dock_mode == DOCK_MODE_OFF);
	assert(st.dock_hidden == true);
	view_pointer_button(&st, 150, 315, 1u, true);
	assert(st.dock_mode == DOCK_MODE_CORNER);
	assert(st.dock_hidden == false);

	/* Expanded dock right-click context menu: Launch, Move Left, Move Right, Unpin, Vertical Dock, Turn Off */
	dock_config_defaults(&st.dock_cfg);
	memset(&st.wm_wins, 0, sizeof(st.wm_wins));
	st.wm.apps_running[0] = '\0';
	st.wm.focused_app[0] = '\0';
	dock_rebuild_entries(&st);
	st.dock_scroll = 0;
	st.dock_expanded = true;
	/* Rotate by +1 so "settings" (idx 4) is in visible slot 3 (101 deg -> x=144, y=62) */
	dock_pointer_scroll(&st, 1);
	assert(dock_item_for_slot(&st, 3) == 4);
	dock_pointer_button(&st, 144, 62, DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE, 3u, true);
	assert(st.dock_ctx_open == true);
	assert(st.dock_ctx_item_idx == 4);

	/* Find and execute "Move Left" -> "settings" moves from index 4 to 3 */
	int move_left_row = -1;
	for (int r = 0; r < st.dock_ctx.row_count; r++)
		if (st.dock_ctx.rows[r].action == DOCK_CTX_MOVE_PREV) move_left_row = r;
	assert(move_left_row >= 0);
	dock_execute_ctx_row(&st, move_left_row);
	assert(st.dock_ctx_open == false);
	assert(strcmp(st.dock_cfg.pinned[3], "settings") == 0);

	/* Re-open context menu on slot 3 (still idx 4, now "ee") and click "Unpin" */
	dock_pointer_button(&st, 144, 62, DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE, 3u, true);
	assert(st.dock_ctx_open == true);
	assert(st.dock_ctx_item_idx == 4);
	int unpin_row = -1;
	for (int r = 0; r < st.dock_ctx.row_count; r++)
		if (st.dock_ctx.rows[r].action == DOCK_CTX_UNPIN) unpin_row = r;
	assert(unpin_row >= 0);
	dock_execute_ctx_row(&st, unpin_row);
	assert(st.dock_item_count == 4);
	assert(st.dock_scroll == 0); /* normalized cleanly when count drops to <= DOCK_VISIBLE_SLOTS */
	assert(!dock_config_is_pinned(&st.dock_cfg, "ee"));

	/* Re-open context menu on slot 3 (now "settings" at 101 deg -> x=144, y=62) and click "Turn Dock Off" */
	int hit = -1;
	assert(dock_hit_orb(&st, 144, 62, DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE, &hit));
	assert(hit == 3);
	dock_pointer_button(&st, 144, 62, DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE, 3u, true);
	assert(st.dock_ctx_open == true);
	int off_row = -1;
	for (int r = 0; r < st.dock_ctx.row_count; r++)
		if (st.dock_ctx.rows[r].action == DOCK_CTX_MODE_OFF) off_row = r;
	assert(off_row >= 0);
	dock_execute_ctx_row(&st, off_row);
	assert(st.dock_mode == DOCK_MODE_OFF);
	assert(st.dock_hidden == true);
	assert(st.dock_expanded == false);

	/* IPC dock-show / dock-pin / dock-unpin / dock-list */
	char reply[256];
	bool quit = false;
	shell_handle_ipc_command(&st, "dock-show\n", reply, sizeof(reply), &quit);
	assert(st.dock_hidden == false);
	shell_handle_ipc_command(&st, "dock-pin ee\n", reply, sizeof(reply), &quit);
	assert(dock_config_is_pinned(&st.dock_cfg, "ee"));
	shell_handle_ipc_command(&st, "dock-list\n", reply, sizeof(reply), &quit);
	assert(strstr(reply, "hidden=0") != NULL);
	assert(strstr(reply, "ee") != NULL);

	shell_state_fini(&st);
	unsetenv("CURVE_DOCK_CONF");
	unlink(conf);
	rmdir(tmpdir);
	printf("PASS: test_app_menu_pin_and_dock_context_menu\n");
}

static void test_dock_revolver_fixed_size_and_cyclic_scroll(void)
{
	char tmpdir[] = "/tmp/curve-shell-rev-XXXXXX";
	assert(mkdtemp(tmpdir) != NULL);
	char conf[300];
	snprintf(conf, sizeof(conf), "%s/dock.conf", tmpdir);
	setenv("CURVE_DOCK_CONF", conf, 1);

	shell_state_t st;
	shell_state_init(&st);
	memset(&st.apps, 0, sizeof(st.apps));
	desktop_apps_add_fallbacks(&st.apps);

	/* (a) Verify pinning 20 apps succeeds and persists cleanly to dock.conf */
	dock_config_defaults(&st.dock_cfg);
	for (int i = 5; i < 20; i++) {
		char id[32];
		snprintf(id, sizeof(id), "app-%02d", i);
		assert(dock_config_pin(&st.dock_cfg, id) == true);
	}
	assert(st.dock_cfg.pinned_count == 20);
	assert(dock_config_save(&st.dock_cfg) == true);
	dock_reload_config(&st);
	assert(st.dock_item_count == 20);

	/* (b) Verify expanded dock surface width/height and fan/orbit/orb radii are
	 *     100% IDENTICAL across 3, 5, 10, and 20 pinned apps! */
	const int counts[4] = { 3, 5, 10, 20 };
	float ref_ox[DOCK_VISIBLE_SLOTS] = { 0 };
	float ref_oy[DOCK_VISIBLE_SLOTS] = { 0 };
	for (int c = 0; c < 4; c++) {
		memset(&st.dock_cfg, 0, sizeof(st.dock_cfg));
		for (int i = 0; i < counts[c]; i++) {
			char id[32];
			if (i == 0) snprintf(id, sizeof(id), "foot");
			else if (i == 1) snprintf(id, sizeof(id), "firefox");
			else if (i == 2) snprintf(id, sizeof(id), "thunar");
			else if (i == 3) snprintf(id, sizeof(id), "ee");
			else if (i == 4) snprintf(id, sizeof(id), "settings");
			else snprintf(id, sizeof(id), "pin-%02d", i);
			assert(dock_config_pin(&st.dock_cfg, id));
		}
		dock_rebuild_entries(&st);
		assert(st.dock_item_count == counts[c]);

		int gw = 0, gh = 0;
		float fan_r = 0.0f, orbit_r = 0.0f;
		dock_expanded_geometry(&st, &gw, &gh, &fan_r, &orbit_r);
		assert(gw == 164 && gh == 164);
		assert(fabsf(fan_r - 152.0f) < 0.001f);
		assert(fabsf(orbit_r - 104.0f) < 0.001f);

		int vis = dock_visible_count(&st);
		assert(vis == (counts[c] < DOCK_VISIBLE_SLOTS ? counts[c] : DOCK_VISIBLE_SLOTS));
		for (int s = 0; s < vis; s++) {
			float ox = 0.0f, oy = 0.0f, orb_r = 0.0f;
			dock_orb_position(&st, s, gw, gh, &ox, &oy, &orb_r);
			assert(fabsf(orb_r - DOCK_ORB_RADIUS) < 0.001f);
			if (counts[c] == 5) {
				ref_ox[s] = ox;
				ref_oy[s] = oy;
			} else if (counts[c] > 5) {
				/* Exact same orb chamber coordinates for 5, 10, and 20 pinned apps! */
				assert(fabsf(ox - ref_ox[s]) < 0.001f);
				assert(fabsf(oy - ref_oy[s]) < 0.001f);
			}
		}
	}

	/* (c) Revolver-magazine cyclic scroll forward/backward, keyboard arrows,
	 *     hover update, click launch, and right-click context menu on rotated items! */
	st.dock_hidden = false;
	st.dock_expanded = true;
	st.dock_scroll = 0;
	assert(st.dock_item_count == 20);
	assert(dock_item_for_slot(&st, 0) == 0);
	assert(dock_item_for_slot(&st, 3) == 3);

	/* Scroll backward from 0 wraps cleanly to 19 (cyclic revolver magazine) */
	dock_pointer_scroll(&st, -1);
	assert(st.dock_scroll == 19);
	assert(dock_item_for_slot(&st, 0) == 19);
	assert(dock_item_for_slot(&st, 1) == 0);
	assert(dock_item_for_slot(&st, 2) == 1);
	assert(dock_item_for_slot(&st, 3) == 2);

	/* Scroll forward by 5 wraps cleanly: (19 + 5) % 20 == 4 ("settings" in slot 0!) */
	dock_pointer_scroll(&st, 5);
	assert(st.dock_scroll == 4);
	assert(dock_item_for_slot(&st, 0) == 4);
	assert(strcmp(st.dock_items[dock_item_for_slot(&st, 0)].id, "settings") == 0);

	/* Hover slot 0 -> dock_hover_idx resolves to 4 ("settings"), then keyboard Right rotates to 5 */
	float s0x = 0.0f, s0y = 0.0f;
	dock_orb_position(&st, 0, DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE, &s0x, &s0y, NULL);
	dock_pointer_move(&st, (int)s0x, (int)s0y, DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE);
	assert(st.dock_hover_idx == 4);
	assert(dock_key_event(&st, XKB_KEY_Right) == true);
	assert(st.dock_scroll == 5);
	assert(st.dock_hover_idx == 5); /* stationary cursor hover updated to rotated item! */
	assert(dock_key_event(&st, XKB_KEY_Left) == true);
	assert(st.dock_scroll == 4);
	assert(st.dock_hover_idx == 4);

	/* Right-click slot 1 (rotated item idx = 5 = "pin-05") -> Move Right swaps idx 5 & 6 */
	float s1x = 0.0f, s1y = 0.0f;
	dock_orb_position(&st, 1, DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE, &s1x, &s1y, NULL);
	dock_pointer_button(&st, (int)s1x, (int)s1y, DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE, 3u, true);
	assert(st.dock_ctx_open == true);
	assert(st.dock_ctx_item_idx == 5);
	int mr_row = -1;
	for (int r = 0; r < st.dock_ctx.row_count; r++)
		if (st.dock_ctx.rows[r].action == DOCK_CTX_MOVE_NEXT) mr_row = r;
	assert(mr_row >= 0);
	dock_execute_ctx_row(&st, mr_row);
	assert(st.dock_ctx_open == false);
	assert(strcmp(st.dock_cfg.pinned[5], "pin-06") == 0);
	assert(strcmp(st.dock_cfg.pinned[6], "pin-05") == 0);

	/* Right-click slot 1 again (now idx 5 = "pin-06") -> Unpin removes exact rotated item */
	dock_pointer_button(&st, (int)s1x, (int)s1y, DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE, 3u, true);
	assert(st.dock_ctx_open == true);
	assert(st.dock_ctx_item_idx == 5);
	int up_row = -1;
	for (int r = 0; r < st.dock_ctx.row_count; r++)
		if (st.dock_ctx.rows[r].action == DOCK_CTX_UNPIN) up_row = r;
	assert(up_row >= 0);
	dock_execute_ctx_row(&st, up_row);
	assert(st.dock_item_count == 19);
	assert(!dock_config_is_pinned(&st.dock_cfg, "pin-06"));
	assert(dock_config_is_pinned(&st.dock_cfg, "pin-05"));

	/* Left-click slot 0 (still idx 4 = "settings") -> opens Quick Settings and collapses */
	st.want_open_view = VIEW_NONE;
	dock_pointer_button(&st, (int)s0x, (int)s0y, DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE, 1u, true);
	assert(st.want_open_view == VIEW_QUICK_SETTINGS);
	assert(st.dock_expanded == false);

	/* Unpinning when dock_scroll == last index wraps cleanly modulo new count */
	st.dock_expanded = true;
	st.dock_scroll = st.dock_item_count - 1;
	char reply[256];
	bool quit = false;
	shell_handle_ipc_command(&st, "dock-unpin pin-19\n", reply, sizeof(reply), &quit);
	assert(st.dock_item_count == 18);
	assert(st.dock_scroll >= 0 && st.dock_scroll < st.dock_item_count);

	shell_state_fini(&st);
	unsetenv("CURVE_DOCK_CONF");
	unlink(conf);
	rmdir(tmpdir);
	printf("PASS: test_dock_revolver_fixed_size_and_cyclic_scroll\n");
}

static void test_wave35_3mode_vertical_and_smart_dock(void)
{
	/* 1. 3-mode dock config parse/format + legacy dock_hidden backward compatibility */
	dock_config_t cfg;
	assert(dock_config_parse("dock_mode=vertical\npinned=foot,firefox\n", &cfg));
	assert(cfg.dock_mode == DOCK_MODE_VERTICAL);
	assert(cfg.dock_hidden == false);
	assert(cfg.pinned_count == 2);

	assert(dock_config_parse("dock_hidden=1\npinned=foot\n", &cfg));
	assert(cfg.dock_mode == DOCK_MODE_OFF);
	assert(cfg.dock_hidden == true);

	assert(dock_config_parse("dock_hidden=0\npinned=foot\n", &cfg));
	assert(cfg.dock_mode == DOCK_MODE_CORNER);
	assert(cfg.dock_hidden == false);

	assert(dock_mode_next(DOCK_MODE_CORNER) == DOCK_MODE_VERTICAL);
	assert(dock_mode_next(DOCK_MODE_VERTICAL) == DOCK_MODE_OFF);
	assert(dock_mode_next(DOCK_MODE_OFF) == DOCK_MODE_CORNER);

	char fmt[512];
	dock_config_set_mode(&cfg, DOCK_MODE_VERTICAL);
	assert(dock_config_format(&cfg, fmt, sizeof(fmt)) > 0);
	assert(strstr(fmt, "dock_mode=vertical\n") != NULL);
	assert(strstr(fmt, "dock_hidden=0\n") != NULL);

	/* 2. Parabolic / raised-cosine hover magnification math */
	assert(fabsf(dock_mag_scale(0.0f, 115.0f, 1.50f, 1.0f) - 1.50f) < 0.001f);
	float mid_s = dock_mag_scale(57.5f, 115.0f, 1.50f, 1.0f);
	assert(fabsf(mid_s - 1.25f) < 0.001f);
	assert(fabsf(dock_mag_scale(115.0f, 115.0f, 1.50f, 1.0f) - 1.00f) < 0.001f);
	assert(fabsf(dock_mag_scale(200.0f, 115.0f, 1.50f, 1.0f) - 1.00f) < 0.001f);
	assert(fabsf(dock_mag_scale(0.0f, 115.0f, 1.50f, 0.0f) - 1.00f) < 0.001f);
	/* Symmetry */
	assert(fabsf(dock_mag_scale(-30.0f, 115.0f, 1.50f, 1.0f) -
	             dock_mag_scale(+30.0f, 115.0f, 1.50f, 1.0f)) < 0.0001f);

	/* 3. Window list IPC parser + pinned & running-unpinned merge */
	const char *win_kv =
		"id=11 ws=1 focused=1 minimized=0 maximized=0 fullscreen=0 floating=0 x=10 y=46 w=600 h=600 app=foot title=oksh main\n"
		"id=12 ws=2 focused=0 minimized=0 maximized=0 fullscreen=0 floating=0 x=10 y=46 w=600 h=600 app=foot title=oksh aux\n"
		"id=21 ws=3 focused=0 minimized=1 maximized=0 fullscreen=0 floating=0 x=10 y=46 w=600 h=600 app=org.xfce.thunar title=Files\n"
		"id=31 ws=1 focused=0 minimized=0 maximized=0 fullscreen=0 floating=1 x=1230 y=100 w=45 h=300 app=mpv title=clip.mp4\n"
		"id=32 ws=1 focused=0 minimized=0 maximized=0 fullscreen=0 floating=1 x=20 y=100 w=300 h=300 app=mpv title=clip2.mp4\n"
		"END\n";
	wm_window_list_t wl;
	ipc_wm_windows_parse(win_kv, &wl);
	assert(wl.count == 5);
	assert(wl.items[0].id == 11 && wl.items[0].focused && strcmp(wl.items[0].app_id, "foot") == 0);
	assert(strcmp(wl.items[0].title, "oksh main") == 0);
	assert(wl.items[2].minimized == true && wl.items[2].ws == 3);

	desktop_app_list_t apps;
	memset(&apps, 0, sizeof(apps));
	desktop_apps_add_fallbacks(&apps);
	dock_config_defaults(&cfg);
	wm_status_t wm;
	memset(&wm, 0, sizeof(wm));
	wm.ws = 1;

	dock_entry_t entries[DOCK_MAX_ENTRIES];
	int pin_cnt = 0;
	int total = dock_build_entries(&cfg, &apps, &wl, &wm, entries, DOCK_MAX_ENTRIES, &pin_cnt);
	assert(pin_cnt == 5);
	assert(total == 6); /* 5 pinned + 1 deduplicated unpinned running app (mpv) */
	assert(entries[0].pinned && entries[0].running && entries[0].focused && entries[0].win_count == 2);
	assert(entries[1].pinned && !entries[1].running); /* firefox not running */
	assert(entries[2].pinned && entries[2].running && !entries[2].focused && entries[2].win_count == 1); /* org.xfce.thunar matched thunar! */
	assert(!entries[5].pinned && entries[5].running && entries[5].win_count == 2 && strcasecmp(entries[5].id, "mpv") == 0);

	/* 4. Smart click dispatch (launch / focus / cycle-multi-window / minimize-single / middle-new) */
	dock_click_plan_t plan;
	/* Not running (firefox) -> launch + bounce */
	dock_decide_click_action(&entries[1], 1, 1u, &plan);
	assert(plan.action == DOCK_ACT_LAUNCH && plan.start_bounce == true);
	/* Running & unfocused (thunar on ws=3) -> focus window 21 */
	dock_decide_click_action(&entries[2], 1, 1u, &plan);
	assert(plan.action == DOCK_ACT_FOCUS_WIN && plan.target_win_id == 21);
	/* Running & focused with 2 windows (foot: 11 focused, 12 second) -> cycle to 12 */
	dock_decide_click_action(&entries[0], 1, 1u, &plan);
	assert(plan.action == DOCK_ACT_FOCUS_WIN && plan.target_win_id == 12);
	/* Running & focused with 1 window -> toggle minimize */
	dock_entry_t single = entries[2];
	single.focused = true;
	single.focused_win_id = 21;
	dock_decide_click_action(&single, 3, 1u, &plan);
	assert(plan.action == DOCK_ACT_MINIMIZE_WIN && plan.target_win_id == 21);
	/* Middle click on running focused app -> ALWAYS launch new instance */
	dock_decide_click_action(&entries[0], 1, 2u, &plan);
	assert(plan.action == DOCK_ACT_LAUNCH);

	/* 5. Right-edge auto-hide overlap detection */
	/* wl has mpv at x=1230, w=45 (right edge 1275 > 1280-72=1208) on ws=1 -> overlaps! */
	assert(dock_check_right_edge_overlap(&wl, 1, 0, 0, 1280, 720, 38, 72) == true);
	/* On ws=2 only foot at x=10, w=600 -> does NOT overlap right edge! */
	assert(dock_check_right_edge_overlap(&wl, 2, 0, 0, 1280, 720, 38, 72) == false);
	/* On ws=3 thunar is minimized -> does NOT overlap! */
	assert(dock_check_right_edge_overlap(&wl, 3, 0, 0, 1280, 720, 38, 72) == false);
	/* Maximized window always triggers right-edge intellihide */
	wl.items[1].maximized = true;
	assert(dock_check_right_edge_overlap(&wl, 2, 0, 0, 1280, 720, 38, 72) == true);

	/* 6. Vertical dock layout, overflow scrolling, and Frost/hicolor icon path resolution */
	vdock_state_t vd;
	memset(&vd, 0, sizeof(vd));
	vd.out_w = 1280;
	vd.out_h = 720;
	vd.bar_h = 38;
	vd.hovered = true;
	vd.mag_strength = 1.0f;
	vd.ptr_y = 180.0f;
	int sh = vdock_desired_surface_height(total, pin_cnt, 720, 38);
	assert(sh <= 720 - 38 - 24);
	vdock_layout_t lay;
	vdock_compute_layout(entries, total, pin_cnt, &vd, VDOCK_SURF_W, sh, 1000ULL, &lay);
	assert(lay.has_divider == true);
	assert(lay.pill_x + lay.pill_w == VDOCK_SURF_W - VDOCK_EDGE_MARGIN);
	/* Magnified icons anchor to right edge of pill and expand strictly LEFTWARD */
	for (int i = 0; i < total; i++) {
		float right_edge = lay.slots[i].x + lay.slots[i].size;
		assert(fabsf(right_edge - (float)(lay.pill_x + lay.pill_w - VDOCK_PAD_RIGHT)) < 1.5f);
	}

	/* Verify Frost/hicolor icon path finder resolves real PNGs on Curve Linux */
	char ipath[512];
	assert(dock_icon_find_path("preferences-system", "settings", ipath, sizeof(ipath)) == true);
	assert(strstr(ipath, ".png") != NULL);

	/* 7. Live mode IPC & context menu switch in vertical mode */
	char tmpdir[] = "/tmp/curve-shell-w35-XXXXXX";
	assert(mkdtemp(tmpdir) != NULL);
	char conf[300];
	snprintf(conf, sizeof(conf), "%s/dock.conf", tmpdir);
	setenv("CURVE_DOCK_CONF", conf, 1);

	shell_state_t st;
	shell_state_init(&st);
	char reply[256];
	bool quit = false;
	shell_handle_ipc_command(&st, "dock-mode vertical\n", reply, sizeof(reply), &quit);
	assert(st.dock_mode == DOCK_MODE_VERTICAL);
	assert(strstr(reply, "mode=vertical") != NULL);
	shell_handle_ipc_command(&st, "dock-mode cycle\n", reply, sizeof(reply), &quit);
	assert(st.dock_mode == DOCK_MODE_OFF);
	shell_handle_ipc_command(&st, "dock-mode cycle\n", reply, sizeof(reply), &quit);
	assert(st.dock_mode == DOCK_MODE_CORNER);

	shell_state_fini(&st);
	unsetenv("CURVE_DOCK_CONF");
	unlink(conf);
	rmdir(tmpdir);
	printf("PASS: test_wave35_3mode_vertical_and_smart_dock\n");
}

static void test_wave36_ctx_churn_and_vertical_safety(void)
{
	char tmpdir[] = "/tmp/curve-shell-w36-XXXXXX";
	assert(mkdtemp(tmpdir) != NULL);
	char conf[300];
	snprintf(conf, sizeof(conf), "%s/dock.conf", tmpdir);
	setenv("CURVE_DOCK_CONF", conf, 1);

	shell_state_t st;
	shell_state_init(&st);
	dock_set_mode(&st, DOCK_MODE_VERTICAL);

	/* Simulate two unpinned running apps appended after pinned apps */
	st.wm_wins.count = 2;
	st.wm_wins.items[0].id = 101;
	st.wm_wins.items[0].ws = 1;
	snprintf(st.wm_wins.items[0].app_id, sizeof(st.wm_wins.items[0].app_id), "unpinned-alpha");
	st.wm_wins.items[1].id = 102;
	st.wm_wins.items[1].ws = 1;
	snprintf(st.wm_wins.items[1].app_id, sizeof(st.wm_wins.items[1].app_id), "unpinned-beta");
	dock_rebuild_entries(&st);

	int alpha_idx = -1;
	for (int i = 0; i < st.dock_entry_count; i++) {
		if (strcmp(st.dock_entries[i].id, "unpinned-alpha") == 0) {
			alpha_idx = i;
			break;
		}
	}
	assert(alpha_idx >= 0);

	/* Open context menu on unpinned-alpha */
	dock_build_ctx_menu(&st.dock_ctx, &st.dock_entries[alpha_idx], alpha_idx,
	                    st.dock_pinned_count, DOCK_MODE_VERTICAL, 180, 200, VDOCK_SURF_W, 500);
	assert(st.dock_ctx.open == true);
	assert(st.dock_ctx.entry_idx == alpha_idx);

	/* Now unpinned-alpha closes so unpinned-beta shifts into alpha_idx */
	st.wm_wins.count = 1;
	st.wm_wins.items[0] = st.wm_wins.items[1];
	dock_rebuild_entries(&st);
	assert(st.dock_ctx.open == false);

	shell_state_fini(&st);
	unsetenv("CURVE_DOCK_CONF");
	unlink(conf);
	rmdir(tmpdir);
	printf("PASS: test_wave36_ctx_churn_and_vertical_safety\n");
}

int main(void)
{
	test_calendar_math();
	test_wm_status_parse_and_multimonitor();
	test_desktop_parser_and_filter();
	test_ipc_commands_debounce_and_theme();
	test_hover_motion_dirty_tracking();
	test_zero_shadow_and_collapsed_minihub_dock();
	test_recursive_wallpaper_scanner_and_thumbs();
	test_dock_click_outside_orbs_collapses();
	test_ws_autoclose_shortcuts_and_xcursor();
	test_filter_typing_backspace_and_search_status();
	test_qs_mic_and_audio_switcher();
	test_notifications_view_and_anchor();
	test_dock_config_parse_save_pin_unpin_reorder_hide();
	test_dock_dot_tracking_math_and_idle_redraw();
	test_app_menu_pin_and_dock_context_menu();
	test_dock_revolver_fixed_size_and_cyclic_scroll();
	test_wave35_3mode_vertical_and_smart_dock();
	test_wave36_ctx_churn_and_vertical_safety();
	printf("ALL CURVE-SHELL 0.2.8 UNIT TESTS PASSED\n");
	return 0;
}
