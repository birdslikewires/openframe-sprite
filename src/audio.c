// SPDX-License-Identifier: GPL-3.0-or-later
// audio.c: the volume of the sound card in use, read and set here through ALSA's mixer API
// (openframe-scripts' of-audio says which card and control): at every step of a drag, so in
// the process rather than a command each time. Sprite's user can, as the seat's (logind gives
// it the sound devices).
//
// A slider's 0-100 follows alsamixer's "mapped" volume (alsa-utils' volume_mapping.c): along
// how loud it sounds for a control with a wide dB range, rather than its raw steps, so the
// middle of the slider is half as loud rather than nearly silent.
#include <alsa/asoundlib.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "sprite.h"

#define MAX_LINEAR_DB_SCALE 24 // dB: up to this range, plain steps are near enough

static snd_mixer_t *mx;
static snd_mixer_elem_t *el;
static char mx_card[32], mx_ctl[64];

static void mixer_close(void) {
	if (mx) snd_mixer_close(mx);
	mx = NULL;
	el = NULL;
	mx_card[0] = mx_ctl[0] = 0;
}

// The control, opened once and kept while it's the one; false if it isn't there (yet: a
// software one appears once something has played).
static bool mixer_open(const char *card, const char *ctl) {
	if (!card || !card[0] || !ctl || !ctl[0]) { mixer_close(); return false; }
	if (mx && !strcmp(card, mx_card) && !strcmp(ctl, mx_ctl)) {
		snd_mixer_handle_events(mx); // (changed elsewhere since: alsactl, amixer)
		return true;
	}
	mixer_close();
	char dev[48];
	snprintf(dev, sizeof dev, "hw:CARD=%s", card);
	if (snd_mixer_open(&mx, 0) < 0) { mx = NULL; return false; }
	if (snd_mixer_attach(mx, dev) < 0 || snd_mixer_selem_register(mx, NULL, NULL) < 0 || snd_mixer_load(mx) < 0) {
		mixer_close();
		return false;
	}
	snd_mixer_selem_id_t *id;
	snd_mixer_selem_id_alloca(&id);
	snd_mixer_selem_id_set_index(id, 0);
	snd_mixer_selem_id_set_name(id, ctl);
	el = snd_mixer_find_selem(mx, id);
	if (!el || !snd_mixer_selem_has_playback_volume(el)) { mixer_close(); return false; }
	snprintf(mx_card, sizeof mx_card, "%s", card);
	snprintf(mx_ctl, sizeof mx_ctl, "%s", ctl);
	return true;
}

int audio_volume(const char *card, const char *ctl) {
	if (!mixer_open(card, ctl)) return -1;
	long min, max, v;
	double norm;
	if (snd_mixer_selem_get_playback_dB_range(el, &min, &max) < 0 || min >= max) {
		snd_mixer_selem_get_playback_volume_range(el, &min, &max);
		if (min >= max || snd_mixer_selem_get_playback_volume(el, SND_MIXER_SCHN_FRONT_LEFT, &v) < 0) return -1;
		norm = (double)(v - min) / (max - min);
	} else {
		if (snd_mixer_selem_get_playback_dB(el, SND_MIXER_SCHN_FRONT_LEFT, &v) < 0) return -1;
		if (max - min <= MAX_LINEAR_DB_SCALE * 100) norm = (double)(v - min) / (max - min);
		else {
			norm = pow(10, (v - max) / 6000.0);
			if (min != SND_CTL_TLV_DB_GAIN_MUTE) {
				double min_norm = pow(10, (min - max) / 6000.0);
				norm = (norm - min_norm) / (1 - min_norm);
			}
		}
	}
	int sw = 1;
	if (snd_mixer_selem_has_playback_switch(el)) snd_mixer_selem_get_playback_switch(el, SND_MIXER_SCHN_FRONT_LEFT, &sw);
	if (!sw) return 0; // muted: as good as nothing
	int p = (int)lrint(norm * 100);
	return p < 0 ? 0 : p > 100 ? 100 : p;
}

// A control has fewer levels than the slider (an OpenFrame 1's HDA Master has 32, 1.5 dB apart, which are 0, then 18% to 100% in steps of 1% to 6%), so a level asked for is rounded towards where the slider's going, so every step moves. Where it's going is from the level last asked for, not what that became: after 1% became 18%, 2% is still upwards (taken from 18%, it was rounded down to off, and a drag up from off ended at off or 18% by turns). Unless the volume's been changed elsewhere since (amixer, Shairport Sync), when it's from where it is now.
static int asked = -1, became = -1;

bool audio_set_volume(const char *card, const char *ctl, int pct) {
	if (!mixer_open(card, ctl)) return false;
	if (pct < 0) pct = 0;
	if (pct > 100) pct = 100;
	int was = audio_volume(card, ctl);
	int from = asked >= 0 && was == became ? asked : was;
	int dir = pct >= from ? 1 : -1;
	double vol = pct / 100.0;
	long min, max;
	int err;
	if (snd_mixer_selem_get_playback_dB_range(el, &min, &max) < 0 || min >= max) {
		snd_mixer_selem_get_playback_volume_range(el, &min, &max);
		err = snd_mixer_selem_set_playback_volume_all(el, lrint(vol * (max - min)) + min);
	} else if (max - min <= MAX_LINEAR_DB_SCALE * 100) {
		err = snd_mixer_selem_set_playback_dB_all(el, lrint(vol * (max - min)) + min, dir);
	} else {
		if (min != SND_CTL_TLV_DB_GAIN_MUTE) {
			double min_norm = pow(10, (min - max) / 6000.0);
			vol = vol * (1 - min_norm) + min_norm;
		}
		long db = vol > 0 ? lrint(6000.0 * log10(vol)) + max : min;
		err = snd_mixer_selem_set_playback_dB_all(el, db, dir);
	}
	// 0 is off, anything else on (a level on its own leaves a mute as it was)
	if (snd_mixer_selem_has_playback_switch(el)) snd_mixer_selem_set_playback_switch_all(el, pct > 0);
	asked = pct;
	became = audio_volume(card, ctl);
	return err >= 0;
}

// The control's level exactly as it is (its raw steps on each channel, and its switch), to put
// back just so: through audio_set_volume, rounded as a slider's moves are, it could come back a
// step off. False if there's no such control.
bool audio_volume_save(const char *card, const char *ctl, struct audio_level *l) {
	if (!mixer_open(card, ctl)) return false;
	for (int c = 0; c < 2; c++) {
		snd_mixer_selem_channel_id_t ch = c ? SND_MIXER_SCHN_FRONT_RIGHT : SND_MIXER_SCHN_FRONT_LEFT;
		if (!snd_mixer_selem_has_playback_channel(el, ch)) ch = SND_MIXER_SCHN_FRONT_LEFT;
		if (snd_mixer_selem_get_playback_volume(el, ch, &l->raw[c]) < 0) return false;
		l->sw[c] = 1;
		if (snd_mixer_selem_has_playback_switch(el)) snd_mixer_selem_get_playback_switch(el, ch, &l->sw[c]);
	}
	return true;
}
// Whether the control turned right down (audio_set_volume's 0) is silence: a switch, a bottom that's a mute, or one so low (-90 dB) it's as good as one. of-audio's Playback is: a software control, and at 0 it's silence (tried: every sample 0), though its scale says -51 dB. A DAC's whose lowest is only quiet isn't, nor one that says nothing in dB.
bool audio_mutes(const char *card, const char *ctl) {
	if (!mixer_open(card, ctl)) return false;
	if (!strcmp(ctl, "Playback") || snd_mixer_selem_has_playback_switch(el)) return true;
	long min, max;
	if (snd_mixer_selem_get_playback_dB_range(el, &min, &max) < 0 || min >= max) return false;
	return min == SND_CTL_TLV_DB_GAIN_MUTE || min <= -9000;
}

void audio_volume_restore(const char *card, const char *ctl, const struct audio_level *l) {
	if (!mixer_open(card, ctl)) return;
	for (int c = 0; c < 2; c++) {
		snd_mixer_selem_channel_id_t ch = c ? SND_MIXER_SCHN_FRONT_RIGHT : SND_MIXER_SCHN_FRONT_LEFT;
		if (!snd_mixer_selem_has_playback_channel(el, ch)) continue;
		snd_mixer_selem_set_playback_volume(el, ch, l->raw[c]);
		if (snd_mixer_selem_has_playback_switch(el)) snd_mixer_selem_set_playback_switch(el, ch, l->sw[c]);
	}
	asked = became = -1; // (the sliders' rounding starts afresh from what's there)
}

/* ---- the test sound: left, then right, then both, synthesized as it plays ---- */
//
// A rising three-note chime on the left, the same a few notes higher on the right, then the
// whole chord in both: which side is which, and that they're the right way round. Made here,
// as it goes, into ALSA's default (wherever of-audio sends the sound, at its volume, or
// straight to a DAC), on a thread of its own so the shell carries on drawing.
#define TS_RATE 44100
#define TS_SECS 4.1  // the chord dies away by itself in about two seconds
#define TS_FADE 0.05 // the last 50 ms (by then 43 dB down) to exactly nothing: no click at the end
static atomic_int ts_state;      // 0 idle, 1 playing, -1 couldn't (since the last ask)
static double ts_started;

struct ts_note { double at, freq, decay; int side; }; // side: -1 left, 1 right, 0 both
static const struct ts_note ts_notes[] = {
	{ 0.00, 523.25, 0.35, -1 }, { 0.13, 659.25, 0.35, -1 }, { 0.26, 783.99, 0.45, -1 },   // C5 E5 G5
	{ 0.95, 783.99, 0.35, 1 },  { 1.08, 1046.50, 0.35, 1 }, { 1.21, 1318.51, 0.45, 1 },  // G5 C6 E6
	{ 2.03, 523.25, 0.42, 0 },  { 2.03, 659.25, 0.42, 0 },  { 2.03, 783.99, 0.42, 0 },   // C major,
	{ 2.06, 1046.50, 0.37, 0 },                                                          // both
};

// A bell-ish tone: the note and two softer overtones (from it: sin 2w = 2 sin w cos w,
// sin 3w = 3 sin w - 4 sin^3 w), a 4 ms rise (no click) and a decay. Each note's oscillator
// turns by a fixed step and its level falls by a fixed factor per sample, so making the
// whole sound takes a few tens of milliseconds on the Atom rather than most of a second.
struct ts_osc { double s, c, ds, dc, env, fall; long start, rise; };
static void ts_osc_init(struct ts_osc *o, const struct ts_note *n) {
	double w = 2 * M_PI * n->freq / TS_RATE;
	o->s = 0; o->c = 1; o->ds = sin(w); o->dc = cos(w);
	o->env = 1; o->fall = exp(-1.0 / (n->decay * TS_RATE));
	o->start = lrint(n->at * TS_RATE); o->rise = lrint(0.004 * TS_RATE);
}
static double ts_osc_next(struct ts_osc *o, long f) {
	if (f < o->start) return 0;
	double s = o->s, c = o->c, v = (s + 0.25 * 2 * s * c + 0.08 * (3 * s - 4 * s * s * s)) * o->env;
	long a = f - o->start;
	if (a < o->rise) v *= (double)a / o->rise;
	o->s = s * o->dc + c * o->ds; // turn on by one step
	o->c = c * o->dc - s * o->ds;
	o->env *= o->fall;
	return v;
}

static double now_s(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

// All of it made first, then played: made as it played, the thread could fall behind for a
// moment just as it started (the shell busy drawing the tap), and the gap clicked.
static void *ts_play(void *arg) {
	long total = (long)(TS_SECS * TS_RATE), fade = (long)(TS_FADE * TS_RATE);
	int16_t *buf = malloc(total * 2 * sizeof *buf);
	if (!buf) { ts_state = -1; return NULL; }
	enum { N = sizeof ts_notes / sizeof ts_notes[0] };
	struct ts_osc osc[N];
	for (int k = 0; k < N; k++) ts_osc_init(&osc[k], &ts_notes[k]);
	for (long f = 0; f < total; f++) {
		double l = 0, r = 0;
		for (int k = 0; k < N; k++) {
			double v = ts_osc_next(&osc[k], f);
			if (ts_notes[k].side <= 0) l += v;
			if (ts_notes[k].side >= 0) r += v;
		}
		// about 6 dB below full scale at the loudest (the chord), whatever the volume
		double g = 0.14 * 32767;
		if (f > total - fade) g *= 0.5 + 0.5 * cos(M_PI * (f - (total - fade)) / fade);
		buf[2 * f] = (int16_t)lrint(l * g);
		buf[2 * f + 1] = (int16_t)lrint(r * g);
	}
	snd_pcm_t *pcm;
	// (opened without waiting: a DAC that's direct, and taken, would hold it here till it's let go)
	if (snd_pcm_open(&pcm, "default", SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK) < 0) { free(buf); ts_state = -1; return NULL; }
	snd_pcm_nonblock(pcm, 0);
	if (snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED, 2, TS_RATE, 1, 400000) < 0) {
		snd_pcm_close(pcm);
		free(buf);
		ts_state = -1;
		return NULL;
	}
	ts_started = now_s();
	for (long done = 0; done < total;) {
		snd_pcm_sframes_t w = snd_pcm_writei(pcm, buf + 2 * done, total - done);
		if (w < 0) w = snd_pcm_recover(pcm, (int)w, 1);
		if (w < 0) { snd_pcm_close(pcm); free(buf); ts_state = -1; return NULL; }
		done += w;
	}
	snd_pcm_drain(pcm);
	snd_pcm_close(pcm);
	free(buf);
	ts_state = 0;
	return NULL;
}

bool audio_test_sound(void) {
	int idle = 0;
	if (!atomic_compare_exchange_strong(&ts_state, &idle, 1)) {
		if (idle != -1) return false;  // still playing
		ts_state = 1;                   // (after one that couldn't)
	}
	ts_started = now_s();
	// ALSA reads its settings once in a process and keeps them (it looks again only if its
	// own alsa.conf changes, not /etc/asound.conf, which of-audio writes): dropped here, on
	// the shell's thread, so the sound goes where the output is now, not where it was when
	// sprite first made a sound.
	snd_config_update_free_global();
	pthread_t th;
	pthread_attr_t a;
	pthread_attr_init(&a);
	pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
	bool ok = pthread_create(&th, &a, ts_play, NULL) == 0;
	pthread_attr_destroy(&a);
	if (!ok) ts_state = 0;
	return ok;
}

// What it's doing: 0 nothing, 1 the left, 2 the right, 3 both, -1 it couldn't play.
int audio_test_state(void) {
	int s = ts_state;
	if (s <= 0) return s;
	double t = now_s() - ts_started;
	return t < 0.9 ? 1 : t < 2.0 ? 2 : 3; // (the label for "both" stays on to the end)
}
void audio_test_seen(void) { int f = -1; atomic_compare_exchange_strong(&ts_state, &f, 0); }

/* ---- the alarm's sound: a bell rung four times, a pause, and again, till it's stopped ---- */
//
// The test sound's bell, struck high and low by turns, in both ears. It starts at a fifth of
// its full level and rises to it over its first half minute, so it wakes rather than startles,
// but doesn't stay quiet. Each output starts with a moment of silence (AL_LEAD), so whatever a
// card does as it starts, and the volume the shell raises once it has (audio_alarm_started),
// is over before the first strike.
//
// It plays on ALSA's default (where the OpenFrame's sound goes) and, when that's a USB DAC, on
// the OpenFrame's own card as well (audio_alarm_extra): a DAC can't say whether the amplifier
// behind it is on. Each output's its own: one that won't open (a DAC that's direct, and taken
// by something else) or that fails or stalls (pulled out as it rings) is tried again every
// second, and the other plays on. Nothing here waits on a card: everything's opened and
// written without blocking, a little at a time, so a stop is always prompt and the shell's
// thread is never held up.
#define AL_PHRASE 1.6   // seconds
#define AL_LEAD 0.35    // seconds of silence first
#define AL_TAIL 0.08    // the phrase's last this, faded to nothing: no click as it goes round
#define AL_STEP_US 20000
#define AL_RISE 30.0    // seconds to full level
#define AL_FROM 0.2     // the level it starts at
#define AL_RETRY 1.0    // seconds between tries at an output that won't play
#define AL_STALL 2.0    // seconds of an output taking nothing: stalled, so it's opened again
enum { AL_MAIN, AL_EXTRA, AL_SLOTS };
static atomic_int al_state;      // 0 not playing, 1 playing (or about to), -1 nothing will play
static atomic_bool al_started;   // an output's actually running
static atomic_bool al_stop;
static pthread_t al_thread;
static bool al_running;          // al_thread is there to be joined
static pthread_mutex_t al_lock = PTHREAD_MUTEX_INITIALIZER;
static char al_extra[64];        // another device it plays on too (under al_lock): of-audio's alert_dac (a DAC alarms ring through too), or, before of-audio had alert, the OpenFrame's own card while the sound goes elsewhere
static char al_main[32];         // where it plays: of-audio's alert (the OpenFrame's own card, never a DAC), or the default before of-audio had one

static const struct ts_note al_notes[] = {
	{ 0.00, 1318.51, 0.28, 0 }, { 0.17, 1046.50, 0.28, 0 }, { 0.34, 1318.51, 0.28, 0 }, { 0.51, 1046.50, 0.40, 0 }, // E6 C6 E6 C6
};

struct al_slot {
	char dev[64];
	snd_pcm_t *pcm;
	long pos, frames;       // where it is in the phrase; frames written since it opened
	double retry_at, last_taken;
	bool failed_said;
};

static snd_pcm_t *al_open(const char *dev) {
	snd_pcm_t *pcm;
	if (snd_pcm_open(&pcm, dev, SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK) < 0) return NULL;
	if (snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED, 2, TS_RATE, 1, 200000) < 0) {
		snd_pcm_close(pcm);
		return NULL;
	}
	return pcm;
}

static void al_close(struct al_slot *s, double retry_at) {
	if (s->pcm) {
		snd_pcm_drop(s->pcm);
		snd_pcm_close(s->pcm);
	}
	s->pcm = NULL;
	s->retry_at = retry_at;
}

// As much as it'll take, now
static bool al_feed(struct al_slot *s, const double *phrase, long total, int16_t *buf, double now, double level) {
	snd_pcm_sframes_t avail = snd_pcm_avail_update(s->pcm);
	if (avail < 0) {
		if (snd_pcm_recover(s->pcm, (int)avail, 1) < 0) return false;
		avail = snd_pcm_avail_update(s->pcm);
		if (avail < 0) return false;
	}
	snd_pcm_state_t st = snd_pcm_state(s->pcm);
	if (avail > 0 || st != SND_PCM_STATE_RUNNING) s->last_taken = now;
	else if (now - s->last_taken > AL_STALL) return false;
	if (st == SND_PCM_STATE_RUNNING) al_started = true;
	long lead = lrint(AL_LEAD * TS_RATE), tail = lrint(AL_TAIL * TS_RATE);
	while (avail > 0) {
		long n = avail < 2205 ? avail : 2205;
		for (long f = 0; f < n; f++, s->frames++) {
			double v = 0;
			if (s->frames >= lead) {
				v = phrase[s->pos] * 0.3 * 32767 * level;
				if (s->pos >= total - tail) v *= 0.5 + 0.5 * cos(M_PI * (s->pos - (total - tail)) / tail);
				if (v > 32767) v = 32767;
				if (v < -32767) v = -32767;
				if (++s->pos == total) s->pos = 0;
			}
			buf[2 * f] = buf[2 * f + 1] = (int16_t)lrint(v);
		}
		snd_pcm_sframes_t w = snd_pcm_writei(s->pcm, buf, n);
		if (w == -EAGAIN) w = 0;
		if (w < 0 && (w = snd_pcm_recover(s->pcm, (int)w, 1)) < 0) return false;
		if (w < n) { // (what it didn't take, it's given again next time)
			s->frames -= n - w;
			s->pos = s->frames < lead ? 0 : (s->frames - lead) % total;
			break;
		}
		avail -= w;
	}
	return true;
}

static void *al_play(void *arg) {
	long total = lrint(AL_PHRASE * TS_RATE);
	double *phrase = calloc(total, sizeof *phrase);
	int16_t *buf = malloc(2205 * 2 * sizeof *buf);
	if (!phrase || !buf) { free(phrase); free(buf); al_state = -1; return NULL; }
	enum { N = sizeof al_notes / sizeof al_notes[0] };
	struct ts_osc osc[N];
	for (int k = 0; k < N; k++) ts_osc_init(&osc[k], &al_notes[k]);
	for (long f = 0; f < total; f++)
		for (int k = 0; k < N; k++) phrase[f] += ts_osc_next(&osc[k], f);
	struct al_slot slot[AL_SLOTS] = { 0 };
	pthread_mutex_lock(&al_lock);
	snprintf(slot[AL_MAIN].dev, sizeof slot[AL_MAIN].dev, "%s", al_main);
	pthread_mutex_unlock(&al_lock);
	double began = now_s();
	while (!al_stop) {
		double now = now_s();
		pthread_mutex_lock(&al_lock);
		char extra[64] = "";
		snprintf(extra, sizeof extra, "%s", al_extra);
		pthread_mutex_unlock(&al_lock);
		if (strcmp(extra, slot[AL_EXTRA].dev)) { // (the sound's gone to another card meanwhile)
			al_close(&slot[AL_EXTRA], 0);
			snprintf(slot[AL_EXTRA].dev, sizeof slot[AL_EXTRA].dev, "%s", extra);
		}
		// the level by how long it's been ringing (the same on every output, and kept by one opened again)
		double t = now - began - AL_LEAD;
		double level = t >= AL_RISE ? 1 : t <= 0 ? AL_FROM : AL_FROM + (1 - AL_FROM) * t / AL_RISE;
		int open = 0;
		for (int i = 0; i < AL_SLOTS; i++) {
			struct al_slot *s = &slot[i];
			if (!s->dev[0]) continue;
			if (!s->pcm && now >= s->retry_at) {
				if ((s->pcm = al_open(s->dev))) {
					s->pos = s->frames = 0;
					s->last_taken = now;
					if (s->failed_said) fprintf(stderr, "sprite: alarm: %s plays it now\n", s->dev);
					s->failed_said = false;
				} else {
					if (!s->failed_said) fprintf(stderr, "sprite: alarm: %s won't play it: tried again each second\n", s->dev);
					s->failed_said = true;
					s->retry_at = now + AL_RETRY;
				}
			}
			if (s->pcm && !al_feed(s, phrase, total, buf, now, level)) {
				fprintf(stderr, "sprite: alarm: %s stopped playing it: tried again each second\n", s->dev);
				s->failed_said = true;
				al_close(s, now + AL_RETRY);
			}
			if (s->pcm) open++;
		}
		// nothing at all, a moment after starting: the shell says so (and it's still tried)
		al_state = open || now - began < 1.5 ? 1 : -1;
		usleep(AL_STEP_US);
	}
	for (int i = 0; i < AL_SLOTS; i++) al_close(&slot[i], 0);
	free(phrase);
	free(buf);
	return NULL;
}

void audio_alarm_start(const char *dev, const char *extra_dev) {
	audio_alarm_stop();
	pthread_mutex_lock(&al_lock);
	snprintf(al_main, sizeof al_main, "%s", dev && dev[0] ? dev : "default");
	pthread_mutex_unlock(&al_lock);
	audio_alarm_extra(extra_dev);
	snd_config_update_free_global(); // (where the sound goes now: see audio_test_sound)
	al_stop = false;
	al_started = false;
	al_state = 1;
	al_running = pthread_create(&al_thread, NULL, al_play, NULL) == 0;
	if (!al_running) al_state = -1;
}

void audio_alarm_extra(const char *dev) {
	pthread_mutex_lock(&al_lock);
	snprintf(al_extra, sizeof al_extra, "%s", dev ? dev : "");
	pthread_mutex_unlock(&al_lock);
}

void audio_alarm_stop(void) {
	if (!al_running) return;
	al_stop = true;
	pthread_join(al_thread, NULL); // (a step of AL_STEP_US at most, as nothing in it blocks)
	al_running = false;
	al_state = 0;
	al_started = false;
}

int audio_alarm_state(void) { return al_state; }
bool audio_alarm_started(void) { return al_started; }

/* ---- a USB DAC's connection, from what the kernel says of it in /proc ---- */
//
// Its name and how it's connected (/proc/asound/cards: "Audient iD4 at usb-..., high speed"),
// what it takes (its stream0's playback formats: bits, rates, and how it keeps time,
// keeping the time itself), and, as it plays, at what (stream0 again: the format in use, by
// its altset, and the momentary rate). Readable by anyone, so no helper's needed.
// v into a list of n, kept in order and without repeats, up to max (false: it was full)
static bool list_add(int *list, int *n, int max, int v) {
	int i = 0;
	while (i < *n && list[i] < v) i++;
	if (i < *n && list[i] == v) return true;
	if (*n >= max) return false;
	memmove(list + i + 1, list + i, (size_t)(*n - i) * sizeof *list);
	list[i] = v;
	(*n)++;
	return true;
}

// An altset's PCM (its bits, and rates in p) into d's, by its bit depth
static void pcm_add(struct audio_dac *d, const struct audio_pcm *p) {
	if (p->bits <= 0 || (!p->n_rates && !p->continuous)) return;
	int i = 0;
	while (i < d->n_pcm && d->pcm[i].bits < p->bits) i++;
	if (i == d->n_pcm || d->pcm[i].bits != p->bits) {
		if (d->n_pcm >= 8) return;
		memmove(d->pcm + i + 1, d->pcm + i, (size_t)(d->n_pcm - i) * sizeof *d->pcm);
		memset(d->pcm + i, 0, sizeof *d->pcm);
		d->pcm[i].bits = p->bits;
		d->pcm[i].lo = p->lo;
		d->n_pcm++;
	}
	struct audio_pcm *g = &d->pcm[i];
	for (int k = 0; k < p->n_rates; k++)
		if (!list_add(g->rates, &g->n_rates, 32, p->rates[k])) g->more = true;
	g->more |= p->more;
	g->continuous |= p->continuous;
	if (p->lo < g->lo) g->lo = p->lo;
	if (p->hi > g->hi) g->hi = p->hi;
	if (p->bits > d->bits_max) d->bits_max = p->bits;
	if (!d->bits_min || p->bits < d->bits_min) d->bits_min = p->bits;
}

// An altset's format, from its Format: line: 'p' PCM (S16_LE, S24_3LE, S32_LE, U8, FLOAT_LE), 'd' native DSD, with its bits per sample in *dsd_bits; 0 anything else
static char stream_kind(const char *fmt, int *dsd_bits) {
	if (!strncmp(fmt, "DSD_U", 5)) { *dsd_bits = atoi(fmt + 5); return *dsd_bits > 0 ? 'd' : 0; }
	if ((fmt[0] == 'S' || fmt[0] == 'U') && fmt[1] >= '0' && fmt[1] <= '9') return 'p';
	if (!strncmp(fmt, "FLOAT", 5)) return 'p';
	return 0;
}

// What a usb-audio DAC takes, from its stream0 (f): its playback altsets, the bits and rates of each,
// how it keeps time, and the format and rate it's playing at
static void stream_read(FILE *f, struct audio_dac *d) {
	char line[1024]; // (a Rates line can be long: a DAC listing every rate to 768 kHz)
	// the playback altsets (their format's bits) and the running one
	int altset = -1, alt_bits[16] = { 0 }, run_alt = -1, dsd_bits = 0;
	char kind = 0; // the altset's format (stream_kind)
	struct audio_pcm alt = { 0 }; // its PCM, till the next altset (pcm_add)
	bool playback = false;
	d->rate_min = 1 << 30;
	while (fgets(line, sizeof line, f)) {
		char *v;
		// an altset's done: at the next, or the end of playback's
		if (kind == 'p' && (strstr(line, "Altset ") || strstr(line, "Interface ") || !strncmp(line, "Capture:", 8)) && !strstr(line, "Altset = ") && !strstr(line, "EP ")) {
			pcm_add(d, &alt);
			kind = 0;
		}
		if (!strncmp(line, "Playback:", 9)) { playback = true; continue; }
		if (!strncmp(line, "Capture:", 8)) playback = false;
		if (!playback) continue;
		if (strstr(line, "Status: Running")) d->running = true;
		else if ((v = strstr(line, "Altset = "))) run_alt = atoi(v + 9);
		else if ((v = strstr(line, "Momentary freq = "))) d->run_rate = atoi(v + 17);
		else if ((v = strstr(line, "Altset ")) && !strstr(line, "EP ")) { altset = atoi(v + 7); kind = 0; }
		else if ((v = strstr(line, "Format: "))) {
			char fmt[32] = "";
			sscanf(v + 8, "%31s", fmt);
			kind = stream_kind(fmt, &dsd_bits);
			memset(&alt, 0, sizeof alt);
			alt.lo = 1 << 30;
			// its bits from the format, till a Bits: line says (24 in S32_LE, say)
			alt.bits = !strncmp(fmt, "FLOAT", 5) ? 32 : atoi(fmt + (fmt[0] == 'S' || fmt[0] == 'U' ? 1 : 0));
			if (altset >= 0 && altset < 16) alt_bits[altset] = kind == 'p' ? alt.bits : 0;
		}
		else if ((v = strstr(line, "Channels: ")) && atoi(v + 10) > d->channels) d->channels = atoi(v + 10);
		else if (strstr(line, "Endpoint:") && !strstr(line, "Sync") && !d->sync) // (its first playback endpoint's)
			d->sync = strstr(line, "(ASYNC)") ? 'a' : strstr(line, "(ADAPTIVE)") ? 'd' : strstr(line, "(SYNC)") ? 's' : 0;
		else if ((v = strstr(line, "Bits: "))) {
			int b = atoi(v + 6);
			if (kind != 'p' || b <= 0) continue; // (DSD's bits aren't PCM's)
			if (altset >= 0 && altset < 16) alt_bits[altset] = b;
			alt.bits = b;
		} else if ((v = strstr(line, "Rates: ")) && kind == 'd') {
			// native DSD: its rate in samples of dsd_bits bits, so DSD64 (2.8224 MHz) is 88200 at DSD_U32
			for (char *p = v + 7; *p;) {
				if (*p >= '0' && *p <= '9') {
					long r = strtol(p, &p, 10);
					long m = r * dsd_bits / 44100;
					if (m >= 32 && r * dsd_bits % 44100 == 0) list_add(d->dsd, &d->n_dsd, 8, (int)m);
				} else p++;
			}
		} else if ((v = strstr(line, "Rates: ")) && kind == 'p') {
			if (strstr(v, "continuous")) alt.continuous = true;
			for (char *p = v + 7; *p;) {
				if (*p >= '0' && *p <= '9') {
					int r = (int)strtol(p, &p, 10);
					if (r >= 8000) {
						if (r < d->rate_min) d->rate_min = r;
						if (r > d->rate_max) d->rate_max = r;
						if (r < alt.lo) alt.lo = r;
						if (r > alt.hi) alt.hi = r;
						if (!list_add(alt.rates, &alt.n_rates, 32, r)) alt.more = true;
					}
				} else p++;
			}
		}
	}
	if (kind == 'p') pcm_add(d, &alt); // (the last)
	if (d->rate_min == 1 << 30) d->rate_min = 0;
	if (d->running && run_alt >= 0 && run_alt < 16) d->run_bits = alt_bits[run_alt];
}

// Where the kernel's files are read from: "" on the OpenFrame, a stand-in tree for a test.
#ifndef AUDIO_ROOT
#define AUDIO_ROOT ""
#endif

// USB card n's device's attribute in sysfs (speed, idVendor), into o (false: there's none).
// The card's device is its USB interface, and the attribute is on the device above it.
static bool card_usb_attr(int n, const char *attr, char *o, size_t len) {
	char path[96];
	snprintf(path, sizeof path, AUDIO_ROOT "/sys/class/sound/card%d/device/../%s", n, attr);
	FILE *f = fopen(path, "r");
	if (!f) return false;
	bool ok = fgets(o, (int)len, f) != NULL;
	fclose(f);
	if (ok) o[strcspn(o, "\n")] = 0;
	return ok && o[0];
}

// M2Tech's hiFace, and the DACs built on it (North Star, Rockna, CHORD and others), have a driver
// of their own, snd-usb-hiface, and no stream0, so what they take is the driver's: stereo at 44.1
// to 192 kHz, and 352.8 and 384 kHz too on M2Tech's Young (04b4:0384). It's sent to them as
// S32_LE and goes on over S/PDIF, which carries 24 bits of each sample, so 24-bit is what they
// take, and what they're playing as it's opened at S32_LE. How they keep time isn't said.
static void hiface_info(int n, struct audio_dac *d) {
	static const int rates[] = { 44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000 };
	char v[8], p[8];
	int count = card_usb_attr(n, "idVendor", v, sizeof v) && card_usb_attr(n, "idProduct", p, sizeof p) &&
		    !strcmp(v, "04b4") && !strcmp(p, "0384") ? 8 : 6;
	struct audio_pcm pcm = { .bits = 24, .lo = rates[0], .hi = rates[count - 1] };
	for (int i = 0; i < count; i++) pcm.rates[pcm.n_rates++] = rates[i];
	pcm_add(d, &pcm);
	d->channels = 2;
	d->rate_min = rates[0];
	d->rate_max = rates[count - 1];
	d->run_bits = 24;
}

bool audio_dac_info(const char *card, struct audio_dac *d) {
	memset(d, 0, sizeof *d);
	char line[1024], want[40], path[96], drv[24] = ""; // (drv: its driver, USB-Audio for most)
	snprintf(want, sizeof want, "[%s", card);
	FILE *f = fopen(AUDIO_ROOT "/proc/asound/cards", "r");
	if (!f) return false;
	int n = -1;
	while (fgets(line, sizeof line, f)) {
		char *b = strchr(line, '[');
		if (!b || strncmp(b, want, strlen(want)) || (b[strlen(want)] != ' ' && b[strlen(want)] != ']')) continue;
		n = atoi(line);
		char *dv = strstr(b, "]: ");
		if (dv) sscanf(dv + 3, "%23s", drv);
		if (fgets(line, sizeof line, f)) {
			line[strcspn(line, "\n")] = 0;
			char *s = line + strspn(line, " ");
			char *at = strstr(s, " at usb-"), *sp = strrchr(s, ',');
			if (sp) snprintf(d->speed, sizeof d->speed, "%s", sp + 2);
			if (at) *at = 0;
			snprintf(d->name, sizeof d->name, "%s", s);
		}
		break;
	}
	fclose(f);
	if (n < 0) return false;
	// how it's connected, from sysfs when its name in /proc doesn't say (a hiFace's doesn't)
	char speed[12];
	if (!d->speed[0] && card_usb_attr(n, "speed", speed, sizeof speed)) {
		int mbit = atoi(speed);
		snprintf(d->speed, sizeof d->speed, "%s", mbit >= 5000 ? "super speed" : mbit == 480 ? "high speed" : mbit == 12 ? "full speed" : !strcmp(speed, "1.5") ? "low speed" : "");
	}
	snprintf(path, sizeof path, AUDIO_ROOT "/proc/asound/card%d/stream0", n);
	if ((f = fopen(path, "r"))) {
		stream_read(f, d);
		fclose(f);
	} else if (!strcmp(drv, "snd-usb-hiface")) hiface_info(n, d);
	else return false;
	// What it was opened at, exactly (hw_params: "closed" while nothing plays; the kernel has it
	// from 6.18.65, with SND_VERBOSE_PROCFS). The bits from the format, but S32_LE carries as
	// many as the altset in use says (24 in 32 on most DACs). Its status file isn't used: through
	// the mixer (dmix) it says nothing about what's being played.
	for (int dev = 0; dev < 4 && !d->hw_rate; dev++) {
		snprintf(path, sizeof path, AUDIO_ROOT "/proc/asound/card%d/pcm%dp/sub0/hw_params", n, dev);
		if (!(f = fopen(path, "r"))) continue;
		d->hw_known = true;
		char fmt[24] = "";
		int rate = 0;
		while (fgets(line, sizeof line, f)) {
			if (!strncmp(line, "format: ", 8)) sscanf(line + 8, "%23s", fmt);
			else if (!strncmp(line, "rate: ", 6)) rate = atoi(line + 6);
		}
		fclose(f);
		if (!rate || !fmt[0]) continue;
		d->hw_rate = rate;
		if (!strncmp(fmt, "DSD_U", 5)) { d->hw_dsd = (int)((long)rate * atoi(fmt + 5) / 44100); continue; }
		d->hw_bits = !strncmp(fmt, "S16", 3) || !strncmp(fmt, "U16", 3) ? 16
			   : !strncmp(fmt, "S24", 3) || !strncmp(fmt, "U24", 3) ? 24
			   : !strncmp(fmt, "S32", 3) || !strncmp(fmt, "U32", 3) ? (d->run_bits ? d->run_bits : 32)
			   : 0;
	}
	return true;
}
