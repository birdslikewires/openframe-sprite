// SPDX-License-Identifier: GPL-3.0-or-later
// alarms.c: the alarms, when each is due, and ringing them. The screens are shell.c's (the
// Alarms page, and the one that shows while an alarm rings); this is what they're kept in, and
// what decides when one rings.
//
// An alarm is a time of day, and the days it rings on (none: once, at that time's next turn),
// with how long it rings unanswered, its snooze and its volume.
// Whether one's due is worked out once a second, as the bar's clock is drawn, from the wall
// clock as it is then: never from a timer set hours ahead, as the clock jumps when the network
// first sets it (OpenFrames have no clock battery), and nothing rings while the time isn't
// known. One that's due but was missed (Sprite restarting, a power cut, the clock put forward
// past it) still rings if it's at most ALARM_LATE_S late. Each remembers the last day it was
// dealt with, so it rings once a day however often Sprite starts, and when it was set, so one
// set for a time that's just gone doesn't ring at once.
//
// Kept in Sprite's state directory, alarms.txt, replaced whole (written, synced, renamed): a
// power cut leaves the old file or the new one. It's written as alarms are changed, as one
// rings, and as it's stopped or snoozed, so a ringing alarm (or a snoozed one) carries on
// after Sprite starts again. Alongside it, alarm-next says when the next one rings (and
// whether one's ringing) for openframe-scripts' of-update, which doesn't restart the
// OpenFrame for an update just before an alarm, or while one rings.
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "sprite.h"

#define ALARM_LATE_S (15 * 60) // a missed alarm still rings this late
#define RING_MIN_DEFAULT 5
#define SNOOZE_MIN_DEFAULT 5
#define VOLUME_DEFAULT 70

static struct alarm alarms[ALARMS_MAX];
static int n_alarms;
static int ringing = -1;  // the alarm ringing, or -1
static bool told;         // the shell's been told it rings (it's put up its screen)
static bool trying;       // the Try it button's ring (alarms_try)
static bool loaded;

static const char *path(const char *name) {
	static char p[2][256];
	static int k;
	k = !k;
	const char *state = getenv("STATE_DIRECTORY"), *home = getenv("HOME");
	if (state && state[0]) snprintf(p[k], sizeof p[k], "%s/%s", state, name);
	else snprintf(p[k], sizeof p[k], "%s/.local/state/sprite/%s", home && home[0] ? home : "/tmp", name);
	return p[k];
}

// Written whole, synced, then renamed over the old one
static void write_file(const char *name, const char *text) {
	char dir[256], tmp[300];
	const char *p = path(name);
	snprintf(dir, sizeof dir, "%s", p);
	for (char *s = dir + 1; (s = strchr(s, '/')); *s++ = '/') { *s = 0; mkdir(dir, 0755); }
	snprintf(tmp, sizeof tmp, "%s.new", p);
	FILE *f = fopen(tmp, "w");
	if (!f) { fprintf(stderr, "sprite: can't write %s: %s\n", tmp, strerror(errno)); return; }
	fputs(text, f);
	fflush(f);
	fsync(fileno(f));
	fclose(f);
	if (rename(tmp, p) != 0) fprintf(stderr, "sprite: can't replace %s: %s\n", p, strerror(errno));
}

static long long now_s(void) { return (long long)time(NULL); }

// A local day as a number, 20261211, and its weekday, Monday 0 to Sunday 6
static int day_num(const struct tm *t) { return (t->tm_year + 1900) * 10000 + (t->tm_mon + 1) * 100 + t->tm_mday; }
static int weekday(const struct tm *t) { return (t->tm_wday + 6) % 7; }

// When alarm a would ring on the day d days from today (0 today, -1 yesterday), or 0 if it
// doesn't ring that day; *day gets that day's number. The time is the local time on that day
// (a clock change's missing hour gives the time after it; its repeated one, the first)
static long long occurrence(const struct alarm *a, long long now, int d, int *day) {
	time_t t = (time_t)now;
	struct tm tm;
	localtime_r(&t, &tm);
	tm.tm_mday += d;
	tm.tm_hour = a->hour;
	tm.tm_min = a->min;
	tm.tm_sec = 0;
	tm.tm_isdst = -1;
	time_t at = mktime(&tm); // (normalises the day too)
	if (at == (time_t)-1) return 0;
	*day = day_num(&tm);
	if (a->days && !(a->days & (1 << weekday(&tm)))) return 0;
	return (long long)at;
}

/* ---- the file ---- */

static char *days_text(uint8_t days, char *o) {
	if (!days) { strcpy(o, "once"); return o; }
	int n = 0;
	for (int i = 0; i < 7; i++) if (days & (1 << i)) o[n++] = '1' + i;
	o[n] = 0;
	return o;
}

static uint8_t days_parse(const char *s) {
	uint8_t d = 0;
	for (; *s; s++) if (*s >= '1' && *s <= '7') d |= 1 << (*s - '1');
	return d;
}

static void next_write(void);

// Its ringing, snooze and volume: the defaults if all (a new alarm), or where they're missing or out of range
void alarms_defaults(struct alarm *a, bool all) {
	if (all || a->ring_min < 1 || a->ring_min > 60) a->ring_min = RING_MIN_DEFAULT;
	if (all || a->snooze_min < 1 || a->snooze_min > 60) a->snooze_min = SNOOZE_MIN_DEFAULT;
	if (all || a->volume < 1 || a->volume > 100) a->volume = all || a->volume > 100 ? VOLUME_DEFAULT : 1; // (never silent)
}

void alarms_save(void) {
	static char text[ALARMS_MAX * 220 + 600];
	size_t n = 0;
	n += snprintf(text + n, sizeof text - n,
		      "# Sprite's alarms, as they're set in Alarms on the screen: change them there.\n"
		      "# alarm, on or off, time, days (1 Monday to 7 Sunday, or once), sound, rings for (minutes),\n"
		      "# snooze (minutes), volume, when it was set, the day it last rang (or was missed),\n"
		      "# snoozed till, ringing till, name\n");
	for (int i = 0; i < n_alarms; i++) {
		const struct alarm *a = &alarms[i];
		char d[8];
		n += snprintf(text + n, sizeof text - n, "alarm\t%s\t%02d:%02d\t%s\t%s\t%d\t%d\t%d\t%lld\t%d\t%lld\t%lld\t%s\n",
			      a->on ? "on" : "off", a->hour, a->min, days_text(a->days, d), a->sound[0] ? a->sound : "chime",
			      a->ring_min, a->snooze_min, a->volume, a->since, a->done_day, a->snooze, a->ring_until, a->label);
		if (n >= sizeof text) break;
	}
	write_file("alarms.txt", text);
	next_write();
}

static void load(void) {
	loaded = true;
	n_alarms = 0;
	FILE *f = fopen(path("alarms.txt"), "r");
	if (!f) return;
	char l[512];
	while (fgets(l, sizeof l, f)) {
		l[strcspn(l, "\n")] = 0;
		if (!strncmp(l, "alarm\t", 6) && n_alarms < ALARMS_MAX) {
			char *field[12] = { 0 }, *s = l + 6;
			int k = 0;
			while (k < 12) {
				field[k++] = s;
				if (k == 12) break; // (the name, last, is the rest of the line)
				char *tab = strchr(s, '\t');
				if (!tab) break;
				*tab = 0;
				s = tab + 1;
			}
			if (k < 11) continue;
			struct alarm *a = &alarms[n_alarms];
			memset(a, 0, sizeof *a);
			int h, m;
			if (sscanf(field[1], "%d:%d", &h, &m) != 2 || h < 0 || h > 23 || m < 0 || m > 59) continue;
			a->on = !strcmp(field[0], "on");
			a->hour = h;
			a->min = m;
			a->days = strcmp(field[2], "once") ? days_parse(field[2]) : 0;
			snprintf(a->sound, sizeof a->sound, "%s", field[3]);
			a->ring_min = atoi(field[4]);
			a->snooze_min = atoi(field[5]);
			a->volume = atoi(field[6]);
			alarms_defaults(a, false);
			a->since = atoll(field[7]);
			a->done_day = atoi(field[8]);
			a->snooze = atoll(field[9]);
			a->ring_until = atoll(field[10]);
			snprintf(a->label, sizeof a->label, "%s", k == 12 ? field[11] : "");
			n_alarms++;
		}
	}
	fclose(f);
}

/* ---- what's next ---- */

// When alarm a rings next, from now, or 0 if it won't (switched off, and not snoozed)
long long alarms_when(const struct alarm *a) {
	long long now = now_s(), best = 0;
	if (a->snooze > now - ALARM_LATE_S) best = a->snooze;
	if (!a->on) return best;
	for (int d = 0; d <= 8; d++) {
		int day;
		long long t = occurrence(a, now, d, &day);
		if (!t || t <= a->since || day <= a->done_day || t < now) continue;
		if (!best || t < best) best = t;
		break;
	}
	return best;
}

// The next alarm to ring (its time, or 0 if none), and which (if which isn't NULL)
long long alarms_next(int *which) {
	long long best = 0;
	if (which) *which = -1;
	for (int i = 0; i < n_alarms; i++) {
		long long t = alarms_when(&alarms[i]);
		if (t && (!best || t < best)) {
			best = t;
			if (which) *which = i;
		}
	}
	return best;
}

// For of-update: next=<when the next alarm rings, or 0>, ringing=<till when, or 0>
static void next_write(void) {
	char t[96];
	long long until = ringing >= 0 ? alarms[ringing].ring_until : 0;
	snprintf(t, sizeof t, "next=%lld\nringing=%lld\n", alarms_next(NULL), until);
	write_file("alarm-next", t);
}

/* ---- for the Alarms page ---- */

void alarms_init(void) {
	if (!loaded) load();
}
int alarms_count(void) { return n_alarms; }
struct alarm *alarms_get(int i) { return i >= 0 && i < n_alarms ? &alarms[i] : NULL; }

// A new alarm, or one changed or switched on: it counts from now (one for a time that's just
// gone waits for that time's next turn), and isn't snoozed. Saved.
void alarms_changed(struct alarm *a) {
	a->since = now_s();
	a->snooze = 0;
	alarms_save();
}

struct alarm *alarms_add(void) {
	if (n_alarms >= ALARMS_MAX) return NULL;
	struct alarm *a = &alarms[n_alarms++];
	memset(a, 0, sizeof *a);
	a->on = true;
	snprintf(a->sound, sizeof a->sound, "chime");
	alarms_defaults(a, true);
	return a;
}

void alarms_remove(struct alarm *a) {
	int i = (int)(a - alarms);
	if (i < 0 || i >= n_alarms) return;
	if (ringing == i) alarms_stop();
	memmove(&alarms[i], &alarms[i + 1], (n_alarms - i - 1) * sizeof *a);
	n_alarms--;
	if (ringing > i) ringing--;
	alarms_save();
}

/* ---- ringing ---- */

int alarms_ringing(void) { return ringing; }

static void ring(int i, bool fresh) {
	struct alarm *a = &alarms[i];
	if (fresh) a->ring_until = now_s() + a->ring_min * 60;
	a->snooze = 0;
	ringing = i;
	alarms_save();
	fprintf(stderr, "sprite: alarm %02d:%02d %s\n", a->hour, a->min, fresh ? "rings" : "rings on (still ringing as Sprite started)");
	told = true;
	shell_alarm_ring(a);
}

static void quiet(void) {
	if (ringing < 0) return;
	alarms[ringing].ring_until = 0;
	ringing = -1;
	alarms_save();
	if (told) shell_alarm_quiet();
	told = false;
}

void alarms_try_end(void);

void alarms_stop(void) {
	if (trying) { alarms_try_end(); return; }
	if (ringing < 0) return;
	fprintf(stderr, "sprite: alarm stopped\n");
	quiet();
}

void alarms_snooze(void) {
	if (trying) { alarms_try_end(); return; }
	if (ringing < 0) return;
	struct alarm *a = &alarms[ringing];
	fprintf(stderr, "sprite: alarm snoozed for %d minutes\n", a->snooze_min);
	long long until = now_s() + a->snooze_min * 60;
	quiet();
	a->snooze = until; // (after quiet, which saves it: ring() clears a snooze)
	alarms_save();
}

// A ring for the Try it button: the alarm sound and screen now, as one would ring, but for
// nothing that's saved
static struct alarm trial;
void alarms_try(const struct alarm *like) {
	if (ringing >= 0 || trying) return;
	memset(&trial, 0, sizeof trial);
	trial.ring_min = 1;
	trial.snooze_min = like->snooze_min;
	trial.volume = like->volume;
	time_t t = time(NULL);
	struct tm tm;
	localtime_r(&t, &tm);
	trial.hour = tm.tm_hour;
	trial.min = tm.tm_min;
	snprintf(trial.sound, sizeof trial.sound, "chime");
	trial.ring_until = now_s() + 60;
	trying = true;
	fprintf(stderr, "sprite: alarm tried (Try it)\n");
	shell_alarm_ring(&trial);
}
bool alarms_trying(void) { return trying; }
void alarms_try_end(void) {
	if (!trying) return;
	trying = false;
	fprintf(stderr, "sprite: alarm tried: over\n");
	shell_alarm_quiet();
}

// Once a second (as the bar's clock is drawn)
void alarms_tick(void) {
	if (!loaded) load();
	long long now = now_s();
	if (trying && now >= trial.ring_until) alarms_try_end();
	if (!shell_time_known()) return; // (nothing rings by a clock that's wrong)
	if (ringing >= 0) {
		if (now >= alarms[ringing].ring_until) {
			fprintf(stderr, "sprite: alarm rang its %d min unanswered: stopped\n", alarms[ringing].ring_min);
			quiet();
		}
		return;
	}
	if (trying) return;
	for (int i = 0; i < n_alarms; i++) {
		struct alarm *a = &alarms[i];
		// still ringing when Sprite last stopped (restarted, or the power cut): it rings on
		if (a->ring_until) {
			if (now < a->ring_until && now >= a->ring_until - 60LL * 60) { ring(i, false); return; }
			a->ring_until = 0;
			alarms_save();
		}
		// snoozed, and that's up (or was, a little while ago)
		if (a->snooze && now >= a->snooze) {
			bool late = now - a->snooze > ALARM_LATE_S;
			a->snooze = 0;
			if (!late) { ring(i, true); return; }
			alarms_save();
		}
		if (!a->on) continue;
		// its time today, or yesterday's (a little before midnight, missed till after it)
		for (int d = -1; d <= 0; d++) {
			int day;
			long long t = occurrence(a, now, d, &day);
			if (!t || t > now || t <= a->since || day <= a->done_day) continue;
			a->done_day = day;
			if (!a->days) a->on = false; // (once: it's had its turn)
			if (now - t > ALARM_LATE_S) {
				fprintf(stderr, "sprite: alarm %02d:%02d missed by %lld minutes: too late to ring\n", a->hour, a->min, (now - t) / 60);
				alarms_save();
				continue;
			}
			ring(i, true);
			return;
		}
	}
}
