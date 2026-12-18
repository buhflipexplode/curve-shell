/* SPDX-License-Identifier: 0BSD */
/*
 * test_notif.c - Unit and private-session-bus tests for notif.c and notif_dbus.c.
 */
#include "notif.h"
#include "notif_dbus.h"

#include <dbus/dbus.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond, msg) do { \
	g_checks++; \
	if (!(cond)) { \
		fprintf(stderr, "FAIL (%s:%d): %s\n", __FILE__, __LINE__, (msg)); \
		g_fails++; \
	} \
} while (0)

static void test_store_and_eviction(void)
{
	notif_store_t s;
	notif_store_init(&s);

	/* Bounded eviction at NOTIF_MAX (50) */
	for (int i = 1; i <= 60; i++) {
		char sum[32];
		snprintf(sum, sizeof(sum), "Alert #%d", i);
		uint32_t id = notif_store_add(&s, "TestApp", sum, "Body text", 1, "", 0, 1000 + i);
		CHECK(id == (uint32_t)i, "sequential id");
	}
	CHECK(s.count == NOTIF_MAX, "capped at NOTIF_MAX=50");
	CHECK(s.unread == NOTIF_MAX, "unread capped at count");
	CHECK(s.items[0].id == 11, "oldest 10 evicted");
	CHECK(s.items[s.count - 1].id == 60, "newest retained at tail");

	/* Dismiss by id */
	CHECK(notif_store_dismiss(&s, 25), "dismiss existing id");
	CHECK(!notif_store_dismiss(&s, 9999), "dismiss missing id returns false");
	CHECK(s.count == NOTIF_MAX - 1, "count decremented");
	CHECK(notif_store_find(&s, 25) == NULL, "dismissed item gone");

	/* Synchronous tag replaces in place and moves to newest */
	uint32_t tid1 = notif_store_add(&s, "Vol", "Volume 40%", "", 0, "vol-osd", 0, 2000);
	int c_after = s.count;
	uint32_t tid2 = notif_store_add(&s, "Vol", "Volume 60%", "", 0, "vol-osd", 0, 2001);
	CHECK(tid1 == tid2, "synchronous tag reuses id");
	CHECK(s.count == c_after, "synchronous tag does not duplicate");
	CHECK(strcmp(s.items[s.count - 1].summary, "Volume 60%") == 0, "updated summary at tail");

	/* replaces_id updates item */
	uint32_t rid = notif_store_add(&s, "Vol", "Volume 80%", "", 1, "", tid1, 2002);
	CHECK(rid == tid1, "replaces_id keeps id");
	CHECK(strcmp(s.items[s.count - 1].summary, "Volume 80%") == 0, "replaces_id updated");

	notif_store_clear(&s);
	CHECK(s.count == 0 && s.unread == 0, "clear resets count and unread");
}

static void test_markup_and_time(void)
{
	char b1[128] = "<b>Hello</b> &amp; <i>world</i><br/>Line &lt;2&gt; &#65; &quot;ok&quot; <3";
	notif_strip_markup(b1);
	CHECK(strcmp(b1, "Hello & world Line <2> A \"ok\" <3") == 0, "markup + entities stripped, <3 preserved");

	char tl[32];
	notif_time_label(1000, 1020, tl, sizeof(tl));
	CHECK(strcmp(tl, "now") == 0, "<60s -> now");
	notif_time_label(1000, 1300, tl, sizeof(tl));
	CHECK(strcmp(tl, "5m") == 0, "300s -> 5m");
}

static void test_tsv_and_state_roundtrip(void)
{
	notif_store_t s, out;
	notif_store_init(&s);
	s.dnd = true;
	notif_store_add(&s, "App\tOne", "Sum\n1", "Line1\nLine2\tTab\\Slash", 2, "tag1", 0, 1700000100);
	notif_store_add(&s, "App2", "Sum2", "Plain body", 0, "", 0, 1700000200);

	char tsv[8192];
	size_t n = notif_store_format_tsv(&s, tsv, sizeof(tsv));
	CHECK(n > 0, "tsv formatted");

	char stbuf[128];
	int sn = notif_format_state(&s, stbuf, sizeof(stbuf));
	CHECK(sn > 0, "state formatted");
	CHECK(strcmp(stbuf, "unread=2\ndnd=1\ntotal=2\n") == 0, "exact state KV contract");

	int unread = -1, total = -1;
	bool dnd = false;
	notif_parse_state(stbuf, &unread, &dnd, &total);
	CHECK(unread == 2 && dnd && total == 2, "state parsed back");

	notif_store_init(&out);
	out.unread = unread;
	out.dnd = dnd;
	notif_store_parse_tsv(&out, tsv);
	CHECK(out.count == 2, "tsv roundtrip count");
	CHECK(out.next_id == s.next_id, "tsv preserves next_id");
	CHECK(out.items[0].urgency == 2, "tsv preserves urgency");
	CHECK(strcmp(out.items[0].body, "Line1\nLine2\tTab\\Slash") == 0, "tsv unescapes body");
	CHECK(strcmp(out.items[0].tag, "tag1") == 0, "tsv preserves tag");
	CHECK(strcmp(out.items[1].summary, "Sum2") == 0, "tsv second item summary");
}

static void test_atomic_files_and_apply(void)
{
	char dir[] = "/tmp/p32-notif-unit-XXXXXX";
	CHECK(mkdtemp(dir) != NULL, "create temp runtime dir");
	setenv("XDG_RUNTIME_DIR", dir, 1);
	setenv("CURVE_SHELL_MAKOCTL", "/bin/true", 1);

	notif_paths_t p;
	notif_paths_get(&p);
	CHECK(strstr(p.state, "curve-notifications.state") != NULL, "state filename matches contract");

	notif_store_t s;
	notif_store_init(&s);
	notif_store_add(&s, "Firefox", "Saved", "file.tar.zst", 1, "", 0, 1700000300);
	notif_store_add(&s, "Mail", "New msg", "Hello", 1, "", 0, 1700000400);
	CHECK(notif_save(&p, &s), "atomic save succeeds");

	notif_store_t loaded;
	CHECK(notif_load(&p, &loaded), "load succeeds");
	CHECK(loaded.count == 2 && loaded.unread == 2 && !loaded.dnd, "loaded matches saved");

	CHECK(notif_apply(NOTIF_OP_MARK_READ, 0, &loaded), "mark read");
	CHECK(loaded.unread == 0 && loaded.count == 2, "unread cleared, history kept");

	CHECK(notif_apply(NOTIF_OP_DND_TOGGLE, 0, &loaded), "dnd toggle on");
	CHECK(loaded.dnd == true, "dnd is on");
	CHECK(notif_apply(NOTIF_OP_DND_TOGGLE, 0, &loaded), "dnd toggle off");
	CHECK(loaded.dnd == false, "dnd is off");

	CHECK(notif_apply(NOTIF_OP_DISMISS, 1, &loaded), "dismiss id 1");
	CHECK(loaded.count == 1 && loaded.items[0].id == 2, "only id 2 remains");

	CHECK(notif_apply(NOTIF_OP_CLEAR, 0, &loaded), "clear all");
	CHECK(loaded.count == 0 && loaded.unread == 0, "cleared on disk");

	unlink(p.tsv);
	unlink(p.state);
	unlink(p.lock);
	rmdir(dir);
}

/* ---------- Private D-Bus integration (only when DBUS_TEST=1) ---------- */

typedef struct dbus_rec {
	int count;
	char last_app[64];
	char last_sum[128];
	char last_body[256];
	int last_urg;
	uint32_t closed_id;
} dbus_rec_t;

static uint32_t rec_notify(void *ud, const notifd_msg_t *m)
{
	dbus_rec_t *r = ud;
	r->count++;
	snprintf(r->last_app, sizeof(r->last_app), "%s", m->app ? m->app : "");
	snprintf(r->last_sum, sizeof(r->last_sum), "%s", m->summary ? m->summary : "");
	snprintf(r->last_body, sizeof(r->last_body), "%s", m->body ? m->body : "");
	r->last_urg = m->urgency;
	return (uint32_t)r->count;
}

static void rec_close(void *ud, uint32_t id)
{
	dbus_rec_t *r = ud;
	r->closed_id = id;
}

static uint32_t send_dbus_notify(DBusConnection *c, const char *app,
                                 const char *sum, const char *body, unsigned char urg)
{
	DBusMessage *msg = dbus_message_new_method_call(
		"org.freedesktop.Notifications", "/org/freedesktop/Notifications",
		"org.freedesktop.Notifications", "Notify");
	DBusMessageIter it, arr, dict, ent, var;
	dbus_message_iter_init_append(msg, &it);
	dbus_uint32_t rep_id = 0;
	const char *icon = "";
	dbus_int32_t exp = 3000;
	dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &app);
	dbus_message_iter_append_basic(&it, DBUS_TYPE_UINT32, &rep_id);
	dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &icon);
	dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &sum);
	dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &body);
	dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "s", &arr);
	dbus_message_iter_close_container(&it, &arr);
	dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
	const char *k = "urgency";
	dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &ent);
	dbus_message_iter_append_basic(&ent, DBUS_TYPE_STRING, &k);
	dbus_message_iter_open_container(&ent, DBUS_TYPE_VARIANT, "y", &var);
	dbus_message_iter_append_basic(&var, DBUS_TYPE_BYTE, &urg);
	dbus_message_iter_close_container(&ent, &var);
	dbus_message_iter_close_container(&dict, &ent);
	dbus_message_iter_close_container(&it, &dict);
	dbus_message_iter_append_basic(&it, DBUS_TYPE_INT32, &exp);

	DBusPendingCall *pc = NULL;
	dbus_connection_send_with_reply(c, msg, &pc, 2000);
	dbus_connection_flush(c);
	dbus_message_unref(msg);
	return pc ? (dbus_pending_call_unref(pc), 1u) : 0u;
}

static void pump_both(notifd_t *a, notifd_t *b, int iters)
{
	for (int i = 0; i < iters; i++) {
		struct pollfd fds[2];
		int n = 0;
		if (a && notifd_fd(a) >= 0) { fds[n].fd = notifd_fd(a); fds[n].events = POLLIN; n++; }
		if (b && notifd_fd(b) >= 0) { fds[n].fd = notifd_fd(b); fds[n].events = POLLIN; n++; }
		if (n > 0) poll(fds, (nfds_t)n, 20);
		if (a) notifd_dispatch(a);
		if (b) notifd_dispatch(b);
	}
}

static void test_dbus_server_and_monitor(void)
{
	/* Only run when explicitly opted in with a private dbus-run-session */
	if (!getenv("CURVE_TEST_DBUS")) return;

	notifd_t srv, mon;
	dbus_rec_t r_srv = {0}, r_mon = {0};

	/* 1. Start server (X11 path: owns org.freedesktop.Notifications) */
	CHECK(notifd_start(&srv, true, rec_notify, rec_close, &r_srv), "server starts");
	CHECK(srv.mode == NOTIFD_SERVER, "mode is SERVER");

	/* 2. Start monitor (Wayland path: another daemon owns the name -> BecomeMonitor) */
	CHECK(notifd_start(&mon, false, rec_notify, NULL, &r_mon), "monitor starts");
	CHECK(mon.mode == NOTIFD_MONITOR, "mode is MONITOR");

	/* 3. Send Notify over a third client connection */
	DBusError err;
	dbus_error_init(&err);
	DBusConnection *cli = dbus_bus_get_private(DBUS_BUS_SESSION, &err);
	CHECK(cli != NULL, "client bus connect");
	if (cli) {
		dbus_connection_set_exit_on_disconnect(cli, FALSE);
		send_dbus_notify(cli, "CurveTest", "Hello World", "Body <b>bold</b>", 2);
		pump_both(&srv, &mon, 15);
		CHECK(r_srv.count == 1, "server received Notify");
		CHECK(strcmp(r_srv.last_app, "CurveTest") == 0, "server app");
		CHECK(strcmp(r_srv.last_sum, "Hello World") == 0, "server summary");
		CHECK(r_srv.last_urg == 2, "server critical urgency");

		CHECK(r_mon.count == 1, "monitor eavesdropped Notify without stealing ownership");
		CHECK(strcmp(r_mon.last_sum, "Hello World") == 0, "monitor summary");

		/* Test CloseNotification */
		DBusMessage *cl = dbus_message_new_method_call(
			"org.freedesktop.Notifications", "/org/freedesktop/Notifications",
			"org.freedesktop.Notifications", "CloseNotification");
		dbus_uint32_t cid = 1;
		dbus_message_append_args(cl, DBUS_TYPE_UINT32, &cid, DBUS_TYPE_INVALID);
		dbus_connection_send(cli, cl, NULL);
		dbus_connection_flush(cli);
		dbus_message_unref(cl);
		pump_both(&srv, &mon, 10);
		CHECK(r_srv.closed_id == 1, "server handled CloseNotification");

		dbus_connection_close(cli);
		dbus_connection_unref(cli);
	}
	dbus_error_free(&err);

	notifd_stop(&mon);
	notifd_stop(&srv);
}

int main(void)
{
	test_store_and_eviction();
	test_markup_and_time();
	test_tsv_and_state_roundtrip();
	test_atomic_files_and_apply();
	test_dbus_server_and_monitor();
	printf("test_notif: %d checks, %d failures\n", g_checks, g_fails);
	return g_fails == 0 ? 0 : 1;
}
