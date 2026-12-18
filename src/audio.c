/* SPDX-License-Identifier: 0BSD */
/*
 * audio.c - Speaker / microphone model for the Quick Settings panel.
 *
 * See audio.h.  Everything here is either a pure text parser or a thin
 * wrapper that runs pactl (wpctl as fallback) through a replaceable runner.
 */
#include "audio.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define RUN_TIMEOUT_MS   1500
#define LIST_BUF_SIZE    (256 * 1024)
#define SHORT_BUF_SIZE   (16 * 1024)
#define WAKE_STEP_MS     100
#define WAKE_MAX_MS      1500
#define VOL_MAX_PCT      150
#define MAX_ARGS         16

/* ------------------------------------------------------------------ */
/* Small string helpers                                               */
/* ------------------------------------------------------------------ */

/* A non-terminated slice of the input text. */
typedef struct span {
	const char *s;
	size_t len;
} span_t;

static void span_copy(char *dst, size_t cap, span_t v)
{
	if (!cap)
		return;
	size_t n = v.len < cap - 1 ? v.len : cap - 1;
	memcpy(dst, v.s, n);
	dst[n] = '\0';
}

static bool span_eq(span_t v, const char *str)
{
	size_t n = strlen(str);
	return v.len == n && memcmp(v.s, str, n) == 0;
}

static bool span_starts(span_t v, const char *pfx)
{
	size_t n = strlen(pfx);
	return v.len >= n && memcmp(v.s, pfx, n) == 0;
}

static span_t span_trim(span_t v)
{
	while (v.len && (*v.s == ' ' || *v.s == '\t')) {
		v.s++;
		v.len--;
	}
	while (v.len && (v.s[v.len - 1] == ' ' || v.s[v.len - 1] == '\t'))
		v.len--;
	return v;
}

/* Parse a leading (optionally signed) decimal integer; returns def if none. */
static int span_int(span_t v, int def)
{
	v = span_trim(v);
	size_t i = 0;
	bool neg = false;
	if (i < v.len && (v.s[i] == '-' || v.s[i] == '+'))
		neg = v.s[i++] == '-';
	if (i >= v.len || v.s[i] < '0' || v.s[i] > '9')
		return def;
	long n = 0;
	for (; i < v.len && v.s[i] >= '0' && v.s[i] <= '9'; i++)
		if (n < 1000000000L)
			n = n * 10 + (v.s[i] - '0');
	return (int)(neg ? -n : n);
}

/* Find needle inside v; returns offset or -1. */
static long span_find(span_t v, const char *needle)
{
	size_t n = strlen(needle);
	if (n > v.len)
		return -1;
	for (size_t i = 0; i + n <= v.len; i++)
		if (memcmp(v.s + i, needle, n) == 0)
			return (long)i;
	return -1;
}

static span_t span_from(span_t v, size_t off)
{
	span_t r = { v.s + off, off < v.len ? v.len - off : 0 };
	return r;
}

static bool str_ends(const char *s, const char *sfx)
{
	size_t a = strlen(s), b = strlen(sfx);
	return a >= b && strcmp(s + a - b, sfx) == 0;
}

static void str_copy(char *dst, size_t cap, const char *src)
{
	snprintf(dst, cap, "%s", src ? src : "");
}

/*
 * Line iterator.  Returns false at end of text.  The line excludes the
 * newline and any trailing '\r'; *indent receives the leading tab count.
 */
static bool next_line(const char **cur, span_t *line, int *indent)
{
	const char *p = *cur;
	if (!p || !*p)
		return false;
	const char *e = strchr(p, '\n');
	size_t len = e ? (size_t)(e - p) : strlen(p);
	*cur = e ? e + 1 : p + len;
	if (len && p[len - 1] == '\r')
		len--;
	int tabs = 0;
	while ((size_t)tabs < len && p[tabs] == '\t')
		tabs++;
	line->s = p;
	line->len = len;
	*indent = tabs;
	return true;
}

/* "Key: value" field on a line (after leading tabs). */
static bool line_field(span_t line, const char *key, span_t *val)
{
	span_t t = span_trim(line);
	if (!span_starts(t, key))
		return false;
	*val = span_trim(span_from(t, strlen(key)));
	return true;
}

/* Property line:  key = "value"  */
static bool line_prop(span_t line, span_t *key, span_t *val)
{
	span_t t = span_trim(line);
	long eq = span_find(t, " = ");
	if (eq <= 0)
		return false;
	key->s = t.s;
	key->len = (size_t)eq;
	span_t v = span_trim(span_from(t, (size_t)eq + 3));
	if (v.len >= 2 && v.s[0] == '"' && v.s[v.len - 1] == '"') {
		v.s++;
		v.len -= 2;
	}
	*val = v;
	return true;
}

/* First "NN%" on a volume line, clamped to 0..VOL_MAX_PCT. */
static int first_percent(span_t v)
{
	long pct = span_find(v, "%");
	if (pct <= 0)
		return 0;
	size_t i = (size_t)pct;
	while (i > 0 && v.s[i - 1] >= '0' && v.s[i - 1] <= '9')
		i--;
	int n = span_int(span_from(v, i), 0);
	if (n < 0)
		n = 0;
	if (n > VOL_MAX_PCT)
		n = VOL_MAX_PCT;
	return n;
}

/* ------------------------------------------------------------------ */
/* pactl list sinks / sources                                         */
/* ------------------------------------------------------------------ */

static void device_init(audio_device_t *d)
{
	memset(d, 0, sizeof(*d));
	d->card = -1;
	d->wp_id = -1;
	d->device_id = -1;
}

static void device_flush(audio_device_t *d, bool monitor, audio_dir_t dir,
                         audio_device_t *list, int *count)
{
	if (!d->name[0])
		return;
	if (dir == AUDIO_INPUT && (monitor || str_ends(d->name, ".monitor")))
		return;
	if (*count >= AUDIO_MAX_DEVICES)
		return;
	list[(*count)++] = *d;
}

int audio_parse_devices(const char *text, audio_dir_t dir, audio_state_t *as)
{
	if (!as)
		return 0;
	audio_device_t *list = dir == AUDIO_OUTPUT ? as->sinks : as->sources;
	int *count = dir == AUDIO_OUTPUT ? &as->sink_count : &as->source_count;
	const char *header = dir == AUDIO_OUTPUT ? "Sink #" : "Source #";
	*count = 0;

	audio_device_t cur;
	bool in_block = false, monitor = false;
	span_t line, v, key;
	int indent;
	const char *p = text;

	device_init(&cur);
	while (next_line(&p, &line, &indent)) {
		if (indent == 0 && line.len) {
			if (in_block)
				device_flush(&cur, monitor, dir, list, count);
			in_block = span_starts(line, header);
			monitor = false;
			device_init(&cur);
			continue;
		}
		if (!in_block)
			continue;
		if (indent == 1) {
			if (line_field(line, "Name:", &v))
				span_copy(cur.name, sizeof(cur.name), v);
			else if (line_field(line, "Description:", &v))
				span_copy(cur.desc, sizeof(cur.desc), v);
			else if (line_field(line, "Mute:", &v))
				cur.muted = span_starts(v, "yes");
			else if (line_field(line, "Volume:", &v))
				cur.vol_pct = first_percent(v);
			else if (line_field(line, "Monitor of Sink:", &v))
				monitor = v.len && !span_eq(v, "n/a");
		} else if (indent == 2 && line_prop(line, &key, &v)) {
			if (span_eq(key, "device.name"))
				span_copy(cur.card_name, sizeof(cur.card_name), v);
			else if (span_eq(key, "device.id"))
				cur.device_id = span_int(v, -1);
			else if (span_eq(key, "device.class") && span_eq(v, "monitor"))
				monitor = true;
		}
	}
	if (in_block)
		device_flush(&cur, monitor, dir, list, count);
	return *count;
}

/* ------------------------------------------------------------------ */
/* pactl list cards                                                   */
/* ------------------------------------------------------------------ */

/*
 * Profile line:
 *   output:analog-stereo: Analog Stereo Output (sinks: 1, sources: 0, priority: 6500, available: no)
 * The name itself contains ':' so it ends at the first ": ".
 */
static bool parse_profile(span_t line, audio_profile_t *pr)
{
	span_t t = span_trim(line);
	long colon = span_find(t, ": ");
	if (colon <= 0)
		return false;
	memset(pr, 0, sizeof(*pr));
	pr->available = true;
	span_t name = { t.s, (size_t)colon };
	span_copy(pr->name, sizeof(pr->name), name);

	span_t rest = span_from(t, (size_t)colon + 2);
	long paren = span_find(rest, " (sinks: ");
	span_t desc = rest;
	if (paren >= 0) {
		desc.len = (size_t)paren;
		span_t info = span_from(rest, (size_t)paren);
		long o;
		if ((o = span_find(info, "sinks: ")) >= 0)
			pr->sinks = span_int(span_from(info, (size_t)o + 7), 0);
		if ((o = span_find(info, "sources: ")) >= 0)
			pr->sources = span_int(span_from(info, (size_t)o + 9), 0);
		if ((o = span_find(info, "priority: ")) >= 0)
			pr->priority = span_int(span_from(info, (size_t)o + 10), 0);
		if ((o = span_find(info, "available: ")) >= 0)
			pr->available = span_starts(span_from(info, (size_t)o + 11), "yes");
	}
	span_copy(pr->desc, sizeof(pr->desc), span_trim(desc));
	return true;
}

enum card_section { SEC_NONE, SEC_PROPS, SEC_PROFILES };

static void card_flush(audio_card_t *c, const char *alsa_name, audio_state_t *as)
{
	if (!c->name[0] || as->card_count >= AUDIO_MAX_CARDS)
		return;
	if (!c->desc[0])
		str_copy(c->desc, sizeof(c->desc), alsa_name[0] ? alsa_name : c->name);
	as->cards[as->card_count++] = *c;
}

int audio_parse_cards(const char *text, audio_state_t *as)
{
	if (!as)
		return 0;
	as->card_count = 0;

	/* audio_card_t is large; keep the work copy off the stack. */
	audio_card_t *cur = calloc(1, sizeof(*cur));
	if (!cur)
		return 0;
	char alsa_name[96] = "";
	bool in_block = false;
	enum card_section sec = SEC_NONE;
	span_t line, v, key;
	int indent;
	const char *p = text;

	while (next_line(&p, &line, &indent)) {
		if (indent == 0 && line.len) {
			if (in_block)
				card_flush(cur, alsa_name, as);
			in_block = span_starts(line, "Card #");
			memset(cur, 0, sizeof(*cur));
			cur->object_id = -1;
			alsa_name[0] = '\0';
			sec = SEC_NONE;
			if (in_block)
				cur->index = span_int(span_from(line, 6), -1);
			continue;
		}
		if (!in_block)
			continue;
		if (indent == 1) {
			sec = SEC_NONE;
			if (line_field(line, "Name:", &v))
				span_copy(cur->name, sizeof(cur->name), v);
			else if (line_field(line, "Active Profile:", &v))
				span_copy(cur->active, sizeof(cur->active), v);
			else if (span_eq(span_trim(line), "Properties:"))
				sec = SEC_PROPS;
			else if (span_eq(span_trim(line), "Profiles:"))
				sec = SEC_PROFILES;
		} else if (indent == 2 && sec == SEC_PROPS && line_prop(line, &key, &v)) {
			if (span_eq(key, "device.description"))
				span_copy(cur->desc, sizeof(cur->desc), v);
			else if (span_eq(key, "alsa.card_name"))
				span_copy(alsa_name, sizeof(alsa_name), v);
			else if (span_eq(key, "object.id"))
				cur->object_id = span_int(v, -1);
		} else if (indent == 2 && sec == SEC_PROFILES &&
		           cur->profile_count < AUDIO_MAX_PROFILES) {
			if (parse_profile(line, &cur->profiles[cur->profile_count]))
				cur->profile_count++;
		}
	}
	if (in_block)
		card_flush(cur, alsa_name, as);
	free(cur);
	return as->card_count;
}

/* ------------------------------------------------------------------ */
/* pactl info                                                         */
/* ------------------------------------------------------------------ */

void audio_parse_info(const char *text, audio_state_t *as)
{
	if (!as)
		return;
	as->default_sink[0] = '\0';
	as->default_source[0] = '\0';
	span_t line, v;
	int indent;
	const char *p = text;
	while (next_line(&p, &line, &indent)) {
		if (line_field(line, "Default Sink:", &v))
			span_copy(as->default_sink, sizeof(as->default_sink), v);
		else if (line_field(line, "Default Source:", &v))
			span_copy(as->default_source, sizeof(as->default_source), v);
	}
}

/* ------------------------------------------------------------------ */
/* wpctl status                                                       */
/* ------------------------------------------------------------------ */

/* Skip the tree drawing ("├─", "│", "└─" are UTF-8, all bytes >= 0x80). */
static span_t strip_tree(span_t v)
{
	while (v.len && (*v.s == ' ' || *v.s == '\t' || (unsigned char)*v.s >= 0x80)) {
		v.s++;
		v.len--;
	}
	return v;
}

/* "0.40" -> 40, locale independent. */
static int decimal_pct(span_t v)
{
	v = span_trim(v);
	int whole = 0, frac = 0, digits = 0;
	size_t i = 0;
	for (; i < v.len && v.s[i] >= '0' && v.s[i] <= '9'; i++)
		whole = whole * 10 + (v.s[i] - '0');
	if (i < v.len && v.s[i] == '.') {
		for (i++; i < v.len && v.s[i] >= '0' && v.s[i] <= '9'; i++) {
			if (digits < 3) {
				frac = frac * 10 + (v.s[i] - '0');
				digits++;
			}
		}
	}
	while (digits < 3) {
		frac *= 10;
		digits++;
	}
	int pct = whole * 100 + (frac + 5) / 10;
	return pct > VOL_MAX_PCT ? VOL_MAX_PCT : pct;
}

/* "*   58. Elgato Wave 3 Analog Stereo         [vol: 0.40 MUTED]" */
static bool parse_wpctl_node(span_t t, audio_device_t *d, bool *is_default)
{
	*is_default = false;
	if (t.len && *t.s == '*') {
		*is_default = true;
		t = span_trim(span_from(t, 1));
	}
	long dot = span_find(t, ". ");
	if (dot <= 0)
		return false;
	for (long i = 0; i < dot; i++)
		if (t.s[i] < '0' || t.s[i] > '9')
			return false;
	device_init(d);
	d->wp_id = span_int(t, -1);

	span_t rest = span_from(t, (size_t)dot + 2);
	span_t name = rest;
	long br = span_find(rest, "[vol:");
	if (br >= 0) {
		name.len = (size_t)br;
		span_t vol = span_from(rest, (size_t)br + 5);
		d->vol_pct = decimal_pct(vol);
		d->muted = span_find(vol, "MUTED") >= 0;
	}
	name = span_trim(name);
	span_copy(d->name, sizeof(d->name), name);
	span_copy(d->desc, sizeof(d->desc), name);
	return d->name[0] != '\0';
}

int audio_parse_wpctl_status(const char *text, audio_state_t *as)
{
	if (!as)
		return 0;
	as->have_pactl = false;
	as->sink_count = as->source_count = as->card_count = 0;
	as->default_sink[0] = as->default_source[0] = '\0';

	enum { W_NONE, W_SINKS, W_SOURCES } sec = W_NONE;
	bool in_audio = false;
	span_t line;
	int indent;
	const char *p = text;

	while (next_line(&p, &line, &indent)) {
		if (line.len && line.s[0] != ' ' && line.s[0] != '\t') {
			/* Top-level heading: "Audio", "Video", "Settings", ... */
			in_audio = span_eq(span_trim(line), "Audio");
			sec = W_NONE;
			continue;
		}
		if (!in_audio)
			continue;
		span_t t = span_trim(strip_tree(line));
		if (!t.len)
			continue;
		if (t.s[t.len - 1] == ':') {
			sec = span_eq(t, "Sinks:") ? W_SINKS :
			      span_eq(t, "Sources:") ? W_SOURCES : W_NONE;
			continue;
		}
		if (sec == W_NONE)
			continue;

		audio_device_t d;
		bool def;
		if (!parse_wpctl_node(t, &d, &def))
			continue;
		audio_device_t *list = sec == W_SINKS ? as->sinks : as->sources;
		int *count = sec == W_SINKS ? &as->sink_count : &as->source_count;
		if (*count >= AUDIO_MAX_DEVICES)
			continue;
		if (def) {
			char *dst = sec == W_SINKS ? as->default_sink : as->default_source;
			str_copy(dst, sizeof(as->default_sink), d.name);
		}
		list[(*count)++] = d;
	}
	return as->sink_count + as->source_count;
}

/* ------------------------------------------------------------------ */
/* Linking and queries                                                */
/* ------------------------------------------------------------------ */

static int find_card_by_name(const audio_state_t *as, const char *name)
{
	for (int i = 0; i < as->card_count; i++)
		if (strcmp(as->cards[i].name, name) == 0)
			return i;
	return -1;
}

/*
 * Last-resort match by naming convention: "alsa_output.X.profile" or
 * "alsa_input.X.profile" belongs to card "alsa_card.X".
 */
static int find_card_by_node_name(const audio_state_t *as, const char *node)
{
	static const char *const pfx[] = { "alsa_output.", "alsa_input." };
	const char *id = NULL;
	for (size_t k = 0; k < sizeof(pfx) / sizeof(pfx[0]) && !id; k++)
		if (strncmp(node, pfx[k], strlen(pfx[k])) == 0)
			id = node + strlen(pfx[k]);
	if (!id)
		return -1;
	for (int i = 0; i < as->card_count; i++) {
		const char *cn = as->cards[i].name;
		if (strncmp(cn, "alsa_card.", 10) != 0)
			continue;
		size_t n = strlen(cn + 10);
		if (n && strncmp(id, cn + 10, n) == 0 && id[n] == '.')
			return i;
	}
	return -1;
}

static void link_device(audio_state_t *as, audio_device_t *d, const char *def)
{
	d->card = -1;
	if (d->card_name[0])
		d->card = find_card_by_name(as, d->card_name);
	if (d->card < 0 && d->device_id >= 0) {
		for (int i = 0; i < as->card_count; i++)
			if (as->cards[i].object_id == d->device_id)
				d->card = i;
	}
	if (d->card < 0)
		d->card = find_card_by_node_name(as, d->name);
	if (d->card >= 0)
		str_copy(d->card_name, sizeof(d->card_name), as->cards[d->card].name);
	d->is_default = def[0] && strcmp(d->name, def) == 0;
}

void audio_link(audio_state_t *as)
{
	if (!as)
		return;
	for (int i = 0; i < as->sink_count; i++)
		link_device(as, &as->sinks[i], as->default_sink);
	for (int i = 0; i < as->source_count; i++)
		link_device(as, &as->sources[i], as->default_source);
}

int audio_default_index(const audio_state_t *as, audio_dir_t dir)
{
	if (!as)
		return -1;
	const audio_device_t *list = dir == AUDIO_OUTPUT ? as->sinks : as->sources;
	int count = dir == AUDIO_OUTPUT ? as->sink_count : as->source_count;
	const char *def = dir == AUDIO_OUTPUT ? as->default_sink : as->default_source;
	for (int i = 0; i < count; i++)
		if (list[i].is_default || (def[0] && strcmp(list[i].name, def) == 0))
			return i;
	return count > 0 ? 0 : -1;
}

bool audio_profile_matches(const audio_profile_t *p, audio_dir_t dir)
{
	if (!p)
		return false;
	return dir == AUDIO_OUTPUT ? p->sinks > 0 : p->sources > 0;
}

/* Best of the matching profiles with the given pro-audio policy. */
static int best_matching(const audio_card_t *c, audio_dir_t dir, bool allow_pro,
                         bool need_available)
{
	int best = -1;
	for (int i = 0; i < c->profile_count; i++) {
		const audio_profile_t *p = &c->profiles[i];
		if (!audio_profile_matches(p, dir))
			continue;
		if (!allow_pro && strcmp(p->name, "pro-audio") == 0)
			continue;
		if (need_available && !p->available)
			continue;
		if (best < 0 || p->priority > c->profiles[best].priority)
			best = i;
	}
	return best;
}

int audio_card_best_profile(const audio_card_t *c, audio_dir_t dir)
{
	if (!c)
		return -1;
	/* pro-audio only counts when it is the only matching profile. */
	bool allow_pro = best_matching(c, dir, false, false) < 0;
	int best = best_matching(c, dir, allow_pro, true);
	if (best < 0)
		best = best_matching(c, dir, allow_pro, false);
	return best;
}

int audio_sleeping_cards(const audio_state_t *as, audio_dir_t dir, int *out, int cap)
{
	if (!as || !out || cap <= 0)
		return 0;
	const audio_device_t *list = dir == AUDIO_OUTPUT ? as->sinks : as->sources;
	int count = dir == AUDIO_OUTPUT ? as->sink_count : as->source_count;
	int n = 0;
	for (int i = 0; i < as->card_count && n < cap; i++) {
		bool has_device = false;
		for (int j = 0; j < count && !has_device; j++)
			has_device = list[j].card == i;
		if (!has_device && audio_card_best_profile(&as->cards[i], dir) >= 0)
			out[n++] = i;
	}
	return n;
}

const char *audio_device_label(const audio_device_t *d)
{
	if (!d)
		return "";
	return d->desc[0] ? d->desc : d->name;
}

/* ------------------------------------------------------------------ */
/* Command runner                                                     */
/* ------------------------------------------------------------------ */

static long now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void sleep_ms(long ms)
{
	struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
	while (nanosleep(&ts, &ts) < 0 && errno == EINTR)
		;
}

/* fork/execvp with stdout captured, stderr to /dev/null, hard timeout. */
static int default_runner(char *const argv[], char *out, size_t cap)
{
	if (out && cap)
		out[0] = '\0';
	int fds[2];
	if (pipe(fds) < 0)
		return -1;
	pid_t pid = fork();
	if (pid < 0) {
		close(fds[0]);
		close(fds[1]);
		return -1;
	}
	if (pid == 0) {
		int null = open("/dev/null", O_RDWR);
		if (null >= 0) {
			dup2(null, STDIN_FILENO);
			dup2(null, STDERR_FILENO);
			if (null > STDERR_FILENO)
				close(null);
		}
		dup2(fds[1], STDOUT_FILENO);
		close(fds[0]);
		close(fds[1]);
		setenv("LC_ALL", "C", 1);
		execvp(argv[0], argv);
		_exit(127);
	}
	close(fds[1]);

	long deadline = now_ms() + RUN_TIMEOUT_MS;
	size_t len = 0;
	bool timed_out = false;
	for (;;) {
		long left = deadline - now_ms();
		if (left <= 0) {
			timed_out = true;
			break;
		}
		struct pollfd pfd = { .fd = fds[0], .events = POLLIN };
		int r = poll(&pfd, 1, (int)left);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0) {
			timed_out = r == 0;
			break;
		}
		char tmp[4096];
		ssize_t n = read(fds[0], tmp, sizeof(tmp));
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		/* Keep draining past cap so the child never blocks on a full pipe. */
		if (out && cap && len + 1 < cap) {
			size_t take = (size_t)n < cap - 1 - len ? (size_t)n : cap - 1 - len;
			memcpy(out + len, tmp, take);
			len += take;
		}
	}
	close(fds[0]);
	if (out && cap)
		out[len] = '\0';

	int status = 0;
	pid_t w = 0;
	if (!timed_out) {
		/* stdout closed; give the child the rest of the budget to exit. */
		while ((w = waitpid(pid, &status, WNOHANG)) == 0 && now_ms() < deadline)
			sleep_ms(5);
	}
	if (w == 0) {
		kill(pid, SIGKILL);
		while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
			;
		return -1;
	}
	if (w < 0)
		return -1;
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static audio_runner_fn runner = default_runner;

void audio_set_runner(audio_runner_fn fn)
{
	runner = fn ? fn : default_runner;
}

/* run(out, cap, "pactl", "list", "sinks", NULL) */
static int run(char *out, size_t cap, const char *arg0, ...)
{
	char *argv[MAX_ARGS];
	int n = 0;
	va_list ap;
	va_start(ap, arg0);
	for (const char *a = arg0; a && n < MAX_ARGS - 1; a = va_arg(ap, const char *))
		argv[n++] = (char *)a;
	va_end(ap);
	argv[n] = NULL;
	if (out && cap)
		out[0] = '\0';
	return runner(argv, out, cap);
}

/* ------------------------------------------------------------------ */
/* Refresh and actions                                                */
/* ------------------------------------------------------------------ */

static bool refresh_pactl(audio_state_t *as, char *buf)
{
	if (run(buf, LIST_BUF_SIZE, "pactl", "list", "cards", (char *)NULL) != 0)
		return false;
	audio_parse_cards(buf, as);
	if (run(buf, LIST_BUF_SIZE, "pactl", "list", "sinks", (char *)NULL) != 0)
		return false;
	audio_parse_devices(buf, AUDIO_OUTPUT, as);
	if (run(buf, LIST_BUF_SIZE, "pactl", "list", "sources", (char *)NULL) != 0)
		return false;
	audio_parse_devices(buf, AUDIO_INPUT, as);
	if (run(buf, LIST_BUF_SIZE, "pactl", "info", (char *)NULL) == 0)
		audio_parse_info(buf, as);
	as->have_pactl = true;
	audio_link(as);
	return true;
}

bool audio_refresh(audio_state_t *as)
{
	if (!as)
		return false;
	memset(as, 0, sizeof(*as));
	char *buf = malloc(LIST_BUF_SIZE);
	if (!buf)
		return false;

	bool ok = refresh_pactl(as, buf);
	if (!ok) {
		memset(as, 0, sizeof(*as));
		if (run(buf, LIST_BUF_SIZE, "wpctl", "status", (char *)NULL) == 0) {
			audio_parse_wpctl_status(buf, as);
			audio_link(as);
			ok = true;
		}
	}
	free(buf);
	return ok;
}

void audio_set_source_volume(audio_state_t *as, int pct)
{
	if (!as)
		return;
	if (pct < 0)
		pct = 0;
	if (pct > VOL_MAX_PCT)
		pct = VOL_MAX_PCT;
	char arg[16];
	snprintf(arg, sizeof(arg), "%d%%", pct);

	int rc = -1;
	if (as->have_pactl)
		rc = run(NULL, 0, "pactl", "set-source-volume", "@DEFAULT_SOURCE@", arg, (char *)NULL);
	if (rc != 0)
		run(NULL, 0, "wpctl", "set-volume", "@DEFAULT_AUDIO_SOURCE@", arg, (char *)NULL);

	int i = audio_default_index(as, AUDIO_INPUT);
	if (i >= 0)
		as->sources[i].vol_pct = pct;
}

void audio_toggle_source_mute(audio_state_t *as)
{
	if (!as)
		return;
	int rc = -1;
	if (as->have_pactl)
		rc = run(NULL, 0, "pactl", "set-source-mute", "@DEFAULT_SOURCE@", "toggle", (char *)NULL);
	if (rc != 0)
		run(NULL, 0, "wpctl", "set-mute", "@DEFAULT_AUDIO_SOURCE@", "toggle", (char *)NULL);

	int i = audio_default_index(as, AUDIO_INPUT);
	if (i >= 0)
		as->sources[i].muted = !as->sources[i].muted;
}

/* Move every sink-input (OUTPUT) / source-output (INPUT) onto name. */
static void move_streams(audio_dir_t dir, const char *name)
{
	char *buf = malloc(SHORT_BUF_SIZE);
	if (!buf)
		return;
	const char *what = dir == AUDIO_OUTPUT ? "sink-inputs" : "source-outputs";
	const char *move = dir == AUDIO_OUTPUT ? "move-sink-input" : "move-source-output";
	if (run(buf, SHORT_BUF_SIZE, "pactl", "list", "short", what, (char *)NULL) == 0) {
		span_t line;
		int indent;
		const char *p = buf;
		while (next_line(&p, &line, &indent)) {
			int id = span_int(line, -1);
			if (id < 0)
				continue;
			char ids[16];
			snprintf(ids, sizeof(ids), "%d", id);
			run(NULL, 0, "pactl", move, ids, name, (char *)NULL);
		}
	}
	free(buf);
}

/* Optimistically mark list[idx] as the default for dir. */
static void mark_default(audio_state_t *as, audio_dir_t dir, int idx)
{
	audio_device_t *list = dir == AUDIO_OUTPUT ? as->sinks : as->sources;
	int count = dir == AUDIO_OUTPUT ? as->sink_count : as->source_count;
	char *def = dir == AUDIO_OUTPUT ? as->default_sink : as->default_source;
	for (int i = 0; i < count; i++)
		list[i].is_default = i == idx;
	str_copy(def, sizeof(as->default_sink), list[idx].name);
}

bool audio_select_device(audio_state_t *as, audio_dir_t dir, int dev_idx)
{
	if (!as)
		return false;
	audio_device_t *list = dir == AUDIO_OUTPUT ? as->sinks : as->sources;
	int count = dir == AUDIO_OUTPUT ? as->sink_count : as->source_count;
	if (dev_idx < 0 || dev_idx >= count)
		return false;
	const audio_device_t *d = &list[dev_idx];

	bool ok = false;
	if (as->have_pactl) {
		const char *cmd = dir == AUDIO_OUTPUT ? "set-default-sink" : "set-default-source";
		ok = run(NULL, 0, "pactl", cmd, d->name, (char *)NULL) == 0;
		if (ok)
			move_streams(dir, d->name);
	}
	if (!ok && d->wp_id >= 0) {
		char ids[16];
		snprintf(ids, sizeof(ids), "%d", d->wp_id);
		ok = run(NULL, 0, "wpctl", "set-default", ids, (char *)NULL) == 0;
	}
	if (ok)
		mark_default(as, dir, dev_idx);
	return ok;
}

/* Index of the first device in dir that belongs to card_name, or -1. */
static int device_of_card(const audio_state_t *as, audio_dir_t dir, const char *card_name)
{
	const audio_device_t *list = dir == AUDIO_OUTPUT ? as->sinks : as->sources;
	int count = dir == AUDIO_OUTPUT ? as->sink_count : as->source_count;
	for (int i = 0; i < count; i++)
		if (strcmp(list[i].card_name, card_name) == 0)
			return i;
	return -1;
}

bool audio_set_card_profile(audio_state_t *as, int card_idx, int profile_idx,
                            audio_dir_t dir)
{
	if (!as || !as->have_pactl || card_idx < 0 || card_idx >= as->card_count)
		return false;
	audio_card_t *c = &as->cards[card_idx];
	if (profile_idx < 0 || profile_idx >= c->profile_count)
		return false;

	/* *as is re-parsed below; keep our own copies of the names. */
	char card[sizeof(c->name)], profile[sizeof(c->profiles[0].name)];
	str_copy(card, sizeof(card), c->name);
	str_copy(profile, sizeof(profile), c->profiles[profile_idx].name);

	if (run(NULL, 0, "pactl", "set-card-profile", card, profile, (char *)NULL) != 0)
		return false;
	str_copy(c->active, sizeof(c->active), profile);

	char *buf = malloc(LIST_BUF_SIZE);
	if (!buf)
		return false;
	const char *list = dir == AUDIO_OUTPUT ? "sinks" : "sources";
	int dev = -1;
	for (long waited = 0;; waited += WAKE_STEP_MS) {
		if (run(buf, LIST_BUF_SIZE, "pactl", "list", list, (char *)NULL) == 0) {
			audio_parse_devices(buf, dir, as);
			audio_link(as);
			dev = device_of_card(as, dir, card);
		}
		if (dev >= 0 || waited >= WAKE_MAX_MS)
			break;
		sleep_ms(WAKE_STEP_MS);
	}
	free(buf);

	bool ok = dev >= 0 && audio_select_device(as, dir, dev);
	audio_refresh(as);
	return ok;
}
