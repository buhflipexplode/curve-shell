/* SPDX-License-Identifier: 0BSD */
#include "notif_dbus.h"

#include <dbus/dbus.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NOTIF_NAME  "org.freedesktop.Notifications"
#define NOTIF_PATH  "/org/freedesktop/Notifications"
#define NOTIF_IFACE "org.freedesktop.Notifications"
#define NOTIFY_RULE "type='method_call',interface='" NOTIF_IFACE "',member='Notify'"

static const char INTROSPECT_XML[] =
	"<!DOCTYPE node PUBLIC \"-//freedesktop//DTD D-BUS Object Introspection 1.0//EN\"\n"
	" \"http://www.freedesktop.org/standards/dbus/1.0/introspect.dtd\">\n"
	"<node>\n"
	" <interface name=\"org.freedesktop.Notifications\">\n"
	"  <method name=\"GetCapabilities\"><arg direction=\"out\" type=\"as\"/></method>\n"
	"  <method name=\"Notify\">\n"
	"   <arg direction=\"in\" type=\"s\"/><arg direction=\"in\" type=\"u\"/>\n"
	"   <arg direction=\"in\" type=\"s\"/><arg direction=\"in\" type=\"s\"/>\n"
	"   <arg direction=\"in\" type=\"s\"/><arg direction=\"in\" type=\"as\"/>\n"
	"   <arg direction=\"in\" type=\"a{sv}\"/><arg direction=\"in\" type=\"i\"/>\n"
	"   <arg direction=\"out\" type=\"u\"/>\n"
	"  </method>\n"
	"  <method name=\"CloseNotification\"><arg direction=\"in\" type=\"u\"/></method>\n"
	"  <method name=\"GetServerInformation\">\n"
	"   <arg direction=\"out\" type=\"s\"/><arg direction=\"out\" type=\"s\"/>\n"
	"   <arg direction=\"out\" type=\"s\"/><arg direction=\"out\" type=\"s\"/>\n"
	"  </method>\n"
	"  <signal name=\"NotificationClosed\"><arg type=\"u\"/><arg type=\"u\"/></signal>\n"
	"  <signal name=\"ActionInvoked\"><arg type=\"u\"/><arg type=\"s\"/></signal>\n"
	" </interface>\n"
	"</node>\n";

const char *notifd_mode_name(notifd_mode_t m)
{
	switch (m) {
	case NOTIFD_SERVER:  return "server";
	case NOTIFD_MONITOR: return "monitor";
	default:             return "off";
	}
}

/* ---------- Notify argument parsing ---------- */

static int variant_int(DBusMessageIter *var)
{
	DBusMessageIter v;
	dbus_message_iter_recurse(var, &v);
	switch (dbus_message_iter_get_arg_type(&v)) {
	case DBUS_TYPE_BYTE:    { unsigned char x; dbus_message_iter_get_basic(&v, &x); return x; }
	case DBUS_TYPE_BOOLEAN: { dbus_bool_t x;   dbus_message_iter_get_basic(&v, &x); return x ? 1 : 0; }
	case DBUS_TYPE_INT16:   { dbus_int16_t x;  dbus_message_iter_get_basic(&v, &x); return x; }
	case DBUS_TYPE_UINT16:  { dbus_uint16_t x; dbus_message_iter_get_basic(&v, &x); return x; }
	case DBUS_TYPE_INT32:   { dbus_int32_t x;  dbus_message_iter_get_basic(&v, &x); return x; }
	case DBUS_TYPE_UINT32:  { dbus_uint32_t x; dbus_message_iter_get_basic(&v, &x); return (int)x; }
	default: return -1;
	}
}

static const char *variant_str(DBusMessageIter *var)
{
	DBusMessageIter v;
	dbus_message_iter_recurse(var, &v);
	if (dbus_message_iter_get_arg_type(&v) != DBUS_TYPE_STRING) return NULL;
	const char *s = NULL;
	dbus_message_iter_get_basic(&v, &s);
	return s;
}

static const char *next_str(DBusMessageIter *it)
{
	const char *s = "";
	if (dbus_message_iter_get_arg_type(it) == DBUS_TYPE_STRING)
		dbus_message_iter_get_basic(it, &s);
	dbus_message_iter_next(it);
	return s;
}

/* Fill m from a Notify(susssasa{sv}i) call. Strings point into msg. */
static bool parse_notify(DBusMessage *msg, notifd_msg_t *m)
{
	memset(m, 0, sizeof(*m));
	m->urgency = 1;
	m->expire_ms = -1;
	m->tag = "";

	DBusMessageIter it;
	if (!dbus_message_iter_init(msg, &it)) return false;
	m->app = next_str(&it);
	if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_UINT32)
		dbus_message_iter_get_basic(&it, &m->replaces_id);
	dbus_message_iter_next(&it);
	m->icon = next_str(&it);
	m->summary = next_str(&it);
	m->body = next_str(&it);
	dbus_message_iter_next(&it); /* actions: not offered */

	const char *desktop_entry = NULL;
	if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
		DBusMessageIter arr;
		dbus_message_iter_recurse(&it, &arr);
		while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_DICT_ENTRY) {
			DBusMessageIter ent;
			const char *key = NULL;
			dbus_message_iter_recurse(&arr, &ent);
			if (dbus_message_iter_get_arg_type(&ent) == DBUS_TYPE_STRING) {
				dbus_message_iter_get_basic(&ent, &key);
				dbus_message_iter_next(&ent);
				if (dbus_message_iter_get_arg_type(&ent) == DBUS_TYPE_VARIANT && key) {
					if (strcmp(key, "urgency") == 0) {
						int u = variant_int(&ent);
						if (u >= 0) m->urgency = u > 2 ? 2 : u;
					} else if (strcmp(key, "transient") == 0) {
						m->transient = variant_int(&ent) > 0;
					} else if (strcmp(key, "x-canonical-private-synchronous") == 0 ||
					           strcmp(key, "synchronous") == 0 ||
					           strcmp(key, "x-dunst-stack-tag") == 0) {
						const char *t = variant_str(&ent);
						if (t) m->tag = t;
					} else if (strcmp(key, "desktop-entry") == 0) {
						desktop_entry = variant_str(&ent);
					}
				}
			}
			dbus_message_iter_next(&arr);
		}
	}
	dbus_message_iter_next(&it);
	if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_INT32)
		dbus_message_iter_get_basic(&it, &m->expire_ms);

	if ((!m->app || !*m->app) && desktop_entry && *desktop_entry)
		m->app = desktop_entry;
	return true;
}

/* ---------- server-mode method handling ---------- */

static void reply_and_free(DBusConnection *c, DBusMessage *reply)
{
	if (!reply) return;
	dbus_connection_send(c, reply, NULL);
	dbus_message_unref(reply);
}

static void handle_server_call(notifd_t *d, DBusMessage *msg)
{
	DBusConnection *c = d->conn;
	const char *iface = dbus_message_get_interface(msg);
	const char *member = dbus_message_get_member(msg);
	if (!member) return;

	if (iface && strcmp(iface, "org.freedesktop.DBus.Peer") == 0) {
		if (strcmp(member, "Ping") == 0)
			reply_and_free(c, dbus_message_new_method_return(msg));
		return;
	}
	if (iface && strcmp(iface, "org.freedesktop.DBus.Introspectable") == 0 &&
	    strcmp(member, "Introspect") == 0) {
		DBusMessage *r = dbus_message_new_method_return(msg);
		const char *xml = INTROSPECT_XML;
		if (r) dbus_message_append_args(r, DBUS_TYPE_STRING, &xml, DBUS_TYPE_INVALID);
		reply_and_free(c, r);
		return;
	}

	bool ours = (!iface || strcmp(iface, NOTIF_IFACE) == 0);
	if (ours && strcmp(member, "Notify") == 0) {
		notifd_msg_t m;
		dbus_uint32_t id = 0;
		if (parse_notify(msg, &m)) {
			if (d->on_notify) id = d->on_notify(d->ud, &m);
			if (id == 0) id = m.replaces_id ? m.replaces_id : ++d->fallback_id;
		}
		DBusMessage *r = dbus_message_new_method_return(msg);
		if (r) dbus_message_append_args(r, DBUS_TYPE_UINT32, &id, DBUS_TYPE_INVALID);
		reply_and_free(c, r);
		return;
	}
	if (ours && strcmp(member, "CloseNotification") == 0) {
		dbus_uint32_t id = 0;
		dbus_message_get_args(msg, NULL, DBUS_TYPE_UINT32, &id, DBUS_TYPE_INVALID);
		reply_and_free(c, dbus_message_new_method_return(msg));
		if (id && d->on_close) d->on_close(d->ud, id);
		if (id) notifd_emit_closed(d, id, 3);
		return;
	}
	if (ours && strcmp(member, "GetCapabilities") == 0) {
		static const char *caps[] = { "body", "body-markup", "persistence" };
		const char **pcaps = caps;
		DBusMessage *r = dbus_message_new_method_return(msg);
		if (r) dbus_message_append_args(r, DBUS_TYPE_ARRAY, DBUS_TYPE_STRING,
		                                &pcaps, 3, DBUS_TYPE_INVALID);
		reply_and_free(c, r);
		return;
	}
	if (ours && strcmp(member, "GetServerInformation") == 0) {
		const char *name = "curve-shell", *vendor = "Curve Linux";
		const char *ver = "0.2.4", *spec = "1.2";
		DBusMessage *r = dbus_message_new_method_return(msg);
		if (r) dbus_message_append_args(r, DBUS_TYPE_STRING, &name, DBUS_TYPE_STRING, &vendor,
		                                DBUS_TYPE_STRING, &ver, DBUS_TYPE_STRING, &spec,
		                                DBUS_TYPE_INVALID);
		reply_and_free(c, r);
		return;
	}
	reply_and_free(c, dbus_message_new_error(msg, DBUS_ERROR_UNKNOWN_METHOD,
	                                         "Unknown method"));
}

/* ---------- lifecycle ---------- */

static bool become_monitor(DBusConnection *c)
{
	DBusMessage *call = dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS,
	                                                 "org.freedesktop.DBus.Monitoring",
	                                                 "BecomeMonitor");
	if (!call) return false;
	const char *rules[] = { NOTIFY_RULE };
	const char **prules = rules;
	dbus_uint32_t flags = 0;
	dbus_message_append_args(call, DBUS_TYPE_ARRAY, DBUS_TYPE_STRING, &prules, 1,
	                         DBUS_TYPE_UINT32, &flags, DBUS_TYPE_INVALID);
	DBusError err;
	dbus_error_init(&err);
	DBusMessage *r = dbus_connection_send_with_reply_and_block(c, call, 1500, &err);
	dbus_message_unref(call);
	if (r) dbus_message_unref(r);
	bool ok = !dbus_error_is_set(&err);
	dbus_error_free(&err);
	return ok;
}

static bool add_eavesdrop_match(DBusConnection *c)
{
	DBusError err;
	dbus_error_init(&err);
	dbus_bus_add_match(c, "eavesdrop='true'," NOTIFY_RULE, &err);
	bool ok = !dbus_error_is_set(&err);
	dbus_error_free(&err);
	return ok;
}

bool notifd_start(notifd_t *d, bool want_server,
                  notifd_notify_fn on_notify, notifd_close_fn on_close, void *ud)
{
	memset(d, 0, sizeof(*d));
	d->on_notify = on_notify;
	d->on_close = on_close;
	d->ud = ud;
	d->fallback_id = 0x40000000u;

	const char *force = getenv("CURVE_SHELL_NOTIFD");
	if (force && strcmp(force, "off") == 0) return false;
	if (force && strcmp(force, "server") == 0) want_server = true;
	if (force && strcmp(force, "monitor") == 0) want_server = false;

	DBusError err;
	dbus_error_init(&err);
	DBusConnection *c = dbus_bus_get_private(DBUS_BUS_SESSION, &err);
	if (!c) {
		dbus_error_free(&err);
		return false;
	}
	dbus_connection_set_exit_on_disconnect(c, FALSE);
	d->conn = c;

	if (want_server) {
		int rc = dbus_bus_request_name(c, NOTIF_NAME, DBUS_NAME_FLAG_DO_NOT_QUEUE, &err);
		dbus_error_free(&err);
		if (rc == DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER ||
		    rc == DBUS_REQUEST_NAME_REPLY_ALREADY_OWNER) {
			d->mode = NOTIFD_SERVER;
			return true;
		}
		/* someone else (mako, dunst) already draws notifications: observe instead */
	}

	if (become_monitor(c) || add_eavesdrop_match(c)) {
		d->mode = NOTIFD_MONITOR;
		return true;
	}
	notifd_stop(d);
	return false;
}

int notifd_fd(const notifd_t *d)
{
	int fd = -1;
	if (d && d->conn && d->mode != NOTIFD_OFF &&
	    !dbus_connection_get_unix_fd(d->conn, &fd))
		fd = -1;
	return fd;
}

void notifd_dispatch(notifd_t *d)
{
	if (!d || !d->conn || d->mode == NOTIFD_OFF) return;
	DBusConnection *c = d->conn;

	dbus_connection_read_write(c, 0);
	DBusMessage *msg;
	while ((msg = dbus_connection_pop_message(c)) != NULL) {
		int type = dbus_message_get_type(msg);
		if (type == DBUS_MESSAGE_TYPE_SIGNAL &&
		    dbus_message_is_signal(msg, DBUS_INTERFACE_LOCAL, "Disconnected")) {
			dbus_message_unref(msg);
			notifd_stop(d);
			return;
		}
		if (type == DBUS_MESSAGE_TYPE_METHOD_CALL) {
			if (d->mode == NOTIFD_SERVER) {
				handle_server_call(d, msg);
			} else if (dbus_message_is_method_call(msg, NOTIF_IFACE, "Notify")) {
				/* Monitor: never reply, the real server (mako) does that */
				notifd_msg_t m;
				if (parse_notify(msg, &m) && d->on_notify)
					d->on_notify(d->ud, &m);
			}
		}
		dbus_message_unref(msg);
	}
	if (d->mode == NOTIFD_SERVER) dbus_connection_flush(c);
	if (!dbus_connection_get_is_connected(c)) notifd_stop(d);
}

void notifd_emit_closed(notifd_t *d, uint32_t id, uint32_t reason)
{
	if (!d || !d->conn || d->mode != NOTIFD_SERVER || id == 0) return;
	DBusMessage *sig = dbus_message_new_signal(NOTIF_PATH, NOTIF_IFACE, "NotificationClosed");
	if (!sig) return;
	dbus_uint32_t a = id, b = reason;
	dbus_message_append_args(sig, DBUS_TYPE_UINT32, &a, DBUS_TYPE_UINT32, &b, DBUS_TYPE_INVALID);
	dbus_connection_send(d->conn, sig, NULL);
	dbus_message_unref(sig);
	dbus_connection_flush(d->conn);
}

void notifd_stop(notifd_t *d)
{
	if (!d) return;
	if (d->conn) {
		DBusConnection *c = d->conn;
		if (dbus_connection_get_is_connected(c))
			dbus_connection_close(c);
		dbus_connection_unref(c);
		d->conn = NULL;
	}
	d->mode = NOTIFD_OFF;
}
