/* SPDX-License-Identifier: 0BSD */
#include "ipc.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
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

static bool path_is_socket(const char *path)
{
	struct stat st;
	return path && *path && stat(path, &st) == 0 && S_ISSOCK(st.st_mode);
}

bool ipc_find_wm_socket(char *out, size_t cap)
{
	const char *env = getenv("CURVEWM_SOCK");
	if (env && path_is_socket(env)) {
		safe_copy(out, cap, env);
		return true;
	}

	const char *xdg = getenv("XDG_RUNTIME_DIR");
	uid_t uid = getuid();
	char cand[4][256];
	int n = 0;

	bool prefer_wl = getenv("WAYLAND_DISPLAY") != NULL;
	if (prefer_wl) {
		if (xdg && *xdg) {
			snprintf(cand[n++], sizeof(cand[0]), "%s/curvewm.sock", xdg);
			snprintf(cand[n++], sizeof(cand[0]), "%s/curvewm-x11.sock", xdg);
		}
		snprintf(cand[n++], sizeof(cand[0]), "/tmp/curvewm-%u.sock", (unsigned)uid);
		snprintf(cand[n++], sizeof(cand[0]), "/tmp/curvewm-x11-%u.sock", (unsigned)uid);
	} else {
		if (xdg && *xdg) {
			snprintf(cand[n++], sizeof(cand[0]), "%s/curvewm-x11.sock", xdg);
			snprintf(cand[n++], sizeof(cand[0]), "%s/curvewm.sock", xdg);
		}
		snprintf(cand[n++], sizeof(cand[0]), "/tmp/curvewm-x11-%u.sock", (unsigned)uid);
		snprintf(cand[n++], sizeof(cand[0]), "/tmp/curvewm-%u.sock", (unsigned)uid);
	}

	for (int i = 0; i < n; i++) {
		if (path_is_socket(cand[i])) {
			safe_copy(out, cap, cand[i]);
			return true;
		}
	}
	out[0] = '\0';
	return false;
}

static uint64_t ipc_monotonic_ms(void)
{
	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
	return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static bool unix_exchange(const char *sock_path, const char *req,
                          char *reply, size_t reply_cap, bool multi_line)
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (fd < 0) return false;

	struct sockaddr_un sun;
	memset(&sun, 0, sizeof(sun));
	sun.sun_family = AF_UNIX;
	if (strlen(sock_path) >= sizeof(sun.sun_path)) {
		close(fd);
		return false;
	}
	safe_copy(sun.sun_path, sizeof(sun.sun_path), sock_path);

	uint64_t deadline = ipc_monotonic_ms() + 200ULL;

	if (connect(fd, (struct sockaddr *)&sun, sizeof(sun)) < 0) {
		if (errno != EINPROGRESS) {
			close(fd);
			return false;
		}
		int rem = (int)(deadline > ipc_monotonic_ms() ? (deadline - ipc_monotonic_ms()) : 1);
		struct pollfd pfd = { .fd = fd, .events = POLLOUT };
		int pr = poll(&pfd, 1, rem);
		int so_err = 0;
		socklen_t sl = sizeof(so_err);
		if (pr <= 0 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &sl) < 0 || so_err != 0) {
			close(fd);
			return false;
		}
	}

	size_t rlen = strlen(req);
	char sendbuf[1024];
	if (rlen + 2 >= sizeof(sendbuf)) {
		close(fd);
		return false;
	}
	memcpy(sendbuf, req, rlen);
	if (rlen == 0 || sendbuf[rlen - 1] != '\n')
		sendbuf[rlen++] = '\n';

	size_t sent = 0;
	while (sent < rlen) {
		ssize_t wr = send(fd, sendbuf + sent, rlen - sent, MSG_NOSIGNAL | MSG_DONTWAIT);
		if (wr > 0) {
			sent += (size_t)wr;
			continue;
		}
		if (wr < 0 && errno == EINTR) continue;
		if (wr < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
			uint64_t now = ipc_monotonic_ms();
			if (now >= deadline) { close(fd); return false; }
			struct pollfd pfd = { .fd = fd, .events = POLLOUT };
			if (poll(&pfd, 1, (int)(deadline - now)) <= 0) { close(fd); return false; }
			continue;
		}
		close(fd);
		return false;
	}

	if (reply && reply_cap > 0) {
		size_t total = 0;
		reply[0] = '\0';
		while (total + 1 < reply_cap) {
			ssize_t rd = read(fd, reply + total, reply_cap - 1 - total);
			if (rd > 0) {
				total += (size_t)rd;
				reply[total] = '\0';
				if (!multi_line) {
					if (strchr(reply, '\n') != NULL) break;
				} else {
					if (strstr(reply, "\nEND\n") != NULL ||
					    strncmp(reply, "END\n", 4) == 0)
						break;
				}
				continue;
			}
			if (rd == 0) break;
			if (errno == EINTR) continue;
			if (errno == EAGAIN || errno == EWOULDBLOCK) {
				uint64_t now = ipc_monotonic_ms();
				if (now >= deadline) break;
				struct pollfd pfd = { .fd = fd, .events = POLLIN };
				int pr = poll(&pfd, 1, (int)(deadline - now));
				if (pr <= 0) break;
				continue;
			}
			break;
		}
	}
	close(fd);
	return true;
}

void ipc_wm_status_parse(const char *kv_text, wm_status_t *st)
{
	memset(st, 0, sizeof(*st));
	st->ws = 1;
	st->bar_height = 38;
	st->bar_visible = true;
	st->brightness = 100;
	st->scrim = 0;
	st->output_count = 1;
	safe_copy(st->layout, sizeof(st->layout), "master-stack");
	safe_copy(st->focused_app, sizeof(st->focused_app), "Desktop");
	if (!kv_text || !*kv_text) return;

	bool explicit_active_out = false;
	bool explicit_active_geom = false;
	const char *p = kv_text;
	while (*p) {
		const char *nl = strchr(p, '\n');
		size_t len = nl ? (size_t)(nl - p) : strlen(p);
		if (len > 0 && p[len - 1] == '\r') len--;
		if (len == 3 && memcmp(p, "END", 3) == 0) break;

		const char *eq = memchr(p, '=', len);
		if (eq) {
			size_t klen = (size_t)(eq - p);
			size_t vlen = len - klen - 1;
			char key[48], val[512];
			if (klen >= sizeof(key)) klen = sizeof(key) - 1;
			if (vlen >= sizeof(val)) vlen = sizeof(val) - 1;
			memcpy(key, p, klen);
			key[klen] = '\0';
			memcpy(val, eq + 1, vlen);
			val[vlen] = '\0';

			if (strcmp(key, "backend") == 0) {
				safe_copy(st->backend, sizeof(st->backend), val);
			} else if (strcmp(key, "ws") == 0) {
				st->ws = atoi(val);
				if (st->ws < 1) st->ws = 1;
				if (st->ws > 10) st->ws = 10;
			} else if (strcmp(key, "ws_occupied") == 0) {
				st->ws_occupied = (uint32_t)strtoul(val, NULL, 10);
			} else if (strcmp(key, "layout") == 0) {
				safe_copy(st->layout, sizeof(st->layout), val);
			} else if (strcmp(key, "theme") == 0) {
				st->theme_light = (strcmp(val, "light") == 0);
			} else if (strcmp(key, "brightness") == 0) {
				st->brightness = atoi(val);
				if (st->brightness < 5) st->brightness = 5;
				if (st->brightness > 100) st->brightness = 100;
			} else if (strcmp(key, "scrim") == 0) {
				st->scrim = atoi(val);
				if (st->scrim < 0) st->scrim = 0;
				if (st->scrim > 100) st->scrim = 100;
			} else if (strcmp(key, "wallpaper") == 0) {
				safe_copy(st->wallpaper, sizeof(st->wallpaper), val);
			} else if (strcmp(key, "bar_height") == 0) {
				int bh = atoi(val);
				if (bh > 0 && bh < 120) st->bar_height = bh;
			} else if (strcmp(key, "bar_visible") == 0) {
				st->bar_visible = (atoi(val) != 0);
			} else if (strcmp(key, "focused_id") == 0) {
				st->focused_id = strtoull(val, NULL, 10);
			} else if (strcmp(key, "focused_app") == 0) {
				safe_copy(st->focused_app, sizeof(st->focused_app),
				          val[0] ? val : "Desktop");
			} else if (strcmp(key, "focused_title") == 0) {
				safe_copy(st->focused_title, sizeof(st->focused_title), val);
			} else if (strcmp(key, "focused_maximized") == 0) {
				st->focused_maximized = (atoi(val) != 0);
			} else if (strcmp(key, "focused_fullscreen") == 0) {
				st->focused_fullscreen = (atoi(val) != 0);
			} else if (strcmp(key, "focused_floating") == 0) {
				st->focused_floating = (atoi(val) != 0);
			} else if (strcmp(key, "focused_minimized") == 0) {
				st->focused_minimized = (atoi(val) != 0);
			} else if (strcmp(key, "window_count") == 0) {
				st->window_count = atoi(val);
			} else if (strcmp(key, "apps_running") == 0) {
				safe_copy(st->apps_running, sizeof(st->apps_running), val);
			} else if (strcmp(key, "output_count") == 0) {
				int oc = atoi(val);
				if (oc >= 1) st->output_count = oc;
			} else if (strcmp(key, "active_output") == 0) {
				safe_copy(st->active_output, sizeof(st->active_output), val);
				if (val[0]) explicit_active_out = true;
			} else if (strcmp(key, "active_output_geom") == 0) {
				int ax = 0, ay = 0, aw = 0, ah = 0;
				if (sscanf(val, "%d,%d,%d,%d", &ax, &ay, &aw, &ah) == 4 &&
				    aw > 0 && ah > 0) {
					st->has_active_output_geom = true;
					explicit_active_geom = true;
					st->active_out_x = ax;
					st->active_out_y = ay;
					st->active_out_w = aw;
					st->active_out_h = ah;
				}
			} else if (strcmp(key, "outputs") == 0) {
				/* Format: NAME:X,Y,W,H:FOCUSED;NAME2:X2,Y2,W2,H2:FOCUSED */
				const char *op = val;
				while (*op) {
					const char *semi = strchr(op, ';');
					size_t elen = semi ? (size_t)(semi - op) : strlen(op);
					char ent[160];
					if (elen >= sizeof(ent)) elen = sizeof(ent) - 1;
					memcpy(ent, op, elen);
					ent[elen] = '\0';
					char *c1 = strchr(ent, ':');
					char *c2 = c1 ? strchr(c1 + 1, ':') : NULL;
					if (c1 && c2) {
						*c1 = '\0';
						*c2 = '\0';
						int ox = 0, oy = 0, ow = 0, oh = 0;
						int foc = atoi(c2 + 1);
						if (sscanf(c1 + 1, "%d,%d,%d,%d", &ox, &oy, &ow, &oh) == 4 &&
						    ow > 0 && oh > 0) {
							if (foc != 0 || !st->has_active_output_geom) {
								if (!explicit_active_out)
									safe_copy(st->active_output, sizeof(st->active_output), ent);
								if (!explicit_active_geom) {
									st->has_active_output_geom = true;
									st->active_out_x = ox;
									st->active_out_y = oy;
									st->active_out_w = ow;
									st->active_out_h = oh;
								}
							}
						}
					}
					if (!semi) break;
					op = semi + 1;
				}
			}
		}

		if (!nl) break;
		p = nl + 1;
	}
}

bool ipc_wm_get_status(wm_status_t *st)
{
	char sock[256];
	char buf[4096];
	ipc_wm_status_parse("", st);
	if (!ipc_find_wm_socket(sock, sizeof(sock)))
		return false;
	if (!unix_exchange(sock, "status", buf, sizeof(buf), true))
		return false;
	ipc_wm_status_parse(buf, st);
	st->connected = true;
	return true;
}

void ipc_wm_windows_parse(const char *kv_text, wm_window_list_t *out)
{
	if (!out) return;
	memset(out, 0, sizeof(*out));
	if (!kv_text || !*kv_text) return;

	const char *p = kv_text;
	while (*p && out->count < WM_MAX_WINDOWS) {
		const char *nl = strchr(p, '\n');
		size_t len = nl ? (size_t)(nl - p) : strlen(p);
		if (len > 0 && p[len - 1] == '\r') len--;
		if (len == 3 && memcmp(p, "END", 3) == 0) break;

		if (len > 0 && strncmp(p, "id=", 3) == 0) {
			char line[512];
			if (len >= sizeof(line)) len = sizeof(line) - 1;
			memcpy(line, p, len);
			line[len] = '\0';

			wm_window_t w;
			memset(&w, 0, sizeof(w));
			unsigned long long wid = 0;
			int foc = 0, min = 0, max = 0, fs = 0, flt = 0;
			char app[64] = "";
			int matched = sscanf(line,
				"id=%llu ws=%d focused=%d minimized=%d maximized=%d fullscreen=%d "
				"floating=%d x=%d y=%d w=%d h=%d app=%63s",
				&wid, &w.ws, &foc, &min, &max, &fs, &flt,
				&w.x, &w.y, &w.w, &w.h, app);
			if (matched >= 11) {
				w.id = (uint64_t)wid;
				w.focused = (foc != 0);
				w.minimized = (min != 0);
				w.maximized = (max != 0);
				w.fullscreen = (fs != 0);
				w.floating = (flt != 0);
				safe_copy(w.app_id, sizeof(w.app_id), app);
				const char *tp = strstr(line, " title=");
				if (tp) safe_copy(w.title, sizeof(w.title), tp + 7);
				out->items[out->count++] = w;
			}
		}

		if (!nl) break;
		p = nl + 1;
	}
}

bool ipc_wm_list_windows(wm_window_list_t *out)
{
	if (!out) return false;
	memset(out, 0, sizeof(*out));
	char sock[256];
	char buf[16384];
	if (!ipc_find_wm_socket(sock, sizeof(sock)))
		return false;
	if (!unix_exchange(sock, "list-windows", buf, sizeof(buf), true))
		return false;
	ipc_wm_windows_parse(buf, out);
	return true;
}

bool ipc_wm_focus_window(uint64_t id)
{
	if (id == 0) return false;
	char cmd[64];
	snprintf(cmd, sizeof(cmd), "focus-window %llu", (unsigned long long)id);
	if (ipc_wm_send_cmd(cmd, NULL, 0))
		return true;
	snprintf(cmd, sizeof(cmd), "focus id %llu", (unsigned long long)id);
	return ipc_wm_send_cmd(cmd, NULL, 0);
}

bool ipc_wm_minimize_window(uint64_t id, const char *mode)
{
	if (id == 0) return false;
	char cmd[64];
	if (mode && *mode)
		snprintf(cmd, sizeof(cmd), "minimize-window %llu %s", (unsigned long long)id, mode);
	else
		snprintf(cmd, sizeof(cmd), "minimize-window %llu", (unsigned long long)id);
	return ipc_wm_send_cmd(cmd, NULL, 0);
}

bool ipc_wm_close_window(uint64_t id)
{
	if (id == 0) return false;
	char cmd[64];
	snprintf(cmd, sizeof(cmd), "close-window %llu", (unsigned long long)id);
	return ipc_wm_send_cmd(cmd, NULL, 0);
}

bool ipc_wm_parse_cursor_pos(const char *reply, int *out_x, int *out_y,
                             int *out_ox, int *out_oy, int *out_ow, int *out_oh)
{
	if (!reply || strncmp(reply, "OK ", 3) != 0)
		return false;
	int x = 0, y = 0, ox = 0, oy = 0, ow = 0, oh = 0;
	if (sscanf(reply, "OK x=%d y=%d ox=%d oy=%d ow=%d oh=%d",
	           &x, &y, &ox, &oy, &ow, &oh) != 6)
		return false;
	if (ow <= 0 || oh <= 0)
		return false;
	if (out_x) *out_x = x;
	if (out_y) *out_y = y;
	if (out_ox) *out_ox = ox;
	if (out_oy) *out_oy = oy;
	if (out_ow) *out_ow = ow;
	if (out_oh) *out_oh = oh;
	return true;
}

bool ipc_wm_get_cursor_pos(int *out_x, int *out_y,
                           int *out_ox, int *out_oy, int *out_ow, int *out_oh)
{
	static char cached_sock[256];
	char reply[128];

	if (cached_sock[0] && unix_exchange(cached_sock, "cursor-pos", reply, sizeof(reply), false)) {
		if (ipc_wm_parse_cursor_pos(reply, out_x, out_y, out_ox, out_oy, out_ow, out_oh))
			return true;
		cached_sock[0] = '\0';
		return false;
	}

	if (!ipc_find_wm_socket(cached_sock, sizeof(cached_sock))) {
		cached_sock[0] = '\0';
		return false;
	}
	if (!unix_exchange(cached_sock, "cursor-pos", reply, sizeof(reply), false)) {
		cached_sock[0] = '\0';
		return false;
	}
	return ipc_wm_parse_cursor_pos(reply, out_x, out_y, out_ox, out_oy, out_ow, out_oh);
}

bool ipc_wm_send_cmd(const char *cmd, char *reply, size_t reply_cap)
{
	char sock[256];
	char tmp[256];
	if (!ipc_find_wm_socket(sock, sizeof(sock)))
		return false;
	char *rb = reply ? reply : tmp;
	size_t rc = reply ? reply_cap : sizeof(tmp);
	if (!unix_exchange(sock, cmd, rb, rc, false))
		return false;
	return strncmp(rb, "OK", 2) == 0;
}

int ipc_wm_subscribe(void)
{
	char sock[256];
	if (!ipc_find_wm_socket(sock, sizeof(sock)))
		return -1;
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;

	struct sockaddr_un sun;
	memset(&sun, 0, sizeof(sun));
	sun.sun_family = AF_UNIX;
	if (strlen(sock) >= sizeof(sun.sun_path)) {
		close(fd);
		return -1;
	}
	safe_copy(sun.sun_path, sizeof(sun.sun_path), sock);

	int fl = fcntl(fd, F_GETFL, 0);
	if (fl >= 0)
		fcntl(fd, F_SETFL, fl | O_NONBLOCK);

	if (connect(fd, (struct sockaddr *)&sun, sizeof(sun)) < 0) {
		if (errno != EINPROGRESS) {
			close(fd);
			return -1;
		}
		struct pollfd pfd = { .fd = fd, .events = POLLOUT };
		int so_err = 0;
		socklen_t sl = sizeof(so_err);
		if (poll(&pfd, 1, 100) <= 0 ||
		    getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &sl) < 0 ||
		    so_err != 0) {
			close(fd);
			return -1;
		}
	}
	ssize_t wr = send(fd, "subscribe\n", 10, MSG_NOSIGNAL | MSG_DONTWAIT);
	if (wr != 10) {
		close(fd);
		return -1;
	}
	return fd;
}

bool ipc_wm_parse_json_push(const char *json, int *out_ws,
                            bool *has_theme, bool *out_theme_light)
{
	if (!json || !out_ws)
		return false;
	*out_ws = 0;
	if (has_theme) *has_theme = false;
	if (out_theme_light) *out_theme_light = false;

	const char *p_ws = strstr(json, "\"ws\":");
	if (!p_ws)
		return false;
	p_ws += 5;
	while (*p_ws == ' ' || *p_ws == '\t')
		p_ws++;
	int ws = atoi(p_ws);
	if (ws < 1 || ws > 10)
		return false;
	*out_ws = ws;

	const char *p_th = strstr(json, "\"theme\":\"");
	if (p_th) {
		p_th += 9;
		if (strncmp(p_th, "light\"", 6) == 0) {
			if (has_theme) *has_theme = true;
			if (out_theme_light) *out_theme_light = true;
		} else if (strncmp(p_th, "dark\"", 5) == 0) {
			if (has_theme) *has_theme = true;
			if (out_theme_light) *out_theme_light = false;
		}
	}
	return true;
}

bool ipc_wm_app_is_running(const wm_status_t *st, const char *app_id)
{
	if (!st || !app_id || !*app_id || !st->apps_running[0])
		return false;
	const char *p = st->apps_running;
	size_t alen = strlen(app_id);
	while (*p) {
		while (*p == ',' || *p == ' ') p++;
		const char *end = p;
		while (*end && *end != ',') end++;
		size_t tlen = (size_t)(end - p);
		while (tlen > 0 && p[tlen - 1] == ' ') tlen--;
		if (tlen == alen && strncasecmp(p, app_id, alen) == 0)
			return true;
		p = end;
	}
	return false;
}

void ipc_shell_socket_path(char *out, size_t cap)
{
	const char *xdg = getenv("XDG_RUNTIME_DIR");
	if (xdg && *xdg) {
		snprintf(out, cap, "%s/curve-shell.sock", xdg);
	} else {
		snprintf(out, cap, "/tmp/curve-shell-%u.sock", (unsigned)getuid());
	}
}

int ipc_shell_listen(void)
{
	char path[256];
	ipc_shell_socket_path(path, sizeof(path));

	/* Check if another daemon is already alive on this socket */
	char probe[64];
	if (path_is_socket(path) && unix_exchange(path, "ping", probe, sizeof(probe), false)) {
		return -2; /* already running */
	}
	unlink(path);

	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (fd < 0) return -1;

	struct sockaddr_un sun;
	memset(&sun, 0, sizeof(sun));
	sun.sun_family = AF_UNIX;
	if (strlen(path) >= sizeof(sun.sun_path)) {
		close(fd);
		return -1;
	}
	safe_copy(sun.sun_path, sizeof(sun.sun_path), path);

	if (bind(fd, (struct sockaddr *)&sun, sizeof(sun)) < 0) {
		close(fd);
		return -1;
	}
	chmod(path, 0600);
	if (listen(fd, 8) < 0) {
		close(fd);
		unlink(path);
		return -1;
	}
	return fd;
}

bool ipc_shell_send(const char *msg, char *reply, size_t reply_cap)
{
	char path[256];
	ipc_shell_socket_path(path, sizeof(path));
	if (!path_is_socket(path)) return false;
	return unix_exchange(path, msg, reply, reply_cap, false);
}

/* Run short-lived command with timeout and capture stdout */
static int run_capture(char *const argv[], char *out, size_t cap, int timeout_ms)
{
	if (out && cap > 0) out[0] = '\0';
	int pfd[2];
	if (pipe(pfd) < 0) return -1;

	pid_t pid = fork();
	if (pid < 0) {
		close(pfd[0]);
		close(pfd[1]);
		return -1;
	}
	if (pid == 0) {
		close(pfd[0]);
		dup2(pfd[1], STDOUT_FILENO);
		int devnull = open("/dev/null", O_WRONLY);
		if (devnull >= 0) {
			dup2(devnull, STDERR_FILENO);
			close(devnull);
		}
		close(pfd[1]);
		execvp(argv[0], argv);
		_exit(127);
	}

	close(pfd[1]);
	fcntl(pfd[0], F_SETFL, O_NONBLOCK);

	size_t total = 0;
	int elapsed = 0;
	while (elapsed < timeout_ms) {
		struct pollfd pf = { .fd = pfd[0], .events = POLLIN };
		int r = poll(&pf, 1, 25);
		elapsed += 25;
		if (r > 0 && (pf.revents & (POLLIN | POLLHUP))) {
			char tmp[256];
			ssize_t n = read(pfd[0], tmp, sizeof(tmp));
			if (n <= 0) break;
			if (out && cap > 1 && total + 1 < cap) {
				size_t copy = (size_t)n;
				if (total + copy >= cap) copy = cap - 1 - total;
				memcpy(out + total, tmp, copy);
				total += copy;
				out[total] = '\0';
			}
		} else if (r < 0 && errno != EINTR) {
			break;
		}
	}
	close(pfd[0]);

	int status = 0;
	pid_t w = waitpid(pid, &status, WNOHANG);
	if (w == 0) {
		/* Give it a tiny grace window, then reap cleanly */
		struct timespec ts = { .tv_sec = 0, .tv_nsec = 20000000 };
		nanosleep(&ts, NULL);
		w = waitpid(pid, &status, WNOHANG);
		if (w == 0) {
			kill(pid, SIGTERM);
			waitpid(pid, &status, 0);
			return -1;
		}
	}
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static const char *find_hotkey_bin(void)
{
	if (access("/usr/bin/curve-hotkey", X_OK) == 0)
		return "/usr/bin/curve-hotkey";
	if (access("/usr/lib/curvewm/curve-hotkey", X_OK) == 0)
		return "/usr/lib/curvewm/curve-hotkey";
	return "curve-hotkey";
}

static const char *find_logout_bin(void)
{
	if (access("/usr/bin/curve-logout", X_OK) == 0)
		return "/usr/bin/curve-logout";
	return "curve-logout";
}

void ipc_spawn_cmd(const char *shell_cmd)
{
	if (!shell_cmd || !*shell_cmd) return;
	pid_t pid = fork();
	if (pid < 0) return;
	if (pid == 0) {
		setsid();
		pid_t pid2 = fork();
		if (pid2 == 0) {
			int devnull = open("/dev/null", O_RDWR);
			if (devnull >= 0) {
				dup2(devnull, STDIN_FILENO);
				dup2(devnull, STDOUT_FILENO);
				dup2(devnull, STDERR_FILENO);
				if (devnull > 2) close(devnull);
			}
			execl("/bin/sh", "sh", "-c", shell_cmd, (char *)NULL);
			_exit(127);
		}
		_exit(0);
	}
	waitpid(pid, NULL, 0);
}

void ipc_spawn_terminal_tool(const char *tool_cmd)
{
	char cmd[256];
	if (getenv("WAYLAND_DISPLAY") != NULL && access("/usr/bin/foot", X_OK) == 0) {
		snprintf(cmd, sizeof(cmd), "foot -e %s", tool_cmd);
	} else if (access("/usr/bin/st", X_OK) == 0) {
		snprintf(cmd, sizeof(cmd), "st -e %s", tool_cmd);
	} else {
		snprintf(cmd, sizeof(cmd), "foot -e %s", tool_cmd);
	}
	ipc_spawn_cmd(cmd);
}

void ipc_run_hotkey(const char *arg1, const char *arg2)
{
	const char *bin = find_hotkey_bin();
	char cmd[256];
	if (arg2 && *arg2)
		snprintf(cmd, sizeof(cmd), "%s %s %s", bin, arg1, arg2);
	else
		snprintf(cmd, sizeof(cmd), "%s %s", bin, arg1);
	ipc_spawn_cmd(cmd);
}

void ipc_run_logout(const char *action)
{
	const char *bin = find_logout_bin();
	char cmd[192];
	snprintf(cmd, sizeof(cmd), "%s %s", bin, action ? action : "logout");
	ipc_spawn_cmd(cmd);
}

static void trim_right(char *s)
{
	size_t n = strlen(s);
	while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' '))
		s[--n] = '\0';
}

void ipc_quick_state_refresh(quick_state_t *qs, const wm_status_t *wm)
{
	memset(qs, 0, sizeof(*qs));

	/* User & kernel info */
	const char *user = getenv("USER");
	if (!user || !*user) {
		struct passwd *pw = getpwuid(getuid());
		user = pw ? pw->pw_name : "curve";
	}
	safe_copy(qs->username, sizeof(qs->username), user);

	struct utsname uts;
	if (uname(&uts) == 0) {
		snprintf(qs->kernel_rel, sizeof(qs->kernel_rel), "%s %s", uts.sysname, uts.release);
	} else {
		safe_copy(qs->kernel_rel, sizeof(qs->kernel_rel), "Linux curve");
	}

	/* Wi-Fi radio via curvenet */
	char buf[512];
	char *wifi_argv[] = { "curvenet", "radio", "wifi", NULL };
	if (run_capture(wifi_argv, buf, sizeof(buf), 250) == 0) {
		trim_right(buf);
		if (strcmp(buf, "on") == 0) {
			qs->wifi_on = true;
			qs->wifi_avail = true;
			safe_copy(qs->wifi_sub, sizeof(qs->wifi_sub), "Enabled");
		} else if (strcmp(buf, "off") == 0) {
			qs->wifi_on = false;
			qs->wifi_avail = true;
			safe_copy(qs->wifi_sub, sizeof(qs->wifi_sub), "Off");
		} else {
			qs->wifi_on = false;
			qs->wifi_avail = false;
			safe_copy(qs->wifi_sub, sizeof(qs->wifi_sub), buf[0] ? buf : "Unavailable");
		}
	} else {
		safe_copy(qs->wifi_sub, sizeof(qs->wifi_sub), "NetUI");
	}

	/* Bluetooth radio via curvenet */
	char *bt_argv[] = { "curvenet", "radio", "bt", NULL };
	if (run_capture(bt_argv, buf, sizeof(buf), 250) == 0) {
		trim_right(buf);
		if (strcmp(buf, "on") == 0) {
			qs->bt_on = true;
			qs->bt_avail = true;
			safe_copy(qs->bt_sub, sizeof(qs->bt_sub), "Enabled");
		} else if (strcmp(buf, "off") == 0) {
			qs->bt_on = false;
			qs->bt_avail = true;
			safe_copy(qs->bt_sub, sizeof(qs->bt_sub), "Off");
		} else {
			qs->bt_on = false;
			qs->bt_avail = false;
			safe_copy(qs->bt_sub, sizeof(qs->bt_sub), buf[0] ? buf : "Off");
		}
	} else {
		safe_copy(qs->bt_sub, sizeof(qs->bt_sub), "BTTUI");
	}

	/* Firewall via curvenet firewall status */
	char *fw_argv[] = { "curvenet", "firewall", "status", NULL };
	if (run_capture(fw_argv, buf, sizeof(buf), 250) == 0) {
		if (strstr(buf, "Firewall : ON") != NULL) {
			qs->fw_on = true;
			qs->fw_avail = true;
			safe_copy(qs->fw_sub, sizeof(qs->fw_sub), "Active");
		} else if (strstr(buf, "Firewall : OFF") != NULL) {
			qs->fw_on = false;
			qs->fw_avail = true;
			safe_copy(qs->fw_sub, sizeof(qs->fw_sub), "Off");
		} else {
			qs->fw_on = false;
			qs->fw_avail = false;
			safe_copy(qs->fw_sub, sizeof(qs->fw_sub), "N/A");
		}
	} else {
		safe_copy(qs->fw_sub, sizeof(qs->fw_sub), "Off");
	}

	/* Quiet / Do Not Disturb via makoctl mode */
	char *mako_argv[] = { "makoctl", "mode", NULL };
	if (run_capture(mako_argv, buf, sizeof(buf), 200) == 0 &&
	    strstr(buf, "do-not-disturb") != NULL) {
		qs->dnd_on = true;
		safe_copy(qs->dnd_sub, sizeof(qs->dnd_sub), "Silenced");
	} else {
		qs->dnd_on = false;
		safe_copy(qs->dnd_sub, sizeof(qs->dnd_sub), "Alerts on");
	}

	/* Volume via curve-hotkey vol-get ("<0..100> <muted|unmuted>") */
	qs->vol_pct = 65;
	qs->vol_muted = false;
	const char *hk = find_hotkey_bin();
	char *vol_argv[] = { (char *)hk, "vol-get", NULL };
	if (run_capture(vol_argv, buf, sizeof(buf), 250) == 0 && buf[0]) {
		int v = 0;
		char mstate[32] = "";
		if (sscanf(buf, "%d %31s", &v, mstate) >= 1) {
			if (v < 0) v = 0;
			if (v > 100) v = 100;
			qs->vol_pct = v;
			qs->vol_muted = (strcmp(mstate, "muted") == 0);
		}
	}

	/* Monitor Brightness via curve-hotkey bright-get ("<5..100> <sysfs|ddcci|gamma|hw>"),
	 * falling back to compositor output brightness (NEVER wallpaper scrim!). */
	char *br_argv[] = { (char *)hk, "bright-get", NULL };
	int parsed_b = 0;
	if (run_capture(br_argv, buf, sizeof(buf), 250) == 0 &&
	    sscanf(buf, "%d", &parsed_b) == 1 && parsed_b > 0) {
		if (parsed_b < 5) parsed_b = 5;
		if (parsed_b > 100) parsed_b = 100;
		qs->bright_pct = parsed_b;
		qs->bright_hw = true;
	} else {
		int b = (wm && wm->brightness >= 5 && wm->brightness <= 100) ? wm->brightness : 100;
		qs->bright_pct = b;
		qs->bright_hw = true;
	}
}

void ipc_toggle_wifi(quick_state_t *qs)
{
	const char *target = qs->wifi_on ? "off" : "on";
	char *argv[] = { "curvenet", "radio", "wifi", (char *)target, NULL };
	char out[128];
	if (run_capture(argv, out, sizeof(out), 300) != 0) {
		char *dargv[] = { "doas", "-n", "curvenet", "radio", "wifi", (char *)target, NULL };
		run_capture(dargv, out, sizeof(out), 300);
	}
	qs->wifi_on = !qs->wifi_on;
	safe_copy(qs->wifi_sub, sizeof(qs->wifi_sub), qs->wifi_on ? "Enabled" : "Off");
}

void ipc_toggle_bt(quick_state_t *qs)
{
	const char *target = qs->bt_on ? "off" : "on";
	char *argv[] = { "curvenet", "radio", "bt", (char *)target, NULL };
	char out[128];
	if (run_capture(argv, out, sizeof(out), 300) != 0) {
		char *dargv[] = { "doas", "-n", "curvenet", "radio", "bt", (char *)target, NULL };
		run_capture(dargv, out, sizeof(out), 300);
	}
	qs->bt_on = !qs->bt_on;
	safe_copy(qs->bt_sub, sizeof(qs->bt_sub), qs->bt_on ? "Enabled" : "Off");
}

void ipc_toggle_firewall(quick_state_t *qs)
{
	const char *target = qs->fw_on ? "disable" : "enable";
	char *argv[] = { "curvenet", "firewall", (char *)target, NULL };
	char out[128];
	int rc = run_capture(argv, out, sizeof(out), 350);
	if (rc != 0) {
		char *dargv[] = { "doas", "-n", "curvenet", "firewall", (char *)target, NULL };
		rc = run_capture(dargv, out, sizeof(out), 350);
	}
	if (rc == 0) {
		qs->fw_on = !qs->fw_on;
		safe_copy(qs->fw_sub, sizeof(qs->fw_sub), qs->fw_on ? "Active" : "Off");
	} else {
		/* Non-root without passwordless doas: open interactive netui firewall screen */
		ipc_spawn_terminal_tool("netui firewall");
	}
}

void ipc_toggle_dnd(quick_state_t *qs)
{
	char *argv[] = { "makoctl", "mode", "-t", "do-not-disturb", NULL };
	char out[128];
	run_capture(argv, out, sizeof(out), 250);
	qs->dnd_on = !qs->dnd_on;
	safe_copy(qs->dnd_sub, sizeof(qs->dnd_sub), qs->dnd_on ? "Silenced" : "Alerts on");
}

void ipc_set_volume(quick_state_t *qs, int pct)
{
	if (pct < 0) pct = 0;
	if (pct > 100) pct = 100;
	qs->vol_pct = pct;
	if (pct > 0) qs->vol_muted = false;
	char num[16];
	snprintf(num, sizeof(num), "%d", pct);
	ipc_run_hotkey("vol-set", num);
}

void ipc_toggle_mute(quick_state_t *qs)
{
	qs->vol_muted = !qs->vol_muted;
	ipc_run_hotkey("vol-mute", NULL);
}

void ipc_set_brightness(quick_state_t *qs, wm_status_t *wm, int pct)
{
	if (pct < 5) pct = 5;
	if (pct > 100) pct = 100;
	qs->bright_pct = pct;
	qs->bright_hw = true;
	if (wm) wm->brightness = pct;

	if (access("/usr/bin/curve-hotkey", X_OK) == 0 ||
	    access("/usr/lib/curvewm/curve-hotkey", X_OK) == 0) {
		char num[16];
		snprintf(num, sizeof(num), "%d", pct);
		ipc_run_hotkey("bright-set", num);
	} else {
		char cmd[48];
		snprintf(cmd, sizeof(cmd), "brightness %d", pct);
		if (!ipc_wm_send_cmd(cmd, NULL, 0)) {
			char num[16];
			snprintf(num, sizeof(num), "%d", pct);
			ipc_run_hotkey("bright-set", num);
		}
	}
}

void ipc_toggle_theme(wm_status_t *wm)
{
	if (wm) wm->theme_light = !wm->theme_light;
	if (access("/usr/bin/curve-theme", X_OK) == 0) {
		ipc_spawn_cmd("/usr/bin/curve-theme toggle");
	} else {
		if (!ipc_wm_send_cmd("theme toggle", NULL, 0))
			ipc_spawn_cmd("curvewm-ctl theme toggle");
	}
}

bool ipc_get_current_wallpaper(const wm_status_t *wm, char *out, size_t cap)
{
	if (!out || cap == 0) return false;
	out[0] = '\0';
	if (wm && wm->wallpaper[0]) {
		safe_copy(out, cap, wm->wallpaper);
		return true;
	}
	const char *home = getenv("HOME");
	if (home && *home) {
		char cfg[512];
		snprintf(cfg, sizeof(cfg), "%s/.config/curve/wallpaper", home);
		FILE *fp = fopen(cfg, "r");
		if (fp) {
			char line[512];
			if (fgets(line, sizeof(line), fp)) {
				trim_right(line);
				if (line[0]) {
					safe_copy(out, cap, line);
					fclose(fp);
					return true;
				}
			}
			fclose(fp);
		}
	}
	if (access("/usr/share/backgrounds/curve/default.jpg", R_OK) == 0) {
		safe_copy(out, cap, "/usr/share/backgrounds/curve/default.jpg");
		return true;
	}
	return false;
}

static void spawn_argv_bg(char *const argv[])
{
	pid_t pid = fork();
	if (pid < 0) return;
	if (pid == 0) {
		setsid();
		pid_t pid2 = fork();
		if (pid2 == 0) {
			int devnull = open("/dev/null", O_RDWR);
			if (devnull >= 0) {
				dup2(devnull, STDIN_FILENO);
				dup2(devnull, STDOUT_FILENO);
				dup2(devnull, STDERR_FILENO);
				if (devnull > 2) close(devnull);
			}
			execvp(argv[0], argv);
			_exit(127);
		}
		_exit(0);
	}
	waitpid(pid, NULL, 0);
}

bool ipc_apply_wallpaper(wm_status_t *wm, const char *path)
{
	if (!path || !*path) return false;
	if (wm) safe_copy(wm->wallpaper, sizeof(wm->wallpaper), path);

	const char *home = getenv("HOME");
	if (home && *home) {
		char dir1[512], dir2[512], cfg[512];
		snprintf(dir1, sizeof(dir1), "%s/.config", home);
		snprintf(dir2, sizeof(dir2), "%s/.config/curve", home);
		snprintf(cfg, sizeof(cfg), "%s/.config/curve/wallpaper", home);
		mkdir(dir1, 0755);
		mkdir(dir2, 0755);
		FILE *fp = fopen(cfg, "w");
		if (fp) {
			fprintf(fp, "%s\n", path);
			fclose(fp);
		}
	}

	char cmd[768];
	snprintf(cmd, sizeof(cmd), "wallpaper %s", path);
	if (!ipc_wm_send_cmd(cmd, NULL, 0)) {
		char *argv[] = { "curvewm-ctl", "wallpaper", (char *)path, NULL };
		spawn_argv_bg(argv);
	}
	return true;
}
