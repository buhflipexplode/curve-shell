/* SPDX-License-Identifier: 0BSD */
/*
 * audio.h - Speaker / microphone device, volume and card-profile model for
 * the Quick Settings panel.
 *
 * Data comes from "pactl list sinks|sources|cards" and "pactl info"
 * (pipewire-pulse or PulseAudio).  When pactl is missing, a reduced model
 * (devices + volume, no profiles) is built from "wpctl status".
 *
 * Parsing is pure (text in, struct out) so it can be unit-tested against
 * captured fixtures.  Actions shell out to pactl (wpctl fallback) through
 * a small runner and never block for more than ~1.5 s.
 */
#ifndef CURVE_SHELL_AUDIO_H
#define CURVE_SHELL_AUDIO_H

#include <stdbool.h>
#include <stddef.h>

#define AUDIO_MAX_DEVICES   16
#define AUDIO_MAX_CARDS     12
#define AUDIO_MAX_PROFILES  24

typedef enum audio_dir {
	AUDIO_OUTPUT = 0, /* sinks   (speakers / headphones / HDMI) */
	AUDIO_INPUT  = 1, /* sources (microphones), monitors excluded */
} audio_dir_t;

/* One sink or real (non-monitor) source */
typedef struct audio_device {
	char name[192];       /* pactl Name: (node.name) */
	char desc[96];        /* pactl Description: */
	char card_name[160];  /* owning card Name (property device.name), "" if none */
	int  card;            /* index into audio_state_t.cards, -1 if none */
	int  wp_id;           /* wpctl object id (wpctl fallback only), else -1 */
	int  vol_pct;         /* first channel volume, 0..150 */
	bool muted;
	bool is_default;
	int  device_id;       /* property device.id (card object.id), -1 if absent */
} audio_device_t;

typedef struct audio_profile {
	char name[128];       /* e.g. "output:analog-stereo+input:mono-fallback" */
	char desc[96];        /* e.g. "Analog Stereo Output + Mono Input" */
	int  sinks;           /* number of sinks this profile creates */
	int  sources;         /* number of sources this profile creates */
	int  priority;
	bool available;       /* "available: yes" */
} audio_profile_t;

typedef struct audio_card {
	int  index;           /* pactl Card #N */
	char name[160];       /* Name: alsa_card.... */
	char desc[96];        /* device.description (fallback: alsa.card_name, name) */
	char active[128];     /* Active Profile: name ("off" when sleeping) */
	audio_profile_t profiles[AUDIO_MAX_PROFILES];
	int  profile_count;
	int  object_id;       /* property object.id, -1 if absent */
} audio_card_t;

typedef struct audio_state {
	bool have_pactl;      /* true if model came from pactl (profiles valid) */
	audio_device_t sinks[AUDIO_MAX_DEVICES];
	int sink_count;
	audio_device_t sources[AUDIO_MAX_DEVICES];
	int source_count;     /* real microphones/inputs only (no .monitor) */
	audio_card_t cards[AUDIO_MAX_CARDS];
	int card_count;
	char default_sink[192];
	char default_source[192];
} audio_state_t;

/* ---- Pure parsers (unit-tested) ---- */

/* Parse "pactl list sinks" (dir=AUDIO_OUTPUT) or "pactl list sources"
 * (dir=AUDIO_INPUT) output into as->sinks / as->sources.  For sources every
 * monitor is dropped: name ending in ".monitor", "Monitor of Sink: <x>"
 * with x != "n/a", or property device.class = "monitor".
 * Returns the number of devices stored. */
int  audio_parse_devices(const char *text, audio_dir_t dir, audio_state_t *as);

/* Parse "pactl list cards" output into as->cards. Returns card count. */
int  audio_parse_cards(const char *text, audio_state_t *as);

/* Parse "pactl info" for "Default Sink:" / "Default Source:". */
void audio_parse_info(const char *text, audio_state_t *as);

/* Parse "wpctl status" Audio section (Sinks:/Sources:, '*' = default,
 * "[vol: 0.40]" / "[vol: 1.00 MUTED]") into devices with wp_id set and
 * have_pactl=false.  Monitors never appear there. Returns devices stored. */
int  audio_parse_wpctl_status(const char *text, audio_state_t *as);

/* After parsing, resolve device->card indexes (by card_name) and the
 * is_default flags from default_sink/default_source. */
void audio_link(audio_state_t *as);

/* ---- Queries on a parsed model ---- */

static inline bool audio_has_mic(const audio_state_t *as) { return as && as->source_count > 0; }

/* Index of default device in sinks[]/sources[] or -1 (falls back to the
 * first device when no explicit default matches). */
int  audio_default_index(const audio_state_t *as, audio_dir_t dir);

/* True if profile creates at least one sink (OUTPUT) / source (INPUT). */
bool audio_profile_matches(const audio_profile_t *p, audio_dir_t dir);

/* Best profile in card to wake it for dir: highest priority among matching
 * profiles that are available (excluding "pro-audio" unless nothing else),
 * falling back to the highest-priority matching profile.  -1 if none. */
int  audio_card_best_profile(const audio_card_t *c, audio_dir_t dir);

/* Cards that currently expose no device for dir but have at least one
 * matching profile (e.g. "HD-Audio Generic" with Active Profile: off).
 * Fills out[] with card indexes, returns count. */
int  audio_sleeping_cards(const audio_state_t *as, audio_dir_t dir, int *out, int cap);

/* Short human label for a device row, e.g. "Elgato Wave 3 Analog Stereo". */
const char *audio_device_label(const audio_device_t *d);

/* ---- Live refresh & actions (pactl, wpctl fallback) ---- */

/* Re-query everything. Returns false if neither pactl nor wpctl worked
 * (model then has 0 devices and the panel hides audio extras). */
bool audio_refresh(audio_state_t *as);

/* Microphone (default source) volume / mute. */
void audio_set_source_volume(audio_state_t *as, int pct);
void audio_toggle_source_mute(audio_state_t *as);

/* Make device the default for its direction and move every running
 * sink-input / source-output onto it. */
bool audio_select_device(audio_state_t *as, audio_dir_t dir, int dev_idx);

/* Switch card profile (pactl set-card-profile), wait up to ~1.5 s for the
 * new sink/source of that card to appear, then make it default and move
 * active streams (the "wake a sleeping card" path).  Refreshes *as. */
bool audio_set_card_profile(audio_state_t *as, int card_idx, int profile_idx,
                            audio_dir_t dir);

/* Override the command runner (tests): argv is NULL-terminated, output
 * captured into out (may be NULL). Return value is the exit status. */
typedef int (*audio_runner_fn)(char *const argv[], char *out, size_t cap);
void audio_set_runner(audio_runner_fn fn);

#endif /* CURVE_SHELL_AUDIO_H */
