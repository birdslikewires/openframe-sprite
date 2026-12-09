// SPDX-License-Identifier: GPL-3.0-or-later
// sprite's settings: settings/interface.txt on the OF-BOOT volume (sprite.txt until 26.11.122:
// read if there's no interface.txt, for a unit the package couldn't move it on), key=value lines
// like the other OpenFrame settings files, so they can be edited from a PC. sprite reads them at
// start. Changes from the touchscreen go through the root helper (/boot is read-only).
#define _GNU_SOURCE
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "sprite.h"

#define SETTINGS_FILE "/boot/settings/interface.txt"
#define OLD_SETTINGS_FILE "/boot/settings/sprite.txt"
#define MAX_SETTINGS 48 // a dozen of its own, and apps' options (app.<id>.<name>)

static struct { char key[96], value[160]; } settings[MAX_SETTINGS];
static int n_settings;

void settings_load(void) {
	const char *path = getenv("SPRITE_SETTINGS") ? getenv("SPRITE_SETTINGS") : SETTINGS_FILE;
	FILE *f = fopen(path, "r");
	if (!f && !getenv("SPRITE_SETTINGS")) f = fopen(OLD_SETTINGS_FILE, "r");
	if (!f) return;
	char line[320];
	while (fgets(line, sizeof line, f) && n_settings < MAX_SETTINGS) {
		line[strcspn(line, "\r\n")] = 0;
		char *eq = strchr(line, '=');
		if (line[0] == '#' || !eq) continue;
		// as written by hand too: spaces around the key and the value, the key in any case, the value in quotes
		*eq = 0;
		char *k = line, *v = eq + 1;
		while (isspace((unsigned char)*k)) k++;
		for (char *e = eq; e > k && isspace((unsigned char)e[-1]); ) *--e = 0;
		while (isspace((unsigned char)*v) || *v == '"') v++;
		for (char *e = v + strlen(v); e > v && (isspace((unsigned char)e[-1]) || e[-1] == '"'); ) *--e = 0;
		if (k[0] == '#' || !k[0]) continue;
		for (char *c = k; *c; c++) *c = (char)tolower((unsigned char)*c);
		// a key written twice: the last one counts
		int i = 0;
		while (i < n_settings && strcmp(settings[i].key, k)) i++;
		snprintf(settings[i].key, sizeof settings[0].key, "%.95s", k);
		snprintf(settings[i].value, sizeof settings[0].value, "%.159s", v);
		if (i == n_settings) n_settings++;
	}
	fclose(f);
}

// Whether a yes/no setting is off: no, off, false or 0, in any case (as sprite-ping and the firmware package read ping=)
bool settings_off(const char *key) {
	const char *v = settings_get(key);
	return v && (!strcasecmp(v, "no") || !strcasecmp(v, "off") || !strcasecmp(v, "false") || !strcmp(v, "0"));
}

const char *settings_get(const char *key) {
	for (int i = 0; i < n_settings; i++)
		if (!strcmp(settings[i].key, key)) return settings[i].value[0] ? settings[i].value : NULL;
	return NULL;
}

void settings_set(const char *key, const char *value) {
	int i;
	for (i = 0; i < n_settings; i++)
		if (!strcmp(settings[i].key, key)) break;
	if (i == n_settings) {
		if (n_settings == MAX_SETTINGS) return;
		snprintf(settings[n_settings++].key, sizeof settings[0].key, "%s", key);
	}
	snprintf(settings[i].value, sizeof settings[0].value, "%s", value ? value : "");
	char line[288];
	snprintf(line, sizeof line, "set %s %s", key, value ? value : "");
	sysinfo_helper(line);
}
