/* SPDX-License-Identifier: 0BSD */
#include "../src/backend.h"
#include "../src/desktop_apps.h"
#include "../src/ipc.h"
#include "../src/pebble.h"
#include "../src/theme.h"
#include "../src/ui_draw.h"
#include "../src/views.h"
#include "../src/wallpapers.h"
#include "../src/xcursor_file.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

	/* Move 30+ continuous steps inside that SAME app card: 0 redraws! */
	for (int x = 31; x < 150; x += 3) {
		view_pointer_move(&st, x, 75);
		assert(st.hover_id == 100);
		assert(st.want_redraw == false);
	}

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

	/* Verify Item 10: collapsed dock renders complete mini-hub circle with #EA8383 center dot
	 * and transparent 5px margin around all 4 edges! */
	shell_state_t st;
	shell_state_init(&st);
	st.theme_override = true;
	st.theme_override_light = false;
	st.dock_expanded = false;

	uint32_t dpix[DOCK_COLLAPSED_SIZE * DOCK_COLLAPSED_SIZE];
	memset(dpix, 0, sizeof(dpix));
	ui_surface_t ds;
	assert(ui_surface_init(&ds, dpix, DOCK_COLLAPSED_SIZE, DOCK_COLLAPSED_SIZE));
	dock_render(&st, &ds, NULL);

	/* Center of mini-hub circle (sz - 15, sz - 15) must be solid #EA8383 coral dot */
	int cx = DOCK_COLLAPSED_SIZE - 15;
	int cy = DOCK_COLLAPSED_SIZE - 15;
	assert(dpix[cy * DOCK_COLLAPSED_SIZE + cx] == 0xFFEA8383u);

	/* Ring between coral dot and outer border (cx - 6, cy) must be Matte Dark bg_surface #211B1E */
	assert(dpix[cy * DOCK_COLLAPSED_SIZE + (cx - 6)] == 0xFF211B1Eu);

	/* All 4 outer corners of the 30x30 box must be 100% transparent (circle is uncropped!) */
	assert(dpix[0] == 0x00000000u);
	assert(dpix[DOCK_COLLAPSED_SIZE - 1] == 0x00000000u);
	assert(dpix[(DOCK_COLLAPSED_SIZE - 1) * DOCK_COLLAPSED_SIZE] == 0x00000000u);
	assert(dpix[DOCK_COLLAPSED_SIZE * DOCK_COLLAPSED_SIZE - 1] == 0x00000000u);

	ui_surface_fini(&ds);
	shell_state_fini(&st);
	printf("PASS: test_zero_shadow_and_collapsed_minihub_dock\n");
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
	shell_state_t st;
	shell_state_init(&st);

	/* 1. Hover into bottom-right corner -> expands dock */
	assert(st.dock_expanded == false);
	dock_pointer_move(&st, DOCK_COLLAPSED_SIZE - 10, DOCK_COLLAPSED_SIZE - 10,
	                  DOCK_COLLAPSED_SIZE, DOCK_COLLAPSED_SIZE);
	assert(st.dock_expanded == true);

	/* 2. Click inner hub (150, 150 in 164x164 box, not an orb) -> collapses immediately
	 *    AND stays collapsed during tiny pointer jitter near corner until pointer leaves >28px! */
	dock_pointer_button(&st, DOCK_EXPANDED_SIZE - 14, DOCK_EXPANDED_SIZE - 14,
	                    DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE, 1u, true);
	assert(st.dock_expanded == false);
	assert(st.dock_rearm_leave == true);

	dock_pointer_move(&st, DOCK_COLLAPSED_SIZE - 12, DOCK_COLLAPSED_SIZE - 12,
	                  DOCK_COLLAPSED_SIZE, DOCK_COLLAPSED_SIZE);
	assert(st.dock_expanded == false);

	/* Move >28px out of corner -> rearms hover expansion */
	dock_pointer_move(&st, -20, -20, DOCK_COLLAPSED_SIZE, DOCK_COLLAPSED_SIZE);
	assert(st.dock_rearm_leave == false);

	/* 3. Clicking the collapsed 20px mini-circle explicitly expands dock */
	dock_pointer_button(&st, DOCK_COLLAPSED_SIZE - 15, DOCK_COLLAPSED_SIZE - 15,
	                    DOCK_COLLAPSED_SIZE, DOCK_COLLAPSED_SIZE, 1u, true);
	assert(st.dock_expanded == true);

	/* 4. Click empty fan background between inner hub and orbital ring (r ~ 72px at 135 deg) -> collapses! */
	assert(!dock_hit_orb(&st, DOCK_EXPANDED_SIZE - 51, DOCK_EXPANDED_SIZE - 51,
	                     DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE, NULL));
	dock_pointer_button(&st, DOCK_EXPANDED_SIZE - 51, DOCK_EXPANDED_SIZE - 51,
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

	/* 6. Clicking an internal-view orb (slot 4 when orbit=4 -> Wallpaper) opens view AND collapses dock */
	st.dock_expanded = true;
	st.dock_orbit = 4.0f; /* slot 0 = DOCK_ITEMS[4] ("wallpaper") */
	int hit_slot = -1;
	/* slot 0 is at angle 101 deg, r=104 -> x = 164 - 20 = 144, y = 164 - 102 = 62 */
	assert(dock_hit_orb(&st, 144, 62, DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE, &hit_slot));
	assert(hit_slot == 0);
	dock_pointer_button(&st, 144, 62, DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE, 1u, true);
	assert(st.dock_expanded == false);
	assert(st.want_open_view == VIEW_WALLPAPER);

	/* 7. Moving pointer outside >168px radius collapses dock */
	st.dock_expanded = true;
	dock_pointer_move(&st, -20, -20, DOCK_EXPANDED_SIZE, DOCK_EXPANDED_SIZE);
	assert(st.dock_expanded == false);

	shell_state_fini(&st);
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

	/* Case 1: 0 real mics -> compact card height without Microphone row */
	memset(&st.audio, 0, sizeof(st.audio));
	st.active_view = VIEW_QUICK_SETTINGS;
	int x0, y0, w0, h0;
	view_card_rect(&st, 1280, 720, &x0, &y0, &w0, &h0);
	assert(w0 == 300);
	assert(h0 == 402); /* exact legacy height with 0 audio devices */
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

	/* Click mic mute button at (18, 350+24) */
	g_fake_audio_calls = 0;
	view_pointer_button(&st, 18, 374, 1, true);
	view_pointer_button(&st, 18, 374, 1, false);
	assert(g_fake_audio_calls > 0);
	assert(st.audio.sources[0].muted == true);
	assert(strstr(g_last_audio_cmd, "set-source-mute") != NULL);

	/* Scroll wheel on mic slider changes volume */
	st.hover_y = 374;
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

	/* Keyboard navigation focuses sliders & audio controls */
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
	printf("ALL CURVE-SHELL 0.2.4 UNIT TESTS PASSED\n");
	return 0;
}
