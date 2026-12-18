/* SPDX-License-Identifier: 0BSD */
#include "notif.h"
#include "ipc.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* ---------- small string helpers ---------- */

static void copy_str(char *dst, size_t cap, const char *src)
{
	if (!dst || cap == 0) return;
	if (!src) src = "";
	size_t n = strlen(src);
	if (n >= cap) {
		n = cap - 1;
		/* never cut a UTF-8 sequence in half */
		while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80) n--;
	}
	memcpy(dst, src, n);
	dst[n] = '\0';
}

/* Replace tabs/newlines with spaces so single-line fields stay single-line */
static void flatten_ws(char *s)
{
	for (; *s; s++) {
		if (*s == '\t' || *s == '\r' || *s == '\n') *s = ' ';
	}
}

/* ---------- paths ---------- */

void notif_paths_get(notif_paths_t *p)
{
	const char *xdg = getenv("XDG_RUNTIME_DIR");
	if (xdg && *xdg) {
		snprintf(p->tsv, sizeof(p->tsv), "%s/curve-notifications.tsv", xdg);
		snprintf(p->state, sizeof(p->state), "%s/curve-notifications.state", xdg);
		snprintf(p->lock, sizeof(p->lock), "%s/curve-notifications.lock", xdg);
	} else {
		unsigned uid = (unsigned)getuid();
		snprintf(p->tsv, sizeof(p->tsv), "/tmp/curve-notifications-%u.tsv", uid);
		snprintf(p->state, sizeof(p->state), "/tmp/curve-notifications-%u.state", uid);
		snprintf(p->lock, sizeof(p->lock), "/tmp/curve-notifications-%u.lock", uid);
	}
}

/* ---------- store ---------- */

void notif_store_init(notif_store_t *s)
{
	memset(s, 0, sizeof(*s));
	s->next_id = 1;
}

static int find_index(const notif_store_t *s, uint32_t id)
{
	for (int i = 0; i < s->count; i++) {
		if (s->items[i].id == id) return i;
	}
	return -1;
}

const notif_item_t *notif_store_find(const notif_store_t *s, uint32_t id)
{
	int i = find_index(s, id);
	return i >= 0 ? &s->items[i] : NULL;
}

static void remove_index(notif_store_t *s, int i)
{
	if (i < 0 || i >= s->count) return;
	memmove(&s->items[i], &s->items[i + 1],
	        (size_t)(s->count - i - 1) * sizeof(s->items[0]));
	s->count--;
}

uint32_t notif_store_add(notif_store_t *s, const char *app, const char *summary,
                         const char *body, int urgency, const char *tag,
                         uint32_t replaces_id, int64_t now)
{
	/* An update (same replaces_id or same synchronous tag) moves to the end */
	int old = -1;
	if (replaces_id) old = find_index(s, replaces_id);
	if (old < 0 && tag && *tag) {
		for (int i = 0; i < s->count; i++) {
			if (strcmp(s->items[i].tag, tag) == 0) { old = i; break; }
		}
	}

	uint32_t id;
	if (old >= 0) {
		id = s->items[old].id;
		remove_index(s, old);
	} else {
		id = s->next_id++;
		if (s->next_id == 0) s->next_id = 1;
		s->unread++;
	}

	if (s->count >= NOTIF_MAX) remove_index(s, 0);

	notif_item_t *it = &s->items[s->count++];
	memset(it, 0, sizeof(*it));
	it->id = id;
	it->time = now;
	it->urgency = (urgency < 0) ? 0 : (urgency > 2 ? 2 : urgency);
	copy_str(it->app, sizeof(it->app), (app && *app) ? app : "Notification");
	copy_str(it->summary, sizeof(it->summary), summary);
	copy_str(it->body, sizeof(it->body), body);
	copy_str(it->tag, sizeof(it->tag), tag);
	notif_strip_markup(it->summary);
	notif_strip_markup(it->body);
	flatten_ws(it->app);
	flatten_ws(it->summary);
	flatten_ws(it->tag);

	if (s->unread > s->count) s->unread = s->count;
	return id;
}

bool notif_store_dismiss(notif_store_t *s, uint32_t id)
{
	int i = find_index(s, id);
	if (i < 0) return false;
	remove_index(s, i);
	if (s->unread > s->count) s->unread = s->count;
	return true;
}

void notif_store_clear(notif_store_t *s)
{
	s->count = 0;
	s->unread = 0;
}

/* ---------- markup ---------- */

static size_t utf8_encode(uint32_t cp, char out[4])
{
	if (cp < 0x80) { out[0] = (char)cp; return 1; }
	if (cp < 0x800) {
		out[0] = (char)(0xC0 | (cp >> 6));
		out[1] = (char)(0x80 | (cp & 0x3F));
		return 2;
	}
	if (cp < 0x10000) {
		out[0] = (char)(0xE0 | (cp >> 12));
		out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
		out[2] = (char)(0x80 | (cp & 0x3F));
		return 3;
	}
	if (cp < 0x110000) {
		out[0] = (char)(0xF0 | (cp >> 18));
		out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
		out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
		out[3] = (char)(0x80 | (cp & 0x3F));
		return 4;
	}
	return 0;
}

void notif_strip_markup(char *s)
{
	if (!s) return;
	static const struct { const char *name; char ch; } ENT[] = {
		{ "amp;", '&' }, { "lt;", '<' }, { "gt;", '>' },
		{ "quot;", '"' }, { "apos;", '\'' }, { "nbsp;", ' ' },
	};
	char *r = s, *w = s;
	while (*r) {
		if (*r == '<') {
			/* only treat as a tag if it closes; "<3" stays literal */
			char *close = strchr(r, '>');
			bool tagish = close && (r[1] == '/' || r[1] == '!' ||
			              (r[1] >= 'a' && r[1] <= 'z') || (r[1] >= 'A' && r[1] <= 'Z'));
			if (tagish) {
				/* <br> becomes a space so words do not glue together */
				if (strncmp(r, "<br", 3) == 0 && w > s && w[-1] != ' ') *w++ = ' ';
				r = close + 1;
				continue;
			}
		} else if (*r == '&') {
			bool done = false;
			for (size_t i = 0; i < sizeof(ENT) / sizeof(ENT[0]); i++) {
				size_t n = strlen(ENT[i].name);
				if (strncmp(r + 1, ENT[i].name, n) == 0) {
					*w++ = ENT[i].ch;
					r += 1 + n;
					done = true;
					break;
				}
			}
			if (done) continue;
			if (r[1] == '#') {
				char *end = NULL;
				unsigned long cp = (r[2] == 'x' || r[2] == 'X')
					? strtoul(r + 3, &end, 16) : strtoul(r + 2, &end, 10);
				if (end && *end == ';' && cp > 0) {
					char enc[4];
					size_t n = utf8_encode((uint32_t)cp, enc);
					/* encoded form is never longer than "&#NN;" */
					if (n > 0 && (size_t)(end + 1 - r) >= n) {
						memcpy(w, enc, n);
						w += n;
						r = end + 1;
						continue;
					}
				}
			}
		}
		*w++ = *r++;
	}
	*w = '\0';
}

/* ---------- relative time ---------- */

void notif_time_label(int64_t t, int64_t now, char *buf, size_t cap)
{
	int64_t d = now - t;
	if (d < 0) d = 0;
	if (d < 60) {
		snprintf(buf, cap, "now");
		return;
	}
	if (d < 3600) {
		snprintf(buf, cap, "%dm", (int)(d / 60));
		return;
	}
	time_t tt = (time_t)t, tn = (time_t)now;
	struct tm a, b;
	localtime_r(&tt, &a);
	localtime_r(&tn, &b);
	if (a.tm_year == b.tm_year && a.tm_yday == b.tm_yday)
		strftime(buf, cap, "%H:%M", &a);
	else
		strftime(buf, cap, "%d %b", &a);
}

/* ---------- TSV serialisation ---------- */

/* Escape \ tab newline CR as \\ \t \n \r */
static size_t put_escaped(char *buf, size_t cap, size_t off, const char *src)
{
	for (const char *p = src; *p; p++) {
		const char *rep = NULL;
		char one[2] = { *p, '\0' };
		switch (*p) {
		case '\\': rep = "\\\\"; break;
		case '\t': rep = "\\t"; break;
		case '\n': rep = "\\n"; break;
		case '\r': rep = "\\r"; break;
		default: rep = one; break;
		}
		size_t n = strlen(rep);
		if (off + n + 1 >= cap) break;
		memcpy(buf + off, rep, n);
		off += n;
	}
	buf[off] = '\0';
	return off;
}

static void unescape_field(char *dst, size_t cap, const char *src, size_t len)
{
	size_t w = 0;
	for (size_t i = 0; i < len && w + 1 < cap; i++) {
		char c = src[i];
		if (c == '\\' && i + 1 < len) {
			char e = src[++i];
			c = (e == 't') ? '\t' : (e == 'n') ? '\n' : (e == 'r') ? '\r' : e;
		}
		dst[w++] = c;
	}
	dst[w] = '\0';
}

size_t notif_store_format_tsv(const notif_store_t *s, char *buf, size_t cap)
{
	if (!buf || cap == 0) return 0;
	int n = snprintf(buf, cap, "# curve-notifications 1 next=%u\n", (unsigned)s->next_id);
	if (n < 0 || (size_t)n >= cap) { buf[0] = '\0'; return 0; }
	size_t off = (size_t)n;
	for (int i = 0; i < s->count; i++) {
		const notif_item_t *it = &s->items[i];
		char head[64];
		int hn = snprintf(head, sizeof(head), "%u\t%lld\t%d\t",
		                  (unsigned)it->id, (long long)it->time, it->urgency);
		if (hn < 0 || off + (size_t)hn + 8 >= cap) break;
		memcpy(buf + off, head, (size_t)hn);
		off += (size_t)hn;
		off = put_escaped(buf, cap, off, it->app);
		if (off + 2 < cap) buf[off++] = '\t';
		off = put_escaped(buf, cap, off, it->summary);
		if (off + 2 < cap) buf[off++] = '\t';
		off = put_escaped(buf, cap, off, it->body);
		if (off + 2 < cap) buf[off++] = '\t';
		off = put_escaped(buf, cap, off, it->tag);
		if (off + 2 < cap) buf[off++] = '\n';
		buf[off] = '\0';
	}
	return off;
}

void notif_store_parse_tsv(notif_store_t *s, const char *text)
{
	int unread = s->unread;
	bool dnd = s->dnd;
	notif_store_init(s);
	s->unread = unread;
	s->dnd = dnd;
	if (!text) return;

	uint32_t max_id = 0;
	const char *p = text;
	while (*p) {
		const char *nl = strchr(p, '\n');
		size_t len = nl ? (size_t)(nl - p) : strlen(p);
		if (len > 0 && p[0] == '#') {
			const char *nx = strstr(p, "next=");
			if (nx && nx < p + len) s->next_id = (uint32_t)strtoul(nx + 5, NULL, 10);
		} else if (len > 0 && s->count < NOTIF_MAX) {
			/* split into 7 tab-separated fields */
			const char *f[7];
			size_t fl[7];
			int nf = 0;
			const char *start = p;
			for (size_t i = 0; i <= len && nf < 7; i++) {
				if (i == len || p[i] == '\t') {
					f[nf] = start;
					fl[nf] = (size_t)(p + i - start);
					nf++;
					start = p + i + 1;
				}
			}
			if (nf >= 6) {
				notif_item_t *it = &s->items[s->count];
				memset(it, 0, sizeof(*it));
				it->id = (uint32_t)strtoul(f[0], NULL, 10);
				it->time = strtoll(f[1], NULL, 10);
				it->urgency = atoi(f[2]);
				unescape_field(it->app, sizeof(it->app), f[3], fl[3]);
				unescape_field(it->summary, sizeof(it->summary), f[4], fl[4]);
				unescape_field(it->body, sizeof(it->body), f[5], fl[5]);
				if (nf >= 7) unescape_field(it->tag, sizeof(it->tag), f[6], fl[6]);
				if (it->id != 0) {
					if (it->id > max_id) max_id = it->id;
					s->count++;
				}
			}
		}
		if (!nl) break;
		p = nl + 1;
	}
	if (s->next_id <= max_id) s->next_id = max_id + 1;
	if (s->next_id == 0) s->next_id = 1;
	if (s->unread > s->count) s->unread = s->count;
	if (s->unread < 0) s->unread = 0;
}

int notif_format_state(const notif_store_t *s, char *buf, size_t cap)
{
	return snprintf(buf, cap, "unread=%d\ndnd=%d\ntotal=%d\n",
	                s->unread, s->dnd ? 1 : 0, s->count);
}

void notif_parse_state(const char *text, int *unread, bool *dnd, int *total)
{
	if (unread) *unread = 0;
	if (dnd) *dnd = false;
	if (total) *total = 0;
	if (!text) return;
	const char *p = text;
	while (*p) {
		if (strncmp(p, "unread=", 7) == 0 && unread) *unread = atoi(p + 7);
		else if (strncmp(p, "dnd=", 4) == 0 && dnd) *dnd = atoi(p + 4) != 0;
		else if (strncmp(p, "total=", 6) == 0 && total) *total = atoi(p + 6);
		const char *nl = strchr(p, '\n');
		if (!nl) break;
		p = nl + 1;
	}
}

/* ---------- file I/O ---------- */

int notif_lock(const notif_paths_t *p)
{
	int fd = open(p->lock, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (fd < 0) return -1;
	while (flock(fd, LOCK_EX) < 0) {
		if (errno != EINTR) {
			close(fd);
			return -1;
		}
	}
	return fd;
}

void notif_unlock(int fd)
{
	if (fd < 0) return;
	flock(fd, LOCK_UN);
	close(fd);
}

static char *read_file_alloc(const char *path, size_t max)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return NULL;
	char *buf = malloc(max + 1);
	if (!buf) {
		close(fd);
		return NULL;
	}
	size_t len = 0;
	while (len < max) {
		ssize_t n = read(fd, buf + len, max - len);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) break;
		len += (size_t)n;
	}
	close(fd);
	buf[len] = '\0';
	return buf;
}

static bool write_atomic(const char *path, const char *data, size_t len)
{
	char tmp[300];
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0) return false;
	size_t off = 0;
	while (off < len) {
		ssize_t n = write(fd, data + off, len - off);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) {
			close(fd);
			unlink(tmp);
			return false;
		}
		off += (size_t)n;
	}
	if (close(fd) != 0 || rename(tmp, path) != 0) {
		unlink(tmp);
		return false;
	}
	return true;
}

#define NOTIF_TSV_CAP (NOTIF_MAX * 1700 + 128)

bool notif_load(const notif_paths_t *p, notif_store_t *s)
{
	notif_store_init(s);
	char *st = read_file_alloc(p->state, 256);
	if (st) {
		notif_parse_state(st, &s->unread, &s->dnd, NULL);
		free(st);
	}
	char *tsv = read_file_alloc(p->tsv, NOTIF_TSV_CAP);
	if (!tsv) return false;
	notif_store_parse_tsv(s, tsv);
	free(tsv);
	return true;
}

bool notif_save(const notif_paths_t *p, const notif_store_t *s)
{
	char *buf = malloc(NOTIF_TSV_CAP);
	if (!buf) return false;
	size_t n = notif_store_format_tsv(s, buf, NOTIF_TSV_CAP);
	bool ok = write_atomic(p->tsv, buf, n);
	free(buf);

	char state[96];
	int sn = notif_format_state(s, state, sizeof(state));
	if (sn > 0) ok = write_atomic(p->state, state, (size_t)sn) && ok;
	return ok;
}

bool notif_apply(notif_op_t op, uint32_t arg, notif_store_t *out)
{
	notif_paths_t p;
	notif_paths_get(&p);
	notif_store_t local;
	notif_store_t *s = out ? out : &local;

	int lk = notif_lock(&p);
	notif_load(&p, s);
	bool changed = true;
	switch (op) {
	case NOTIF_OP_MARK_READ:
		changed = (s->unread != 0);
		s->unread = 0;
		break;
	case NOTIF_OP_CLEAR:
		notif_store_clear(s);
		break;
	case NOTIF_OP_DISMISS:
		changed = notif_store_dismiss(s, arg);
		break;
	case NOTIF_OP_DND_TOGGLE:
		s->dnd = !s->dnd;
		break;
	case NOTIF_OP_DND_SET:
		changed = (s->dnd != (arg != 0));
		s->dnd = (arg != 0);
		break;
	}
	bool ok = true;
	if (changed) ok = notif_save(&p, s);
	notif_unlock(lk);

	if (op == NOTIF_OP_DND_TOGGLE || op == NOTIF_OP_DND_SET)
		notif_sync_mako_dnd(s->dnd);
	if (changed) notif_poke_wm();
	return ok;
}

/* ---------- integration hooks ---------- */

void notif_sync_mako_dnd(bool dnd)
{
	if (access("/usr/bin/makoctl", X_OK) != 0 && !getenv("CURVE_SHELL_MAKOCTL"))
		return;
	const char *bin = getenv("CURVE_SHELL_MAKOCTL");
	if (!bin || !*bin) bin = "/usr/bin/makoctl";
	pid_t pid = fork();
	if (pid < 0) return;
	if (pid == 0) {
		int devnull = open("/dev/null", O_RDWR);
		if (devnull >= 0) {
			dup2(devnull, STDIN_FILENO);
			dup2(devnull, STDOUT_FILENO);
			dup2(devnull, STDERR_FILENO);
			if (devnull > 2) close(devnull);
		}
		execl(bin, bin, "mode", dnd ? "-a" : "-r", "do-not-disturb", (char *)NULL);
		_exit(127);
	}
	/* makoctl answers in a few ms; bound the wait so a stuck bus cannot hang us */
	for (int i = 0; i < 40; i++) {
		if (waitpid(pid, NULL, WNOHANG) == pid) return;
		struct timespec ts = { 0, 25 * 1000000L };
		nanosleep(&ts, NULL);
	}
	kill(pid, SIGKILL);
	waitpid(pid, NULL, 0);
}

void notif_poke_wm(void)
{
	char path[256];
	if (!ipc_find_wm_socket(path, sizeof(path))) return;
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (fd < 0) return;
	struct sockaddr_un sa;
	memset(&sa, 0, sizeof(sa));
	sa.sun_family = AF_UNIX;
	if (strlen(path) < sizeof(sa.sun_path)) {
		memcpy(sa.sun_path, path, strlen(path) + 1);
		if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) == 0)
			(void)send(fd, "notif-changed\n", 14, MSG_NOSIGNAL);
	}
	close(fd);
}
