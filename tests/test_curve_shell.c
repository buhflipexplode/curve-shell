/* SPDX-License-Identifier: 0BSD */
#include "../src/backend.h"
#include "../src/desktop_apps.h"
#include "../src/ipc.h"
#include "../src/pebble.h"
#include "../src/theme.h"
#include "../src/ui_draw.h"
#include "../src/views.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void test_calendar_math(void)
{
	/* Leap year checks */
	assert(cal_days_in_month(2024, 2) == 29);
	assert(cal_days_in_month(2026, 2) == 28);
	assert(cal_days_in_month(2000, 2) == 29);
	assert(cal_days_in_month(1900, 2) == 28);
	assert(cal_days_in_month(2026, 12) == 31);
	assert(cal_days_in_month(2026, 4) == 30);

	/* Known weekdays (0=Mon .. 6=Sun):
	 * 2026-12-01 is Tuesday (1); 2026-12-17 is Thursday (3)
	 * 2025-01-01 is Wednesday (2) */
	assert(cal_first_weekday_mon(2026, 12) == 1);
	assert(cal_first_weekday_mon(2025, 1) == 2);
	printf("PASS: test_calendar_math\n");
}

static void test_wm_status_parse(void)
{
	const char *sample =
		"backend=wayland\n"
		"ws=3\n"
		"ws_occupied=13\n"
		"layout=gapless\n"
		"theme=light\n"
		"scrim=42\n"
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
		"END\n";

	wm_status_t st;
	ipc_wm_status_parse(sample, &st);
	assert(strcmp(st.backend, "wayland") == 0);
	assert(st.ws == 3);
	assert(st.ws_occupied == 13u);
	assert(strcmp(st.layout, "gapless") == 0);
	assert(st.theme_light == true);
	assert(st.scrim == 42);
	assert(st.bar_height == 38);
	assert(st.focused_id == 99u);
	assert(strcmp(st.focused_app, "foot") == 0);
	assert(st.focused_maximized == true);
	assert(st.window_count == 4);
	assert(ipc_wm_app_is_running(&st, "foot") == true);
	assert(ipc_wm_app_is_running(&st, "Firefox") == true);
	assert(ipc_wm_app_is_running(&st, "thunar") == true);
	assert(ipc_wm_app_is_running(&st, "gimp") == false);
	printf("PASS: test_wm_status_parse\n");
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
	assert(list.count >= 7);

	int idx[32];
	int n = desktop_apps_filter(&list, "notes", idx, 32);
	assert(n == 1);
	assert(strcmp(list.items[idx[0]].name, "Curve Notes") == 0);

	n = desktop_apps_filter(&list, "netui", idx, 32);
	assert(n >= 1);

	unlink(p1);
	unlink(p2);
	rmdir(tmpdir);
	printf("PASS: test_desktop_parser_and_filter\n");
}

static void test_ipc_commands_and_theme(void)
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

	st.want_dismiss = false;
	shell_handle_ipc_command(&st, "quick-settings\n", reply, sizeof(reply), &quit);
	assert(st.active_view == VIEW_QUICK_SETTINGS);

	shell_handle_ipc_command(&st, "quit\n", reply, sizeof(reply), &quit);
	assert(quit == true);

	/* Contrast check: Matte Dark solid coral uses dark charcoal text (#181416) */
	const curve_theme_t *dark = curve_theme_get(false);
	assert(dark->accent == 0xFFEA8383u);
	assert(dark->on_accent == 0xFF181416u);
	assert(dark->bg_surface == 0xFF211B1Eu);
	assert(dark->border == 0xFF32282Bu);
	printf("PASS: test_ipc_commands_and_theme\n");
}

static void test_ui_draw_primitives(void)
{
	uint32_t pix[64 * 64];
	memset(pix, 0, sizeof(pix));
	ui_surface_t s;
	assert(ui_surface_init(&s, pix, 64, 64));
	ui_fill_round_rect(&s, 8.0f, 8.0f, 48.0f, 48.0f, 12.0f, 0xFFEA8383u);
	/* Center pixel must be solid coral */
	assert(pix[32 * 64 + 32] == 0xFFEA8383u);
	/* Outer corner pixel must remain transparent */
	assert(pix[0] == 0x00000000u);
	ui_surface_fini(&s);
	printf("PASS: test_ui_draw_primitives\n");
}

int main(void)
{
	test_calendar_math();
	test_wm_status_parse();
	test_desktop_parser_and_filter();
	test_ipc_commands_and_theme();
	test_ui_draw_primitives();
	printf("ALL CURVE-SHELL UNIT TESTS PASSED\n");
	return 0;
}
