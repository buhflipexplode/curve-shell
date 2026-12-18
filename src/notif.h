/* SPDX-License-Identifier: 0BSD */
/*
 * notif.h - Bounded desktop-notification history shared by the curve-shell
 * daemon (which records notifications), the Notification Center panel, the
 * --notif-* CLI switches and curvewm's Notification Pill.
 *
 * Files in $XDG_RUNTIME_DIR (or /tmp/curve-notifications-<uid>.* fallback):
 *   curve-notifications.tsv    history, newest last, at most NOTIF_MAX items
 *   curve-notifications.state  "unread=N\ndnd=0|1\ntotal=M\n" for the bar pill
 *   curve-notifications.lock   flock(2) guard for read-modify-write cycles
 * Both data files are replaced atomically (write temp file + rename).
 */
#ifndef CURVE_SHELL_NOTIF_H
#define CURVE_SHELL_NOTIF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NOTIF_MAX 50

typedef struct notif_item {
	uint32_t id;
	int64_t  time;          /* unix seconds */
	int      urgency;       /* 0 low, 1 normal, 2 critical */
	char app[64];
	char summary[160];
	char body[512];
	char tag[64];           /* synchronous/stack tag: same tag replaces */
} notif_item_t;

typedef struct notif_store {
	notif_item_t items[NOTIF_MAX]; /* oldest first */
	int count;
	int unread;
	bool dnd;
	uint32_t next_id;
} notif_store_t;

typedef struct notif_paths {
	char tsv[256];
	char state[256];
	char lock[256];
} notif_paths_t;

/* Resolve file paths from $XDG_RUNTIME_DIR. */
void notif_paths_get(notif_paths_t *p);

/* Pure helpers (unit-tested) */
void notif_store_init(notif_store_t *s);
/* Add (or replace by replaces_id / tag).  Strips markup from body,
 * bumps unread, evicts the oldest item beyond NOTIF_MAX. Returns id. */
uint32_t notif_store_add(notif_store_t *s, const char *app, const char *summary,
                         const char *body, int urgency, const char *tag,
                         uint32_t replaces_id, int64_t now);
bool notif_store_dismiss(notif_store_t *s, uint32_t id);
void notif_store_clear(notif_store_t *s);
const notif_item_t *notif_store_find(const notif_store_t *s, uint32_t id);

/* Serialisation (unit-tested) */
size_t notif_store_format_tsv(const notif_store_t *s, char *buf, size_t cap);
void   notif_store_parse_tsv(notif_store_t *s, const char *text);
int    notif_format_state(const notif_store_t *s, char *buf, size_t cap);
void   notif_parse_state(const char *text, int *unread, bool *dnd, int *total);

/* Remove simple HTML markup (<b>, <a href>, ...) and decode &amp; &lt;
 * &gt; &quot; &apos; &#NN; entities in place. */
void notif_strip_markup(char *s);

/* "now", "5m", "HH:MM" (same day) or "DD Mon" relative label. */
void notif_time_label(int64_t t, int64_t now, char *buf, size_t cap);

/* File I/O.  notif_lock() returns an fd (or -1) to pass to notif_unlock(). */
int  notif_lock(const notif_paths_t *p);
void notif_unlock(int fd);
bool notif_load(const notif_paths_t *p, notif_store_t *s);   /* tsv + state */
bool notif_save(const notif_paths_t *p, const notif_store_t *s);

/* Locked read-modify-write helpers used by the daemon, panel and CLI. */
typedef enum notif_op {
	NOTIF_OP_MARK_READ,
	NOTIF_OP_CLEAR,
	NOTIF_OP_DISMISS,     /* arg = id */
	NOTIF_OP_DND_TOGGLE,
	NOTIF_OP_DND_SET,     /* arg = 0/1 */
} notif_op_t;
bool notif_apply(notif_op_t op, uint32_t arg, notif_store_t *out);

/* Mirror DND into mako (makoctl mode -a/-r do-not-disturb) if available. */
void notif_sync_mako_dnd(bool dnd);

/* Fire-and-forget "notif-changed" to the curvewm IPC socket. */
void notif_poke_wm(void);

#endif /* CURVE_SHELL_NOTIF_H */
