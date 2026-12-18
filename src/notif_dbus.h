/* SPDX-License-Identifier: 0BSD */
/*
 * notif_dbus.h - Capture desktop notifications from the session D-Bus.
 *
 * Two modes, chosen at start-up:
 *   NOTIFD_SERVER  curve-shell owns org.freedesktop.Notifications itself
 *                  (X11/yserver sessions, where mako is not running) and
 *                  answers Notify / CloseNotification / GetCapabilities /
 *                  GetServerInformation.  The backend shows a toast.
 *   NOTIFD_MONITOR another daemon (mako on Wayland) owns the name; we only
 *                  observe Notify calls through org.freedesktop.DBus.Monitoring
 *                  BecomeMonitor (fallback: eavesdrop match rule), so mako
 *                  keeps drawing its own popups untouched.
 *
 * The connection fd is polled by the backend main loop; notifd_dispatch()
 * drains whatever arrived without ever blocking.
 */
#ifndef CURVE_SHELL_NOTIF_DBUS_H
#define CURVE_SHELL_NOTIF_DBUS_H

#include <stdbool.h>
#include <stdint.h>

typedef enum notifd_mode {
	NOTIFD_OFF = 0,
	NOTIFD_SERVER,
	NOTIFD_MONITOR,
} notifd_mode_t;

typedef struct notifd_msg {
	const char *app;
	const char *summary;
	const char *body;
	const char *icon;
	const char *tag;        /* synchronous / stack tag hint, "" if none */
	int urgency;            /* 0 low, 1 normal, 2 critical */
	uint32_t replaces_id;
	int32_t expire_ms;      /* -1 = server default, 0 = never */
	bool transient;         /* "transient" hint: do not keep in history */
} notifd_msg_t;

/* Called for every Notify; returns the id handed back to the client. */
typedef uint32_t (*notifd_notify_fn)(void *ud, const notifd_msg_t *m);
/* Called for CloseNotification (server mode). */
typedef void (*notifd_close_fn)(void *ud, uint32_t id);

typedef struct notifd {
	void *conn;             /* DBusConnection * (opaque to callers) */
	notifd_mode_t mode;
	notifd_notify_fn on_notify;
	notifd_close_fn on_close;
	void *ud;
	uint32_t fallback_id;   /* ids for transient notifications */
} notifd_t;

/* want_server: try to own org.freedesktop.Notifications (X11 sessions).
 * Environment override CURVE_SHELL_NOTIFD=server|monitor|off.
 * Returns false (mode OFF) when no session bus is reachable. */
bool notifd_start(notifd_t *d, bool want_server,
                  notifd_notify_fn on_notify, notifd_close_fn on_close, void *ud);
int  notifd_fd(const notifd_t *d);              /* -1 when off */
void notifd_dispatch(notifd_t *d);
/* Emit NotificationClosed(id, reason) in server mode:
 * 1 expired, 2 dismissed by user, 3 closed by CloseNotification. */
void notifd_emit_closed(notifd_t *d, uint32_t id, uint32_t reason);
void notifd_stop(notifd_t *d);
const char *notifd_mode_name(notifd_mode_t m);

#endif /* CURVE_SHELL_NOTIF_DBUS_H */
