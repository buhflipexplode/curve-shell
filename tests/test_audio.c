/* SPDX-License-Identifier: 0BSD */
/*
 * test_audio.c - Unit tests for src/audio.c.
 *
 * Build & run from the curve-shell directory:
 *   cc -std=c11 -D_POSIX_C_SOURCE=200809L -D_XOPEN_SOURCE=700 -Wall -Wextra \
 *      -Wno-unused-parameter -Isrc -o test_audio tests/test_audio.c src/audio.c
 *   ./test_audio
 *
 * No test ever reaches the live audio session: every action goes through a
 * fake runner that serves fixtures and records argv, or through fake pactl /
 * wpctl scripts placed first on PATH in a temporary directory.
 */
#include "audio.h"

#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef FIXTURE_DIR
#define FIXTURE_DIR "tests/fixtures/audio"
#endif

static int checks, failures;

#define CHECK(cond) check((cond), #cond, __FILE__, __LINE__)
#define CHECK_STR(a, b) check_str((a), (b), #a, __FILE__, __LINE__)
#define CHECK_INT(a, b) check_int((a), (b), #a, __FILE__, __LINE__)

static void check(bool ok, const char *what, const char *file, int line)
{
	checks++;
	if (!ok) {
		failures++;
		fprintf(stderr, "FAIL %s:%d: %s\n", file, line, what);
	}
}

static void check_str(const char *a, const char *b, const char *what,
                      const char *file, int line)
{
	checks++;
	if (!a || !b || strcmp(a, b) != 0) {
		failures++;
		fprintf(stderr, "FAIL %s:%d: %s = \"%s\", want \"%s\"\n", file, line,
		        what, a ? a : "(null)", b ? b : "(null)");
	}
}

static void check_int(long a, long b, const char *what, const char *file, int line)
{
	checks++;
	if (a != b) {
		failures++;
		fprintf(stderr, "FAIL %s:%d: %s = %ld, want %ld\n", file, line, what, a, b);
	}
}

/* ------------------------------------------------------------------ */
/* Fixtures                                                           */
/* ------------------------------------------------------------------ */

static char fixture_dir[PATH_MAX];

static char *load(const char *name)
{
	char path[PATH_MAX + 64];
	snprintf(path, sizeof(path), "%s/%s", fixture_dir, name);
	FILE *f = fopen(path, "rb");
	if (!f) {
		fprintf(stderr, "cannot open fixture %s\n", path);
		exit(2);
	}
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	char *buf = malloc((size_t)n + 1);
	if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) {
		fprintf(stderr, "cannot read fixture %s\n", path);
		exit(2);
	}
	buf[n] = '\0';
	fclose(f);
	return buf;
}

/* Copy of text without the lines that contain needle. */
static char *drop_lines(const char *text, const char *needle)
{
	char *out = malloc(strlen(text) + 1), *o = out;
	const char *p = text;
	while (*p) {
		const char *e = strchr(p, '\n');
		size_t len = e ? (size_t)(e - p) + 1 : strlen(p);
		char line[1024];
		size_t n = len < sizeof(line) - 1 ? len : sizeof(line) - 1;
		memcpy(line, p, n);
		line[n] = '\0';
		if (!strstr(line, needle)) {
			memcpy(o, p, len);
			o += len;
		}
		p += len;
	}
	*o = '\0';
	return out;
}

/* Copy of text with the first "from" after "anchor" replaced by "to". */
static char *replace_after(const char *text, const char *anchor,
                           const char *from, const char *to)
{
	const char *a = strstr(text, anchor);
	const char *f = a ? strstr(a, from) : NULL;
	if (!f)
		return strdup(text);
	size_t head = (size_t)(f - text);
	char *out = malloc(strlen(text) - strlen(from) + strlen(to) + 1);
	memcpy(out, text, head);
	strcpy(out + head, to);
	strcat(out, f + strlen(from));
	return out;
}

static char *fx_cards, *fx_cards_woken, *fx_sinks, *fx_sinks_woken, *fx_sources,
            *fx_sources_nomic, *fx_info, *fx_wpctl, *fx_sink_inputs, *fx_source_outputs;

#define CARD1 "alsa_card._sys_devices_pci0000_00_0000_00_08.1_0000_09_00.4_sound_card1"
#define CARD2 "alsa_card._sys_devices_pci0000_00_0000_00_08.1_0000_09_00.3_usb3_3-3_3-3_1.0_sound_card2"
#define CARD3 "alsa_card._sys_devices_pci0000_00_0000_00_01.2_0000_02_00.0_usb1_1-2_1-2_1.2_sound_card3"
#define SINK_ELGATO "alsa_output._sys_devices_pci0000_00_0000_00_08.1_0000_09_00.3_usb3_3-3_3-3_1.0_sound_card2.analog-stereo"
#define SINK_GENERIC "alsa_output._sys_devices_pci0000_00_0000_00_08.1_0000_09_00.4_sound_card1.analog-stereo"
#define SRC_NYK "alsa_input._sys_devices_pci0000_00_0000_00_01.2_0000_02_00.0_usb1_1-2_1-2_1.2_sound_card3.analog-stereo"
#define SRC_ELGATO "alsa_input._sys_devices_pci0000_00_0000_00_08.1_0000_09_00.3_usb3_3-3_3-3_1.0_sound_card2.mono-fallback"
#define DUPLEX "output:analog-stereo+input:analog-stereo"

static void load_fixtures(void)
{
	fx_cards = load("cards.txt");
	fx_cards_woken = replace_after(fx_cards, "Card #50", "Active Profile: off",
	                               "Active Profile: " DUPLEX);
	fx_sinks = load("sinks.txt");
	fx_sinks_woken = load("sinks-woken.txt");
	fx_sources = load("sources.txt");
	fx_sources_nomic = load("sources-nomic.txt");
	fx_info = load("info.txt");
	fx_wpctl = load("wpctl-status.txt");
	fx_sink_inputs = load("sink-inputs.txt");
	fx_source_outputs = load("source-outputs.txt");
}

/* The whole pactl model parsed from the fixtures, as audio_refresh does. */
static audio_state_t *parsed_state(void)
{
	audio_state_t *as = calloc(1, sizeof(*as));
	audio_parse_cards(fx_cards, as);
	audio_parse_devices(fx_sinks, AUDIO_OUTPUT, as);
	audio_parse_devices(fx_sources, AUDIO_INPUT, as);
	audio_parse_info(fx_info, as);
	as->have_pactl = true;
	audio_link(as);
	return as;
}

static int card_by_index(const audio_state_t *as, int index)
{
	for (int i = 0; i < as->card_count; i++)
		if (as->cards[i].index == index)
			return i;
	return -1;
}

/* ------------------------------------------------------------------ */
/* Fake runner                                                        */
/* ------------------------------------------------------------------ */

#define MAX_CALLS 64

static struct fake {
	char calls[MAX_CALLS][512]; /* argv joined by single spaces */
	int ncalls;
	bool pactl_fails;        /* every pactl command exits 1 */
	bool wpctl_fails;
	bool profile_fails;      /* set-card-profile exits 1 */
	bool woken;              /* card #50 has been switched to DUPLEX */
	int wake_delay;          /* list calls that still show the old devices */
	bool never_wake;
	char default_sink[192];  /* overrides info.txt once set-default-sink ran */
} fake;

static void fake_reset(void)
{
	memset(&fake, 0, sizeof(fake));
}

static void serve(char *out, size_t cap, const char *text)
{
	if (out && cap)
		snprintf(out, cap, "%s", text);
}

static int fake_runner(char *const argv[], char *out, size_t cap)
{
	char line[512] = "";
	for (int i = 0; argv[i]; i++) {
		if (i)
			strncat(line, " ", sizeof(line) - strlen(line) - 1);
		strncat(line, argv[i], sizeof(line) - strlen(line) - 1);
	}
	if (fake.ncalls < MAX_CALLS)
		snprintf(fake.calls[fake.ncalls++], sizeof(fake.calls[0]), "%s", line);
	if (out && cap)
		out[0] = '\0';

	if (strcmp(argv[0], "wpctl") == 0) {
		if (fake.wpctl_fails)
			return 1;
		if (argv[1] && strcmp(argv[1], "status") == 0)
			serve(out, cap, fx_wpctl);
		return 0;
	}
	if (strcmp(argv[0], "pactl") != 0 || fake.pactl_fails)
		return 1;

	const char *a1 = argv[1] ? argv[1] : "", *a2 = argv[1] && argv[2] ? argv[2] : "";
	if (strcmp(a1, "list") == 0) {
		if (strcmp(a2, "cards") == 0) {
			serve(out, cap, fake.woken ? fx_cards_woken : fx_cards);
		} else if (strcmp(a2, "sinks") == 0) {
			bool show = fake.woken && !fake.never_wake && fake.wake_delay-- <= 0;
			serve(out, cap, show ? fx_sinks_woken : fx_sinks);
		} else if (strcmp(a2, "sources") == 0) {
			serve(out, cap, fx_sources);
		} else if (strcmp(a2, "short") == 0 && argv[3]) {
			serve(out, cap, strcmp(argv[3], "sink-inputs") == 0 ?
			                fx_sink_inputs : fx_source_outputs);
		}
		return 0;
	}
	if (strcmp(a1, "info") == 0) {
		if (fake.default_sink[0]) {
			char *info = replace_after(fx_info, "Default Sink: ", SINK_ELGATO,
			                           fake.default_sink);
			serve(out, cap, info);
			free(info);
		} else {
			serve(out, cap, fx_info);
		}
		return 0;
	}
	if (strcmp(a1, "set-card-profile") == 0) {
		if (fake.profile_fails)
			return 1;
		fake.woken = true;
		return 0;
	}
	if (strcmp(a1, "set-default-sink") == 0 && argv[2])
		snprintf(fake.default_sink, sizeof(fake.default_sink), "%s", argv[2]);
	return 0;
}

/* Assert the exact recorded command sequence (NULL-terminated list). */
static void check_calls(const char *file, int line, ...)
{
	va_list ap;
	va_start(ap, line);
	int i = 0;
	for (const char *want = va_arg(ap, const char *); want;
	     want = va_arg(ap, const char *), i++) {
		check_str(i < fake.ncalls ? fake.calls[i] : "(missing)", want,
		          "command", file, line);
	}
	va_end(ap);
	check_int(fake.ncalls, i, "number of commands", file, line);
}
#define CHECK_CALLS(...) check_calls(__FILE__, __LINE__, __VA_ARGS__, (const char *)NULL)

static int count_calls(const char *cmd)
{
	int n = 0;
	for (int i = 0; i < fake.ncalls; i++)
		n += strcmp(fake.calls[i], cmd) == 0;
	return n;
}

static int find_call(const char *cmd)
{
	for (int i = 0; i < fake.ncalls; i++)
		if (strcmp(fake.calls[i], cmd) == 0)
			return i;
	return -1;
}

/* ------------------------------------------------------------------ */
/* Parser tests                                                       */
/* ------------------------------------------------------------------ */

static void test_parse_devices(void)
{
	audio_state_t *as = calloc(1, sizeof(*as));

	CHECK_INT(audio_parse_devices(fx_sinks, AUDIO_OUTPUT, as), 1);
	CHECK_INT(as->sink_count, 1);
	CHECK_STR(as->sinks[0].name, SINK_ELGATO);
	CHECK_STR(as->sinks[0].desc, "Elgato Wave 3 Analog Stereo");
	CHECK_STR(as->sinks[0].card_name, CARD2);
	CHECK_INT(as->sinks[0].device_id, 59);
	CHECK_INT(as->sinks[0].vol_pct, 40);
	CHECK(!as->sinks[0].muted);
	CHECK_INT(as->sinks[0].card, -1);
	CHECK_INT(as->sinks[0].wp_id, -1);

	/* 3 sources in the fixture, the .monitor one is dropped */
	CHECK_INT(audio_parse_devices(fx_sources, AUDIO_INPUT, as), 2);
	CHECK_INT(as->source_count, 2);
	CHECK_STR(as->sources[0].name, SRC_NYK);
	CHECK_STR(as->sources[0].desc, "NYK NEMESIS Analog Stereo");
	CHECK_STR(as->sources[0].card_name, CARD3);
	CHECK_INT(as->sources[0].vol_pct, 100);
	CHECK(!as->sources[0].muted);
	CHECK_STR(as->sources[1].name, SRC_ELGATO);
	CHECK_STR(as->sources[1].desc, "Elgato Wave 3 Mono");
	CHECK_INT(as->sources[1].vol_pct, 100); /* "mono: 65536 / 100%" */
	CHECK(as->sources[1].muted);
	for (int i = 0; i < as->source_count; i++)
		CHECK(strstr(as->sources[i].name, ".monitor") == NULL);

	/* sink list unaffected by parsing sources */
	CHECK_INT(as->sink_count, 1);
	free(as);
	printf("PASS: test_parse_devices\n");
}

static void test_monitor_rules(void)
{
	audio_state_t *as = calloc(1, sizeof(*as));
	const char *text =
		"Source #1\n\tName: mon.by.name.monitor\n\tMonitor of Sink: n/a\n"
		"Source #2\n\tName: mon_by_sink\n\tMonitor of Sink: some_sink\n"
		"Source #3\n\tName: mon_by_class\n\tMonitor of Sink: n/a\n"
		"\tProperties:\n\t\tdevice.class = \"monitor\"\n"
		"Source #4\n\tName: real_mic\n\tDescription: Real Mic\n\tMonitor of Sink: n/a\n"
		"\tMute: yes\n\tVolume: mono: 32768 /  50% / -18.06 dB\n"
		"\tBase Volume: 65536 / 100% / 0.00 dB\n"
		"\tProperties:\n\t\tdevice.class = \"sound\"\n";
	CHECK_INT(audio_parse_devices(text, AUDIO_INPUT, as), 1);
	CHECK_STR(as->sources[0].name, "real_mic");
	CHECK_INT(as->sources[0].vol_pct, 50);
	CHECK(as->sources[0].muted);

	/* Sink parsing keeps everything and clamps volume to 150 */
	const char *sinks = "Sink #9\r\n\tName: loud\r\n\tVolume: front-left: 131072 / 200% / 18 dB\r\n";
	CHECK_INT(audio_parse_devices(sinks, AUDIO_OUTPUT, as), 1);
	CHECK_STR(as->sinks[0].name, "loud");
	CHECK_INT(as->sinks[0].vol_pct, 150);

	CHECK_INT(audio_parse_devices("", AUDIO_OUTPUT, as), 0);
	free(as);
	printf("PASS: test_monitor_rules\n");
}

static void test_parse_info(void)
{
	audio_state_t *as = calloc(1, sizeof(*as));
	audio_parse_info(fx_info, as);
	CHECK_STR(as->default_sink, SINK_ELGATO);
	CHECK_STR(as->default_source, SRC_NYK);
	free(as);
	printf("PASS: test_parse_info\n");
}

static void test_parse_cards(void)
{
	audio_state_t *as = calloc(1, sizeof(*as));
	CHECK_INT(audio_parse_cards(fx_cards, as), 4);
	CHECK_INT(as->card_count, 4);

	static const struct {
		int index, object_id, profiles;
		const char *desc, *active;
	} want[] = {
		{ 48, 48, 14, "HDA NVidia", "off" },
		{ 50, 50, 5, "HD-Audio Generic", "off" },
		{ 51, 51, 4, "NYK NEMESIS", "input:analog-stereo" },
		{ 391, 59, 7, "Elgato Wave:3", "output:analog-stereo+input:mono-fallback" },
	};
	for (int i = 0; i < 4; i++) {
		CHECK_INT(as->cards[i].index, want[i].index);
		CHECK_INT(as->cards[i].object_id, want[i].object_id);
		CHECK_INT(as->cards[i].profile_count, want[i].profiles);
		CHECK_STR(as->cards[i].desc, want[i].desc);
		CHECK_STR(as->cards[i].active, want[i].active);
	}
	CHECK_STR(as->cards[1].name, CARD1);
	CHECK_STR(as->cards[3].name, CARD2);

	const audio_profile_t *p = &as->cards[1].profiles[0];
	CHECK_STR(p->name, DUPLEX);
	CHECK_STR(p->desc, "Analog Stereo Duplex");
	CHECK_INT(p->sinks, 1);
	CHECK_INT(p->sources, 1);
	CHECK_INT(p->priority, 6565);
	CHECK(!p->available);

	p = &as->cards[1].profiles[4];
	CHECK_STR(p->name, "pro-audio");
	CHECK_INT(p->sinks, 1);
	CHECK_INT(p->sources, 2);
	CHECK_INT(p->priority, 1);
	CHECK(p->available);

	p = &as->cards[0].profiles[1];
	CHECK_STR(p->name, "output:hdmi-stereo-extra3");
	CHECK_STR(p->desc, "Digital Stereo (HDMI 4) Output");

	p = &as->cards[3].profiles[2];
	CHECK_STR(p->name, "off");
	CHECK_STR(p->desc, "Off");
	CHECK_INT(p->sinks + p->sources, 0);

	/* desc fallbacks: alsa.card_name, then Name */
	const char *bare =
		"Card #7\n\tName: alsa_card.x\n\tProperties:\n\t\talsa.card_name = \"Alsa X\"\n"
		"\tProfiles:\n\t\toutput:a: A (sinks: 1, sources: 0, priority: 10)\n"
		"\tActive Profile: output:a\n"
		"Card #8\n\tName: plain_card\n";
	CHECK_INT(audio_parse_cards(bare, as), 2);
	CHECK_STR(as->cards[0].desc, "Alsa X");
	CHECK_INT(as->cards[0].object_id, -1);
	CHECK(as->cards[0].profiles[0].available); /* no "available:" = yes */
	CHECK_STR(as->cards[1].desc, "plain_card");
	free(as);
	printf("PASS: test_parse_cards\n");
}

static void test_link_and_defaults(void)
{
	audio_state_t *as = parsed_state();
	int elgato = card_by_index(as, 391), nyk = card_by_index(as, 51);
	CHECK_INT(elgato, 3);
	CHECK_INT(nyk, 2);

	CHECK_INT(as->sinks[0].card, elgato);
	CHECK(as->sinks[0].is_default);
	CHECK_INT(as->sources[0].card, nyk);
	CHECK(as->sources[0].is_default);
	CHECK_INT(as->sources[1].card, elgato);
	CHECK(!as->sources[1].is_default);
	CHECK_INT(audio_default_index(as, AUDIO_OUTPUT), 0);
	CHECK_INT(audio_default_index(as, AUDIO_INPUT), 0);

	/* Explicit default that matches nothing: falls back to first device */
	snprintf(as->default_source, sizeof(as->default_source), "gone");
	audio_link(as);
	CHECK(!as->sources[0].is_default);
	CHECK_INT(audio_default_index(as, AUDIO_INPUT), 0);
	as->source_count = 0;
	CHECK_INT(audio_default_index(as, AUDIO_INPUT), -1);
	free(as);

	/* Fallback 1: no device.name property, device.id == card object.id */
	char *no_name = drop_lines(fx_sources, "device.name =");
	as = calloc(1, sizeof(*as));
	audio_parse_cards(fx_cards, as);
	audio_parse_devices(no_name, AUDIO_INPUT, as);
	CHECK_STR(as->sources[1].card_name, "");
	audio_link(as);
	CHECK_INT(as->sources[0].card, 2);
	CHECK_INT(as->sources[1].card, 3); /* device.id 59 = Card #391 object.id */
	CHECK_STR(as->sources[1].card_name, CARD2);
	free(as);

	/* Fallback 2: neither property, node name prefix alsa_input.X.* */
	char *bare = drop_lines(no_name, "device.id =");
	as = calloc(1, sizeof(*as));
	audio_parse_cards(fx_cards, as);
	audio_parse_devices(bare, AUDIO_INPUT, as);
	CHECK_INT(as->sources[1].device_id, -1);
	audio_link(as);
	CHECK_INT(as->sources[0].card, 2);
	CHECK_INT(as->sources[1].card, 3);
	CHECK_STR(as->sources[1].card_name, CARD2);
	free(as);
	free(no_name);
	free(bare);
	printf("PASS: test_link_and_defaults\n");
}

static void test_sleeping_and_best_profile(void)
{
	audio_state_t *as = parsed_state();
	int out[AUDIO_MAX_CARDS];
	int nvidia = card_by_index(as, 48), generic = card_by_index(as, 50);
	int nyk = card_by_index(as, 51), elgato = card_by_index(as, 391);

	/* Output: NVidia (HDMI) and HD-Audio Generic are both asleep */
	int n = audio_sleeping_cards(as, AUDIO_OUTPUT, out, AUDIO_MAX_CARDS);
	CHECK_INT(n, 2);
	CHECK_INT(out[0], nvidia);
	CHECK_INT(out[1], generic);
	/* Input: only HD-Audio Generic (NVidia has no input profile) */
	n = audio_sleeping_cards(as, AUDIO_INPUT, out, AUDIO_MAX_CARDS);
	CHECK_INT(n, 1);
	CHECK_INT(out[0], generic);
	CHECK_INT(audio_sleeping_cards(as, AUDIO_OUTPUT, out, 1), 1);
	CHECK_INT(audio_sleeping_cards(as, AUDIO_OUTPUT, out, 0), 0);

	const audio_card_t *c = &as->cards[generic];
	int b = audio_card_best_profile(c, AUDIO_OUTPUT);
	CHECK(b >= 0);
	CHECK_STR(b >= 0 ? c->profiles[b].name : "", DUPLEX);
	b = audio_card_best_profile(c, AUDIO_INPUT);
	CHECK_STR(b >= 0 ? c->profiles[b].name : "", DUPLEX);

	c = &as->cards[nvidia];
	b = audio_card_best_profile(c, AUDIO_OUTPUT);
	CHECK_STR(b >= 0 ? c->profiles[b].name : "", "output:hdmi-stereo");
	CHECK_INT(audio_card_best_profile(c, AUDIO_INPUT), -1);

	c = &as->cards[elgato];
	b = audio_card_best_profile(c, AUDIO_OUTPUT);
	CHECK_STR(b >= 0 ? c->profiles[b].name : "", "output:analog-stereo+input:mono-fallback");

	c = &as->cards[nyk];
	CHECK_INT(audio_card_best_profile(c, AUDIO_OUTPUT), -1);
	b = audio_card_best_profile(c, AUDIO_INPUT);
	CHECK_STR(b >= 0 ? c->profiles[b].name : "", "input:analog-stereo");

	/* pro-audio is used only when nothing else matches */
	audio_card_t pro = { .profile_count = 2 };
	snprintf(pro.profiles[0].name, sizeof(pro.profiles[0].name), "off");
	pro.profiles[0].available = true;
	snprintf(pro.profiles[1].name, sizeof(pro.profiles[1].name), "pro-audio");
	pro.profiles[1].sinks = 2;
	pro.profiles[1].priority = 1;
	CHECK_INT(audio_card_best_profile(&pro, AUDIO_OUTPUT), 1);
	CHECK_INT(audio_card_best_profile(&pro, AUDIO_INPUT), -1);
	CHECK_INT(audio_card_best_profile(NULL, AUDIO_OUTPUT), -1);

	CHECK(audio_profile_matches(&as->cards[generic].profiles[0], AUDIO_OUTPUT));
	CHECK(audio_profile_matches(&as->cards[generic].profiles[0], AUDIO_INPUT));
	CHECK(!audio_profile_matches(&as->cards[generic].profiles[2], AUDIO_OUTPUT));
	CHECK(!audio_profile_matches(&as->cards[generic].profiles[1], AUDIO_OUTPUT));
	free(as);
	printf("PASS: test_sleeping_and_best_profile\n");
}

static void test_no_mic(void)
{
	audio_state_t *as = calloc(1, sizeof(*as));
	CHECK(!audio_has_mic(as));
	CHECK_INT(audio_parse_devices(fx_sources, AUDIO_INPUT, as), 2);
	CHECK(audio_has_mic(as));
	CHECK_INT(audio_parse_devices(fx_sources_nomic, AUDIO_INPUT, as), 0);
	CHECK(!audio_has_mic(as));
	CHECK_INT(audio_default_index(as, AUDIO_INPUT), -1);
	CHECK(!audio_has_mic(NULL));
	free(as);
	printf("PASS: test_no_mic\n");
}

static void test_parse_wpctl(void)
{
	audio_state_t *as = parsed_state();
	CHECK_INT(audio_parse_wpctl_status(fx_wpctl, as), 3);
	CHECK(!as->have_pactl);
	CHECK_INT(as->card_count, 0);
	CHECK_INT(as->sink_count, 1);
	CHECK_INT(as->source_count, 2);
	CHECK_INT(as->sinks[0].wp_id, 58);
	CHECK_STR(as->sinks[0].name, "Elgato Wave 3 Analog Stereo");
	CHECK_STR(as->sinks[0].desc, "Elgato Wave 3 Analog Stereo");
	CHECK_INT(as->sinks[0].vol_pct, 40);
	CHECK(!as->sinks[0].muted);
	CHECK_INT(as->sources[0].wp_id, 34);
	CHECK_STR(as->sources[0].desc, "NYK NEMESIS Analog Stereo");
	CHECK_INT(as->sources[0].vol_pct, 100);
	CHECK_INT(as->sources[1].wp_id, 49);
	CHECK_STR(as->sources[1].desc, "Elgato Wave 3 Mono");
	CHECK(as->sources[1].muted);
	CHECK_STR(as->default_sink, "Elgato Wave 3 Analog Stereo");
	CHECK_STR(as->default_source, "NYK NEMESIS Analog Stereo");
	audio_link(as);
	CHECK(as->sinks[0].is_default);
	CHECK(as->sources[0].is_default);
	CHECK(!as->sources[1].is_default);
	CHECK_INT(as->sources[1].card, -1);
	CHECK_INT(audio_default_index(as, AUDIO_INPUT), 0);

	/* Video section and streams are ignored; MUTED without default */
	const char *text =
		"Audio\n \xe2\x94\x9c\xe2\x94\x80 Sinks:\n"
		" \xe2\x94\x82      70. HDMI Out [vol: 0.85 MUTED]\n"
		" \xe2\x94\x82  *   71. Headphones [vol: 1.20]\n"
		" \xe2\x94\x94\xe2\x94\x80 Streams:\n        65. Firefox\n\n"
		"Video\n \xe2\x94\x9c\xe2\x94\x80 Sources:\n \xe2\x94\x82  *   90. Webcam\n";
	CHECK_INT(audio_parse_wpctl_status(text, as), 2);
	CHECK_INT(as->sinks[0].wp_id, 70);
	CHECK_INT(as->sinks[0].vol_pct, 85);
	CHECK(as->sinks[0].muted);
	CHECK_INT(as->sinks[1].vol_pct, 120);
	CHECK_STR(as->default_sink, "Headphones");
	CHECK_INT(as->source_count, 0);
	free(as);
	printf("PASS: test_parse_wpctl\n");
}

static void test_label(void)
{
	audio_state_t *as = parsed_state();
	CHECK_STR(audio_device_label(&as->sinks[0]), "Elgato Wave 3 Analog Stereo");
	as->sinks[0].desc[0] = '\0';
	CHECK_STR(audio_device_label(&as->sinks[0]), SINK_ELGATO);
	CHECK_STR(audio_device_label(NULL), "");
	free(as);
	printf("PASS: test_label\n");
}

/* ------------------------------------------------------------------ */
/* Action tests (fake runner)                                         */
/* ------------------------------------------------------------------ */

static void test_refresh(void)
{
	audio_state_t *as = calloc(1, sizeof(*as));
	audio_set_runner(fake_runner);

	fake_reset();
	CHECK(audio_refresh(as));
	CHECK_CALLS("pactl list cards", "pactl list sinks", "pactl list sources", "pactl info");
	CHECK(as->have_pactl);
	CHECK_INT(as->card_count, 4);
	CHECK_INT(as->sink_count, 1);
	CHECK_INT(as->source_count, 2);
	CHECK(as->sinks[0].is_default);
	CHECK_INT(as->sinks[0].card, 3);

	/* pactl missing: reduced model from wpctl */
	fake_reset();
	fake.pactl_fails = true;
	CHECK(audio_refresh(as));
	CHECK_CALLS("pactl list cards", "wpctl status");
	CHECK(!as->have_pactl);
	CHECK_INT(as->card_count, 0);
	CHECK_INT(as->sink_count, 1);
	CHECK_INT(as->source_count, 2);
	CHECK(as->sources[0].is_default);

	/* nothing works: empty model */
	fake_reset();
	fake.pactl_fails = fake.wpctl_fails = true;
	CHECK(!audio_refresh(as));
	CHECK_INT(as->sink_count + as->source_count + as->card_count, 0);
	CHECK(!audio_has_mic(as));

	audio_set_runner(NULL);
	free(as);
	printf("PASS: test_refresh\n");
}

static void test_mic_actions(void)
{
	audio_state_t *as = parsed_state();
	audio_set_runner(fake_runner);

	fake_reset();
	audio_set_source_volume(as, 55);
	CHECK_CALLS("pactl set-source-volume @DEFAULT_SOURCE@ 55%");
	CHECK_INT(as->sources[0].vol_pct, 55);

	fake_reset();
	audio_set_source_volume(as, 400);
	CHECK_CALLS("pactl set-source-volume @DEFAULT_SOURCE@ 150%");
	CHECK_INT(as->sources[0].vol_pct, 150);
	fake_reset();
	audio_set_source_volume(as, -5);
	CHECK_CALLS("pactl set-source-volume @DEFAULT_SOURCE@ 0%");

	fake_reset();
	audio_toggle_source_mute(as);
	CHECK_CALLS("pactl set-source-mute @DEFAULT_SOURCE@ toggle");
	CHECK(as->sources[0].muted);
	CHECK(as->sources[1].muted); /* untouched (fixture: muted) */
	fake_reset();
	audio_toggle_source_mute(as);
	CHECK(!as->sources[0].muted);

	/* pactl failing: wpctl fallback */
	fake_reset();
	fake.pactl_fails = true;
	audio_set_source_volume(as, 30);
	audio_toggle_source_mute(as);
	CHECK_CALLS("pactl set-source-volume @DEFAULT_SOURCE@ 30%",
	            "wpctl set-volume @DEFAULT_AUDIO_SOURCE@ 30%",
	            "pactl set-source-mute @DEFAULT_SOURCE@ toggle",
	            "wpctl set-mute @DEFAULT_AUDIO_SOURCE@ toggle");
	CHECK_INT(as->sources[0].vol_pct, 30);

	/* wpctl-only model never tries pactl */
	fake_reset();
	audio_parse_wpctl_status(fx_wpctl, as);
	audio_link(as);
	audio_set_source_volume(as, 70);
	audio_toggle_source_mute(as);
	CHECK_CALLS("wpctl set-volume @DEFAULT_AUDIO_SOURCE@ 70%",
	            "wpctl set-mute @DEFAULT_AUDIO_SOURCE@ toggle");
	CHECK_INT(as->sources[0].vol_pct, 70);
	CHECK(as->sources[0].muted);

	audio_set_runner(NULL);
	free(as);
	printf("PASS: test_mic_actions\n");
}

static void test_select_device(void)
{
	audio_state_t *as = parsed_state();
	audio_set_runner(fake_runner);

	fake_reset();
	CHECK(audio_select_device(as, AUDIO_OUTPUT, 0));
	CHECK_CALLS("pactl set-default-sink " SINK_ELGATO,
	            "pactl list short sink-inputs",
	            "pactl move-sink-input 418 " SINK_ELGATO);

	fake_reset();
	CHECK(audio_select_device(as, AUDIO_INPUT, 1));
	CHECK_CALLS("pactl set-default-source " SRC_ELGATO,
	            "pactl list short source-outputs",
	            "pactl move-source-output 419 " SRC_ELGATO);
	CHECK(as->sources[1].is_default);
	CHECK(!as->sources[0].is_default);
	CHECK_STR(as->default_source, SRC_ELGATO);
	CHECK_INT(audio_default_index(as, AUDIO_INPUT), 1);

	fake_reset();
	CHECK(!audio_select_device(as, AUDIO_INPUT, 2));
	CHECK(!audio_select_device(as, AUDIO_OUTPUT, -1));
	CHECK_INT(fake.ncalls, 0);

	/* pactl fails and there is no wpctl id: nothing changes */
	fake_reset();
	fake.pactl_fails = true;
	CHECK(!audio_select_device(as, AUDIO_INPUT, 0));
	CHECK_CALLS("pactl set-default-source " SRC_NYK);
	CHECK(as->sources[1].is_default);

	/* wpctl model: set-default by object id */
	fake_reset();
	audio_parse_wpctl_status(fx_wpctl, as);
	audio_link(as);
	CHECK(audio_select_device(as, AUDIO_INPUT, 1));
	CHECK_CALLS("wpctl set-default 49");
	CHECK(as->sources[1].is_default);
	CHECK_STR(as->default_source, "Elgato Wave 3 Mono");

	audio_set_runner(NULL);
	free(as);
	printf("PASS: test_select_device\n");
}

static void test_wake_card(void)
{
	audio_state_t *as = calloc(1, sizeof(*as));
	audio_set_runner(fake_runner);

	fake_reset();
	CHECK(audio_refresh(as));
	int sleeping[AUDIO_MAX_CARDS];
	int n = audio_sleeping_cards(as, AUDIO_OUTPUT, sleeping, AUDIO_MAX_CARDS);
	CHECK_INT(n, 2);
	int generic = card_by_index(as, 50);
	int best = audio_card_best_profile(&as->cards[generic], AUDIO_OUTPUT);
	CHECK_STR(as->cards[generic].profiles[best].name, DUPLEX);

	/* Device appears on the first poll */
	fake_reset();
	CHECK(audio_set_card_profile(as, generic, best, AUDIO_OUTPUT));
	CHECK_CALLS("pactl set-card-profile " CARD1 " " DUPLEX,
	            "pactl list sinks",
	            "pactl set-default-sink " SINK_GENERIC,
	            "pactl list short sink-inputs",
	            "pactl move-sink-input 418 " SINK_GENERIC,
	            "pactl list cards", "pactl list sinks", "pactl list sources",
	            "pactl info");
	CHECK_INT(as->sink_count, 2);
	CHECK_STR(as->default_sink, SINK_GENERIC);
	CHECK_STR(as->cards[generic].active, DUPLEX);
	int di = audio_default_index(as, AUDIO_OUTPUT);
	CHECK_STR(di >= 0 ? as->sinks[di].name : "", SINK_GENERIC);
	CHECK_INT(di >= 0 ? as->sinks[di].card : -1, generic);
	n = audio_sleeping_cards(as, AUDIO_OUTPUT, sleeping, AUDIO_MAX_CARDS);
	CHECK_INT(n, 1);
	CHECK_INT(sleeping[0], card_by_index(as, 48));

	/* Device appears only on the third poll (after ~200 ms) */
	fake_reset();
	audio_refresh(as);
	fake_reset();
	fake.wake_delay = 2;
	CHECK(audio_set_card_profile(as, generic, best, AUDIO_OUTPUT));
	int set_default = find_call("pactl set-default-sink " SINK_GENERIC);
	CHECK_INT(set_default, 4);
	CHECK_INT(count_calls("pactl list sinks"), 4); /* 3 polls + final refresh */

	/* Never appears: gives up after ~1.5 s without touching defaults */
	fake_reset();
	audio_refresh(as);
	fake_reset();
	fake.never_wake = true;
	struct timespec t0, t1;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	CHECK(!audio_set_card_profile(as, generic, best, AUDIO_OUTPUT));
	clock_gettime(CLOCK_MONOTONIC, &t1);
	long ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
	CHECK(ms >= 1400 && ms < 2500);
	CHECK_INT(count_calls("pactl list sinks"), 17); /* 16 polls + refresh */
	CHECK_INT(find_call("pactl set-default-sink " SINK_GENERIC), -1);
	CHECK_STR(as->default_sink, SINK_ELGATO);

	/* set-card-profile refused: one command, false */
	fake_reset();
	audio_refresh(as);
	fake_reset();
	fake.profile_fails = true;
	CHECK(!audio_set_card_profile(as, generic, best, AUDIO_OUTPUT));
	CHECK_CALLS("pactl set-card-profile " CARD1 " " DUPLEX);

	/* bad indexes / wpctl model: no commands */
	fake_reset();
	CHECK(!audio_set_card_profile(as, 99, 0, AUDIO_OUTPUT));
	CHECK(!audio_set_card_profile(as, generic, 99, AUDIO_OUTPUT));
	audio_parse_wpctl_status(fx_wpctl, as);
	CHECK(!audio_set_card_profile(as, 0, 0, AUDIO_OUTPUT));
	CHECK_INT(fake.ncalls, 0);

	audio_set_runner(NULL);
	free(as);
	printf("PASS: test_wake_card\n");
}

/* ------------------------------------------------------------------ */
/* Default runner against fake pactl / wpctl scripts on PATH          */
/* ------------------------------------------------------------------ */

static char tmpdir[64];

static void write_script(const char *name, const char *body)
{
	char path[128];
	snprintf(path, sizeof(path), "%s/%s", tmpdir, name);
	FILE *f = fopen(path, "w");
	if (!f) {
		perror(path);
		exit(2);
	}
	fputs(body, f);
	fclose(f);
	chmod(path, 0755);
}

static char *read_log(void)
{
	char path[128];
	snprintf(path, sizeof(path), "%s/log", tmpdir);
	FILE *f = fopen(path, "r");
	char *buf = calloc(1, 8192);
	if (f) {
		size_t n = fread(buf, 1, 8191, f);
		buf[n] = '\0';
		fclose(f);
		remove(path);
	}
	return buf;
}

static void test_default_runner(void)
{
	snprintf(tmpdir, sizeof(tmpdir), "/tmp/test_audio.XXXXXX");
	if (!mkdtemp(tmpdir)) {
		perror("mkdtemp");
		exit(2);
	}
	char script[4096];
	/* Fake pactl: logs argv + LC_ALL, serves fixtures, sleeps on demand. */
	snprintf(script, sizeof(script),
	         "#!/bin/sh\n"
	         "echo \"pactl $* LC_ALL=$LC_ALL\" >> '%s/log'\n"
	         "echo 'noise on stderr' >&2\n"
	         "[ -e '%s/slow' ] && exec sleep 5\n"
	         "case \"$1 $2\" in\n"
	         "'list cards') exec cat '%s/cards.txt' ;;\n"
	         "'list sinks') exec cat '%s/sinks.txt' ;;\n"
	         "'list sources') exec cat '%s/sources.txt' ;;\n"
	         "'list short') exit 0 ;;\n"
	         "'info '*) exec cat '%s/info.txt' ;;\n"
	         "esac\n"
	         "exit 0\n",
	         tmpdir, tmpdir, fixture_dir, fixture_dir, fixture_dir, fixture_dir);
	write_script("pactl", script);
	snprintf(script, sizeof(script),
	         "#!/bin/sh\necho \"wpctl $*\" >> '%s/log'\n"
	         "[ \"$1\" = status ] && exec cat '%s/wpctl-status.txt'\nexit 0\n",
	         tmpdir, fixture_dir);
	write_script("wpctl", script);
	char fake_pactl[128], fake_wpctl[128];
	snprintf(fake_pactl, sizeof(fake_pactl), "%s/pactl", tmpdir);
	snprintf(fake_wpctl, sizeof(fake_wpctl), "%s/wpctl", tmpdir);
	if (access(fake_pactl, X_OK) != 0 || access(fake_wpctl, X_OK) != 0) {
		fprintf(stderr, "fake pactl/wpctl not executable, refusing to run\n");
		exit(2);
	}

	/* Fakes come first on PATH, so the real tools are never reached. */
	const char *old = getenv("PATH");
	char *saved = strdup(old ? old : "/usr/bin:/bin");
	char path[PATH_MAX];
	snprintf(path, sizeof(path), "%s:/usr/bin:/bin", tmpdir);
	setenv("PATH", path, 1);
	audio_set_runner(NULL);

	audio_state_t *as = calloc(1, sizeof(*as));
	CHECK(audio_refresh(as));
	CHECK(as->have_pactl);
	CHECK_INT(as->card_count, 4);
	CHECK_INT(as->sink_count, 1);
	CHECK_INT(as->source_count, 2);
	CHECK(as->sources[0].is_default);
	char *log = read_log();
	CHECK_STR(log, "pactl list cards LC_ALL=C\npactl list sinks LC_ALL=C\n"
	               "pactl list sources LC_ALL=C\npactl info LC_ALL=C\n");
	free(log);

	audio_toggle_source_mute(as);
	log = read_log();
	CHECK_STR(log, "pactl set-source-mute @DEFAULT_SOURCE@ toggle LC_ALL=C\n");
	free(log);

	/* A hanging pactl is killed after ~1.5 s and wpctl takes over. */
	write_script("slow", "");
	struct timespec t0, t1;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	audio_set_source_volume(as, 42);
	clock_gettime(CLOCK_MONOTONIC, &t1);
	long ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
	CHECK(ms >= 1400 && ms < 3000);
	log = read_log();
	CHECK_STR(log, "pactl set-source-volume @DEFAULT_SOURCE@ 42% LC_ALL=C\n"
	               "wpctl set-volume @DEFAULT_AUDIO_SOURCE@ 42%\n");
	free(log);

	/* Missing binaries: refresh reports failure. */
	setenv("PATH", tmpdir, 1);
	char p[128];
	snprintf(p, sizeof(p), "%s/pactl", tmpdir);
	remove(p);
	snprintf(p, sizeof(p), "%s/wpctl", tmpdir);
	remove(p);
	CHECK(!audio_refresh(as));

	setenv("PATH", saved, 1);
	free(saved);
	snprintf(p, sizeof(p), "%s/slow", tmpdir);
	remove(p);
	rmdir(tmpdir);
	free(as);
	printf("PASS: test_default_runner\n");
}

int main(int argc, char **argv)
{
	const char *dir = getenv("AUDIO_FIXTURES");
	if (!dir)
		dir = access(FIXTURE_DIR "/cards.txt", R_OK) == 0 ? FIXTURE_DIR
		                                                 : "../" FIXTURE_DIR;
	if (!realpath(dir, fixture_dir)) {
		fprintf(stderr, "fixture dir %s not found (run from curve-shell/)\n", dir);
		return 2;
	}
	load_fixtures();

	test_parse_devices();
	test_monitor_rules();
	test_parse_info();
	test_parse_cards();
	test_link_and_defaults();
	test_sleeping_and_best_profile();
	test_no_mic();
	test_parse_wpctl();
	test_label();
	test_refresh();
	test_mic_actions();
	test_select_device();
	test_wake_card();
	test_default_runner();

	printf("%d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
