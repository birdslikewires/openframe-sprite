// SPDX-License-Identifier: GPL-3.0-or-later
// The shell: status bar, home screen of app tiles, settings. LVGL, rendered in software
// into the buffer the compositor shows whenever no app is on screen.
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/timex.h>
#include <time.h>
#include <unistd.h>

#include "lvgl/lvgl.h"
#include "lvgl/lvgl_private.h" // lv_theme_t, to layer sprite's rules over LVGL's default theme
#include "sprite.h"
#include "icons_table.h"
#include "ui_icons.h"

#define BAR_H SPRITE_BAR_H
// Corner radii follow one rule for every box (icons, buttons, cards, banners, highlights): in
// proportion to the box's shorter side, as an app icon's 18 px is to its 88, up to 18 px. A
// fixed radius would make small boxes look round. Only circles and pills (dots, the home pill,
// switches, slider ends) are rounder. See rounded().
#define UI_RADIUS 18                                        // the most any box gets
#define SLIDER_KNOB_PAD 4 // how far a slider's knob reaches past the bar, all round
#define SLIDER_KNOB_GROW 3 // and how much more while it's held
#define BL_SLIDER_H 24    // the brightness slider's bar
#define BAR_VOL_H 16      // the volume slider the bar's speaker opens, in the bar
#define BAR_VOL_MS 2000   // and how long it stays once it's let go
// Room for a slider's knob, held, past either end of a slider h high: half its height, what
// the knob reaches past it, what it grows by held, and 2 to spare. In the padding of what holds
// it: a slider's margin in a flex row wasn't kept, and the held knob was clipped.
#define SLIDER_ROOM(h) ((h) / 2 + SLIDER_KNOB_PAD + SLIDER_KNOB_GROW + 2)
#define BAR_VOL_ROOM SLIDER_ROOM(BAR_VOL_H)
#define RADIUS_RATIO (18.0 / 88.0)
// Where content starts on every screen, below the status bar: the home grid's first icon and
// Settings' first control sit at the same point, (CONTENT_X, BAR_H + CONTENT_TOP), and the
// clock in the bar lines up with them.
#define CONTENT_X 36
#define CONTENT_TOP 20
#define PILL_ROOM 35 // left clear at the bottom of every screen but home, for the home pill: its touch begins 20 above SPRITE_BOTTOM_REACH, 445 down
// Every screen's back button (Home in Settings' rail, Settings on the Wi-Fi screen, and so
// on) is in the same place, top left: BACK_X from the left, BACK_TOP below the bar (the same,
// so it sits evenly in the corner, as Photos' and Radio's buttons do), and the one button
// height and one width (that of Settings' tabs), so it doesn't jump about from screen to
// screen. A screen's first row starts there, whatever's beside the back button at the right
// ending BACK_X from the right edge.
#define BACK_X 16
#define BACK_TOP BACK_X
#define BACK_W (RAIL_W - 2 * BACK_X) // 176: the width of Settings' tabs
#define NET_ICON 20                                         // the network icons in the bar
#define GEAR_W 40                                           // the Settings gear's touch area (and each bar icon's space)
#define CLOCK_PAD 8                                         // the clock's touch target, either side of it
#define BAR_EDGE 2                                          // the gear in from the bar's right end, and the clock from its left
// The home grid: 6 columns by 3 rows of apps, as OpenPeak's own home screen had. Each app has a
// cell (the whole cell takes the touch) with an icon and a label of up to two lines below it.
#define GRID_COLS 6
#define GRID_ROWS 3
#define GRID_PAD_X 16                                       // 16 + 6 x 128 + 16 = 800
#define GRID_PAD_TOP 10                                     // 40 + 10 + 3 x 140 = 470 of 480
#define TILE_W ((SPRITE_W - 2 * GRID_PAD_X) / GRID_COLS)  // 128
#define TILE_H 140
#define ICON_SIZE 88
#define ICON_RADIUS 18                                      // ICON_SIZE x RADIUS_RATIO
#define ICON_TOP 10                                         // the icon, inside the cell's press highlight
#define LABEL_GAP 6
#define LABEL_H 36                                          // two lines of 16 px Montserrat (18 px each)
_Static_assert(ICON_TOP + ICON_SIZE + LABEL_GAP + LABEL_H <= TILE_H, "the cell holds its icon and label");
#define PER_PAGE (GRID_COLS * GRID_ROWS)                    // further apps go on further pages
_Static_assert(GRID_PAD_X + (TILE_W - ICON_SIZE) / 2 == CONTENT_X, "the grid's first icon is at CONTENT_X");
_Static_assert(GRID_PAD_TOP + ICON_TOP == CONTENT_TOP, "the grid's first icon is at CONTENT_TOP");

#define C_BG 0x131920
#define C_BAR 0x050709
#define C_TEXT 0xe8edf2
#define C_DIM 0x8b97a3
#define C_ACCENT 0x3d9be9
#define C_WARN 0xf2b33d    // something to put right (and an app starting)

// Text from packages (apps' names and options, and the Shop's descriptions) may have accents, which LVGL's Montserrat, ASCII alone, hasn't: copies of its fonts that find them in ours (scripts/make-fonts.sh), keeping its line spacing. Made as the shell starts.
extern const lv_font_t sprite_text_14, sprite_latin_16, sprite_text_20, sprite_latin_28;
static lv_font_t pkg_font_14, pkg_font_16, pkg_font_20, pkg_font_28;
static void pkg_fonts_init(void) {
	pkg_font_14 = lv_font_montserrat_14;
	pkg_font_14.fallback = &sprite_text_14;
	pkg_font_16 = lv_font_montserrat_16;
	pkg_font_16.fallback = &sprite_latin_16;
	pkg_font_20 = lv_font_montserrat_20;
	pkg_font_20.fallback = &sprite_text_20;
	pkg_font_28 = lv_font_montserrat_28;
	pkg_font_28.fallback = &sprite_latin_28;
}

static lv_display_t *disp;
static lv_indev_t *indev;
static int ptr_x, ptr_y;
static bool ptr_pressed;
static lv_obj_t *bar_clock, *bar_date, *bar_title, *net_eth, *net_wifi, *net_warn, *net_box, *net_tab_dot, *upd_box, *upd_tab_dot;
static lv_obj_t *bar_left, *aud_box, *bar_vol, *bar_vol_slider; // the bar's speaker, and its volume slider
static lv_obj_t *np_box; // the bar's music note, while something's playing (Now Playing)
static lv_obj_t *bar_bell; // the bar's bell, while an alarm's set
static lv_obj_t *page_home, *pager, *strip, *page_settings, *page_wifi, *page_entry, *page_netinfo, *page_news, *toast;
static lv_obj_t *page_shop, *page_shopapp; // the Shop, and an app's page in it (see shop_open)
static lv_obj_t *page_alarms, *page_alarm; // Alarms, and an alarm's own page (see alarms_page_open)
static bool ring_up;                // an alarm's ringing, its screen up (see shell_alarm_ring)
static bool alarms_live;            // the shell's built, and the compositor with it: alarms may ring
static void al_ring_audio(void);
static const char *own_card(char *ctl, size_t n);
static void ring_vols_leftover(void);
static bool ring_alert(void);
static bool ring_decide(void);
static const char *ring_extra_dev(void);
static void ring_status_came(void);
static bool ring_busy(void);
static void al_bell_update(void);
static void al_bell_place(void);
static void alarms_page_open(void);
static void alarms_enter(void);
static void al_list_show(void);
static bool showing(lv_obj_t *page);
static const char *state_path(const char *name);
extern const lv_font_t sprite_clock_56;
enum { NETINFO_ETH, NETINFO_WIFI };
static int netinfo_kind; // the interface page_netinfo is about: the row tapped
static lv_obj_t *dots, *gear;         // page dots and the Settings gear, in the status bar
static lv_obj_t *bar_obj;             // the status bar itself
static int cur_page, n_pages;
// Settings' tabs (see build_settings)
#define RAIL_W 208
#define RAIL_PAD BACK_X
#define TAB_H 50
#define C_RAIL 0x0d1217   // a step between the bar and the background
enum { TAB_AUDIO, TAB_DISPLAY, TAB_NETWORK, TAB_SERVICES, TAB_UPDATES, TAB_ABOUT, N_TABS };
static lv_obj_t *tab_btn[N_TABS], *tab_icon[N_TABS], *tab_panel[N_TABS];
static int settings_tab;
static int settings_tab_first = -1; // the top of the rail: where the gear opens Settings
static void settings_show_tab(int t);
static void services_build(lv_obj_t *panel);
static void services_show(void);
static void aud_refresh(void);
static void bar_aud_update(void);
static void bar_aud_icon(int v);

// Paging: the pages sit side by side on a strip, which follows a sideways drag and then
// slides to a page. A touch becomes a page drag once it has moved PAGE_DRAG_START sideways
// (until then it can still be a tap or long press on an app); it turns the page if it went
// PAGE_TURN_PX, or was moving at PAGE_FLICK_SPEED when it lifted.
#define PAGE_DRAG_START 12
// A touch on the bar becomes the pull-down once it has moved this far down (more than sideways): further than a page drag, as LVGL's own scroll limit is, so a tap on the clock or a button that smears a little down on a resistive panel is still a tap
#define PULL_START 24
#define PAGE_TURN_PX 60
#define PAGE_FLICK_SPEED 0.4       // px/ms
#define PAGE_SLIDE_MS 180
// Scrolling (Settings, and any screen taller than the display) works the same way: the content
// follows the finger, a third as far past either end, carries on through the release hold,
// glides on after a flick (as far as SCROLL_GLIDE_MS at the flick's speed, easing out), and
// springs back from past an end in PAGE_SLIDE_MS.
#define SCROLL_GLIDE_MS 300
#define SCROLL_GLIDE_MIN_SPEED 0.15  // px/ms
static enum { DRAG_NONE, DRAG_MAYBE, DRAG_PAGING, DRAG_SCROLL, DRAG_TILE, DRAG_PULL } drag;
static int drag_x0, drag_y0;
static bool drag_can_page;           // the touch began where a sideways drag turns pages
static lv_obj_t *drag_scroll;        // ... or where an up/down drag scrolls this
static bool drag_can_pull;           // ... or on the status bar, where a drag down brings the power pull-down
static bool drag_slider;             // ... on a slider, which keeps a drag that wanders up or down (only a clearly upright one scrolls)
static int scroll_y0, scroll_max;
static void drag_input(int x, int y, bool pressed, bool was_pressed);
#define PULL_OPEN_PX 56      // the power pull-down, let go further down than this (or flicked down), opens
static lv_obj_t *pull_scrim, *pull_panel;
static void pull_build(void);
static void pull_place(int32_t shown);
static void pull_dismiss(void);
static void pull_glide(bool open);
static int pull_shown;
static uint8_t pull_dim(int shown);
static struct sprite_app *bar_app;
static void tile_drop(bool place);
static void tile_follow(int x, int y);
static lv_obj_t *bl_slider, *bl_auto;
// About's details: a row each (an icon, its name, what it is), in a card
enum { AB_MODEL, AB_SCREEN, AB_TOUCH, AB_FIRMWARE, AB_CPU, AB_MEMORY, AB_STORAGE, AB_ETH, AB_WIFI, AB_UP,
       AB_BOOTS, AB_SPRITE, AB_SYSTEM, AB_KERNEL, AB_CRYSTALHD, AB_TEST, N_ABOUT };
static lv_obj_t *about_row[N_ABOUT], *about_val[N_ABOUT];
#define N_ABOUT_GROUPS 4
static lv_obj_t *about_head[N_ABOUT_GROUPS], *about_card[N_ABOUT_GROUPS];
static void about_show(void);
static lv_obj_t *bl_hint, *bl_off_row; // automatic brightness: what the range means; off in the dark
static lv_obj_t *bl_now;                // the level now, by the heading
static void bl_mode_show(bool autobl);
static void bl_limits_ask(void);
static const char *reason_text(const char *st);
static void dialog_cancel(lv_event_t *e);
static bool visible = true, rebuild_pending;
static struct sprite_app *opening;
static lv_timer_t *toast_timer;
static lv_timer_t *hold_timer;        // polls input while a finger is down (long press)
static lv_obj_t *sheet;               // the long-press sheet for one app
static struct sprite_app *sheet_app;
static void sheet_dismiss(void);
static void dialog_close(void);
static void rec_tick(lv_timer_t *t); // (reinstalling from a USB stick: every 2 s)
static bool rec_wifi;                // the Wi-Fi screens are open from the reinstall's dialog, and nowhere else
static bool rec_joining;             // a network joined from them: its outcome goes back to the reinstall, not Settings
static void rec_wifi_end(void);

// Touch calibration: crosses at these points, tapped in turn.
#define CAL_N 9
static const int cal_pts[CAL_N][2] = {
	{ 60, 60 }, { 400, 60 }, { 740, 60 },
	{ 60, 240 }, { 400, 240 }, { 740, 240 },
	{ 60, 420 }, { 400, 420 }, { 740, 420 },
};
static lv_obj_t *cal;                  // the calibration screen, while it's up
static int cal_i;                      // which cross is showing
static double cal_raw[CAL_N][2];       // where each tap was reported, uncorrected
static double cal_sx, cal_sy;          // sums of positions during the current touch
static int cal_n;
static bool cal_collecting;
static double cal_prev[6];             // the calibration in use before, to put back on Cancel
static double cal_new[6];
static void cal_tap(double x, double y);

/* ---- the radius rule ---- */

static int radius_for(int w, int h) {
	int r = (int)((w < h ? w : h) * RADIUS_RATIO + 0.5);
	return r < UI_RADIUS ? r : UI_RADIUS;
}

static void radius_on_size(lv_event_t *e) {
	lv_obj_t *o = lv_event_get_target(e);
	lv_obj_set_style_radius(o, radius_for(lv_obj_get_width(o), lv_obj_get_height(o)), 0);
}

// Give a box the rule's radius, now and whenever its size changes.
static void rounded(lv_obj_t *o) {
	lv_obj_add_event_cb(o, radius_on_size, LV_EVENT_SIZE_CHANGED, NULL);
	lv_obj_update_layout(o);
	lv_obj_set_style_radius(o, radius_for(lv_obj_get_width(o), lv_obj_get_height(o)), 0);
}

/* ---- display and input glue ---- */

static uint32_t tick_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

static double render_start;

static double now_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

// SPRITE_TRACE_PERF=3 also logs the areas each frame redraws, to find what's redrawn needlessly
static int trace_areas = -1;

static void refr_event(lv_event_t *e) {
	if (lv_event_get_code(e) == LV_EVENT_RENDER_START) {
		render_start = now_ms();
		if (trace_areas < 0) trace_areas = getenv("SPRITE_TRACE_PERF") && atoi(getenv("SPRITE_TRACE_PERF")) >= 3;
		if (trace_areas) {
			lv_display_t *d = lv_event_get_target(e);
			char t[512];
			int n = 0;
			for (uint32_t i = 0; i < d->inv_p && n < (int)sizeof t - 40; i++)
				if (!d->inv_area_joined[i])
					n += snprintf(t + n, sizeof t - n, " %dx%d@%d,%d", (int)lv_area_get_width(&d->inv_areas[i]),
						      (int)lv_area_get_height(&d->inv_areas[i]), (int)d->inv_areas[i].x1, (int)d->inv_areas[i].y1);
			fprintf(stderr, "sprite: redraw%s\n", t);
		}
	} else {
		perf_render(now_ms() - render_start);
	}
}

// The home pill shows on every screen but home, as over the apps, while nothing's over it (a dialog, the pull-down, a sheet, calibration)
static bool top_layer_free(void);
static bool pill_wanted(void) { return visible && page_home && lv_obj_has_flag(page_home, LV_OBJ_FLAG_HIDDEN) && !sheet && !cal && top_layer_free(); }

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px) {
	// DIRECT mode: LVGL has already drawn into the shared buffer; just pass on the damage.
	sprite_shell_damage(a->x1, a->y1, lv_area_get_width(a), lv_area_get_height(a), lv_display_flush_is_last(d));
	if (lv_display_flush_is_last(d)) { // (anything that changes these redraws)
		sprite_shell_pill(pill_wanted());
		sprite_shell_pull(bar_app && pull_panel ? pull_shown : -1, pull_dim(pull_shown));
	}
	lv_display_flush_ready(d);
}

static void indev_read(lv_indev_t *i, lv_indev_data_t *data) {
	data->point.x = ptr_x;
	data->point.y = ptr_y;
	data->state = ptr_pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static void hold_read(lv_timer_t *t) { lv_indev_read(indev); }

// The touchscreen reports about 36 times a second, so a drag drawn as reported moves in
// uneven steps at 60 frames a second. While a finger is down, each frame instead gets the
// position one report period ago, interpolated between the last two reports: smooth, a
// report behind. Presses and releases go to LVGL as they come.
#define INTERP_DELAY_MS 28
static struct { double x, y, t; } smp[2];
static int nsmp;

// SPRITE_TRACE_TOUCH=1: each touch on the shell's own screens is logged as it ends, with how long it was held, how far it strayed from where it began, the contact bounces bridged in it (SPRITE_DEBOUNCE_MS), what LVGL had under it and what it became (a tap, a long press, a page turn, a scroll, the pull-down, a lifted tile, a slider's, or nothing), for finding the taps the panel loses. Read with journalctl -t sprite.
static bool tt_on;
static bool bar_reach(int x, int y);
static struct {
	int x0, y0, x1, y1, maxdx, maxdy, bridges, maxgap, drag;
	double t0;
	bool short_clicked, clicked, long_pressed, slider;
	lv_area_t obj;
	bool has_obj;
	const char *where;
} tt;
static const char *tt_where(int y);

static void tt_event(lv_event_t *e) {
	switch (lv_event_get_code(e)) {
	case LV_EVENT_PRESSED: {
		lv_obj_t *o = lv_event_get_param(e);
		if (o) { lv_obj_get_coords(o, &tt.obj); tt.has_obj = true; tt.slider = lv_obj_check_type(o, &lv_slider_class); }
		break;
	}
	case LV_EVENT_SHORT_CLICKED: tt.short_clicked = true; break;
	case LV_EVENT_CLICKED: tt.clicked = true; break;
	case LV_EVENT_LONG_PRESSED: tt.long_pressed = true; break;
	default: break;
	}
}

void shell_touch_bridged(uint32_t gap_ms) {
	if (!tt_on) return;
	tt.bridges++;
	if ((int)gap_ms > tt.maxgap) tt.maxgap = gap_ms;
}

static void tt_track(int x, int y, bool pressed, bool was_pressed) {
	if (pressed && !was_pressed) {
		memset(&tt, 0, sizeof tt);
		tt.x0 = tt.x1 = x;
		tt.y0 = tt.y1 = y;
		tt.t0 = now_ms();
		tt.where = tt_where(y);
		return;
	}
	if (pressed) {
		tt.x1 = x;
		tt.y1 = y;
		if (abs(x - tt.x0) > tt.maxdx) tt.maxdx = abs(x - tt.x0);
		if (abs(y - tt.y0) > tt.maxdy) tt.maxdy = abs(y - tt.y0);
	}
	if (drag > DRAG_MAYBE) tt.drag = drag;
}

static void tt_end(void) {
	static const char *drags[] = { "", "", "page turn", "scroll", "lifted tile", "pull-down" };
	const char *became = tt.drag ? drags[tt.drag] : tt.slider ? "slider" : tt.long_pressed ? "long press" :
			     tt.short_clicked || tt.clicked ? "tap" : "nothing";
	char obj[64] = "nothing";
	if (tt.has_obj) snprintf(obj, sizeof obj, "%dx%d at %d,%d", lv_area_get_width(&tt.obj),
				 lv_area_get_height(&tt.obj), tt.obj.x1, tt.obj.y1);
	fprintf(stderr, "sprite: touch on %s at %d,%d: %.0f ms, strayed %d,%d (ended %+d,%+d), %d bounce%s (longest %d ms), under it %s, became %s\n",
		tt.where, tt.x0, tt.y0, now_ms() - tt.t0, tt.maxdx, tt.maxdy, tt.x1 - tt.x0, tt.y1 - tt.y0,
		tt.bridges, tt.bridges == 1 ? "" : "s", tt.maxgap, obj, became);
}

void shell_pointer(int x, int y, bool pressed) {
	if (cal_collecting) { // calibration takes the raw positions, not LVGL
		if (pressed) { cal_sx += x; cal_sy += y; cal_n++; }
		else if (cal_n) { cal_tap(cal_sx / cal_n, cal_sy / cal_n); cal_sx = cal_sy = 0; cal_n = 0; }
		return;
	}
	x = x < 0 ? 0 : x >= SPRITE_W ? SPRITE_W - 1 : x;
	y = y < 0 ? 0 : y >= SPRITE_H ? SPRITE_H - 1 : y;
	// a touch beginning just below the bar, over nothing but the page, is the bar's (bar_reach), moved up onto it for the whole stroke
	static int reach_dy;
	if (pressed && !ptr_pressed) reach_dy = bar_reach(x, y) ? BAR_H - 1 - y : 0;
	y += reach_dy;
	if (y < 0) y = 0;
	if (!pressed) reach_dy = 0;
	double now = now_ms();
	// While dragging, the frames move things, from interpolated positions (shell_frame)
	bool dragging = (drag == DRAG_PAGING || drag == DRAG_SCROLL || drag == DRAG_TILE) && pressed && ptr_pressed;
	if (!dragging) drag_input(x, y, pressed, ptr_pressed);
	if (tt_on) tt_track(x, y, pressed, ptr_pressed);
	if (pressed && ptr_pressed) { // the finger moving: used by the next frames (shell_frame)
		smp[0] = smp[1];
		smp[1].x = x; smp[1].y = y; smp[1].t = now;
		if (nsmp < 2) nsmp++;
		sprite_request_frame();
		return;
	}
	nsmp = 0;
	if (pressed) { smp[1].x = x; smp[1].y = y; smp[1].t = now; nsmp = 1; }
	ptr_x = x;
	ptr_y = y;
	bool was_pressed = ptr_pressed;
	ptr_pressed = pressed;
	lv_indev_read(indev);
	if (tt_on && was_pressed && !pressed) tt_end();
	// LVGL reads input only when there is some (event mode), but a long press needs reading
	// while the finger is still, so poll until it lifts.
	if (pressed && !hold_timer) hold_timer = lv_timer_create(hold_read, 30, NULL);
	else if (!pressed && hold_timer) { lv_timer_delete(hold_timer); hold_timer = NULL; }
	sprite_lvgl_kick();
	sprite_request_frame();
}

void shell_frame(void) {
	if (!visible) return;
	if (ptr_pressed && nsmp == 2 && smp[1].t > smp[0].t) {
		double k = (now_ms() - INTERP_DELAY_MS - smp[0].t) / (smp[1].t - smp[0].t);
		if (k < 0) k = 0;
		// Our drags carry on at the finger's last speed past its last report, for at most
		// SPRITE_DEBOUNCE_MS: a lifting finger's release is held that long (it may be a
		// contact bounce), and the strip shouldn't stop dead while it waits.
		// A lifted tile doesn't: a finger that stops dead sends no more reports (the kernel drops a position that hasn't
		// changed), so the tile, and the slot it's over, would stay where it ran on to, a slot past the finger after a quick drag.
		bool ours = drag == DRAG_PAGING || drag == DRAG_SCROLL || drag == DRAG_TILE;
		double kmax = ours && drag != DRAG_TILE ? 1 + SPRITE_DEBOUNCE_MS / (smp[1].t - smp[0].t) : 1;
		if (k > kmax) k = kmax;
		ptr_x = (int)(smp[0].x + (smp[1].x - smp[0].x) * k + 0.5);
		ptr_y = (int)(smp[0].y + (smp[1].y - smp[0].y) * k + 0.5);
		if (ours) drag_input(ptr_x, ptr_y, true, true); // the strip, the screen or a tile, smoothly
		else lv_indev_read(indev);
		if (k < kmax) sprite_request_frame(); // still catching up, or carrying on
	}
	lv_refr_now(disp);
}

// Anything LVGL marks for redrawing asks for the next frame.
static void invalidated(lv_event_t *e) {
	if (visible) sprite_request_frame();
}

static void update_dots(void);

// Whatever was open over the shell goes: it's going out of sight (or under an app).
static void tp_close(void);
static bool tp_up(void);

static void shell_tidy(void) {
	ptr_pressed = false;
	tp_close(); // (the test patterns, and their 1.5 MB picture, not left up behind an app or the screensaver)
	lv_obj_add_flag(toast, LV_OBJ_FLAG_HIDDEN);
	if (toast_timer) { lv_timer_delete(toast_timer); toast_timer = NULL; }
	if (hold_timer) { lv_timer_delete(hold_timer); hold_timer = NULL; }
	opening = NULL;
	tile_drop(false);
	sheet_dismiss();
	dialog_close();
	pull_dismiss(); // (pulled down while an app was opening, say)
}

// An app in front that keeps the bar (bar=yes): only the bar shows, with the app's name in
// it, and the bar's buttons bring the shell back to the front (see bar_leave_app).
static struct sprite_app *bar_app;
static char page_title[64]; // the title the page in front has, for when the app goes

void shell_set_bar_app(struct sprite_app *app) {
	if (app == bar_app) return;
	bar_app = app;
	if (app) {
		shell_tidy();
		lv_label_set_text(bar_title, app->name);
	} else {
		lv_label_set_text(bar_title, page_title);
	}
	update_dots();
	sprite_lvgl_kick();
}

// A button in the bar, pressed with an app in front below it: the shell first.
static void bar_leave_app(void) { if (bar_app) sprite_go_home(); }

void shell_set_visible(bool v) {
	visible = v;
	if (v) sprite_request_frame();
	if (!v) shell_tidy();
}

/* ---- icons ---- */

// A tile's icon: a Lucide glyph named by the manifest's icon= (the names are in src/icons.txt,
// made into icons_40.c by scripts/make-icons.sh), or else up to two letters from icon=, or
// the name's first letter. buf gets the text; the font to draw it in is returned. A brand's
// mark (src/brand/) fills more of its tile, as on its makers' own icons: on a big tile (the
// home screen's) it's drawn bigger, from sprite_brand_big.
extern const lv_font_t sprite_icons_40, sprite_ui_24, sprite_brand_big;

static const lv_font_t *icon_text(const struct sprite_app *a, char *buf, size_t len, bool big) {
	for (size_t i = 0; i < sizeof icon_names / sizeof icon_names[0]; i++)
		if (!strcasecmp(a->icon, icon_names[i].name)) {
			uint32_t c = icon_names[i].cp; // all in the private use area: three bytes of UTF-8
			snprintf(buf, len, "%c%c%c", 0xe0 | (c >> 12), 0x80 | ((c >> 6) & 0x3f), 0x80 | (c & 0x3f));
			return big && c < ICON_BRAND_END ? &sprite_brand_big : &sprite_icons_40;
		}
	const char *src = a->icon[0] ? a->icon : a->name;
	snprintf(buf, len, "%.2s", src);
	if (!a->icon[0]) buf[1] = 0; // one initial from the name
	return &lv_font_montserrat_40;
}

/* ---- status bar ---- */

// The clock: 24-hour or 12-hour, with or without seconds (clock= and seconds= in the settings).
// Its label has a fixed width, that of the widest time the format can show, so nothing after it
// in the bar moves as the time changes. It's updated just after each second begins, and only
// redrawn when what it shows changes.
static bool clock_24 = true, clock_secs = false;
// The screen's colour (main.c's gamma table): white warmer than the panel's own by so many mireds, and the greys warmer or cooler against it. Each panel starts from its own, set by eye against a good screen from where a unit's usually seen (a TN panel's colour changes with the angle): a Sharp's, which every OpenFrame 1 and most OpenFrame 2s have, 17 and 23; a Samsung's (the Cisco and Swisscom OpenFrame 2s), 15 and 6, its greys far less blue to start with (and its reds less vivid, which a table can't help). The panel is the firmware's SMBIOS Panel string (smbios_done), Sharp until it says otherwise, as stock firmware doesn't.
// interface.txt's warmth= and greys= are how far from there, -50 to 50 (empty for none), as the sliders show them, the panel's own in their middle. Each has one in Display and another over the test patterns, kept in step, the screen changing as they're dragged.
static int colour_base[2] = { 17, 23 }, colour_off[2]; // [warmth, greys]
// What the firmware notes in SMBIOS (the helper's smbios, as only root can read it): the screen's maker, the touch panel and how many times the OpenFrame has started, asked for once, as Sprite starts (the count only changes at a start). Empty where the firmware doesn't say, as one from before OpenBeak's doesn't, or says unknown.
static char ab_screen[32], ab_touch[32], ab_boots[32]; // (the count up to 20 digits, with its commas)
static void smbios_done(char *reply, void *data);
// The firmware offer (the helper's firmware-status, its check of the chip): stock firmware, or an older release of ours, that we can update, with the owner's yes; or firmware we don't know, which they can send us a copy of. A warning in the bar until they say yes or put it aside (dismissed), and on About's Firmware line until they say yes.
enum fw_offer { FW_NONE, FW_UPDATE, FW_UNKNOWN };
static enum fw_offer fw_offer;
static bool fw_dismissed;
static char fw_name[48];   // About's Firmware line when the firmware doesn't say (stock firmware has no SMBIOS)
static lv_obj_t *fw_box, *ab_fw_offer;
static void fw_status_done(char *reply, void *data);
// Firmware updates are held while the check-in messages are off (interface.txt's ping=no): without them, an update that left the unit unable to start would go unseen. The update isn't offered then, and About's Firmware line says so.
static bool fw_held(void) { return settings_off("ping"); }
// (and nothing's offered to send then either: with the check-in messages off, nothing goes to our server)
static enum fw_offer fw_offer_shown(void) { return fw_held() ? FW_NONE : fw_offer; }
static void fw_offer_open(void);
static lv_obj_t *colour_sl[2][2]; // [Display, test patterns][warmth, greys]
static lv_obj_t *colour_reset_btn;  // Display's Reset: both to the middle, dimmed while they're there

// Nothing's applied till the panel's known (colour_panel, from smbios_done): applied before, a Samsung showed Sharp's table for the helper's reply's time, between the kernel's Samsung one and its own
static bool colour_known;
static void colour_apply(void) { if (colour_known) sprite_set_colour(colour_base[0] + colour_off[0], colour_base[1] + colour_off[1]); }

// (NULL: the firmware doesn't say, or couldn't be asked; a Sharp, as most are)
static void colour_panel(const char *maker) {
	bool samsung = maker && !strcmp(maker, "Samsung");
	colour_base[0] = samsung ? 15 : 17;
	colour_base[1] = samsung ? 6 : 23;
	colour_known = true;
	colour_apply();
}

static void colour_set(int which, int v, lv_obj_t *except) {
	colour_off[which] = v;
	for (int i = 0; i < 2; i++)
		if (colour_sl[i][which] && colour_sl[i][which] != except) lv_slider_set_value(colour_sl[i][which], v, LV_ANIM_OFF);
	if (colour_reset_btn) {
		if (colour_off[0] || colour_off[1]) lv_obj_remove_state(colour_reset_btn, LV_STATE_DISABLED);
		else lv_obj_add_state(colour_reset_btn, LV_STATE_DISABLED);
	}
	colour_apply();
}

// Both back to the middle, the panel's own, and the settings emptied
static void colour_reset(lv_event_t *e) {
	for (int which = 0; which < 2; which++) {
		if (!colour_off[which]) continue;
		colour_set(which, 0, NULL);
		settings_set(which ? "greys" : "warmth", "");
	}
}

static void colour_changed(lv_event_t *e) {
	lv_obj_t *s = lv_event_get_target(e);
	colour_set((int)(intptr_t)lv_event_get_user_data(e), lv_slider_get_value(s), s);
}

// Let go: saved, and within a couple of steps of the middle, put back on it, so a finger finds the panel's own again
static void colour_released(lv_event_t *e) {
	int which = (int)(intptr_t)lv_event_get_user_data(e);
	if (colour_off[which] && abs(colour_off[which]) <= 2) colour_set(which, 0, NULL);
	char v[8] = "";
	if (colour_off[which]) snprintf(v, sizeof v, "%d", colour_off[which]);
	settings_set(which ? "greys" : "warmth", v);
}

// A row: the setting's name, then its slider, from the middle (the panel's own)
static void colour_row(lv_obj_t *parent, int place, int which) {
	lv_obj_t *row = lv_obj_create(parent);
	lv_obj_remove_style_all(row);
	lv_obj_set_size(row, LV_PCT(100), 48);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(row, 24 + SLIDER_ROOM(BL_SLIDER_H), 0);
	lv_obj_set_style_pad_right(row, BL_SLIDER_H / 2 + SLIDER_KNOB_PAD, 0);
	lv_obj_t *l = lv_label_create(row);
	lv_label_set_text(l, which ? STR_DISPLAY_GREYS : STR_DISPLAY_WARMTH);
	lv_obj_set_width(l, 140); // (both sliders in line)
	lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
	lv_obj_set_style_text_color(l, lv_color_hex(C_TEXT), 0);
	lv_obj_t *s = lv_slider_create(row);
	lv_obj_set_height(s, BL_SLIDER_H);
	lv_obj_set_flex_grow(s, 1);
	lv_slider_set_range(s, -50, 50);
	lv_slider_set_mode(s, LV_SLIDER_MODE_SYMMETRICAL);
	lv_slider_set_value(s, colour_off[which], LV_ANIM_OFF);
	lv_obj_set_ext_click_area(s, 20);
	lv_obj_add_event_cb(s, colour_changed, LV_EVENT_VALUE_CHANGED, (void *)(intptr_t)which);
	lv_obj_add_event_cb(s, colour_released, LV_EVENT_RELEASED, (void *)(intptr_t)which);
	lv_obj_add_event_cb(s, colour_released, LV_EVENT_PRESS_LOST, (void *)(intptr_t)which);
	colour_sl[place][which] = s;
}
static void show_if(lv_obj_t *o, bool show);
static lv_obj_t *upd_auto_sw, *upd_time_row, *upd_time_note, *upd_auto_note;
// The switch's changes, counted as each is asked for and as each is done: a status asked for before the latest of those (upd_refresh passes the count) may say what the setting was before it, so its automatic= is left alone, as it is while a change is being saved.
static intptr_t upd_auto_seq;
static bool upd_auto_saving;
// Automatic updates (of-update status automatic=): on, the update time and its note show; off, a note that nothing's looked for unasked
static void upd_auto_set(bool on) {
	if (!upd_auto_sw) return;
	if (on != lv_obj_has_state(upd_auto_sw, LV_STATE_CHECKED)) {
		if (on) lv_obj_add_state(upd_auto_sw, LV_STATE_CHECKED);
		else lv_obj_remove_state(upd_auto_sw, LV_STATE_CHECKED);
	}
	show_if(upd_time_row, on);
	show_if(upd_time_note, on);
	show_if(upd_auto_note, !on);
}
static int upd_hour = 3;          // when the OpenFrame updates (of-update status time=); 03:00 until it says
static void upd_hour_set(int h);
static lv_timer_t *clock_timer;

static int text_w(const char *txt, const lv_font_t *f) {
	lv_point_t p;
	lv_text_get_size(&p, txt, f, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
	return p.x;
}

// The bar's time is a row of cells, HH:MM:SS, then am or pm in a cell as wide as the wider of
// them: nothing moves as the time changes (the font's digits aren't all one width). Each
// digit's cell is as wide as the 0's ink, and each colon's its own ink and
// CLK_COLON_GAP either side; the ink's centred in its cell (the font's glyphs sit at the left
// of their advance, so centring by that put a colon nearer the digit before it than after).
// Only a 12-hour clock's hour, one digit or two, and its am or pm change how wide it is: the
// date follows those, CLK_DATE_GAP after the time as it is (so it moves just at 10 and 1
// o'clock, and noon and midnight)
#define CLK_COLON_GAP 1
#define CLK_DATE_GAP 16
static lv_obj_t *clk_cell[8], *clk_ampm;
static int clk_w[8];
static int clk_date_x = -1;

// The cell's character, its ink centred
static void clk_set(int i, char c) {
	char t[2] = { c, 0 };
	if (!strcmp(t, lv_label_get_text(clk_cell[i]))) return;
	lv_label_set_text(clk_cell[i], t);
	lv_font_glyph_dsc_t g;
	int pad = 0;
	if (lv_font_get_glyph_dsc(&lv_font_montserrat_20, &g, (uint32_t)c, 0)) pad = (clk_w[i] - g.box_w) / 2 - g.ofs_x;
	lv_obj_set_style_pad_left(clk_cell[i], pad, 0);
}

static void clock_date_place(void);
static void clock_layout(void) {
	const lv_font_t *f = &lv_font_montserrat_20;
	lv_font_glyph_dsc_t g;
	int dw = 13, colon = 4;
	if (lv_font_get_glyph_dsc(f, &g, '0', 0)) dw = g.box_w; // (the 4's a pixel wider, taken from its neighbours' room: as wide as that, they were spaced out)
	if (lv_font_get_glyph_dsc(f, &g, ':', 0)) colon = g.box_w;
	for (int i = 0; i < 8; i++) {
		bool is_colon = i == 2 || i == 5, on = clock_secs || i < 5;
		int cw = clk_w[i] = is_colon ? colon + 2 * CLK_COLON_GAP : dw;
		lv_obj_set_width(clk_cell[i], cw);
		lv_label_set_text(clk_cell[i], ""); // (set again, its ink centred for this width)
		clk_set(i, is_colon ? ':' : '0');
		show_if(clk_cell[i], on);
	}
	lv_obj_set_style_margin_left(clk_ampm, text_w(" ", f), 0);
	show_if(clk_ampm, !clock_24);
	clk_date_x = -1;
	clock_date_place();
}

// The date where the time ends (the clock's touch target fits the time as it is, its pressed
// light centred on it)
static void clock_date_place(void) {
	int w = 0;
	for (int i = 0; i < 8; i++)
		if (!lv_obj_has_flag(clk_cell[i], LV_OBJ_FLAG_HIDDEN)) w += clk_w[i];
	if (!clock_24) w += text_w(" ", &lv_font_montserrat_20) + text_w(lv_label_get_text(clk_ampm), &lv_font_montserrat_20);
	int x = CLOCK_PAD + w + CLK_DATE_GAP;
	if (x == clk_date_x) return;
	clk_date_x = x;
	lv_obj_align(bar_date, LV_ALIGN_LEFT_MID, x, 0);
	al_bell_place(); // (beside the date, wherever that's gone)
}

static void updating_check(void);

// After a restart (not a power cut), the clock's right from the start: the hardware clock keeps
// going while the OpenFrame's powered, the kernel keeps it right while the time's synced, and
// sets the time from it as it starts. Sprite says what the time was as it's stopped (clock-good,
// only while the time's known), and if the hardware clock is at that or a little after it (a
// restart's time, CLOCK_RESTART_S), it's trusted: so an alarm rings after a night's restart for
// an update even if the network's down. After a power cut the hardware clock's lost the time
// (there's no clock battery), so it's nowhere near, and isn't. Read once, and gone, so it's
// never the one for a later start.
#define CLOCK_RESTART_S (30 * 60)
static bool clock_restarted(void) {
	FILE *f = fopen(state_path("clock-good"), "r");
	if (!f) return false;
	long long stamp = 0, rtc = 0;
	bool got = fscanf(f, "%lld", &stamp) == 1;
	fclose(f);
	unlink(state_path("clock-good"));
	if ((f = fopen("/sys/class/rtc/rtc0/since_epoch", "r"))) {
		got = fscanf(f, "%lld", &rtc) == 1 && got;
		fclose(f);
	} else got = false;
	long long now = (long long)time(NULL);
	bool ok = got && rtc >= stamp && rtc - stamp <= CLOCK_RESTART_S && llabs(now - rtc) <= 120;
	fprintf(stderr, "sprite: the clock %s: the hardware clock %s after Sprite last stopped\n", ok ? "is trusted" : "waits for the network",
		!got ? "couldn't be read" : ok ? "carried on" : "didn't carry on");
	return ok;
}

// Said as Sprite stops (main.c), for clock_restarted
void shell_clock_stamp(void) {
	if (!shell_time_known()) return;
	FILE *f = fopen(state_path("clock-good"), "w");
	if (!f) return;
	fprintf(f, "%lld\n", (long long)time(NULL));
	fflush(f);
	fsync(fileno(f));
	fclose(f);
}

// Whether the time's right: once it's been synced from the network this boot, as OpenFrames
// have no clock battery (the OpenFrame 1) or a flat one, and start at whatever time was saved
// or none; or after a restart, as it carries on (clock_restarted). systemd-timesyncd's mark, or
// the kernel told it's in sync (another NTP client). Once known, known for good: it's still
// right enough if the network goes.
bool shell_time_known(void) {
	static bool known, asked;
	if (!known) {
		struct timex tx = { 0 };
		known = access("/run/systemd/timesync/synchronized", F_OK) == 0 || ntp_adjtime(&tx) != TIME_ERROR;
		if (!asked) {
			asked = true;
			known = clock_restarted() || known;
		}
	}
	return known;
}

static void update_clock(lv_timer_t *t) {
	updating_check(); // Sprite's own update, about to restart it (once a second, as this is)
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	struct tm tm;
	localtime_r(&ts.tv_sec, &tm);
	char s[32];
	// Till the time's known: zeros, dimmed, no am or pm, and no date
	bool known = shell_time_known();
	if (known) strftime(s, sizeof s, clock_24 ? "%H:%M:%S" : "%I:%M:%S", &tm);
	else snprintf(s, sizeof s, "00:00:00");
	for (int i = 0; i < 8; i++) clk_set(i, s[i]);
	show_if(clk_cell[0], !(known && !clock_24 && s[0] == '0')); // (a 12-hour clock's 9, not 09)
	if (!clock_24) {
		strftime(s, sizeof s, "%P", &tm);
		if (!known) s[0] = 0;
		if (strcmp(s, lv_label_get_text(clk_ampm))) lv_label_set_text(clk_ampm, s);
	}
	clock_date_place();
	lv_obj_set_style_text_color(bar_clock, lv_color_hex(known ? C_TEXT : C_DIM), 0);
	if (known) strftime(s, sizeof s, "%a %e %b", &tm);
	else s[0] = 0;
	if (strcmp(s, lv_label_get_text(bar_date))) {
		lv_label_set_text(bar_date, s);
		al_bell_place();
	}
	if (alarms_live) alarms_tick(); // (from the first tick of the event loop: not while the shell's still being built)
	// the Alarms list, left showing: as things change (one switching itself off, a new day, the time becoming known)
	static unsigned al_seen_version;
	static int al_seen_day = -1;
	static bool al_seen_known;
	int today = known ? tm.tm_yday : -1;
	if (alarms_version() != al_seen_version || today != al_seen_day || known != al_seen_known) {
		al_seen_version = alarms_version();
		al_seen_day = today;
		al_seen_known = known;
		if (showing(page_alarms)) al_list_show();
	}
	al_bell_update();
	// next: just after the next second begins
	if (clock_timer) lv_timer_set_period(clock_timer, 1000 - ts.tv_nsec / 1000000 + 5);
}

static void clock_settings_changed(void) {
	clock_layout();
	update_clock(NULL);
}

/* ---- network icons: drawn once, anti-aliased, as alpha masks the text colour fills ---- */

static uint8_t eth_px[NET_ICON * NET_ICON], wifi_px[5][NET_ICON * NET_ICON], lock_px[NET_ICON * NET_ICON];
static uint8_t warn_px[NET_ICON * NET_ICON], restart_px[2][NET_ICON * NET_ICON], speaker_px[3][NET_ICON * NET_ICON];
static uint8_t download_px[NET_ICON * NET_ICON], ap_px[2][NET_ICON * NET_ICON];
static lv_image_dsc_t eth_img, wifi_img[5], lock_img, warn_img, restart_img[2], speaker_img[3], download_img, ap_img[2];

static bool in_rect(double x, double y, double x0, double y0, double x1, double y1) {
	return x >= x0 && x < x1 && y >= y0 && y < y1;
}

// Ethernet: a box above two, wired together ("network-wired")
static bool eth_shape(double x, double y, int unused) {
	return in_rect(x, y, 6.5, 2, 13.5, 7.5) || in_rect(x, y, 9.2, 7.5, 10.8, 10) ||
	       in_rect(x, y, 3.5, 9.5, 16.5, 11) || in_rect(x, y, 3.5, 11, 5, 13.5) ||
	       in_rect(x, y, 15, 11, 16.5, 13.5) || in_rect(x, y, 1, 13.5, 8, 18.5) || in_rect(x, y, 12, 13.5, 19, 18.5);
}

// Wi-Fi: a dot and three arcs; returns which part a point is in (1 dot, 2-4 arcs), 0 if none.
// Centred a pixel higher than Ethernet's boxes end, as a round dot looks lower than a flat edge.
static int wifi_part(double x, double y) {
	double dx = x - 10, dy = 15.5 - y, r = sqrt(dx * dx + dy * dy);
	if (r <= 2.1) return 1;
	if (dy <= 0 || fabs(dx) > dy) return 0; // within 45 degrees of straight up
	if (r >= 5.2 && r <= 7.3) return 2;
	if (r >= 9.0 && r <= 11.1) return 3;
	if (r >= 12.8 && r <= 14.9) return 4;
	return 0;
}

// How far a point is from the line a-b (its ends included)
static double seg_dist(double px, double py, double ax, double ay, double bx, double by) {
	double vx = bx - ax, vy = by - ay, l = vx * vx + vy * vy;
	double t = l > 0 ? ((px - ax) * vx + (py - ay) * vy) / l : 0;
	t = t < 0 ? 0 : t > 1 ? 1 : t;
	double qx = ax + t * vx - px, qy = ay + t * vy - py;
	return sqrt(qx * qx + qy * qy);
}

// Sharing the wired network over Wi-Fi (an access point): Lucide's house-wifi, a house with
// Wi-Fi's dot and two arcs inside, drawn from its outlines on Lucide's 24-unit grid with round
// ends. Its strokes are 2 px, as the other icons' are (Lucide's 2 units would be 1.7 px here).
static bool ap_shape(double x, double y) {
	const double hw = 1.2; // half a stroke, in Lucide's units
	double u = x * 24 / NET_ICON, v = y * 24 / NET_ICON;
	// The house: a pentagon with its corners rounded by 2, so its outline is everywhere 2 out
	// from the pentagon through those corners' centres (in Lucide's path).
	static const double house[5][2] = { { 5, 10 }, { 12, 4 }, { 19, 10 }, { 19, 19 }, { 5, 19 } };
	double d = 1e9;
	bool inside = true;
	for (int i = 0; i < 5; i++) {
		const double *a = house[i], *b = house[(i + 1) % 5];
		d = fmin(d, seg_dist(u, v, a[0], a[1], b[0], b[1]));
		if ((b[0] - a[0]) * (v - a[1]) - (b[1] - a[1]) * (u - a[0]) < 0) inside = false;
	}
	if (fabs((inside ? -d : d) - 2) <= hw) return true;
	// Wi-Fi: the dot, and arcs of 4 and 8 around it, 38.7 degrees either side of straight up
	double dx = u - 12, dy = 17 - v, r = sqrt(dx * dx + dy * dy);
	if (r <= hw) return true;
	const double half = 38.7 * M_PI / 180;
	for (double ar = 4; ar <= 8; ar += 4) {
		if (dy > 0 && atan2(fabs(dx), dy) <= half) {
			if (fabs(r - ar) <= hw) return true;
		} else if (seg_dist(u, v, 12 - ar * sin(half), 17 - ar * cos(half), 12 - ar * sin(half), 17 - ar * cos(half)) <= hw ||
		           seg_dist(u, v, 12 + ar * sin(half), 17 - ar * cos(half), 12 + ar * sin(half), 17 - ar * cos(half)) <= hw) {
			return true; // its round ends
		}
	}
	return false;
}

// Updates waiting: an arrow down into a tray ("download")
static bool download_shape(double x, double y) {
	if (in_rect(x, y, 9, 2, 11, 11)) return true;                       // the shaft
	if (y >= 7.5 && y <= 13 && fabs(x - 10) <= (13 - y) * 0.9) return true; // its head
	return (in_rect(x, y, 2.5, 13, 4.5, 18) || in_rect(x, y, 15.5, 13, 17.5, 18) || // the tray
		in_rect(x, y, 2.5, 16, 17.5, 18));
}

// The sound (the bar's speaker): a box and its cone (1), then two waves beside it (2, 3)
static int speaker_part(double x, double y) {
	if (in_rect(x, y, 2, 7.5, 6, 12.5)) return 1;
	if (x >= 6 && x <= 10.5 && fabs(y - 10) <= 2.5 + (x - 6) * (4.5 / 4.5)) return 1; // the cone
	double dx = x - 10.5, dy = y - 10, r = sqrt(dx * dx + dy * dy);
	if (dx <= 0 || fabs(dy) > dx * 1.2) return 0; // within about 50 degrees of straight out
	if (r >= 3.4 && r <= 5.2) return 2;
	if (r >= 6.9 && r <= 8.7) return 3;
	return 0;
}

// A padlock (a network that needs a password): a body, and a shackle over it
static bool lock_shape(double x, double y) {
	if (in_rect(x, y, 4, 9.5, 16, 18)) return true;
	double dx = x - 10, dy = y - 9.5, r = sqrt(dx * dx + dy * dy);
	return (dy <= 0 && r >= 3.4 && r <= 5.2) || (dy > 0 && dy < 1 && fabs(dx) >= 3.4 && fabs(dx) <= 5.2);
}

// A warning: a solid triangle with an exclamation mark cut out of it
static bool warn_shape(double x, double y) {
	if (y < 1.5 || y > 18.5 || fabs(x - 10) > (y - 1.5) * (9.5 / 17)) return false;
	return !(in_rect(x, y, 9, 6.5, 11, 12.5) || in_rect(x, y, 9, 14, 11, 16));
}

static bool in_triangle(double x, double y, const double t[6]) {
	double d1 = (x - t[2]) * (t[1] - t[3]) - (t[0] - t[2]) * (y - t[3]);
	double d2 = (x - t[4]) * (t[3] - t[5]) - (t[2] - t[4]) * (y - t[5]);
	double d3 = (x - t[0]) * (t[5] - t[1]) - (t[4] - t[0]) * (y - t[1]);
	return !((d1 < 0 || d2 < 0 || d3 < 0) && (d1 > 0 || d2 > 0 || d3 > 0));
}

// Restart: a clockwise ring arrow, its gap at the top right and its head at the top pointing
// right, its bottom in line with the other icons'; bang puts an exclamation mark inside (the
// restart flashes firmware).
static bool restart_shape(double x, double y, bool bang) {
	const double cx = 10, cy = 10.8, r0 = 5.7, r1 = 7.7, gap0 = 25, gap1 = 95;
	static double head[6];
	if (!head[0]) {
		double t = gap1 * M_PI / 180, mid = (r0 + r1) / 2;
		double ex = cx + mid * cos(t), ey = cy - mid * sin(t);
		double dx = sin(t), dy = cos(t), nx = cos(t), ny = -sin(t); // clockwise, and outward
		double l = 3.8, w = 3.3;
		double h[6] = { ex + dx * l, ey + dy * l, ex + nx * w, ey + ny * w, ex - nx * w, ey - ny * w };
		memcpy(head, h, sizeof h);
	}
	double dx = x - cx, dy = cy - y, r = sqrt(dx * dx + dy * dy);
	double a = atan2(dy, dx) * 180 / M_PI;
	if (a < 0) a += 360;
	if (r >= r0 && r <= r1 && !(a > gap0 && a < gap1)) return true;
	if (in_triangle(x, y, head)) return true;
	return bang && x >= 9 && x <= 11 && ((y >= 7.2 && y <= 11.9) || (y >= 13.3 && y <= 15.2));
}

// lit: how many parts are bright (the rest are faint); 0 = all faint (not connected)
static void draw_icon(uint8_t *px, int lit, bool wifi) {
	for (int y = 0; y < NET_ICON; y++)
		for (int x = 0; x < NET_ICON; x++) {
			double a = 0;
			for (int sy = 0; sy < 4; sy++) // 4x4 samples a pixel
				for (int sx = 0; sx < 4; sx++) {
					double fx = x + (sx + 0.5) / 4, fy = y + (sy + 0.5) / 4;
					if (lit == -3 || lit == -4) {
						if (restart_shape(fx, fy, lit == -4)) a += 1.0;
					} else if (lit == -2) {
						if (warn_shape(fx, fy)) a += 1.0;
					} else if (lit < 0) {
						if (lock_shape(fx, fy)) a += 1.0;
					} else if (wifi) {
						int part = wifi_part(fx, fy);
						if (part) a += part <= lit ? 1.0 : 0.3;
					} else if (eth_shape(fx, fy, 0)) {
						a += 1.0;
					}
				}
			px[y * NET_ICON + x] = (uint8_t)(a / 16 * 255 + 0.5);
		}
}

// The speaker, its first waves (0-2) bright and the rest faint (by the volume)
static void draw_speaker(uint8_t *px, int waves) {
	for (int y = 0; y < NET_ICON; y++)
		for (int x = 0; x < NET_ICON; x++) {
			double a = 0;
			for (int sy = 0; sy < 4; sy++)
				for (int sx = 0; sx < 4; sx++) {
					int part = speaker_part(x + (sx + 0.5) / 4, y + (sy + 0.5) / 4);
					if (part) a += part == 1 || part - 1 <= waves ? 1.0 : 0.3;
				}
			px[y * NET_ICON + x] = (uint8_t)(a / 16 * 255 + 0.5);
		}
}

static void make_img(lv_image_dsc_t *d, uint8_t *px) {
	memset(d, 0, sizeof *d);
	d->header.magic = LV_IMAGE_HEADER_MAGIC;
	d->header.cf = LV_COLOR_FORMAT_A8;
	d->header.w = NET_ICON;
	d->header.h = NET_ICON;
	d->header.stride = NET_ICON;
	d->data_size = NET_ICON * NET_ICON;
	d->data = px;
}

static void make_net_icons(void) {
	draw_icon(eth_px, 0, false);
	make_img(&eth_img, eth_px);
	for (int i = 0; i < 5; i++) { // 0: not connected; 1-4: the dot and up to three arcs lit
		draw_icon(wifi_px[i], i, true);
		make_img(&wifi_img[i], wifi_px[i]);
	}
	draw_icon(lock_px, -1, false);
	make_img(&lock_img, lock_px);
	draw_icon(warn_px, -2, false);
	make_img(&warn_img, warn_px);
	for (int i = 0; i < 2; i++) { // restart; restart flashing firmware
		draw_icon(restart_px[i], -3 - i, false);
		make_img(&restart_img[i], restart_px[i]);
	}
	for (int y = 0; y < NET_ICON; y++) // updates waiting
		for (int x = 0; x < NET_ICON; x++) {
			int a = 0;
			for (int sy = 0; sy < 4; sy++)
				for (int sx = 0; sx < 4; sx++) a += download_shape(x + (sx + 0.5) / 4, y + (sy + 0.5) / 4);
			download_px[y * NET_ICON + x] = (uint8_t)(a * 255 / 16);
		}
	make_img(&download_img, download_px);
	for (int i = 0; i < 2; i++) { // sharing the wired network: faint while it starts, then bright
		for (int y = 0; y < NET_ICON; y++)
			for (int x = 0; x < NET_ICON; x++) {
				int a = 0;
				for (int sy = 0; sy < 4; sy++)
					for (int sx = 0; sx < 4; sx++) a += ap_shape(x + (sx + 0.5) / 4, y + (sy + 0.5) / 4);
				ap_px[i][y * NET_ICON + x] = (uint8_t)(a * (i ? 255 : 77) / 16);
			}
		make_img(&ap_img[i], ap_px[i]);
	}
	for (int i = 0; i < 3; i++) { // the speaker: no waves lit (silent), one, both
		draw_speaker(speaker_px[i], i);
		make_img(&speaker_img[i], speaker_px[i]);
	}
}

// Ethernet shows while a cable is connected, faint until it has an address. Wi-Fi shows unless
// it's switched off or missing: bars by signal, all faint while not connected. While it shares the
// wired network (an access point) it's a house with Wi-Fi in it, faint until it's on the air, and
// faint from Share or Stop sharing being tapped (gone once it's stopped). An amber
// warning shows left of them while of-netplan has something to say about the settings files,
// and the Network tab in Settings has an amber dot. The icons are one touch target, sized to
// those showing, that opens Settings at the Network tab.
// Each icon right of centre has a space the gear's width (GEAR_W), the icon in its middle, so
// they're all as wide to touch and evenly spaced, centre to centre: the gear, the network icons
// (each of them, the warning too), the speaker, and the update sign.
#define NET_GAP (GEAR_W - NET_ICON)       // between two icons in one touch target
#define NET_PAD ((GEAR_W - NET_ICON) / 2) // and either side of them
static bool wifi_scanning;
static struct wifi_status wifi_now;                       // what the helper last said

/* ---- automatic updates (openframe-scripts' of-update): what it's doing now ---- */

static void set_text(lv_obj_t *l, const char *t);
static void show_if(lv_obj_t *o, bool show);

enum upd_state { UPD_IDLE, UPD_CHECKING, UPD_DOWNLOADING, UPD_INSTALLING };

// What of-update is doing: its state file, if one holds its lock (a state left by a run that
// was killed doesn't count). Read straight from /run: it's the bar's to show, every 5 s.
static enum upd_state update_state(void) {
	int fd = open("/run/of-update.lock", O_RDONLY | O_CLOEXEC);
	if (fd < 0) return UPD_IDLE;
	bool busy = flock(fd, LOCK_SH | LOCK_NB) != 0;
	close(fd);
	if (!busy) return UPD_IDLE;
	char line[64] = "";
	FILE *f = fopen("/run/of-update/state", "r");
	if (f) { if (!fgets(line, sizeof line, f)) line[0] = 0; fclose(f); }
	if (!strncmp(line, "state=installing", 16)) return UPD_INSTALLING;
	if (!strncmp(line, "state=downloading", 17)) return UPD_DOWNLOADING;
	return UPD_CHECKING;
}

// True if the next restart flashes firmware (openframe-firmware said so, in the list of what
// needs the restart).
static bool firmware_at_restart(void) {
	bool flash = false;
	FILE *f = fopen("/run/reboot-required.pkgs", "r");
	if (f) {
		char line[64];
		while (fgets(line, sizeof line, f)) flash |= !strncmp(line, "openframe-firmware", 18);
		fclose(f);
	}
	return flash;
}

// of-update's status between runs (/var/lib/of-update/status, anyone may read it): how many
// updates are waiting, and whether the last run went wrong. Read straight from the file,
// with the bar's other signs, every 5 s.
static void update_waiting(int *pending, bool *failed) {
	*pending = 0;
	*failed = false;
	FILE *f = fopen("/var/lib/of-update/status", "r");
	if (!f) return;
	char line[160];
	while (fgets(line, sizeof line, f)) {
		if (!strncmp(line, "pending=", 8)) *pending = atoi(line + 8);
		else if (!strncmp(line, "result=", 7)) *failed = strncmp(line + 7, "ok", 2) && line[7] != '\n' && line[7];
	}
	fclose(f);
}

static void bar_vol_place(void);

// Share or Stop sharing just tapped: the bar's sign is faint at once (AP_BAR_STARTING shows it
// before the access point has a state to say; AP_BAR_STOPPING keeps it faint until it's gone),
// and the bar looks every second, not every 5, until it's settled.
enum { AP_BAR_AS_IS, AP_BAR_STARTING, AP_BAR_STOPPING };
static int ap_bar = AP_BAR_AS_IS;
static uint32_t ap_bar_at;
static lv_timer_t *ap_bar_timer;
static void update_net(lv_timer_t *t);

static void ap_bar_set(int how) {
	ap_bar = how;
	ap_bar_at = lv_tick_get();
	if (how != AP_BAR_AS_IS && !ap_bar_timer) ap_bar_timer = lv_timer_create(update_net, 1000, NULL);
	update_net(NULL);
}

static void update_net(lv_timer_t *t) {
	struct sprite_net n;
	sysinfo_net(&n);
	// (a start that never got going, after a minute: the bar as it is)
	if (ap_bar == AP_BAR_STARTING && (n.wifi_ap || lv_tick_elaps(ap_bar_at) > 60000)) ap_bar = AP_BAR_AS_IS;
	if (ap_bar == AP_BAR_STOPPING && (!n.wifi_ap || lv_tick_elaps(ap_bar_at) > 60000)) ap_bar = AP_BAR_AS_IS;
	if (ap_bar == AP_BAR_AS_IS && ap_bar_timer) {
		lv_timer_delete(ap_bar_timer);
		ap_bar_timer = NULL;
	}
	if (n.eth_up) {
		lv_obj_remove_flag(net_eth, LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_style_image_opa(net_eth, n.eth_ip[0] ? LV_OPA_COVER : LV_OPA_40, 0);
	} else {
		lv_obj_add_flag(net_eth, LV_OBJ_FLAG_HIDDEN);
	}
	// (a scan brings the card up for a few seconds: that isn't Wi-Fi being on)
	if (n.wifi_ap || ap_bar == AP_BAR_STARTING) { // sharing the wired network: the access point's sign instead of the bars
		lv_image_set_src(net_wifi, &ap_img[n.wifi_ap_on && ap_bar == AP_BAR_AS_IS]);
		lv_obj_remove_flag(net_wifi, LV_OBJ_FLAG_HIDDEN);
	} else if (n.wifi_present && n.wifi_enabled && !(wifi_scanning && !wifi_now.saved[0])) {
		int level = 0;
		if (n.wifi_ip[0]) level = n.wifi_dbm < 0 ? wifi_level(n.wifi_dbm) : 1; // as the list does
		lv_image_set_src(net_wifi, &wifi_img[level]);
		lv_obj_remove_flag(net_wifi, LV_OBJ_FLAG_HIDDEN);
	} else {
		lv_obj_add_flag(net_wifi, LV_OBJ_FLAG_HIDDEN);
	}
	if (n.notes) lv_obj_remove_flag(net_warn, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(net_warn, LV_OBJ_FLAG_HIDDEN);
	if (net_tab_dot) {
		if (n.notes) lv_obj_remove_flag(net_tab_dot, LV_OBJ_FLAG_HIDDEN);
		else lv_obj_add_flag(net_tab_dot, LV_OBJ_FLAG_HIDDEN);
	}
	int shown = 0;
	for (lv_obj_t *o = net_warn; o; o = o == net_warn ? net_wifi : o == net_wifi ? net_eth : NULL)
		shown += !lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN);
	if (shown) {
		lv_obj_set_width(net_box, shown * NET_ICON + (shown - 1) * NET_GAP + 2 * NET_PAD);
		lv_obj_remove_flag(net_box, LV_OBJ_FLAG_HIDDEN);
	} else {
		lv_obj_add_flag(net_box, LV_OBJ_FLAG_HIDDEN);
	}
	// The music note (shell_nowplaying_changed shows it), left of the network icons, or against the gear
	lv_obj_update_layout(net_box);
	lv_obj_t *edge = shown ? net_box : NULL; // what the next thing leftwards goes against
	if (np_box && !lv_obj_has_flag(np_box, LV_OBJ_FLAG_HIDDEN)) {
		if (edge) lv_obj_align_to(np_box, edge, LV_ALIGN_OUT_LEFT_MID, 0, 0);
		else lv_obj_align(np_box, LV_ALIGN_RIGHT_MID, -GEAR_W - BAR_EDGE, 0);
		lv_obj_update_layout(np_box);
		edge = np_box;
	}
	// While updates are checked for, downloaded or installed: a spinner left of the network
	// icons and the note (opening Settings at Updates), so nobody's surprised it's busy, or switches it off
	// without thinking.
	enum upd_state us = update_state();
	bool updating = us != UPD_IDLE;
	// ... and once an update needs a restart, a restart sign there instead, until it's had one
	// (at about 4am, or from Settings' Updates tab, where this goes)
	bool restart = !updating && access("/run/reboot-required", F_OK) == 0;
	// ... and otherwise, while updates are waiting (for the night, or Update now), a download
	// sign, and a dot on Settings' Updates tab: blue, or amber if the last run went wrong
	int pending;
	bool failed;
	update_waiting(&pending, &failed);
	bool waiting = !updating && !restart && pending > 0;
	if (upd_tab_dot) {
		show_if(upd_tab_dot, pending > 0 || failed);
		lv_obj_set_style_bg_color(upd_tab_dot, lv_color_hex(failed ? C_WARN : C_ACCENT), 0);
	}
	if (updating || restart || waiting) {
		lv_obj_t *sign = lv_obj_get_child(upd_box, 0);
		show_if(sign, restart || waiting); // the restart sign ("!" when the restart flashes firmware), or download
		if (restart) lv_image_set_src(sign, &restart_img[firmware_at_restart()]);
		else if (waiting) lv_image_set_src(sign, &download_img);
		show_if(lv_obj_get_child(upd_box, 1), updating); // the spinner
		if (edge) lv_obj_align_to(upd_box, edge, LV_ALIGN_OUT_LEFT_MID, 0, 0);
		else lv_obj_align(upd_box, LV_ALIGN_RIGHT_MID, -GEAR_W - BAR_EDGE, 0);
		lv_obj_remove_flag(upd_box, LV_OBJ_FLAG_HIDDEN);
		lv_obj_update_layout(upd_box);
		edge = upd_box;
	} else {
		lv_obj_add_flag(upd_box, LV_OBJ_FLAG_HIDDEN);
	}
	// The firmware offer's warning, until it's taken up or put aside
	if (fw_box) {
		if (fw_offer_shown() != FW_NONE && !fw_dismissed) {
			if (edge) lv_obj_align_to(fw_box, edge, LV_ALIGN_OUT_LEFT_MID, 0, 0);
			else lv_obj_align(fw_box, LV_ALIGN_RIGHT_MID, -GEAR_W - BAR_EDGE, 0);
			lv_obj_remove_flag(fw_box, LV_OBJ_FLAG_HIDDEN);
			lv_obj_update_layout(fw_box);
			edge = fw_box;
		} else {
			lv_obj_add_flag(fw_box, LV_OBJ_FLAG_HIDDEN);
		}
	}
	// Last, the leftmost: the speaker (bar_aud_update shows it), as its volume slider opens leftwards
	// from it over the bar's middle, and so covers none of the other icons
	if (aud_box && !lv_obj_has_flag(aud_box, LV_OBJ_FLAG_HIDDEN)) {
		if (edge) lv_obj_align_to(aud_box, edge, LV_ALIGN_OUT_LEFT_MID, 0, 0);
		else lv_obj_align(aud_box, LV_ALIGN_RIGHT_MID, -GEAR_W - BAR_EDGE, 0);
		if (bar_vol && !lv_obj_has_flag(bar_vol, LV_OBJ_FLAG_HIDDEN)) bar_vol_place(); // (open as the speaker moved: still up to it)
	}
}

static void gear_clicked(lv_event_t *e);
static void clock_clicked(lv_event_t *e);
static void dots_clicked(lv_event_t *e);
static void net_clicked(lv_event_t *e);
static void upd_box_clicked(lv_event_t *e);
static void aud_box_clicked(lv_event_t *e);
static void fw_box_clicked(lv_event_t *e) { fw_offer_open(); }
static void bar_vol_hide(void);
void shell_nowplaying_show(void) {
	if (ring_up) return; // (never over an alarm's screen: its buttons would be hidden)
	bar_vol_hide();
	pull_dismiss();
	nowplaying_open();
}
static void np_box_clicked(lv_event_t *e) { shell_nowplaying_show(); }
static void bar_vol_slid(lv_event_t *e);
static void bar_vol_pressed(lv_event_t *e);
static void bar_vol_released(lv_event_t *e);

static void build_bar(lv_obj_t *scr) {
	lv_obj_t *bar = bar_obj = lv_obj_create(scr);
	lv_obj_remove_style_all(bar);
	lv_obj_set_size(bar, SPRITE_W, BAR_H);
	lv_obj_set_style_bg_color(bar, lv_color_hex(C_BAR), 0);
	lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
	lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);

	// Everything in the bar is centred on its midline. Left: the time and date, as far in from
	// the left edge as the gear's glyph is from the right.
	int inset = (GEAR_W - text_w(LV_SYMBOL_SETTINGS, &lv_font_montserrat_20)) / 2 + BAR_EDGE;
	// The clock is a touch target the bar's height (Alarms), as wide as the time
	// is and CLOCK_PAD more each side for its pressed light; the group is that much further
	// left, so the time sits where it would without it. The date, placed by clock_layout, does
	// nothing.
	lv_obj_t *left = bar_left = lv_obj_create(bar);
	lv_obj_remove_style_all(left);
	lv_obj_set_size(left, LV_SIZE_CONTENT, BAR_H);
	lv_obj_align(left, LV_ALIGN_LEFT_MID, inset - CLOCK_PAD, 0);
	lv_obj_remove_flag(left, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	lv_obj_t *cbox = lv_obj_create(left);
	lv_obj_remove_style_all(cbox);
	lv_obj_set_size(cbox, LV_SIZE_CONTENT, BAR_H);
	lv_obj_set_style_pad_hor(cbox, CLOCK_PAD, 0);
	lv_obj_add_flag(cbox, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_remove_flag(cbox, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_style_bg_color(cbox, lv_color_white(), LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(cbox, LV_OPA_20, LV_STATE_PRESSED);
	rounded(cbox);
	lv_obj_add_event_cb(cbox, clock_clicked, LV_EVENT_CLICKED, NULL);
	lv_obj_align(cbox, LV_ALIGN_LEFT_MID, 0, 0);
	bar_clock = lv_obj_create(cbox); // (its cells: see clock_layout)
	lv_obj_remove_style_all(bar_clock);
	lv_obj_set_size(bar_clock, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(bar_clock, LV_FLEX_FLOW_ROW);
	lv_obj_remove_flag(bar_clock, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	lv_obj_align(bar_clock, LV_ALIGN_LEFT_MID, 0, 0);
	lv_obj_set_style_text_font(bar_clock, &lv_font_montserrat_20, 0);
	lv_obj_set_style_text_color(bar_clock, lv_color_hex(C_TEXT), 0);
	for (int i = 0; i < 9; i++) {
		lv_obj_t *l = lv_label_create(bar_clock);
		lv_label_set_text(l, "");
		lv_label_set_long_mode(l, LV_LABEL_LONG_CLIP);
		if (i < 8) clk_cell[i] = l;
		else clk_ampm = l;
	}
	bar_date = lv_label_create(left);
	lv_obj_set_style_text_font(bar_date, &lv_font_montserrat_14, 0);
	lv_obj_set_style_text_color(bar_date, lv_color_hex(C_DIM), 0);
	lv_label_set_text(bar_date, "");
	// the bell, while an alarm's set: beside the date (al_bell_place), the bar's height to touch
	bar_bell = lv_obj_create(bar);
	lv_obj_remove_style_all(bar_bell);
	lv_obj_set_size(bar_bell, 32, BAR_H);
	lv_obj_add_flag(bar_bell, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_remove_flag(bar_bell, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_style_bg_color(bar_bell, lv_color_white(), LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(bar_bell, LV_OPA_20, LV_STATE_PRESSED);
	rounded(bar_bell);
	lv_obj_add_event_cb(bar_bell, clock_clicked, LV_EVENT_CLICKED, NULL);
	lv_obj_t *bl = lv_label_create(bar_bell);
	lv_label_set_text(bl, LV_SYMBOL_BELL);
	lv_obj_set_style_text_font(bl, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(bl, lv_color_hex(C_DIM), 0);
	lv_obj_center(bl);
	lv_obj_add_flag(bar_bell, LV_OBJ_FLAG_HIDDEN);
	const char *v = settings_get("clock");
	clock_24 = !v || strcmp(v, "12h");
	v = settings_get("seconds");
	clock_secs = v && !strcmp(v, "yes");
	clock_layout();
	for (int i = 0; i < 2; i++) { // (within the sliders' -50 to 50, as interface.txt can be edited by hand)
		v = settings_get(i ? "greys" : "warmth");
		int o = v && *v ? atoi(v) : 0;
		colour_off[i] = o < -50 ? -50 : o > 50 ? 50 : o;
	}
	colour_apply();
	helper_request("smbios\n", smbios_done, NULL); // (the panel, for its colour; and About's)
	helper_request("firmware-status\n", fw_status_done, NULL);

	bar_title = lv_label_create(bar);
	lv_obj_set_style_text_font(bar_title, &lv_font_montserrat_14, 0);
	lv_obj_set_style_text_color(bar_title, lv_color_hex(C_DIM), 0);
	lv_label_set_text(bar_title, "");
	lv_obj_align(bar_title, LV_ALIGN_CENTER, 0, 0);

	// Centre: the page dots, as one touch target (the bar's height) that turns to the next page
	dots = lv_obj_create(bar);
	lv_obj_remove_style_all(dots);
	lv_obj_set_size(dots, LV_SIZE_CONTENT, BAR_H);
	lv_obj_set_flex_flow(dots, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(dots, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(dots, 14, 0);
	lv_obj_set_style_pad_hor(dots, 20, 0);
	rounded(dots);
	lv_obj_set_style_bg_color(dots, lv_color_white(), LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(dots, LV_OPA_20, LV_STATE_PRESSED);
	lv_obj_align(dots, LV_ALIGN_CENTER, 0, 0);
	lv_obj_remove_flag(dots, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(dots, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(dots, dots_clicked, LV_EVENT_CLICKED, NULL);

	// Right: Settings, a gear against the top, BAR_EDGE in from the right, the bar's height to touch
	gear = lv_obj_create(bar);
	lv_obj_remove_style_all(gear);
	lv_obj_set_size(gear, GEAR_W, BAR_H);
	lv_obj_align(gear, LV_ALIGN_TOP_RIGHT, -BAR_EDGE, 0);
	lv_obj_add_flag(gear, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_style_bg_color(gear, lv_color_white(), LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(gear, LV_OPA_20, LV_STATE_PRESSED);
	rounded(gear);
	lv_obj_t *gl = lv_label_create(gear);
	lv_label_set_text(gl, LV_SYMBOL_SETTINGS);
	lv_obj_set_style_text_font(gl, &lv_font_montserrat_20, 0);
	lv_obj_set_style_text_color(gl, lv_color_hex(C_TEXT), 0);
	lv_obj_center(gl);
	lv_obj_add_event_cb(gear, gear_clicked, LV_EVENT_CLICKED, NULL);

	// ... and to its left, the network icons
	make_net_icons();
	lv_obj_t *net = net_box = lv_obj_create(bar);
	lv_obj_remove_style_all(net);
	// Its width is set by update_net, for the icons showing (sized to its content, it didn't
	// grow when Wi-Fi appeared beside Ethernet, which was pushed out of it and lost). Pressed,
	// it lights as the gear does, which it sits against.
	lv_obj_set_size(net, 2 * NET_ICON + NET_GAP + 2 * NET_PAD, BAR_H);
	lv_obj_set_flex_flow(net, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(net, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(net, NET_GAP, 0);
	lv_obj_set_style_pad_hor(net, NET_PAD, 0);
	lv_obj_align(net, LV_ALIGN_RIGHT_MID, -GEAR_W - BAR_EDGE, 0);
	lv_obj_remove_flag(net, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(net, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_style_bg_color(net, lv_color_white(), LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(net, LV_OPA_20, LV_STATE_PRESSED);
	rounded(net);
	lv_obj_add_event_cb(net, net_clicked, LV_EVENT_CLICKED, NULL);
	// The warning, then Wi-Fi, then Ethernet, always: the flex row keeps creation order.
	net_warn = lv_image_create(net);
	lv_image_set_src(net_warn, &warn_img);
	lv_obj_set_style_image_recolor(net_warn, lv_color_hex(C_WARN), 0);
	lv_obj_set_style_image_recolor_opa(net_warn, LV_OPA_COVER, 0);
	lv_obj_add_flag(net_warn, LV_OBJ_FLAG_HIDDEN);
	net_wifi = lv_image_create(net);
	lv_image_set_src(net_wifi, &wifi_img[0]);
	net_eth = lv_image_create(net);
	lv_image_set_src(net_eth, &eth_img);
	for (lv_obj_t *o = net_eth; o; o = o == net_eth ? net_wifi : NULL) {
		lv_obj_set_style_image_recolor(o, lv_color_hex(C_TEXT), 0);
		lv_obj_set_style_image_recolor_opa(o, LV_OPA_COVER, 0);
		lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
	}

	// The update sign, as tall a target as the bar, put in place by update_net: a spinner while
	// updating, a restart arrow when an update needs a restart.
	upd_box = lv_obj_create(bar);
	lv_obj_remove_style_all(upd_box);
	lv_obj_set_size(upd_box, NET_ICON + 2 * NET_PAD, BAR_H);
	lv_obj_add_flag(upd_box, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_remove_flag(upd_box, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_style_bg_color(upd_box, lv_color_white(), LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(upd_box, LV_OPA_20, LV_STATE_PRESSED);
	rounded(upd_box);
	lv_obj_add_event_cb(upd_box, upd_box_clicked, LV_EVENT_CLICKED, NULL);
	lv_obj_t *ul = lv_image_create(upd_box);
	lv_image_set_src(ul, &restart_img[0]);
	lv_obj_set_style_image_recolor(ul, lv_color_hex(C_TEXT), 0);
	lv_obj_set_style_image_recolor_opa(ul, LV_OPA_COVER, 0);
	lv_obj_center(ul);
	lv_obj_t *usp = lv_spinner_create(upd_box);
	lv_spinner_set_anim_params(usp, 1000, 270);
	lv_obj_set_size(usp, NET_ICON, NET_ICON);
	lv_obj_center(usp);

	// The speaker, as tall a target as the bar, put in place by update_net and shown by
	// bar_aud_update (once there's a sound card). Its waves light by the volume.
	aud_box = lv_obj_create(bar);
	lv_obj_remove_style_all(aud_box);
	lv_obj_set_size(aud_box, NET_ICON + 2 * NET_PAD, BAR_H);
	lv_obj_add_flag(aud_box, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_remove_flag(aud_box, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_style_bg_color(aud_box, lv_color_white(), LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(aud_box, LV_OPA_20, LV_STATE_PRESSED);
	rounded(aud_box);
	lv_obj_add_event_cb(aud_box, aud_box_clicked, LV_EVENT_CLICKED, NULL);
	// The music note, as tall a target as the bar, put in place by update_net and shown while
	// something's playing: Now Playing, full screen, till a touch
	np_box = lv_obj_create(bar);
	lv_obj_remove_style_all(np_box);
	lv_obj_set_size(np_box, NET_ICON + 2 * NET_PAD, BAR_H);
	lv_obj_add_flag(np_box, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_remove_flag(np_box, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_style_bg_color(np_box, lv_color_white(), LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(np_box, LV_OPA_20, LV_STATE_PRESSED);
	rounded(np_box);
	lv_obj_add_event_cb(np_box, np_box_clicked, LV_EVENT_CLICKED, NULL);
	lv_obj_t *nl = lv_label_create(np_box);
	lv_label_set_text(nl, LV_SYMBOL_AUDIO);
	lv_obj_set_style_text_font(nl, &lv_font_montserrat_20, 0);
	lv_obj_set_style_text_color(nl, lv_color_hex(C_TEXT), 0);
	lv_obj_center(nl);
	lv_obj_add_flag(np_box, LV_OBJ_FLAG_HIDDEN);
	lv_obj_t *al = lv_image_create(aud_box);
	lv_image_set_src(al, &speaker_img[2]);
	lv_obj_set_style_image_recolor(al, lv_color_hex(C_TEXT), 0);
	lv_obj_set_style_image_recolor_opa(al, LV_OPA_COVER, 0);
	lv_obj_center(al);
	lv_obj_add_flag(aud_box, LV_OBJ_FLAG_HIDDEN);

	// The volume slider the speaker opens (while the OpenFrame sets the volume): in the bar
	// itself, over its title and page dots, so it shows over an app that keeps the bar too
	// (only the bar's strip of the shell shows then). Put in place as it opens (bar_vol_show).
	bar_vol = lv_obj_create(bar);
	lv_obj_remove_style_all(bar_vol);
	lv_obj_set_height(bar_vol, BAR_H);
	lv_obj_set_style_bg_color(bar_vol, lv_color_hex(C_BAR), 0);
	lv_obj_set_style_bg_opa(bar_vol, LV_OPA_COVER, 0);
	lv_obj_remove_flag(bar_vol, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(bar_vol, LV_OBJ_FLAG_CLICKABLE); // (a tap beside the slider goes no further)
	bar_vol_slider = lv_slider_create(bar_vol);
	lv_obj_set_height(bar_vol_slider, BAR_VOL_H); // (its width, as it opens: bar_vol_show)
	lv_slider_set_range(bar_vol_slider, 0, 100);
	lv_obj_set_ext_click_area(bar_vol_slider, 10);
	lv_obj_add_event_cb(bar_vol_slider, bar_vol_slid, LV_EVENT_VALUE_CHANGED, NULL);
	lv_obj_add_event_cb(bar_vol_slider, bar_vol_pressed, LV_EVENT_PRESSED, NULL);
	lv_obj_add_event_cb(bar_vol_slider, bar_vol_released, LV_EVENT_RELEASED, NULL);
	lv_obj_add_event_cb(bar_vol_slider, bar_vol_released, LV_EVENT_PRESS_LOST, NULL);
	lv_obj_add_event_cb(bar_vol_slider, bar_vol_released, LV_EVENT_INDEV_RESET, NULL);
	lv_obj_add_flag(bar_vol, LV_OBJ_FLAG_HIDDEN);
	lv_obj_remove_flag(usp, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_style_arc_width(usp, 3, 0);
	lv_obj_set_style_arc_width(usp, 3, LV_PART_INDICATOR);
	lv_obj_set_style_arc_color(usp, lv_color_hex(C_TEXT), 0);
	lv_obj_set_style_arc_opa(usp, LV_OPA_30, 0);
	lv_obj_set_style_arc_color(usp, lv_color_hex(C_TEXT), LV_PART_INDICATOR);
	lv_obj_add_flag(upd_box, LV_OBJ_FLAG_HIDDEN);

	// The firmware offer (Lucide's microchip, white as the bar's other icons: it's optional, not a warning), opening the offer
	fw_box = lv_obj_create(bar);
	lv_obj_remove_style_all(fw_box);
	lv_obj_set_size(fw_box, 24 + 2 * NET_PAD, BAR_H);
	lv_obj_add_flag(fw_box, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_remove_flag(fw_box, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_style_bg_color(fw_box, lv_color_white(), LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(fw_box, LV_OPA_20, LV_STATE_PRESSED);
	rounded(fw_box);
	lv_obj_add_event_cb(fw_box, fw_box_clicked, LV_EVENT_CLICKED, NULL);
	lv_obj_t *fwl = lv_label_create(fw_box);
	lv_label_set_text(fwl, UI_ICON_MICROCHIP);
	lv_obj_set_style_text_font(fwl, &sprite_ui_24, 0);
	lv_obj_set_style_text_color(fwl, lv_color_hex(C_TEXT), 0);
	lv_obj_center(fwl);
	lv_obj_add_flag(fw_box, LV_OBJ_FLAG_HIDDEN);

	update_net(NULL);
	clock_timer = lv_timer_create(update_clock, 1000, NULL);
	update_clock(NULL);
	lv_timer_create(update_net, 5000, NULL);
	lv_timer_create(rec_tick, 2000, NULL);
}

/* ---- pages ---- */

static void update_dots(void);
static void entry_clear(void);

static bool showing(lv_obj_t *page) { return page && !lv_obj_has_flag(page, LV_OBJ_FLAG_HIDDEN); }

static bool top_layer_free(void);

// The bar's targets reach BAR_REACH below it, where there's only the page's own background (no button, row or slider), as two taps aimed at its icons were traced landing just below them, on nothing. True for a touch beginning there, nearer the bar than anything below it, with one of the bar's targets above it.
#define BAR_REACH 16
static bool page_background(int x, int y) { // the page, or a panel on it: a fifth of the screen wide, half its height
	lv_point_t p = { x, y };
	lv_obj_t *o = lv_indev_search_obj(lv_screen_active(), &p);
	return !o || (lv_obj_get_width(o) >= SPRITE_W / 5 && lv_obj_get_height(o) >= SPRITE_H / 2);
}
static bool bar_reach(int x, int y) {
	if (y < BAR_H || y >= BAR_H + BAR_REACH || !top_layer_free() || drag == DRAG_TILE || cal) return false;
	// (as far below as the bar is above, the background still: a control there is nearer)
	if (!page_background(x, y) || !page_background(x, y + (y - BAR_H + 1))) return false;
	lv_point_t on = { x, BAR_H - 1 };
	lv_obj_t *target = lv_indev_search_obj(lv_screen_active(), &on);
	for (lv_obj_t *o = target; o; o = lv_obj_get_parent(o))
		if (o == bar_obj) return target != bar_obj;
	return false;
}

static const char *tt_where(int y) {
	if (!top_layer_free()) return "something over the screen";
	if (y < BAR_H) return "the bar";
	return showing(page_home) ? "home" : showing(page_settings) ? "Settings" : showing(page_wifi) ? "Wi-Fi" :
	       showing(page_entry) ? "text entry" : showing(page_netinfo) ? "network details" :
	       showing(page_news) ? "News" : showing(page_shop) ? "the Shop" : showing(page_shopapp) ? "a Shop app" :
	       showing(page_alarms) ? "Alarms" : showing(page_alarm) ? "an alarm" : "elsewhere";
}

static void show_page(lv_obj_t *page) {
	if (page != page_entry && showing(page_entry)) entry_clear(); // never leave a password lying about
	lv_obj_t *pages[] = { page_home, page_settings, page_wifi, page_entry, page_netinfo, page_news, page_shop, page_shopapp, page_alarms, page_alarm };
	for (size_t i = 0; i < sizeof pages / sizeof pages[0]; i++)
		if (pages[i]) lv_obj_add_flag(pages[i], LV_OBJ_FLAG_HIDDEN);
	lv_obj_remove_flag(page, LV_OBJ_FLAG_HIDDEN);
	snprintf(page_title, sizeof page_title, "%s", page == page_settings ? STR_TITLE_SETTINGS : page == page_netinfo ? (netinfo_kind == NETINFO_WIFI ? STR_TITLE_WIFI : STR_TITLE_ETHERNET) :
			  page == page_news ? STR_TITLE_WHATS_NEW : page == page_shop || page == page_shopapp ? STR_TITLE_SHOP :
			  page == page_alarms || page == page_alarm ? STR_TITLE_ALARMS :
			  page == page_wifi || page == page_entry ? STR_TITLE_WIFI : "");
	lv_label_set_text(bar_title, page_title);
	update_dots();
	// (the reinstall's Wi-Fi, left for anywhere else: its dialog again, straight away)
	if (rec_wifi && page != page_wifi && page != page_entry) rec_wifi_end();
}

static void toast_expire(lv_timer_t *t) {
	lv_obj_add_flag(toast, LV_OBJ_FLAG_HIDDEN);
	toast_timer = NULL;
	opening = NULL;
}

// Banners go by themselves: "Opening..." after 20 s if no window appears, others after 3 s.
static void show_toast(const char *text, uint32_t ms) {
	lv_label_set_text(lv_obj_get_child(toast, 0), text);
	lv_obj_remove_flag(toast, LV_OBJ_FLAG_HIDDEN);
	lv_obj_move_foreground(toast); // over a message or the calibration's screen there too
	if (toast_timer) lv_timer_delete(toast_timer);
	toast_timer = lv_timer_create(toast_expire, ms, NULL);
	lv_timer_set_repeat_count(toast_timer, 1);
}

void shell_notice(const char *text) {
	show_toast(text, 6000);
	sprite_lvgl_kick();
}

static void wifi_refresh(void);
static void ssh_refresh(void);
static void name_refresh(void);
static void upd_refresh(void);
static void eth_show(void);
static void netinfo_show(void);
static void net_notes_show(void);
static lv_obj_t *wifi_status_label;

static void saver_show(void); // (Display: which screensaver)

static bool unseen(void); // (the screensaver up, or the screen off: Settings' polling waits)

static void refresh_settings(lv_timer_t *t) {
	if (!visible || unseen()) return;
	if (showing(page_wifi)) { wifi_refresh(); return; }
	if (showing(page_netinfo)) { netinfo_show(); return; }
	if (!showing(page_settings)) return;
	// Wi-Fi's state from the helper (a root process chain each time): every 3 s only while
	// Network shows it, and once as Settings opens
	if (wifi_status_label && (!t || settings_tab == TAB_NETWORK)) wifi_refresh();
	if (!t) ssh_refresh(); // as Settings opens: it changes only when it's set
	if (!t) name_refresh();
	if (settings_tab == TAB_UPDATES) upd_refresh();
	eth_show();
	net_notes_show();
	if (settings_tab == TAB_ABOUT) about_show();
	if (settings_tab == TAB_SERVICES) services_show();
	if (!t && settings_tab == TAB_DISPLAY) saver_show(); // the screensavers installed
	bool autobl = sysinfo_backlight_auto();
	if (autobl) lv_obj_add_state(bl_auto, LV_STATE_CHECKED);
	else lv_obj_remove_state(bl_auto, LV_STATE_CHECKED);
	bl_mode_show(autobl);
	if (!autobl && !lv_obj_has_state(bl_slider, LV_STATE_PRESSED)) {
		// moved only if it's really elsewhere: the hardware has 33 steps, so what's read back
		// can be a point or two from what the slider set, and the knob would hop
		int b = sysinfo_backlight();
		if (b >= 0 && abs(b - (int)lv_slider_get_value(bl_slider)) > 2) lv_slider_set_value(bl_slider, b, LV_ANIM_OFF);
	}
	if (!t && settings_tab == TAB_DISPLAY) bl_limits_ask(); // as Settings opens at Display
}

static void shop_open(void);
static void build_shop(lv_obj_t *scr);

static void open_app(struct sprite_app *a) {
	if (a->builtin && !strcmp(a->exec, "shop")) {
		shop_open();
		return;
	}
	if (a->builtin && !strcmp(a->exec, "alarms")) {
		alarms_enter();
		return;
	}
	if (a->builtin) {
		show_page(page_settings);
		refresh_settings(NULL);
		return;
	}
	if (!a->pid && !a->pending) {
		char s[96];
		snprintf(s, sizeof s, STR_APP_OPENING, a->name);
		show_toast(s, 20000);
		opening = a;
	}
	sprite_open_app(a);
}

static void tile_clicked(lv_event_t *e) { open_app(lv_event_get_user_data(e)); }

// The gear opens Settings at its first tab, and from any of its screens goes home again.
static void gear_clicked(lv_event_t *e) {
	if (bar_app) { // over an app: Settings, as from home
		bar_leave_app();
		settings_show_tab(settings_tab_first);
		show_page(page_settings);
		refresh_settings(NULL);
		return;
	}
	if (!showing(page_home)) {
		show_page(page_home);
		return;
	}
	settings_show_tab(settings_tab_first);
	show_page(page_settings);
	refresh_settings(NULL);
}

// A bar icon's tap, as the gear's: Settings at its tab t, from wherever we are, or home if
// Settings is showing that tab already (a second tap closes it, as the gear's does).
static void bar_icon_tab(int t) {
	if (!bar_app && showing(page_settings) && settings_tab == t) {
		show_page(page_home);
		return;
	}
	bar_leave_app();
	settings_show_tab(t);
	show_page(page_settings);
	refresh_settings(NULL);
}

// The clock, and the bell beside it: Alarms (or, with Alarms showing, home again, as the gear's second tap is)
static void clock_clicked(lv_event_t *e) {
	if (!bar_app && (showing(page_alarms) || showing(page_alarm))) show_page(page_home);
	else alarms_enter();
}

// The network icons (and the warning): Settings at Network.
static void net_clicked(lv_event_t *e) { bar_icon_tab(TAB_NETWORK); }

// The updating sign: Settings at Updates.
static void upd_box_clicked(lv_event_t *e) { bar_icon_tab(TAB_UPDATES); }

/* ---- long-press sheet: open, close, open at startup ---- */

/* ---- buttons: one shape for every button, in Settings and in dialogs ---- */

// BUTTON_H tall (the smallest touch target), as wide as the label plus BUTTON_PAD each side,
// and no narrower than BUTTON_MIN_W. Main actions are the accent colour, others grey,
// destructive ones red. Pressed, a button darkens (the theme's recolour); it doesn't grow,
// which would push its corners outside its row and cut them off.
#define BUTTON_H 48
#define BUTTON_MIN_W 160
#define BUTTON_PAD 24
#define C_BUTTON_OTHER 0x3a4a5a
#define C_BUTTON_DANGER 0xb3403a
enum button_role { BUTTON_MAIN, BUTTON_OTHER, BUTTON_DANGER };

static lv_obj_t *button(lv_obj_t *parent, const char *text, enum button_role role, lv_event_cb_t cb, void *data) {
	int w = text_w(text, &lv_font_montserrat_20) + 2 * BUTTON_PAD;
	lv_obj_t *b = lv_button_create(parent);
	lv_obj_set_size(b, w > BUTTON_MIN_W ? w : BUTTON_MIN_W, BUTTON_H);
	lv_color_t c = lv_color_hex(role == BUTTON_MAIN ? C_ACCENT : role == BUTTON_DANGER ? C_BUTTON_DANGER : C_BUTTON_OTHER);
	lv_obj_set_style_bg_color(b, c, 0);
	lv_obj_set_style_bg_color(b, c, LV_STATE_DISABLED);
	lv_obj_set_style_bg_opa(b, LV_OPA_40, LV_STATE_DISABLED);
	lv_obj_set_style_text_color(b, lv_color_hex(C_TEXT), LV_STATE_DISABLED);
	lv_obj_set_style_text_opa(b, LV_OPA_50, LV_STATE_DISABLED);
	lv_obj_t *l = lv_label_create(b);
	lv_label_set_text(l, text);
	lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
	lv_obj_center(l);
	lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, data);
	return b;
}

// A back button: BACK_W wide, its words in the middle (child 0, as button()'s) and its chevron at the left
static lv_obj_t *back_button(lv_obj_t *parent, const char *text, lv_event_cb_t cb, void *data) {
	lv_obj_t *b = button(parent, text, BUTTON_MAIN, cb, data);
	lv_obj_set_width(b, BACK_W);
	lv_obj_t *chev = lv_label_create(b);
	lv_label_set_text(chev, LV_SYMBOL_LEFT);
	lv_obj_set_style_text_font(chev, &lv_font_montserrat_20, 0);
	lv_obj_align(chev, LV_ALIGN_LEFT_MID, 0, 0);
	return b;
}

// A row of buttons, BUTTON_GAP apart
#define BUTTON_GAP 20
static lv_obj_t *button_row(lv_obj_t *parent) {
	lv_obj_t *row = lv_obj_create(parent);
	lv_obj_remove_style_all(row);
	lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_column(row, BUTTON_GAP, 0);
	lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
	return row;
}

/* ---- dialogs: one kind for everything that asks something (the long-press sheet, the
   power questions, the calibration result) ---- */

// A card in the middle of a dimmed screen: a title, wrapping text, then a row of buttons. The
// card is DIALOG_MIN_W wide, or as wide as its buttons need.
#define DIALOG_MIN_W 460
#define DIALOG_PAD 24
#define C_CARD SPRITE_C_CARD
#define TAB_DOT_DROP 1   // a tab's dot, below the middle: it sits by lower-case letters
#define HINT_GAP 6         // between a setting's name and the hint under it
static lv_obj_t *dialog_backdrop;    // the open dialog's own dimmed backdrop, if it made one

static void dialog_close(void) {
	if (!dialog_backdrop) return;
	lv_obj_delete_async(dialog_backdrop);
	dialog_backdrop = NULL;
}

static void dialog_backdrop_clicked(lv_event_t *e) {
	if (lv_event_get_target(e) == lv_event_get_current_target(e)) dialog_close(); // outside the card
}

// on: a screen to put the card on (the calibration screen), or NULL for a dimmed backdrop of
// its own, which a tap outside the card closes if tap_out_closes.
static lv_obj_t *dialog_open(lv_obj_t *on, const char *title, const char *body, bool tap_out_closes) {
	if (!on) {
		dialog_close();
		on = dialog_backdrop = lv_obj_create(lv_layer_top());
		lv_obj_remove_style_all(on);
		lv_obj_set_size(on, SPRITE_W, SPRITE_H);
		lv_obj_set_style_bg_color(on, lv_color_black(), 0);
		lv_obj_set_style_bg_opa(on, LV_OPA_60, 0);
		lv_obj_add_flag(on, LV_OBJ_FLAG_CLICKABLE); // nothing underneath takes a touch meanwhile
		if (tap_out_closes) lv_obj_add_event_cb(on, dialog_backdrop_clicked, LV_EVENT_CLICKED, NULL);
	}
	lv_obj_t *card = lv_obj_create(on);
	lv_obj_remove_style_all(card);
	lv_obj_set_size(card, DIALOG_MIN_W, LV_SIZE_CONTENT);
	lv_obj_center(card);
	lv_obj_set_style_bg_color(card, lv_color_hex(C_CARD), 0);
	lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
	lv_obj_set_style_pad_all(card, DIALOG_PAD, 0);
	lv_obj_set_style_pad_row(card, 18, 0);
	lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
	lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE); // a tap on the card isn't a tap outside it
	lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
	rounded(card);
	lv_obj_t *t = lv_label_create(card);
	lv_label_set_text(t, title);
	lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(t, LV_PCT(100));
	lv_obj_set_style_text_font(t, &lv_font_montserrat_28, 0);
	lv_obj_set_style_text_color(t, lv_color_hex(C_TEXT), 0);
	if (body) {
		lv_obj_t *b = lv_label_create(card);
		lv_label_set_text(b, body);
		lv_label_set_long_mode(b, LV_LABEL_LONG_WRAP);
		lv_obj_set_width(b, LV_PCT(100));
		lv_obj_set_style_text_font(b, &lv_font_montserrat_20, 0);
		lv_obj_set_style_text_color(b, lv_color_hex(C_DIM), 0);
		lv_obj_set_style_text_line_space(b, 4, 0);
	}
	return card;
}

// A button on a dialog's card, in its row (made with the first), widening the card to fit.
// A dialog's buttons, given main action first and Cancel (or Close) last, are laid out the other way round at the card's right: the action in the bottom right corner, Cancel at the left of the row, anything else between them.
static lv_obj_t *dialog_button(lv_obj_t *card, const char *text, enum button_role role, lv_event_cb_t cb, void *data) {
	lv_obj_t *row = lv_obj_get_user_data(card);
	if (!row) {
		lv_obj_set_user_data(card, row = button_row(card));
		lv_obj_set_flex_align(row, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	}
	lv_obj_t *b = button(row, text, role, cb, data);
	lv_obj_move_to_index(b, 0);
	int w = 2 * DIALOG_PAD - BUTTON_GAP;
	for (uint32_t i = 0; i < lv_obj_get_child_count(row); i++)
		w += lv_obj_get_style_width(lv_obj_get_child(row, i), 0) + BUTTON_GAP;
	if (w > lv_obj_get_style_width(card, 0)) lv_obj_set_width(card, w);
	return b;
}

// What went wrong with something asked a while ago (a reply that comes in later): a dialog, unless one's open already (it isn't swept away: a question being answered, say) or nobody would see it (an app in front, the screensaver, the screen off), when it's a banner instead
static void late_dialog(const char *title, const char *body) {
	if (dialog_backdrop || bar_app || !visible || unseen()) {
		static char t[320];
		snprintf(t, sizeof t, "%s %s", title, body ? body : "");
		show_toast(t, 8000);
		return;
	}
	lv_obj_t *card = dialog_open(NULL, title, body, true);
	dialog_button(card, STR_COMMON_OK, BUTTON_MAIN, dialog_cancel, NULL);
}

// The open source licences (About's foot): the list, scrolling in a card of its own, as the full texts are in /usr/share/doc
static void oss_open(lv_event_t *e) {
	lv_obj_t *card = dialog_open(NULL, STR_OSS_TITLE, NULL, true);
	lv_obj_set_width(card, 680);
	lv_obj_t *box = lv_obj_create(card);
	lv_obj_remove_style_all(box);
	lv_obj_set_size(box, LV_PCT(100), 250);
	lv_obj_set_scroll_dir(box, LV_DIR_VER);
	lv_obj_set_scrollbar_mode(box, LV_SCROLLBAR_MODE_AUTO);
	lv_obj_t *l = lv_label_create(box);
	lv_label_set_text(l, STR_OSS_LIST);
	lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(l, LV_PCT(100));
	lv_obj_set_style_text_font(l, &pkg_font_16, 0); // (its middle dots aren't in LVGL's Montserrat)
	lv_obj_set_style_text_color(l, lv_color_hex(C_DIM), 0);
	lv_obj_set_style_text_line_space(l, 6, 0);
	dialog_button(card, STR_COMMON_OK, BUTTON_MAIN, dialog_cancel, NULL);
}

// Supporting BirdsLikeWires (About, above Open source): the support page's address as a QR code, as there's no browser here
#define SUPPORT_QR 150
#define SUPPORT_QR_MARGIN 8
static void support_open(lv_event_t *e) {
	lv_obj_t *card = dialog_open(NULL, STR_SUPPORT_TITLE, NULL, true);
	lv_obj_set_width(card, 600);
	lv_obj_t *w = lv_obj_create(card);
	lv_obj_remove_style_all(w);
	lv_obj_set_size(w, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(w, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(w, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(w, 24, 0);
	lv_obj_remove_flag(w, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *qbox = lv_obj_create(w); // the white margin a phone needs round it
	lv_obj_remove_style_all(qbox);
	lv_obj_set_size(qbox, SUPPORT_QR + 2 * SUPPORT_QR_MARGIN, SUPPORT_QR + 2 * SUPPORT_QR_MARGIN);
	lv_obj_set_style_bg_color(qbox, lv_color_white(), 0);
	lv_obj_set_style_bg_opa(qbox, LV_OPA_COVER, 0);
	lv_obj_set_style_radius(qbox, 8, 0);
	lv_obj_remove_flag(qbox, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *qr = lv_qrcode_create(qbox);
	lv_qrcode_set_size(qr, SUPPORT_QR);
	lv_qrcode_set_dark_color(qr, lv_color_black());
	lv_qrcode_set_light_color(qr, lv_color_white());
	lv_qrcode_update(qr, STR_SUPPORT_URL, strlen(STR_SUPPORT_URL));
	lv_obj_center(qr);
	lv_obj_t *c = lv_obj_create(w);
	lv_obj_remove_style_all(c);
	lv_obj_set_height(c, LV_SIZE_CONTENT);
	lv_obj_set_flex_grow(c, 1);
	lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(c, 12, 0);
	lv_obj_remove_flag(c, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *l = lv_label_create(c);
	lv_label_set_text(l, STR_SUPPORT_SCAN);
	lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(l, LV_PCT(100));
	lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
	lv_obj_set_style_text_color(l, lv_color_hex(C_DIM), 0);
	l = lv_label_create(c);
	lv_label_set_text(l, STR_SUPPORT_URL + strlen("https://")); // (as people say it)
	lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(l, LV_PCT(100));
	lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
	lv_obj_set_style_text_color(l, lv_color_hex(C_TEXT), 0);
	l = lv_label_create(c);
	lv_label_set_text(l, STR_SUPPORT_THANKS);
	lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
	lv_obj_set_style_text_color(l, lv_color_hex(C_DIM), 0);
	dialog_button(card, STR_COMMON_OK, BUTTON_MAIN, dialog_cancel, NULL);
}

// About's switch for the check-in messages (sprite-ping): interface.txt's ping=, which its services check each time
static void fw_show(void);
static void ping_switched(lv_event_t *e) {
	settings_set("ping", lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED) ? "yes" : "no");
	fw_show(); // firmware updates go with them: the bar's offer, and About's Firmware line
}

static void sheet_dismiss(void) {
	if (!sheet) return;
	dialog_close();
	sheet = NULL;
	sheet_app = NULL;
}

// The sheet's backdrop is going (closed by a tap outside, or by sheet_dismiss)
static void sheet_gone(lv_event_t *e) {
	sheet = NULL;
	sheet_app = NULL;
}

static void sheet_open(lv_event_t *e) {
	struct sprite_app *a = sheet_app;
	sheet_dismiss();
	open_app(a);
}

static void sheet_close_app(lv_event_t *e) {
	struct sprite_app *a = sheet_app;
	sheet_dismiss();
	char s[96];
	snprintf(s, sizeof s, STR_APP_CLOSING, a->name);
	show_toast(s, 4000);
	sprite_close_app(a);
}

static void sheet_startup(lv_event_t *e) {
	apps_set_autostart(sheet_app, lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED));
	shell_apps_changed();
}

static void sheet_option(lv_event_t *e) {
	apps_set_option(sheet_app, (int)(intptr_t)lv_event_get_user_data(e), lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED));
	shell_apps_changed();
}

// A switch on the sheet: its name, a note under it, and the switch at the right. The app's own come from its package, so they may have accents (pkg_font).
#define SHEET_TEXT_W 300
static void sheet_switch(lv_obj_t *card, const char *label, const char *note, bool on, lv_event_cb_t cb, void *data) {
	lv_obj_t *srow = lv_obj_create(card);
	lv_obj_remove_style_all(srow);
	lv_obj_set_size(srow, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(srow, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(srow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_t *text = lv_obj_create(srow);
	lv_obj_remove_style_all(text);
	lv_obj_set_size(text, SHEET_TEXT_W, LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(text, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(text, HINT_GAP, 0);
	lv_obj_t *l1 = lv_label_create(text);
	lv_label_set_text(l1, label);
	lv_label_set_long_mode(l1, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(l1, SHEET_TEXT_W);
	lv_obj_set_style_text_font(l1, &pkg_font_20, 0);
	lv_obj_set_style_text_color(l1, lv_color_hex(C_TEXT), 0);
	if (note && note[0]) {
		lv_obj_t *l2 = lv_label_create(text);
		lv_label_set_text(l2, note);
		lv_label_set_long_mode(l2, LV_LABEL_LONG_WRAP);
		lv_obj_set_width(l2, SHEET_TEXT_W);
		lv_obj_set_style_text_font(l2, &pkg_font_14, 0);
		lv_obj_set_style_text_color(l2, lv_color_hex(C_DIM), 0);
	}
	lv_obj_t *sw = lv_switch_create(srow);
	lv_obj_set_size(sw, 72, 38);
	if (on) lv_obj_add_state(sw, LV_STATE_CHECKED);
	lv_obj_add_event_cb(sw, cb, LV_EVENT_VALUE_CHANGED, data);
}

// An app's sheet: its name, open at startup and its own switches, then Open (and Close, while it runs) at the bottom, as a dialog's buttons are
static void open_sheet(struct sprite_app *a) {
	if (a->builtin || sheet) return;
	sheet_app = a;
	lv_obj_t *card = dialog_open(NULL, a->name, NULL, true);
	lv_obj_set_style_text_font(lv_obj_get_child(card, 0), &pkg_font_28, 0); // its title, the app's name
	sheet = dialog_backdrop;
	lv_obj_add_event_cb(sheet, sheet_gone, LV_EVENT_DELETE, NULL);
	sheet_switch(card, STR_APP_OPEN_AT_STARTUP, STR_APP_OPEN_AT_STARTUP_NOTE, apps_autostart() == a, sheet_startup, NULL);
	for (int i = 0; i < a->n_options; i++)
		sheet_switch(card, a->options[i].label, a->options[i].note, apps_option(a, i), sheet_option, (void *)(intptr_t)i);
	dialog_button(card, LV_SYMBOL_PLAY "  " STR_APP_OPEN, BUTTON_MAIN, sheet_open, NULL);
	if (a->pid || a->pending) dialog_button(card, LV_SYMBOL_CLOSE "  " STR_APP_CLOSE, BUTTON_DANGER, sheet_close_app, NULL);
	sprite_lvgl_kick();
}

static void tile_lift(lv_obj_t *tile, struct sprite_app *a);
static void tile_long_pressed(lv_event_t *e) {
	tile_lift(lv_event_get_current_target(e), lv_event_get_user_data(e));
}

/* ---- the home grid, in pages ---- */

// An app's icon: a rounded square of its colour, with a white glyph, and a running app's dot
// (green with a window, amber while starting), so the copy a held tile lifts has it too.
static lv_obj_t *make_badge(lv_obj_t *cell, const struct sprite_app *a) {
	lv_obj_t *badge = lv_obj_create(cell);
	lv_obj_remove_style_all(badge);
	lv_obj_set_size(badge, ICON_SIZE, ICON_SIZE);
	lv_obj_align(badge, LV_ALIGN_TOP_MID, 0, ICON_TOP);
	lv_obj_set_style_radius(badge, radius_for(ICON_SIZE, ICON_SIZE), 0);
	lv_obj_set_style_bg_color(badge, lv_color_hex(a->color), 0);
	lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
	lv_obj_remove_flag(badge, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	char buf[8];
	lv_obj_t *icon = lv_label_create(badge);
	const lv_font_t *font = icon_text(a, buf, sizeof buf, true);
	lv_label_set_text(icon, buf);
	lv_obj_set_style_text_font(icon, font, 0);
	lv_obj_set_style_text_color(icon, lv_color_white(), 0);
	lv_obj_center(icon);
	if (a->pid || a->pending) {
		lv_obj_t *dot = lv_obj_create(badge);
		lv_obj_remove_style_all(dot);
		lv_obj_set_size(dot, 12, 12);
		lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
		lv_obj_set_style_bg_color(dot, lv_color_hex(a->view ? 0x45d483 : C_WARN), 0);
		lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
		lv_obj_set_style_border_color(dot, lv_color_white(), 0);
		lv_obj_set_style_border_width(dot, 2, 0);
		lv_obj_align(dot, LV_ALIGN_TOP_RIGHT, -6, 6);
	}
	return badge;
}

static lv_obj_t *make_cell(lv_obj_t *page, struct sprite_app *a) {
	lv_obj_t *tile = lv_obj_create(page);
	lv_obj_remove_style_all(tile);
	lv_obj_set_size(tile, TILE_W, TILE_H);
	lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_remove_flag(tile, LV_OBJ_FLAG_SCROLLABLE);
	// a short click opens; a long press (which LVGL doesn't follow with SHORT_CLICKED) shows the sheet
	lv_obj_add_event_cb(tile, tile_clicked, LV_EVENT_SHORT_CLICKED, a);
	lv_obj_add_event_cb(tile, tile_long_pressed, LV_EVENT_LONG_PRESSED, a);

	make_badge(tile, a);

	lv_obj_t *name = lv_label_create(tile);
	lv_label_set_text(name, a->name);
	lv_label_set_long_mode(name, LV_LABEL_LONG_DOT); // wraps, and ends in ... past two lines
	lv_obj_set_size(name, TILE_W - 4, LABEL_H);
	lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_text_font(name, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_line_space(name, 0, 0);
	lv_obj_set_style_text_color(name, lv_color_hex(C_TEXT), 0);
	lv_obj_align(name, LV_ALIGN_TOP_MID, 0, ICON_TOP + ICON_SIZE + LABEL_GAP);

	// pressed look on the whole cell
	lv_obj_set_style_bg_color(tile, lv_color_white(), LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(tile, LV_OPA_20, LV_STATE_PRESSED);
	lv_obj_set_style_radius(tile, radius_for(TILE_W, TILE_H), 0);
	return tile;
}

static void slide_exec(void *obj, int32_t x) { lv_obj_set_x(obj, x); }

// Slide the strip to a page.
static void go_to_page(int p, bool animate) {
	if (p < 0) p = 0;
	if (p > n_pages - 1) p = n_pages - 1;
	cur_page = p;
	lv_anim_delete(strip, slide_exec);
	int to = -p * SPRITE_W;
	if (animate && lv_obj_get_x(strip) != to) {
		lv_anim_t a;
		lv_anim_init(&a);
		lv_anim_set_var(&a, strip);
		lv_anim_set_exec_cb(&a, slide_exec);
		lv_anim_set_values(&a, lv_obj_get_x(strip), to);
		lv_anim_set_duration(&a, PAGE_SLIDE_MS);
		lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
		lv_anim_start(&a);
	} else {
		lv_obj_set_x(strip, to);
	}
	update_dots();
}

// The dots are one touch target: each tap turns to the next page, round to the first again.
static void dots_clicked(lv_event_t *e) {
	if (n_pages > 1) go_to_page((cur_page + 1) % n_pages, true);
}

// Called with each position the shell is given, before LVGL sees it.
static void scroll_exec(void *obj, int32_t y) { lv_obj_scroll_to_y(obj, y, LV_ANIM_OFF); }

static void scroll_glide(lv_obj_t *obj, int from, int to, uint32_t ms) {
	lv_anim_delete(obj, scroll_exec);
	if (from == to) return;
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, obj);
	lv_anim_set_exec_cb(&a, scroll_exec);
	lv_anim_set_values(&a, from, to);
	lv_anim_set_duration(&a, ms);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_start(&a);
}

static lv_obj_t *shop_panel_showing(void);

// The scrolling screen showing, if any: sprite does its scrolling itself (see drag_input).
static lv_obj_t *scrolling_screen(void) {
	if (showing(page_settings)) return tab_panel[settings_tab];
	if (showing(page_wifi)) return page_wifi;
	if (showing(page_netinfo)) return page_netinfo;
	if (showing(page_news)) return page_news;
	if (showing(page_shop)) return shop_panel_showing();
	if (showing(page_shopapp)) return page_shopapp;
	if (showing(page_alarms)) return page_alarms;
	if (showing(page_alarm)) return page_alarm;
	return NULL;
}

// Nothing over the pages on the top layer (a message, a lifted tile...): the toast, which
// lives there too, doesn't count, as touches go through it.
static bool top_layer_free(void) {
	lv_obj_t *top = lv_layer_top();
	for (uint32_t i = 0; i < lv_obj_get_child_count(top); i++) {
		lv_obj_t *o = lv_obj_get_child(top, i);
		if (o != toast && !lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return false;
	}
	return true;
}

// Called with each position the shell is given, before LVGL sees it: page turning and
// scrolling, the same way everywhere.
static void drag_input(int x, int y, bool pressed, bool was_pressed) {
	if (drag == DRAG_TILE) { // a lifted tile (see tile_lift) follows, then drops
		if (pressed) tile_follow(x, y);
		else tile_drop(true);
		return;
	}
	bool free = !sheet && !cal && !ring_up && top_layer_free();
	if (pressed && !was_pressed) { // a touch begins
		// one page can be flicked too, against the ends: it shows there's paging to be had
		drag_can_page = free && pager && !lv_obj_has_flag(page_home, LV_OBJ_FLAG_HIDDEN);
		drag_scroll = free ? scrolling_screen() : NULL;
		drag_can_pull = free && y < BAR_H && !rec_wifi; // (not from the reinstall's Wi-Fi screens)
		lv_point_t p = { x, y };
		lv_obj_t *o = drag_scroll ? lv_indev_search_obj(lv_screen_active(), &p) : NULL;
		drag_slider = o && lv_obj_check_type(o, &lv_slider_class);
		// a button held for its repeat (an alarm's time): it's held however the finger wanders, never a scroll
		for (lv_obj_t *h = o; h; h = lv_obj_get_parent(h))
			if (lv_obj_has_flag(h, LV_OBJ_FLAG_USER_1)) { drag_scroll = NULL; break; }
		drag = ((drag_can_page || drag_scroll) && y >= BAR_H) || drag_can_pull ? DRAG_MAYBE : DRAG_NONE;
		drag_x0 = x;
		drag_y0 = y;
		if (drag_scroll) lv_anim_delete(drag_scroll, scroll_exec); // a touch stops a glide
		return;
	}
	if (drag == DRAG_NONE) return;
	int dx = x - drag_x0, dy = y - drag_y0;
	if (pressed) {
		if (drag == DRAG_MAYBE && drag_can_pull) { // from the bar: down brings the pull-down; else the bar's own taps
			if (dy >= PULL_START && dy > abs(dx)) {
				drag = DRAG_PULL;
				pull_build();
				lv_indev_reset(indev, NULL);
				lv_indev_wait_release(indev);
			} else {
				if (abs(dx) >= PAGE_DRAG_START || dy <= -PAGE_DRAG_START) drag = DRAG_NONE;
				return;
			}
		}
		if (drag == DRAG_PULL) {
			pull_place(dy);
			return;
		}
		if (drag == DRAG_MAYBE) {
			if (drag_can_page && abs(dx) >= PAGE_DRAG_START && abs(dx) >= abs(dy)) {
				drag = DRAG_PAGING;
				lv_anim_delete(strip, slide_exec);
			} else if (drag_scroll && (drag_slider ? abs(dy) >= 2 * PAGE_DRAG_START && abs(dy) > 2 * abs(dx)
							       : abs(dy) >= PAGE_DRAG_START && abs(dy) > abs(dx))) {
				drag = DRAG_SCROLL;
				scroll_y0 = lv_obj_get_scroll_y(drag_scroll);
				scroll_max = scroll_y0 + lv_obj_get_scroll_bottom(drag_scroll);
				if (scroll_max < 0) scroll_max = 0;
			} else if (abs(dx) >= PAGE_DRAG_START) {
				// sideways, and not a page turn: LVGL's (a slider's, say) until the finger lifts.
				// Without this a slider worked back and forth, the finger drifting up or down
				// as it does, became a scroll as it passed where it began, and stopped dead.
				drag = DRAG_NONE;
				return;
			} else {
				return;
			}
			// from here on the drag is ours: no tap, long press or LVGL scrolling
			lv_indev_reset(indev, NULL);
			lv_indev_wait_release(indev);
		}
		if (drag == DRAG_PAGING) {
			// past the first or last page, the strip moves a third as far as the finger
			bool edge = (cur_page == 0 && dx > 0) || (cur_page == n_pages - 1 && dx < 0);
			lv_obj_set_x(strip, -cur_page * SPRITE_W + (edge ? dx / 3 : dx));
		} else {
			int t = scroll_y0 - dy;
			if (t < 0) t /= 3;
			else if (t > scroll_max) t = scroll_max + (t - scroll_max) / 3;
			lv_obj_scroll_to_y(drag_scroll, t, LV_ANIM_OFF);
		}
		return;
	}
	double vx = 0, vy = 0; // px/ms over the last two reports
	if (nsmp == 2 && smp[1].t > smp[0].t) {
		vx = (smp[1].x - smp[0].x) / (smp[1].t - smp[0].t);
		vy = (smp[1].y - smp[0].y) / (smp[1].t - smp[0].t);
	}
	if (drag == DRAG_PULL) { // released: open, or back up
		if (pull_panel) pull_glide(dy >= PULL_OPEN_PX || vy >= PAGE_FLICK_SPEED);
	} else if (drag == DRAG_PAGING) { // released: turn the page, or settle back (from where the strip is)
		int p = cur_page;
		if (dx <= -PAGE_TURN_PX || vx <= -PAGE_FLICK_SPEED) p++;
		else if (dx >= PAGE_TURN_PX || vx >= PAGE_FLICK_SPEED) p--;
		go_to_page(p, true);
	} else if (drag == DRAG_SCROLL) { // released: spring back from past an end, or glide on
		int cur = lv_obj_get_scroll_y(drag_scroll);
		if (cur < 0) scroll_glide(drag_scroll, cur, 0, PAGE_SLIDE_MS);
		else if (cur > scroll_max) scroll_glide(drag_scroll, cur, scroll_max, PAGE_SLIDE_MS);
		else if (fabs(vy) >= SCROLL_GLIDE_MIN_SPEED) {
			int to = cur - (int)(vy * SCROLL_GLIDE_MS);
			if (to < 0) to = 0;
			if (to > scroll_max) to = scroll_max;
			scroll_glide(drag_scroll, cur, to, 2 * SCROLL_GLIDE_MS);
		}
	}
	drag = DRAG_NONE;
}

// Dots in the status bar for the pages, the current one bright; none with only one page.
static void update_dots(void) {
	if (!dots) return;
	lv_obj_clean(dots);
	bool show = n_pages > 1 && !lv_obj_has_flag(page_home, LV_OBJ_FLAG_HIDDEN) && !bar_app;
	if (!show) { lv_obj_add_flag(dots, LV_OBJ_FLAG_HIDDEN); return; }
	lv_obj_remove_flag(dots, LV_OBJ_FLAG_HIDDEN);
	for (int i = 0; i < n_pages; i++) {
		lv_obj_t *d = lv_obj_create(dots);
		lv_obj_remove_style_all(d);
		lv_obj_set_size(d, 8, 8);
		lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
		lv_obj_set_style_bg_color(d, lv_color_hex(i == cur_page ? C_TEXT : 0x4a5560), 0);
		lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
		lv_obj_remove_flag(d, LV_OBJ_FLAG_CLICKABLE);
	}
}

/* ---- arranging the home screen ---- */

// Each app has a place: a slot on one of up to MAX_PAGES pages, kept in
// /var/lib/sprite/layout (layout_path) as "<slot> <app id>" lines (slot = page * PER_PAGE + cell).
// Apps the file doesn't place (new ones) take the first free slots. A long press lifts a
// tile: keep holding it still (SHEET_HOLD_MS), or let go where it is, and the sheet opens;
// drag it and it follows the finger, the slot
// under it lit, and dropping it there swaps it with whatever was there. Held at a side
// edge, the pages turn; while a tile is up there's an empty page after the last (up to
// MAX_PAGES), to start a new one.
#define MAX_PAGES 3
#define MAX_SLOTS (MAX_PAGES * PER_PAGE)
#define EDGE_W 40                  // px at either side where a held tile turns the page
#define EDGE_HOLD_MS 600
#define SHEET_HOLD_MS 500          // a lifted tile held still this long opens its sheet
static struct sprite_app *slots[MAX_SLOTS];
static struct { char id[64]; int slot; } placed[MAX_SLOTS];
static int n_placed = -1;          // -1: the file hasn't been read yet

static lv_obj_t *lift_tile, *floater, *marker;
static struct sprite_app *lift_app;
static int lift_from, lift_to, lift_dx, lift_dy, edge_dir;
static bool lift_moved;
static lv_timer_t *sheet_timer;    // SHEET_HOLD_MS after a lift, unless it moves first
static lv_timer_t *edge_timer;

// In sprite's state directory (/var/lib/sprite, StateDirectory= in sprite.service), or, run
// by hand, ~/.local/state/sprite.
static const char *state_path(const char *name) {
	static char path[256];
	const char *state = getenv("STATE_DIRECTORY"), *home = getenv("HOME");
	if (state && state[0]) snprintf(path, sizeof path, "%s/%s", state, name);
	else snprintf(path, sizeof path, "%s/.local/state/sprite/%s", home && home[0] ? home : "/tmp", name);
	return path;
}
static const char *layout_path(void) { return state_path("layout"); }

static void layout_read(void) {
	n_placed = 0;
	FILE *f = fopen(layout_path(), "r");
	if (!f) return;
	char line[128];
	int slot;
	char id[64];
	while (n_placed < MAX_SLOTS && fgets(line, sizeof line, f))
		if (sscanf(line, "%d %63s", &slot, id) == 2 && slot >= 0 && slot < MAX_SLOTS) {
			placed[n_placed].slot = slot;
			snprintf(placed[n_placed].id, sizeof placed[0].id, "%s", id);
			n_placed++;
		}
	fclose(f);
}

// Written to a new file, synced, and renamed over the old, so a power cut leaves one or the other.
static void layout_write(void) {
	char dir[256], tmp[300];
	const char *path = layout_path();
	snprintf(dir, sizeof dir, "%s", path);
	for (char *p = dir + 1; (p = strchr(p, '/')); *p++ = '/') { *p = 0; mkdir(dir, 0755); }
	snprintf(tmp, sizeof tmp, "%s.new", path);
	n_placed = 0;
	FILE *f = fopen(tmp, "w");
	if (!f) { fprintf(stderr, "sprite: can't write %s: %s\n", tmp, strerror(errno)); return; }
	for (int s = 0; s < MAX_SLOTS; s++)
		if (slots[s]) {
			fprintf(f, "%d %s\n", s, slots[s]->id);
			placed[n_placed].slot = s;
			snprintf(placed[n_placed].id, sizeof placed[0].id, "%s", slots[s]->id);
			n_placed++;
		}
	fflush(f);
	fsync(fileno(f));
	fclose(f);
	if (rename(tmp, path) != 0) fprintf(stderr, "sprite: can't replace %s: %s\n", path, strerror(errno));
}

// Settings is the gear, not a tile; the Shop is a tile, moved like any other
static bool on_grid(const struct sprite_app *a) { return !a->hidden && !a->gone && !a->saver && !a->service && (!a->builtin || !strcmp(a->exec, "shop") || !strcmp(a->exec, "alarms")); }

static bool slotted(const struct sprite_app *a) {
	for (int s = 0; s < MAX_SLOTS; s++)
		if (slots[s] == a) return true;
	return false;
}

// Fills slots[] from the layout, then the rest: Alarms first, then the Shop, then the apps in
// name order; returns the number of pages used.
static int layout_assign(void) {
	if (n_placed < 0) layout_read();
	memset(slots, 0, sizeof slots);
	for (int i = 0; i < n_placed; i++) {
		if (slots[placed[i].slot]) continue;
		for (int k = 0; k < apps_count(); k++) {
			struct sprite_app *a = apps_get(k);
			if (!on_grid(a) || strcmp(a->id, placed[i].id)) continue;
			bool already = false;
			for (int s = 0; s < MAX_SLOTS; s++) already |= slots[s] == a;
			if (!already) slots[placed[i].slot] = a;
			break;
		}
	}
	// Alarms, built in, is the first tile till it's moved: one the layout hasn't placed (a new
	// unit, or one that had a layout before there were Alarms) goes in front, the tiles up to the
	// first gap moving along one for it, and that's kept.
	for (int k = 0; k < apps_count(); k++) {
		struct sprite_app *a = apps_get(k);
		if (!on_grid(a) || !a->builtin || strcmp(a->exec, "alarms") || slotted(a)) continue;
		int e = 0;
		while (e < MAX_SLOTS && slots[e]) e++;
		if (e == MAX_SLOTS) break;
		memmove(&slots[1], &slots[0], e * sizeof slots[0]);
		slots[0] = a;
		if (n_placed > 0) layout_write();
	}
	for (int pass = 0; pass < 2; pass++) // the Shop (built in) before the apps
	for (int k = 0; k < apps_count(); k++) {
		struct sprite_app *a = apps_get(k);
		if (!on_grid(a) || a->builtin != !pass || slotted(a)) continue;
		int s = 0;
		while (s < MAX_SLOTS && slots[s]) s++;
		if (s == MAX_SLOTS) { fprintf(stderr, "sprite: no room on the home screen for %s\n", a->name); continue; }
		slots[s] = a;
	}
	int last = 0;
	for (int s = 0; s < MAX_SLOTS; s++)
		if (slots[s]) last = s / PER_PAGE;
	return last + 1;
}

static void cell_pos(int slot, int *x, int *y) {
	int c = slot % PER_PAGE;
	*x = GRID_PAD_X + (c % GRID_COLS) * TILE_W;
	*y = GRID_PAD_TOP + (c / GRID_COLS) * TILE_H;
}

static lv_obj_t *new_page(int p) {
	lv_obj_t *page = lv_obj_create(strip);
	lv_obj_remove_style_all(page);
	lv_obj_set_size(page, SPRITE_W, SPRITE_H - BAR_H);
	lv_obj_set_pos(page, p * SPRITE_W, 0);
	lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);
	return page;
}

// The slot under a point on the screen, on the page showing.
static int slot_at(int x, int y) {
	int col = (x - GRID_PAD_X) / TILE_W, row = (y - BAR_H - GRID_PAD_TOP) / TILE_H;
	col = col < 0 ? 0 : col >= GRID_COLS ? GRID_COLS - 1 : col;
	row = row < 0 ? 0 : row >= GRID_ROWS ? GRID_ROWS - 1 : row;
	return cur_page * PER_PAGE + row * GRID_COLS + col;
}

static void mark_slot(int slot) {
	lift_to = slot;
	lv_obj_t *page = lv_obj_get_child(strip, slot / PER_PAGE);
	if (!page) return;
	if (lv_obj_get_parent(marker) != page) lv_obj_set_parent(marker, page);
	int x, y;
	cell_pos(slot, &x, &y);
	lv_obj_set_pos(marker, x, y);
}

static void edge_turn(lv_timer_t *t) {
	int p = cur_page + edge_dir;
	if (drag != DRAG_TILE || !edge_dir || p < 0 || p >= n_pages) return;
	go_to_page(p, true);
	mark_slot(slot_at(ptr_x, ptr_y)); // the cell at the edge the finger's on, on the new page
}

static void tile_drop(bool place);

// Held still since the lift: the sheet, with the finger still down (lifting it then does
// nothing: the touch is already LVGL's no more, and the drag is over).
static void tile_still(lv_timer_t *t) {
	sheet_timer = NULL;
	if (drag == DRAG_TILE && !lift_moved) tile_drop(true);
}

static void tile_lift(lv_obj_t *tile, struct sprite_app *a) {
	if (drag == DRAG_TILE || sheet) return;
	lift_from = -1;
	for (int s = 0; s < MAX_SLOTS; s++)
		if (slots[s] == a) lift_from = s;
	if (lift_from < 0) { open_sheet(a); return; }
	lift_app = a;
	lift_tile = tile;
	// LVGL sends the long press however far the finger has gone since it touched (nothing on the
	// home screen scrolls, so nothing takes the touch over), so a drag begun before the long press
	// lifts the tile with the finger already away from it. The icon is held where the finger first
	// touched it (drag_x0, drag_y0, from when the touch began) and goes under the finger now; one that
	// has gone that far is a drag already, not a hold for the sheet.
	lv_area_t c;
	lv_obj_get_coords(tile, &c);
	lift_dx = LV_CLAMP(0, drag_x0 - c.x1, TILE_W - 1);
	lift_dy = LV_CLAMP(0, drag_y0 - c.y1, TILE_H - 1);
	lift_moved = abs(ptr_x - drag_x0) >= PAGE_DRAG_START || abs(ptr_y - drag_y0) >= PAGE_DRAG_START;
	drag = DRAG_TILE;
	drag_x0 = ptr_x;
	drag_y0 = ptr_y;
	// a copy of the icon, over everything, to carry about, faded as the tile's name is, so the
	// whole tile dims as it lifts; the tile's own icon (its first child, from make_cell) is hidden
	// meanwhile, or the two faded icons over each other would look brighter than the name
	floater = lv_obj_create(lv_layer_top());
	lv_obj_remove_style_all(floater);
	lv_obj_set_size(floater, TILE_W, TILE_H);
	lv_obj_set_pos(floater, ptr_x - lift_dx, ptr_y - lift_dy);
	lv_obj_remove_flag(floater, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	make_badge(floater, a);
	lv_obj_set_style_opa(floater, LV_OPA_30, 0);
	lv_obj_set_style_opa(tile, LV_OPA_30, 0);
	lv_obj_add_flag(lv_obj_get_child(tile, 0), LV_OBJ_FLAG_HIDDEN);
	// where it would land: lit like a pressed cell
	marker = lv_obj_create(lv_obj_get_parent(tile));
	lv_obj_remove_style_all(marker);
	lv_obj_set_size(marker, TILE_W, TILE_H);
	lv_obj_set_style_bg_color(marker, lv_color_white(), 0);
	lv_obj_set_style_bg_opa(marker, LV_OPA_20, 0);
	lv_obj_set_style_radius(marker, radius_for(TILE_W, TILE_H), 0);
	lv_obj_remove_flag(marker, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	// one empty page after the last, to start a new one
	if (n_pages < MAX_PAGES) {
		new_page(n_pages++);
		lv_obj_set_width(strip, n_pages * SPRITE_W);
	}
	mark_slot(lift_moved ? slot_at(ptr_x, ptr_y) : lift_from);
	if (!lift_moved) {
		sheet_timer = lv_timer_create(tile_still, SHEET_HOLD_MS, NULL);
		lv_timer_set_repeat_count(sheet_timer, 1);
	}
	lv_obj_remove_state(tile, LV_STATE_PRESSED);
	lv_indev_reset(indev, NULL); // the drag is ours now: nothing more for LVGL from this touch
	lv_indev_wait_release(indev);
	sprite_lvgl_kick();
}

// Ends a lift: with place, the tile goes where it's marked (or, if it never moved, the sheet
// opens); without, it goes back.
static void tile_drop(bool place) {
	if (drag != DRAG_TILE) return;
	drag = DRAG_NONE;
	if (edge_timer) { lv_timer_delete(edge_timer); edge_timer = NULL; }
	if (sheet_timer) { lv_timer_delete(sheet_timer); sheet_timer = NULL; }
	lv_obj_delete(floater);
	floater = marker = NULL; // the marker goes with the grid, rebuilt below
	struct sprite_app *a = lift_app;
	if (place && !lift_moved) {
		lv_obj_set_style_opa(lift_tile, LV_OPA_COVER, 0);
		lv_obj_remove_flag(lv_obj_get_child(lift_tile, 0), LV_OBJ_FLAG_HIDDEN);
		shell_apps_changed(); // takes the empty page away again
		open_sheet(a);
		return;
	}
	if (place && lift_to != lift_from) {
		slots[lift_from] = slots[lift_to];
		slots[lift_to] = a;
		layout_write();
	}
	shell_apps_changed();
}

static void tile_follow(int x, int y) {
	if (!lift_moved && abs(x - drag_x0) < PAGE_DRAG_START && abs(y - drag_y0) < PAGE_DRAG_START) return;
	lift_moved = true;
	if (sheet_timer) { lv_timer_delete(sheet_timer); sheet_timer = NULL; } // a drag, not the sheet
	lv_obj_set_pos(floater, x - lift_dx, y - lift_dy);
	int dir = x < EDGE_W ? -1 : x >= SPRITE_W - EDGE_W ? 1 : 0;
	if (dir != edge_dir || !dir) {
		edge_dir = dir;
		if (edge_timer) { lv_timer_delete(edge_timer); edge_timer = NULL; }
		if (dir) edge_timer = lv_timer_create(edge_turn, EDGE_HOLD_MS, NULL);
	}
	if (!dir) {
		int s = slot_at(x, y);
		if (s != lift_to) mark_slot(s);
	}
}

static void rebuild_grid(void *unused) {
	rebuild_pending = false;
	if (sheet_app && sheet_app->gone) sheet_dismiss(); // its app was removed while its sheet was open
	if (drag == DRAG_TILE) return; // the lifted tile is still in it: the drop rebuilds
	lv_obj_clean(strip);
	n_pages = layout_assign();
	lv_obj_set_width(strip, n_pages * SPRITE_W);
	for (int p = 0; p < n_pages; p++) {
		lv_obj_t *page = new_page(p);
		for (int c = 0; c < PER_PAGE; c++) {
			struct sprite_app *a = slots[p * PER_PAGE + c];
			if (!a) continue;
			lv_obj_t *tile = make_cell(page, a);
			int x, y;
			cell_pos(p * PER_PAGE + c, &x, &y);
			lv_obj_set_pos(tile, x, y);
		}
	}
	go_to_page(cur_page, false);
	if (opening && opening->pid == 0 && !opening->pending) { // it exited before showing a window
		char s[96];
		snprintf(s, sizeof s, STR_APP_CLOSED, opening->name);
		show_toast(s, 3000);
		opening = NULL;
	}
}

void shell_apps_changed(void) {
	// Deferred: this can be called from inside a tile's own click handler.
	if (rebuild_pending || !strip) return;
	rebuild_pending = true;
	lv_async_call(rebuild_grid, NULL);
	sprite_lvgl_kick();
}

static void build_home(lv_obj_t *scr) {
	page_home = lv_obj_create(scr);
	lv_obj_remove_style_all(page_home);
	lv_obj_set_size(page_home, SPRITE_W, SPRITE_H - BAR_H);
	lv_obj_set_pos(page_home, 0, BAR_H);

	// The pages of the grid, side by side on a strip that the pager moves (see drag_input)
	pager = lv_obj_create(page_home);
	lv_obj_remove_style_all(pager);
	lv_obj_set_size(pager, SPRITE_W, SPRITE_H - BAR_H);
	lv_obj_remove_flag(pager, LV_OBJ_FLAG_SCROLLABLE);
	strip = lv_obj_create(pager);
	lv_obj_remove_style_all(strip);
	lv_obj_set_size(strip, SPRITE_W, SPRITE_H - BAR_H);
	lv_obj_remove_flag(strip, LV_OBJ_FLAG_SCROLLABLE);

	// On the top layer, over every page: made here on the screen, the pages made after it
	// (Settings, Wi-Fi, What's new...) were drawn over it, their text through it. Touches go
	// through it to what's underneath.
	toast = lv_obj_create(lv_layer_top());
	lv_obj_remove_style_all(toast);
	lv_obj_remove_flag(toast, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_size(toast, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
	lv_obj_set_style_bg_color(toast, lv_color_hex(0x26313c), 0);
	lv_obj_set_style_bg_opa(toast, LV_OPA_COVER, 0);
	rounded(toast);
	lv_obj_set_style_pad_hor(toast, 22, 0);
	lv_obj_set_style_pad_ver(toast, 10, 0);
	lv_obj_align(toast, LV_ALIGN_BOTTOM_MID, 0, -16);
	lv_obj_t *tl = lv_label_create(toast);
	lv_obj_set_style_text_font(tl, &lv_font_montserrat_20, 0);
	lv_obj_set_style_text_color(tl, lv_color_hex(C_TEXT), 0);
	lv_obj_add_flag(toast, LV_OBJ_FLAG_HIDDEN);
}

/* ---- settings ---- */

static void back_clicked(lv_event_t *e) { show_page(page_home); }
void shell_go_home(void) { show_page(page_home); }

/* Brightness: one slider. Fixed, it's the level; automatic, it's a range with a knob at each
   end, the lowest and highest automatic brightness goes to (of-backlight's min and max, in
   backlight.txt), with a switch for whether the screen goes off in the dark (off_below) or
   stays at its lowest. */

static int bl_min = 0, bl_max = 100, bl_off_below = 1; // of-backlight settings; its defaults till it says

static void bl_mode_show(bool autobl) {
	bool range = lv_slider_get_mode(bl_slider) == LV_SLIDER_MODE_RANGE;
	if (autobl && !range) {
		lv_slider_set_mode(bl_slider, LV_SLIDER_MODE_RANGE);
		lv_slider_set_range(bl_slider, 0, 100);
		lv_slider_set_value(bl_slider, bl_max, LV_ANIM_OFF); // the right first: the left can't pass it
		lv_slider_set_start_value(bl_slider, bl_min, LV_ANIM_OFF);
	} else if (!autobl && range) {
		lv_slider_set_range(bl_slider, 1, 100);
		lv_slider_set_mode(bl_slider, LV_SLIDER_MODE_NORMAL);
		int b = sysinfo_backlight();
		lv_slider_set_value(bl_slider, b >= 1 ? b : 1, LV_ANIM_OFF);
	}
	show_if(bl_hint, autobl);
	show_if(bl_off_row, autobl);
}

static void bl_limits_done(char *reply, void *data) {
	if (strcmp(helper_reply_status(reply), "ok")) return; // (an older system: its defaults)
	char *save = NULL;
	for (char *l = strtok_r(reply, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
		if (!strncmp(l, "min=", 4)) bl_min = atoi(l + 4);
		else if (!strncmp(l, "max=", 4)) bl_max = atoi(l + 4);
		else if (!strncmp(l, "off_below=", 10)) bl_off_below = atoi(l + 10);
	}
	if (lv_slider_get_mode(bl_slider) == LV_SLIDER_MODE_RANGE && !lv_obj_has_state(bl_slider, LV_STATE_PRESSED)) {
		lv_slider_set_value(bl_slider, bl_max, LV_ANIM_OFF);
		lv_slider_set_start_value(bl_slider, bl_min, LV_ANIM_OFF);
	}
	lv_obj_t *sw = lv_obj_get_child(bl_off_row, 1);
	if (bl_off_below > 0) lv_obj_add_state(sw, LV_STATE_CHECKED);
	else lv_obj_remove_state(sw, LV_STATE_CHECKED);
}

static void bl_limits_ask(void) { helper_request("backlight-settings\n", bl_limits_done, NULL); }

static void bl_limits_saved(char *reply, void *data) {
	const char *st = helper_reply_status(reply);
	if (strcmp(st, "ok")) {
		lv_obj_t *card = dialog_open(NULL, STR_DISPLAY_NOT_CHANGED, reason_text(st), true);
		dialog_button(card, STR_COMMON_OK, BUTTON_MAIN, dialog_cancel, NULL);
		sysinfo_backlight_request("reload"); // the limits in the file, not the ones it was sent
	}
	bl_limits_ask(); // what's in the file now
}

static void bl_limits_save(void) {
	char req[48];
	snprintf(req, sizeof req, "backlight-set %d %d %d\n", bl_min, bl_max, bl_off_below);
	helper_request(req, bl_limits_saved, NULL);
}

// The level the backlight has now, by the heading, read four times a second while the
// Display tab's in view: it follows the slider as it's dragged, and automatic brightness.
static void bl_now_tick(lv_timer_t *t) {
	if (!bl_now || !visible || unseen() || !showing(page_settings) || settings_tab != TAB_DISPLAY) return;
	int b = sysinfo_backlight();
	char s[16] = "";
	if (b == 0) snprintf(s, sizeof s, STR_COMMON_OFF);
	else if (b > 0) snprintf(s, sizeof s, STR_COMMON_NOW_PERCENT, b);
	set_text(bl_now, s);
}

// While the slider's held, the backlight shows the level under the finger: at once as a knob
// is grabbed, following it as it's dragged (of-backlight show, no fade), and fading back to
// what it should be as it's let go (the limits saved, or the level set).
//
// Sent only as the hardware's level (one of its few steps) changes, and at most every
// BL_SEND_MS, always ending with the latest: the slider moves at every frame while it's
// dragged, and of-backlight's service, in bash, takes a few milliseconds over each, on a CPU
// Sprite is busy drawing with. Sent at every change, they queued faster than it could take
// them, the light lagging further behind for as long as the slider was held. (The service
// also skips any it's fallen behind on, showing only the latest.) Ten a second is plenty to
// see the brightness by.
#define BL_SEND_MS 100
static int bl_shown = -1, bl_want = -1;  // the hardware level last sent; the level last asked for
static uint32_t bl_sent_at;
static lv_timer_t *bl_send_timer;        // the latest, when it came too soon after the last

static void bl_send(void) {
	int v = bl_want < 1 ? 1 : bl_want;   // (of-backlight shows nothing lower)
	int max = sysinfo_backlight_max(), step = max > 0 ? (v * max + 50) / 100 : v;
	if (step == bl_shown) return;
	bl_shown = step;
	bl_sent_at = lv_tick_get();
	char req[16];
	snprintf(req, sizeof req, "show %d", v);
	sysinfo_backlight_request(req);
}

static void bl_send_later(lv_timer_t *t) {
	bl_send_timer = NULL; // (a one-shot: LVGL deletes it)
	bl_send();
}

static void bl_send_cancel(void) {
	if (bl_send_timer) lv_timer_delete(bl_send_timer);
	bl_send_timer = NULL;
}

static lv_timer_t *bl_settle_timer, *bl_save_timer; // (see BL_SETTLE_MS, below)
static void bl_settle_cancel(void) {
	if (bl_settle_timer) lv_timer_delete(bl_settle_timer);
	if (bl_save_timer) lv_timer_delete(bl_save_timer);
	bl_settle_timer = bl_save_timer = NULL;
}

static void bl_show(int v) {
	bl_want = v;
	uint32_t since = lv_tick_elaps(bl_sent_at);
	if (bl_shown < 0 || since >= BL_SEND_MS) {
		bl_send_cancel();
		bl_send();
	} else if (!bl_send_timer) {
		bl_send_timer = lv_timer_create(bl_send_later, BL_SEND_MS - since, NULL);
		lv_timer_set_repeat_count(bl_send_timer, 1);
	}
}

// The knob a press has: LVGL only picks one once the finger moves, so its rule is used here
// (beyond either knob, that one; between them, the nearer).
static void bl_pressed(lv_event_t *e) {
	lv_slider_t *s = (lv_slider_t *)bl_slider;
	bl_settle_cancel(); // touched again before it settled: still being worked
	bl_send_cancel();
	bl_shown = -1;
	if (lv_slider_get_mode(bl_slider) != LV_SLIDER_MODE_RANGE) { bl_show(lv_slider_get_value(bl_slider)); return; }
	lv_point_t p;
	lv_indev_get_point(lv_indev_active(), &p);
	lv_obj_transform_point(bl_slider, &p, LV_OBJ_POINT_TRANSFORM_FLAG_INVERSE_RECURSIVE);
	int32_t lc = (s->left_knob_area.x1 + s->left_knob_area.x2) / 2, rc = (s->right_knob_area.x1 + s->right_knob_area.x2) / 2;
	bool right = p.x > s->right_knob_area.x2 || (p.x >= s->left_knob_area.x1 && LV_ABS(rc - p.x) < LV_ABS(lc - p.x));
	bl_show(right ? lv_slider_get_value(bl_slider) : lv_slider_get_left_value(bl_slider));
}

static void bl_dragged(lv_event_t *e) {
	if (!lv_obj_has_state(bl_slider, LV_STATE_PRESSED)) return; // set from here, not by a finger
	lv_slider_t *s = (lv_slider_t *)bl_slider;
	bool left = lv_slider_get_mode(bl_slider) == LV_SLIDER_MODE_RANGE && s->value_to_set == &s->bar.start_value;
	bl_show(left ? lv_slider_get_left_value(bl_slider) : lv_slider_get_value(bl_slider));
}

// Letting go settles BL_SETTLE_MS later (the fade back, or the level set), and automatic
// brightness's limits are written to OF-BOOT once the slider's been left BL_SAVE_MS; a touch
// again before then cancels both. The touchscreen loses contact now and then as a finger
// slides, and a finger working a slider lifts between strokes: each of those is a release
// here. Settled and saved at every one, the screen dipped between strokes, and the saves (a
// root process and a FAT write each) piled up faster than they finished, slowing everything
// for as long as the slider was worked.
#define BL_SETTLE_MS 600
#define BL_SAVE_MS 2000

static void timer_cancel(lv_timer_t **t) {
	if (*t) lv_timer_delete(*t);
	*t = NULL;
}

static lv_timer_t *timer_once(lv_timer_cb_t cb, uint32_t ms) {
	lv_timer_t *t = lv_timer_create(cb, ms, NULL);
	lv_timer_set_repeat_count(t, 1); // (LVGL deletes it once it's run)
	return t;
}

static void bl_save_now(lv_timer_t *t) {
	bl_save_timer = NULL;
	bl_limits_save();
}

static void bl_settle(lv_timer_t *t) {
	bl_settle_timer = NULL;
	bl_send_cancel(); // nothing shown after what follows
	bl_shown = -1;
	if (lv_slider_get_mode(bl_slider) == LV_SLIDER_MODE_RANGE) {
		bl_min = (int)lv_slider_get_left_value(bl_slider);
		bl_max = (int)lv_slider_get_value(bl_slider);
		// the fade back, by the new limits, now; OF-BOOT once it's been left a while longer
		char req[24];
		snprintf(req, sizeof req, "resume %d %d", bl_min, bl_max);
		sysinfo_backlight_request(req);
		timer_cancel(&bl_save_timer);
		bl_save_timer = timer_once(bl_save_now, BL_SAVE_MS - BL_SETTLE_MS);
		return;
	}
	char v[8];
	snprintf(v, sizeof v, "%d", (int)lv_slider_get_value(bl_slider));
	sysinfo_set_backlight(v);
	lv_obj_remove_state(bl_auto, LV_STATE_CHECKED);
}

static void bl_released(lv_event_t *e) {
	if (!e) { bl_settle(NULL); return; } // (from the Auto switch: at once)
	timer_cancel(&bl_settle_timer);
	bl_settle_timer = timer_once(bl_settle, BL_SETTLE_MS);
}

static void bl_auto_changed(lv_event_t *e) {
	bool on = lv_obj_has_state(bl_auto, LV_STATE_CHECKED);
	if (on) {
		sysinfo_set_backlight("auto");
		bl_limits_ask();
	}
	bl_mode_show(on);
	if (!on) bl_released(NULL);
}

static void bl_off_changed(lv_event_t *e) {
	// on: off below 1 (or whatever backlight.txt had above 0); off: never off, at its lowest
	static int had = 1;
	if (bl_off_below > 0) had = bl_off_below;
	bl_off_below = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED) ? had : 0;
	bl_limits_save();
}

static void confirm_cb(lv_event_t *e) {
	dialog_close();
	sysinfo_helper(lv_event_get_user_data(e)); // "reboot" or "poweroff"
}

static void dialog_cancel(lv_event_t *e) { dialog_close(); }

// A helper's "error: reason" as a sentence to show on its own: a capital, and a full stop.
static const char *reason_text(const char *st) {
	static char buf[256];
	const char *r = helper_reason(st);
	snprintf(buf, sizeof buf, "%s", r);
	size_t n = strlen(buf);
	if (n) buf[0] = (char)toupper((unsigned char)buf[0]);
	if (n && n < sizeof buf - 1 && !strchr(".!?", buf[n - 1])) { buf[n] = '.'; buf[n + 1] = 0; }
	return buf;
}

/* ---- erasing it for its next owner (sprite-helper factory-reset, of-reset) ---- */

static void reset_started(char *reply, void *data) {
	const char *st = helper_reply_status(reply);
	if (!strcmp(st, "ok")) { // it restarts when it's done; the dialog stays till then
		alarms_forget(); // (they're the owner's: of-reset deletes them, and they're not written back)
		al_bell_update();
		return;
	}
	dialog_close();
	lv_obj_t *card = dialog_open(NULL, STR_ERASE_FAILED, reason_text(st), true);
	dialog_button(card, STR_COMMON_OK, BUTTON_MAIN, dialog_cancel, NULL);
}

static void reset_go(lv_event_t *e) {
	dialog_close();
	// nothing to press, and no tapping it away: the OpenFrame restarts when it's done
	dialog_open(NULL, STR_ERASE_ERASING, STR_ERASE_ERASING_NOTE, false);
	helper_request("factory-reset\n", reset_started, NULL);
}

static void reset_sure(lv_event_t *e) {
	dialog_close();
	lv_obj_t *card = dialog_open(NULL, STR_ERASE_SURE, STR_ERASE_SURE_NOTE, true);
	dialog_button(card, LV_SYMBOL_TRASH "  " STR_ERASE_BUTTON, BUTTON_DANGER, reset_go, NULL);
	dialog_button(card, STR_COMMON_CANCEL, BUTTON_OTHER, dialog_cancel, NULL);
}

static void reset_ask(lv_event_t *e) {
	lv_obj_t *card = dialog_open(NULL, STR_ERASE_ASK,
				     STR_ERASE_ASK_NOTE, true);
	dialog_button(card, STR_ERASE_ASK_BUTTON, BUTTON_DANGER, reset_sure, NULL);
	dialog_button(card, STR_COMMON_CANCEL, BUTTON_OTHER, dialog_cancel, NULL);
}

/* ---- reinstalling from a USB stick (sprite-helper recover-start, openframe-scripts' recover) ---- */

// openframe-scripts' of-update leaves RECOVERY_FLAG when the internal memory is damaged past mending,
// and the OpenFrame mightn't start again: we ask the owner to reinstall it from a USB stick while it
// still runs, and the question stays (there's nothing to put off: it's to be reinstalled). The
// recover job says how it's going in RECOVER_STATE (state=, percent=, gone=, stick=, name=, token=, why=), and its
// dialog follows it.
#define RECOVERY_FLAG "/var/lib/openframe-verify/recovery"
#define RECOVERY_FLAG_RUN "/run/openframe-verify/recovery" // (where it is if the root wouldn't take it)
#define RECOVER_STATE "/run/of-recover/state"
#define RECOVER_PID "/run/of-recover/pid"   // the job's, while it runs
#define RECOVER_BUSY_MS 30000                // a helper answer not back in this long: not waited for
#define RECOVER_IDLE_MS 120000 // an app in front, left alone this long: home, for the question
static lv_obj_t *rec_bd;          // our dialog's backdrop, while it's the one open
static char rec_shown[16];        // the job's state it shows ("" for the question, "failed" for a failure)
static lv_obj_t *rec_body;        // its note
static lv_obj_t *rec_bar;         // while downloading and checking: how far it's got
static bool rec_busy;             // recover-start or recover-go asked, not answered yet
static int rec_min = 2;           // the smallest stick that will do, in GB
static uint32_t rec_busy_at;      // when
static lv_obj_t *rec_erase;       // the insert dialog's red button, greyed out till a stick's in

static bool rec_open(void) { return rec_bd && rec_bd == dialog_backdrop; }
static bool rec_flagged(void) { return !access(RECOVERY_FLAG, F_OK) || !access(RECOVERY_FLAG_RUN, F_OK); }
// the insert dialog's states (waiting, small, found, or rejected: a stick that failed, to be swapped)
static bool rec_insert_state(const char *st) {
	return !strcmp(st, "waiting") || !strcmp(st, "small") || !strcmp(st, "found") || !strcmp(st, "rejected");
}
static bool rec_insert_shown(void) { return rec_insert_state(rec_shown); }

// A state the job is still in (not failed, cancelled or gone)
static bool rec_active(const char *st) {
	return rec_insert_state(st) || !strcmp(st, "downloading") || !strcmp(st, "checking") || !strcmp(st, "copying") ||
	       !strcmp(st, "offline") || !strcmp(st, "restarting");
}

// The job still running: its pid alive (only just started, before it's written one: its state's new)
static bool rec_alive(void) {
	FILE *f = fopen(RECOVER_PID, "r");
	if (!f) {
		struct stat st;
		return !stat(RECOVER_STATE, &st) && time(NULL) - st.st_mtime < 30;
	}
	int pid = 0;
	if (fscanf(f, "%d", &pid) != 1) pid = 0;
	fclose(f);
	char p[32];
	snprintf(p, sizeof p, "/proc/%d", pid);
	return pid > 0 && !access(p, F_OK);
}

// (the dialog closed by anything else, Sprite's tidying as it goes out of sight, say: forgotten. Only
// if it's still ours: a dialog's deleted after the next one's open, as dialog_close deletes later)
static void rec_bd_deleted(lv_event_t *e) {
	if (lv_event_get_target(e) == rec_bd) rec_bd = rec_body = rec_bar = rec_erase = NULL;
}

static void rec_close(void) {
	if (rec_open()) dialog_close();
	rec_bd = rec_body = rec_bar = rec_erase = NULL;
}

static lv_obj_t *rec_dialog(const char *title, const char *body, const char *shown) {
	rec_close();
	lv_obj_t *card = dialog_open(NULL, title, body, false);
	// (wider than most, the same at every step: "Writing to the stick, please don't remove it." on one line)
	lv_obj_set_width(card, 500);
	rec_bd = dialog_backdrop;
	lv_obj_add_event_cb(rec_bd, rec_bd_deleted, LV_EVENT_DELETE, NULL);
	rec_body = lv_obj_get_child(card, 1);
	snprintf(rec_shown, sizeof rec_shown, "%s", shown);
	return card;
}

static void rec_start_cb(lv_event_t *e);

static void rec_failed_as(const char *title, const char *body) {
	lv_obj_t *card = rec_dialog(title, body, "failed");
	dialog_button(card, STR_RECOVER_RETRY, BUTTON_MAIN, rec_start_cb, NULL);
}
static void rec_failed(const char *body) { rec_failed_as(STR_RECOVER_FAILED, body); }

// The question, with its one answer
static void rec_ask(void) {
	lv_obj_t *card = rec_dialog(STR_RECOVER_TITLE, STR_RECOVER_NOTE, "");
	dialog_button(card, STR_RECOVER_BUTTON, BUTTON_MAIN, rec_start_cb, NULL);
}

static void rec_set_busy(void) { rec_busy = true; rec_busy_at = lv_tick_get(); }

static void rec_started(char *reply, void *data) {
	rec_busy = false;
	const char *st = helper_reply_status(reply);
	if (strcmp(st, "ok")) rec_failed_as(STR_RECOVER_FAILED_HELPER, reason_text(st));
}

static bool rec_went;             // it's been pressed: greyed out till the job moves on

static void rec_go_done(char *reply, void *data) {
	rec_busy = false;
	const char *st = helper_reply_status(reply);
	if (strcmp(st, "ok")) rec_failed_as(STR_RECOVER_FAILED_HELPER, reason_text(st));
}

static char rec_token[64];        // the job's token for the stick found, which the go-ahead names
static char rec_went_for[64];     // the token it was pressed for
static void rec_go_cb(lv_event_t *e) {
	lv_obj_add_state(rec_erase, LV_STATE_DISABLED); // (once)
	rec_went = true;
	snprintf(rec_went_for, sizeof rec_went_for, "%s", rec_token);
	rec_set_busy();
	char req[96];
	snprintf(req, sizeof req, "recover-go %s\n", rec_token); // (the stick shown: not one swapped in since)
	helper_request(req, rec_go_done, NULL);
}

// Waiting for a stick (waiting, small, found: the one dialog, its note and button following the job)
static void rec_insert(const char *shown) {
	static char note[160];
	snprintf(note, sizeof note, STR_RECOVER_INSERT_NOTE, rec_min); // (then the job's: rec_show)
	lv_obj_t *card = rec_dialog(STR_RECOVER_INSERT, note, shown);
	rec_erase = dialog_button(card, STR_RECOVER_ERASE, BUTTON_DANGER, rec_go_cb, NULL);
	// greyed out from the start: no fade into it (the theme's, which showed it red for a moment),
	// by a transition of no time for the colours it fades (never NULL: LVGL reads its list)
	static const lv_style_prop_t now_props[] = { LV_STYLE_BG_OPA, LV_STYLE_BG_COLOR, LV_STYLE_TEXT_OPA, LV_STYLE_TEXT_COLOR, 0 };
	static lv_style_transition_dsc_t now;
	if (!now.props) lv_style_transition_dsc_init(&now, now_props, lv_anim_path_linear, 0, 0, NULL);
	lv_obj_set_style_transition(rec_erase, &now, LV_PART_MAIN | LV_STATE_DISABLED);
	lv_obj_add_state(rec_erase, LV_STATE_DISABLED);
}

static void rec_start_cb(lv_event_t *e) {
	// the stick's question at once: the helper starts the job with it
	rec_went = false;
	rec_insert("waiting");
	rec_set_busy();
	helper_request("recover-start\n", rec_started, NULL);
}

// While the network's away: look again now (Try again), or the Wi-Fi screens, on their own
static void rec_retry_done(char *reply, void *data) { rec_busy = false; }
static void rec_noop(char *reply, void *data) {}
static void rec_retry_cb(lv_event_t *e) {
	show_toast(STR_RECOVER_RETRYING, 3000); // (looking can take a while, with nothing else to show for it)
	rec_set_busy();
	helper_request("recover-retry\n", rec_retry_done, NULL);
}
static lv_obj_t *wifi_back_label;  // the Wi-Fi screen's back button's text: "Back" while it's the reinstall's
static void wifi_choose_clicked(lv_event_t *e);
static void rec_wifi_cb(lv_event_t *e) {
	rec_close();
	rec_wifi = true;
	if (wifi_back_label) lv_label_set_text(wifi_back_label, STR_BACK_REINSTALL);
	wifi_choose_clicked(NULL);
}
static void rec_wifi_end_async(void *data) { rec_tick(NULL); }
static void rec_wifi_end(void) {
	rec_wifi = false;
	if (wifi_back_label) lv_label_set_text(wifi_back_label, STR_BACK_SETTINGS);
	if (showing(page_wifi) || showing(page_entry)) show_page(page_home);
	lv_async_call(rec_wifi_end_async, NULL); // (the dialog again now, not in two seconds)
}

// The job's state, from RECOVER_STATE: false if there's none
static char rec_name[64];         // the stick found: its maker and model
static bool rec_gone;             // downloading or checking, and the stick's been taken out (till the job gives up)
static bool rec_read(char *state, size_t n, int *percent, int *stick, char *why, size_t wn) {
	FILE *f = fopen(RECOVER_STATE, "r");
	if (!f) return false;
	char l[64];
	*state = *why = rec_name[0] = rec_token[0] = 0;
	rec_gone = false;
	*percent = *stick = 0;
	while (fgets(l, sizeof l, f)) {
		l[strcspn(l, "\n")] = 0;
		if (!strncmp(l, "state=", 6)) snprintf(state, n, "%s", l + 6);
		else if (!strncmp(l, "percent=", 8)) *percent = atoi(l + 8);
		else if (!strncmp(l, "stick=", 6)) *stick = atoi(l + 6);
		else if (!strncmp(l, "why=", 4)) snprintf(why, wn, "%s", l + 4);
		else if (!strncmp(l, "name=", 5)) snprintf(rec_name, sizeof rec_name, "%s", l + 5);
		else if (!strncmp(l, "token=", 6)) snprintf(rec_token, sizeof rec_token, "%s", l + 6);
		else if (!strcmp(l, "gone=1")) rec_gone = true;
		else if (!strncmp(l, "min=", 4) && atoi(l + 4) > 0) rec_min = atoi(l + 4);
	}
	fclose(f);
	return *state != 0;
}

// The dialog for the job's state, made again only as the state changes
static void rec_show(const char *state, int percent, int stick, const char *why) {
	static char note[200];
	if (!strcmp(state, "failed")) {
		rec_failed(!strcmp(why, "copy") ? STR_RECOVER_FAILED_COPY : !strcmp(why, "stopped") ? STR_RECOVER_FAILED_STOPPED :
			   STR_RECOVER_FAILED_STICK);
		return;
	}
	if (!strcmp(state, "offline")) {
		if (rec_open() && !strcmp(rec_shown, "offline")) return;
		lv_obj_t *card = rec_dialog(STR_RECOVER_OFFLINE, STR_RECOVER_OFFLINE_NOTE, "offline");
		dialog_button(card, STR_RECOVER_RETRY, BUTTON_MAIN, rec_retry_cb, NULL);
		dialog_button(card, STR_RECOVER_WIFI, BUTTON_OTHER, rec_wifi_cb, NULL);
		return;
	}
	if (rec_insert_state(state)) {
		if (!rec_open() || !rec_insert_shown()) rec_insert(state);
		snprintf(rec_shown, sizeof rec_shown, "%s", state);
		if (!strcmp(state, "found"))
			snprintf(note, sizeof note, STR_RECOVER_FOUND_NOTE, rec_name[0] ? rec_name : STR_RECOVER_FOUND_UNNAMED, stick / 1000.0);
		else if (!strcmp(state, "small")) snprintf(note, sizeof note, STR_RECOVER_SMALL_NOTE, stick, rec_min);
		else if (!strcmp(state, "rejected")) snprintf(note, sizeof note, "%s", STR_RECOVER_REJECTED_NOTE);
		else snprintf(note, sizeof note, STR_RECOVER_INSERT_NOTE, rec_min);
		if (strcmp(lv_label_get_text(rec_body), note)) lv_label_set_text(rec_body, note);
		// (taken out, or another stick in its place: that needs pressing again)
		if (strcmp(state, "found") || strcmp(rec_token, rec_went_for)) rec_went = false;
		if (!strcmp(state, "found") && !rec_went) lv_obj_remove_state(rec_erase, LV_STATE_DISABLED);
		else lv_obj_add_state(rec_erase, LV_STATE_DISABLED);
		return;
	}
	if (percent < 0) percent = 0;
	if (percent > 100) percent = 100;
	if (rec_open() && !strcmp(rec_shown, state)) {
		if (rec_bar) {
			lv_bar_set_value(rec_bar, percent, LV_ANIM_ON);
			// red while the stick's out, as the write fails
			lv_obj_set_style_bg_color(rec_bar, lv_color_hex(rec_gone ? C_BUTTON_DANGER : C_ACCENT), LV_PART_INDICATOR);
		}
		return;
	}
	const char *title = STR_RECOVER_DOWNLOADING, *body = STR_RECOVER_DOWNLOADING_NOTE;
	if (!strcmp(state, "downloading")) ;
	else if (!strcmp(state, "checking")) title = STR_RECOVER_CHECKING, body = STR_RECOVER_KEEP_IN;
	else if (!strcmp(state, "copying")) title = STR_RECOVER_COPYING, body = STR_RECOVER_KEEP_IN;
	else if (!strcmp(state, "restarting")) title = STR_RECOVER_RESTARTING, body = NULL; // (only a moment: the title's enough)
	lv_obj_t *card = rec_dialog(title, body, state);
	if (!strcmp(state, "downloading") || !strcmp(state, "checking")) {
		// the bar between the title and the note, as Updates' is
		rec_bar = lv_bar_create(card);
		lv_obj_move_to_index(rec_bar, 1);
		lv_obj_set_size(rec_bar, LV_PCT(100), 8);
		lv_bar_set_range(rec_bar, 0, 100);
		lv_obj_set_style_radius(rec_bar, LV_RADIUS_CIRCLE, 0);
		lv_obj_set_style_radius(rec_bar, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
		lv_obj_set_style_bg_color(rec_bar, lv_color_hex(C_BUTTON_OTHER), 0);
		lv_obj_set_style_bg_opa(rec_bar, LV_OPA_COVER, 0);
		lv_obj_set_style_bg_color(rec_bar, lv_color_hex(rec_gone ? C_BUTTON_DANGER : C_ACCENT), LV_PART_INDICATOR);
		lv_bar_set_value(rec_bar, percent, LV_ANIM_OFF);
	}
}

// Every 2 s: a running job's dialog follows it (even after Sprite's restarted), and says if it
// fails; otherwise, with the flag there, the question, once nothing else is in the way (an alarm,
// another dialog, the screensaver, the screen off; an app in front till it's been left alone)
static void rec_tick(lv_timer_t *t) {
	// (a helper that never answers isn't waited on for ever: the job's state is what counts)
	if (rec_busy && lv_tick_elaps(rec_busy_at) > RECOVER_BUSY_MS) rec_busy = false;
	if (rec_busy || ring_up) return;
	char state[64] = "", why[64] = "";
	int percent = 0, stick = 0;
	rec_read(state, sizeof state, &percent, &stick, why, sizeof why);
	// A job that's gone without saying so (killed, or unable to run on the damaged memory): failed,
	// so the owner can try again, never a dialog that waits for ever
	if (rec_active(state) && strcmp(state, "restarting") && !rec_alive()) {
		snprintf(state, sizeof state, "failed");
		snprintf(why, sizeof why, "stopped");
	}
	// The Wi-Fi screens, opened from the reinstall while the network's away: left alone while they're
	// in front and it's still away; otherwise its dialog again
	if (rec_wifi) {
		if ((showing(page_wifi) || showing(page_entry)) && !strcmp(state, "offline")) return;
		rec_wifi_end();
		return;
	}
	// The request taken back (the next check found nothing past mending) before anything's been
	// written: the job stopped and its dialog closed (never opened again as it stops)
	if (!rec_flagged() && (rec_insert_state(state) || !strcmp(state, "offline") || !strcmp(state, "failed"))) {
		if (strcmp(state, "failed")) helper_request("recover-cancel\n", rec_noop, NULL);
		if (rec_open()) rec_close();
		return;
	}
	bool following = rec_open() && rec_active(rec_shown);
	// (not over another dialog of the owner's, a Wi-Fi password, say: once it's closed)
	if (dialog_backdrop && !rec_open()) return;
	if (rec_active(state)) { rec_show(state, percent, stick, why); return; }
	if (following) {
		// the job's ended: as it failed, or (stopped some other way) the question again
		if (!strcmp(state, "failed")) rec_show(state, percent, stick, why);
		else rec_ask();
		return;
	}
	// (asked no more, the check found nothing damaged after all: the question, or a failure the helper
	// gave with no job behind it, closed)
	if (rec_open() && !rec_active(rec_shown) && !rec_flagged()) { rec_close(); return; }
	if (rec_open() || !rec_flagged()) return;
	if (dialog_backdrop || unseen()) return;
	if (bar_app || !visible) {
		// an app in front: home, once it's been left alone a while (not from under the owner's finger)
		uint64_t idle = sprite_idle_ms();
		if (!idle) idle = lv_tick_get(); // (not touched since Sprite started)
		if (idle >= RECOVER_IDLE_MS) sprite_go_home();
		return;
	}
	rec_ask();
}

static void after_update_cb(lv_event_t *e) {
	const char *what = lv_event_get_user_data(e);
	dialog_close();
	char req[48];
	snprintf(req, sizeof req, "after-update %s", what);
	sysinfo_helper(req);
	show_toast(!strcmp(what, "reboot") ? STR_POWER_WILL_RESTART
					   : STR_POWER_WILL_OFF, 4000);
}

static void power_ask(bool reboot);
static void upd_restart_clicked(lv_event_t *e) { power_ask(true); }

static void power_ask(bool reboot) {
	enum upd_state us = update_state();
	if (us == UPD_DOWNLOADING || us == UPD_INSTALLING) {
		// Not halfway through installing something: once it's done.
		lv_obj_t *card = dialog_open(NULL, STR_POWER_UPDATING,
					     reboot ? STR_POWER_UPDATING_RESTART
						    : STR_POWER_UPDATING_OFF, true);
		dialog_button(card, reboot ? LV_SYMBOL_REFRESH "  " STR_POWER_RESTART_WHEN_DONE : LV_SYMBOL_POWER "  " STR_POWER_OFF_WHEN_DONE,
			      reboot ? BUTTON_MAIN : BUTTON_DANGER, after_update_cb, reboot ? "reboot" : "poweroff");
		dialog_button(card, STR_COMMON_CANCEL, BUTTON_OTHER, dialog_cancel, NULL);
		return;
	}
	// firmware to flash at this restart: say so, so nobody's alarmed
	bool flash = firmware_at_restart();
	lv_obj_t *card = dialog_open(NULL, reboot ? STR_POWER_RESTART_ASK : STR_POWER_OFF_ASK,
				     reboot ? (flash ? STR_POWER_RESTART_ASK_FIRMWARE
						     : STR_POWER_RESTART_ASK_NOTE)
					    : flash ? STR_POWER_OFF_ASK_FIRMWARE
						    : STR_POWER_OFF_ASK_NOTE, true);
	dialog_button(card, reboot ? LV_SYMBOL_REFRESH "  " STR_POWER_RESTART : LV_SYMBOL_POWER "  " STR_POWER_OFF,
		      reboot ? BUTTON_MAIN : BUTTON_DANGER, confirm_cb, reboot ? "reboot" : "poweroff");
	dialog_button(card, STR_COMMON_CANCEL, BUTTON_OTHER, dialog_cancel, NULL);
}

/* ---- the power pull-down: drawn down from anywhere on the status bar (drag_input), not just
   its edge, which a resistive screen reads poorly. A panel of Screen off, Restart and Switch
   off slides down over the screen, dimming the rest, and goes back up at a tap outside it or
   once one's chosen. Over an app that keeps the bar, the compositor shows as much of the shell
   as the panel covers, and dims the app below it (sprite_shell_pull). ---- */

#define PULL_H 140           // the panel's height on the screen, open
#define PULL_R SPRITE_PULL_R // its lower corners' radius (the upper ones are off the top)
#define PULL_TILE_W 172
#define PULL_TILE_H 92
static int pull_shown;       // how much of it is on the screen, 0 to PULL_H
static uint8_t pull_dim(int shown) { return (uint8_t)(LV_OPA_60 * shown / PULL_H); } // the scrim's darkness
static bool sleep_now(void);

static void pull_place(int32_t shown) {
	if (!pull_panel) return; // (put away meanwhile)
	if (shown < 0) shown = 0;
	if (shown > PULL_H) shown = PULL_H;
	pull_shown = shown;
	lv_obj_set_y(pull_panel, shown - PULL_H - PULL_R);
	lv_obj_set_style_bg_opa(pull_scrim, pull_dim(shown), 0);
}

static void pull_anim_exec(void *o, int32_t shown) { pull_place(shown); }

static void pull_dismiss(void) { // at once, no glide
	if (!pull_scrim) return;
	lv_anim_delete(pull_panel, pull_anim_exec);
	lv_obj_add_flag(pull_scrim, LV_OBJ_FLAG_HIDDEN); // gone from the next frame, in which an app's bar shows only the bar again
	lv_obj_delete_async(pull_scrim);
	pull_scrim = pull_panel = NULL;
	if (drag == DRAG_PULL) drag = DRAG_NONE; // a finger still on it moves nothing now
}

static void pull_gone(lv_anim_t *a) { pull_dismiss(); }

static void pull_glide(bool open) {
	lv_anim_delete(pull_panel, pull_anim_exec);
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, pull_panel);
	lv_anim_set_exec_cb(&a, pull_anim_exec);
	lv_anim_set_values(&a, pull_shown, open ? PULL_H : 0);
	lv_anim_set_duration(&a, PAGE_SLIDE_MS);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	if (!open) lv_anim_set_completed_cb(&a, pull_gone);
	lv_anim_start(&a);
}

static void pull_scrim_clicked(lv_event_t *e) {
	if (lv_event_get_target(e) == lv_event_get_current_target(e)) pull_glide(false); // outside the panel
}

static void pull_chosen(lv_event_t *e) {
	const char *what = lv_event_get_user_data(e);
	pull_dismiss();
	if (!strcmp(what, "sleep")) {
		sleep_now();
		return;
	}
	bar_leave_app(); // (over an app, the question's asked on the shell's screen the app was opened from, home or the Shop)
	power_ask(!strcmp(what, "reboot"));
}

// A tile in the pull-down: a lighter box with a glyph and its name; Power off's is a red
// button, as Sprite's other red buttons are (white on red reads better than a red glyph).
static void pull_tile(lv_obj_t *row, const char *glyph, bool danger, const char *name, const char *what) {
	lv_obj_t *t = lv_obj_create(row);
	lv_obj_remove_style_all(t);
	lv_obj_set_size(t, PULL_TILE_W, PULL_TILE_H);
	lv_obj_set_flex_flow(t, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(t, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_row(t, 10, 0);
	if (danger) {
		lv_obj_set_style_bg_color(t, lv_color_hex(C_BUTTON_DANGER), 0);
		lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
		lv_obj_set_style_bg_color(t, lv_color_darken(lv_color_hex(C_BUTTON_DANGER), LV_OPA_20), LV_STATE_PRESSED);
	} else {
		lv_obj_set_style_bg_color(t, lv_color_white(), 0);
		lv_obj_set_style_bg_opa(t, LV_OPA_10, 0);
		lv_obj_set_style_bg_opa(t, LV_OPA_20, LV_STATE_PRESSED);
	}
	rounded(t);
	lv_obj_add_flag(t, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_remove_flag(t, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_event_cb(t, pull_chosen, LV_EVENT_CLICKED, (void *)what);
	lv_obj_t *g = lv_label_create(t);
	lv_label_set_text(g, glyph);
	lv_obj_set_style_text_font(g, &sprite_ui_24, 0);
	lv_obj_set_style_text_color(g, lv_color_hex(C_TEXT), 0);
	lv_obj_t *l = lv_label_create(t);
	lv_label_set_text(l, name);
	lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(l, lv_color_hex(C_TEXT), 0);
}

static void pull_build(void) {
	pull_dismiss();
	pull_scrim = lv_obj_create(lv_layer_top());
	lv_obj_remove_style_all(pull_scrim);
	lv_obj_set_size(pull_scrim, SPRITE_W, SPRITE_H);
	lv_obj_set_style_bg_color(pull_scrim, lv_color_black(), 0);
	lv_obj_add_flag(pull_scrim, LV_OBJ_FLAG_CLICKABLE); // nothing underneath takes a touch meanwhile
	lv_obj_remove_flag(pull_scrim, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_event_cb(pull_scrim, pull_scrim_clicked, LV_EVENT_CLICKED, NULL);
	pull_panel = lv_obj_create(pull_scrim);
	lv_obj_remove_style_all(pull_panel);
	lv_obj_set_size(pull_panel, SPRITE_W, PULL_H + PULL_R);
	lv_obj_set_style_bg_color(pull_panel, lv_color_hex(C_CARD), 0);
	lv_obj_set_style_bg_opa(pull_panel, LV_OPA_COVER, 0);
	lv_obj_set_style_radius(pull_panel, PULL_R, 0);
	lv_obj_add_flag(pull_panel, LV_OBJ_FLAG_CLICKABLE); // a tap on it isn't a tap outside it
	lv_obj_remove_flag(pull_panel, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *row = lv_obj_create(pull_panel);
	lv_obj_remove_style_all(row);
	lv_obj_set_size(row, LV_PCT(100), PULL_TILE_H);
	lv_obj_align(row, LV_ALIGN_BOTTOM_MID, 0, -(PULL_H - PULL_TILE_H) / 2); // centred in what shows (the panel's PULL_R more is off the top)
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(row, 16, 0);
	lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
	pull_tile(row, UI_ICON_MONITOR_OFF, false, STR_PULL_SCREEN_OFF, "sleep");
	pull_tile(row, UI_ICON_REFRESH_CW, false, STR_POWER_RESTART, "reboot");
	pull_tile(row, UI_ICON_POWER, true, STR_POWER_OFF, "poweroff");
	pull_place(0);
}

// A list screen (Settings) is a column of headings and rows, ROW_GAP apart. Every row of
// controls is ROW_H tall (a button fills it; a switch or slider sits in its middle), so the
// space above a heading is the same whatever came before it: ROW_GAP plus HEADING_SPACE.
#define ROW_GAP 12
#define ROW_H 48
#define HEADING_SPACE 16
#define LIST_ROW_GAP 4      // a list of choices (networks): rows closer together, each pressable
#define LIST_ROW_PAD 12     // ... with their content inset, inside the press highlight

static lv_obj_t *section(lv_obj_t *parent, const char *title) {
	lv_obj_t *l = lv_label_create(parent);
	lv_obj_set_style_margin_top(l, HEADING_SPACE, 0);
	lv_label_set_text(l, title);
	lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
	lv_obj_set_style_text_color(l, lv_color_hex(C_DIM), 0);
	return l;
}

/* ---- touch calibration ---- */

static void apply(const double m[6], double x, double y, double *ox, double *oy) {
	*ox = m[0] * x + m[1] * y + m[2];
	*oy = m[3] * x + m[4] * y + m[5];
}

// Least squares for x' = a x + b y + c (and the same for y'), by the normal equations.
static bool cal_fit(double m[6]) {
	double S[3][3] = { { 0 } }, bx[3] = { 0 }, by[3] = { 0 };
	for (int i = 0; i < CAL_N; i++) {
		double v[3] = { cal_raw[i][0], cal_raw[i][1], 1 };
		for (int r = 0; r < 3; r++) {
			for (int c = 0; c < 3; c++) S[r][c] += v[r] * v[c];
			bx[r] += v[r] * cal_pts[i][0];
			by[r] += v[r] * cal_pts[i][1];
		}
	}
	double det = S[0][0] * (S[1][1] * S[2][2] - S[1][2] * S[2][1]) - S[0][1] * (S[1][0] * S[2][2] - S[1][2] * S[2][0]) +
		     S[0][2] * (S[1][0] * S[2][1] - S[1][1] * S[2][0]);
	if (fabs(det) < 1e-9) return false;
	for (int k = 0; k < 2; k++) { // Cramer's rule, once for x' and once for y'
		double *b = k ? by : bx;
		for (int col = 0; col < 3; col++) {
			double T[3][3];
			memcpy(T, S, sizeof T);
			for (int r = 0; r < 3; r++) T[r][col] = b[r];
			double d = T[0][0] * (T[1][1] * T[2][2] - T[1][2] * T[2][1]) - T[0][1] * (T[1][0] * T[2][2] - T[1][2] * T[2][0]) +
				   T[0][2] * (T[1][0] * T[2][1] - T[1][1] * T[2][0]);
			m[k * 3 + col] = d / det;
		}
	}
	return true;
}

static void cal_errors(const double m[6], double *mean, double *worst) {
	*mean = *worst = 0;
	for (int i = 0; i < CAL_N; i++) {
		double x, y;
		apply(m, cal_raw[i][0], cal_raw[i][1], &x, &y);
		double e = hypot(x - cal_pts[i][0], y - cal_pts[i][1]);
		*mean += e / CAL_N;
		if (e > *worst) *worst = e;
	}
}

static void cal_close(void) {
	cal_collecting = false;
	sprite_calibrating(false);
	if (cal) { lv_obj_delete_async(cal); cal = NULL; }
}

static void cal_show_cross(void);
static void cal_start(lv_event_t *e);

static void cal_cancel(lv_event_t *e) {
	sprite_set_calibration(cal_prev);
	cal_close();
}

static void cal_save(lv_event_t *e) {
	char v[160];
	snprintf(v, sizeof v, "%.6f,%.6f,%.4f,%.6f,%.6f,%.4f", cal_new[0], cal_new[1], cal_new[2], cal_new[3], cal_new[4], cal_new[5]);
	settings_set("calibration", v);
	cal_close();
	show_toast(STR_DISPLAY_CALIBRATE_SAVED, 3000);
}

static void cal_result(void) {
	cal_collecting = false;
	sprite_calibrating(false);
	lv_obj_clean(cal);
	double before, before_worst, after, after_worst;
	cal_errors(cal_prev, &before, &before_worst);
	if (!cal_fit(cal_new)) after_worst = 1e9;
	else cal_errors(cal_new, &after, &after_worst);
	if (after_worst > 25) { // one tap well away from its cross, most likely
		lv_obj_t *card = dialog_open(cal, STR_DISPLAY_CALIBRATE_BAD,
					     STR_DISPLAY_CALIBRATE_BAD_NOTE, false);
		dialog_button(card, LV_SYMBOL_REFRESH "  " STR_DISPLAY_CALIBRATE_AGAIN, BUTTON_MAIN, cal_start, NULL);
		dialog_button(card, STR_COMMON_CANCEL, BUTTON_OTHER, cal_cancel, NULL);
		return;
	}
	// Try the new calibration straight away, so the buttons below are tapped with it.
	sprite_set_calibration(cal_new);
	char body[200];
	snprintf(body, sizeof body, STR_DISPLAY_CALIBRATE_RESULT, before, before_worst, after, after_worst);
	lv_obj_t *card = dialog_open(cal, STR_DISPLAY_CALIBRATE_TITLE, body, false);
	dialog_button(card, LV_SYMBOL_OK "  " STR_DISPLAY_CALIBRATE_SAVE, BUTTON_MAIN, cal_save, NULL);
	dialog_button(card, LV_SYMBOL_REFRESH "  " STR_DISPLAY_CALIBRATE_AGAIN, BUTTON_OTHER, cal_start, NULL);
	dialog_button(card, STR_COMMON_CANCEL, BUTTON_OTHER, cal_cancel, NULL);
}

static void cal_tap(double x, double y) {
	cal_raw[cal_i][0] = x;
	cal_raw[cal_i][1] = y;
	if (++cal_i == CAL_N) cal_result();
	else cal_show_cross();
	sprite_lvgl_kick();
}

static void cal_show_cross(void) {
	lv_obj_clean(cal);
	int x = cal_pts[cal_i][0], y = cal_pts[cal_i][1];
	for (int k = 0; k < 2; k++) { // a cross: two thin bars
		lv_obj_t *bar = lv_obj_create(cal);
		lv_obj_remove_style_all(bar);
		lv_obj_set_style_bg_color(bar, lv_color_white(), 0);
		lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
		if (k == 0) { lv_obj_set_size(bar, 40, 2); lv_obj_set_pos(bar, x - 20, y - 1); }
		else { lv_obj_set_size(bar, 2, 40); lv_obj_set_pos(bar, x - 1, y - 20); }
	}
	lv_obj_t *l = lv_label_create(cal);
	lv_label_set_text_fmt(l, STR_DISPLAY_CALIBRATE_TAP, cal_i + 1, CAL_N);
	lv_obj_set_style_text_color(l, lv_color_hex(C_DIM), 0);
	lv_obj_align(l, LV_ALIGN_CENTER, 0, cal_pts[cal_i][1] == 240 ? 60 : 0);
}

/* ---- test patterns: known pixel values, full screen, for judging the panel (and the colour table, which they go through like everything else) by eye ---- */

static lv_obj_t *tp, *tp_img, *tp_marks, *tp_cap, *tp_panel; // the screen, its picture, labels on it, the page's caption, the colour's sliders
static lv_draw_buf_t *tp_buf;
static int tp_page;
#define TP_PAGES 4

static void tp_rect(int x0, int y0, int x1, int y1, uint8_t r, uint8_t g, uint8_t b) {
	for (int y = y0; y < y1; y++) {
		uint8_t *p = tp_buf->data + (size_t)y * tp_buf->header.stride + (size_t)x0 * 4;
		for (int x = x0; x < x1; x++, p += 4) p[0] = b, p[1] = g, p[2] = r, p[3] = 255;
	}
}

static void tp_mark(int x, int y, const char *s) {
	lv_obj_t *l = lv_label_create(tp_marks);
	lv_label_set_text(l, s);
	lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(l, lv_color_white(), 0);
	lv_obj_set_style_bg_color(l, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(l, LV_OPA_COVER, 0);
	lv_obj_set_style_pad_hor(l, 6, 0);
	lv_obj_set_style_pad_ver(l, 2, 0);
	lv_obj_update_layout(l);
	lv_obj_set_pos(l, x - lv_obj_get_width(l) / 2, y);
}

static void tp_draw(void) {
	const int W = SPRITE_W, H = SPRITE_H;
	const char *cap = "";
	lv_obj_clean(tp_marks);
	tp_rect(0, 0, W, H, 0, 0, 0);
	switch (tp_page) {
	case 0: // grey in 16 steps, then the darkest 16 (0 to 30) and the lightest (225 to 255), each a step of 2
		for (int i = 0; i < 16; i++) {
			int x0 = i * W / 16, x1 = (i + 1) * W / 16, v = i * 17, d = i * 2, l = 225 + i * 2;
			tp_rect(x0, 0, x1, 200, v, v, v);
			tp_rect(x0, 200, x1, 340, d, d, d);
			tp_rect(x0, 340, x1, H, l, l, l);
		}
		cap = STR_TEST_STEPS;
		break;
	case 1: // grey, red, green and blue, 0 to 255 across
		for (int x = 0; x < W; x++) {
			int v = x * 255 / (W - 1);
			tp_rect(x, 0, x + 1, H / 4, v, v, v);
			tp_rect(x, H / 4, x + 1, H / 2, v, 0, 0);
			tp_rect(x, H / 2, x + 1, 3 * H / 4, 0, v, 0);
			tp_rect(x, 3 * H / 4, x + 1, H, 0, 0, v);
		}
		cap = STR_TEST_RAMPS;
		break;
	case 2: { // lines, black and white, averaging half the light; squares of the grey that gives half at each gamma
		for (int y = 0; y < H; y++) tp_rect(0, y, W, y + 1, y & 1 ? 255 : 0, y & 1 ? 255 : 0, y & 1 ? 255 : 0);
		static const double g[] = { 1.8, 2.0, 2.2, 2.4, 2.6 };
		for (int i = 0; i < 5; i++) {
			int v = (int)lround(255 * pow(0.5, 1 / g[i])), x0 = 40 + i * 152;
			tp_rect(x0, 130, x0 + 112, 242, v, v, v);
			char s[8];
			snprintf(s, sizeof s, "%.1f", g[i]);
			tp_mark(x0 + 56, 252, s);
		}
		cap = STR_TEST_GAMMA;
		break;
	}
	default: // white
		tp_rect(0, 0, W, H, 255, 255, 255);
		cap = STR_TEST_WHITE;
	}
	lv_image_cache_drop(tp_buf);
	lv_obj_invalidate(tp_img);
	// the caption, then out of the way
	// the colour's sliders over the gamma and white pages, the caption then at the top
	bool sliders = tp_page >= 2;
	if (sliders) lv_obj_remove_flag(tp_panel, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(tp_panel, LV_OBJ_FLAG_HIDDEN);
	lv_obj_align(tp_cap, sliders ? LV_ALIGN_TOP_MID : LV_ALIGN_BOTTOM_MID, 0, sliders ? 24 : -24);
	lv_label_set_text(tp_cap, cap);
	lv_anim_delete(tp_cap, NULL);
	lv_obj_set_style_opa(tp_cap, LV_OPA_COVER, 0);
	lv_obj_fade_out(tp_cap, 400, 4000);
}

static bool tp_up(void) { return tp != NULL; }

static void tp_close(void) {
	if (!tp) return;
	lv_anim_delete(tp_cap, NULL);
	lv_obj_delete(tp);
	tp = NULL;
	colour_sl[1][0] = colour_sl[1][1] = NULL;
	lv_image_cache_drop(tp_buf);
	lv_draw_buf_destroy(tp_buf);
	tp_buf = NULL;
}

static void tp_tapped(lv_event_t *e) {
	if (++tp_page >= TP_PAGES) tp_close();
	else tp_draw();
}

static void tp_open(lv_event_t *e) {
	if (tp) return;
	tp_buf = lv_draw_buf_create(SPRITE_W, SPRITE_H, LV_COLOR_FORMAT_XRGB8888, 0);
	if (!tp_buf) return;
	tp = lv_obj_create(lv_layer_top());
	lv_obj_remove_style_all(tp);
	lv_obj_set_size(tp, SPRITE_W, SPRITE_H);
	lv_obj_add_flag(tp, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(tp, tp_tapped, LV_EVENT_CLICKED, NULL);
	tp_img = lv_image_create(tp);
	lv_image_set_src(tp_img, tp_buf);
	lv_obj_remove_flag(tp_img, LV_OBJ_FLAG_CLICKABLE);
	tp_marks = lv_obj_create(tp);
	lv_obj_remove_style_all(tp_marks);
	lv_obj_set_size(tp_marks, SPRITE_W, SPRITE_H);
	lv_obj_remove_flag(tp_marks, LV_OBJ_FLAG_CLICKABLE);
	tp_cap = lv_label_create(tp);
	lv_obj_set_width(tp_cap, SPRITE_W - 120);
	lv_label_set_long_mode(tp_cap, LV_LABEL_LONG_WRAP);
	lv_obj_set_style_text_align(tp_cap, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_text_font(tp_cap, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(tp_cap, lv_color_white(), 0);
	lv_obj_set_style_bg_color(tp_cap, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(tp_cap, LV_OPA_80, 0);
	lv_obj_set_style_radius(tp_cap, 8, 0);
	lv_obj_set_style_pad_all(tp_cap, 10, 0);
	tp_panel = lv_obj_create(tp);
	lv_obj_remove_style_all(tp_panel);
	lv_obj_set_size(tp_panel, SPRITE_W - 80, LV_SIZE_CONTENT);
	lv_obj_set_style_bg_color(tp_panel, lv_color_hex(C_BG), 0);
	lv_obj_set_style_bg_opa(tp_panel, LV_OPA_90, 0);
	lv_obj_set_style_radius(tp_panel, 12, 0);
	lv_obj_set_style_pad_hor(tp_panel, 20, 0);
	lv_obj_set_style_pad_ver(tp_panel, 8, 0);
	lv_obj_set_flex_flow(tp_panel, LV_FLEX_FLOW_COLUMN);
	lv_obj_add_flag(tp_panel, LV_OBJ_FLAG_CLICKABLE); // (a touch on it isn't a tap for the next page)
	lv_obj_remove_flag(tp_panel, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_align(tp_panel, LV_ALIGN_BOTTOM_MID, 0, -16);
	colour_row(tp_panel, 1, 0);
	colour_row(tp_panel, 1, 1);
	tp_page = 0;
	tp_draw();
}

static void cal_start(lv_event_t *e) {
	if (!cal) {
		sprite_get_calibration(cal_prev);
		cal = lv_obj_create(lv_layer_top());
		lv_obj_remove_style_all(cal);
		lv_obj_set_size(cal, SPRITE_W, SPRITE_H);
		lv_obj_set_style_bg_color(cal, lv_color_black(), 0);
		lv_obj_set_style_bg_opa(cal, LV_OPA_COVER, 0);
		lv_obj_add_flag(cal, LV_OBJ_FLAG_CLICKABLE); // nothing underneath reacts meanwhile
	} else {
		sprite_set_calibration(cal_prev);
	}
	cal_i = 0;
	cal_n = 0;
	cal_sx = cal_sy = 0;
	cal_show_cross();
	// The button fires on release, so the finger is already up: collect from the next touch.
	cal_collecting = true;
	sprite_calibrating(true);
}

static void cal_reset(lv_event_t *e) {
	const double identity[6] = { 1, 0, 0, 0, 1, 0 };
	sprite_set_calibration(identity);
	settings_set("calibration", "");
	show_toast(STR_DISPLAY_CALIBRATE_WAS_RESET, 3000);
}

static void clock24_changed(lv_event_t *e) {
	clock_24 = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
	settings_set("clock", clock_24 ? "24h" : "12h");
	upd_hour_set(upd_hour); // the update time, written the same way
	clock_settings_changed();
}

static void seconds_changed(lv_event_t *e) {
	clock_secs = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
	settings_set("seconds", clock_secs ? "yes" : "no");
	clock_settings_changed();
}

// A row of Settings: text on the left, a switch on the right.
static lv_obj_t *switch_row(lv_obj_t *parent, const char *text, bool on, lv_event_cb_t cb) {
	lv_obj_t *row = lv_obj_create(parent);
	lv_obj_remove_style_all(row);
	lv_obj_set_size(row, LV_PCT(100), ROW_H);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *l = lv_label_create(row);
	lv_label_set_text(l, text);
	lv_obj_set_style_text_color(l, lv_color_hex(C_TEXT), 0);
	lv_obj_t *sw = lv_switch_create(row);
	lv_obj_set_size(sw, 72, 38);
	if (on) lv_obj_add_state(sw, LV_STATE_CHECKED);
	lv_obj_add_event_cb(sw, cb, LV_EVENT_VALUE_CHANGED, NULL);
	return row;
}

// A list screen (Settings, Wi-Fi): below the bar, the content inset like every screen, a
// column of headings and rows that sprite scrolls (see drag_input).
static lv_obj_t *list_page(lv_obj_t *scr) {
	lv_obj_t *p = lv_obj_create(scr);
	lv_obj_remove_style_all(p);
	lv_obj_set_size(p, SPRITE_W, SPRITE_H - BAR_H);
	lv_obj_set_pos(p, 0, BAR_H);
	lv_obj_set_flex_flow(p, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_hor(p, CONTENT_X, 0);
	lv_obj_set_style_pad_top(p, BACK_TOP, 0); // (its first row: the back button's)
	lv_obj_set_style_pad_bottom(p, PILL_ROOM, 0); // scrolled to its end, clear of the home pill
	lv_obj_set_style_pad_row(p, ROW_GAP, 0);
	lv_obj_set_scroll_dir(p, LV_DIR_VER);
	lv_obj_set_scrollbar_mode(p, LV_SCROLLBAR_MODE_OFF);
	lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
	return p;
}

/* ---- Wi-Fi: its section in Settings, the networks in reach, joining and forgetting. The
   helper does the work (wifi.c); the network to join is kept in settings/wifi.txt. ---- */

#define WIFI_JOIN_WAIT_MS 45000    // how long joining may take before we say it hasn't worked
#define WIFI_TROUBLE_AFTER_MS 6000 // ignore "trouble" this soon: it may be the old network's
#define WIFI_RESCAN_MS 30000       // a list older than this is looked for again on opening
#define AP_START_WAIT_MS 15000     // sharing turned on here: "Starting" this long before "Not sharing"

enum entry_mode { ENTRY_PASSWORD, ENTRY_OPEN_PASSWORD, ENTRY_NAME, ENTRY_SSH, ENTRY_DEVNAME, ENTRY_PLAYER, ENTRY_SHARE, ENTRY_SHARE_USER, ENTRY_SHARE_PASSWORD, ENTRY_OPTION, ENTRY_AP_NAME, ENTRY_AP_PASSWORD };
static void open_entry(enum entry_mode mode, const char *ssid);

static lv_obj_t *wifi_detail_label, *wifi_forget_btn;     // in Settings (and wifi_status_label)
static lv_obj_t *wifi_choose_btn, *wifi_ap_btn, *wifi_ap_stop_btn; // ... and sharing the wired network
static char ap_typed[WIFI_SSID_MAX + 1];                  // the name typed for it, while its password is
static uint32_t ap_asked_at;                              // when it was turned on or off here (0: never)
static int ap_want = -1;                                  // ... and which (1 on, 0 off), until the helper says so too
static lv_obj_t *wifi_list, *wifi_note, *wifi_rescan;     // the Wi-Fi screen
static struct wifi_net wifi_nets[WIFI_NETS_MAX];          // what the last scan found
static int wifi_n;
static uint32_t wifi_scanned_at;
static bool wifi_asking, wifi_ever_scanned;
static char wifi_listed[3][WIFI_SSID_MAX * 4 + 2];        // the state the list was drawn for
static char wifi_target[WIFI_SSID_MAX + 1];               // the network being joined, or asked about
static lv_timer_t *wifi_watch;                            // while joining: the status, every 1.5 s
static uint32_t wifi_watch_start;

static void wifi_build_list(void);

static void set_text(lv_obj_t *l, const char *t) {
	if (strcmp(lv_label_get_text(l), t)) lv_label_set_text(l, t);
}

static void wifi_show_status(void) {
	if (!wifi_status_label) return;
	const struct wifi_status *s = &wifi_now;
	char t[400]; // (room for any name the helper sends, as the compiler counts it)
	const char *st = s->state;
	bool trying = st[0] && strcmp(st, "INACTIVE") && strcmp(st, "DISCONNECTED") && strcmp(st, "INTERFACE_DISABLED");
	// Sharing the wired network instead (a card that can, and no Wi-Fi network set up, which
	// would come first): how that's going, and the button that stops it
	// (the setting, not hostapd: it carries on for a few seconds after sharing's turned off)
	bool sharing = s->ap[0] && !s->saved[0] && s->ap_share;
	show_if(wifi_choose_btn, !sharing);
	show_if(wifi_ap_btn, s->ap[0] && !s->saved[0] && !sharing);
	show_if(wifi_ap_stop_btn, sharing);
	if (sharing) {
		const char *a = s->ap;
		bool waited = !ap_asked_at || lv_tick_elaps(ap_asked_at) > AP_START_WAIT_MS;
		char d[40] = "";
		if (!strcmp(a, "on")) {
			snprintf(t, sizeof t, STR_WIFI_AP_SHARING_AS, s->ap_name);
			if (s->ap_clients == 1) snprintf(d, sizeof d, STR_WIFI_AP_ONE_DEVICE);
			else if (s->ap_clients > 1) snprintf(d, sizeof d, STR_WIFI_AP_DEVICES, s->ap_clients);
		} else if (!strcmp(a, "nocable")) snprintf(t, sizeof t, STR_WIFI_AP_NO_CABLE);
		else if (!strcmp(a, "nocard")) snprintf(t, sizeof t, STR_WIFI_AP_NO_CARD);
		else if (!strcmp(a, "failed")) snprintf(t, sizeof t, STR_WIFI_AP_COULDNT, s->ap_name);
		else if (!strcmp(a, "off") && waited) snprintf(t, sizeof t, STR_WIFI_AP_NOT_SHARING); // (the settings say why)
		else snprintf(t, sizeof t, STR_WIFI_AP_STARTING, s->ap_name);
		set_text(wifi_status_label, t);
		set_text(wifi_detail_label, d);
		lv_obj_add_flag(wifi_forget_btn, LV_OBJ_FLAG_HIDDEN);
		return;
	}
	if (s->connected) snprintf(t, sizeof t, STR_WIFI_CONNECTED_TO, s->ssid);
	else if (s->saved[0] && s->trouble) snprintf(t, sizeof t, STR_WIFI_CANT_CONNECT_TO, s->saved);
	else if (s->saved[0] && (trying || wifi_watch)) snprintf(t, sizeof t, STR_WIFI_CONNECTING_TO, s->saved);
	else if (s->saved[0]) snprintf(t, sizeof t, STR_WIFI_NOT_CONNECTED_TO, s->saved);
	else snprintf(t, sizeof t, STR_WIFI_NOT_CONNECTED);
	set_text(wifi_status_label, t);
	set_text(wifi_detail_label, s->connected ? s->address : "");
	if (s->saved[0]) lv_obj_remove_flag(wifi_forget_btn, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(wifi_forget_btn, LV_OBJ_FLAG_HIDDEN);
}

static void wifi_try_again(lv_event_t *e) {
	dialog_close();
	open_entry(ENTRY_PASSWORD, wifi_target);
}

// A network joined from the reinstall's Wi-Fi screens that didn't connect: the password again, in the
// reinstall's Wi-Fi screens, or back to its dialog; never Settings or Forget (the rest of the
// interface stays out of reach)
static void rec_wifi_again(lv_event_t *e) {
	dialog_close();
	rec_wifi = true;
	if (wifi_back_label) lv_label_set_text(wifi_back_label, STR_BACK_REINSTALL);
	open_entry(ENTRY_PASSWORD, wifi_target);
}
static void rec_wifi_close(lv_event_t *e) {
	dialog_close();
	lv_async_call(rec_wifi_end_async, NULL);
}

static void wifi_forget_now(lv_event_t *e);

static void wifi_watch_stop(void) {
	if (wifi_watch) lv_timer_delete(wifi_watch);
	wifi_watch = NULL;
}

// While joining: done when we're connected to it, or wpa_supplicant gives up, or it's too long.
static void wifi_watch_check(void) {
	if (!wifi_watch) return;
	uint32_t ms = lv_tick_elaps(wifi_watch_start);
	if (wifi_now.connected && !strcmp(wifi_now.ssid, wifi_target)) {
		wifi_watch_stop();
		rec_joining = false;
		char t[80];
		snprintf(t, sizeof t, STR_WIFI_CONNECTED_TO, wifi_target);
		show_toast(t, 3000);
	} else if ((wifi_now.trouble && ms > WIFI_TROUBLE_AFTER_MS) || ms > WIFI_JOIN_WAIT_MS) {
		wifi_watch_stop();
		char t[80];
		snprintf(t, sizeof t, STR_WIFI_COULDNT_CONNECT, wifi_target);
		lv_obj_t *card = dialog_open(NULL, t, STR_WIFI_COULDNT_CONNECT_NOTE, false);
		if (rec_joining) {
			rec_joining = false;
			dialog_button(card, STR_COMMON_TRY_AGAIN, BUTTON_MAIN, rec_wifi_again, NULL);
			dialog_button(card, STR_BACK_REINSTALL, BUTTON_OTHER, rec_wifi_close, NULL);
			return;
		}
		dialog_button(card, STR_COMMON_TRY_AGAIN, BUTTON_MAIN, wifi_try_again, NULL);
		dialog_button(card, STR_WIFI_FORGET, BUTTON_DANGER, wifi_forget_now, NULL);
		dialog_button(card, STR_COMMON_CLOSE, BUTTON_OTHER, dialog_cancel, NULL);
	}
	wifi_show_status();
}

static void wifi_status_got(const struct wifi_status *s, const char *error, void *data) {
	wifi_asking = false;
	if (error) return; // no card, or no helper: leave what's shown
	wifi_now = *s;
	// Sharing just turned on or off here: an answer from before the helper wrote it says otherwise
	// for a moment, so what was asked for stands until the helper agrees (or long enough has gone)
	if (ap_want >= 0 && wifi_now.ap[0]) {
		if (wifi_now.ap_share == (ap_want == 1) || lv_tick_elaps(ap_asked_at) > AP_START_WAIT_MS) ap_want = -1;
		else {
			wifi_now.ap_share = ap_want == 1;
			snprintf(wifi_now.ap, sizeof wifi_now.ap, "%s", ap_want ? "starting" : "off");
			if (ap_want == 1) { // (as typed: last time's name may be in the answer, or none)
				snprintf(wifi_now.ap_name, sizeof wifi_now.ap_name, "%s", ap_typed);
				wifi_now.ap_clients = 0;
			}
		}
	}
	// (a start that isn't happening, as the helper says now it's settled: the bar as it is)
	if (ap_bar == AP_BAR_STARTING && ap_want < 0 && !wifi_now.ap_share) ap_bar_set(AP_BAR_AS_IS);
	wifi_show_status();
	if (showing(page_wifi)) wifi_build_list();
	wifi_watch_check();
}

static void wifi_refresh(void) {
	if (wifi_asking) return; // one question at a time
	wifi_asking = true;
	wifi_status(wifi_status_got, NULL);
}

static void wifi_watch_tick(lv_timer_t *t) { wifi_refresh(); }

static void wifi_joined(const char *error, void *data) {
	if (!error) return; // written: the watch follows it
	wifi_watch_stop();
	char t[80];
	snprintf(t, sizeof t, STR_WIFI_COULDNT_JOIN, wifi_target);
	lv_obj_t *card = dialog_open(NULL, t, reason_text(error), true);
	if (rec_joining) {
		rec_joining = false;
		dialog_button(card, STR_BACK_REINSTALL, BUTTON_OTHER, rec_wifi_close, NULL);
		return;
	}
	dialog_button(card, STR_COMMON_CLOSE, BUTTON_OTHER, dialog_cancel, NULL);
	wifi_refresh();
}

// Join a network: save it (the helper writes wifi.txt and has it applied), then back to
// Settings, whose Wi-Fi section follows it, and say how it went.
static void wifi_join_now(const char *ssid, const char *password) {
	snprintf(wifi_target, sizeof wifi_target, "%s", ssid);
	wifi_join(ssid, password, wifi_joined, NULL);
	snprintf(wifi_now.saved, sizeof wifi_now.saved, "%s", ssid); // until the helper says
	wifi_now.connected = wifi_now.trouble = false;
	wifi_watch_stop();
	wifi_watch = lv_timer_create(wifi_watch_tick, 1500, NULL);
	wifi_watch_start = lv_tick_get();
	if (rec_wifi) {
		// from the reinstall: straight back to it (never Settings), which carries on once we're online
		rec_joining = true;
		rec_wifi_end();
		return;
	}
	show_page(page_settings);
	settings_show_tab(TAB_NETWORK); // where Wi-Fi is
	refresh_settings(NULL);
	wifi_show_status();
}

static void wifi_forgot(const char *error, void *data) {
	if (error) {
		lv_obj_t *card = dialog_open(NULL, STR_WIFI_COULDNT_FORGET, reason_text(error), true);
		dialog_button(card, STR_COMMON_CLOSE, BUTTON_OTHER, dialog_cancel, NULL);
	}
	wifi_refresh();
}

static void wifi_forget_now(lv_event_t *e) {
	dialog_close();
	wifi_watch_stop();
	wifi_forget(wifi_forgot, NULL);
	char t[sizeof wifi_now.saved + 16];
	snprintf(t, sizeof t, STR_WIFI_FORGOT, wifi_now.saved[0] ? wifi_now.saved : wifi_target);
	show_toast(t, 3000);
	wifi_now.saved[0] = 0;
	wifi_now.connected = wifi_now.trouble = false;
	wifi_show_status();
	if (showing(page_wifi)) wifi_build_list();
}

static void wifi_forget_ask(lv_event_t *e) {
	char t[sizeof wifi_now.saved + 16];
	snprintf(t, sizeof t, STR_WIFI_FORGET_ASK, wifi_now.saved);
	lv_obj_t *card = dialog_open(NULL, t, STR_WIFI_FORGET_ASK_NOTE, true);
	dialog_button(card, STR_WIFI_FORGET, BUTTON_DANGER, wifi_forget_now, NULL);
	dialog_button(card, STR_COMMON_CANCEL, BUTTON_OTHER, dialog_cancel, NULL);
}

/* ---- sharing the wired network over Wi-Fi (openframe-scripts' accesspoint) ---- */

static void ap_set_done(const char *error, void *data) {
	if (error) {
		lv_obj_t *card = dialog_open(NULL, STR_WIFI_AP_COULDNT_SHARE, reason_text(error), true);
		dialog_button(card, STR_COMMON_CLOSE, BUTTON_OTHER, dialog_cancel, NULL);
		wifi_now.ap_share = false;
		snprintf(wifi_now.ap, sizeof wifi_now.ap, "off");
		ap_asked_at = 0;
		ap_want = -1;
		ap_bar_set(AP_BAR_AS_IS);
		wifi_show_status(); // (and if the helper can't be asked either, it stays so)
	}
	wifi_refresh();
}

// Share it: the helper writes accesspoint.txt and has it applied; Settings follows how it goes
static void ap_set_now(const char *name, const char *password) {
	wifi_ap_set(name, password, ap_set_done, NULL);
	wifi_now.ap_share = true; // until the helper says
	snprintf(wifi_now.ap, sizeof wifi_now.ap, "starting");
	snprintf(wifi_now.ap_name, sizeof wifi_now.ap_name, "%s", name);
	wifi_now.ap_clients = 0;
	ap_asked_at = lv_tick_get() | 1;
	ap_want = 1;
	ap_bar_set(AP_BAR_STARTING);
	show_page(page_settings);
	settings_show_tab(TAB_NETWORK);
	refresh_settings(NULL);
	wifi_show_status();
}

static void wifi_ap_clicked(lv_event_t *e) {
	char name[260], host[72];
	if (wifi_now.ap_name[0]) snprintf(name, sizeof name, "%s", wifi_now.ap_name); // last time's
	else sysinfo_name(name, sizeof name, host, sizeof host);                       // the OpenFrame's own
	// (as long as the field takes, not part way through a character of a name written by hand)
	if (strlen(name) > WIFI_SSID_MAX) {
		size_t cut = WIFI_SSID_MAX;
		while (cut > 0 && (name[cut] & 0xC0) == 0x80) cut--;
		name[cut] = 0;
	}
	open_entry(ENTRY_AP_NAME, name);
}

static char ap_before_stop[sizeof wifi_now.ap]; // how sharing was going as Stop sharing was tapped

static void ap_off_done(const char *error, void *data) {
	if (error) {
		lv_obj_t *card = dialog_open(NULL, STR_WIFI_AP_COULDNT_STOP, reason_text(error), true);
		dialog_button(card, STR_COMMON_CLOSE, BUTTON_OTHER, dialog_cancel, NULL);
		// still sharing, as before
		wifi_now.ap_share = true;
		snprintf(wifi_now.ap, sizeof wifi_now.ap, "%s", ap_before_stop);
		ap_asked_at = 0;
		ap_want = -1;
		ap_bar_set(AP_BAR_AS_IS);
		wifi_show_status();
	} else show_toast(STR_WIFI_AP_STOPPED, 3000);
	wifi_refresh();
}

static void wifi_ap_stop_now(lv_event_t *e) {
	dialog_close();
	snprintf(ap_before_stop, sizeof ap_before_stop, "%s", wifi_now.ap);
	wifi_ap_off(ap_off_done, NULL);
	wifi_now.ap_share = false; // until the helper says
	snprintf(wifi_now.ap, sizeof wifi_now.ap, "off");
	ap_asked_at = lv_tick_get() | 1;
	ap_want = 0;
	ap_bar_set(AP_BAR_STOPPING);
	wifi_show_status();
}

static void wifi_ap_stop_ask(lv_event_t *e) {
	lv_obj_t *card = dialog_open(NULL, STR_WIFI_AP_STOP_ASK, STR_WIFI_AP_STOP_ASK_NOTE, true);
	dialog_button(card, STR_WIFI_AP_STOP, BUTTON_DANGER, wifi_ap_stop_now, NULL);
	dialog_button(card, STR_COMMON_CANCEL, BUTTON_OTHER, dialog_cancel, NULL);
}

static void wifi_scan_got(const struct wifi_net *nets, int n, const char *error, void *data) {
	wifi_scanning = false;
	wifi_ever_scanned = true;
	wifi_scanned_at = lv_tick_get();
	lv_obj_remove_state(wifi_rescan, LV_STATE_DISABLED);
	wifi_n = error ? 0 : n;
	memcpy(wifi_nets, nets, wifi_n * sizeof nets[0]);
	if (error) {
		char t[160];
		snprintf(t, sizeof t, STR_WIFI_COULDNT_LOOK, helper_reason(error));
		lv_label_set_text(wifi_note, t);
	}
	wifi_listed[0][0] = 1; // whatever was drawn, draw it again
	wifi_build_list();
}

static void wifi_start_scan(void) {
	if (wifi_scanning) return;
	wifi_scanning = true;
	lv_obj_add_state(wifi_rescan, LV_STATE_DISABLED);
	lv_label_set_text(wifi_note, STR_WIFI_LOOKING);
	lv_obj_remove_flag(wifi_note, LV_OBJ_FLAG_HIDDEN);
	wifi_scan(wifi_scan_got, NULL);
}

static void wifi_rescan_clicked(lv_event_t *e) { wifi_start_scan(); }

static void wifi_open_join(lv_event_t *e) {
	dialog_close();
	wifi_join_now(wifi_target, "");
}

static void wifi_change_password(lv_event_t *e) {
	dialog_close();
	open_entry(ENTRY_PASSWORD, wifi_target);
}

static void wifi_row_clicked(lv_event_t *e) {
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	if (i < 0) { open_entry(ENTRY_NAME, ""); return; } // a network that doesn't say its name
	const struct wifi_net *w = &wifi_nets[i];
	snprintf(wifi_target, sizeof wifi_target, "%s", w->ssid);
	bool joined = wifi_now.connected && !strcmp(w->ssid, wifi_now.ssid);
	if (joined || !strcmp(w->ssid, wifi_now.saved)) { // the one we have: change or forget it
		char body[120];
		if (joined) snprintf(body, sizeof body, STR_WIFI_CONNECTED_ADDRESS, wifi_now.address);
		else snprintf(body, sizeof body, STR_WIFI_SAVED_NOTE);
		lv_obj_t *card = dialog_open(NULL, w->ssid, body, true);
		if (w->secured) dialog_button(card, STR_WIFI_CHANGE_PASSWORD, BUTTON_MAIN, wifi_change_password, NULL);
		dialog_button(card, STR_WIFI_FORGET, BUTTON_DANGER, wifi_forget_now, NULL);
		dialog_button(card, STR_COMMON_CANCEL, BUTTON_OTHER, dialog_cancel, NULL);
	} else if (!w->supported) {
		char t[80];
		snprintf(t, sizeof t, STR_WIFI_CANT_JOIN, w->ssid);
		lv_obj_t *card = dialog_open(NULL, t, STR_WIFI_CANT_JOIN_NOTE, true);
		dialog_button(card, STR_COMMON_CLOSE, BUTTON_OTHER, dialog_cancel, NULL);
	} else if (w->secured) {
		open_entry(ENTRY_PASSWORD, w->ssid);
	} else {
		char t[80];
		snprintf(t, sizeof t, STR_WIFI_JOIN_OPEN, w->ssid);
		lv_obj_t *card = dialog_open(NULL, t, STR_WIFI_JOIN_OPEN_NOTE, true);
		dialog_button(card, STR_WIFI_JOIN, BUTTON_MAIN, wifi_open_join, NULL);
		dialog_button(card, STR_COMMON_CANCEL, BUTTON_OTHER, dialog_cancel, NULL);
	}
}

// One row of the list: the whole row takes the touch, and lightens while pressed.
static void wifi_row(int index, const lv_image_dsc_t *icon, const char *symbol, const char *name,
		     bool lock, const char *note, uint32_t note_color, bool dim) {
	lv_obj_t *r = lv_obj_create(wifi_list);
	lv_obj_remove_style_all(r);
	lv_obj_set_size(r, LV_PCT(100), ROW_H);
	lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_hor(r, LIST_ROW_PAD, 0);
	lv_obj_set_style_pad_column(r, 14, 0);
	lv_obj_set_style_bg_color(r, lv_color_white(), LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(r, LV_OPA_20, LV_STATE_PRESSED);
	lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_event_cb(r, wifi_row_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)index);
	rounded(r);
	lv_color_t text = lv_color_hex(dim ? C_DIM : C_TEXT);
	if (icon) {
		lv_obj_t *im = lv_image_create(r);
		lv_image_set_src(im, icon);
		lv_obj_set_style_image_recolor(im, text, 0);
		lv_obj_set_style_image_recolor_opa(im, LV_OPA_COVER, 0);
	} else {
		lv_obj_t *l = lv_label_create(r);
		lv_label_set_text(l, symbol);
		lv_obj_set_width(l, NET_ICON);
		lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_set_style_text_color(l, text, 0);
	}
	lv_obj_t *l = lv_label_create(r);
	lv_label_set_text(l, name);
	lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
	lv_obj_set_flex_grow(l, 1);
	lv_obj_set_style_text_color(l, text, 0);
	if (note) {
		lv_obj_t *nl = lv_label_create(r);
		lv_label_set_text(nl, note);
		lv_obj_set_style_text_font(nl, &lv_font_montserrat_16, 0);
		lv_obj_set_style_text_color(nl, lv_color_hex(note_color), 0);
	}
	if (lock) {
		lv_obj_t *im = lv_image_create(r);
		lv_image_set_src(im, &lock_img);
		lv_obj_set_style_image_recolor(im, lv_color_hex(C_DIM), 0);
		lv_obj_set_style_image_recolor_opa(im, LV_OPA_COVER, 0);
	} else {
		lv_obj_t *sp = lv_obj_create(r); // keeps the notes in line with or without a lock
		lv_obj_remove_style_all(sp);
		lv_obj_set_size(sp, NET_ICON, 1);
	}
}

// The list again, if what it shows has changed: the networks, and which is joined or saved.
static void wifi_build_list(void) {
	char now[3][WIFI_SSID_MAX * 4 + 2] = { { 0 } }; // (compared whole with memcmp: no stray bytes)
	snprintf(now[0], sizeof now[0], "%u", (unsigned)wifi_scanned_at);
	snprintf(now[1], sizeof now[1], "%d%s", wifi_now.connected, wifi_now.ssid);
	snprintf(now[2], sizeof now[2], "%s", wifi_now.saved);
	if (!memcmp(now, wifi_listed, sizeof now)) return;
	memcpy(wifi_listed, now, sizeof now);
	lv_obj_clean(wifi_list);
	if (!wifi_ever_scanned) return;
	if (!wifi_scanning) {
		if (wifi_n) lv_obj_add_flag(wifi_note, LV_OBJ_FLAG_HIDDEN);
		else if (!strcmp(lv_label_get_text(wifi_note), STR_WIFI_LOOKING)) lv_label_set_text(wifi_note, STR_WIFI_NONE_FOUND);
	}
	for (int i = 0; i < wifi_n; i++) {
		const struct wifi_net *w = &wifi_nets[i];
		bool joined = wifi_now.connected && !strcmp(w->ssid, wifi_now.ssid);
		bool saved = !joined && !strcmp(w->ssid, wifi_now.saved);
		const char *note = joined ? STR_WIFI_ROW_CONNECTED : saved ? STR_WIFI_ROW_SAVED : !w->supported ? STR_WIFI_ROW_UNSUPPORTED : NULL;
		wifi_row(i, &wifi_img[wifi_level(w->dbm)], NULL, w->ssid, w->secured, note,
			 joined ? C_ACCENT : C_DIM, !w->supported);
	}
	wifi_row(-1, NULL, LV_SYMBOL_PLUS, STR_WIFI_OTHER, false, NULL, 0, false);
}

static void wifi_choose_clicked(lv_event_t *e) {
	show_page(page_wifi);
	lv_obj_scroll_to_y(page_wifi, 0, LV_ANIM_OFF);
	wifi_refresh();
	if (!wifi_ever_scanned || lv_tick_elaps(wifi_scanned_at) > WIFI_RESCAN_MS) wifi_start_scan();
}

static void wifi_back_clicked(lv_event_t *e) {
	if (rec_wifi) { rec_wifi_end(); return; }
	show_page(page_settings);
	refresh_settings(NULL);
}

static void build_wifi(lv_obj_t *scr) {
	page_wifi = list_page(scr);
	lv_obj_t *br = button_row(page_wifi);
	lv_obj_set_style_translate_x(br, BACK_X - CONTENT_X, 0); // the back button's place (BACK_X)
	wifi_back_label = lv_obj_get_child(back_button(br, STR_BACK_SETTINGS, wifi_back_clicked, NULL), 0);
	wifi_rescan = button(br, LV_SYMBOL_REFRESH "  " STR_WIFI_LOOK_AGAIN, BUTTON_OTHER, wifi_rescan_clicked, NULL);
	section(page_wifi, STR_WIFI_HEAD_NETWORKS);
	wifi_note = lv_label_create(page_wifi);
	lv_obj_set_style_text_color(wifi_note, lv_color_hex(C_DIM), 0);
	lv_label_set_text(wifi_note, "");
	wifi_list = lv_obj_create(page_wifi);
	lv_obj_remove_style_all(wifi_list);
	lv_obj_set_size(wifi_list, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(wifi_list, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(wifi_list, LIST_ROW_GAP, 0);
	lv_obj_remove_flag(wifi_list, LV_OBJ_FLAG_SCROLLABLE);
}

/* ---- typing: a screen with one field and sprite's own keyboard under it ----

   The keyboard fills the bottom of the screen: five rows of 44 px keys, 5 px apart (as an
   app's under the status bar, near enough), with room under them for the home pill. Digits are always on the top row; one layer has the letters, one
   every other printable ASCII character. Shift is for one letter, or tapped again, for all
   of them until it's tapped once more. A key acts as it's pressed, and only backspace
   repeats when held. */

#define KB_KEY_H 44
#define KB_GAP 5
#define KB_ROWS 5
#define KB_FOOT PILL_ROOM // under the keys, the home pill's
#define KB_H (KB_ROWS * KB_KEY_H + KB_ROWS * KB_GAP + KB_FOOT)
#define KB_SHIFT_KEY 31            // the index of shift in the letter layers (see kb_lower)

static const char *kb_lower[] = {
	"1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
	"q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "\n",
	" ", "a", "s", "d", "f", "g", "h", "j", "k", "l", " ", "\n",
	LV_SYMBOL_UP, "z", "x", "c", "v", "b", "n", "m", LV_SYMBOL_BACKSPACE, "\n",
	"#+=", ",", " ", ".", "-", "" };
static const char *kb_upper[] = {
	"1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
	"Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "\n",
	" ", "A", "S", "D", "F", "G", "H", "J", "K", "L", " ", "\n",
	LV_SYMBOL_UP, "Z", "X", "C", "V", "B", "N", "M", LV_SYMBOL_BACKSPACE, "\n",
	"#+=", ",", " ", ".", "-", "" };
static const char *kb_symbols[] = {
	"1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
	"!", "@", "#", "$", "%", "^", "&", "*", "(", ")", "\n",
	"-", "_", "=", "+", "[", "]", "{", "}", "\\", "|", "\n",
	"`", "~", ";", ":", "'", "\"", "<", ">", LV_SYMBOL_BACKSPACE, "\n",
	"abc", "?", " ", "/", ".", ",", "" };

// Widths in half keys. NR: no repeat (everything but backspace); HID: a half-key indent.
#define NR LV_BUTTONMATRIX_CTRL_NO_REPEAT
#define HID (LV_BUTTONMATRIX_CTRL_HIDDEN | NR | 1)
static const lv_buttonmatrix_ctrl_t kb_letters_ctrl[] = {
	NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2,
	NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2,
	HID, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, HID,
	NR | 3, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, 3,
	NR | 4, NR | 2, NR | 10, NR | 2, NR | 2 };
static const lv_buttonmatrix_ctrl_t kb_symbols_ctrl[] = {
	NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2,
	NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2,
	NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2,
	NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, NR | 2, 4,
	NR | 4, NR | 2, NR | 8, NR | 2, NR | 2, NR | 2 };
#undef NR
#undef HID

static lv_obj_t *kb, *entry_ta, *entry_title, *entry_hint, *entry_go, *entry_eye, *entry_back_btn;
static enum entry_mode entry_mode;
static char entry_ssid[WIFI_SSID_MAX + 1];
static enum { SHIFT_OFF, SHIFT_ONCE, SHIFT_LOCK } kb_shift;
static bool kb_syms;

static void kb_layout(void) {
	if (kb_syms) {
		lv_buttonmatrix_set_map(kb, kb_symbols);
		lv_buttonmatrix_set_ctrl_map(kb, kb_symbols_ctrl);
	} else {
		lv_buttonmatrix_set_map(kb, kb_shift ? kb_upper : kb_lower);
		lv_buttonmatrix_set_ctrl_map(kb, kb_letters_ctrl);
		if (kb_shift) lv_buttonmatrix_set_button_ctrl(kb, KB_SHIFT_KEY, LV_BUTTONMATRIX_CTRL_CHECKED);
	}
}

static void entry_validate(void) {
	size_t n = strlen(lv_textarea_get_text(entry_ta));
	bool ok = entry_mode == ENTRY_NAME ? n >= 1 && n <= WIFI_SSID_MAX
					  : (n >= 8 && n <= 64) || (entry_mode == ENTRY_OPEN_PASSWORD && n == 0);
	if (entry_mode == ENTRY_SSH) ok = n >= 8 && n <= 64;
	if (entry_mode == ENTRY_DEVNAME || entry_mode == ENTRY_PLAYER) ok = n <= 64; // none: the default, OpenFrame-C3F3
	if (entry_mode == ENTRY_SHARE) { // //server/folder, or \\server\folder
		const char *a = lv_textarea_get_text(entry_ta);
		bool lead = (a[0] == '/' && a[1] == '/') || (a[0] == '\\' && a[1] == '\\');
		const char *sep = lead ? strpbrk(a + 2, "/\\") : NULL;
		ok = lead && n <= 200 && sep && sep > a + 2 && sep[1];
	}
	if (entry_mode == ENTRY_SHARE_USER || entry_mode == ENTRY_SHARE_PASSWORD) ok = n <= 128; // none: a guest share
	if (entry_mode == ENTRY_OPTION) ok = true; // (its length held by the field; none: the option's own default)
	if (entry_mode == ENTRY_AP_NAME) ok = n >= 1 && n <= WIFI_SSID_MAX;
	if (entry_mode == ENTRY_AP_PASSWORD) ok = n >= 8 && n <= 63; // WPA2, never open: the owner's network is on the other side
	if (ok) lv_obj_remove_state(entry_go, LV_STATE_DISABLED);
	else lv_obj_add_state(entry_go, LV_STATE_DISABLED);
}

static void entry_changed(lv_event_t *e) { entry_validate(); }

static void kb_draw_task(lv_event_t *e) {
	lv_draw_task_t *t = lv_event_get_draw_task(e);
	lv_draw_dsc_base_t *base = lv_draw_task_get_draw_dsc(t);
	if (base->part != LV_PART_ITEMS || lv_draw_task_get_type(t) != LV_DRAW_TASK_TYPE_FILL) return;
	if (!lv_obj_has_state(kb, LV_STATE_PRESSED) || base->id1 != lv_buttonmatrix_get_selected_button(kb)) return;
	lv_draw_fill_dsc_t *f = lv_draw_task_get_fill_dsc(t);
	f->color = lv_color_darken(f->color, LV_OPA_30);
}

static void kb_pressed(lv_event_t *e) {
	uint32_t id = lv_buttonmatrix_get_selected_button(kb);
	if (id == LV_BUTTONMATRIX_BUTTON_NONE) return;
	const char *t = lv_buttonmatrix_get_button_text(kb, id);
	if (!strcmp(t, LV_SYMBOL_BACKSPACE)) {
		lv_textarea_delete_char(entry_ta);
	} else if (!strcmp(t, LV_SYMBOL_UP)) {
		kb_shift = kb_shift == SHIFT_OFF ? SHIFT_ONCE : kb_shift == SHIFT_ONCE ? SHIFT_LOCK : SHIFT_OFF;
		kb_layout();
	} else if (!strcmp(t, "#+=") || !strcmp(t, "abc")) {
		kb_syms = !kb_syms;
		kb_shift = SHIFT_OFF;
		kb_layout();
	} else {
		lv_textarea_add_text(entry_ta, t);
		if (kb_shift == SHIFT_ONCE) {
			kb_shift = SHIFT_OFF;
			kb_layout();
		}
	}
	entry_validate();
}

static void entry_clear(void) {
	if (entry_ta) lv_textarea_set_text(entry_ta, "");
}

static bool entry_from_settings(void) { return entry_mode != ENTRY_PASSWORD && entry_mode != ENTRY_OPEN_PASSWORD && entry_mode != ENTRY_NAME; }
static void entry_back(lv_event_t *e) { show_page(entry_from_settings() ? page_settings : page_wifi); }
static void ssh_set_now(const char *password);
static void name_set_now(const char *name);
static void player_set_now(const char *name);
static char share_addr[208], share_user[136];
static void share_add_now(const char *password);
static void svc_opt_save(const char *text);
static void ap_set_now(const char *name, const char *password);
static char entry_opt_label[64], entry_opt_hint[256]; // a service's typed option: its name, and the note under the field
static bool entry_opt_name; // and whether it's a name (40 characters, as a name's shown everywhere), not text (120: a line of a program's own options, say)

static void entry_go_clicked(lv_event_t *e) {
	if (lv_obj_has_state(entry_go, LV_STATE_DISABLED)) return;
	if (entry_mode == ENTRY_NAME) {
		char name[WIFI_SSID_MAX + 1];
		snprintf(name, sizeof name, "%s", lv_textarea_get_text(entry_ta));
		open_entry(ENTRY_OPEN_PASSWORD, name);
		return;
	}
	// a network share: its address, then its user name, then (with one) its password
	if (entry_mode == ENTRY_SHARE) {
		snprintf(share_addr, sizeof share_addr, "%s", lv_textarea_get_text(entry_ta));
		open_entry(ENTRY_SHARE_USER, "");
		return;
	}
	if (entry_mode == ENTRY_SHARE_USER) {
		snprintf(share_user, sizeof share_user, "%s", lv_textarea_get_text(entry_ta));
		if (share_user[0]) open_entry(ENTRY_SHARE_PASSWORD, share_user);
		else share_add_now("");
		return;
	}
	if (entry_mode == ENTRY_SHARE_PASSWORD) { share_add_now(lv_textarea_get_text(entry_ta)); return; }
	// sharing the wired network: the name devices see, then its password
	if (entry_mode == ENTRY_AP_NAME) {
		snprintf(ap_typed, sizeof ap_typed, "%s", lv_textarea_get_text(entry_ta));
		open_entry(ENTRY_AP_PASSWORD, ap_typed);
		return;
	}
	if (entry_mode == ENTRY_AP_PASSWORD) { ap_set_now(ap_typed, lv_textarea_get_text(entry_ta)); return; }
	if (entry_mode == ENTRY_SSH) ssh_set_now(lv_textarea_get_text(entry_ta));
	else if (entry_mode == ENTRY_DEVNAME) name_set_now(lv_textarea_get_text(entry_ta));
	else if (entry_mode == ENTRY_PLAYER) player_set_now(lv_textarea_get_text(entry_ta));
	else if (entry_mode == ENTRY_OPTION) svc_opt_save(lv_textarea_get_text(entry_ta));
	else wifi_join_now(entry_ssid, lv_textarea_get_text(entry_ta)); // leaving the screen clears it
}

static void entry_eye_clicked(lv_event_t *e) {
	bool hidden = lv_textarea_get_password_mode(entry_ta);
	lv_textarea_set_password_mode(entry_ta, !hidden);
	lv_label_set_text(lv_obj_get_child(entry_eye, 0), hidden ? LV_SYMBOL_EYE_CLOSE : LV_SYMBOL_EYE_OPEN);
}

static void open_entry(enum entry_mode mode, const char *ssid) {
	entry_mode = mode;
	snprintf(entry_ssid, sizeof entry_ssid, "%s", ssid);
	char t[80];
	if (mode == ENTRY_NAME) snprintf(t, sizeof t, STR_ENTRY_NETWORK_NAME);
	else if (mode == ENTRY_SSH) snprintf(t, sizeof t, STR_ENTRY_SSH_PASSWORD);
	else if (mode == ENTRY_DEVNAME) snprintf(t, sizeof t, STR_ENTRY_DEVICE_NAME);
	else if (mode == ENTRY_PLAYER) snprintf(t, sizeof t, STR_ENTRY_PLAYER_NAME);
	else if (mode == ENTRY_SHARE) snprintf(t, sizeof t, STR_ENTRY_SHARE);
	else if (mode == ENTRY_SHARE_USER) snprintf(t, sizeof t, STR_ENTRY_SHARE_USER);
	else if (mode == ENTRY_OPTION) snprintf(t, sizeof t, "%s", entry_opt_label);
	else if (mode == ENTRY_AP_NAME) snprintf(t, sizeof t, STR_ENTRY_AP_NAME);
	else snprintf(t, sizeof t, STR_ENTRY_PASSWORD_FOR, ssid);
	lv_label_set_text(entry_title, t);
	lv_label_set_text(entry_hint, mode == ENTRY_NAME ? STR_ENTRY_NETWORK_NAME_HINT
				      : mode == ENTRY_OPEN_PASSWORD ? STR_ENTRY_WIFI_PASSWORD_HINT
				      : mode == ENTRY_SSH ? STR_ENTRY_SSH_PASSWORD_HINT
				      : mode == ENTRY_DEVNAME ? STR_ENTRY_DEVICE_NAME_HINT
				      : mode == ENTRY_PLAYER ? STR_ENTRY_PLAYER_NAME_HINT
				      : mode == ENTRY_SHARE ? STR_ENTRY_SHARE_HINT
				      : mode == ENTRY_SHARE_USER ? STR_ENTRY_SHARE_USER_HINT
				      : mode == ENTRY_SHARE_PASSWORD ? STR_ENTRY_SHARE_PASSWORD_HINT
				      : mode == ENTRY_OPTION ? entry_opt_hint
				      : mode == ENTRY_AP_NAME ? STR_ENTRY_AP_NAME_HINT
				      : mode == ENTRY_AP_PASSWORD ? STR_ENTRY_AP_PASSWORD_HINT
								    : STR_ENTRY_PASSWORD_HINT);
	bool plain = mode == ENTRY_NAME || mode == ENTRY_DEVNAME || mode == ENTRY_PLAYER || mode == ENTRY_SHARE || mode == ENTRY_SHARE_USER || mode == ENTRY_OPTION || mode == ENTRY_AP_NAME; // what's typed is shown
	lv_label_set_text(lv_obj_get_child(entry_go, 0), mode == ENTRY_NAME || mode == ENTRY_SHARE || mode == ENTRY_SHARE_USER || mode == ENTRY_AP_NAME ? STR_ENTRY_NEXT
							 : mode == ENTRY_AP_PASSWORD ? STR_WIFI_AP_SHARE
							 : mode == ENTRY_SSH ? STR_ENTRY_SET
							 : mode == ENTRY_DEVNAME || mode == ENTRY_PLAYER || mode == ENTRY_OPTION ? STR_COMMON_SAVE
							 : mode == ENTRY_SHARE_PASSWORD ? STR_ENTRY_ADD : STR_WIFI_CONNECT);
	lv_textarea_set_max_length(entry_ta, mode == ENTRY_NAME || mode == ENTRY_AP_NAME ? WIFI_SSID_MAX : mode == ENTRY_AP_PASSWORD ? 63 : mode == ENTRY_SHARE ? 200 : mode == ENTRY_OPTION ? (entry_opt_name ? 40 : 120) : mode >= ENTRY_SHARE_USER ? 128 : 64);
	lv_textarea_set_password_mode(entry_ta, !plain);
	if (plain) lv_obj_add_flag(entry_eye, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_remove_flag(entry_eye, LV_OBJ_FLAG_HIDDEN);
	lv_label_set_text(lv_obj_get_child(entry_eye, 0), LV_SYMBOL_EYE_OPEN);
	kb_shift = SHIFT_OFF;
	kb_syms = false;
	kb_layout();
	// back to where it came from: Wi-Fi, or Settings for the login password
	bool from_settings = entry_from_settings();
	const char *from = from_settings ? STR_BACK_SETTINGS : STR_BACK_WIFI;
	lv_label_set_text(lv_obj_get_child(entry_back_btn, 0), from);
	lv_obj_set_width(entry_back_btn, BACK_W);
	lv_obj_update_layout(entry_back_btn);
	lv_obj_set_width(entry_title, SPRITE_W - CONTENT_X - BACK_X - lv_obj_get_width(entry_back_btn) - BUTTON_GAP);
	lv_obj_align_to(entry_title, entry_back_btn, LV_ALIGN_OUT_RIGHT_MID, BUTTON_GAP, 0);
	show_page(page_entry);
	if (from_settings) lv_label_set_text(bar_title, STR_TITLE_SETTINGS);
	entry_clear();
	if (mode == ENTRY_DEVNAME || mode == ENTRY_PLAYER || mode == ENTRY_OPTION || mode == ENTRY_AP_NAME) lv_textarea_set_text(entry_ta, ssid); // what it is now, to change
	entry_validate();
}

static void build_entry(lv_obj_t *scr) {
	page_entry = lv_obj_create(scr);
	lv_obj_remove_style_all(page_entry);
	lv_obj_set_size(page_entry, SPRITE_W, SPRITE_H - BAR_H);
	lv_obj_set_pos(page_entry, 0, BAR_H);
	lv_obj_remove_flag(page_entry, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(page_entry, LV_OBJ_FLAG_HIDDEN);

	// the top row: back, and what's wanted
	lv_obj_t *back = entry_back_btn = back_button(page_entry, STR_BACK_WIFI, entry_back, NULL);
	lv_obj_set_pos(back, BACK_X, BACK_TOP);
	lv_obj_update_layout(back);
	int tx = BACK_X + lv_obj_get_width(back) + BUTTON_GAP;
	entry_title = lv_label_create(page_entry);
	lv_label_set_long_mode(entry_title, LV_LABEL_LONG_DOT);
	lv_obj_set_width(entry_title, SPRITE_W - CONTENT_X - tx);
	lv_obj_set_style_text_color(entry_title, lv_color_hex(C_TEXT), 0);
	lv_obj_align_to(entry_title, back, LV_ALIGN_OUT_RIGHT_MID, BUTTON_GAP, 0);

	// the field, the eye that shows what's typed, and the button that goes on
	int fy = BACK_TOP + BUTTON_H + ROW_GAP + 4;
	entry_go = button(page_entry, STR_WIFI_CONNECT, BUTTON_MAIN, entry_go_clicked, NULL);
	lv_obj_update_layout(entry_go);
	int gw = lv_obj_get_width(entry_go);
	lv_obj_set_pos(entry_go, SPRITE_W - CONTENT_X - gw, fy);
	entry_eye = lv_button_create(page_entry);
	lv_obj_set_size(entry_eye, BUTTON_H, BUTTON_H);
	lv_obj_set_pos(entry_eye, SPRITE_W - CONTENT_X - gw - BUTTON_GAP / 2 - BUTTON_H, fy);
	lv_obj_set_style_bg_color(entry_eye, lv_color_hex(C_BUTTON_OTHER), 0);
	lv_obj_t *el = lv_label_create(entry_eye);
	lv_label_set_text(el, LV_SYMBOL_EYE_OPEN);
	lv_obj_center(el);
	lv_obj_add_event_cb(entry_eye, entry_eye_clicked, LV_EVENT_CLICKED, NULL);
	entry_ta = lv_textarea_create(page_entry);
	lv_textarea_set_one_line(entry_ta, true);
	lv_textarea_set_password_show_time(entry_ta, 1200); // each character shows briefly as it's typed
	lv_obj_set_size(entry_ta, SPRITE_W - 2 * CONTENT_X - gw - BUTTON_GAP - BUTTON_H - BUTTON_GAP / 2, BUTTON_H);
	lv_obj_set_pos(entry_ta, CONTENT_X, fy);
	lv_obj_set_style_bg_color(entry_ta, lv_color_hex(C_CARD), 0);
	lv_obj_set_style_bg_opa(entry_ta, LV_OPA_COVER, 0);
	lv_obj_set_style_border_width(entry_ta, 2, 0);
	lv_obj_set_style_border_color(entry_ta, lv_color_hex(C_ACCENT), 0);
	lv_obj_set_style_text_color(entry_ta, lv_color_hex(C_TEXT), 0);
	lv_obj_set_style_text_font(entry_ta, &lv_font_montserrat_20, 0);
	lv_obj_set_style_pad_hor(entry_ta, 14, 0);
	lv_obj_set_style_pad_ver(entry_ta, (BUTTON_H - 4 - lv_font_get_line_height(&lv_font_montserrat_20)) / 2, 0);
	lv_obj_set_style_border_color(entry_ta, lv_color_hex(C_ACCENT), LV_PART_CURSOR);
	lv_obj_set_style_border_width(entry_ta, 2, LV_PART_CURSOR);
	lv_obj_add_state(entry_ta, LV_STATE_FOCUSED); // shows the cursor
	lv_obj_add_event_cb(entry_ta, entry_changed, LV_EVENT_VALUE_CHANGED, NULL);
	rounded(entry_ta);
	entry_hint = lv_label_create(page_entry);
	lv_label_set_long_mode(entry_hint, LV_LABEL_LONG_WRAP); // (a service's note for its option may take two lines)
	lv_obj_set_width(entry_hint, SPRITE_W - 2 * CONTENT_X - 2);
	lv_obj_set_style_text_font(entry_hint, &pkg_font_14, 0);
	lv_obj_set_style_text_color(entry_hint, lv_color_hex(C_DIM), 0);
	lv_obj_set_pos(entry_hint, CONTENT_X + 2, fy + BUTTON_H + HINT_GAP);

	// the keyboard. None of LVGL's theme: its pressed style for the keys makes LVGL redraw the
	// whole keyboard (19 ms) each time it's pressed and released, as the widget's own state
	// changes. The pressed key is darkened as it's drawn instead, so only that key redraws.
	kb = lv_buttonmatrix_create(page_entry);
	lv_obj_remove_style_all(kb);
	lv_obj_add_flag(kb, LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS);
	lv_obj_add_event_cb(kb, kb_draw_task, LV_EVENT_DRAW_TASK_ADDED, NULL);
	lv_obj_set_size(kb, SPRITE_W, KB_H);
	lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
	lv_obj_set_style_bg_color(kb, lv_color_hex(C_BAR), 0);
	lv_obj_set_style_bg_opa(kb, LV_OPA_COVER, 0);
	lv_obj_set_style_border_width(kb, 0, 0);
	lv_obj_set_style_radius(kb, 0, 0);
	lv_obj_set_style_pad_all(kb, KB_GAP, 0);
	lv_obj_set_style_pad_bottom(kb, KB_FOOT, 0);
	lv_obj_set_style_pad_row(kb, KB_GAP, 0);
	lv_obj_set_style_pad_column(kb, KB_GAP, 0);
	lv_obj_set_style_bg_color(kb, lv_color_hex(C_BUTTON_OTHER), LV_PART_ITEMS);
	lv_obj_set_style_bg_opa(kb, LV_OPA_COVER, LV_PART_ITEMS);
	lv_obj_set_style_bg_color(kb, lv_color_hex(C_ACCENT), LV_PART_ITEMS | LV_STATE_CHECKED);
	lv_obj_set_style_text_color(kb, lv_color_hex(C_TEXT), LV_PART_ITEMS);
	lv_obj_set_style_text_font(kb, &lv_font_montserrat_20, LV_PART_ITEMS);
	lv_obj_set_style_border_width(kb, 0, LV_PART_ITEMS);
	lv_obj_set_style_shadow_width(kb, 0, LV_PART_ITEMS);
	int key_w = (SPRITE_W - 2 * KB_GAP - 9 * KB_GAP) / 10;
	lv_obj_set_style_radius(kb, radius_for(key_w, KB_KEY_H), LV_PART_ITEMS);
	lv_obj_add_event_cb(kb, kb_pressed, LV_EVENT_VALUE_CHANGED, NULL);
	kb_layout();
}

/* ---- remote access: the password for logging in as "of" (sprite-helper ssh-status/-password) ---- */

static lv_obj_t *ssh_status_label, *ssh_detail_label, *ssh_off_button;
static lv_obj_t *eth_status_label, *eth_detail_label;

// The wired network: whether a cable's in, at what speed, and the address it has.
static void eth_show(void) {
	if (!eth_status_label) return;
	struct sprite_net n;
	sysinfo_net(&n);
	char t[64];
	if (!n.eth_up) snprintf(t, sizeof t, STR_NET_CABLE_NONE);
	else if (!n.eth_ip[0]) snprintf(t, sizeof t, STR_NET_CABLE_WAITING);
	else if (n.eth_mbps >= 1000) snprintf(t, sizeof t, STR_NET_CABLE_GBIT, n.eth_mbps / 1000);
	else if (n.eth_mbps > 0) snprintf(t, sizeof t, STR_NET_CABLE_MBIT, n.eth_mbps);
	else snprintf(t, sizeof t, STR_NET_CABLE_CONNECTED);
	set_text(eth_status_label, t);
	set_text(eth_detail_label, n.eth_up ? n.eth_ip : "");
}

/* ---- network details: a page of its own from the Wi-Fi and Ethernet rows (read-only) ---- */

#define PANEL_TEXT_W (SPRITE_W - RAIL_W - (CONTENT_X - 8) - CONTENT_X) // a Settings panel's content
static lv_obj_t *net_notes_label, *netinfo_body;
static struct {
	struct sprite_netinfo ni;
	bool ap;          // the Wi-Fi page, while it shares the wired network: the access point's
	struct ap_info a; // ... as the helper last said (seconds to the minute shown)
} netinfo_shown;
static struct ap_info ap_info_now; // the helper's last answer, while the page shows the access point
static bool ap_info_asking;

static void netinfo_open(lv_event_t *e);

// A status row that opens its interface's details: pressable across its width, its highlight
// reaching past the text as a list row's does, with a chevron at its end in the accent colour,
// so it's plain there's more behind it.
static void row_pressable(lv_obj_t *r, lv_event_cb_t cb, void *data);
static void net_row_pressable(lv_obj_t *r, int kind) { row_pressable(r, netinfo_open, (void *)(intptr_t)kind); }

// A row that opens more about itself: pressable across its width, its highlight reaching past
// the text as a list row's does, with a chevron at its end in the accent colour.
static void row_pressable(lv_obj_t *r, lv_event_cb_t cb, void *data) {
	// a whole touch target tall, whatever's in it, so its highlight has room and its corners
	// are rounded by its size (rounded() needs one)
	lv_obj_set_size(r, PANEL_TEXT_W + 2 * LIST_ROW_PAD, ROW_H);
	lv_obj_set_style_translate_x(r, -LIST_ROW_PAD, 0);
	lv_obj_set_style_pad_hor(r, LIST_ROW_PAD, 0);
	lv_obj_set_style_bg_color(r, lv_color_white(), LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(r, LV_OPA_20, LV_STATE_PRESSED);
	lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, data);
	rounded(r);
	lv_obj_t *box = lv_obj_create(r);
	lv_obj_remove_style_all(box);
	lv_obj_set_size(box, 32, 32);
	lv_obj_set_style_bg_color(box, lv_color_hex(C_ACCENT), 0);
	lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
	lv_obj_remove_flag(box, LV_OBJ_FLAG_CLICKABLE); // the row takes the touch
	lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_style_margin_left(box, -8, 0); // nearer the address than the row's gaps
	rounded(box);
	lv_obj_t *c = lv_label_create(box);
	lv_label_set_text(c, LV_SYMBOL_RIGHT);
	lv_obj_set_style_text_font(c, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(c, lv_color_white(), 0);
	lv_obj_center(c);
}

// of-netplan's notes on the settings files (a bad address in ethernet.txt, say): they used
// to be on the login prompt, which sprite covers, so the Network tab says them at its top.
static void net_notes_show(void) {
	if (!net_notes_label) return;
	struct sprite_netinfo ni;
	sysinfo_netinfo(&ni);
	lv_obj_t *first = lv_obj_get_child(lv_obj_get_parent(net_notes_label), 1); // the first heading
	if (ni.notes[0]) {
		set_text(net_notes_label, ni.notes);
		lv_obj_remove_flag(net_notes_label, LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_style_margin_top(first, HEADING_SPACE, 0);
	} else {
		lv_obj_add_flag(net_notes_label, LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_style_margin_top(first, 0, 0);
	}
}

// One line of the details: a name, dimmed, then its value. Returns the name's label.
static lv_obj_t *info_row(lv_obj_t *parent, const char *name, const char *value) {
	lv_obj_t *r = lv_obj_create(parent);
	lv_obj_remove_style_all(r);
	lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_column(r, 20, 0);
	lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *k = lv_label_create(r);
	lv_label_set_text(k, name);
	lv_obj_set_width(k, 200);
	lv_obj_set_style_text_color(k, lv_color_hex(C_DIM), 0);
	lv_obj_t *v = lv_label_create(r);
	lv_label_set_text(v, value);
	lv_obj_set_flex_grow(v, 1);
	lv_obj_set_style_text_color(v, lv_color_hex(C_TEXT), 0);
	return k;
}

static void netif_rows(lv_obj_t *p, const struct sprite_netif *nif, const char *file) {
	char t[96];
	if (nif->ip[0]) snprintf(t, sizeof t, "%s", nif->ip);
	else snprintf(t, sizeof t, STR_COMMON_NONE);
	info_row(p, STR_NET_ADDRESS, t);
	if (nif->ip[0]) {
		if (nif->fixed) snprintf(t, sizeof t, STR_NET_FIXED, file);
		else snprintf(t, sizeof t, STR_NET_DHCP);
		info_row(p, STR_NET_SET_BY, t);
		info_row(p, STR_NET_GATEWAY, nif->gateway[0] ? nif->gateway : STR_COMMON_NONE);
	}
	if (nif->mac[0]) info_row(p, STR_NET_MAC, nif->mac);
}

static void netinfo_draw(void);

static void ap_info_got(const struct ap_info *a, const char *error, void *data) {
	ap_info_asking = false;
	if (error) return; // (the access point as it was last)
	ap_info_now = *a;
	// (Settings doesn't ask for wifi-status while this page shows: sharing turned off meanwhile,
	// or never started, is seen here, unless what was just asked for still stands)
	if (ap_want < 0 && wifi_now.ap[0]) {
		wifi_now.ap_share = a->share;
		snprintf(wifi_now.ap, sizeof wifi_now.ap, "%s", a->state);
	}
	if (showing(page_netinfo)) netinfo_draw(); // (not netinfo_show, which would ask again at once)
}

// How long a device has been joined, as About says how long we've been running
static void joined_for(char *t, size_t size, int secs) {
	int mins = secs / 60 % 60, hours = secs / 3600 % 24, days = secs / 86400;
	if (days > 1) snprintf(t, size, STR_ABOUT_UP_DAYS, days, hours);
	else if (days == 1) snprintf(t, size, STR_ABOUT_UP_DAY, hours);
	else if (hours) snprintf(t, size, STR_ABOUT_UP_HOURS, hours, mins);
	else snprintf(t, size, STR_ABOUT_UP_MINUTES, mins);
}

// The access point, while the Wi-Fi card shares the wired network: what it's called, how it's
// going, and the devices joined, each by the name it gave itself (or its address), with its
// address, its signal and how long it's been joined.
static void netinfo_ap(lv_obj_t *p, const struct sprite_netinfo *ni) {
	const struct ap_info *a = &ap_info_now;
	char t[200], when[40];
	section(p, STR_NET_HEAD_AP);
	info_row(p, STR_NET_NAME, a->name[0] ? a->name : wifi_now.ap_name);
	const char *st = a->state[0] ? a->state : wifi_now.ap;
	info_row(p, STR_NET_AP_STATUS, !strcmp(st, "on") ? STR_NET_AP_SHARING : !strcmp(st, "nocable") ? STR_WIFI_AP_NO_CABLE :
	         !strcmp(st, "nocard") ? STR_WIFI_AP_NO_CARD : !strcmp(st, "failed") ? STR_NET_AP_FAILED :
	         !strcmp(st, "off") ? STR_WIFI_AP_NOT_SHARING : STR_NET_AP_STARTING);
	info_row(p, STR_NET_AP_SECURITY, STR_NET_AP_WPA2);
	if (a->channel > 0) {
		snprintf(t, sizeof t, "%d", a->channel);
		info_row(p, STR_NET_AP_CHANNEL, t);
	}
	if (ni->wifi.mac[0]) info_row(p, STR_NET_MAC, ni->wifi.mac);
	section(p, STR_NET_HEAD_AP_DEVICES);
	if (!a->n && a->state[0]) info_row(p, STR_NET_AP_NO_DEVICES, ""); // (once the helper has said)
	static const char *strength[] = { "", STR_ABOUT_SIGNAL_WEAK, STR_ABOUT_SIGNAL_FAIR, STR_ABOUT_SIGNAL_GOOD, STR_ABOUT_SIGNAL_EXCELLENT };
	for (int i = 0; i < a->n; i++) {
		const struct ap_device *d = &a->dev[i];
		const char *who = d->name[0] ? d->name : d->ip[0] ? d->ip : d->mac;
		size_t at = 0;
		t[0] = 0;
		if (d->name[0] && d->ip[0]) at = (size_t)snprintf(t, sizeof t, "%s\n", d->ip);
		if (d->dbm < 0 && at < sizeof t) {
			const char *w = strength[wifi_level(d->dbm)];
			char word[24];
			snprintf(word, sizeof word, "%s", w);
			word[0] = (char)toupper((unsigned char)word[0]);
			joined_for(when, sizeof when, d->seconds);
			if (d->seconds < 60) snprintf(t + at, sizeof t - at, STR_NET_AP_DEVICE_LINK_NEW, word, d->dbm);
			else snprintf(t + at, sizeof t - at, STR_NET_AP_DEVICE_LINK, word, d->dbm, when);
		}
		// (a device's name on one line, cut short with dots if it's long)
		lv_obj_t *k = info_row(p, who, t);
		lv_label_set_long_mode(k, LV_LABEL_LONG_DOT);
		lv_obj_set_height(k, lv_font_get_line_height(lv_obj_get_style_text_font(k, 0)));
	}
}

// The Wi-Fi page while it shares the wired network: the access point's, from the helper
static bool netinfo_is_ap(void) {
	return netinfo_kind == NETINFO_WIFI && wifi_now.ap[0] && wifi_now.ap_share && !wifi_now.saved[0];
}

// The page again, as Settings' refresh comes round (every 3 s): the access point asked after
// (its answer draws the page again, if it's changed), and the page drawn if anything has.
static void netinfo_show(void) {
	if (netinfo_is_ap() && !ap_info_asking) {
		ap_info_asking = true;
		wifi_ap_info(ap_info_got, NULL);
	}
	netinfo_draw();
}

static void netinfo_draw(void) {
	struct sprite_netinfo ni;
	sysinfo_netinfo(&ni);
	bool wifi = netinfo_kind == NETINFO_WIFI;
	bool ap = netinfo_is_ap();
	// (what's shown, to the minute and to 5 dB, so a signal's jitter doesn't redraw it every time)
	struct ap_info shown_a;
	memset(&shown_a, 0, sizeof shown_a);
	if (ap) memcpy(&shown_a, &ap_info_now, sizeof shown_a);
	for (int i = 0; i < shown_a.n; i++) {
		shown_a.dev[i].seconds = shown_a.dev[i].seconds < 60 ? 0 : shown_a.dev[i].seconds / 60;
		shown_a.dev[i].dbm /= 5;
	}
	if (!memcmp(&ni, &netinfo_shown.ni, sizeof ni) && ap == netinfo_shown.ap && !memcmp(&shown_a, &netinfo_shown.a, sizeof shown_a)) return;
	netinfo_shown.ni = ni;
	netinfo_shown.ap = ap;
	netinfo_shown.a = shown_a;
	lv_obj_t *p = netinfo_body;
	lv_obj_clean(p);
	// of-netplan's notes about this interface ("Wi-Fi: ...", "Ethernet: ..."), and those
	// about neither (network.yaml's)
	char notes[sizeof ni.notes] = "", *save = NULL;
	for (char *l = strtok_r(ni.notes, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
		bool w = !strncmp(l, "Wi-Fi:", 6), e = !strncmp(l, "Ethernet:", 9);
		if ((w || e) && w != wifi) continue;
		size_t at = strlen(notes);
		snprintf(notes + at, sizeof notes - at, "%s%s", at ? "\n" : "", l);
	}
	if (notes[0]) {
		lv_obj_t *l = lv_label_create(p);
		lv_label_set_text(l, notes);
		lv_obj_set_width(l, LV_PCT(100));
		lv_obj_set_style_text_color(l, lv_color_hex(C_WARN), 0);
	}
	if (ap) {
		netinfo_ap(p, &ni);
		section(p, STR_NET_HEAD_THIS);
		info_row(p, STR_NET_NAME, ni.host[0] ? ni.host : STR_COMMON_NONE);
		return;
	}
	section(p, wifi ? STR_NET_HEAD_WIFI : STR_NET_HEAD_ETHERNET);
	netif_rows(p, wifi ? &ni.wifi : &ni.eth, wifi ? "wifi.txt" : "ethernet.txt");
	section(p, STR_NET_HEAD_DNS);
	if (!ni.n_dns) info_row(p, STR_NET_SERVERS, STR_COMMON_NONE);
	for (int i = 0; i < ni.n_dns; i++) info_row(p, i ? "" : STR_NET_SERVERS, ni.dns[i]);
	section(p, STR_NET_HEAD_THIS);
	info_row(p, STR_NET_NAME, ni.host[0] ? ni.host : STR_COMMON_NONE);
}

static void netinfo_open(lv_event_t *e) {
	netinfo_kind = (int)(intptr_t)lv_event_get_user_data(e);
	memset(&netinfo_shown, 0, sizeof netinfo_shown);
	memset(&ap_info_now, 0, sizeof ap_info_now); // (asked for afresh: nothing of a visit before)
	netinfo_show();
	show_page(page_netinfo);
	lv_obj_scroll_to_y(page_netinfo, 0, LV_ANIM_OFF);
}

static void netinfo_back(lv_event_t *e) {
	show_page(page_settings);
	refresh_settings(NULL);
}

static void build_netinfo(lv_obj_t *scr) {
	page_netinfo = list_page(scr);
	lv_obj_t *br = button_row(page_netinfo);
	lv_obj_set_style_translate_x(br, BACK_X - CONTENT_X, 0); // the back button's place (BACK_X)
	back_button(br, STR_BACK_SETTINGS, netinfo_back, NULL);
	netinfo_body = lv_obj_create(page_netinfo);
	lv_obj_remove_style_all(netinfo_body);
	lv_obj_set_size(netinfo_body, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(netinfo_body, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(netinfo_body, 8, 0);
	lv_obj_remove_flag(netinfo_body, LV_OBJ_FLAG_SCROLLABLE);
}

static void ssh_status_done(char *reply, void *data) {
	const char *st = helper_reply_status(reply);
	if (!ssh_status_label) return;
	if (strcmp(st, "ok")) { set_text(ssh_status_label, STR_COMMON_CANT_TELL); return; }
	char pw[16] = "", *save = NULL;
	int keys = 0;
	for (char *l = strtok_r(reply, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
		if (!strncmp(l, "password=", 9)) snprintf(pw, sizeof pw, "%s", l + 9);
		else if (!strncmp(l, "keys=", 5)) keys = atoi(l + 5);
	}
	char t[96];
	if (!strcmp(pw, "shared")) snprintf(t, sizeof t, STR_SSH_SHARED);
	else if (!strcmp(pw, "set")) snprintf(t, sizeof t, STR_SSH_SET, keys ? STR_SSH_AND_KEYS : "");
	else if (keys) snprintf(t, sizeof t, STR_SSH_KEYS_ONLY);
	else snprintf(t, sizeof t, STR_SSH_OFF);
	set_text(ssh_status_label, t);
	lv_obj_set_style_text_color(ssh_status_label, lv_color_hex(!strcmp(pw, "shared") ? C_WARN : C_TEXT), 0);
	struct sprite_net n;
	sysinfo_net(&n);
	const char *ip = sprite_net_best_ip(&n); // Ethernet's, with both
	snprintf(t, sizeof t, "%s%s", ip[0] ? "ssh of@" : "", ip);
	set_text(ssh_detail_label, strcmp(pw, "none") || keys ? t : "");
	// a way to turn it off again, while there's a way in
	if (ssh_off_button) lv_obj_set_flag(ssh_off_button, LV_OBJ_FLAG_HIDDEN, !strcmp(pw, "none") && !keys);
}

static void ssh_refresh(void) {
	if (ssh_status_label) helper_request("ssh-status\n", ssh_status_done, NULL);
}

static void ssh_set_done(char *reply, void *data) {
	const char *st = helper_reply_status(reply);
	if (strcmp(st, "ok")) {
		lv_obj_t *card = dialog_open(NULL, STR_SSH_NOT_SET, reason_text(st), true);
		dialog_button(card, STR_COMMON_OK, BUTTON_MAIN, dialog_cancel, NULL);
		return;
	}
	show_toast(STR_SSH_WAS_SET, 2500);
	ssh_refresh();
}

static void ssh_set_now(const char *password) {
	char req[96];
	snprintf(req, sizeof req, "ssh-password\n%s\n", password);
	helper_request(req, ssh_set_done, NULL);
	explicit_bzero(req, sizeof req);
	show_page(page_settings); // leaving the screen clears the password
}

static void ssh_set_clicked(lv_event_t *e) { open_entry(ENTRY_SSH, ""); }

static void ssh_off_done(char *reply, void *data) {
	const char *st = helper_reply_status(reply);
	if (strcmp(st, "ok")) {
		lv_obj_t *card = dialog_open(NULL, STR_SSH_STILL_ON, reason_text(st), true);
		dialog_button(card, STR_COMMON_OK, BUTTON_MAIN, dialog_cancel, NULL);
	} else show_toast(STR_SSH_IS_OFF, 2500);
	ssh_refresh();
}

static void ssh_off_go(lv_event_t *e) {
	dialog_close();
	helper_request("ssh-off\n", ssh_off_done, NULL);
}

/* ---- audio: where the sound goes (openframe-scripts' of-audio, through sprite-helper's
   audio-* requests) and how loud (audio.c, in-process) ---- */

#define AUD_CARDS_MAX 6
static struct aud_card { char id[32], kind[8], usbid[12], name[80]; } aud_cards[AUD_CARDS_MAX];
static int aud_n;
static char aud_out[32], aud_kind[8], aud_mixer[64];
static bool aud_direct, aud_managed = true, aud_known;
static char aud_mute[64]; // the control that silences what plays for an alarm (of-audio's mute=: Playback, or a direct DAC's own), "" for none
static bool aud_alert;    // of-audio has an alert device, for alarms: the OpenFrame's own card, never a DAC
static bool aud_alarms, aud_alarms_known; // alarms ring through the output's DAC too (of-audio's alarms=, and whether it says)
static bool aud_rate48, aud_rate_known; // the mixer at 48 kHz (of-audio's mixer_rate), and whether it says
static lv_obj_t *aud_src; // what AirPlay's sending, under the outputs, while it plays
static lv_obj_t *aud_list, *aud_vol_head, *aud_now, *aud_slider_row, *aud_slider, *aud_direct_row, *aud_note;
static lv_obj_t *aud_rate_row, *aud_rate_note;
static lv_obj_t *aud_alarms_row, *aud_alarms_note;
enum { DAC_CONN, DAC_CLOCK, DAC_PCM, DAC_DSD, DAC_STATUS, N_DAC_ROWS };
static lv_obj_t *aud_dac_card, *aud_dac_row[N_DAC_ROWS], *aud_dac_val[N_DAC_ROWS];
static lv_obj_t *aud_dac_head; // a USB DAC's section: its name, then a table as About's (aud_dac_card): how it's connected,
                                               // what it takes, what it's playing

// The OpenFrame's own card by what it is to an owner; a DAC by the full name it gives (its
// maker's too: "Audient iD4", where ALSA's short name is "iD4").
static const char *aud_card_name(const struct aud_card *c) {
	if (!strcmp(c->kind, "builtin")) return STR_AUDIO_BUILTIN;
	static struct audio_dac d;
	return audio_dac_info(c->id, &d) && d.name[0] ? d.name : c->name;
}

static void aud_now_show(int v) {
	char t[16] = "";
	if (v == 0) snprintf(t, sizeof t, STR_COMMON_OFF);
	else if (v > 0) snprintf(t, sizeof t, STR_COMMON_NOW_PERCENT, v);
	set_text(aud_now, t);
}

static void aud_choose(lv_event_t *e);

// A rate as people say it: 44.1 kHz, 96 kHz (a USB DAC's momentary rate, near enough).
static void rate_text(int r, char *o, size_t n) {
	r = (r + 50) / 100 * 100;
	if (r % 1000) snprintf(o, n, STR_AUDIO_RATE_KHZ_FRAC, r / 1000.0);
	else snprintf(o, n, STR_AUDIO_RATE_KHZ, r / 1000);
}

// A rate as a number of kHz, exactly, without the unit: "44.1", "48", "11.025"
static void khz_num(int r, char *o, size_t n) {
	snprintf(o, n, "%.3f", r / 1000.0);
	char *e = o + strlen(o);
	while (e > o && e[-1] == '0') *--e = 0;
	if (e > o && e[-1] == '.') e[-1] = 0;
}

// A list in words: "a", "a or b", "a, b or c"
static void or_list(char items[][12], int count, char *o, size_t n) {
	char head[400] = "";
	o[0] = 0;
	if (count <= 0) return;
	for (int i = 0; i < count - 1; i++) {
		size_t l = strlen(head);
		snprintf(head + l, sizeof head - l, "%s%s", i ? ", " : "", items[i]);
	}
	if (count == 1) snprintf(o, n, "%s", items[0]);
	else snprintf(o, n, STR_AUDIO_DAC_OR, head, items[count - 1]);
}

// A table as About's: rows in a card, each an icon, its name and what it is
#define TABLE_ROW_H 40
static lv_obj_t *table_card(lv_obj_t *parent) {
	lv_obj_t *card = lv_obj_create(parent);
	lv_obj_remove_style_all(card);
	lv_obj_set_size(card, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_style_bg_color(card, lv_color_hex(C_CARD), 0);
	lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
	lv_obj_set_style_radius(card, 12, 0);
	lv_obj_set_style_pad_hor(card, 16, 0);
	lv_obj_set_style_pad_ver(card, 4, 0);
	lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
	lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
	return card;
}
static lv_obj_t *table_row(lv_obj_t *card, const char *icon, const char *name, lv_obj_t **val) {
	lv_obj_t *r = lv_obj_create(card);
	lv_obj_remove_style_all(r);
	lv_obj_set_size(r, LV_PCT(100), TABLE_ROW_H);
	lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(r, 12, 0);
	// a hairline under each but the last showing (set as they're shown: aud_dac_show, about_show)
	lv_obj_set_style_border_side(r, LV_BORDER_SIDE_BOTTOM, 0);
	lv_obj_set_style_border_width(r, 1, 0);
	lv_obj_set_style_border_color(r, lv_color_hex(C_BG), 0);
	lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *ic = lv_label_create(r);
	lv_label_set_text(ic, icon);
	lv_obj_set_style_text_font(ic, &sprite_ui_24, 0);
	lv_obj_set_style_text_color(ic, lv_color_hex(C_ACCENT), 0);
	lv_obj_set_width(ic, 24);
	lv_obj_t *nm = lv_label_create(r);
	lv_label_set_text(nm, name);
	lv_obj_set_style_text_font(nm, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(nm, lv_color_hex(C_DIM), 0);
	lv_obj_set_width(nm, 112);
	lv_obj_t *v = *val = lv_label_create(r);
	lv_label_set_text(v, "");
	lv_label_set_long_mode(v, LV_LABEL_LONG_DOT);
	lv_obj_set_style_text_font(v, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(v, lv_color_hex(C_TEXT), 0);
	lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_set_flex_grow(v, 1);
	lv_obj_set_height(v, lv_font_get_line_height(&lv_font_montserrat_16));
	return r;
}

// The DAC in use: how it's connected, what it takes, and what it's playing now, as the kernel
// has it (audio.c), every second while the tab's in view.
static void aud_dac_show(void) {
	if (!aud_dac_card) return;
	struct audio_dac d;
	bool shown = !strcmp(aud_kind, "usb") && audio_dac_info(aud_out, &d);
	show_if(aud_dac_head, shown);
	show_if(aud_dac_card, shown);
	if (!shown) return;
	char head[96];
	snprintf(head, sizeof head, "%s", d.name);
	for (char *c = head; *c; c++) *c = (char)toupper((unsigned char)*c); // as the other headings
	set_text(aud_dac_head, head);
	const char *sp = !strcmp(d.speed, "high speed") ? STR_AUDIO_DAC_USB2
		       : !strcmp(d.speed, "full speed") ? STR_AUDIO_DAC_USB1
		       : !strcmp(d.speed, "super speed") ? STR_AUDIO_DAC_USB3 : d.speed;
	// PCM: every bit depth and rate it takes (not a range: one may take 96 kHz but not 88.2).
	// Bit depths that take the same rates share a line ("16 or 24-bit, ..."), each set of rates a line of its own.
	char items[32][12], list[400], dsd[420] = "", now[80];
	char pcm[2000] = "";
	lv_obj_update_layout(aud_dac_card);
	int32_t room = lv_obj_get_content_width(aud_dac_val[DAC_PCM]);
	bool done[8] = { false };
	size_t pl = 0;
	for (int g = 0; g < d.n_pcm; g++) {
		if (done[g]) continue;
		const struct audio_pcm *p = &d.pcm[g];
		int nb = 0;
		for (int h = g; h < d.n_pcm; h++) {
			const struct audio_pcm *q = &d.pcm[h];
			if (q->n_rates != p->n_rates || q->continuous != p->continuous || q->more != p->more ||
			    q->lo != p->lo || q->hi != p->hi || memcmp(q->rates, p->rates, sizeof(int) * (size_t)p->n_rates)) continue;
			done[h] = true;
			snprintf(items[nb++], sizeof items[0], "%d", q->bits);
		}
		char bits[420], rates[420] = "", one[860];
		or_list(items, nb, list, sizeof list);
		snprintf(bits, sizeof bits, STR_AUDIO_DAC_BITS, list);
		bool range = (p->continuous || p->more) && p->hi > p->lo;
		if (range) {
			char lo[12], hi[12];
			khz_num(p->lo, lo, sizeof lo);
			khz_num(p->hi, hi, sizeof hi);
			snprintf(list, sizeof list, STR_AUDIO_DAC_RANGE, lo, hi);
			snprintf(rates, sizeof rates, STR_AUDIO_DAC_RATES, list);
		} else {
			for (int i = 0; i < p->n_rates; i++) khz_num(p->rates[i], items[i], sizeof items[i]);
			or_list(items, p->n_rates, list, sizeof list);
			snprintf(rates, sizeof rates, STR_AUDIO_DAC_RATES, list);
		}
		snprintf(one, sizeof one, STR_AUDIO_DAC_PCM, bits, rates);
		// too long for one line: its bit depths, then its rates a line for each family (44.1 kHz's multiples, and the rest: 48 kHz's), as hi-res DACs are told of
		if (!range && p->n_rates > 1 && room > 0 && lv_text_get_width(one, (uint32_t)strlen(one), &lv_font_montserrat_16, 0) > room) {
			size_t l = (size_t)snprintf(one, sizeof one, "%s", bits);
			for (int fam = 0; fam < 2; fam++) {
				int n = 0;
				for (int i = 0; i < p->n_rates; i++)
					if ((p->rates[i] % 11025 == 0) == (fam == 0)) khz_num(p->rates[i], items[n++], sizeof items[0]);
				if (!n) continue;
				or_list(items, n, list, sizeof list);
				snprintf(rates, sizeof rates, STR_AUDIO_DAC_RATES, list);
				if (l < sizeof one) l += (size_t)snprintf(one + l, sizeof one - l, "\n%s", rates);
			}
		}
		if (pl < sizeof pcm) pl += (size_t)snprintf(pcm + pl, sizeof pcm - pl, "%s%s", pl ? "\n" : "", one);
	}
	// DSD, native: DSD64, DSD128...
	for (int i = 0; i < d.n_dsd; i++) snprintf(items[i], sizeof items[i], STR_AUDIO_DAC_DSD, d.dsd[i]);
	or_list(items, d.n_dsd, dsd, sizeof dsd);
	// what it's playing: as it was opened (hw_params), or on an older kernel, as stream0 has it
	bool playing = d.hw_known ? d.hw_rate > 0 : d.running && d.run_rate > 0;
	int now_bits = d.hw_known ? d.hw_bits : d.run_bits, now_rate = d.hw_known ? d.hw_rate : d.run_rate;
	const char *way = aud_direct ? STR_AUDIO_DAC_DIRECT : STR_AUDIO_DAC_MIXED;
	if (playing && d.hw_dsd) snprintf(now, sizeof now, STR_AUDIO_DAC_NOW_DSD, d.hw_dsd, way);
	else if (playing) {
		char r[16];
		rate_text(now_rate, r, sizeof r);
		if (now_bits) snprintf(now, sizeof now, STR_AUDIO_DAC_NOW, now_bits, r, way);
		else snprintf(now, sizeof now, "%s, %s", r, way);
	} else snprintf(now, sizeof now, STR_AUDIO_DAC_NOT_PLAYING);
	const char *v[N_DAC_ROWS] = { [DAC_CONN] = sp, [DAC_CLOCK] = d.sync == 'a' ? STR_AUDIO_DAC_CLOCK_ASYNC : d.sync == 'd' ? STR_AUDIO_DAC_CLOCK_ADAPTIVE : d.sync == 's' ? STR_AUDIO_DAC_CLOCK_SYNC : "", [DAC_PCM] = pcm, [DAC_DSD] = dsd, [DAC_STATUS] = now };
	lv_obj_t *last = NULL;
	for (int i = 0; i < N_DAC_ROWS; i++) {
		show_if(aud_dac_row[i], v[i][0]);
		if (!v[i][0]) continue;
		set_text(aud_dac_val[i], v[i]);
		lv_obj_set_style_border_width(aud_dac_row[i], 1, 0);
		last = aud_dac_row[i];
	}
	if (last) lv_obj_set_style_border_width(last, 0, 0);
}

// While AirPlay plays: what it's sending, and the rate it's played at (the mixer's, mixed), whichever the output
static void aud_src_show(void) {
	if (!aud_src) return;
	char t[160];
	bool on = nowplaying_format(t, sizeof t, aud_direct || !aud_rate_known ? 0 : aud_rate48 ? 48000 : 44100, rate_text);
	show_if(aud_src, on);
	if (on) set_text(aud_src, t);
}

static void aud_dac_tick(lv_timer_t *t) {
	if (visible && !unseen() && showing(page_settings) && settings_tab == TAB_AUDIO) { aud_dac_show(); aud_src_show(); }
}

static void aud_show(void) {
	if (!aud_list) return;
	aud_src_show(); // (at once, not at the next second's look)
	lv_obj_clean(aud_list);
	for (int i = 0; i < aud_n; i++) {
		struct aud_card *c = &aud_cards[i];
		lv_obj_t *r = lv_obj_create(aud_list); // a list row: pressable, the chosen one ticked
		lv_obj_remove_style_all(r);
		lv_obj_set_size(r, LV_PCT(100), ROW_H); // the list's width: see aud_list
		lv_obj_set_style_pad_hor(r, LIST_ROW_PAD, 0);
		lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(r, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_pad_column(r, 20, 0);
		lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_set_style_bg_color(r, lv_color_white(), LV_STATE_PRESSED);
		lv_obj_set_style_bg_opa(r, LV_OPA_20, LV_STATE_PRESSED);
		rounded(r);
		if (aud_managed) {
			lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
			lv_obj_add_event_cb(r, aud_choose, LV_EVENT_CLICKED, (void *)(intptr_t)i);
		}
		lv_obj_t *n = lv_label_create(r);
		lv_label_set_text(n, aud_card_name(c));
		lv_label_set_long_mode(n, LV_LABEL_LONG_DOT);
		lv_obj_set_flex_grow(n, 1);
		lv_obj_set_style_text_color(n, lv_color_hex(C_TEXT), 0);
		lv_obj_t *k = lv_label_create(r);
		bool on = !strcmp(c->id, aud_out);
		lv_label_set_text(k, on ? LV_SYMBOL_OK : (!strcmp(c->kind, "usb") ? STR_AUDIO_USB : ""));
		lv_obj_set_style_text_color(k, lv_color_hex(on ? C_ACCENT : C_DIM), 0);
		if (!on) lv_obj_set_style_text_font(k, &lv_font_montserrat_16, 0);
	}
	if (!aud_n) {
		lv_obj_t *n = lv_label_create(aud_list);
		lv_label_set_text(n, aud_known ? STR_AUDIO_NO_CARDS : "");
		lv_obj_set_style_text_color(n, lv_color_hex(C_DIM), 0);
	}
	bool usb = !strcmp(aud_kind, "usb"), vol = aud_managed && aud_n && !aud_direct && aud_mixer[0];
	show_if(aud_vol_head, vol);
	show_if(aud_slider_row, vol);
	if (vol && !lv_obj_has_state(aud_slider, LV_STATE_PRESSED)) {
		int v = audio_volume(aud_out, aud_mixer);
		if (v >= 0) lv_slider_set_value(aud_slider, v, LV_ANIM_OFF);
		aud_now_show(v);
	}
	show_if(aud_direct_row, aud_managed && usb);
	aud_dac_show();
	lv_obj_t *sw = lv_obj_get_child(aud_direct_row, 1);
	if (aud_direct) lv_obj_add_state(sw, LV_STATE_CHECKED);
	else lv_obj_remove_state(sw, LV_STATE_CHECKED);
	const char *note = !aud_managed ? STR_AUDIO_NOTE_BY_HAND
			   : usb && aud_direct ? STR_AUDIO_NOTE_DIRECT_ON
			   : usb ? STR_AUDIO_NOTE_DIRECT_OFF : "";
	set_text(aud_note, note);
	show_if(aud_note, note[0]);
	// Alarms through this DAC: only where of-audio has it
	bool alarms = aud_managed && usb && aud_alarms_known && aud_alert; // (no card of its own, no alert device: alarms on the DAC whatever it says)
	show_if(aud_alarms_row, alarms);
	show_if(aud_alarms_note, alarms);
	lv_obj_t *as = lv_obj_get_child(aud_alarms_row, 1);
	if (aud_alarms) lv_obj_add_state(as, LV_STATE_CHECKED);
	else lv_obj_remove_state(as, LV_STATE_CHECKED);
	set_text(aud_alarms_note, !aud_alarms ? STR_AUDIO_ALARMS_NOTE_OFF : aud_direct ? STR_AUDIO_ALARMS_NOTE_ON_DIRECT : STR_AUDIO_ALARMS_NOTE_ON);
	// The mixer's rate: only while the audio's mixed (Direct to DAC sends it at its own), and
	// only if of-audio has the setting
	bool rate = aud_managed && aud_n && !aud_direct && aud_rate_known;
	show_if(aud_rate_row, rate);
	show_if(aud_rate_note, rate);
	lv_obj_t *rs = lv_obj_get_child(aud_rate_row, 1);
	if (aud_rate48) lv_obj_add_state(rs, LV_STATE_CHECKED);
	else lv_obj_remove_state(rs, LV_STATE_CHECKED);
}

static void aud_status_done(char *reply, void *data) {
	if (strcmp(helper_reply_status(reply), "ok")) return;
	char was[32];
	snprintf(was, sizeof was, "%s", aud_out);
	bool knew = aud_known, was_direct = aud_direct, was_rate48 = aud_rate48;
	char playing[8][80]; // what's playing (of-audio's holder= lines): its units
	int n_playing = 0;
	aud_n = 0;
	aud_out[0] = aud_kind[0] = aud_mixer[0] = aud_mute[0] = 0;
	aud_direct = aud_rate48 = aud_rate_known = aud_alert = aud_alarms = aud_alarms_known = false;
	char *save = NULL;
	for (char *l = strtok_r(reply, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
		if (!strncmp(l, "card=", 5) && aud_n < AUD_CARDS_MAX) {
			struct aud_card *c = &aud_cards[aud_n];
			int at = 0;
			if (sscanf(l + 5, "%31s %7s %11s %n", c->id, c->kind, c->usbid, &at) == 3 && at) {
				snprintf(c->name, sizeof c->name, "%s", l + 5 + at);
				aud_n++;
			}
		} else if (!strncmp(l, "output=", 7)) snprintf(aud_out, sizeof aud_out, "%s", l + 7);
		else if (!strncmp(l, "kind=", 5)) snprintf(aud_kind, sizeof aud_kind, "%s", l + 5);
		else if (!strncmp(l, "mixer=", 6)) snprintf(aud_mixer, sizeof aud_mixer, "%s", l + 6);
		else if (!strncmp(l, "direct=", 7)) aud_direct = !strcmp(l + 7, "yes");
		else if (!strncmp(l, "alert=", 6)) aud_alert = !strcmp(l + 6, "yes");
		else if (!strncmp(l, "alarms=", 7)) { aud_alarms_known = true; aud_alarms = !strcmp(l + 7, "yes"); }
		else if (!strncmp(l, "mute=", 5)) snprintf(aud_mute, sizeof aud_mute, "%s", l + 5);
		else if (!strncmp(l, "managed=", 8)) aud_managed = !strcmp(l + 8, "yes");
		else if (!strncmp(l, "mixer_rate=", 11)) { aud_rate_known = true; aud_rate48 = !strcmp(l + 11, "48000"); }
		else if (!strncmp(l, "holder=", 7) && n_playing < 8) snprintf(playing[n_playing++], sizeof playing[0], "%s", l + 7);
	}
	// The sound going elsewhere, or another way (direct, the mixer's rate): an app of ours already playing goes
	// on the old way until it opens its sound again, so it's restarted (of-audio restarts the
	// system's services). Where it was: behind Settings, say, it comes back behind.
	if (knew && (strcmp(was, aud_out) || was_direct != aud_direct || was_rate48 != aud_rate48))
		for (int i = 0; i < n_playing; i++) {
			char id[64];
			if (sscanf(playing[i], "sprite-app-%63[^.].service", id) != 1) continue;
			for (int k = 0; k < apps_count(); k++) {
				struct sprite_app *a = apps_get(k);
				if (strcmp(a->id, id)) continue;
				apps_restart(a, sprite_foreground() != a);
			}
		}
	aud_known = true;
	// a DAC just plugged in and made the output (of-audio): say so, wherever we are
	if (knew && strcmp(was, aud_out) && !strcmp(aud_kind, "usb"))
		for (int i = 0; i < aud_n; i++)
			if (!strcmp(aud_cards[i].id, aud_out)) {
				char t[120];
				snprintf(t, sizeof t, STR_AUDIO_PLAYING_THROUGH, aud_card_name(&aud_cards[i]));
				show_toast(t, 3500);
			}
	aud_show();
	bar_aud_update();
	// an alarm ringing: its volume on the cards there are now (one that rang as Sprite started,
	// before this was known; or the output's changed), and, without of-audio's alert device, its
	// bell on the OpenFrame's own card too while the output's a DAC. Otherwise a volume never put back, back.
	if (ring_up) audio_alarm_extra(ring_extra_dev());
	if (ring_up) ring_status_came();
	al_ring_audio();
	ring_vols_leftover();
}

static void aud_refresh(void) { helper_request("audio-status\n", aud_status_done, NULL); }

static void aud_set_done(char *reply, void *data) {
	const char *st = helper_reply_status(reply);
	if (strcmp(st, "ok")) {
		lv_obj_t *card = dialog_open(NULL, STR_AUDIO_NOT_CHANGED, reason_text(st), true);
		dialog_button(card, STR_COMMON_OK, BUTTON_MAIN, dialog_cancel, NULL);
	}
	aud_refresh();
}

static void aud_choose(lv_event_t *e) {
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	if (i < 0 || i >= aud_n || !strcmp(aud_cards[i].id, aud_out)) return;
	char req[64];
	snprintf(req, sizeof req, "audio-set\noutput=%s\n", !strcmp(aud_cards[i].kind, "usb") ? aud_cards[i].usbid : "builtin");
	helper_request(req, aud_set_done, NULL);
}

static void aud_direct_changed(lv_event_t *e) {
	bool direct = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
	helper_request(direct ? "audio-set\ndirect=yes\n" : "audio-set\ndirect=no\n", aud_set_done, NULL);
}

static void aud_alarms_changed(lv_event_t *e) {
	bool on = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
	helper_request(on ? "audio-set\nalarms=yes\n" : "audio-set\nalarms=no\n", aud_set_done, NULL);
}

static void aud_rate_changed(lv_event_t *e) {
	bool on = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
	helper_request(on ? "audio-set\nmixer_rate=48000\n" : "audio-set\nmixer_rate=44100\n", aud_set_done, NULL);
}

// The volume, set as the slider moves (in-process: nothing's started for each step), and kept
// for the next start once it's let go. The control may not have the level asked for (audio.c),
// so what's shown is the level it took, and the slider goes to it once it's let go.
static void aud_slid(lv_event_t *e) {
	int v = (int)lv_slider_get_value(aud_slider);
	if (!audio_set_volume(aud_out, aud_mixer, v)) return;
	v = audio_volume(aud_out, aud_mixer);
	aud_now_show(v);
	bar_aud_icon(v);
}
static void aud_settle(void) {
	int v = audio_volume(aud_out, aud_mixer);
	if (v < 0) return;
	if (aud_slider) lv_slider_set_value(aud_slider, v, LV_ANIM_OFF);
	if (bar_vol_slider) lv_slider_set_value(bar_vol_slider, v, LV_ANIM_OFF);
	aud_now_show(v);
	bar_aud_icon(v);
}

// Kept for the next start once the slider's been left AUD_STORE_MS (a root process each time:
// not at every lift of a finger working it, see BL_SETTLE_MS)
#define AUD_STORE_MS 2000
static lv_timer_t *aud_store_timer;
static void aud_store_done(char *reply, void *data) {}
static void aud_store(lv_timer_t *t) {
	aud_store_timer = NULL;
	// not while an alarm has the levels (its volume, Playback down): stored, they'd come back after a power cut
	if (ring_busy()) { aud_store_timer = timer_once(aud_store, AUD_STORE_MS); return; }
	helper_request("audio-store\n", aud_store_done, NULL);
}
static void aud_released(lv_event_t *e) {
	aud_settle();
	timer_cancel(&aud_store_timer);
	aud_store_timer = timer_once(aud_store, AUD_STORE_MS);
}
static void aud_pressed(lv_event_t *e) { timer_cancel(&aud_store_timer); }

/* ---- the bar's speaker: the volume there, or Settings at Audio ---- */

static lv_timer_t *bar_vol_timer;

// Whether the OpenFrame sets the volume (mixed, with a volume control): then the speaker
// opens its slider. Otherwise (Direct to DAC, someone's own asound.conf) it opens Settings at
// Audio.
static bool aud_can_slide(void) { return aud_known && aud_managed && aud_n && !aud_direct && aud_mixer[0]; }

static void bar_vol_hide(void) {
	timer_cancel(&bar_vol_timer);
	if (bar_vol) lv_obj_add_flag(bar_vol, LV_OBJ_FLAG_HIDDEN);
}
static void bar_vol_timeout(lv_timer_t *t) { bar_vol_timer = NULL; bar_vol_hide(); }
static void bar_vol_later(void) {
	timer_cancel(&bar_vol_timer);
	bar_vol_timer = timer_once(bar_vol_timeout, BAR_VOL_MS);
}

// The speaker's waves: by the volume v while the OpenFrame sets it (none at 0, one under
// half, both from half), both otherwise (-1)
static void bar_aud_icon(int v) {
	if (!aud_box) return;
	int waves = v < 0 ? 2 : v == 0 ? 0 : v < 50 ? 1 : 2;
	lv_image_set_src(lv_obj_get_child(aud_box, 0), &speaker_img[waves]);
}

// After audio-status: the speaker shows while there's a sound card
static void bar_aud_update(void) {
	if (!aud_box) return;
	bool show = aud_known && aud_n > 0, was = !lv_obj_has_flag(aud_box, LV_OBJ_FLAG_HIDDEN);
	if (show) bar_aud_icon(aud_can_slide() ? audio_volume(aud_out, aud_mixer) : -1);
	show_if(aud_box, show);
	if (show != was) update_net(NULL); // (it lays out the bar's right-hand icons)
	if (!aud_can_slide()) bar_vol_hide();
}

// The slider, from beyond the clock and date up to the speaker
static void bar_vol_place(void) {
	lv_obj_update_layout(lv_obj_get_parent(bar_vol));
	int x0 = lv_obj_get_x(bar_left) + lv_obj_get_width(bar_left) + 16, x1 = lv_obj_get_x(aud_box) - 4;
	lv_obj_set_pos(bar_vol, x0, 0);
	lv_obj_set_width(bar_vol, x1 - x0);
	// the slider in the middle, with room either side for its knob held (BAR_VOL_ROOM): sized
	// here, not by a flex row, whose margins left the held knob clipped at the right end
	lv_obj_set_width(bar_vol_slider, x1 - x0 - 2 * BAR_VOL_ROOM);
	lv_obj_center(bar_vol_slider);
}

// ... opened, at the volume now
static void bar_vol_show(void) {
	int v = audio_volume(aud_out, aud_mixer);
	if (v >= 0) lv_slider_set_value(bar_vol_slider, v, LV_ANIM_OFF);
	bar_vol_place();
	lv_obj_remove_flag(bar_vol, LV_OBJ_FLAG_HIDDEN);
	lv_obj_move_foreground(bar_vol);
	bar_vol_later();
}

static void aud_box_clicked(lv_event_t *e) {
	if (aud_can_slide()) {
		if (lv_obj_has_flag(bar_vol, LV_OBJ_FLAG_HIDDEN)) bar_vol_show();
		else bar_vol_hide();
		return;
	}
	bar_vol_hide();
	bar_icon_tab(TAB_AUDIO);
}

// As Settings' slider does, which follows it (and kept for the next start the same way)
static void bar_vol_slid(lv_event_t *e) {
	int v = (int)lv_slider_get_value(bar_vol_slider);
	if (!audio_set_volume(aud_out, aud_mixer, v)) return;
	v = audio_volume(aud_out, aud_mixer);
	bar_aud_icon(v);
	if (aud_slider) lv_slider_set_value(aud_slider, v, LV_ANIM_OFF);
	aud_now_show(v);
}
static void bar_vol_pressed(lv_event_t *e) { timer_cancel(&bar_vol_timer); aud_pressed(e); }
static void bar_vol_released(lv_event_t *e) { aud_released(e); bar_vol_later(); }

// The volume changed elsewhere (an iPhone through Shairport Sync, amixer): the speaker's waves,
// and either slider that's showing, follow it, unless a finger's on that one. Looked at about
// four times a second while a slider shows, every two seconds otherwise (for the waves); not
// at all while nobody would see it.
#define VOL_WATCH_MS 250
#define VOL_IDLE_MS 2000
static void vol_watch(lv_timer_t *t) {
	static int last = -2;
	static uint32_t idle_at;
	bool bar_open = bar_vol && !lv_obj_has_flag(bar_vol, LV_OBJ_FLAG_HIDDEN);
	bool tab_open = visible && showing(page_settings) && settings_tab == TAB_AUDIO;
	if (!bar_open && !tab_open && lv_tick_elaps(idle_at) < VOL_IDLE_MS) return;
	idle_at = lv_tick_get();
	if (unseen() || !aud_can_slide()) return;
	int v = audio_volume(aud_out, aud_mixer);
	if (v < 0) return;
	if (v != last) bar_aud_icon(v);
	last = v;
	// each slider by its own value (one held while it changed catches up once it's let go)
	if (bar_open && !lv_obj_has_state(bar_vol_slider, LV_STATE_PRESSED) && lv_slider_get_value(bar_vol_slider) != v) lv_slider_set_value(bar_vol_slider, v, LV_ANIM_OFF);
	if (aud_slider && !lv_obj_has_state(aud_slider, LV_STATE_PRESSED) && lv_slider_get_value(aud_slider) != v) {
		lv_slider_set_value(aud_slider, v, LV_ANIM_OFF);
		aud_now_show(v);
	}
}

// The test sound (audio.c): its button says what's playing while it plays.
static lv_obj_t *aud_test_btn;
static lv_timer_t *aud_test_timer;
static void aud_test_tick(lv_timer_t *t) {
	int s = audio_test_state();
	static const char *says[] = { LV_SYMBOL_AUDIO "  " STR_AUDIO_TEST, LV_SYMBOL_AUDIO "  " STR_AUDIO_TEST_LEFT, LV_SYMBOL_AUDIO "  " STR_AUDIO_TEST_RIGHT,
				      LV_SYMBOL_AUDIO "  " STR_AUDIO_TEST_BOTH };
	set_text(lv_obj_get_child(aud_test_btn, 0), says[s > 0 ? s : 0]);
	if (s > 0) return;
	lv_timer_delete(aud_test_timer);
	aud_test_timer = NULL;
	if (s < 0) {
		audio_test_seen();
		show_toast(aud_direct ? STR_AUDIO_TEST_BUSY : STR_AUDIO_TEST_FAILED, 3500);
	}
}
static void aud_test_clicked(lv_event_t *e) {
	if (!audio_test_sound() || aud_test_timer) return;
	aud_test_timer = lv_timer_create(aud_test_tick, 100, NULL);
	aud_test_tick(NULL);
}

// A card coming or going (a DAC plugged in or out): of-audio's hotplug has a moment's work to
// do, then the tab, and the notice if the sound has moved to a DAC.
static void aud_later(lv_timer_t *t) { aud_refresh(); }
static void aud_watch(lv_timer_t *t) {
	static char seen[1024];
	static bool first = true;
	char now[1024] = "";
	FILE *f = fopen("/proc/asound/cards", "r");
	if (f) {
		size_t n = fread(now, 1, sizeof now - 1, f);
		now[n] = 0;
		fclose(f);
	}
	if (first) {
		first = false;
		snprintf(seen, sizeof seen, "%s", now);
		aud_refresh(); // what there is to begin with (no notice for it)
		return;
	}
	if (strcmp(now, seen)) {
		snprintf(seen, sizeof seen, "%s", now);
		lv_timer_t *l = lv_timer_create(aud_later, 2500, NULL);
		lv_timer_set_repeat_count(l, 1);
	}
}

/* ---- the OpenFrame's name: name.txt on OF-BOOT, through sprite-helper's name-set ---- */

static lv_obj_t *name_label, *name_host_label;

static void name_refresh(void) {
	if (!name_label) return;
	char name[260], host[72];
	sysinfo_name(name, sizeof name, host, sizeof host);
	set_text(name_label, name);
	// its name on the network (what the router lists), when that isn't just the name
	set_text(name_host_label, strcasecmp(name, host) ? host : "");
}

static void name_set_done(char *reply, void *data) {
	const char *st = helper_reply_status(reply);
	if (strcmp(st, "ok")) {
		lv_obj_t *card = dialog_open(NULL, STR_NAME_NOT_CHANGED, reason_text(st), true);
		dialog_button(card, STR_COMMON_OK, BUTTON_MAIN, dialog_cancel, NULL);
	} else show_toast(STR_NAME_RENAMED, 2500);
	name_refresh();
}

static void name_set_now(const char *name) {
	char req[260 + 16], n[260]; // (a name of 64 characters may be 256 bytes)
	// spaces at either end are no part of a name
	while (*name == ' ') name++;
	snprintf(n, sizeof n, "%s", name);
	for (size_t l = strlen(n); l && n[l - 1] == ' '; l--) n[l - 1] = 0;
	snprintf(req, sizeof req, "name-set\n%s\n", n);
	helper_request(req, name_set_done, NULL);
	show_page(page_settings);
}

static void name_clicked(lv_event_t *e) {
	char name[260], host[72];
	sysinfo_name(name, sizeof name, host, sizeof host);
	open_entry(ENTRY_DEVNAME, name);
}

static void ssh_off_clicked(lv_event_t *e) {
	lv_obj_t *card = dialog_open(NULL, STR_SSH_OFF_ASK,
				     STR_SSH_OFF_ASK_NOTE, true);
	dialog_button(card, STR_SSH_TURN_OFF, BUTTON_DANGER, ssh_off_go, NULL);
	dialog_button(card, STR_COMMON_CANCEL, BUTTON_OTHER, dialog_cancel, NULL);
}

/* ---- updates: the Updates tab (sprite-helper's update-* requests, of-update) ---- */

static lv_obj_t *upd_status_label, *upd_detail_label, *upd_note_label, *upd_now_btn, *upd_restart_btn, *upd_check_btn;
static lv_obj_t *upd_bar, *upd_buttons, *upd_list;
static lv_obj_t *upd_steps, *upd_step[4]; // under the bar while a run goes: its stages, ticked off
static bool upd_asking;
// When Check now or Update now was tapped: the helper answers before of-update has started, so
// until the status shows it running, or a look newer than the tap, it isn't taken as idle.
static time_t upd_requested;
static void show_if(lv_obj_t *o, bool show);
static char upd_listed[2048]; // what the list shows now, to redraw it only when that changes

// A part of the OpenFrame tier, by what it is, for its small print. openframe-sprite-support is
// built with openframe-scripts, at its version, and always goes in with it, so it's System too.
static const char *upd_part(const char *pkg) {
	if (!strcmp(pkg, "openframe-sprite")) return STR_UPD_PART_SPRITE;
	if (!strcmp(pkg, "openframe-scripts") || !strcmp(pkg, "openframe-sprite-support")) return STR_UPD_PART_SYSTEM;
	if (!strcmp(pkg, "openframe-crystalhd")) return STR_UPD_PART_CRYSTALHD;
	if (!strcmp(pkg, "openframe-resampler")) return STR_UPD_PART_RESAMPLER;
	if (!strncmp(pkg, "linux-image-", 12)) return STR_UPD_PART_KERNEL;
	return pkg;
}

// An app's package (ofapp-<id>) by the app's own name: its manifest's, if it's installed, else the Shop's, else its id
static const char *upd_app_name(const char *pkg) {
	const char *id = pkg + 6;
	for (int i = 0; i < apps_count(); i++) {
		struct sprite_app *a = apps_get(i);
		if (!a->gone && !strcmp(a->id, id)) return a->name;
	}
	const struct shop_app *s = shop_find(id);
	return s ? s->name : id;
}

static lv_obj_t *upd_small(const char *text) {
	lv_obj_t *l = lv_label_create(upd_list);
	lv_label_set_text(l, text);
	lv_obj_set_width(l, LV_PCT(100));
	lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(l, lv_color_hex(C_DIM), 0);
	return l;
}

static const char *no_epoch(const char *v) { const char *c = strchr(v, ':'); return c ? c + 1 : v; }

// openframe-sprite-support listed with openframe-scripts: left to System's row (see upd_part),
// rather than a second System at the same version. scripts_listed: openframe-scripts is there.
static bool upd_folded(const char *pkg, bool scripts_listed) {
	return scripts_listed && !strcmp(pkg, "openframe-sprite-support");
}

// A row of the list: a name, and on the right what it brings (or a tick once it's in).
static lv_obj_t *upd_row(const char *name, const char *what, bool done) {
	lv_obj_t *r = lv_obj_create(upd_list);
	lv_obj_remove_style_all(r);
	// as tall as a pressable row (row_pressable), so a row with nothing behind it (Debian's,
	// the firmware's restart) has its text as far below its heading as the others (a minimum
	// height instead put all the extra below the text)
	lv_obj_set_size(r, LV_PCT(100), ROW_H);
	lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(r, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *n = lv_label_create(r);
	lv_label_set_text(n, name);
	lv_obj_set_style_text_color(n, lv_color_hex(done ? C_DIM : C_TEXT), 0);
	lv_obj_t *v = lv_label_create(r);
	lv_label_set_text(v, done ? LV_SYMBOL_OK : what);
	lv_obj_set_style_text_color(v, lv_color_hex(done ? C_ACCENT : C_DIM), 0);
	if (!done) lv_obj_set_style_text_font(v, &lv_font_montserrat_16, 0);
	lv_obj_set_flex_grow(n, 1); // the name takes the room, so the rest sits at the right
	lv_obj_set_style_pad_column(r, 20, 0);
	return r;
}

/* ---- What's new: an update's notes (of-update news), from the Updates tab's rows ---- */

static lv_obj_t *news_body;
static char news_which[64]; // "openframe", "firmware", or an app's package

static void news_open(lv_event_t *e);

// The notes, for the row that was tapped: each of its parts (the OpenFrame's are Sprite, the
// System and the Kernel), its version, and what's new since the one in, by version.
static void news_done(char *reply, void *data) {
	const char *st = helper_reply_status(reply);
	lv_obj_clean(news_body);
	if (strcmp(st, "ok")) {
		lv_obj_t *l = lv_label_create(news_body);
		lv_label_set_text(l, strncmp(st, "error: ", 7) ? STR_COMMON_CANT_TELL : reason_text(st));
		return;
	}
	static char lines[256][200];
	int n = 0;
	char *save = NULL;
	for (char *l = strtok_r(reply, "\n", &save); l && n < 256; l = strtok_r(NULL, "\n", &save))
		snprintf(lines[n++], sizeof lines[0], "%s", l);
	bool any = false, scripts_listed = false;
	for (int i = 0; i < n; i++) scripts_listed |= !strncmp(lines[i], "part=openframe-scripts ", 23);
	for (int i = 0; i < n; i++) {
		char pkg[64], ver[48], tier[12];
		if (strncmp(lines[i], "part=", 5) || sscanf(lines[i] + 5, "%63s %47s %11s", pkg, ver, tier) != 3) continue;
		if (strcmp(news_which, "openframe") && strcmp(news_which, "firmware") ? strcmp(pkg, news_which) : strcmp(tier, news_which)) continue;
		if (!strncmp(pkg, "linux-image-openframe-", 22)) continue; // the kernel's metapackage
		if (upd_folded(pkg, scripts_listed)) continue;
		any = true;
		char head[128], up[64];
		const char *name = strcmp(tier, "openframe") ? (strcmp(tier, "firmware") ? (strncmp(pkg, "ofapp-", 6) ? pkg : upd_app_name(pkg)) : STR_UPD_FIRMWARE) : upd_part(pkg);
		snprintf(up, sizeof up, "%s", name);
		for (char *c = up; *c; c++) *c = (char)toupper((unsigned char)*c);
		snprintf(head, sizeof head, STR_UPD_NOTES_HEAD, up, no_epoch(ver));
		section(news_body, head);
		// its notes: news=<pkg>\t<version>\t<note>, newest first
		int notes = 0;
		for (int j = 0; j < n; j++) {
			if (strncmp(lines[j], "news=", 5)) continue;
			char *f1 = lines[j] + 5, *f2 = strchr(f1, '\t'), *f3 = f2 ? strchr(f2 + 1, '\t') : NULL;
			if (!f3 || (size_t)(f2 - f1) != strlen(pkg) || strncmp(f1, pkg, f2 - f1)) continue;
			// (not by version: only the last of a push is ever released, so the ones in between
			// would be versions nobody saw)
			char t[220];
			snprintf(t, sizeof t, "- %s", f3 + 1);
			lv_obj_t *l = lv_label_create(news_body);
			lv_label_set_text(l, t);
			lv_obj_set_width(l, LV_PCT(100));
			lv_obj_set_style_text_color(l, lv_color_hex(C_TEXT), 0);
			notes++;
		}
		if (!notes) {
			lv_obj_t *l = lv_label_create(news_body);
			lv_label_set_text(l, STR_UPD_NOTES_DEFAULT);
			lv_obj_set_style_text_color(l, lv_color_hex(C_TEXT), 0);
		}
	}
	if (!any) {
		lv_obj_t *l = lv_label_create(news_body);
		lv_label_set_text(l, STR_UPD_NOTES_NOTHING);
		lv_obj_set_style_text_color(l, lv_color_hex(C_DIM), 0);
	}
}

static void news_open(lv_event_t *e) {
	snprintf(news_which, sizeof news_which, "%s", (const char *)lv_event_get_user_data(e));
	lv_obj_clean(news_body);
	lv_obj_t *l = lv_label_create(news_body);
	lv_label_set_text(l, STR_UPD_LOADING);
	lv_obj_set_style_text_color(l, lv_color_hex(C_DIM), 0);
	show_page(page_news);
	lv_obj_scroll_to_y(page_news, 0, LV_ANIM_OFF);
	helper_request("update-news\n", news_done, NULL);
}

static void news_back(lv_event_t *e) {
	show_page(page_settings);
	refresh_settings(NULL);
}

static void build_news(lv_obj_t *scr) {
	page_news = list_page(scr);
	lv_obj_t *br = button_row(page_news);
	lv_obj_set_style_translate_x(br, BACK_X - CONTENT_X, 0); // the back button's place (BACK_X)
	back_button(br, STR_BACK_SETTINGS, news_back, NULL);
	news_body = lv_obj_create(page_news);
	lv_obj_remove_style_all(news_body);
	lv_obj_set_size(news_body, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(news_body, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(news_body, 8, 0);
	lv_obj_remove_flag(news_body, LV_OBJ_FLAG_SCROLLABLE);
}


// The updates waiting as the list shows them: a row for each firmware, each part of the
// OpenFrame's own (not the kernel's metapackage, which goes in with the kernel) and each app,
// and one for all of Debian's. So "3 updates waiting" over three rows, where of-update's
// pending= counts packages (a new kernel is two). *done: the rows that are in.
static int upd_rows(char items[][96], int n, int *done) {
	int rows = 0, in_rows = 0, deb = 0, deb_in = 0;
	bool scripts_listed = false;
	for (int i = 0; i < n; i++) scripts_listed |= !strncmp(items[i], "openframe-scripts ", 18);
	for (int i = 0; i < n; i++) {
		char p[64], v[48], tier[12];
		int in = 0;
		if (sscanf(items[i], "%63s %47s %11s %d", p, v, tier, &in) < 4) continue;
		if (!strcmp(tier, "debian")) { deb++; deb_in += in == 1; continue; }
		if (!strcmp(tier, "openframe") && !strncmp(p, "linux-image-openframe-", 22)) continue;
		if (upd_folded(p, scripts_listed)) continue;
		if (strcmp(tier, "firmware") && strcmp(tier, "openframe") && strcmp(tier, "apps")) continue;
		rows++;
		in_rows += in == 1 && strcmp(tier, "firmware"); // (firmware: flashed at the restart)
	}
	if (deb) { rows++; in_rows += deb_in == deb; }
	if (done) *done = in_rows;
	return rows;
}

// The updates waiting (of-update's item= lines: package, version, tier, done, old version), by
// tier: the firmware first, with what its restart will look like; then the OpenFrame's own as
// one row, its parts (the kernel too) in small print; then each app; then Debian's, together.
// firmware_pending: firmware already installed, to be flashed at the next restart.
static void upd_show_list(char items[][96], int n, bool firmware_pending) {
	// what's listed, to redraw only when it changes (bounded: strncat's room worked out as
	// size - length - 2 wrapped round once the buffer was nearly full, with ~35 waiting)
	char sig[sizeof upd_listed] = "";
	size_t at = 0;
	for (int i = 0; i < n && at < sizeof sig - 1; i++) {
		int w = snprintf(sig + at, sizeof sig - at, "%s;", items[i]);
		at = w < 0 ? at : at + (size_t)w < sizeof sig ? at + (size_t)w : sizeof sig - 1;
	}
	if (firmware_pending && at < sizeof sig - 1) snprintf(sig + at, sizeof sig - at, "fw");
	if (!strcmp(sig, upd_listed)) return;
	snprintf(upd_listed, sizeof upd_listed, "%s", sig);
	lv_obj_clean(upd_list);
	show_if(upd_list, n > 0 || firmware_pending);
	if (!n && !firmware_pending) return;
	struct { char pkg[64], ver[48], tier[12], old[48]; int done; } it[64];
	int m = 0;
	for (int i = 0; i < n && m < 64; i++) {
		strcpy(it[m].old, "none");
		if (sscanf(items[i], "%63s %47s %11s %d %47s", it[m].pkg, it[m].ver, it[m].tier, &it[m].done, it[m].old) >= 4) m++;
	}
	char t[160];
	// the firmware
	bool fw_shown = false;
	for (int i = 0; i < m; i++) {
		if (strcmp(it[i].tier, "firmware")) continue;
		section(upd_list, STR_UPD_HEAD_FIRMWARE);
		snprintf(t, sizeof t, STR_UPD_VERSION, no_epoch(it[i].ver));
		row_pressable(upd_row(t, "", false), news_open, "firmware"); // flashed at the restart, so never ticked here
		fw_shown = true;
	}
	if (firmware_pending && !fw_shown) {
		section(upd_list, STR_UPD_HEAD_FIRMWARE);
		upd_row(STR_UPD_FIRMWARE_WHEN, "", false);
		fw_shown = true;
	}
	if (fw_shown)
		upd_small(STR_UPD_FIRMWARE_NOTE);
	// the OpenFrame's own: a row a part (Sprite, System, Kernel...), its version at the right
	// and its notes behind the chevron
	static char part_pkgs[8][64]; // what their rows open (the list is redrawn, these stay)
	int n_parts = 0;
	// (System's row ticked once openframe-sprite-support, folded into it, is in as well)
	bool scripts_listed = false;
	int support_done = 1;
	for (int i = 0; i < m; i++) {
		scripts_listed |= !strcmp(it[i].pkg, "openframe-scripts");
		if (!strcmp(it[i].pkg, "openframe-sprite-support")) support_done = it[i].done;
	}
	for (int i = 0; i < m && n_parts < 8; i++) {
		if (strcmp(it[i].tier, "openframe")) continue;
		if (!strncmp(it[i].pkg, "linux-image-openframe-", 22)) continue; // the kernel's metapackage
		if (upd_folded(it[i].pkg, scripts_listed)) continue;
		if (!n_parts) section(upd_list, STR_UPD_HEAD_OPENFRAME);
		snprintf(part_pkgs[n_parts], sizeof part_pkgs[0], "%.63s", it[i].pkg);
		int done = it[i].done == 1 && !strcmp(it[i].pkg, "openframe-scripts") && support_done != 1 ? 0 : it[i].done;
		row_pressable(upd_row(upd_part(it[i].pkg), no_epoch(it[i].ver), done), news_open, part_pkgs[n_parts++]);
	}
	// apps
	bool apps = false;
	static char app_pkgs[32][64]; // what their rows open (the list is redrawn, these stay)
	int n_app_pkgs = 0;
	for (int i = 0; i < m; i++) {
		if (strcmp(it[i].tier, "apps")) continue;
		if (!apps) { section(upd_list, STR_UPD_HEAD_APPS); apps = true; }
		if (n_app_pkgs >= 32) continue;
		snprintf(app_pkgs[n_app_pkgs], sizeof app_pkgs[0], "%.63s", it[i].pkg);
		row_pressable(upd_row(strncmp(it[i].pkg, "ofapp-", 6) ? it[i].pkg : upd_app_name(it[i].pkg), no_epoch(it[i].ver), it[i].done),
			      news_open, app_pkgs[n_app_pkgs++]);
	}
	// Debian's
	char names[700] = "";
	int n_deb = 0, deb_done = 0;
	for (int i = 0; i < m; i++) {
		if (strcmp(it[i].tier, "debian")) continue;
		n_deb++;
		deb_done += it[i].done;
		size_t at = strlen(names);
		snprintf(names + at, sizeof names - at, "%s%.63s", at ? ", " : "", it[i].pkg);
	}
	if (n_deb) {
		section(upd_list, STR_UPD_HEAD_DEBIAN);
		snprintf(t, sizeof t, n_deb == 1 ? STR_UPD_PACKAGES_ONE : STR_UPD_PACKAGES, n_deb);
		upd_row(STR_UPD_DEBIAN, t, deb_done == n_deb);
		upd_small(names);
	}
	lv_obj_t *first = lv_obj_get_child(upd_list, 0); // (none if nothing listed has a row)
	if (first) lv_obj_set_style_margin_top(first, 0, 0);
}

// Busy (checking, downloading, installing): no buttons, as there's nothing to press; the
// status line says what's happening, the progress bar how far, and the bar's spinner that
// something is. Idle: the buttons again.
static void upd_busy(bool busy) {
	show_if(upd_buttons, !busy);
}

// A time for the Updates tab: the time today, "yesterday", or the date.
static void upd_when(long t, char *buf, size_t len) {
	time_t now = time(NULL), tt = t;
	struct tm a, b;
	localtime_r(&now, &a);
	localtime_r(&tt, &b);
	if (a.tm_year == b.tm_year && a.tm_yday == b.tm_yday)
		strftime(buf, len, clock_24 ? "%H:%M" : "%-I:%M %P", &b);
	else if (now - tt < 2 * 86400 && (a.tm_yday - b.tm_yday == 1 || (a.tm_yday == 0 && b.tm_mon == 11 && b.tm_mday == 31)))
		snprintf(buf, len, "yesterday");
	else strftime(buf, len, "%e %b", &b);
}

static void show_if(lv_obj_t *o, bool show) {
	if (show) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static void upd_started(char *reply, void *data);

/* ---- the update time: when the OpenFrame updates (and restarts, if one needs it), by the hour ---- */

static lv_obj_t *upd_time_label;  // the Updates tab's row
static int time_pick;             // the hour being picked (a stepper's)
static lv_obj_t *time_pick_label;

static void hour_text(char *buf, size_t len, int h) {
	if (clock_24) snprintf(buf, len, "%02d:00", h);
	else snprintf(buf, len, "%d%s", h % 12 ? h % 12 : 12, h < 12 ? "am" : "pm");
}

static void upd_hour_set(int h) {
	if (h < 0 || h > 23) return;
	upd_hour = h;
	if (!upd_time_label) return;
	char t[16];
	hour_text(t, sizeof t, h);
	set_text(upd_time_label, t);
}

static void upd_time_done(char *reply, void *data) {
	const char *st = helper_reply_status(reply);
	if (strcmp(st, "ok")) {
		lv_obj_t *card = dialog_open(NULL, STR_UPD_TIME_NOT_CHANGED, reason_text(st), true);
		dialog_button(card, STR_COMMON_OK, BUTTON_MAIN, dialog_cancel, NULL);
	}
}

static void upd_time_save_hour(int h) {
	if (h == upd_hour) return;
	char req[32];
	snprintf(req, sizeof req, "update-time %02d:00\n", h);
	upd_hour_set(h);
	helper_request(req, upd_time_done, NULL);
}

static void time_step(lv_event_t *e) {
	time_pick = (time_pick + (int)(intptr_t)lv_event_get_user_data(e) + 24) % 24;
	char t[16];
	hour_text(t, sizeof t, time_pick);
	lv_label_set_text(time_pick_label, t);
}

// [-] 3am [+], starting at the current time, in parent (a dialog's card, or a row).
static lv_obj_t *time_stepper(lv_obj_t *parent) {
	time_pick = upd_hour;
	lv_obj_t *r = button_row(parent);
	lv_obj_set_size(r, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
	lv_obj_set_flex_align(r, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(r, 8, 0);
	lv_obj_set_width(button(r, LV_SYMBOL_MINUS, BUTTON_OTHER, time_step, (void *)(intptr_t)-1), BUTTON_H + 8);
	time_pick_label = lv_label_create(r);
	lv_obj_set_width(time_pick_label, 96);
	lv_obj_set_style_text_align(time_pick_label, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_text_color(time_pick_label, lv_color_hex(C_TEXT), 0);
	char t[16];
	hour_text(t, sizeof t, time_pick);
	lv_label_set_text(time_pick_label, t);
	lv_obj_set_width(button(r, LV_SYMBOL_PLUS, BUTTON_OTHER, time_step, (void *)(intptr_t)1), BUTTON_H + 8);
	return r;
}

static void upd_time_save(lv_event_t *e) {
	dialog_close();
	upd_time_save_hour(time_pick);
}

static void upd_time_clicked(lv_event_t *e) {
	lv_obj_t *card = dialog_open(NULL, STR_UPD_TIME,
				     STR_UPD_TIME_ASK, true);
	lv_obj_t *st = time_stepper(card);
	lv_obj_set_width(st, LV_PCT(100));
	dialog_button(card, STR_COMMON_SAVE, BUTTON_MAIN, upd_time_save, NULL);
	dialog_button(card, STR_COMMON_CANCEL, BUTTON_OTHER, dialog_cancel, NULL);
}

// The progress bar: a percentage, or a segment sliding along it while there's nothing to measure.
#define UPD_NO_BAR (-2)
#define UPD_SLIDING (-1)
#define UPD_SLIDE_W 30   // the sliding segment, in percent of the bar

static void upd_slide(void *bar, int32_t v) {
	int s = v - UPD_SLIDE_W, e = v;
	lv_bar_set_start_value(bar, s < 0 ? 0 : s, LV_ANIM_OFF);
	lv_bar_set_value(bar, e > 100 ? 100 : e, LV_ANIM_OFF);
}

static void upd_bar_show(int progress) {
	show_if(upd_bar, progress != UPD_NO_BAR);
	bool sliding = lv_anim_get(upd_bar, upd_slide) != NULL;
	if (progress == UPD_SLIDING) {
		if (sliding) return;
		lv_bar_set_mode(upd_bar, LV_BAR_MODE_RANGE);
		lv_anim_t a;
		lv_anim_init(&a);
		lv_anim_set_var(&a, upd_bar);
		lv_anim_set_exec_cb(&a, upd_slide);
		lv_anim_set_values(&a, 0, 100 + UPD_SLIDE_W);
		lv_anim_set_duration(&a, 1400);
		lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
		lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
		lv_anim_start(&a);
		return;
	}
	if (sliding) {
		lv_anim_delete(upd_bar, upd_slide);
		lv_bar_set_mode(upd_bar, LV_BAR_MODE_NORMAL);
		lv_bar_set_start_value(upd_bar, 0, LV_ANIM_OFF);
		lv_bar_set_value(upd_bar, 0, LV_ANIM_OFF);
	}
	if (progress >= 0) lv_bar_set_value(upd_bar, progress, LV_ANIM_ON);
}

// The stages under the bar: those done ticked, the one going on marked, those to come faint. A check (kind=check) has only the first two. -1 hides them.
static void upd_steps_show(int stage, bool check_only) {
	show_if(upd_steps, stage >= 0);
	if (stage < 0) return;
	static const char *const names[4] = { STR_UPD_STEP_CHECK, STR_UPD_STEP_ORGANISE, STR_UPD_STEP_DOWNLOAD, STR_UPD_STEP_INSTALL };
	for (int i = 0; i < 4; i++) {
		show_if(upd_step[i], i < 2 || !check_only);
		char t[48];
		snprintf(t, sizeof t, "%s%s", i < stage ? LV_SYMBOL_OK "  " : i == stage ? LV_SYMBOL_BULLET "  " : "", names[i]);
		set_text(upd_step[i], t);
		lv_obj_set_style_text_color(upd_step[i], lv_color_hex(i == stage ? C_TEXT : C_DIM), 0);
		lv_obj_set_style_text_opa(upd_step[i], i > stage ? LV_OPA_50 : LV_OPA_COVER, 0);
	}
}

static void upd_status_done(char *reply, void *data) {
	upd_asking = false;
	const char *st = helper_reply_status(reply);
	if (!upd_status_label) return;
	if (strcmp(st, "ok")) {
		set_text(upd_status_label, strncmp(st, "error: ", 7) ? STR_COMMON_CANT_TELL : reason_text(st));
		set_text(upd_detail_label, "");
		show_if(upd_now_btn, false);
		show_if(upd_restart_btn, false);
		show_if(upd_check_btn, false);
		return;
	}
	char state[16] = "idle", result[16] = "", message[160] = "", restart[8] = "", firmware[12] = "", notice[200] = "", kind[8] = "";
	long last = 0, checked = 0, got = 0, size = 0;
	int percent = -1; // how far this state has got, where of-update can tell
	int pending = 0, n_items = 0, n_done = 0, n_partial = 0;
	char now_pkg[64] = "";
	static char items[64][96];
	char *save = NULL;
	for (char *l = strtok_r(reply, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
		if (!strncmp(l, "item=", 5) && n_items < 64) {
			snprintf(items[n_items], sizeof items[0], "%s", l + 5);
			// "package version tier in old": in is 1 once it's in
			char p[64], v[48], tier[12];
			int in = 0;
			if (sscanf(l + 5, "%63s %47s %11s %d", p, v, tier, &in) == 4) n_done += in == 1;
			n_items++;
		}
		else if (!strncmp(l, "got=", 4)) got = atol(l + 4);
		else if (!strncmp(l, "size=", 5)) size = atol(l + 5);
		else if (!strncmp(l, "partial=", 8)) n_partial = atoi(l + 8);
		else if (!strncmp(l, "now=", 4)) snprintf(now_pkg, sizeof now_pkg, "%s", l + 4);
		else if (!strncmp(l, "state=", 6)) snprintf(state, sizeof state, "%s", l + 6);
		else if (!strncmp(l, "kind=", 5)) snprintf(kind, sizeof kind, "%s", l + 5);
		else if (!strncmp(l, "percent=", 8)) percent = atoi(l + 8);
		else if (!strncmp(l, "result=", 7)) snprintf(result, sizeof result, "%s", l + 7);
		else if (!strncmp(l, "message=", 8)) snprintf(message, sizeof message, "%s", l + 8);
		else if (!strncmp(l, "notice=", 7)) snprintf(notice, sizeof notice, "%s", l + 7);
		else if (!strncmp(l, "restart=", 8)) snprintf(restart, sizeof restart, "%s", l + 8);
		else if (!strncmp(l, "firmware=", 9)) snprintf(firmware, sizeof firmware, "%s", l + 9);
		else if (!strncmp(l, "last=", 5)) last = atol(l + 5);
		else if (!strncmp(l, "checked=", 8)) checked = atol(l + 8);
		else if (!strncmp(l, "pending=", 8)) pending = atoi(l + 8);
		else if (!strncmp(l, "time=", 5)) upd_hour_set(atoi(l + 5));
		else if (!strncmp(l, "automatic=", 10) && !upd_auto_saving && (intptr_t)data == upd_auto_seq) upd_auto_set(strcmp(l + 10, "no") != 0);
	}
	bool idle = !strcmp(state, "idle"), needs_restart = !strcmp(restart, "yes"), failed = !strcmp(result, "failed");
	if (upd_requested) {
		time_t now = time(NULL);
		if (!idle || checked >= upd_requested || last >= upd_requested || now - upd_requested > 20)
			upd_requested = 0;          // it's started, it's done, or it never will
		else {
			upd_busy(true);             // not started yet: still as tapped
			upd_bar_show(UPD_SLIDING);
			upd_steps_show(-1, false);
			return;
		}
	}
	char t[96] = "", d[48] = "", w[24];
	uint32_t colour = C_TEXT;
	// The bar: a percentage while there's something to measure; UPD_SLIDING while it's busy
	// with nothing to measure yet (looking, planning, a download not begun); UPD_NO_BAR idle.
	int progress = UPD_NO_BAR;
	int stage = !strcmp(state, "checking") ? 0 : !strcmp(state, "preparing") ? 1 : !strcmp(state, "downloading") ? 2 : !strcmp(state, "installing") ? 3 : -1;
	if (!strcmp(state, "checking")) { snprintf(t, sizeof t, STR_UPD_CHECKING); progress = percent > 0 ? percent : UPD_SLIDING; }
	else if (!strcmp(state, "preparing")) { snprintf(t, sizeof t, STR_UPD_PREPARING); progress = UPD_SLIDING; }
	else if (!strcmp(state, "downloading")) {
		snprintf(t, sizeof t, STR_UPD_DOWNLOADING);
		progress = UPD_SLIDING;
		if (size > 0 && got > 0) {
			progress = (int)((long long)got * 100 / size); // (long is 32-bit here: past 21 MB it overflowed)
			if (size >= 1024 * 1024) snprintf(d, sizeof d, STR_UPD_MB_OF, got / 1048576.0, size / 1048576.0);
			else snprintf(d, sizeof d, STR_UPD_KB_OF, got / 1024, size / 1024);
		}
	} else if (!strcmp(state, "installing") && !strcmp(kind, "restore")) {
		// the apps it had before a reinstall from a USB stick, going back in (restore): not an
		// update, so no steps under the bar
		// (by its name if that's known: not yet installed, it's the Shop's, once that's been opened)
		const char *name = !strncmp(now_pkg, "ofapp-", 6) ? upd_app_name(now_pkg) : NULL;
		if (name && strcmp(name, now_pkg + 6)) snprintf(t, sizeof t, STR_UPD_RESTORING_PKG, name);
		else snprintf(t, sizeof t, STR_UPD_RESTORING);
		progress = UPD_SLIDING;
		stage = -1;
	} else if (!strcmp(state, "installing") && n_items > 0 && n_done == n_items) {
		// all in: unattended-upgrades tidies up for a few seconds more (what it left behind)
		snprintf(t, sizeof t, STR_UPD_FINISHING);
		progress = 100;
	} else if (!strcmp(state, "installing")) {
		// what's going in, by name; before the first, apt gets ready
		if (now_pkg[0]) {
			const char *name = !strncmp(now_pkg, "openframe-", 10) || !strncmp(now_pkg, "linux-image-", 12) ? upd_part(now_pkg)
					   : !strncmp(now_pkg, "ofapp-", 6) ? upd_app_name(now_pkg) : now_pkg;
			snprintf(t, sizeof t, STR_UPD_INSTALLING_PKG, name);
		} else if (!n_done) snprintf(t, sizeof t, STR_UPD_INSTALLING_READY);
		else snprintf(t, sizeof t, STR_UPD_INSTALLING);
		progress = UPD_SLIDING;
		if (percent > 0) progress = percent; // apt's own count, across everything it's doing
		else if (n_items > 0) {
			// (an older of-update: from the list) an unpacked one, not yet configured, is half in: so even one update moves
			int p = (n_done * 2 + n_partial) * 50 / n_items;
			if (p > 0) progress = p;
		}
		if (n_items > 0) {
			int rows_in, rows = upd_rows(items, n_items, &rows_in);
			if (rows > 0) snprintf(d, sizeof d, STR_UPD_N_OF, rows_in, rows); // as the list shows them
		}
	}
	else if (needs_restart) { snprintf(t, sizeof t, STR_UPD_RESTART_TO_FINISH); colour = C_WARN; }
	else if (failed) { snprintf(t, sizeof t, STR_UPD_FAILED); colour = C_WARN; }
	else if (pending > 0) {
		int rows = n_items ? upd_rows(items, n_items, NULL) : pending; // (an older of-update: no items)
		if (rows < 1) rows = pending;
		snprintf(t, sizeof t, rows == 1 ? STR_UPD_ONE_WAITING : STR_UPD_N_WAITING, rows);
	}
	else if (last || checked) snprintf(t, sizeof t, STR_UPD_UP_TO_DATE);
	else snprintf(t, sizeof t, STR_UPD_NOT_CHECKED);
	if (idle) {
		long when = failed ? checked : last > checked ? last : checked;
		if (when) { upd_when(when, w, sizeof w); snprintf(d, sizeof d, "%s %s", failed || last < checked ? "checked" : "updated", w); }
	}
	set_text(upd_status_label, t);
	lv_obj_set_style_text_color(upd_status_label, lv_color_hex(colour), 0);
	set_text(upd_detail_label, d);
	// what went wrong, as of-update put it, with a capital; or, all being well, apps it had to
	// remove to finish an update (for a fortnight), so a tile gone isn't a mystery
	const char *why = idle && failed && message[0] ? message : idle && notice[0] ? notice : NULL;
	if (why) {
		char m[208];
		snprintf(m, sizeof m, "%s.", why);
		m[0] = (char)toupper((unsigned char)m[0]);
		set_text(upd_note_label, m);
		lv_obj_set_style_text_color(upd_note_label, lv_color_hex(why == message ? C_WARN : C_DIM), 0);
		show_if(upd_note_label, true);
	} else show_if(upd_note_label, false);
	// a new stage starts its bar from nothing, rather than sliding back from the last one's end
	static int last_stage = -1;
	if (stage != last_stage && progress >= 0) lv_bar_set_value(upd_bar, 0, LV_ANIM_OFF);
	last_stage = stage;
	upd_bar_show(progress);
	upd_steps_show(stage, !strcmp(kind, "check"));
	upd_show_list(items, idle && needs_restart ? 0 : n_items, !strcmp(firmware, "pending"));
	upd_busy(!idle);
	if (!idle) return;
	// After an update that didn't work, its button again, to try again: with nothing waiting
	// too, as when an earlier update was left half done (of-update finishes it), so it can
	// always be put right from here, without a command line.
	show_if(upd_now_btn, (pending > 0 || failed) && !needs_restart);
	set_text(lv_obj_get_child(upd_now_btn, 0), failed ? LV_SYMBOL_REFRESH "  " STR_COMMON_TRY_AGAIN : LV_SYMBOL_DOWNLOAD "  " STR_UPD_UPDATE_NOW);
	show_if(upd_restart_btn, needs_restart);
	show_if(upd_check_btn, true);
}

static void upd_refresh(void) {
	if (!upd_status_label || upd_asking) return;
	upd_asking = true;
	helper_request("update-status\n", upd_status_done, (void *)upd_auto_seq);
}

static void upd_started(char *reply, void *data) {
	const char *st = helper_reply_status(reply);
	if (strcmp(st, "ok")) {
		upd_requested = 0; // it won't start: back to the buttons
		late_dialog(STR_UPD_COULDNT_START, reason_text(st));
	}
	upd_refresh();
	update_net(NULL); // the bar's spinner now, not at its next look
}

// The Automatic updates switch: into updates.txt through the helper (of-update set-auto); back as it was if that fails
static void upd_auto_done(char *reply, void *data) {
	bool on = (intptr_t)data;
	const char *st = reply ? helper_reply_status(reply) : "error: helper.not_running";
	upd_auto_saving = false;
	upd_auto_seq++;
	if (strcmp(st, "ok")) {
		upd_auto_set(!on);
		late_dialog(STR_UPD_AUTO_NOT_CHANGED, reason_text(st));
	}
}
static void upd_auto_switched(lv_event_t *e) {
	bool on = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
	upd_auto_set(on);
	upd_auto_saving = true;
	upd_auto_seq++;
	helper_request(on ? "update-auto yes\n" : "update-auto no\n", upd_auto_done, (void *)(intptr_t)on);
}

static void upd_check_clicked(lv_event_t *e) {
	set_text(upd_status_label, STR_UPD_CHECKING);
	set_text(upd_detail_label, "");
	upd_busy(true);
	upd_bar_show(UPD_SLIDING);
	upd_requested = time(NULL);
	helper_request("update-check\n", upd_started, NULL);
}

static void upd_now_clicked(lv_event_t *e) {
	set_text(upd_status_label, STR_UPD_CHECKING);
	set_text(upd_detail_label, "");
	upd_busy(true);
	upd_bar_show(UPD_SLIDING);
	upd_requested = time(NULL);
	helper_request("update-now\n", upd_started, NULL);
}

// Settings: tabs down the left (a rail), the chosen tab's settings on the right. Each panel
// fits without scrolling as things stand; if one grows past the screen, it scrolls on its own.

static void settings_show_tab(int t) {
	settings_tab = t;
	for (int i = 0; i < N_TABS; i++) {
		if (i == t) {
			lv_obj_remove_flag(tab_panel[i], LV_OBJ_FLAG_HIDDEN);
			lv_obj_add_state(tab_btn[i], LV_STATE_CHECKED);
		} else {
			lv_obj_add_flag(tab_panel[i], LV_OBJ_FLAG_HIDDEN);
			lv_obj_remove_state(tab_btn[i], LV_STATE_CHECKED);
		}
		lv_obj_set_style_text_color(tab_icon[i], lv_color_hex(i == t ? C_ACCENT : C_TEXT), 0);
	}
	lv_obj_scroll_to_y(tab_panel[t], 0, LV_ANIM_OFF);
	if (t == TAB_UPDATES) upd_refresh();
	if (t == TAB_AUDIO) aud_refresh();
	if (t == TAB_DISPLAY) { bl_limits_ask(); saver_show(); }
	if (t == TAB_NETWORK && wifi_status_label) wifi_refresh(); // (polled only while it shows)
	if (t == TAB_ABOUT) about_show(); // (and polled only while it shows)
	if (t == TAB_SERVICES) services_show();
}

static void tab_clicked(lv_event_t *e) { settings_show_tab((int)(intptr_t)lv_event_get_user_data(e)); }

// A tab in a rail (Settings', the Shop's): its glyph and name, the whole row pressable. The chosen one is a lighter box (white at 10%) with its glyph in the accent colour; a press is white at 20%, as everywhere. *icon gets the glyph's label.
static lv_obj_t *rail_tab(lv_obj_t *rail, const char *glyph, const char *name, lv_event_cb_t cb, void *data, lv_obj_t **icon) {
	lv_obj_t *b = lv_obj_create(rail);
	lv_obj_remove_style_all(b);
	lv_obj_set_size(b, LV_PCT(100), TAB_H);
	lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(b, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_hor(b, 14, 0);
	lv_obj_set_style_pad_column(b, 14, 0);
	lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_style_bg_color(b, lv_color_white(), LV_STATE_CHECKED);
	lv_obj_set_style_bg_opa(b, LV_OPA_10, LV_STATE_CHECKED);
	lv_obj_set_style_bg_color(b, lv_color_white(), LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(b, LV_OPA_20, LV_STATE_PRESSED);
	rounded(b);
	*icon = lv_label_create(b);
	lv_label_set_text(*icon, glyph);
	lv_obj_set_style_text_font(*icon, &sprite_ui_24, 0);
	lv_obj_t *l = lv_label_create(b);
	lv_label_set_text(l, name);
	lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
	lv_obj_set_style_text_color(l, lv_color_hex(C_TEXT), 0);
	lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, data);
	return b;
}

static lv_obj_t *settings_tab_new(lv_obj_t *rail, int t, const char *glyph, const char *name) {
	tab_btn[t] = rail_tab(rail, glyph, name, tab_clicked, (void *)(intptr_t)t, &tab_icon[t]);
	if (settings_tab_first < 0) settings_tab_first = t; // whichever's put first
	return tab_btn[t];
}

// A rail's panel (Settings', the Shop's), right of the rail: a column sprite scrolls.
static lv_obj_t *panel_new(lv_obj_t *page) {
	lv_obj_t *p = lv_obj_create(page);
	lv_obj_remove_style_all(p);
	lv_obj_set_size(p, SPRITE_W - RAIL_W, SPRITE_H - BAR_H);
	lv_obj_set_pos(p, RAIL_W, 0);
	lv_obj_set_flex_flow(p, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_left(p, CONTENT_X - 8, 0);
	lv_obj_set_style_pad_right(p, CONTENT_X, 0);
	lv_obj_set_style_pad_top(p, BACK_TOP, 0); // (level with the rail's Home)
	lv_obj_set_style_pad_bottom(p, PILL_ROOM, 0); // scrolled to its end, clear of the home pill
	lv_obj_set_style_pad_row(p, ROW_GAP, 0);
	lv_obj_set_scroll_dir(p, LV_DIR_VER);
	lv_obj_set_scrollbar_mode(p, LV_SCROLLBAR_MODE_OFF);
	return p;
}

static lv_obj_t *settings_panel_new(int t) { return tab_panel[t] = panel_new(page_settings); }

/* ---- the screensaver and display sleep: after a while untouched, the screensaver
   (screensaver.c), then the screen off (of-backlight sleep); a touch lights the screen again
   (at the screensaver, if it went off from it) or ends the screensaver, and goes no further
   (main.c) ---- */

static const int idle_steps[] = { 0, 1, 2, 5, 10, 15, 30, 60 }; // minutes; 0: never
static int ss_min = 10, sleep_min = 30; // the defaults, till interface.txt says otherwise: the flip clock after 10 minutes and the screen off after 30, so both are found without being told about
static bool sleeping;
static char saver_id[64]; // the screensaver app chosen (interface.txt's saver=), or "": the flip clock
static bool np_on = true; // Now Playing in place of the screensaver while something plays, and by itself as it starts (interface.txt's nowplaying=, yes unless no)
static lv_obj_t *np_hint; // (under its switch, in Display)

static bool saver_np(void) { return np_on; }
static lv_obj_t *saver_head, *saver_list;

static struct sprite_app *saver_app(void) {
	for (int i = 0; saver_id[0] && i < apps_count(); i++) {
		struct sprite_app *a = apps_get(i);
		if ((a->saver || a->saver_too) && !a->gone && !strcmp(a->id, saver_id)) return a;
	}
	return NULL;
}

// A row for one of them: its name, and its time with a stepper, kept as key in interface.txt
struct idle_row { const char *key; int *min; lv_obj_t *label; };
static struct idle_row idle_rows[] = { { "screensaver", &ss_min, NULL }, { "sleep", &sleep_min, NULL } };

static void idle_text(char *o, size_t n, int m) {
	if (!m) snprintf(o, n, STR_DISPLAY_SLEEP_NEVER);
	else if (m == 60) snprintf(o, n, STR_DISPLAY_SLEEP_HOUR);
	else snprintf(o, n, STR_DISPLAY_SLEEP_MIN, m);
}

static void idle_step(lv_event_t *e) {
	intptr_t u = (intptr_t)lv_event_get_user_data(e); // the row's index * 2, +1 for later
	struct idle_row *r = &idle_rows[u / 2];
	int d = u % 2 ? 1 : -1, i = 0, n = sizeof idle_steps / sizeof idle_steps[0];
	while (i < n - 1 && idle_steps[i] != *r->min) i++;
	i += d;
	if (i < 0) i = 0;
	if (i > n - 1) i = n - 1;
	*r->min = idle_steps[i];
	char t[24];
	idle_text(t, sizeof t, *r->min);
	set_text(r->label, t);
	snprintf(t, sizeof t, "%d", *r->min);
	settings_set(r->key, t);
}

// Off in the dark, by automatic brightness (of-backlight, from the light sensor, not
// Sprite's display sleep): a touch lights it for a glance, at the lowest, rather than tapping
// what's on the dark screen. of-backlight holds it 15 s from the last ask, so it's asked
// again every 5 s while the screen's being used, and goes dark about 30 s after the last touch.
#define GLANCE_IDLE_MS 15000
#define GLANCE_REPEAT_MS 5000
#define GLANCE_HOLD_MS 15000 // of-backlight's
static bool glancing;
static uint32_t glance_asked;

// Dark by automatic brightness only: at a level of 0 set by hand, or with of-backlight's service not there (so nothing could light it for a glance), a touch goes through as ever, rather than every touch being swallowed for good
bool shell_dark(void) { return !sleeping && sysinfo_backlight() == 0 && sysinfo_backlight_auto(); }

static bool glance(void) {
	glancing = true;
	glance_asked = lv_tick_get();
	if (sysinfo_backlight_request("glance")) return true;
	glancing = false;
	return false;
}

// Once a second: the screensaver once it's been left ss_min untouched, the screen off once
// sleep_min, unless something asks it not to (a video playing) or the calibration's screen
// is up. Asleep only if of-backlight's service takes it: without one the screen stays on, and
// a touch isn't swallowed.
static void np_pending_check(void);
static void saver_begin(void);
static void idle_tick(lv_timer_t *t) {
	// Asleep: asked again each minute (of-backlight takes a repeat as nothing), so a service
	// that's been restarted awake, or missed it, has the screen off again
	static uint32_t asked;
	if (ring_up) return; // (an alarm ringing keeps the screen lit itself: see ring_tick)
	if (sleeping) {
		if (lv_tick_elaps(asked) >= 60000) {
			asked = lv_tick_get();
			sysinfo_backlight_request("sleep");
		}
		return;
	}
	asked = lv_tick_get();
	// A glance: asked again while the screen's used (any touch, the lit screen's included),
	// till the dark has it again, or the room's light enough for it to stay on anyway
	if (glancing) {
		uint64_t idle = sprite_idle_ms();
		// (dark only once of-backlight's had time to light it: it takes the ask on its next pass)
		if ((shell_dark() && lv_tick_elaps(glance_asked) >= 3000) || idle >= GLANCE_IDLE_MS + GLANCE_HOLD_MS) glancing = false;
		else if (idle < GLANCE_IDLE_MS && lv_tick_elaps(glance_asked) >= GLANCE_REPEAT_MS) glance();
	}
	np_pending_check();
	if (cal || tp_up() || sprite_sleep_inhibited()) return; // (not over the test patterns, which are being looked at)
	uint64_t idle = sprite_idle_ms();
	// (not while the app chosen as the screensaver is the one on screen, unless it shows something else as the screensaver (screensaver.args=): it's showing already, and ending the screensaver would close it)
	struct sprite_app *app = saver_app();
	if (ss_min && !sleeping && !screensaver_active() && !sprite_saver_fading() && idle >= (uint64_t)ss_min * 60000 &&
	    !(app && app == sprite_foreground() && !app->saver_told)) {
		bar_vol_hide();
		pull_dismiss();
		// An app (unless Now Playing's to show in its place): what's showing fades to black first, and the app comes up from it
		if (app && !(saver_np() && nowplaying_active())) sprite_saver_fade(saver_begin);
		else saver_begin();
	}
	if (sleep_min && !sleeping && idle >= (uint64_t)sleep_min * 60000) sleep_now();
}

// The screensaver up: the flip clock, and over it Now Playing while something plays, or else the app chosen, once it shows.
// Now Playing opened from the bar's note goes first when it isn't to be the screensaver: the one chosen comes in its place
static void saver_begin(void) {
	if (!saver_np()) nowplaying_close();
	screensaver_start();
	if (saver_np()) nowplaying_saver(true);
	if (!nowplaying_shown()) sprite_saver_start(saver_app());
}

// The screen off now (display sleep, or Screen off in the pull-down), if of-backlight's service
// takes it. What's showing stays, so the screen lights again on it as it was. Once the
// backlight's out (its fade, once of-backlight has the ask), nothing's drawn for the dark: the
// screensaver app's held still, its picture left up, and Now Playing's clock stops
#define SLEEP_SETTLE_MS 1500
static lv_timer_t *sleep_settle;
static void slept(lv_timer_t *t) {
	sleep_settle = NULL; // (a timer that runs once, gone after this)
	if (!sleeping) return;
	sprite_saver_pause(true);
	nowplaying_asleep(true);
}
static bool sleep_now(void) {
	if (sleeping || !sysinfo_backlight_request("sleep")) return false;
	sleeping = true;
	sprite_set_asleep(true);
	bar_vol_hide();
	pull_dismiss();
	if (sleep_settle) lv_timer_delete(sleep_settle);
	sleep_settle = lv_timer_create(slept, SLEEP_SETTLE_MS, NULL);
	lv_timer_set_repeat_count(sleep_settle, 1);
	return true;
}

static void np_woken(void);

// A touch on the dark screen. Asleep (display sleep): it lights again on what it went off
// showing, as it was: the screensaver, if it was up (the touch is a glance at it: another ends
// it), its app let go on first; Now Playing, its clock put right first; else whatever was
// showing. A screensaver app that's gone meanwhile is started again, black till it shows rather
// than the flip clock it covers. Off in the dark: lit for a glance. True if the touch is taken
// for that (false: dark, but nothing could light it, so it goes through).
bool shell_wake(void) {
	if (!sleeping) {
		if (!glance()) return false;
		np_woken();
		return true;
	}
	sleeping = false;
	if (sleep_settle) {
		lv_timer_delete(sleep_settle);
		sleep_settle = NULL;
	}
	// what's to show, ready before the light comes up (Now Playing put up for a session that started meanwhile, at once while it's still asleep)
	sprite_saver_pause(false);
	np_woken();
	nowplaying_asleep(false);
	if (screensaver_active() && !nowplaying_shown()) sprite_saver_resume(saver_app());
	sprite_request_frame();
	sysinfo_backlight_request("wake");
	// of-backlight takes a wake in the dark as a glance, so it's asked again while the screen's used, as for one
	glancing = true;
	glance_asked = lv_tick_get();
	return true;
}

void shell_screensaver_tap(void) {
	sprite_saver_end();
	screensaver_stop();
	nowplaying_close();
}

// Now Playing's come up over the screensaver, or gone: a screensaver app stops meanwhile (it
// would only be hidden under it, and costs the CPU), and starts again once it's gone
void shell_nowplaying_shown(bool shown) {
	if (!screensaver_active() || sleeping) return;
	if (shown) sprite_saver_end();
	else sprite_saver_start(saver_app());
}

// Something's started or stopped playing (nowplaying.c): the bar's note shows while it does.
// As it starts, Now Playing comes up by itself (closing again as it ends) if the OpenFrame's
// been left alone a while and Now Playing is its screensaver, unless something's holding the
// screen awake (a video), or an app's showing and the screensaver's set never to cover it (a
// radio amateur's HamClock, say). With the screen off, or dark, it stays so, and the touch
// that lights it shows Now Playing.
#define NP_AUTO_IDLE_MS 30000
static bool np_pending;

// Whether it may come up by itself now: the switch on, not calibrating, nothing holding the screen awake, and no app showing that the screensaver's set never to cover
static bool np_auto_ok(void) {
	return saver_np() && !cal && !sprite_sleep_inhibited() && !(sprite_foreground() && !ss_min);
}

static void np_started(void) {
	np_pending = false;
	if (!np_auto_ok() || screensaver_active() || ring_up) return; // (the screensaver shows it already; nothing over an alarm)
	if (sleeping || shell_dark()) { np_pending = true; return; }
	if (sprite_idle_ms() < NP_AUTO_IDLE_MS) return;
	bar_vol_hide();
	pull_dismiss();
	nowplaying_open();
}

// (the screen lit by itself, the room lighter, before a touch: the moment's gone, and it's left to the screensaver)
static void np_pending_check(void) {
	if (np_pending && !sleeping && !shell_dark()) np_pending = false;
}

static void np_woken(void) {
	if (np_pending && nowplaying_active() && !screensaver_active() && np_auto_ok()) nowplaying_open();
	np_pending = false;
}

void shell_nowplaying_changed(void) {
	if (!np_box) return;
	bool on = nowplaying_active();
	if (on == !lv_obj_has_flag(np_box, LV_OBJ_FLAG_HIDDEN)) return;
	if (on) lv_obj_remove_flag(np_box, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(np_box, LV_OBJ_FLAG_HIDDEN);
	update_net(NULL);
	if (on) np_started();
	else np_pending = false;
}

bool shell_clock_24(void) { return clock_24; }

static bool unseen(void) { return sleeping || screensaver_active(); }

// The rows in Display's brightness section: each its time, with a stepper
// The keyboard's layout: what a keyboard plugged in types, in apps and in Sprite, interface.txt's keyboard= (an xkb layout), UK unless chosen; a stepper, as the screensaver's times
static const struct { const char *code, *name; } kb_layouts[] = {
	{ "gb", STR_KB_GB }, { "us", STR_KB_US }, { "ie", STR_KB_IE }, { "de", STR_KB_DE }, { "fr", STR_KB_FR },
	{ "es", STR_KB_ES }, { "it", STR_KB_IT }, { "nl", STR_KB_NL }, { "pt", STR_KB_PT }, { "se", STR_KB_SE },
	{ "no", STR_KB_NO }, { "dk", STR_KB_DK }, { "fi", STR_KB_FI }, { "ch", STR_KB_CH }, { "be", STR_KB_BE },
};
#define N_KB (int)(sizeof kb_layouts / sizeof kb_layouts[0])
static int kb_i;
static lv_obj_t *kb_label;

static void kb_step(lv_event_t *e) {
	int was = kb_i;
	kb_i += lv_event_get_user_data(e) ? 1 : -1;
	if (kb_i < 0) kb_i = 0;
	if (kb_i > N_KB - 1) kb_i = N_KB - 1;
	if (kb_i == was) return; // (at an end: nothing to change or save)
	set_text(kb_label, kb_layouts[kb_i].name);
	sprite_set_keyboard(kb_layouts[kb_i].code);
	settings_set("keyboard", kb_i ? kb_layouts[kb_i].code : ""); // (UK, the first, is the default: empty)
}

static void kb_build(lv_obj_t *parent) {
	const char *v = settings_get("keyboard");
	kb_i = 0;
	for (int i = 0; v && i < N_KB; i++)
		if (!strcmp(v, kb_layouts[i].code)) kb_i = i;
	sprite_set_keyboard(kb_layouts[kb_i].code);
	section(parent, STR_DISPLAY_HEAD_KEYBOARD);
	lv_obj_t *r = lv_obj_create(parent);
	lv_obj_remove_style_all(r);
	lv_obj_set_size(r, LV_PCT(100), ROW_H);
	lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(r, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_right(r, BL_SLIDER_H / 2 + SLIDER_KNOB_PAD, 0);
	lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *l = lv_label_create(r);
	lv_label_set_text(l, STR_DISPLAY_KEYBOARD);
	lv_obj_set_style_text_color(l, lv_color_hex(C_TEXT), 0);
	lv_obj_t *st = button_row(r);
	lv_obj_set_size(st, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
	lv_obj_set_flex_align(st, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(st, 8, 0);
	lv_obj_set_width(button(st, LV_SYMBOL_MINUS, BUTTON_OTHER, kb_step, NULL), BUTTON_H + 8);
	kb_label = lv_label_create(st);
	lv_obj_set_width(kb_label, 128);
	lv_obj_set_style_text_align(kb_label, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_text_color(kb_label, lv_color_hex(C_TEXT), 0);
	lv_label_set_text(kb_label, kb_layouts[kb_i].name);
	lv_obj_set_width(button(st, LV_SYMBOL_PLUS, BUTTON_OTHER, kb_step, (void *)1), BUTTON_H + 8);
}

static void idle_build(lv_obj_t *parent) {
	const char *names[] = { STR_DISPLAY_SCREENSAVER, STR_DISPLAY_SLEEP };
	for (int k = 0; k < 2; k++) {
		struct idle_row *ir = &idle_rows[k];
		const char *v = settings_get(ir->key);
		if (v)
			for (size_t i = 0; i < sizeof idle_steps / sizeof idle_steps[0]; i++)
				if (atoi(v) == idle_steps[i]) *ir->min = idle_steps[i];
		lv_obj_t *r = lv_obj_create(parent);
		lv_obj_remove_style_all(r);
		lv_obj_set_size(r, LV_PCT(100), ROW_H);
		lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(r, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_pad_right(r, BL_SLIDER_H / 2 + SLIDER_KNOB_PAD, 0); // its end under Auto's switch, as the others
		lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_t *l = lv_label_create(r);
		lv_label_set_text(l, names[k]);
		lv_obj_set_style_text_color(l, lv_color_hex(C_TEXT), 0);
		lv_obj_t *st = button_row(r);
		lv_obj_set_size(st, LV_SIZE_CONTENT, LV_SIZE_CONTENT); // (packed from its start: the row puts it at the right)
		lv_obj_set_flex_align(st, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_pad_column(st, 8, 0);
		lv_obj_set_width(button(st, LV_SYMBOL_MINUS, BUTTON_OTHER, idle_step, (void *)(intptr_t)(k * 2)), BUTTON_H + 8);
		ir->label = lv_label_create(st);
		lv_obj_set_width(ir->label, 96);
		lv_obj_set_style_text_align(ir->label, LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_set_style_text_color(ir->label, lv_color_hex(C_TEXT), 0);
		char t[24];
		idle_text(t, sizeof t, *ir->min);
		lv_label_set_text(ir->label, t);
		lv_obj_set_width(button(st, LV_SYMBOL_PLUS, BUTTON_OTHER, idle_step, (void *)(intptr_t)(k * 2 + 1)), BUTTON_H + 8);
	}
	lv_timer_create(idle_tick, 1000, NULL);
	// Started while of-backlight holds the screen off (an update restarting Sprite at night):
	// asleep too, so the screen stays off till a touch. Otherwise it's woken, in case an older
	// of-backlight, which leaves no mark, holds it off (nothing, if it isn't asleep).
	if (access("/run/of-backlight/asleep", F_OK) == 0) {
		sleeping = true;
		sprite_set_asleep(true);
	} else {
		sysinfo_backlight_request("wake");
	}
}

// Which screensaver: the flip clock or an app that's one (kind=screensaver), a list with the
// chosen one ticked, only there when such an app's installed; then whether Now Playing takes
// its place while something plays
static void saver_choose(lv_event_t *e) {
	struct sprite_app *a = lv_event_get_user_data(e);
	snprintf(saver_id, sizeof saver_id, "%s", a ? a->id : "");
	settings_set("saver", saver_id);
	saver_show();
}

static void np_switched(lv_event_t *e) {
	np_on = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
	settings_set("nowplaying", np_on ? "yes" : "no");
	if (screensaver_active()) nowplaying_saver(np_on);
}

static void saver_row(struct sprite_app *a, bool on) {
	lv_obj_t *r = lv_obj_create(saver_list); // as Audio's list of outputs
	lv_obj_remove_style_all(r);
	lv_obj_set_size(r, LV_PCT(100), ROW_H);
	lv_obj_set_style_pad_hor(r, LIST_ROW_PAD, 0);
	lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(r, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_style_bg_color(r, lv_color_white(), LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(r, LV_OPA_20, LV_STATE_PRESSED);
	rounded(r);
	lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(r, saver_choose, LV_EVENT_CLICKED, a);
	lv_obj_t *n = lv_label_create(r);
	lv_label_set_text(n, a ? a->name : STR_DISPLAY_SAVER_CLOCK);
	lv_label_set_long_mode(n, LV_LABEL_LONG_DOT);
	lv_obj_set_flex_grow(n, 1);
	lv_obj_set_style_text_color(n, lv_color_hex(C_TEXT), 0);
	lv_obj_t *k = lv_label_create(r);
	lv_label_set_text(k, on ? LV_SYMBOL_OK : "");
	lv_obj_set_style_text_color(k, lv_color_hex(C_ACCENT), 0);
}

static void saver_show(void) {
	if (!saver_list) return;
	lv_obj_clean(saver_list);
	struct sprite_app *chosen = saver_app();
	int n = 0;
	for (int i = 0; i < apps_count(); i++) n += (apps_get(i)->saver || apps_get(i)->saver_too) && !apps_get(i)->gone;
	show_if(saver_list, n);
	if (!n) return;
	saver_row(NULL, !chosen);
	for (int i = 0; i < apps_count(); i++)
		if ((apps_get(i)->saver || apps_get(i)->saver_too) && !apps_get(i)->gone) saver_row(apps_get(i), apps_get(i) == chosen);
}

static void saver_build(lv_obj_t *parent) {
	const char *v = settings_get("saver");
	snprintf(saver_id, sizeof saver_id, "%s", v ? v : "");
	saver_head = section(parent, STR_DISPLAY_HEAD_SAVER);
	saver_list = lv_obj_create(parent);
	lv_obj_remove_style_all(saver_list);
	lv_obj_set_size(saver_list, PANEL_TEXT_W + 2 * LIST_ROW_PAD, LV_SIZE_CONTENT); // see aud_list
	lv_obj_set_style_translate_x(saver_list, -LIST_ROW_PAD, 0);
	lv_obj_set_flex_flow(saver_list, LV_FLEX_FLOW_COLUMN);
	lv_obj_remove_flag(saver_list, LV_OBJ_FLAG_SCROLLABLE);
	saver_show();
	v = settings_get("nowplaying");
	np_on = !v || strcmp(v, "no");
	// (its switch under Auto's, as the others)
	lv_obj_set_style_pad_right(switch_row(parent, STR_DISPLAY_NOWPLAYING, np_on, np_switched), BL_SLIDER_H / 2 + SLIDER_KNOB_PAD, 0);
	np_hint = lv_label_create(parent);
	lv_label_set_text(np_hint, STR_DISPLAY_NOWPLAYING_NOTE);
	lv_obj_set_width(np_hint, LV_PCT(100));
	lv_obj_set_style_margin_top(np_hint, -HINT_GAP, 0);
	lv_obj_set_style_text_font(np_hint, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(np_hint, lv_color_hex(C_DIM), 0);
}

/* ---- About's details: in groups, each a heading and a card with a row each, an icon, its name, and what it is ---- */


// The groups, in order, and their rows, in order (ending -1): the unit itself, what it runs
// (from the top down), its connections, and how often and how long it's run.
static const struct { const char *head; int rows[8]; } about_groups[N_ABOUT_GROUPS] = {
	{ STR_ABOUT_HEAD_HARDWARE, { AB_MODEL, AB_SCREEN, AB_TOUCH, AB_CPU, AB_MEMORY, AB_STORAGE, AB_CRYSTALHD, -1 } },
	{ STR_ABOUT_HEAD_SOFTWARE, { AB_SPRITE, AB_SYSTEM, AB_KERNEL, AB_FIRMWARE, AB_TEST, -1 } },
	{ STR_ABOUT_HEAD_NETWORK, { AB_ETH, AB_WIFI, -1 } },
	{ STR_ABOUT_HEAD_RUNNING, { AB_BOOTS, AB_UP, -1 } },
};

// Undocumented, as Android's build number is: About's System line, tapped seven times with
// under 1.5 s between taps, turns testing updates on (sprite-helper's test-set, into
// OF-BOOT/settings/test.txt), and the Test unit row that then shows, tapped once, turns them
// off, each asked first. Either way, it looks for updates straight away.
#define TEST_TAPS 7
#define TEST_TAP_GAP_MS 1500
static int test_taps;
static uint32_t test_tap_at;

static bool test_setting; // asked, and not answered yet (so seven more taps meanwhile ask nothing again)
static void test_set_done(char *reply, void *data) {
	const char *st = helper_reply_status(reply);
	test_setting = false;
	if (strcmp(st, "ok")) {
		late_dialog(STR_ABOUT_TEST_NOT_CHANGED, reason_text(st));
	} else {
		bool on = (intptr_t)data;
		show_toast(on ? STR_ABOUT_TEST_ON : STR_ABOUT_TEST_OFF, 3000);
		helper_request("update-check\n", upd_started, NULL); // either way, so what's offered matches the suites now in use
	}
	about_show();
}

static void test_set_go(lv_event_t *e) {
	bool on = (intptr_t)lv_event_get_user_data(e);
	dialog_close();
	if (test_setting) return;
	test_setting = true;
	helper_request(on ? "test-set\nyes\n" : "test-set\nno\n", test_set_done, (void *)(intptr_t)on);
}

static void test_ask(bool on) {
	lv_obj_t *card = dialog_open(NULL, on ? STR_ABOUT_TEST_ON_ASK : STR_ABOUT_TEST_OFF_ASK,
				     on ? STR_ABOUT_TEST_ON_ASK_NOTE : STR_ABOUT_TEST_OFF_ASK_NOTE, true);
	dialog_button(card, on ? STR_ABOUT_TEST_TURN_ON : STR_ABOUT_TEST_TURN_OFF, on ? BUTTON_DANGER : BUTTON_MAIN,
		      test_set_go, (void *)(intptr_t)on);
	dialog_button(card, STR_COMMON_CANCEL, BUTTON_OTHER, dialog_cancel, NULL);
}

// Seven taps only ever turn testing on; on a test unit, its Test unit row, tapped once, turns it off
static void about_system_tapped(lv_event_t *e) {
	test_taps = lv_tick_elaps(test_tap_at) < TEST_TAP_GAP_MS ? test_taps + 1 : 1;
	test_tap_at = lv_tick_get();
	if (test_taps < TEST_TAPS) return;
	test_taps = 0;
	struct sprite_about a;
	sysinfo_about(&a);
	if (!a.test_unit) test_ask(true);
}

static void about_test_tapped(lv_event_t *e) {
	test_ask(false);
}

static void smbios_done(char *reply, void *data) {
	if (!reply || strcmp(helper_reply_status(reply), "ok")) { colour_panel(NULL); return; }
	bool panel = false;
	char *save = NULL;
	for (char *l = strtok_r(reply, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
		char *v = strchr(l, '=');
		if (!v || !strcmp(++v, "unknown")) continue;
		if (!strncmp(l, "panel=", 6)) {
			snprintf(ab_screen, sizeof ab_screen, "%s", v);
			colour_panel(v);
			panel = true;
		}
		else if (!strncmp(l, "touch=", 6)) snprintf(ab_touch, sizeof ab_touch, "%s", v);
		else if (!strncmp(l, "boots=", 6)) {
			// 1613 as 1,613
			unsigned long long n = strtoull(v, NULL, 10);
			char d[24], *o = ab_boots;
			int len = snprintf(d, sizeof d, "%llu", n);
			for (int i = 0; i < len; i++) {
				if (i && (len - i) % 3 == 0) *o++ = ',';
				*o++ = d[i];
			}
			*o = 0;
		}
	}
	if (!panel) colour_panel(NULL);
	about_show();
}

/* ---- the firmware offer ---- */

// The check takes a while (it reads the chip): asked again every 20 s while it says it's checking, for up to ten minutes
static void fw_ask_again(lv_timer_t *t) { helper_request("firmware-status\n", fw_status_done, NULL); }

// What the check called stock firmware, as owners know it: the carrier or maker whose firmware it is
static const char *fw_stock_name(const char *label) {
	static const struct { const char *label, *name; } names[] = {
		{ "o2-stock", "O2" }, { "verizon", "Verizon" }, { "telstra", "Telstra" }, { "of2-telio", "Telio" },
		{ "of2-cisco", "Cisco" }, { "of2-avaya", "Avaya" }, { "of2-openpeak", "OpenPeak" },
	};
	for (size_t i = 0; i < sizeof names / sizeof *names; i++)
		if (!strcmp(label, names[i].label)) return names[i].name;
	return NULL;
}

static void fw_show(void) {
	update_net(NULL);
	about_show();
}

static void fw_status_done(char *reply, void *data) {
	static int asked;
	if (!reply || strcmp(helper_reply_status(reply), "ok")) return;
	char state[16] = "", firmware[32] = "";
	bool dismissed = false, sent = false;
	char *save = NULL;
	for (char *l = strtok_r(reply, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
		if (!strncmp(l, "state=", 6)) snprintf(state, sizeof state, "%s", l + 6);
		else if (!strncmp(l, "firmware=", 9)) snprintf(firmware, sizeof firmware, "%s", l + 9);
		else if (!strcmp(l, "dismissed=yes")) dismissed = true;
		else if (!strncmp(l, "sent=", 5) && l[5]) sent = true;
	}
	if (!strcmp(state, "checking")) {
		if (++asked <= 30) {
			lv_timer_t *t = lv_timer_create(fw_ask_again, 20000, NULL);
			lv_timer_set_repeat_count(t, 1);
		}
		return;
	}
	fw_offer = FW_NONE;
	fw_name[0] = 0;
	fw_dismissed = dismissed;
	if (!strcmp(state, "update")) {
		fw_offer = FW_UPDATE;
		const char *n = fw_stock_name(firmware);
		if (n) snprintf(fw_name, sizeof fw_name, STR_ABOUT_FIRMWARE_STOCK, n);
		else snprintf(fw_name, sizeof fw_name, "%s", firmware);
	} else if (!strcmp(state, "unknown")) {
		if (!sent) fw_offer = FW_UNKNOWN;
		snprintf(fw_name, sizeof fw_name, "%s", STR_ABOUT_FIRMWARE_UNKNOWN);
	}
	fw_show();
}

static void fw_later_ok(lv_event_t *e) { dialog_close(); }

static void fw_dismissed_done(char *reply, void *data) {}

// Put aside: the bar's warning goes, and a word on where to find it again
static void fw_dismiss(lv_event_t *e) {
	dialog_close();
	fw_dismissed = true;
	helper_request("firmware-dismiss\n", fw_dismissed_done, NULL);
	fw_show();
	lv_obj_t *card = dialog_open(NULL, STR_FIRMWARE_LATER_TITLE, STR_FIRMWARE_LATER_BODY, true);
	dialog_button(card, STR_COMMON_OK, BUTTON_MAIN, fw_later_ok, NULL);
}

// Yes: the helper marks the update and restarts, and of-firmware-boot does the rest
static void fw_apply_done(char *reply, void *data) {
	const char *st = reply ? helper_reply_status(reply) : "error: helper.not_running";
	if (!strcmp(st, "ok")) return; // (restarting)
	late_dialog(STR_FIRMWARE_NOT_APPLIED, reason_text(st));
}

static void fw_apply(lv_event_t *e) {
	dialog_close();
	show_toast(STR_FIRMWARE_RESTARTING, 60000);
	helper_request("firmware-apply\n", fw_apply_done, NULL);
}

static void fw_send_done(char *reply, void *data) {
	const char *st = reply ? helper_reply_status(reply) : "error: helper.not_running";
	if (strcmp(st, "ok")) {
		// the offer stands: where to find it again, after a word about the connection when the server wasn't reached
		static char body[320];
		bool offline = !strcmp(st, "error: helper.firmware_not_sent");
		snprintf(body, sizeof body, "%s%s%s", offline ? STR_FIRMWARE_NOT_SENT_OFFLINE : "", offline ? " " : "", STR_FIRMWARE_NOT_SENT_BODY);
		late_dialog(STR_FIRMWARE_NOT_SENT, body);
		return;
	}
	fw_offer = FW_NONE;
	fw_show();
	late_dialog(STR_FIRMWARE_SENT_TITLE, STR_FIRMWARE_SENT_BODY);
}

static void fw_send(lv_event_t *e) {
	dialog_close();
	show_toast(STR_FIRMWARE_SENDING, 3000);
	helper_request("firmware-send\n", fw_send_done, NULL);
}

// The offer: the microchip in our blue before the title, what it means, and yes or not now
static void fw_offer_open(void) {
	if (fw_offer_shown() == FW_NONE) return;
	bool upd = fw_offer == FW_UPDATE;
	lv_obj_t *card = dialog_open(NULL, upd ? STR_FIRMWARE_UPDATE_TITLE : STR_FIRMWARE_UNKNOWN_TITLE,
				     upd ? STR_FIRMWARE_UPDATE_BODY : STR_FIRMWARE_UNKNOWN_BODY, true);
	lv_obj_set_width(card, 600); // (wider than most: the title on one line, and the text in fewer)
	lv_obj_t *title = lv_obj_get_child(card, 0);
	lv_obj_t *head = lv_obj_create(card);
	lv_obj_remove_style_all(head);
	lv_obj_set_size(head, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(head, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(head, 12, 0);
	lv_obj_remove_flag(head, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_move_to_index(head, 0);
	lv_obj_t *ic = lv_label_create(head);
	lv_label_set_text(ic, UI_ICON_MICROCHIP);
	lv_obj_set_style_text_font(ic, &sprite_ui_24, 0);
	lv_obj_set_style_text_color(ic, lv_color_hex(C_ACCENT), 0);
	lv_obj_set_parent(title, head);
	lv_obj_set_flex_grow(title, 1);
	dialog_button(card, upd ? STR_FIRMWARE_APPLY : STR_FIRMWARE_SEND, BUTTON_MAIN, upd ? fw_apply : fw_send, NULL);
	dialog_button(card, STR_FIRMWARE_DISMISS, BUTTON_OTHER, fw_dismiss, NULL);
}

// About's Firmware line: the offer, or, while updates are held, why
static void about_firmware_tapped(lv_event_t *e) {
	if (!fw_held()) { fw_offer_open(); return; }
	lv_obj_t *card = dialog_open(NULL, STR_FIRMWARE_HELD_TITLE, STR_FIRMWARE_HELD_BODY, true);
	dialog_button(card, STR_COMMON_OK, BUTTON_MAIN, dialog_cancel, NULL);
}

static void about_build(lv_obj_t *parent) {
	static const struct { const char *icon, *name; } rows[N_ABOUT] = {
		[AB_MODEL] = { UI_ICON_TV_MINIMAL, STR_ABOUT_ROW_MODEL },
		[AB_SCREEN] = { UI_ICON_RECTANGLE_HORIZONTAL, STR_ABOUT_ROW_SCREEN },
		[AB_TOUCH] = { UI_ICON_POINTER, STR_ABOUT_ROW_TOUCH },
		[AB_FIRMWARE] = { UI_ICON_MICROCHIP, STR_ABOUT_ROW_FIRMWARE },
		[AB_CPU] = { UI_ICON_CPU, STR_ABOUT_ROW_CPU },
		[AB_MEMORY] = { UI_ICON_MEMORY_STICK, STR_ABOUT_ROW_MEMORY },
		[AB_STORAGE] = { UI_ICON_HARD_DRIVE, STR_ABOUT_ROW_STORAGE },
		[AB_ETH] = { UI_ICON_NETWORK, STR_ABOUT_ROW_ETHERNET },
		[AB_WIFI] = { UI_ICON_WIFI, STR_ABOUT_ROW_WIFI },
		[AB_UP] = { UI_ICON_CLOCK, STR_ABOUT_ROW_UP },
		[AB_BOOTS] = { UI_ICON_ROTATE_CW, STR_ABOUT_ROW_BOOTS },
		[AB_SPRITE] = { UI_ICON_LAYOUT_GRID, STR_ABOUT_ROW_SPRITE },
		[AB_SYSTEM] = { UI_ICON_PACKAGE, STR_ABOUT_ROW_SYSTEM },
		[AB_KERNEL] = { UI_ICON_TERMINAL, STR_ABOUT_ROW_KERNEL },
		[AB_CRYSTALHD] = { UI_ICON_CLAPPERBOARD, STR_ABOUT_ROW_CRYSTALHD },
		[AB_TEST] = { UI_ICON_FLASK_CONICAL, STR_ABOUT_ROW_TEST_UNIT },
	};
	for (int g = 0; g < N_ABOUT_GROUPS; g++) {
		about_head[g] = section(parent, about_groups[g].head);
		lv_obj_t *card = about_card[g] = table_card(parent);
		for (const int *ip = about_groups[g].rows; *ip >= 0; ip++) {
			int i = *ip;
			about_row[i] = table_row(card, rows[i].icon, rows[i].name, &about_val[i]);
		}
	}
	lv_obj_add_flag(about_row[AB_SYSTEM], LV_OBJ_FLAG_CLICKABLE); // (the taps above)
	lv_obj_add_event_cb(about_row[AB_SYSTEM], about_system_tapped, LV_EVENT_CLICKED, NULL);
	// the firmware offer, in our blue after the firmware's name (Update, or Send a copy); the line opens the offer
	ab_fw_offer = lv_label_create(about_row[AB_FIRMWARE]);
	lv_obj_set_style_text_font(ab_fw_offer, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(ab_fw_offer, lv_color_hex(C_ACCENT), 0);
	lv_obj_set_style_pad_left(ab_fw_offer, 10, 0);
	lv_obj_add_flag(ab_fw_offer, LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_flag(about_row[AB_FIRMWARE], LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(about_row[AB_FIRMWARE], about_firmware_tapped, LV_EVENT_CLICKED, NULL);
	lv_obj_add_flag(about_row[AB_TEST], LV_OBJ_FLAG_CLICKABLE); // (showing only on a test unit)
	lv_obj_add_event_cb(about_row[AB_TEST], about_test_tapped, LV_EVENT_CLICKED, NULL);
	about_show();
}

// The details now (as Settings refreshes): Wi-Fi's row only with a Wi-Fi card, Crystal HD's
// with a card, the test unit's on one
static void about_show(void) {
	if (!about_val[0]) return;
	struct sprite_about a;
	sysinfo_about(&a);
	const char *v[N_ABOUT] = {
		[AB_MODEL] = a.model, [AB_SCREEN] = ab_screen, [AB_TOUCH] = ab_touch, [AB_BOOTS] = ab_boots, [AB_FIRMWARE] = a.firmware[0] ? a.firmware : fw_name, [AB_CPU] = a.cpu, [AB_MEMORY] = a.memory,
		[AB_STORAGE] = a.storage, [AB_ETH] = a.eth, [AB_WIFI] = a.wifi, [AB_UP] = a.up,
		[AB_SPRITE] = a.sprite, [AB_SYSTEM] = a.system, [AB_KERNEL] = a.kernel,
		[AB_CRYSTALHD] = a.crystalhd, [AB_TEST] = a.test_unit ? STR_ABOUT_TEST_UNIT : "",
	};
	// after the firmware: the offer in our blue, or, while updates are held, that they're off
	if (fw_held()) {
		lv_label_set_text(ab_fw_offer, STR_ABOUT_FIRMWARE_HELD);
		lv_obj_set_style_text_color(ab_fw_offer, lv_color_hex(C_DIM), 0);
	} else if (fw_offer != FW_NONE) {
		lv_label_set_text(ab_fw_offer, fw_offer == FW_UPDATE ? STR_ABOUT_FIRMWARE_OFFER_UPDATE : STR_ABOUT_FIRMWARE_OFFER_SEND);
		lv_obj_set_style_text_color(ab_fw_offer, lv_color_hex(C_ACCENT), 0);
	}
	show_if(ab_fw_offer, fw_held() || fw_offer != FW_NONE);
	// a hairline under each row but the last showing in its card; a group with none showing goes, heading and all
	for (int g = 0; g < N_ABOUT_GROUPS; g++) {
		lv_obj_t *last = NULL;
		for (const int *ip = about_groups[g].rows; *ip >= 0; ip++) {
			int i = *ip;
			bool show = v[i][0] && (i != AB_WIFI || a.wifi_present);
			show_if(about_row[i], show);
			if (!show) continue;
			set_text(about_val[i], v[i]); // (only if it changed)
			lv_obj_set_style_border_width(about_row[i], 1, 0);
			last = about_row[i];
		}
		if (last) lv_obj_set_style_border_width(last, 0, 0);
		show_if(about_head[g], last != NULL);
		show_if(about_card[g], last != NULL);
	}
}

static lv_obj_t *rail_new(lv_obj_t *page);

static void build_settings(lv_obj_t *scr) {
	page_settings = lv_obj_create(scr);
	lv_obj_remove_style_all(page_settings);
	lv_obj_set_size(page_settings, SPRITE_W, SPRITE_H - BAR_H);
	lv_obj_set_pos(page_settings, 0, BAR_H);
	lv_obj_remove_flag(page_settings, LV_OBJ_FLAG_SCROLLABLE);

	lv_obj_t *rail = rail_new(page_settings);
	// The tabs for settings, in alphabetical order; then, under a line, About, which isn't
	// settings so much as the unit itself. Restart and Power off are in the power pull-down.
	settings_tab_new(rail, TAB_AUDIO, UI_ICON_VOLUME_2, STR_TAB_AUDIO);
	settings_tab_new(rail, TAB_DISPLAY, UI_ICON_SUN, STR_TAB_DISPLAY);
	lv_obj_t *nt = settings_tab_new(rail, TAB_NETWORK, UI_ICON_WIFI, STR_TAB_NETWORK);
	net_tab_dot = lv_obj_create(nt); // there while the network settings have a problem
	lv_obj_remove_style_all(net_tab_dot);
	lv_obj_add_flag(net_tab_dot, LV_OBJ_FLAG_IGNORE_LAYOUT); // at the end, taking no room from the name
	lv_obj_set_size(net_tab_dot, 10, 10);
	lv_obj_align(net_tab_dot, LV_ALIGN_RIGHT_MID, 0, TAB_DOT_DROP);
	lv_obj_set_style_radius(net_tab_dot, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_bg_color(net_tab_dot, lv_color_hex(C_WARN), 0);
	lv_obj_set_style_bg_opa(net_tab_dot, LV_OPA_COVER, 0);
	lv_obj_remove_flag(net_tab_dot, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_flag(net_tab_dot, LV_OBJ_FLAG_HIDDEN);
	settings_tab_new(rail, TAB_SERVICES, UI_ICON_SERVER, STR_TAB_SERVICES);
	lv_obj_t *ut = settings_tab_new(rail, TAB_UPDATES, UI_ICON_REFRESH_CW, STR_TAB_UPDATES);
	upd_tab_dot = lv_obj_create(ut); // there while updates are waiting (update_net), as Network's is
	lv_obj_remove_style_all(upd_tab_dot);
	lv_obj_add_flag(upd_tab_dot, LV_OBJ_FLAG_IGNORE_LAYOUT);
	lv_obj_set_size(upd_tab_dot, 10, 10);
	lv_obj_align(upd_tab_dot, LV_ALIGN_RIGHT_MID, 0, TAB_DOT_DROP);
	lv_obj_set_style_radius(upd_tab_dot, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_bg_color(upd_tab_dot, lv_color_hex(C_ACCENT), 0);
	lv_obj_set_style_bg_opa(upd_tab_dot, LV_OPA_COVER, 0);
	lv_obj_remove_flag(upd_tab_dot, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_flag(upd_tab_dot, LV_OBJ_FLAG_HIDDEN);
	lv_obj_t *rule = lv_obj_create(rail); // a hairline, inset as the tabs' glyphs are
	lv_obj_remove_style_all(rule);
	lv_obj_set_size(rule, BACK_W - 2 * 14, 1);
	lv_obj_set_style_margin_left(rule, 14, 0);
	lv_obj_set_style_margin_ver(rule, 4, 0);
	lv_obj_set_style_bg_color(rule, lv_color_white(), 0);
	lv_obj_set_style_bg_opa(rule, LV_OPA_10, 0);
	settings_tab_new(rail, TAB_ABOUT, UI_ICON_INFO, STR_TAB_ABOUT);

	// Network: Wi-Fi (on units with a card) and remote access
	lv_obj_t *pn = settings_panel_new(TAB_NETWORK);
	net_notes_label = lv_label_create(pn);
	lv_label_set_text(net_notes_label, "");
	lv_obj_set_width(net_notes_label, LV_PCT(100));
	lv_obj_set_style_text_color(net_notes_label, lv_color_hex(C_WARN), 0);
	lv_obj_add_flag(net_notes_label, LV_OBJ_FLAG_HIDDEN);
	struct sprite_net net;
	sysinfo_net(&net);
	if (net.wifi_present) {
		section(pn, STR_NET_HEAD_WIFI);
		lv_obj_t *r = lv_obj_create(pn);
		lv_obj_remove_style_all(r);
		lv_obj_set_size(r, LV_PCT(100), ROW_H);
		lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(r, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_pad_column(r, 20, 0);
		lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
		wifi_status_label = lv_label_create(r);
		lv_label_set_text(wifi_status_label, STR_WIFI_NOT_CONNECTED);
		lv_label_set_long_mode(wifi_status_label, LV_LABEL_LONG_DOT);
		lv_obj_set_flex_grow(wifi_status_label, 1);
		lv_obj_set_height(wifi_status_label, lv_font_get_line_height(lv_obj_get_style_text_font(wifi_status_label, 0))); // one line
		lv_obj_set_style_text_color(wifi_status_label, lv_color_hex(C_TEXT), 0);
		wifi_detail_label = lv_label_create(r);
		lv_label_set_text(wifi_detail_label, "");
		lv_obj_set_style_text_color(wifi_detail_label, lv_color_hex(C_DIM), 0);
		net_row_pressable(r, NETINFO_WIFI);
		lv_obj_t *br = button_row(pn);
		wifi_choose_btn = button(br, LV_SYMBOL_WIFI "  " STR_WIFI_CHOOSE, BUTTON_MAIN, wifi_choose_clicked, NULL);
		// sharing the wired network instead: offered while no network is set up (wifi_show_status)
		wifi_ap_btn = button(br, STR_WIFI_AP_SET_UP, BUTTON_OTHER, wifi_ap_clicked, NULL);
		lv_obj_add_flag(wifi_ap_btn, LV_OBJ_FLAG_HIDDEN);
		wifi_ap_stop_btn = button(br, STR_WIFI_AP_STOP, BUTTON_OTHER, wifi_ap_stop_ask, NULL);
		lv_obj_add_flag(wifi_ap_stop_btn, LV_OBJ_FLAG_HIDDEN);
		wifi_forget_btn = button(br, STR_WIFI_FORGET, BUTTON_OTHER, wifi_forget_ask, NULL);
		lv_obj_add_flag(wifi_forget_btn, LV_OBJ_FLAG_HIDDEN);
	}
	if (net.eth_present) {
		section(pn, STR_NET_HEAD_ETHERNET);
		lv_obj_t *er = lv_obj_create(pn);
		lv_obj_remove_style_all(er);
		lv_obj_set_size(er, LV_PCT(100), ROW_H);
		lv_obj_set_flex_flow(er, LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(er, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_pad_column(er, 20, 0);
		lv_obj_remove_flag(er, LV_OBJ_FLAG_SCROLLABLE);
		eth_status_label = lv_label_create(er);
		lv_label_set_text(eth_status_label, "");
		lv_label_set_long_mode(eth_status_label, LV_LABEL_LONG_DOT);
		lv_obj_set_flex_grow(eth_status_label, 1);
		lv_obj_set_height(eth_status_label, lv_font_get_line_height(lv_obj_get_style_text_font(eth_status_label, 0)));
		lv_obj_set_style_text_color(eth_status_label, lv_color_hex(C_TEXT), 0);
		eth_detail_label = lv_label_create(er);
		lv_label_set_text(eth_detail_label, "");
		lv_obj_set_style_text_color(eth_detail_label, lv_color_hex(C_DIM), 0);
		net_row_pressable(er, NETINFO_ETH);
	}
	// Logging in over SSH as "of": images give it no password (every unit used to have the
	// same one), so this is where an owner sets one, through the helper.
	section(pn, STR_SSH_HEAD);
	lv_obj_t *sr = lv_obj_create(pn);
	lv_obj_remove_style_all(sr);
	lv_obj_set_size(sr, LV_PCT(100), ROW_H);
	lv_obj_set_flex_flow(sr, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(sr, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(sr, 20, 0);
	lv_obj_remove_flag(sr, LV_OBJ_FLAG_SCROLLABLE);
	ssh_status_label = lv_label_create(sr);
	lv_label_set_text(ssh_status_label, "");
	lv_label_set_long_mode(ssh_status_label, LV_LABEL_LONG_DOT);
	lv_obj_set_flex_grow(ssh_status_label, 1);
	lv_obj_set_height(ssh_status_label, lv_font_get_line_height(lv_obj_get_style_text_font(ssh_status_label, 0)));
	lv_obj_set_style_text_color(ssh_status_label, lv_color_hex(C_TEXT), 0);
	ssh_detail_label = lv_label_create(sr);
	lv_label_set_text(ssh_detail_label, "");
	lv_obj_set_style_text_color(ssh_detail_label, lv_color_hex(C_DIM), 0);
	lv_obj_t *srow = button_row(pn);
	button(srow, LV_SYMBOL_KEYBOARD "  " STR_SSH_SET_PASSWORD, BUTTON_MAIN, ssh_set_clicked, NULL);
	ssh_off_button = button(srow, STR_SSH_TURN_OFF, BUTTON_OTHER, ssh_off_clicked, NULL);
	lv_obj_add_flag(ssh_off_button, LV_OBJ_FLAG_HIDDEN);

	// Audio: where the sound goes, how loud, and for a DAC whether the OpenFrame sets that
	lv_obj_t *pa_ = settings_panel_new(TAB_AUDIO);
	section(pa_, STR_AUDIO_HEAD_OUTPUT);
	aud_list = lv_obj_create(pa_);
	lv_obj_remove_style_all(aud_list);
	// Its rows' press highlight reaches past the text either side, as a list row's does: the
	// list is as wide as the highlights and moved out to match, so nothing reaches past it (a
	// row reaching past it was clipped by it, square at the ends)
	lv_obj_set_size(aud_list, PANEL_TEXT_W + 2 * LIST_ROW_PAD, LV_SIZE_CONTENT);
	lv_obj_set_style_translate_x(aud_list, -LIST_ROW_PAD, 0);
	lv_obj_set_flex_flow(aud_list, LV_FLEX_FLOW_COLUMN);
	lv_obj_remove_flag(aud_list, LV_OBJ_FLAG_SCROLLABLE);
	aud_src = lv_label_create(pa_);
	lv_label_set_text(aud_src, "");
	lv_obj_set_width(aud_src, LV_PCT(100));
	lv_obj_set_style_text_font(aud_src, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(aud_src, lv_color_hex(C_DIM), 0);
	lv_obj_add_flag(aud_src, LV_OBJ_FLAG_HIDDEN);
	aud_dac_head = section(pa_, "");
	lv_obj_add_flag(aud_dac_head, LV_OBJ_FLAG_HIDDEN);
	aud_dac_card = table_card(pa_);
	aud_dac_row[DAC_CONN] = table_row(aud_dac_card, UI_ICON_CABLE, STR_AUDIO_DAC_ROW_CONNECTION, &aud_dac_val[DAC_CONN]);
	aud_dac_row[DAC_CLOCK] = table_row(aud_dac_card, UI_ICON_METRONOME, STR_AUDIO_DAC_ROW_CLOCK, &aud_dac_val[DAC_CLOCK]);
	aud_dac_row[DAC_PCM] = table_row(aud_dac_card, UI_ICON_AUDIO_WAVEFORM, STR_AUDIO_DAC_ROW_PCM, &aud_dac_val[DAC_PCM]);
	aud_dac_row[DAC_DSD] = table_row(aud_dac_card, UI_ICON_DISC_3, STR_AUDIO_DAC_ROW_DSD, &aud_dac_val[DAC_DSD]);
	aud_dac_row[DAC_STATUS] = table_row(aud_dac_card, UI_ICON_PLAY, STR_AUDIO_DAC_ROW_STATUS, &aud_dac_val[DAC_STATUS]);
	// PCM and DSD can be more than a line (aud_dac_show): the row as tall as it needs, and never less than the others
	for (int i = DAC_PCM; i <= DAC_DSD; i++) {
		lv_obj_set_height(aud_dac_row[i], LV_SIZE_CONTENT);
		lv_obj_set_style_min_height(aud_dac_row[i], TABLE_ROW_H, 0);
		lv_obj_set_style_pad_ver(aud_dac_row[i], 9, 0);
		lv_label_set_long_mode(aud_dac_val[i], LV_LABEL_LONG_WRAP);
		lv_obj_set_height(aud_dac_val[i], LV_SIZE_CONTENT);
		lv_obj_set_style_text_line_space(aud_dac_val[i], 4, 0);
	}
	lv_obj_add_flag(aud_dac_card, LV_OBJ_FLAG_HIDDEN);
	lv_timer_create(aud_dac_tick, 1000, NULL);
	lv_timer_create(vol_watch, VOL_WATCH_MS, NULL);
	// on: the audio straight to the DAC as it is (of-audio direct=yes), the OpenFrame's volume
	// control out of its way
	aud_direct_row = switch_row(pa_, STR_AUDIO_DIRECT, false, aud_direct_changed);
	lv_obj_set_style_pad_right(aud_direct_row, BL_SLIDER_H / 2 + SLIDER_KNOB_PAD, 0); // as Display's switches
	aud_note = lv_label_create(pa_);
	lv_label_set_text(aud_note, "");
	lv_obj_set_width(aud_note, LV_PCT(100));
	lv_obj_set_style_text_font(aud_note, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(aud_note, lv_color_hex(C_DIM), 0);
	// Alarms through this DAC (of-audio's alarms=), for a USB DAC
	aud_alarms_row = switch_row(pa_, STR_AUDIO_ALARMS, false, aud_alarms_changed);
	lv_obj_set_style_pad_right(aud_alarms_row, BL_SLIDER_H / 2 + SLIDER_KNOB_PAD, 0);
	aud_alarms_note = lv_label_create(pa_);
	lv_label_set_text(aud_alarms_note, "");
	lv_obj_set_width(aud_alarms_note, LV_PCT(100));
	lv_obj_set_style_text_font(aud_alarms_note, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(aud_alarms_note, lv_color_hex(C_DIM), 0);
	// The mixer's rate (of-audio's mixer_rate), while the audio's mixed
	aud_rate_row = switch_row(pa_, STR_AUDIO_RATE, false, aud_rate_changed);
	lv_obj_set_style_pad_right(aud_rate_row, BL_SLIDER_H / 2 + SLIDER_KNOB_PAD, 0);
	aud_rate_note = lv_label_create(pa_);
	lv_label_set_text(aud_rate_note, STR_AUDIO_RATE_NOTE);
	lv_obj_set_width(aud_rate_note, LV_PCT(100));
	lv_obj_set_style_text_font(aud_rate_note, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(aud_rate_note, lv_color_hex(C_DIM), 0);
	aud_vol_head = lv_obj_create(pa_); // the heading, with the level now at its other end
	lv_obj_remove_style_all(aud_vol_head);
	lv_obj_set_size(aud_vol_head, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(aud_vol_head, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(aud_vol_head, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_remove_flag(aud_vol_head, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_style_margin_top(aud_vol_head, HEADING_SPACE, 0);
	lv_obj_set_style_pad_right(aud_vol_head, BL_SLIDER_H / 2 + SLIDER_KNOB_PAD, 0);
	lv_obj_set_style_margin_top(section(aud_vol_head, STR_AUDIO_HEAD_VOLUME), 0, 0);
	aud_now = section(aud_vol_head, "");
	lv_obj_set_style_margin_top(aud_now, 0, 0);
	aud_slider_row = lv_obj_create(pa_);
	lv_obj_remove_style_all(aud_slider_row);
	lv_obj_set_size(aud_slider_row, LV_PCT(100), ROW_H);
	lv_obj_set_flex_flow(aud_slider_row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(aud_slider_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	// room for the knob, held (grown) too, at both ends: nothing beside it, as brightness has
	lv_obj_set_style_pad_hor(aud_slider_row, SLIDER_ROOM(BL_SLIDER_H), 0);
	lv_obj_remove_flag(aud_slider_row, LV_OBJ_FLAG_SCROLLABLE);
	aud_slider = lv_slider_create(aud_slider_row);
	lv_obj_set_height(aud_slider, BL_SLIDER_H);
	lv_obj_set_flex_grow(aud_slider, 1);
	lv_slider_set_range(aud_slider, 0, 100);
	lv_obj_set_ext_click_area(aud_slider, 20);
	lv_obj_add_event_cb(aud_slider, aud_slid, LV_EVENT_VALUE_CHANGED, NULL);
	lv_obj_add_event_cb(aud_slider, aud_released, LV_EVENT_RELEASED, NULL);
	lv_obj_add_event_cb(aud_slider, aud_pressed, LV_EVENT_PRESSED, NULL);
	lv_obj_add_event_cb(aud_slider, aud_released, LV_EVENT_PRESS_LOST, NULL);
	lv_obj_add_event_cb(aud_slider, aud_released, LV_EVENT_INDEV_RESET, NULL);
	lv_obj_t *test_row = button_row(pa_);
	lv_obj_set_flex_align(test_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	aud_test_btn = button(test_row, LV_SYMBOL_AUDIO "  " STR_AUDIO_TEST, BUTTON_OTHER, aud_test_clicked, NULL);
	lv_obj_t *th = lv_label_create(test_row);
	lv_label_set_text(th, STR_AUDIO_TEST_NOTE);
	lv_obj_set_style_text_font(th, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(th, lv_color_hex(C_DIM), 0);
	// Then the DAC's switch and the note, and last the DAC's own section: the volume straight
	// after the outputs, where it's seen without scrolling
	lv_obj_move_to_index(aud_direct_row, -1);
	lv_obj_move_to_index(aud_note, -1);
	lv_obj_move_to_index(aud_alarms_row, -1);
	lv_obj_move_to_index(aud_alarms_note, -1);
	lv_obj_move_to_index(aud_rate_row, -1);
	lv_obj_move_to_index(aud_rate_note, -1);
	lv_obj_move_to_index(aud_dac_head, -1);
	lv_obj_move_to_index(aud_dac_card, -1);
	lv_obj_set_style_margin_top(aud_direct_row, HEADING_SPACE / 2, 0);
	lv_obj_set_style_margin_top(aud_rate_row, HEADING_SPACE / 2, 0);
	lv_obj_set_style_margin_top(aud_alarms_row, HEADING_SPACE / 2, 0);
	show_if(aud_alarms_row, false);
	show_if(aud_alarms_note, false);
	show_if(aud_rate_row, false);
	show_if(aud_rate_note, false);
	show_if(aud_vol_head, false);
	show_if(aud_slider_row, false);
	show_if(aud_direct_row, false);
	lv_timer_create(aud_watch, 2000, NULL);

	// Display: brightness and touch
	lv_obj_t *pd = settings_panel_new(TAB_DISPLAY);
	// The heading, with the level the backlight has now at its other end (bl_now_tick)
	lv_obj_t *bh = lv_obj_create(pd);
	lv_obj_remove_style_all(bh);
	lv_obj_set_size(bh, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(bh, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(bh, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_remove_flag(bh, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *bt = section(bh, STR_DISPLAY_HEAD_BRIGHTNESS);
	lv_obj_set_style_margin_top(bt, 0, 0);
	lv_obj_set_style_margin_top(bh, HEADING_SPACE, 0);
	bl_now = section(bh, "");
	lv_obj_set_style_margin_top(bl_now, 0, 0);
	lv_obj_set_style_pad_right(bh, BL_SLIDER_H / 2 + SLIDER_KNOB_PAD, 0); // its end over the switches'
	lv_timer_create(bl_now_tick, 250, NULL);
	lv_obj_t *row = lv_obj_create(pd);
	lv_obj_remove_style_all(row);
	lv_obj_set_size(row, LV_PCT(100), ROW_H);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(row, 24, 0);
	// room for the slider's knob, held, at the left end (its right end has the gap to Auto),
	// and the row's right end in line with the switches below
	lv_obj_set_style_pad_left(row, SLIDER_ROOM(BL_SLIDER_H), 0);
	lv_obj_set_style_pad_right(row, BL_SLIDER_H / 2 + SLIDER_KNOB_PAD, 0);
	bl_slider = lv_slider_create(row);
	lv_obj_set_height(bl_slider, BL_SLIDER_H);
	lv_obj_set_flex_grow(bl_slider, 1);
	lv_slider_set_range(bl_slider, 1, 100);
	lv_obj_set_ext_click_area(bl_slider, 20); // easier to grab with a finger
	lv_obj_add_event_cb(bl_slider, bl_released, LV_EVENT_RELEASED, NULL);
	lv_obj_add_event_cb(bl_slider, bl_released, LV_EVENT_PRESS_LOST, NULL);
	lv_obj_add_event_cb(bl_slider, bl_released, LV_EVENT_INDEV_RESET, NULL);
	lv_obj_add_event_cb(bl_slider, bl_pressed, LV_EVENT_PRESSED, NULL);
	lv_obj_add_event_cb(bl_slider, bl_dragged, LV_EVENT_VALUE_CHANGED, NULL);
	lv_obj_t *al = lv_label_create(row);
	lv_label_set_text(al, STR_DISPLAY_AUTO);
	lv_obj_set_style_text_font(al, &lv_font_montserrat_20, 0);
	lv_obj_set_style_text_color(al, lv_color_hex(C_TEXT), 0);
	bl_auto = lv_switch_create(row);
	lv_obj_set_size(bl_auto, 72, 38);
	lv_obj_add_event_cb(bl_auto, bl_auto_changed, LV_EVENT_VALUE_CHANGED, NULL);
	bl_hint = lv_label_create(pd);
	lv_label_set_text(bl_hint, STR_DISPLAY_AUTO_NOTE);
	lv_obj_set_width(bl_hint, LV_PCT(100));
	lv_obj_set_style_margin_top(bl_hint, -HINT_GAP, 0);
	lv_obj_set_style_text_font(bl_hint, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(bl_hint, lv_color_hex(C_DIM), 0);
	lv_obj_add_flag(bl_hint, LV_OBJ_FLAG_HIDDEN);
	bl_off_row = switch_row(pd, STR_DISPLAY_DARK_OFF, true, bl_off_changed);
	lv_obj_set_style_pad_right(bl_off_row, BL_SLIDER_H / 2 + SLIDER_KNOB_PAD, 0); // its switch under Auto's (that row's inset for the knob)
	lv_obj_add_flag(bl_off_row, LV_OBJ_FLAG_HIDDEN);
	idle_build(pd);
	saver_build(pd);
	// The clock's format (and, later, the time zone), after the screensaver, before colour and touch (Time had
	// a tab of its own, until Audio needed it)
	section(pd, STR_DISPLAY_HEAD_CLOCK);
	// their switches under Auto's, as the screen-off one is
	lv_obj_set_style_pad_right(switch_row(pd, STR_DISPLAY_CLOCK24, clock_24, clock24_changed), BL_SLIDER_H / 2 + SLIDER_KNOB_PAD, 0);
	lv_obj_set_style_pad_right(switch_row(pd, STR_DISPLAY_SECONDS, clock_secs, seconds_changed), BL_SLIDER_H / 2 + SLIDER_KNOB_PAD, 0);

	// Colour: the white point (the panel's is cold) and the greys against it. With touch, at the foot: set once, each with a Reset, after what's used day to day
	section(pd, STR_DISPLAY_HEAD_COLOUR);
	colour_row(pd, 0, 0);
	colour_row(pd, 0, 1);
	lv_obj_t *wh = lv_label_create(pd);
	lv_label_set_text(wh, STR_DISPLAY_WARMTH_NOTE);
	lv_obj_set_width(wh, LV_PCT(100));
	lv_obj_set_style_margin_top(wh, -HINT_GAP, 0);
	lv_obj_set_style_text_font(wh, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(wh, lv_color_hex(C_DIM), 0);
	lv_obj_t *cr = button_row(pd);
	button(cr, LV_SYMBOL_IMAGE "  " STR_DISPLAY_TEST, BUTTON_OTHER, tp_open, NULL);
	colour_reset_btn = button(cr, LV_SYMBOL_REFRESH "  " STR_DISPLAY_COLOUR_RESET, BUTTON_OTHER, colour_reset, NULL);
	if (!colour_off[0] && !colour_off[1]) lv_obj_add_state(colour_reset_btn, LV_STATE_DISABLED);

	section(pd, STR_DISPLAY_HEAD_TOUCH);
	lv_obj_t *trow = button_row(pd);
	button(trow, LV_SYMBOL_EDIT "  " STR_DISPLAY_CALIBRATE, BUTTON_MAIN, cal_start, NULL);
	button(trow, LV_SYMBOL_REFRESH "  " STR_DISPLAY_CALIBRATE_RESET, BUTTON_OTHER, cal_reset, NULL);
	kb_build(pd);

	// Updates: what of-update's doing, and asking for a look, or for the updates, now
	lv_obj_t *pu = settings_panel_new(TAB_UPDATES);
	section(pu, STR_UPD_HEAD);
	lv_obj_t *ur = lv_obj_create(pu);
	lv_obj_remove_style_all(ur);
	lv_obj_set_size(ur, LV_PCT(100), ROW_H);
	lv_obj_set_flex_flow(ur, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(ur, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(ur, 20, 0);
	lv_obj_remove_flag(ur, LV_OBJ_FLAG_SCROLLABLE);
	upd_status_label = lv_label_create(ur);
	lv_label_set_text(upd_status_label, "");
	lv_label_set_long_mode(upd_status_label, LV_LABEL_LONG_DOT);
	lv_obj_set_flex_grow(upd_status_label, 1);
	lv_obj_set_height(upd_status_label, lv_font_get_line_height(lv_obj_get_style_text_font(upd_status_label, 0)));
	lv_obj_set_style_text_color(upd_status_label, lv_color_hex(C_TEXT), 0);
	upd_detail_label = lv_label_create(ur);
	lv_label_set_text(upd_detail_label, "");
	lv_obj_set_style_text_color(upd_detail_label, lv_color_hex(C_DIM), 0);
	upd_bar = lv_bar_create(pu); // while downloading or installing
	lv_obj_set_size(upd_bar, LV_PCT(100), 8);
	lv_bar_set_range(upd_bar, 0, 100);
	lv_obj_set_style_radius(upd_bar, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_radius(upd_bar, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
	lv_obj_set_style_bg_color(upd_bar, lv_color_hex(C_BUTTON_OTHER), 0);
	lv_obj_set_style_bg_opa(upd_bar, LV_OPA_COVER, 0);
	lv_obj_set_style_bg_color(upd_bar, lv_color_hex(C_ACCENT), LV_PART_INDICATOR);
	lv_obj_add_flag(upd_bar, LV_OBJ_FLAG_HIDDEN);
	upd_steps = lv_obj_create(pu);
	lv_obj_remove_style_all(upd_steps);
	lv_obj_set_size(upd_steps, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(upd_steps, LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_column(upd_steps, 24, 0);
	lv_obj_remove_flag(upd_steps, LV_OBJ_FLAG_SCROLLABLE);
	for (int i = 0; i < 4; i++) {
		upd_step[i] = lv_label_create(upd_steps);
		lv_obj_set_style_text_font(upd_step[i], &lv_font_montserrat_16, 0);
	}
	lv_obj_add_flag(upd_steps, LV_OBJ_FLAG_HIDDEN);
	upd_note_label = lv_label_create(pu);
	lv_label_set_text(upd_note_label, "");
	lv_obj_set_width(upd_note_label, LV_PCT(100));
	lv_obj_set_style_text_color(upd_note_label, lv_color_hex(C_WARN), 0);
	lv_obj_add_flag(upd_note_label, LV_OBJ_FLAG_HIDDEN);
	lv_obj_t *ub = upd_buttons = button_row(pu);
	upd_now_btn = button(ub, LV_SYMBOL_DOWNLOAD "  " STR_UPD_UPDATE_NOW, BUTTON_MAIN, upd_now_clicked, NULL);
	upd_restart_btn = button(ub, LV_SYMBOL_REFRESH "  " STR_UPD_RESTART_NOW, BUTTON_MAIN, upd_restart_clicked, NULL);
	upd_check_btn = button(ub, LV_SYMBOL_REFRESH "  " STR_UPD_CHECK_NOW, BUTTON_OTHER, upd_check_clicked, NULL);
	lv_obj_add_flag(upd_now_btn, LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_flag(upd_restart_btn, LV_OBJ_FLAG_HIDDEN);
	upd_list = lv_obj_create(pu); // what's waiting (upd_show_list)
	lv_obj_remove_style_all(upd_list);
	lv_obj_set_height(upd_list, LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(upd_list, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(upd_list, 8, 0);
	lv_obj_set_style_margin_top(upd_list, HEADING_SPACE, 0);
	lv_obj_remove_flag(upd_list, LV_OBJ_FLAG_SCROLLABLE);
	// Its rows' highlights reach LIST_ROW_PAD past the text (row_pressable), so the list
	// reaches that far too, its padding keeping everything else where it was: it would clip
	// them otherwise.
	lv_obj_set_width(upd_list, PANEL_TEXT_W + 2 * LIST_ROW_PAD);
	lv_obj_set_style_margin_left(upd_list, -LIST_ROW_PAD, 0);
	lv_obj_set_style_margin_right(upd_list, -LIST_ROW_PAD, 0);
	lv_obj_set_style_pad_hor(upd_list, LIST_ROW_PAD, 0);
	lv_obj_add_flag(upd_list, LV_OBJ_FLAG_HIDDEN);
	section(pu, STR_UPD_HEAD_SCHEDULE);
	// Automatic updates: on until of-update's status says otherwise (upd_auto_set)
	upd_auto_sw = lv_obj_get_child(switch_row(pu, STR_UPD_AUTO, true, upd_auto_switched), 1);
	lv_obj_t *tr = upd_time_row = lv_obj_create(pu); // the update time, opening upd_time_clicked's picker
	lv_obj_remove_style_all(tr);
	lv_obj_set_flex_flow(tr, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(tr, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(tr, 20, 0);
	lv_obj_remove_flag(tr, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *tn = lv_label_create(tr);
	lv_label_set_text(tn, STR_UPD_TIME);
	lv_obj_set_style_text_color(tn, lv_color_hex(C_TEXT), 0);
	lv_obj_set_flex_grow(tn, 1);
	upd_time_label = lv_label_create(tr);
	lv_obj_set_style_text_color(upd_time_label, lv_color_hex(C_DIM), 0);
	lv_obj_set_style_text_font(upd_time_label, &lv_font_montserrat_16, 0);
	upd_hour_set(upd_hour);
	row_pressable(tr, upd_time_clicked, NULL);
	for (int i = 0; i < 2; i++) { // under them: the time's note while they're on, and while they're off, what that means
		lv_obj_t *uh = lv_label_create(pu);
		lv_label_set_text(uh, i ? STR_UPD_AUTO_OFF : STR_UPD_TIME_NOTE);
		lv_obj_set_width(uh, LV_PCT(100));
		lv_obj_set_style_margin_top(uh, HINT_GAP, 0);
		lv_obj_set_style_text_font(uh, &lv_font_montserrat_16, 0);
		lv_obj_set_style_text_color(uh, lv_color_hex(C_DIM), 0);
		*(i ? &upd_auto_note : &upd_time_note) = uh;
	}
	upd_auto_set(true);

	// About
	lv_obj_t *pa = settings_panel_new(TAB_ABOUT);
	// Its name (name.txt), and the hostname made from it
	section(pa, STR_NAME_HEAD);
	lv_obj_t *nr = lv_obj_create(pa);
	lv_obj_remove_style_all(nr);
	lv_obj_set_flex_flow(nr, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(nr, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(nr, 20, 0);
	lv_obj_remove_flag(nr, LV_OBJ_FLAG_SCROLLABLE);
	name_label = lv_label_create(nr);
	lv_label_set_text(name_label, "");
	lv_label_set_long_mode(name_label, LV_LABEL_LONG_DOT);
	lv_obj_set_style_text_color(name_label, lv_color_hex(C_TEXT), 0);
	lv_obj_set_flex_grow(name_label, 1);
	lv_obj_set_height(name_label, lv_font_get_line_height(lv_obj_get_style_text_font(name_label, 0)));
	name_host_label = lv_label_create(nr);
	lv_label_set_text(name_host_label, "");
	lv_obj_set_style_text_color(name_host_label, lv_color_hex(C_DIM), 0);
	lv_obj_set_style_text_font(name_host_label, &lv_font_montserrat_16, 0);
	row_pressable(nr, name_clicked, NULL);
	name_refresh();
	about_build(pa); // (its own headings)
	// Erasing it for its next owner (openframe-scripts' of-reset), asked twice
	section(pa, STR_ERASE_HEAD);
	lv_obj_t *el = lv_label_create(pa);
	lv_label_set_text(el, STR_ERASE_NOTE);
	lv_obj_set_width(el, LV_PCT(100));
	lv_obj_set_style_text_font(el, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(el, lv_color_hex(C_DIM), 0);
	lv_obj_t *erow = button_row(pa);
	button(erow, LV_SYMBOL_TRASH "  " STR_ERASE_BUTTON, BUTTON_DANGER, reset_ask, NULL);
	// Information: what sprite-ping sends (system/sprite-ping), said where an owner can find it
	section(pa, STR_INFO_HEAD);
	lv_obj_t *tl = lv_label_create(pa);
	lv_label_set_text(tl, STR_INFO_PING);
	lv_obj_set_width(tl, LV_PCT(100));
	lv_obj_set_style_text_font(tl, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(tl, lv_color_hex(C_DIM), 0);
	// ... and a switch to stop them (interface.txt's ping=, yes unless no; sprite-ping's services check it), with what that means
	lv_obj_set_style_pad_right(switch_row(pa, STR_INFO_PING_SWITCH, !settings_off("ping"), ping_switched), BL_SLIDER_H / 2 + SLIDER_KNOB_PAD, 0);
	lv_obj_t *pl = lv_label_create(pa);
	lv_label_set_text(pl, STR_INFO_PING_OFF);
	lv_obj_set_width(pl, LV_PCT(100));
	lv_obj_set_style_text_font(pl, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(pl, lv_color_hex(C_DIM), 0);
	// Support: a note, and a button showing the support page as a QR code (support_open)
	section(pa, STR_SUPPORT_HEAD);
	lv_obj_t *sl = lv_label_create(pa);
	lv_label_set_text(sl, STR_SUPPORT_NOTE);
	lv_obj_set_width(sl, LV_PCT(100));
	lv_obj_set_style_text_font(sl, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(sl, lv_color_hex(C_DIM), 0);
	button(button_row(pa), STR_SUPPORT_BUTTON, BUTTON_OTHER, support_open, NULL);
	// Open source: what it's built on, and a button listing their licences (oss_open)
	section(pa, STR_OSS_HEAD);
	lv_obj_t *ol = lv_label_create(pa);
	lv_label_set_text(ol, STR_OSS_NOTE);
	lv_obj_set_width(ol, LV_PCT(100));
	lv_obj_set_style_text_font(ol, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(ol, lv_color_hex(C_DIM), 0);
	button(button_row(pa), STR_OSS_BUTTON, BUTTON_OTHER, oss_open, NULL);

	// Services: apps that run in the background (kind=service), each switched on or off
	services_build(settings_panel_new(TAB_SERVICES));

	// the first heading of each panel sits at its top, not a heading's space below it
	for (int t = 0; t < N_TABS; t++) lv_obj_set_style_margin_top(lv_obj_get_child(tab_panel[t], 0), 0, 0);
	lv_obj_set_style_margin_top(lv_obj_get_child(pn, 1), 0, 0); // under the notes, while there are none
	settings_show_tab(settings_tab_first);
	update_net(NULL); // the Network tab's dot, now there is one
	lv_timer_create(refresh_settings, 3000, NULL);
	lv_obj_add_flag(page_settings, LV_OBJ_FLAG_HIDDEN);
}

// sprite's rules over LVGL's default theme: its buttons and message boxes follow the radius
// rule as they're sized, so nothing made later can drift from it.
static lv_theme_t theme;

// A slider of the shell's being held: main.c then holds a lift longer before it's a release
// (SPRITE_SLIDER_HOLD_MS), so a finger losing contact as it works it isn't letting go.
static bool slider_held;
static void slider_held_cb(lv_event_t *e) { slider_held = lv_event_get_user_data(e) != NULL; }
uint32_t shell_release_hold_ms(void) { return slider_held ? SPRITE_SLIDER_HOLD_MS : SPRITE_DEBOUNCE_MS; }

// A slider's extra drawing room (beyond its edges) as big as its knob held: LVGL works it out
// from the knob as it is, at rest, and a held knob, SLIDER_KNOB_GROW bigger all round, was
// clipped at the ends.
static void slider_ext_cb(lv_event_t *e) {
	lv_obj_t *o = lv_event_get_target(e);
	int32_t *ext = lv_event_get_param(e);
	int32_t knob = LV_MIN(lv_obj_get_width(o), lv_obj_get_height(o)) / 2 + SLIDER_KNOB_PAD + SLIDER_KNOB_GROW + 2;
	if (*ext < knob) *ext = knob;
}

static void theme_apply(lv_theme_t *th, lv_obj_t *obj) {
	if (lv_obj_check_type(obj, &lv_button_class) || lv_obj_check_type(obj, &lv_msgbox_class))
		lv_obj_add_event_cb(obj, radius_on_size, LV_EVENT_SIZE_CHANGED, NULL);
	// A slider's knobs white, as a switch's is, so they stand out from the bar, and a known
	// size past it (SLIDER_KNOB_PAD), so what holds a slider can leave room for them.
	if (lv_obj_check_type(obj, &lv_slider_class)) {
		lv_obj_add_event_cb(obj, slider_held_cb, LV_EVENT_PRESSED, (void *)1);
		lv_obj_add_event_cb(obj, slider_held_cb, LV_EVENT_RELEASED, NULL);
		lv_obj_add_event_cb(obj, slider_held_cb, LV_EVENT_PRESS_LOST, NULL);
		// and when a drag that starts on it is taken as a scroll (drag_input's lv_indev_reset:
		// LVGL sends only this then, no release), or it stayed held: taps 0.4 s late after
		lv_obj_add_event_cb(obj, slider_held_cb, LV_EVENT_INDEV_RESET, NULL);
		lv_obj_add_event_cb(obj, slider_ext_cb, LV_EVENT_REFR_EXT_DRAW_SIZE, NULL);
		static lv_style_t knob;
		if (!knob.prop_cnt) {
			lv_style_init(&knob);
			lv_style_set_bg_color(&knob, lv_color_white());
			lv_style_set_bg_opa(&knob, LV_OPA_COVER);
			lv_style_set_pad_all(&knob, SLIDER_KNOB_PAD);
		}
		static lv_style_t held; // in place of the theme's grow, so its size is known here
		if (!held.prop_cnt) {
			lv_style_init(&held);
			lv_style_set_transform_width(&held, SLIDER_KNOB_GROW);
			lv_style_set_transform_height(&held, SLIDER_KNOB_GROW);
		}
		lv_obj_add_style(obj, &knob, LV_PART_KNOB);
		lv_obj_add_style(obj, &held, LV_PART_KNOB | LV_STATE_PRESSED);
	}
}

/* ---- the Shop: apps and screensavers to install from apps.openbeak.net. shop.c has the facts (what's offered, what's installed, how the job's going), and sprite-helper's shop-* requests do the work. Laid out as Settings is, a rail of tabs and a panel, with a page of its own for each app. ---- */

enum { SHOP_APPS, SHOP_INSTALLED, SHOP_TABS }; // (screensavers are in Apps, under a heading of their own: "Screensavers" is too long for a tab)
#define SHOP_ROW_H 84             // a row of a list: its icon, name and summary, and a button
#define SHOP_ICON 64              // the icon in a row
#define SHOP_POLL_MS 400          // how often the job's status is read while it runs
#define SHOP_LIST_OLD_MS (30 * 60 * 1000) // the list is fetched again as the Shop opens if the Shop fetched it longer ago than this, or not since Sprite started
#define SHOP_QR 150               // the QR code to an app's community, and the white margin a phone needs round it
#define SHOP_QR_MARGIN 8
#define SHOP_CARD_PAD 12          // round and between the icon and the button on the card at the top of an app's page
static lv_obj_t *shop_tab_btn[SHOP_TABS], *shop_tab_icon[SHOP_TABS], *shop_panel[SHOP_TABS];
static int shop_tab;
static char shop_page_id[48];     // the app whose page is showing ("" for none)
static lv_obj_t *shop_app_head, *shop_app_body; // an app's page: its card, name and summary, and the rest
static lv_timer_t *shop_timer;    // reads the job's status while it runs
static struct shop_job shop_job;  // as last read
static bool shop_refreshing;      // fetching the list
static double shop_fetched_ms = -1; // when the Shop last fetched it (now_ms), -1 if it hasn't since Sprite started
static char shop_req_id[48], shop_ask_id[48];  // the app asked for, and the one a removal's being asked about
static bool shop_req_remove;
// The progress shown for the job, in its row and on its page, updated in place as it goes (shop_render makes them again). Each leaves the list as its bar is deleted (shop_prog_gone), however its row or page was made again, so nothing's ever updated after it's gone.
static struct { lv_obj_t *bar, *label; } shop_prog[4];
static int n_shop_prog;

static void shop_prog_gone(lv_event_t *e) {
	lv_obj_t *bar = lv_event_get_target(e);
	for (int i = 0; i < n_shop_prog; i++)
		if (shop_prog[i].bar == bar) {
			shop_prog[i] = shop_prog[--n_shop_prog];
			break;
		}
}

static lv_obj_t *shop_panel_showing(void) { return shop_panel[shop_tab]; }
static void shop_render(void);
static void shop_page_open(const char *id);
static bool shop_busy(void) { return shop_job.state == SHOP_JOB_RUNNING; }

// An app's icon at any size, as its tile will have it
static lv_obj_t *shop_badge(lv_obj_t *parent, const struct shop_app *s, int size) {
	static struct sprite_app a; // (icon_text's stand-in for it; too big for the stack)
	memset(&a, 0, sizeof a);
	snprintf(a.name, sizeof a.name, "%s", s->name);
	snprintf(a.icon, sizeof a.icon, "%s", s->icon);
	lv_obj_t *b = lv_obj_create(parent);
	lv_obj_remove_style_all(b);
	lv_obj_set_size(b, size, size);
	lv_obj_set_style_radius(b, radius_for(size, size), 0);
	lv_obj_set_style_bg_color(b, lv_color_hex(s->color ? s->color : 0x3a4a5a), 0);
	lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
	lv_obj_remove_flag(b, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	char buf[8];
	lv_obj_t *l = lv_label_create(b);
	lv_obj_set_style_text_font(l, icon_text(&a, buf, sizeof buf, size >= ICON_SIZE), 0);
	lv_label_set_text(l, buf);
	lv_obj_set_style_text_color(l, lv_color_white(), 0);
	lv_obj_center(l);
	return b;
}

static lv_obj_t *shop_text(lv_obj_t *parent, const char *text, const lv_font_t *font, uint32_t colour) {
	lv_obj_t *l = lv_label_create(parent);
	lv_label_set_text(l, text);
	lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(l, LV_PCT(100));
	lv_obj_set_style_text_font(l, font, 0);
	lv_obj_set_style_text_color(l, lv_color_hex(colour), 0);
	return l;
}

// A bullet point: the bullet, then the text, wrapping under itself rather than under the bullet
static void shop_bullet(lv_obj_t *parent, const char *text) {
	lv_obj_t *row = lv_obj_create(parent);
	lv_obj_remove_style_all(row);
	lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_column(row, 12, 0);
	lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
	shop_text(row, LV_SYMBOL_BULLET, &pkg_font_20, C_DIM);
	lv_obj_set_width(lv_obj_get_child(row, 0), LV_SIZE_CONTENT);
	lv_obj_set_flex_grow(shop_text(row, text, &pkg_font_20, C_TEXT), 1);
}

/* the job: asking the helper, then following its status until it's done */

static void shop_prog_update(void) {
	char t[48];
	snprintf(t, sizeof t, shop_job.remove ? STR_SHOP_REMOVING : STR_SHOP_INSTALLING, shop_job.percent);
	for (int i = 0; i < n_shop_prog; i++) {
		lv_bar_set_value(shop_prog[i].bar, shop_job.percent, LV_ANIM_ON);
		lv_label_set_text(shop_prog[i].label, t);
	}
}

// name: the app's, found before the list was read again, which may no longer have it (the Shop's stopped offering it, the reason the install failed)
static void shop_failed(const char *name, bool remove, const char *reason) {
	char t[128];
	snprintf(t, sizeof t, remove ? STR_SHOP_FAILED_REMOVE : STR_SHOP_FAILED_INSTALL, name);
	late_dialog(t, reason_text(reason[0] ? reason : "error: helper.shop_failed"));
}

// The job's status, while it runs; once it's finished, the Shop as it is now, and what happened.
static void shop_poll(lv_timer_t *t) {
	struct shop_job j;
	shop_job_read(&j);
	if (j.state == SHOP_JOB_RUNNING) {
		shop_job = j;
		shop_prog_update();
		return;
	}
	lv_timer_delete(shop_timer);
	shop_timer = NULL;
	if (!j.id[0]) { // (no status at all)
		snprintf(j.id, sizeof j.id, "%s", shop_job.id);
		j.remove = shop_job.remove;
	}
	// one that ended without saying how (the helper killed, or out of memory) failed
	if (j.state == SHOP_JOB_NONE) j.state = SHOP_JOB_FAILED;
	shop_job = j;
	// what it was before, for what to say (whether it was an update, the helper noted as it began: the list may have been read again since it installed)
	struct shop_app *a = shop_find(j.id);
	char name[64];
	snprintf(name, sizeof name, "%s", a ? a->name : j.id);
	bool saver = a && a->saver, service = a && a->service, update = j.update && !j.remove;
	shop_load();
	if (j.state == SHOP_JOB_DONE) {
		char s[160];
		snprintf(s, sizeof s, j.remove ? STR_SHOP_DONE_REMOVED : update ? STR_SHOP_DONE_UPDATED : saver ? STR_SHOP_DONE_SAVER : service ? STR_SHOP_DONE_SERVICE : STR_SHOP_DONE_INSTALLED, name);
		show_toast(s, 4000);
	} else if (j.state == SHOP_JOB_FAILED) {
		shop_failed(name, j.remove, j.reason);
	}
	shop_render();
	sprite_lvgl_kick();
}

static void shop_follow(void) {
	if (!shop_timer) shop_timer = lv_timer_create(shop_poll, SHOP_POLL_MS, NULL);
}

static void shop_requested(char *reply, void *data) {
	const char *st = helper_reply_status(reply);
	if (!strcmp(st, "ok")) { shop_follow(); return; }
	shop_job_read(&shop_job); // it didn't start (busy, say): as it really is
	if (shop_job.state == SHOP_JOB_RUNNING) shop_follow();
	struct shop_app *a = shop_find(shop_req_id);
	shop_failed(a ? a->name : shop_req_id, shop_req_remove, st);
	shop_render();
}

static void shop_request(const struct shop_app *a, bool remove) {
	snprintf(shop_req_id, sizeof shop_req_id, "%s", a->id);
	shop_req_remove = remove;
	char req[96];
	snprintf(req, sizeof req, "shop-%s %s\n", remove ? "remove" : "install", a->id);
	// shown as started straight away, rather than once the helper answers
	memset(&shop_job, 0, sizeof shop_job);
	shop_job.state = SHOP_JOB_RUNNING;
	shop_job.remove = remove;
	snprintf(shop_job.id, sizeof shop_job.id, "%s", a->id);
	shop_render();
	helper_request(req, shop_requested, NULL);
}

/* an app's buttons */

static void shop_get_clicked(lv_event_t *e) { shop_request(lv_event_get_user_data(e), false); }

// Opens the app installed: its tile's, once Sprite has read its manifest
static void shop_open_clicked(lv_event_t *e) {
	const struct shop_app *s = lv_event_get_user_data(e);
	for (int i = 0; i < apps_count(); i++) {
		struct sprite_app *a = apps_get(i);
		if (!a->hidden && !a->gone && !strcmp(a->id, s->id)) { open_app(a); return; }
	}
	char t[96];
	snprintf(t, sizeof t, STR_APP_COULDNT_OPEN, s->name);
	show_toast(t, 3000);
}

// A screensaver's chosen in Settings, under Display
static void shop_choose_clicked(lv_event_t *e) {
	settings_show_tab(TAB_DISPLAY);
	show_page(page_settings);
	refresh_settings(NULL);
}

// A service is switched on and off, and its web page found, in Settings, under Services
static void shop_service_clicked(lv_event_t *e) {
	settings_show_tab(TAB_SERVICES);
	show_page(page_settings);
	refresh_settings(NULL);
}

static void shop_remove_go(lv_event_t *e) {
	dialog_close();
	struct shop_app *a = shop_find(shop_ask_id);
	if (a) shop_request(a, true);
}

static void shop_remove_clicked(lv_event_t *e) {
	const struct shop_app *a = lv_event_get_user_data(e);
	snprintf(shop_ask_id, sizeof shop_ask_id, "%s", a->id);
	char t[96];
	snprintf(t, sizeof t, STR_SHOP_REMOVE_TITLE, a->name);
	lv_obj_t *card = dialog_open(NULL, t, STR_SHOP_REMOVE_BODY, true);
	dialog_button(card, LV_SYMBOL_TRASH "  " STR_SHOP_REMOVE, BUTTON_DANGER, shop_remove_go, NULL);
	dialog_button(card, STR_COMMON_CANCEL, BUTTON_OTHER, dialog_cancel, NULL);
}

// Which of the Shop's lists an app is in: 0 apps, 1 games, 2 services, 3 screensavers
#define SHOP_KINDS 4
static int shop_kind(const struct shop_app *a) { return a->saver ? 3 : a->service ? 2 : a->game ? 1 : 0; }

// What an app's button does: Get it, Update it, Open it, (a screensaver) Choose it or (a service) find it in Settings
enum shop_act { ACT_GET, ACT_UPDATE, ACT_OPEN, ACT_CHOOSE, ACT_SERVICE };
static enum shop_act shop_act(const struct shop_app *a) {
	if (!a->installed[0]) return ACT_GET;
	if (a->listed && shop_vercmp(a->version, a->installed) > 0) return ACT_UPDATE;
	return a->saver ? ACT_CHOOSE : a->service ? ACT_SERVICE : ACT_OPEN;
}

// An app's button, or how its job's going. Getting waits while another job runs.
static void shop_action(lv_obj_t *parent, struct shop_app *a) {
	if (shop_busy() && !strcmp(shop_job.id, a->id)) {
		lv_obj_t *box = lv_obj_create(parent);
		lv_obj_remove_style_all(box);
		lv_obj_set_size(box, BUTTON_MIN_W, BUTTON_H);
		lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
		lv_obj_set_flex_align(box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_pad_row(box, 6, 0);
		lv_obj_remove_flag(box, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_t *l = lv_label_create(box);
		lv_obj_set_style_text_font(l, &pkg_font_16, 0);
		lv_obj_set_style_text_color(l, lv_color_hex(C_DIM), 0);
		lv_obj_t *bar = lv_bar_create(box);
		lv_obj_set_size(bar, LV_PCT(100), 8);
		lv_bar_set_range(bar, 0, 100);
		if (n_shop_prog < (int)(sizeof shop_prog / sizeof shop_prog[0])) {
			shop_prog[n_shop_prog].bar = bar;
			shop_prog[n_shop_prog++].label = l;
			lv_obj_add_event_cb(bar, shop_prog_gone, LV_EVENT_DELETE, NULL);
		}
		shop_prog_update();
		return;
	}
	enum shop_act act = shop_act(a);
	lv_obj_t *b = act == ACT_GET ? button(parent, STR_SHOP_GET, BUTTON_MAIN, shop_get_clicked, a) :
		act == ACT_UPDATE ? button(parent, STR_SHOP_UPDATE, BUTTON_MAIN, shop_get_clicked, a) :
		act == ACT_OPEN ? button(parent, STR_SHOP_OPEN, BUTTON_OTHER, shop_open_clicked, a) :
		act == ACT_SERVICE ? button(parent, STR_SHOP_SETTINGS, BUTTON_OTHER, shop_service_clicked, a) :
		button(parent, STR_SHOP_CHOOSE, BUTTON_OTHER, shop_choose_clicked, a);
	if (shop_busy() && (act == ACT_GET || act == ACT_UPDATE)) lv_obj_add_state(b, LV_STATE_DISABLED);
}

/* the lists */

static void shop_row_clicked(lv_event_t *e) { shop_page_open(((struct shop_app *)lv_event_get_user_data(e))->id); }

// An app in a list: its icon, name and summary, pressable for its page, with its button at the end
static void shop_row(lv_obj_t *panel, struct shop_app *a) {
	lv_obj_t *r = lv_obj_create(panel);
	lv_obj_remove_style_all(r);
	lv_obj_set_size(r, PANEL_TEXT_W + 2 * LIST_ROW_PAD, SHOP_ROW_H);
	lv_obj_set_style_translate_x(r, -LIST_ROW_PAD, 0); // its highlight reaches past the text, as a list row's does
	lv_obj_set_style_pad_hor(r, LIST_ROW_PAD, 0);
	lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(r, 16, 0);
	lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_style_bg_color(r, lv_color_white(), LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(r, LV_OPA_20, LV_STATE_PRESSED);
	lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(r, shop_row_clicked, LV_EVENT_CLICKED, a);
	rounded(r);
	shop_badge(r, a, SHOP_ICON);
	lv_obj_t *col = lv_obj_create(r);
	lv_obj_remove_style_all(col);
	lv_obj_set_height(col, LV_SIZE_CONTENT);
	lv_obj_set_flex_grow(col, 1);
	lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(col, 4, 0);
	lv_obj_remove_flag(col, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE); // the row takes the touch
	lv_obj_t *n = shop_text(col, a->name, &pkg_font_20, C_TEXT);
	lv_label_set_long_mode(n, LV_LABEL_LONG_DOT);
	lv_obj_set_height(n, lv_font_get_line_height(&pkg_font_20));
	lv_obj_t *s = shop_text(col, a->listed ? a->summary : STR_SHOP_BY_HAND, &pkg_font_16, C_DIM);
	lv_label_set_long_mode(s, LV_LABEL_LONG_DOT);
	lv_obj_set_height(s, lv_font_get_line_height(&pkg_font_16));
	shop_action(r, a);
}

static void shop_refresh(void);
static void shop_retry_clicked(lv_event_t *e) { shop_refresh(); shop_render(); }

static void shop_build_tab(int t);
// A tab made again, where it was scrolled to (a job's start and end redraw every list)
static void shop_render_tab(int t) {
	int32_t y = lv_obj_get_scroll_y(shop_panel[t]);
	shop_build_tab(t);
	lv_obj_update_layout(shop_panel[t]);
	lv_obj_scroll_to_y(shop_panel[t], y, LV_ANIM_OFF);
}

static void shop_build_tab(int t) {
	lv_obj_t *p = shop_panel[t];
	lv_obj_clean(p);
	if (t != SHOP_INSTALLED && !shop_lists_here()) { // never fetched
		if (shop_refreshing) {
			shop_text(p, STR_SHOP_LOADING, &pkg_font_16, C_DIM);
		} else {
			shop_text(p, STR_SHOP_NO_LIST, &pkg_font_20, C_WARN);
			button(button_row(p), STR_COMMON_TRY_AGAIN, BUTTON_MAIN, shop_retry_clicked, NULL);
		}
		return;
	}
	shop_text(p, t == SHOP_APPS ? STR_SHOP_FREE_NOTE : STR_SHOP_INSTALLED_NOTE, &pkg_font_16, C_DIM);
	if (t == SHOP_INSTALLED) {
		int n = 0;
		for (int i = 0; i < shop_count(); i++)
			if (shop_get(i)->installed[0]) { shop_row(p, shop_get(i)); n++; }
		if (!n) shop_text(p, STR_SHOP_NONE_INSTALLED, &pkg_font_20, C_TEXT);
		return;
	}
	// the apps, then the games, the services and the screensavers, each under a heading of their own (and the apps under one too, when there's more than one kind)
	int n[SHOP_KINDS] = { 0 }, kinds = 0;
	for (int i = 0; i < shop_count(); i++)
		if (shop_get(i)->listed) n[shop_kind(shop_get(i))]++;
	for (int k = 0; k < SHOP_KINDS; k++) kinds += n[k] > 0;
	if (!kinds) { shop_text(p, STR_SHOP_NONE_APPS, &pkg_font_20, C_TEXT); return; }
	static const char *const heads[SHOP_KINDS] = { STR_SHOP_HEAD_APPS, STR_SHOP_HEAD_GAMES, STR_SHOP_HEAD_SERVICES, STR_SHOP_HEAD_SCREENSAVERS };
	static const char *const notes[SHOP_KINDS] = { NULL, NULL, STR_SHOP_SERVICES_NOTE, STR_SHOP_SAVERS_NOTE };
	for (int k = 0; k < SHOP_KINDS; k++) {
		if (!n[k]) continue;
		if (kinds > 1) section(p, heads[k]);
		if (notes[k]) shop_text(p, notes[k], &pkg_font_16, C_DIM);
		for (int i = 0; i < shop_count(); i++)
			if (shop_get(i)->listed && shop_kind(shop_get(i)) == k) shop_row(p, shop_get(i));
	}
}

/* an app's page */

static void shop_page_build(void);
// An app's page made again, where it was scrolled to (shop_page_open starts it at the top)
static void shop_page_render(void) {
	int32_t y = lv_obj_get_scroll_y(page_shopapp);
	shop_page_build();
	lv_obj_update_layout(page_shopapp);
	lv_obj_scroll_to_y(page_shopapp, y, LV_ANIM_OFF);
}

static void shop_page_build(void) {
	lv_obj_clean(shop_app_head);
	lv_obj_clean(shop_app_body);
	struct shop_app *a = shop_page_id[0] ? shop_find(shop_page_id) : NULL;
	if (!a) { // gone from the Shop (removed, and not offered)
		shop_page_id[0] = 0;
		if (showing(page_shopapp)) show_page(page_shop);
		return;
	}
	// its name, summary and maker, then a card with its icon and its button at the right, as wide as the back button's reach past the content's edge
	lv_obj_t *head = shop_app_head;
	lv_obj_t *col = lv_obj_create(head);
	lv_obj_remove_style_all(col);
	lv_obj_set_height(col, LV_SIZE_CONTENT);
	lv_obj_set_flex_grow(col, 1);
	lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(col, 6, 0);
	lv_obj_remove_flag(col, LV_OBJ_FLAG_SCROLLABLE);
	shop_text(col, a->name, &pkg_font_28, C_TEXT);
	shop_text(col, a->listed ? a->summary : STR_SHOP_BY_HAND, &pkg_font_20, C_DIM);
	if (a->author[0]) {
		char by[160];
		snprintf(by, sizeof by, STR_SHOP_BY, a->author);
		shop_text(col, by, &pkg_font_16, C_DIM);
	}
	lv_obj_t *card = lv_obj_create(head);
	lv_obj_remove_style_all(card);
	lv_obj_set_size(card, BACK_X + BACK_W - CONTENT_X, LV_SIZE_CONTENT);
	lv_obj_set_style_bg_color(card, lv_color_hex(C_CARD), 0);
	lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
	lv_obj_set_style_pad_all(card, SHOP_CARD_PAD, 0);
	lv_obj_set_style_pad_row(card, SHOP_CARD_PAD, 0);
	lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
	rounded(card);
	shop_badge(card, a, ICON_SIZE);
	shop_action(card, a);
	lv_obj_set_width(lv_obj_get_child(card, -1), LV_PCT(100)); // its button, or its progress, fills it

	// what it is, a label to each paragraph
	char para[sizeof a->description];
	snprintf(para, sizeof para, "%s", a->description);
	char *save = NULL;
	for (char *p = strtok_r(para, "\n", &save); p; p = strtok_r(NULL, "\n", &save))
		shop_text(shop_app_body, p, &pkg_font_20, C_TEXT);

	// what it may reach, beyond the screen, a bullet point to each
	section(shop_app_body, STR_SHOP_HEAD_USES);
	bool net = strstr(a->allow, "network"), mic = strstr(a->allow, "microphone"), snd = mic || strstr(a->allow, "sound");
	bool media = strstr(a->allow, "media"), music = !media && strstr(a->allow, "music"); // (media takes in music's)
	if (net) shop_bullet(shop_app_body, STR_SHOP_USES_NETWORK);
	if (snd) shop_bullet(shop_app_body, STR_SHOP_USES_SOUND);
	if (mic) shop_bullet(shop_app_body, STR_SHOP_USES_MICROPHONE);
	if (music) shop_bullet(shop_app_body, STR_SHOP_USES_MUSIC);
	if (media) shop_bullet(shop_app_body, STR_SHOP_USES_MEDIA);
	if (a->service && strstr(a->allow, "lowports")) shop_bullet(shop_app_body, STR_SHOP_USES_LOWPORTS);
	if (a->service && strstr(a->allow, "name")) shop_bullet(shop_app_body, STR_SHOP_USES_NAME);
	if (a->service) shop_bullet(shop_app_body, STR_SHOP_USES_BACKGROUND);
	if (!net && !snd && !music && !media) shop_text(shop_app_body, STR_SHOP_USES_NOTHING, &pkg_font_20, C_TEXT);

	// where to ask about it: its community, else its source, as a QR code to scan (there's no browser here)
	section(shop_app_body, STR_SHOP_HEAD_HELP);
	const char *url = a->community[0] ? a->community : a->source;
	char note[400];
	snprintf(note, sizeof note, url[0] ? STR_SHOP_HELP_NOTE : STR_SHOP_HELP_NOWHERE, a->name);
	if (!url[0]) {
		shop_text(shop_app_body, note, &pkg_font_20, C_TEXT);
	} else {
		lv_obj_t *hr = lv_obj_create(shop_app_body);
		lv_obj_remove_style_all(hr);
		lv_obj_set_size(hr, LV_PCT(100), LV_SIZE_CONTENT);
		lv_obj_set_flex_flow(hr, LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(hr, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
		lv_obj_set_style_pad_column(hr, 24, 0);
		lv_obj_remove_flag(hr, LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_t *qr = lv_qrcode_create(hr);
		lv_qrcode_set_size(qr, SHOP_QR);
		lv_qrcode_set_dark_color(qr, lv_color_black());
		lv_qrcode_set_light_color(qr, lv_color_white());
		lv_qrcode_update(qr, url, strlen(url));
		lv_obj_set_style_border_color(qr, lv_color_white(), 0);
		lv_obj_set_style_border_width(qr, SHOP_QR_MARGIN, 0);
		lv_obj_t *hc = lv_obj_create(hr);
		lv_obj_remove_style_all(hc);
		lv_obj_set_height(hc, LV_SIZE_CONTENT);
		lv_obj_set_flex_grow(hc, 1);
		lv_obj_set_flex_flow(hc, LV_FLEX_FLOW_COLUMN);
		lv_obj_set_style_pad_row(hc, 12, 0);
		lv_obj_remove_flag(hc, LV_OBJ_FLAG_SCROLLABLE);
		shop_text(hc, note, &pkg_font_20, C_TEXT);
		shop_text(hc, url, &pkg_font_16, C_DIM);
	}

	// the details
	section(shop_app_body, STR_SHOP_HEAD_DETAILS);
	char v[160];
	if (a->installed[0] && strcmp(a->installed, a->version)) snprintf(v, sizeof v, STR_SHOP_VERSION_UPDATE, a->version, a->installed);
	else snprintf(v, sizeof v, "%s", a->version);
	info_row(shop_app_body, STR_SHOP_DETAIL_VERSION, v);
	if (a->size_kb > 0) {
		snprintf(v, sizeof v, STR_SHOP_SIZE_MB, a->size_kb / 1024.0);
		info_row(shop_app_body, STR_SHOP_DETAIL_SIZE, v);
	}
	if (a->licence[0]) info_row(shop_app_body, STR_SHOP_DETAIL_LICENCE, a->licence);
	if (a->source[0]) info_row(shop_app_body, STR_SHOP_DETAIL_SOURCE, a->source);

	// removing it, at the foot, away from its other button
	if (a->installed[0]) {
		lv_obj_t *br = button_row(shop_app_body);
		lv_obj_set_style_margin_top(br, 12, 0);
		lv_obj_t *r = button(br, LV_SYMBOL_TRASH "  " STR_SHOP_REMOVE, BUTTON_DANGER, shop_remove_clicked, a);
		if (shop_busy()) lv_obj_add_state(r, LV_STATE_DISABLED);
	}
}

static void shop_page_open(const char *id) {
	snprintf(shop_page_id, sizeof shop_page_id, "%s", id);
	shop_page_render();
	show_page(page_shopapp);
	lv_obj_scroll_to_y(page_shopapp, 0, LV_ANIM_OFF);
}

static void shop_page_back(lv_event_t *e) {
	shop_page_id[0] = 0;
	show_page(page_shop);
}

/* opening it */

// Every list, and the app's page if one's showing: what's offered or installed, and the job, may have changed any of them.
static void shop_render(void) {
	n_shop_prog = 0;
	for (int t = 0; t < SHOP_TABS; t++) shop_render_tab(t);
	if (shop_page_id[0]) shop_page_render();
}

static void shop_refreshed(char *reply, void *data) {
	shop_refreshing = false;
	// (failing, the list there is stays, or the tabs say it couldn't be fetched, and it's fetched again as the Shop next opens)
	if (!strcmp(helper_reply_status(reply), "ok")) shop_fetched_ms = now_ms();
	shop_load();
	shop_render();
	sprite_lvgl_kick();
}

// The list, fetched again (a second or so). Not while a job runs, which fetches it itself.
static void shop_refresh(void) {
	if (shop_refreshing || shop_busy()) return;
	shop_refreshing = true;
	helper_request("shop-refresh\n", shop_refreshed, NULL);
}

static void shop_show_tab(int t) {
	shop_tab = t;
	for (int i = 0; i < SHOP_TABS; i++) {
		if (i == t) {
			lv_obj_remove_flag(shop_panel[i], LV_OBJ_FLAG_HIDDEN);
			lv_obj_add_state(shop_tab_btn[i], LV_STATE_CHECKED);
		} else {
			lv_obj_add_flag(shop_panel[i], LV_OBJ_FLAG_HIDDEN);
			lv_obj_remove_state(shop_tab_btn[i], LV_STATE_CHECKED);
		}
		lv_obj_set_style_text_color(shop_tab_icon[i], lv_color_hex(i == t ? C_ACCENT : C_TEXT), 0);
	}
	lv_obj_scroll_to_y(shop_panel[t], 0, LV_ANIM_OFF);
}

static void shop_tab_clicked(lv_event_t *e) { shop_show_tab((int)(intptr_t)lv_event_get_user_data(e)); }

// From its tile: what's offered and installed as it is now, the job if one's running (begun before Sprite last started, say), and the list fetched again if it's old.
static void shop_open(void) {
	shop_job_read(&shop_job);
	if (shop_busy()) shop_follow();
	shop_load();
	shop_page_id[0] = 0;
	if (!shop_lists_here() || shop_fetched_ms < 0 || now_ms() - shop_fetched_ms > SHOP_LIST_OLD_MS) shop_refresh();
	shop_render();
	shop_show_tab(SHOP_APPS); // at its first tab, as Settings opens at its
	show_page(page_shop);
}

// A rail for a page with tabs (Settings, the Shop): Home at its top, then its tabs.
static lv_obj_t *rail_new(lv_obj_t *page) {
	lv_obj_t *rail = lv_obj_create(page);
	lv_obj_remove_style_all(rail);
	lv_obj_set_size(rail, RAIL_W, SPRITE_H - BAR_H);
	lv_obj_set_style_bg_color(rail, lv_color_hex(C_RAIL), 0);
	lv_obj_set_style_bg_opa(rail, LV_OPA_COVER, 0);
	lv_obj_set_flex_flow(rail, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_hor(rail, RAIL_PAD, 0);
	lv_obj_set_style_pad_top(rail, BACK_TOP, 0);
	lv_obj_set_style_pad_bottom(rail, CONTENT_TOP, 0);
	lv_obj_set_style_pad_row(rail, 4, 0);
	lv_obj_remove_flag(rail, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *home = back_button(rail, STR_BACK_HOME, back_clicked, NULL); // the tabs' width: its arrow and colour set it apart
	lv_obj_set_style_margin_bottom(home, HEADING_SPACE, 0);
	return rail;
}

static void build_shop(lv_obj_t *scr) {
	page_shop = lv_obj_create(scr);
	lv_obj_remove_style_all(page_shop);
	lv_obj_set_size(page_shop, SPRITE_W, SPRITE_H - BAR_H);
	lv_obj_set_pos(page_shop, 0, BAR_H);
	lv_obj_remove_flag(page_shop, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *rail = rail_new(page_shop);
	const char *glyph[SHOP_TABS] = { UI_ICON_LAYOUT_GRID, UI_ICON_PACKAGE };
	const char *name[SHOP_TABS] = { STR_SHOP_TAB_APPS, STR_SHOP_TAB_INSTALLED };
	for (int t = 0; t < SHOP_TABS; t++) {
		shop_tab_btn[t] = rail_tab(rail, glyph[t], name[t], shop_tab_clicked, (void *)(intptr_t)t, &shop_tab_icon[t]);
		shop_panel[t] = panel_new(page_shop);
	}
	shop_show_tab(SHOP_APPS);
	lv_obj_add_flag(page_shop, LV_OBJ_FLAG_HIDDEN);

	page_shopapp = list_page(scr);
	lv_obj_t *br = button_row(page_shopapp);
	lv_obj_set_style_translate_x(br, BACK_X - CONTENT_X, 0); // the back button's place (BACK_X)
	back_button(br, STR_BACK_SHOP, shop_page_back, NULL);
	lv_obj_t *head = shop_app_head = lv_obj_create(page_shopapp);
	lv_obj_remove_style_all(head);
	lv_obj_set_size(head, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(head, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START); // the name, summary and maker centred beside the card
	lv_obj_set_style_pad_column(head, 24, 0);
	lv_obj_set_style_pad_bottom(head, 8, 0); // a little more room under the card than the page's rows have
	lv_obj_remove_flag(head, LV_OBJ_FLAG_SCROLLABLE);
	shop_app_body = lv_obj_create(page_shopapp);
	lv_obj_remove_style_all(shop_app_body);
	lv_obj_set_size(shop_app_body, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(shop_app_body, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(shop_app_body, 12, 0);
	lv_obj_remove_flag(shop_app_body, LV_OBJ_FLAG_SCROLLABLE);
}

/* ---- Alarms: a built-in (apps/alarms.app, builtin=alarms), from its tile, the bar's clock, or
   the bell beside it while an alarm's set. alarms.c keeps them and says when one rings; here are
   its page (the alarms, a card each, full width, with what it's set to and its switch), the
   page for setting one (its time, days, how long it rings, its snooze and its volume), and the
   screen that shows over everything while one rings. ---- */

#define AL_CARD_H 88          // (more with a line for its snooze)
#define AL_CARD_SNOOZED_H 108
#define AL_CARD_PAD 24
#define AL_CARD_TEXT_X(h24) ((h24) ? 170 : 200) // its words, after the time (and am or pm)
#define AL_DAY_W BUTTON_H // a day's button on the alarm's page, square: as its - and + are
#define AL_RIGHT_GAP 12   // between the rows of the alarm's page's right column
#define AL_SIDE_IN 24     // the time and that column, in from the page's sides by this
#define AL_VOLUME_GAP 24  // more, over the alarm's volume
#define AL_DIGIT_W 104    // the time's hours and minutes, each a column with a button above and below
// the ring screen's, over the flip clock: its buttons under its pairs of flaps (each 2 x 150 + 14 wide, 56 apart)
#define AL_RING_BTN_W 314
#define AL_RING_BTN_H 96
#define AL_RING_BTN_GAP 56
#define AL_RING_BTN_BOTTOM 36
#define AL_RING_LABEL_Y 283 // (halfway between the flaps and the buttons)
#define AL_RING_LABEL_W 460
#define AL_RING_DIM 0x8b97a3 // (the flip clock's own dim)

static const int al_minutes[] = { 1, 2, 3, 5, 10, 15, 20, 30 }; // the choices for ringing and snoozing
static lv_obj_t *al_list, *al_note, *al_ring_val, *al_snooze_val, *al_vol, *al_vol_note;
static int ring_volume = 70, ring_snooze_min = 5; // the ringing alarm's (shell_alarm_ring)
static struct alarm *al_editing;  // the alarm the alarm's page is setting (NULL: a new one)
static struct alarm al_edit;      // ... as it's being set
static lv_obj_t *al_hour, *al_min, *al_ampm, *al_days[7], *al_days_text, *al_delete;
static lv_obj_t *ring_scr, *ring_label, *ring_snooze;
static lv_timer_t *ring_timer;
// The cards whose volume is the alarm's while it rings (al_ring_audio), and the control muting what plays (mute), and what each was
#define RING_VOLS 3
static struct ring_vol { char card[32], ctl[64]; struct audio_level lvl; int set; bool mute; int from, fade_from; } ring_vols[RING_VOLS]; // (set: the level it took, -1 till it's been set. A mute's from: the level it fades back up to, as it sounds; fade_from: where its fade out began)
static int ring_vols_n;
static lv_timer_t *ring_vol_timer;     // waiting for the sound to start, to raise the volume in its silence
static lv_timer_t *ring_hush_timer;    // ... and before that, the cards turned down, for what was playing to stop
static bool ring_hushing;              // (meanwhile: the alarm's volume is 0)
static bool ring_sound_on;             // the alarm's sound has started (its volume can go up)
static lv_timer_t *ring_fade_timer;    // what plays fading out as it rings, or back in after
static int ring_fade_dir;              // ... -1 out, 1 in (0: not fading)
static uint32_t ring_fade_at;          // ... since
static bool ring_decided;              // whether what plays is muted or stopped has been decided (it waits for of-audio's status, ringing as Sprite starts)
static bool ring_waiting;              // ringing before of-audio's status is known (as Sprite starts): its sound waits for it, RING_STATUS_MAX_MS at most
static bool ring_on_alert;             // the sound was started on of-audio's alert device (not the default)
static lv_timer_t *ring_restore_timer; // ... and after it's stopped, to put the volume back once it's quite gone
static uint32_t ring_vol_wait;
static char ring_name[80];             // what the ring screen says (the alarm's name)
static uint32_t ring_glance_at;

static const char *const al_day_names[7] = { STR_ALARMS_MON, STR_ALARMS_TUE, STR_ALARMS_WED, STR_ALARMS_THU, STR_ALARMS_FRI, STR_ALARMS_SAT, STR_ALARMS_SUN };

// A time as the clock shows them: 07:30, or 7:30 am
static void al_time_text(char *o, size_t n, int h, int m) {
	if (clock_24) snprintf(o, n, "%02d:%02d", h, m);
	else snprintf(o, n, "%d:%02d %s", h % 12 ? h % 12 : 12, m, h < 12 ? "am" : "pm");
}

// Its days, as words: Weekdays, Every day, Mon, Wed, Fri; or once, Today or Tomorrow (by when it'll ring)
static void al_days_words(char *o, size_t n, const struct alarm *a) {
	if (!a->days) {
		long long t = alarms_when(a);
		time_t now = time(NULL), at = (time_t)t;
		struct tm tn, ta;
		localtime_r(&now, &tn);
		localtime_r(&at, &ta);
		snprintf(o, n, "%s", !a->on || !t ? STR_ALARMS_ONCE : ta.tm_yday == tn.tm_yday && ta.tm_year == tn.tm_year ? STR_ALARMS_TODAY : STR_ALARMS_TOMORROW);
		return;
	}
	if (a->days == 0x7f) { snprintf(o, n, "%s", STR_ALARMS_EVERY_DAY); return; }
	if (a->days == 0x1f) { snprintf(o, n, "%s", STR_ALARMS_WEEKDAYS); return; }
	if (a->days == 0x60) { snprintf(o, n, "%s", STR_ALARMS_WEEKENDS); return; }
	size_t k = 0;
	o[0] = 0;
	for (int i = 0; i < 7; i++)
		if (a->days & (1 << i)) k += snprintf(o + k, k < n ? n - k : 0, "%s%s", k ? ", " : "", al_day_names[i]);
}

static void al_minutes_text(char *o, size_t n, int m) {
	if (m == 1) snprintf(o, n, "%s", STR_ALARMS_ONE_MINUTE);
	else snprintf(o, n, STR_ALARMS_MINUTES, m);
}

/* the bar's bell: while an alarm's set (or snoozed), beside the date; amber while the time isn't known, as nothing rings then */

static void al_bell_place(void) {
	if (!bar_bell) return;
	lv_obj_update_layout(bar_date);
	lv_obj_align_to(bar_bell, bar_date, LV_ALIGN_OUT_RIGHT_MID, 4, 0);
}
static void al_bell_update(void) {
	if (!bar_bell) return;
	bool set = alarms_next(NULL) != 0 || alarms_ringing() >= 0;
	if (set == lv_obj_has_flag(bar_bell, LV_OBJ_FLAG_HIDDEN)) {
		if (set) lv_obj_remove_flag(bar_bell, LV_OBJ_FLAG_HIDDEN);
		else lv_obj_add_flag(bar_bell, LV_OBJ_FLAG_HIDDEN);
	}
	static int was = -1; // (set only when it changes: setting it redraws it)
	int known = shell_time_known();
	if (known != was) lv_obj_set_style_text_color(lv_obj_get_child(bar_bell, 0), lv_color_hex(known ? C_DIM : C_WARN), 0);
	was = known;
}

/* the Alarms page */

static void al_open_edit(struct alarm *a);
static void al_list_show(void);
static void al_edit_show(void);

// The volume's the sound card's: with none the OpenFrame sets (Direct to DAC), the amplifier's
static bool al_vol_here(void) { return aud_can_slide() || !aud_known || ring_alert(); } // (with of-audio's alert device, it's the OpenFrame's own speaker's, direct or not)

static void al_card_clicked(lv_event_t *e) { al_open_edit(lv_event_get_user_data(e)); }

static void al_list_show_cb(void *unused) { al_list_show(); }

static void al_switched(lv_event_t *e) {
	struct alarm *a = lv_event_get_user_data(e);
	a->on = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
	if (!alarms_changed(a)) show_toast(STR_ALARMS_SAVE_FAILED, 5000); // (switched off, its snooze goes too)
	lv_async_call(al_list_show_cb, NULL); // (not from inside the switch's own event: the list, the switch with it, is made again)
	al_bell_update();
}

static void al_card(struct alarm *a) {
	lv_obj_t *c = lv_obj_create(al_list);
	lv_obj_remove_style_all(c);
	lv_obj_set_size(c, LV_PCT(100), a->snooze ? AL_CARD_SNOOZED_H : AL_CARD_H);
	lv_obj_set_style_bg_color(c, lv_color_hex(C_CARD), 0);
	lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
	lv_obj_set_style_bg_color(c, lv_color_hex(0x2a3440), LV_STATE_PRESSED);
	lv_obj_set_style_pad_hor(c, AL_CARD_PAD, 0);
	lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(c, al_card_clicked, LV_EVENT_CLICKED, a);
	rounded(c);
	uint32_t col = a->on || a->snooze ? C_TEXT : C_DIM;
	char t[48];
	if (clock_24) snprintf(t, sizeof t, "%02d:%02d", a->hour, a->min);
	else snprintf(t, sizeof t, "%d:%02d", a->hour % 12 ? a->hour % 12 : 12, a->min);
	lv_obj_t *tl = lv_label_create(c);
	lv_label_set_text(tl, t);
	lv_obj_set_style_text_font(tl, &sprite_clock_56, 0);
	lv_obj_set_style_text_color(tl, lv_color_hex(col), 0);
	lv_obj_align(tl, LV_ALIGN_LEFT_MID, 0, 0);
	if (!clock_24) {
		lv_obj_t *ap = lv_label_create(c);
		lv_label_set_text(ap, a->hour < 12 ? "am" : "pm");
		lv_obj_set_style_text_color(ap, lv_color_hex(col), 0);
		lv_obj_align_to(ap, tl, LV_ALIGN_OUT_RIGHT_BOTTOM, 6, -10);
	}
	// what days, what it's set to, and if it's snoozed, till when
	lv_obj_t *words = lv_obj_create(c);
	lv_obj_remove_style_all(words);
	lv_obj_set_size(words, SPRITE_W - 2 * BACK_X - 2 * AL_CARD_PAD - AL_CARD_TEXT_X(clock_24) - 72 - 16, LV_SIZE_CONTENT); // (up to the switch)
	lv_obj_set_flex_flow(words, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(words, 4, 0);
	lv_obj_remove_flag(words, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	lv_obj_align(words, LV_ALIGN_LEFT_MID, AL_CARD_TEXT_X(clock_24), 0);
	lv_obj_t *dl = lv_label_create(words);
	al_days_words(t, sizeof t, a);
	lv_label_set_text(dl, t);
	lv_obj_set_style_text_color(dl, lv_color_hex(col), 0);
	lv_obj_set_size(dl, LV_PCT(100), lv_font_get_line_height(lv_obj_get_style_text_font(dl, 0)));
	lv_label_set_long_mode(dl, LV_LABEL_LONG_DOT);
	char r[24], z[24], sum[96];
	al_minutes_text(r, sizeof r, a->ring_min);
	al_minutes_text(z, sizeof z, a->snooze_min);
	if (al_vol_here()) snprintf(sum, sizeof sum, STR_ALARMS_SUMMARY, r, z, a->volume);
	else snprintf(sum, sizeof sum, STR_ALARMS_SUMMARY_DIRECT, r, z);
	lv_obj_t *su = lv_label_create(words);
	lv_label_set_text(su, sum);
	lv_obj_set_style_text_font(su, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(su, lv_color_hex(C_DIM), 0);
	lv_obj_set_size(su, LV_PCT(100), lv_font_get_line_height(&lv_font_montserrat_16)); // (one line: its end dotted if it's too long, not wrapped)
	lv_label_set_long_mode(su, LV_LABEL_LONG_DOT);
	if (a->snooze) {
		time_t s = (time_t)a->snooze;
		struct tm tm;
		localtime_r(&s, &tm);
		char hm[24], line[64];
		al_time_text(hm, sizeof hm, tm.tm_hour, tm.tm_min);
		snprintf(line, sizeof line, STR_ALARMS_SNOOZED_TILL, hm);
		lv_obj_t *sl = lv_label_create(words);
		lv_label_set_text(sl, line);
		lv_obj_set_style_text_font(sl, &lv_font_montserrat_16, 0);
		lv_obj_set_style_text_color(sl, lv_color_hex(C_ACCENT), 0);
	}
	lv_obj_t *sw = lv_switch_create(c);
	lv_obj_set_size(sw, 72, 38);
	lv_obj_align(sw, LV_ALIGN_RIGHT_MID, 0, 0);
	lv_obj_set_ext_click_area(sw, 20);
	if (a->on || a->snooze) lv_obj_add_state(sw, LV_STATE_CHECKED); // (a once alarm, snoozed, is still to ring: on till that's done, or it's switched off)
	lv_obj_add_event_cb(sw, al_switched, LV_EVENT_VALUE_CHANGED, a);
}

static void al_list_show(void) {
	if (!al_list) return;
	lv_obj_clean(al_list);
	if (!shell_time_known()) lv_obj_remove_flag(al_note, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(al_note, LV_OBJ_FLAG_HIDDEN);
	if (!alarms_count()) {
		lv_obj_t *l = lv_label_create(al_list);
		lv_label_set_text(l, STR_ALARMS_NONE);
		lv_obj_set_style_text_color(l, lv_color_hex(C_DIM), 0);
		lv_obj_set_style_pad_ver(l, 12, 0);
		lv_obj_set_style_pad_left(l, AL_CARD_PAD, 0); // (in as far as a card's words would be)
	}
	for (int i = 0; i < alarms_count(); i++) al_card(alarms_get(i));
}

static void alarms_page_open(void) {
	alarms_init();
	bar_vol_hide();
	pull_dismiss();
	bar_leave_app();
	al_list_show();
	show_page(page_alarms);
	lv_obj_scroll_to_y(page_alarms, 0, LV_ANIM_OFF);
}

static void al_back_home(lv_event_t *e) { show_page(page_home); }
static void al_new_clicked(lv_event_t *e) {
	if (alarms_count() >= ALARMS_MAX) {
		lv_obj_t *card = dialog_open(NULL, STR_ALARMS_FULL, NULL, true);
		dialog_button(card, STR_COMMON_OK, BUTTON_MAIN, dialog_cancel, NULL);
		return;
	}
	al_open_edit(NULL);
}

// A step through al_minutes: user data is which (0 ringing, 1 snoozing) * 2, +1 for longer
static void al_minutes_step(lv_event_t *e) {
	intptr_t u = (intptr_t)lv_event_get_user_data(e);
	int cur = u / 2 ? al_edit.snooze_min : al_edit.ring_min, n = sizeof al_minutes / sizeof al_minutes[0], i = 0;
	while (i < n - 1 && al_minutes[i] < cur) i++; // the first that isn't shorter (one set by hand may be between two)
	if (!(u % 2)) i--;
	else if (al_minutes[i] == cur) i++;
	if (i < 0) i = 0;
	if (i > n - 1) i = n - 1;
	if (u / 2) al_edit.snooze_min = al_minutes[i];
	else al_edit.ring_min = al_minutes[i];
	al_edit_show();
}

// A row: its name at the left, and at the right [-] value [+] (in the alarm's page's right column, under its days)
static lv_obj_t *al_stepper_row(lv_obj_t *parent, const char *name, int which, lv_obj_t **val) {
	lv_obj_t *row = lv_obj_create(parent);
	lv_obj_remove_style_all(row);
	lv_obj_set_size(row, LV_PCT(100), ROW_H);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(row, 8, 0);
	lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *l = lv_label_create(row);
	lv_label_set_text(l, name);
	lv_obj_set_style_text_color(l, lv_color_hex(C_TEXT), 0);
	lv_obj_set_flex_grow(l, 1);
	lv_obj_set_width(button(row, LV_SYMBOL_MINUS, BUTTON_OTHER, al_minutes_step, (void *)(intptr_t)(which * 2)), BUTTON_H);
	*val = lv_label_create(row);
	lv_obj_set_width(*val, 112);
	lv_obj_set_style_text_align(*val, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_text_color(*val, lv_color_hex(C_TEXT), 0);
	lv_label_set_text(*val, "");
	lv_obj_set_width(button(row, LV_SYMBOL_PLUS, BUTTON_OTHER, al_minutes_step, (void *)(intptr_t)(which * 2 + 1)), BUTTON_H);
	return row;
}

static void al_vol_changed(lv_event_t *e) { al_edit.volume = lv_slider_get_value(al_vol); }
static void al_try_clicked(lv_event_t *e) {
	al_edit.volume = lv_slider_get_value(al_vol);
	alarms_try(&al_edit); // (as it's set here, saved or not)
}

// A row of the back button at the left and a button (or two) at the right: the screen's top
static lv_obj_t *al_top_row(lv_obj_t *page) {
	lv_obj_t *r = button_row(page);
	lv_obj_set_width(r, SPRITE_W - 2 * BACK_X);
	lv_obj_set_style_translate_x(r, BACK_X - CONTENT_X, 0); // the back button's place (BACK_X)
	lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(r, BUTTON_GAP, 0);
	return r;
}
static lv_obj_t *al_spacer(lv_obj_t *row) {
	lv_obj_t *s = lv_obj_create(row);
	lv_obj_remove_style_all(s);
	lv_obj_set_height(s, 1);
	lv_obj_set_flex_grow(s, 1);
	return s;
}

static void build_alarms(lv_obj_t *scr) {
	page_alarms = list_page(scr);
	lv_obj_t *top = al_top_row(page_alarms);
	back_button(top, STR_BACK_HOME, al_back_home, NULL);
	al_spacer(top);
	button(top, LV_SYMBOL_PLUS "  " STR_ALARMS_NEW, BUTTON_MAIN, al_new_clicked, NULL);
	al_note = lv_label_create(page_alarms);
	lv_label_set_text(al_note, STR_ALARMS_TIME_UNKNOWN);
	lv_label_set_long_mode(al_note, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(al_note, LV_PCT(100));
	lv_obj_set_style_text_color(al_note, lv_color_hex(C_WARN), 0);
	lv_obj_add_flag(al_note, LV_OBJ_FLAG_HIDDEN);
	// the cards, full width: BACK_X in from each side, as the buttons above are, and as far below them as they're below the bar
	al_list = lv_obj_create(page_alarms);
	lv_obj_remove_style_all(al_list);
	lv_obj_set_size(al_list, SPRITE_W - 2 * BACK_X, LV_SIZE_CONTENT);
	lv_obj_set_style_translate_x(al_list, BACK_X - CONTENT_X, 0);
	lv_obj_set_style_margin_top(al_list, BACK_TOP - ROW_GAP, 0);
	lv_obj_set_flex_flow(al_list, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(al_list, ROW_GAP, 0);
	lv_obj_remove_flag(al_list, LV_OBJ_FLAG_SCROLLABLE);
}

/* the alarm's page: its time, its days, how long it rings, its snooze, its volume; Save, and
   Delete for one already set */

static void al_edit_show(void) {
	char t[8];
	int h = al_edit.hour;
	if (!clock_24) h = h % 12 ? h % 12 : 12;
	snprintf(t, sizeof t, clock_24 ? "%02d" : "%d", h);
	lv_label_set_text(al_hour, t);
	snprintf(t, sizeof t, "%02d", al_edit.min);
	lv_label_set_text(al_min, t);
	lv_label_set_text(al_ampm, al_edit.hour < 12 ? "am" : "pm");
	for (int i = 0; i < 7; i++) {
		if (al_edit.days & (1 << i)) lv_obj_add_state(al_days[i], LV_STATE_CHECKED);
		else lv_obj_remove_state(al_days[i], LV_STATE_CHECKED);
	}
	char w[96];
	if (!al_edit.days) {
		char hm[24];
		al_time_text(hm, sizeof hm, al_edit.hour, al_edit.min);
		snprintf(w, sizeof w, STR_ALARMS_ONCE_AT, hm);
	} else {
		al_days_words(w, sizeof w, &al_edit);
	}
	lv_label_set_text(al_days_text, w);
	char t2[32];
	al_minutes_text(t2, sizeof t2, al_edit.ring_min);
	set_text(al_ring_val, t2);
	al_minutes_text(t2, sizeof t2, al_edit.snooze_min);
	set_text(al_snooze_val, t2);
	if (!lv_obj_has_state(al_vol, LV_STATE_PRESSED)) lv_slider_set_value(al_vol, al_edit.volume, LV_ANIM_OFF);
	show_if(al_vol, al_vol_here());
	show_if(al_vol_note, !al_vol_here());
}

static struct alarm al_edit_was; // al_edit as it was opened: Back says if it's been changed
static bool al_edit_open;        // the alarm's page left by the home pill, say, mid-way: Alarms comes back to it as it was

static void al_open_edit(struct alarm *a) {
	al_editing = a;
	al_edit_open = true;
	if (a) {
		al_edit = *a;
	} else {
		memset(&al_edit, 0, sizeof al_edit);
		al_edit.on = true;
		// the next hour on the hour, a guess as good as any
		time_t now = time(NULL);
		struct tm tm;
		localtime_r(&now, &tm);
		al_edit.hour = shell_time_known() ? (tm.tm_hour + 1) % 24 : 7;
		snprintf(al_edit.sound, sizeof al_edit.sound, "chime");
		alarms_defaults(&al_edit, true);
	}
	if (a) lv_obj_remove_flag(al_delete, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(al_delete, LV_OBJ_FLAG_HIDDEN);
	if (clock_24) lv_obj_add_flag(al_ampm, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_remove_flag(al_ampm, LV_OBJ_FLAG_HIDDEN);
	al_edit_was = al_edit;
	al_edit_show();
	show_page(page_alarm);
	lv_obj_scroll_to_y(page_alarm, 0, LV_ANIM_OFF);
}

static bool al_edit_changed(void) {
	const struct alarm *a = &al_edit, *b = &al_edit_was;
	return a->hour != b->hour || a->min != b->min || a->days != b->days || a->ring_min != b->ring_min || a->snooze_min != b->snooze_min ||
	       a->volume != b->volume || strcmp(a->sound, b->sound) || strcmp(a->label, b->label);
}

static void al_edit_leave(void) {
	al_edit_open = false;
	alarms_page_open();
}
static void al_edit_discard(lv_event_t *e) {
	dialog_close();
	al_edit_leave();
}
// Back asks first if anything's been changed: Cancel stays on the page as it is
static void al_edit_back(lv_event_t *e) {
	if (!al_edit_changed()) { al_edit_leave(); return; }
	lv_obj_t *card = dialog_open(NULL, STR_ALARMS_NOT_SAVED, al_editing ? STR_ALARMS_NOT_SAVED_CHANGED : STR_ALARMS_NOT_SAVED_NEW, true);
	dialog_button(card, STR_ALARMS_DISCARD, BUTTON_DANGER, al_edit_discard, NULL);
	dialog_button(card, STR_COMMON_CANCEL, BUTTON_OTHER, dialog_cancel, NULL);
}

// Alarms from the home screen (its tile, the bar's clock): back to an alarm's page that was left
// part-way, as it was, or the list
static void alarms_enter(void) {
	if (!al_edit_open) { alarms_page_open(); return; }
	bar_vol_hide();
	pull_dismiss();
	bar_leave_app();
	show_page(page_alarm);
}

// When it'll ring, said as it's saved: "Rings at 07:30 tomorrow"
static void al_saved_toast(const struct alarm *a) {
	long long t = alarms_when(a);
	if (!t) return;
	time_t now = time(NULL), at = (time_t)t;
	struct tm tn, ta;
	localtime_r(&now, &tn);
	localtime_r(&at, &ta);
	char hm[24], s[96];
	al_time_text(hm, sizeof hm, ta.tm_hour, ta.tm_min);
	struct tm tm1 = tn;
	tm1.tm_mday++;
	tm1.tm_isdst = -1;
	time_t tomorrow = mktime(&tm1);
	struct tm tt;
	localtime_r(&tomorrow, &tt);
	if (ta.tm_yday == tn.tm_yday && ta.tm_year == tn.tm_year) snprintf(s, sizeof s, STR_ALARMS_RINGS_TODAY, hm);
	else if (ta.tm_yday == tt.tm_yday && ta.tm_year == tt.tm_year) snprintf(s, sizeof s, STR_ALARMS_RINGS_TOMORROW, hm);
	else {
		char wd[24];
		strftime(wd, sizeof wd, "%A", &ta);
		snprintf(s, sizeof s, STR_ALARMS_RINGS_ON, hm, wd);
	}
	show_toast(s, 3500);
}

static void al_save_clicked(lv_event_t *e) {
	struct alarm *a = al_editing;
	if (!a && !(a = alarms_add())) return;
	long long ring_until = a->ring_until;
	*a = al_edit;
	a->on = true; // (setting it is wanting it)
	a->ring_until = ring_until;
	a->done_day = 0;
	bool saved = alarms_changed(a);
	al_edit_open = false;
	alarms_page_open();
	al_bell_update();
	if (!saved) show_toast(STR_ALARMS_SAVE_FAILED, 5000);
	else if (shell_time_known()) al_saved_toast(a);
}

static void al_delete_go(lv_event_t *e) {
	dialog_close();
	if (al_editing && !alarms_remove(al_editing)) show_toast(STR_ALARMS_SAVE_FAILED, 5000);
	al_editing = NULL;
	al_edit_open = false;
	alarms_page_open();
	al_bell_update();
}
static void al_delete_clicked(lv_event_t *e) {
	lv_obj_t *card = dialog_open(NULL, STR_ALARMS_DELETE_ASK, NULL, true);
	dialog_button(card, STR_ALARMS_DELETE, BUTTON_DANGER, al_delete_go, NULL);
	dialog_button(card, STR_COMMON_CANCEL, BUTTON_OTHER, dialog_cancel, NULL);
}

// The time's buttons: user data is the step, in minutes (an hour is 60); held, they repeat
static void al_time_step(lv_event_t *e) {
	int step = (int)(intptr_t)lv_event_get_user_data(e);
	int m = (al_edit.hour * 60 + al_edit.min + step + 24 * 60) % (24 * 60);
	if (step == 1 || step == -1) m = al_edit.hour * 60 + (al_edit.min + step + 60) % 60; // (minutes go round, the hour stays)
	al_edit.hour = m / 60;
	al_edit.min = m % 60;
	al_edit_show();
}
static void al_ampm_clicked(lv_event_t *e) {
	al_edit.hour = (al_edit.hour + 12) % 24;
	al_edit_show();
}
static void al_day_clicked(lv_event_t *e) {
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	al_edit.days ^= 1 << i;
	al_edit_show();
}

// A tap steps once; held, it steps on, and the release that ends the hold adds nothing
static void al_noop(lv_event_t *e) {}
static lv_obj_t *al_step_button(lv_obj_t *parent, const char *sym, int step) {
	lv_obj_t *b = button(parent, sym, BUTTON_OTHER, al_noop, NULL);
	lv_obj_set_width(b, AL_DIGIT_W);
	lv_obj_add_flag(b, LV_OBJ_FLAG_USER_1); // (held: see drag_input)
	lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLL_CHAIN); // (nor LVGL's scroll: a finger that wanders as it's held keeps it held)
	lv_obj_add_event_cb(b, al_time_step, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)step);
	lv_obj_add_event_cb(b, al_time_step, LV_EVENT_LONG_PRESSED, (void *)(intptr_t)step);
	lv_obj_add_event_cb(b, al_time_step, LV_EVENT_LONG_PRESSED_REPEAT, (void *)(intptr_t)step);
	return b;
}

static lv_obj_t *al_time_col(lv_obj_t *parent, int step, lv_obj_t **digits) {
	lv_obj_t *c = lv_obj_create(parent);
	lv_obj_remove_style_all(c);
	lv_obj_set_size(c, AL_DIGIT_W, LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(c, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_row(c, 10, 0);
	lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
	al_step_button(c, LV_SYMBOL_UP, step);
	*digits = lv_label_create(c);
	lv_obj_set_style_text_font(*digits, &sprite_clock_56, 0);
	lv_obj_set_style_text_color(*digits, lv_color_hex(C_TEXT), 0);
	lv_label_set_text(*digits, "00");
	al_step_button(c, LV_SYMBOL_DOWN, -step);
	return c;
}

static void build_alarm(lv_obj_t *scr) {
	page_alarm = list_page(scr);
	lv_obj_t *top = al_top_row(page_alarm);
	back_button(top, STR_BACK_ALARMS, al_edit_back, NULL);
	al_spacer(top);
	al_delete = button(top, STR_ALARMS_DELETE, BUTTON_DANGER, al_delete_clicked, NULL);
	button(top, STR_COMMON_SAVE, BUTTON_MAIN, al_save_clicked, NULL);
	// below: the time at the left, its days at the right
	lv_obj_t *body = lv_obj_create(page_alarm);
	lv_obj_remove_style_all(body);
	lv_obj_set_size(body, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(body, LV_FLEX_FLOW_ROW);
	// The time in from the left as far as the right column is from the right, and halfway down
	// that column from its days to Snooze for (Repeats, over them, left out: its height in the
	// time's margin, as the column's gap)
	lv_obj_set_style_pad_hor(body, AL_SIDE_IN, 0);
	lv_obj_set_flex_align(body, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_remove_flag(body, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *time = lv_obj_create(body);
	lv_obj_remove_style_all(time);
	lv_obj_set_size(time, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
	lv_obj_set_style_margin_top(time, lv_font_get_line_height(&lv_font_montserrat_14) + AL_RIGHT_GAP, 0);
	lv_obj_set_flex_flow(time, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(time, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(time, 8, 0);
	lv_obj_set_style_pad_right(time, 12, 0); // (room for am/pm's touch, which goes no further than this)
	lv_obj_remove_flag(time, LV_OBJ_FLAG_SCROLLABLE);
	al_time_col(time, 60, &al_hour);
	lv_obj_t *colon = lv_label_create(time);
	lv_label_set_text(colon, ":");
	lv_obj_set_style_text_font(colon, &sprite_clock_56, 0);
	lv_obj_set_style_text_color(colon, lv_color_hex(C_TEXT), 0);
	al_time_col(time, 1, &al_min);
	// am or pm, in words beside it (a tap swaps them)
	al_ampm = lv_label_create(time);
	lv_label_set_text(al_ampm, "am");
	lv_obj_set_style_text_font(al_ampm, &lv_font_montserrat_28, 0);
	lv_obj_set_style_text_color(al_ampm, lv_color_hex(C_TEXT), 0);
	lv_obj_add_flag(al_ampm, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_ext_click_area(al_ampm, 16);
	lv_obj_add_event_cb(al_ampm, al_ampm_clicked, LV_EVENT_CLICKED, NULL);
	// on the digits' baseline (both are centred in the row), and as close to them as the gap
	// between the columns: back over the room the minutes' column leaves at the right of "00"
	const lv_font_t *big = &sprite_clock_56, *small = &lv_font_montserrat_28;
	lv_obj_set_style_translate_y(al_ampm, (big->line_height / 2 - big->base_line) - (small->line_height / 2 - small->base_line), 0);
	lv_obj_set_style_margin_left(al_ampm, -(AL_DIGIT_W - 2 * (int)lv_font_get_glyph_width(big, '0', '0')) / 2, 0);
	lv_obj_t *right = lv_obj_create(body);
	lv_obj_remove_style_all(right);
	lv_obj_set_size(right, 7 * AL_DAY_W + 6 * 6, LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(right, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(right, AL_RIGHT_GAP, 0);
	lv_obj_remove_flag(right, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *h = section(right, STR_ALARMS_REPEATS);
	lv_obj_set_style_margin_top(h, 0, 0);
	lv_obj_t *days = lv_obj_create(right);
	lv_obj_remove_style_all(days);
	lv_obj_set_size(days, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(days, LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_column(days, 6, 0);
	lv_obj_remove_flag(days, LV_OBJ_FLAG_SCROLLABLE);
	for (int i = 0; i < 7; i++) {
		lv_obj_t *b = al_days[i] = lv_button_create(days);
		lv_obj_set_size(b, AL_DAY_W, AL_DAY_W);
		lv_obj_set_style_bg_color(b, lv_color_hex(C_BUTTON_OTHER), 0);
		lv_obj_set_style_bg_color(b, lv_color_hex(C_ACCENT), LV_STATE_CHECKED);
		lv_obj_set_style_pad_all(b, 0, 0);
		lv_obj_t *l = lv_label_create(b);
		lv_label_set_text(l, al_day_names[i]);
		lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
		lv_obj_center(l);
		lv_obj_add_event_cb(b, al_day_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);
	}
	al_days_text = lv_label_create(right);
	lv_label_set_long_mode(al_days_text, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(al_days_text, LV_PCT(100));
	lv_obj_set_style_text_color(al_days_text, lv_color_hex(C_DIM), 0);
	lv_label_set_text(al_days_text, "");
	// under its days, how long it rings and its snooze; under both, full width, its volume (the
	// page scrolls, should there be more)
	al_stepper_row(right, STR_ALARMS_RINGS_FOR, 0, &al_ring_val);
	al_stepper_row(right, STR_ALARMS_SNOOZE_FOR, 1, &al_snooze_val);
	lv_obj_t *vr = lv_obj_create(page_alarm);
	lv_obj_remove_style_all(vr);
	lv_obj_set_size(vr, LV_PCT(100), ROW_H);
	lv_obj_set_style_margin_top(vr, AL_VOLUME_GAP, 0);
	lv_obj_set_flex_flow(vr, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(vr, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(vr, BUTTON_GAP, 0);
	lv_obj_remove_flag(vr, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *vl = lv_label_create(vr);
	lv_label_set_text(vl, STR_ALARMS_VOLUME);
	lv_obj_set_style_text_color(vl, lv_color_hex(C_TEXT), 0);
	lv_obj_set_width(vl, 140);
	al_vol = lv_slider_create(vr);
	lv_slider_set_range(al_vol, 1, 100); // (never silent: the lowest is the card's quietest that's heard)
	lv_obj_set_height(al_vol, BL_SLIDER_H);
	lv_obj_set_flex_grow(al_vol, 1);
	lv_obj_add_event_cb(al_vol, al_vol_changed, LV_EVENT_VALUE_CHANGED, NULL);
	// with Direct to DAC, in the slider's place, a note that the amplifier sets it
	al_vol_note = lv_label_create(vr);
	lv_label_set_text(al_vol_note, STR_ALARMS_DIRECT_NOTE);
	lv_label_set_long_mode(al_vol_note, LV_LABEL_LONG_WRAP);
	lv_obj_set_flex_grow(al_vol_note, 1);
	lv_obj_set_style_text_font(al_vol_note, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(al_vol_note, lv_color_hex(C_DIM), 0);
	lv_obj_add_flag(al_vol_note, LV_OBJ_FLAG_HIDDEN);
	button(vr, STR_ALARMS_TRY, BUTTON_OTHER, al_try_clicked, NULL);
}

/* the screen while one rings: the flip clock (screensaver.c, without its date) and over it,
   where the date was, the alarm's name, and Snooze and Stop. Over everything (LVGL's system
   layer, as the screensaver and Now Playing are), and main.c gives it the touches, which go
   to its buttons */

// The volume's the alarm's while it rings, on the output's card (where the OpenFrame sets it)
// and, while that's a USB DAC, on the OpenFrame's own card too (the bell rings there as well).
// It's raised once the sound's started, in its moment of silence first, and put back a moment
// after it's stopped (RING_RESTORE_MS, as the last of it plays out), so nothing a card does as it
// starts or stops is heard at the alarm's volume. What each card was is kept in the state
// directory too (alarm-volume, a line each: card, control, level), so if Sprite starts again
// while it rings, or before it put it back, it's that that's put back.
//
// An alarm rings on the OpenFrame's own card alone (its speaker, or the headphone socket), never a
// DAC: of-audio's alert device. What's playing carries on, unheard: of-audio's Playback, the
// software control everything else goes through, is turned right down (direct to a DAC, the
// DAC's own control), and put back as the alarm's volume is, so it's heard again after. A
// direct DAC with no control that silences it can't be muted, so what plays stops for good,
// as for anything newer.
// It fades out over RING_FADE_OUT_MS as the alarm starts, and back in over RING_FADE_IN_MS once
// the alarm's volume has been put back. Where the alarm shares a card with what plays (the
// OpenFrame's own as the output), its sound starts only once the fade's done and the mixer's
// last 0.4 s has played out, RING_DRAIN_MS, with the card left as it is meanwhile: else what
// plays would be heard for a moment at the alarm's volume. On a card of its own, it starts at
// once. Stopping what plays instead, the cards are turned right down (muted, where they can
// be) at once, and the alarm's sound waits RING_HUSH_MS, for Lyrion to pause its player and
// Shairport Sync's service to stop.
// A DAC set to have alarms too (Alarms through this DAC: an OpenFrame with no speaker of its
// own) has them through of-audio's alert_dac as well, at the alarm's volume, mixed past
// Playback, and the DAC's volume only goes up once what plays has faded and gone, as on the
// OpenFrame's own card. Direct, the DAC plays one thing at a time, so what plays stops, and the
// alarm's tried on the DAC each second till it's let go of.
// Before of-audio had an alert device, it rang on the output, and the OpenFrame's own card
// too while that's a DAC, and what played stopped.
#define RING_RESTORE_MS 400
#define RING_HUSH_MS 2000
#define RING_STATUS_MAX_MS 5000
#define RING_FADE_OUT_MS 300
#define RING_DRAIN_MS 450
#define RING_FADE_IN_MS 1000
#define RING_FADE_STEP_MS 20

// of-audio's alert device is there (alarms on the OpenFrame's own card, and a DAC only if it's set to have them too)
static bool ring_alert(void) { return aud_known && aud_managed && aud_alert; }
// ... and alarms ring through the output's DAC as well (Alarms through this DAC)
static bool ring_on_dac(void) { return ring_alert() && aud_alarms; }

// The other device the alarm plays on: the DAC, set to have alarms too (of-audio's alert_dac), or, before of-audio's alert, the OpenFrame's own card while the output's a DAC
static const char *ring_extra_dev(void) {
	static char dev[48];
	if (ring_alert()) return ring_on_dac() ? "alert_dac" : NULL;
	const char *own = own_card(NULL, 0);
	if (!own) return NULL;
	snprintf(dev, sizeof dev, "plughw:CARD=%s", own);
	return dev;
}
// ... and what plays can be muted (else it's stopped)
static bool ring_mutes(void) { return ring_alert() && aud_mute[0] && audio_mutes(aud_out, aud_mute); }

// What plays muted for the alarm, or stopped, once (true if it was stopped, and playing)
static bool ring_decide(void) {
	if (ring_decided) return false;
	ring_decided = true;
	bool mutes = ring_mutes();
	fprintf(stderr, "sprite: alarm: %s\n", mutes ? "what plays muted till it's over" : ring_alert() ? "what plays stopped (it can't be muted)" : "what plays stopped");
	return nowplaying_alarm(true, mutes);
}

// The OpenFrame's own card while the sound goes to another, and the control for its volume
static const char *own_card(char *ctl, size_t n) {
	if (!aud_known || !strcmp(aud_kind, "builtin")) return NULL;
	for (int i = 0; i < aud_n; i++) {
		if (strcmp(aud_cards[i].kind, "builtin") || !strcmp(aud_cards[i].id, aud_out)) continue;
		if (ctl) {
			static const char *const ctls[] = { "Master", "PCM", "Speaker", "Headphone" };
			ctl[0] = 0;
			for (size_t k = 0; k < sizeof ctls / sizeof ctls[0] && !ctl[0]; k++)
				if (audio_volume(aud_cards[i].id, ctls[k]) >= 0) snprintf(ctl, n, "%s", ctls[k]);
		}
		return aud_cards[i].id;
	}
	return NULL;
}

static bool card_here(const char *card) {
	for (int i = 0; i < aud_n; i++)
		if (!strcmp(aud_cards[i].id, card)) return true;
	return false;
}

static void ring_vols_write(void) {
	if (!ring_vols_n) { unlink(state_path("alarm-volume")); return; }
	char tmp[300];
	snprintf(tmp, sizeof tmp, "%s.new", state_path("alarm-volume"));
	FILE *f = fopen(tmp, "w");
	if (!f) return;
	for (int i = 0; i < ring_vols_n; i++) {
		const struct ring_vol *v = &ring_vols[i];
		fprintf(f, "%s\t%s\t%ld\t%ld\t%d\t%d\n", v->card, v->ctl, v->lvl.raw[0], v->lvl.raw[1], v->lvl.sw[0], v->lvl.sw[1]);
	}
	bool ok = fflush(f) == 0 && fsync(fileno(f)) == 0;
	if (fclose(f) == 0 && ok) rename(tmp, state_path("alarm-volume"));
	else unlink(tmp);
}

// What the file says a card was (Sprite started again since it was saved)
static bool ring_vol_from_file(struct ring_vol *v) {
	FILE *f = fopen(state_path("alarm-volume"), "r");
	if (!f) return false;
	char line[256];
	bool found = false;
	while (!found && fgets(line, sizeof line, f)) {
		struct ring_vol r = { 0 };
		if (sscanf(line, "%31[^\t]\t%63[^\t]\t%ld\t%ld\t%d\t%d", r.card, r.ctl, &r.lvl.raw[0], &r.lvl.raw[1], &r.lvl.sw[0], &r.lvl.sw[1]) == 6 && !strcmp(r.card, v->card) && !strcmp(r.ctl, v->ctl)) {
			v->lvl = r.lvl;
			found = true;
		}
	}
	fclose(f);
	return found;
}

static void ring_vols_restore(void) {
	for (int i = 0; i < ring_vols_n; i++)
		if (card_here(ring_vols[i].card)) audio_volume_restore(ring_vols[i].card, ring_vols[i].ctl, &ring_vols[i].lvl);
	ring_vols_n = 0;
	ring_vols_write();
}

// A volume the alarm set, never put back (Sprite stopped as it rang, or just after): back now
static void ring_vols_leftover(void) {
	static bool done;
	if (done || !aud_known || ring_up || ring_restore_timer || ring_fade_timer) return;
	done = true;
	FILE *f = fopen(state_path("alarm-volume"), "r");
	if (!f) return;
	char line[256];
	ring_vols_n = 0;
	while (ring_vols_n < RING_VOLS && fgets(line, sizeof line, f)) {
		struct ring_vol *r = &ring_vols[ring_vols_n];
		if (sscanf(line, "%31[^\t]\t%63[^\t]\t%ld\t%ld\t%d\t%d", r->card, r->ctl, &r->lvl.raw[0], &r->lvl.raw[1], &r->lvl.sw[0], &r->lvl.sw[1]) == 6) ring_vols_n++;
	}
	fclose(f);
	fprintf(stderr, "sprite: alarm: the volume it set was never put back: put back now\n");
	ring_vols_restore();
}

// The alarm's volume on the cards it rings on (again each second while it rings: what's
// changed it, or a card that's come or gone, is put right)
static void al_ring_audio(void) {
	if (!ring_up) return;
	bool before = !ring_sound_on; // (its sound not started yet)
	struct { const char *card, *ctl; bool mute; } want[RING_VOLS];
	int nw = 0;
	char own_ctl[64];
	const char *own = own_card(own_ctl, sizeof own_ctl);
	bool builtin = !strcmp(aud_kind, "builtin");
	// the alarm's volume: on the OpenFrame's own card (the output, or beside a DAC), and, before of-audio's alert device, on a DAC that's the output too
	if (aud_can_slide() && (builtin || !ring_alert() || ring_on_dac())) { want[nw].card = aud_out; want[nw].ctl = aud_mixer; want[nw++].mute = false; }
	if (own && own_ctl[0]) { want[nw].card = own; want[nw].ctl = own_ctl; want[nw++].mute = false; }
	// what plays, muted
	if (ring_mutes()) { want[nw].card = aud_out; want[nw].ctl = aud_mute; want[nw++].mute = true; }
	bool changed = false;
	// a card it's not rung on any more (the output's changed): back to what it was
	for (int i = 0; i < ring_vols_n;) {
		bool still = false;
		for (int k = 0; k < nw; k++) still |= !strcmp(ring_vols[i].card, want[k].card) && !strcmp(ring_vols[i].ctl, want[k].ctl);
		if (still) { i++; continue; }
		if (card_here(ring_vols[i].card)) audio_volume_restore(ring_vols[i].card, ring_vols[i].ctl, &ring_vols[i].lvl);
		ring_vols[i] = ring_vols[--ring_vols_n];
		changed = true;
	}
	// a card it's rung on: what it was kept first (the file's, if Sprite's started again as it rang)
	for (int k = 0; k < nw; k++) {
		bool have = false;
		for (int i = 0; i < ring_vols_n; i++) have |= !strcmp(ring_vols[i].card, want[k].card) && !strcmp(ring_vols[i].ctl, want[k].ctl);
		if (have || ring_vols_n >= RING_VOLS) continue;
		struct ring_vol *v = &ring_vols[ring_vols_n];
		snprintf(v->card, sizeof v->card, "%s", want[k].card);
		snprintf(v->ctl, sizeof v->ctl, "%s", want[k].ctl);
		bool kept = ring_vol_from_file(v);
		if (!kept && !audio_volume_save(v->card, v->ctl, &v->lvl)) continue;
		v->set = -1;
		v->mute = want[k].mute;
		v->from = kept ? 100 : audio_volume(v->card, v->ctl); // (as it was: from the file, Sprite started again as it rang, it's put back exactly at the end of the fade)
		ring_vols_n++;
		changed = true;
	}
	if (changed) ring_vols_write();
	for (int i = 0; i < ring_vols_n; i++) {
		const char *c = ring_vols[i].card, *ctl = ring_vols[i].ctl;
		if (ring_vols[i].mute && ring_fade_dir) continue; // (fading: the fade sets it)
		if (ring_vols[i].set >= 0 && audio_volume(c, ctl) == ring_vols[i].set) continue;
		if (ring_hushing || ring_vols[i].mute) { audio_set_volume(c, ctl, 0); ring_vols[i].set = audio_volume(c, ctl); continue; } // (0 mutes, where the card can)
		if (before) continue; // (the alarm's cards as they are till its sound starts: what plays fades out meanwhile)
		audio_set_volume(c, ctl, ring_volume);
		// a low one can round down to nothing on a card with few steps (the OpenFrame 1's 32): up a step at a time till it's heard
		for (int v = ring_volume + 1; audio_volume(c, ctl) <= 0 && v <= 100; v++) audio_set_volume(c, ctl, v);
		ring_vols[i].set = audio_volume(c, ctl);
	}
}

static void ring_vol_wait_tick(lv_timer_t *t);
static void ring_fade(int dir);

// What was playing has had its time to stop: the alarm's sound starts, and its volume once it has
static void ring_sound_start(void) {
	ring_hushing = false;
	for (int i = 0; i < ring_vols_n; i++) ring_vols[i].set = -1;
	ring_on_alert = ring_alert();
	audio_alarm_start(ring_on_alert ? "alert" : NULL, ring_extra_dev());
	ring_vol_wait = lv_tick_get();
	if (!ring_vol_timer) ring_vol_timer = lv_timer_create(ring_vol_wait_tick, 50, NULL);
}

static void ring_hush_tick(lv_timer_t *t) {
	if (ring_waiting) {
		// of-audio's status never came: what plays stopped, and the alarm on the default after the usual wait, as before of-audio had an alert device
		ring_waiting = false;
		fprintf(stderr, "sprite: alarm: where its sound goes isn't known\n");
		ring_decide();
		lv_timer_set_period(t, RING_HUSH_MS);
		return;
	}
	lv_timer_delete(ring_hush_timer);
	ring_hush_timer = NULL;
	ring_sound_start();
}

// What plays faded out (muted for the alarm) or stopped, then the alarm's sound once that's done (al_ring_audio puts the cards' volume up once it's started).
// Ringing before where the sound goes is known (as Sprite starts), the cards are right down meanwhile, and of-audio's status is asked for at once and waited for: when it comes this is done again (ring_status_came), properly. On the default, the sound would go through Playback, which the alarm then muted with what plays.
// again: done again, its wait starting over. Otherwise a wait from one just before goes on.
static void ring_plan(bool again) {
	uint32_t wait;
	bool mutes = aud_known && ring_mutes();
	ring_hushing = !mutes;
	ring_fade(0); // (one fading back in after an alarm just before: from where it's got to)
	if (mutes) ring_fade_dir = -1; // (what plays left to the fade: al_ring_audio keeps what it is first)
	al_ring_audio();
	if (mutes) ring_fade(-1);
	ring_waiting = !aud_known;
	if (aud_known) {
		bool stopped = ring_decide();
		bool shares = !ring_alert() || !strcmp(aud_kind, "builtin") || (ring_on_dac() && !aud_direct); // (what plays, on the alarm's card: direct, it waits for the DAC to be let go of by itself)
		wait = !shares ? 0 : mutes ? RING_FADE_OUT_MS + RING_DRAIN_MS : stopped ? RING_HUSH_MS : 0;
	} else {
		wait = RING_STATUS_MAX_MS;
		aud_refresh();
	}
	if (again && ring_hush_timer) {
		lv_timer_delete(ring_hush_timer);
		ring_hush_timer = NULL;
	}
	if (ring_hush_timer) { /* (hushing already, for one just before: its wait goes on) */ }
	else if (wait) ring_hush_timer = lv_timer_create(ring_hush_tick, wait, NULL);
	else ring_sound_start();
}

// of-audio's status, as an alarm rings: planned now if it was waiting for it; and a sound started on the default before it was known (it never came in time) moved to the alert device
static void ring_status_came(void) {
	if (ring_waiting && aud_known) ring_plan(true);
	else ring_decide();
	if ((ring_vol_timer || ring_sound_on) && ring_on_alert != ring_alert()) ring_sound_start();
}

// An alarm has the volumes now: ringing, or putting them back after
static bool ring_busy(void) { return ring_up || ring_restore_timer || ring_fade_timer; }

static void ring_vol_wait_tick(lv_timer_t *t) {
	if (!audio_alarm_started() && lv_tick_elaps(ring_vol_wait) < 1500) return;
	lv_timer_delete(ring_vol_timer);
	ring_vol_timer = NULL;
	ring_sound_on = true;
	al_ring_audio();
}

// What plays fading out as the alarm rings (-1), from where it is, or back in once it's over (1), to where it was
static void ring_fade_tick(lv_timer_t *t) {
	uint32_t ms = ring_fade_dir < 0 ? RING_FADE_OUT_MS : RING_FADE_IN_MS;
	double f = lv_tick_elaps(ring_fade_at) / (double)ms;
	if (f > 1) f = 1;
	for (int i = 0; i < ring_vols_n; i++) {
		struct ring_vol *v = &ring_vols[i];
		if (!v->mute || !card_here(v->card)) continue;
		audio_set_volume(v->card, v->ctl, (int)lrint(ring_fade_dir < 0 ? v->fade_from * (1 - f) : v->from * f));
	}
	if (f < 1) return;
	lv_timer_delete(ring_fade_timer);
	ring_fade_timer = NULL;
	if (ring_fade_dir < 0) {
		for (int i = 0; i < ring_vols_n; i++)
			if (ring_vols[i].mute) ring_vols[i].set = audio_volume(ring_vols[i].card, ring_vols[i].ctl);
	} else { // (put back exactly, the rest put back already)
		for (int i = 0; i < ring_vols_n; i++)
			if (ring_vols[i].mute && card_here(ring_vols[i].card)) audio_volume_restore(ring_vols[i].card, ring_vols[i].ctl, &ring_vols[i].lvl);
		ring_vols_n = 0;
		ring_vols_write();
	}
	ring_fade_dir = 0;
}

static void ring_fade(int dir) {
	if (ring_fade_timer) lv_timer_delete(ring_fade_timer);
	ring_fade_timer = NULL;
	ring_fade_dir = dir;
	if (!dir) return;
	for (int i = 0; i < ring_vols_n; i++)
		if (ring_vols[i].mute) ring_vols[i].fade_from = card_here(ring_vols[i].card) ? audio_volume(ring_vols[i].card, ring_vols[i].ctl) : 0;
	ring_fade_at = lv_tick_get();
	ring_fade_timer = lv_timer_create(ring_fade_tick, RING_FADE_STEP_MS, NULL);
}

static void ring_restore_tick(lv_timer_t *t) {
	lv_timer_delete(ring_restore_timer);
	ring_restore_timer = NULL;
	nowplaying_alarm(false, false); // (what was muted is heard again, as its volume's put back: what stopped stays stopped)
	// the alarm's volume put back now, and what was muted faded back in after
	bool fade = false;
	for (int i = 0; i < ring_vols_n; i++) {
		if (!card_here(ring_vols[i].card)) continue;
		if (ring_vols[i].mute) fade = true;
		else audio_volume_restore(ring_vols[i].card, ring_vols[i].ctl, &ring_vols[i].lvl);
	}
	if (fade) ring_fade(1);
	else ring_vols_restore();
}

static void ring_snooze_clicked(lv_event_t *e) {
	bool trial = alarms_trying();
	int m = ring_snooze_min;
	alarms_snooze();
	if (trial) return;
	time_t at = time(NULL) + m * 60;
	struct tm tm;
	localtime_r(&at, &tm);
	char hm[24], s[64];
	al_time_text(hm, sizeof hm, tm.tm_hour, tm.tm_min);
	snprintf(s, sizeof s, STR_ALARMS_SNOOZED_TILL, hm);
	show_toast(s, 4000);
	al_bell_update();
	if (showing(page_alarms)) al_list_show();
}
static void ring_stop_clicked(lv_event_t *e) {
	alarms_stop();
	al_bell_update();
	if (showing(page_alarms)) al_list_show();
}

static lv_obj_t *ring_button(const char *text, enum button_role role, lv_event_cb_t cb) {
	lv_obj_t *b = button(ring_scr, text, role, cb, NULL);
	lv_obj_set_size(b, AL_RING_BTN_W, AL_RING_BTN_H);
	lv_obj_set_style_text_font(lv_obj_get_child(b, 0), &lv_font_montserrat_28, 0);
	return b;
}

static void ring_build(void) {
	ring_scr = lv_obj_create(lv_layer_sys()); // (clear: the flip clock shows through)
	lv_obj_remove_style_all(ring_scr);
	lv_obj_set_size(ring_scr, SPRITE_W, SPRITE_H);
	lv_obj_remove_flag(ring_scr, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(ring_scr, LV_OBJ_FLAG_CLICKABLE); // (a touch beside the buttons goes no further)
	// the name under the flaps (am or pm, a 12-hour clock's, is under the last one, at the right)
	ring_label = lv_label_create(ring_scr);
	lv_obj_set_style_text_font(ring_label, &pkg_font_28, 0);
	lv_obj_set_style_text_color(ring_label, lv_color_hex(AL_RING_DIM), 0);
	lv_obj_set_width(ring_label, AL_RING_LABEL_W);
	lv_obj_set_style_text_align(ring_label, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_long_mode(ring_label, LV_LABEL_LONG_DOT);
	lv_obj_align(ring_label, LV_ALIGN_TOP_MID, 0, AL_RING_LABEL_Y);
	// Snooze under the hours, Stop under the minutes (at the right, where a dialog's action is)
	ring_snooze = ring_button(STR_ALARMS_SNOOZE, BUTTON_OTHER, ring_snooze_clicked);
	lv_obj_align(ring_snooze, LV_ALIGN_BOTTOM_LEFT, (SPRITE_W - AL_RING_BTN_GAP) / 2 - AL_RING_BTN_W, -AL_RING_BTN_BOTTOM);
	lv_obj_t *stop = ring_button(STR_ALARMS_STOP, BUTTON_MAIN, ring_stop_clicked);
	lv_obj_align(stop, LV_ALIGN_BOTTOM_LEFT, (SPRITE_W + AL_RING_BTN_GAP) / 2, -AL_RING_BTN_BOTTOM);
	lv_obj_add_flag(ring_scr, LV_OBJ_FLAG_HIDDEN);
}

// Once a second while it rings: the time, and, in the dark, the screen kept lit (a glance, at
// automatic brightness's lowest: of-backlight holds one 15 s)
static void ring_tick(lv_timer_t *t) {
	if (lv_tick_elaps(ring_glance_at) >= GLANCE_REPEAT_MS) {
		ring_glance_at = lv_tick_get();
		if (sleeping) { sprite_set_asleep(false); shell_wake(); }
		else { // (a wake, not a glance: of-backlight takes it as a glance in the dark, and wakes a screen it thinks is off, should it have restarted meanwhile and come back off)
			glancing = true;
			glance_asked = lv_tick_get();
			sysinfo_backlight_request("wake");
		}
	}
	const char *say = audio_alarm_state() < 0 ? STR_ALARMS_NO_SOUND : ring_name;
	if (strcmp(say, lv_label_get_text(ring_label))) lv_label_set_text(ring_label, say);
	al_ring_audio();
}

void shell_alarm_ring(const struct alarm *a) {
	if (!ring_scr) ring_build();
	// What's over the screen goes: the screensaver (and Now Playing with it), the bar's slider, the pull-down
	if (screensaver_active() || sprite_saver_fading()) shell_screensaver_tap();
	if (nowplaying_shown()) nowplaying_close();
	bar_vol_hide();
	pull_dismiss();
	// lit
	if (sleeping) shell_wake();
	else glance();
	ring_glance_at = lv_tick_get();
	screensaver_alarm(true);
	snprintf(ring_name, sizeof ring_name, "%s", a->label[0] ? a->label : STR_ALARMS_ALARM);
	lv_label_set_text(ring_label, ring_name);
	ring_volume = a->volume;
	ring_snooze_min = a->snooze_min;
	lv_obj_remove_flag(ring_scr, LV_OBJ_FLAG_HIDDEN);
	lv_obj_move_foreground(ring_scr);
	ring_up = true;
	sprite_set_alarm(true);
	// Its sound: whatever's playing faded out (or, stopping it, the cards turned right down at once,
	// and it told to stop). Once what's still in the mixer has played out (if it shares the
	// alarm's card), the alarm's sound starts, and the cards' volume is the alarm's once it has
	// (al_ring_audio). A volume still to be put back from one just before stays as it is: what's
	// kept is what it was before that.
	if (ring_restore_timer) {
		lv_timer_delete(ring_restore_timer);
		ring_restore_timer = NULL;
	}
	for (int i = 0; i < ring_vols_n; i++) ring_vols[i].set = -1; // (another alarm, in one's place: its volume)
	if (ring_vol_timer) { // (another alarm, in one's place: its sound starts again too)
		lv_timer_delete(ring_vol_timer);
		ring_vol_timer = NULL;
	}
	ring_sound_on = false; // (its volume up only once its sound's started, after what plays has gone)
	ring_decided = false;
	ring_plan(false);
	if (!ring_timer) ring_timer = lv_timer_create(ring_tick, 1000, NULL);
	sprite_request_frame();
	sprite_lvgl_kick();
}

static void alarms_go(lv_timer_t *t) { alarms_live = true; }

void shell_alarm_quiet(void) {
	audio_alarm_stop();
	ring_hushing = ring_sound_on = ring_waiting = false;
	if (ring_hush_timer) {
		lv_timer_delete(ring_hush_timer);
		ring_hush_timer = NULL;
	}
	if (ring_vol_timer) {
		lv_timer_delete(ring_vol_timer);
		ring_vol_timer = NULL;
	}
	if (!ring_restore_timer) ring_restore_timer = lv_timer_create(ring_restore_tick, RING_RESTORE_MS, NULL);
	if (ring_timer) {
		lv_timer_delete(ring_timer);
		ring_timer = NULL;
	}
	if (ring_scr) lv_obj_add_flag(ring_scr, LV_OBJ_FLAG_HIDDEN);
	screensaver_alarm(false);
	ring_up = false;
	sprite_set_alarm(false);
	al_bell_update();
	if (showing(page_alarms)) al_list_show();
	sprite_request_frame();
	sprite_lvgl_kick();
}

/* ---- the welcome: once, at the first start of a new system (or one that's been erased) ---- */

// Marked done in sprite's state directory (welcomed), which of-reset empties.
static void welcome_done(void) {
	FILE *f = fopen(state_path("welcomed"), "w");
	if (f) fclose(f);
	upd_time_save_hour(time_pick); // the time picked on it, if it's not the one there was
}

static void welcome_start(lv_event_t *e) {
	welcome_done();
	dialog_close();
}

static void welcome_wifi(lv_event_t *e) {
	welcome_done();
	dialog_close();
	settings_show_tab(TAB_NETWORK);
	show_page(page_settings);
	refresh_settings(NULL);
	wifi_choose_clicked(NULL);
}

static void welcome_password(lv_event_t *e) {
	welcome_done();
	dialog_close();
	settings_show_tab(TAB_NETWORK);
	show_page(page_settings);
	refresh_settings(NULL);
	ssh_set_clicked(NULL);
}

// A row on the welcome card: a name, a dim value at the right, and a chevron (row_pressable).
static lv_obj_t *welcome_row(lv_obj_t *card, const char *name, const char *value, lv_event_cb_t cb) {
	lv_obj_t *r = lv_obj_create(card);
	lv_obj_remove_style_all(r);
	lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(r, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(r, 20, 0);
	lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *n = lv_label_create(r);
	lv_label_set_text(n, name);
	lv_obj_set_style_text_color(n, lv_color_hex(C_TEXT), 0);
	lv_obj_set_flex_grow(n, 1);
	if (value) {
		lv_obj_t *v = lv_label_create(r);
		lv_label_set_text(v, value);
		lv_obj_set_style_text_color(v, lv_color_hex(C_DIM), 0);
		lv_obj_set_style_text_font(v, &lv_font_montserrat_16, 0);
	}
	if (cb) row_pressable(r, cb, NULL);
	else lv_obj_set_size(r, PANEL_TEXT_W, ROW_H);
	return r;
}

static void welcome_show(lv_timer_t *t) {
	if (dialog_backdrop || !showing(page_home)) return; // something else is in front: next start
	lv_obj_t *card = dialog_open(NULL, STR_WELCOME_TITLE,
				     STR_WELCOME_NOTE, false);
	lv_obj_set_width(card, PANEL_TEXT_W + 2 * DIALOG_PAD);
	lv_obj_set_style_pad_row(card, 10, 0);
	lv_obj_set_style_text_font(lv_obj_get_child(card, 1), &lv_font_montserrat_16, 0);
	struct sprite_net n;
	sysinfo_net(&n);
	welcome_row(card, STR_WELCOME_WIFI, n.wifi_up ? STR_WELCOME_CONNECTED : n.eth_up ? STR_WELCOME_CABLE : STR_WIFI_NOT_CONNECTED, welcome_wifi);
	welcome_row(card, STR_WELCOME_PASSWORD, STR_WELCOME_OPTIONAL, welcome_password);
	lv_obj_t *ur = welcome_row(card, STR_WELCOME_UPDATES_AT, NULL, NULL);
	time_stepper(ur);
	lv_obj_t *h = lv_label_create(card);
	lv_label_set_text(h, STR_WELCOME_UPDATES_AT_NOTE);
	lv_label_set_long_mode(h, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(h, LV_PCT(100));
	lv_obj_set_style_text_font(h, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(h, lv_color_hex(C_DIM), 0);
	lv_obj_set_style_margin_bottom(h, 8, 0);
	dialog_button(card, STR_WELCOME_START, BUTTON_MAIN, welcome_start, NULL);
}

/* ---- updating Sprite itself: its package's postinst says so (/run/sprite-updating, with the
   new version) a few seconds before it restarts Sprite, so it doesn't just vanish ---- */

#define UPDATING_FILE "/run/sprite-updating"

static void updating_check(void) {
	static bool shown;
	if (shown || access(UPDATING_FILE, F_OK)) return;
	shown = true;
	char ver[48] = "";
	FILE *f = fopen(UPDATING_FILE, "r");
	if (f) { if (fgets(ver, sizeof ver, f)) ver[strcspn(ver, "\n")] = 0; fclose(f); }
	// where to come back to: the Updates tab, if that's what's in front (state directory: it
	// outlasts the restart, as /run/user doesn't)
	f = fopen(state_path("resume"), "w");
	if (f) {
		bool at_updates = (showing(page_settings) && settings_tab == TAB_UPDATES) || showing(page_news);
		fprintf(f, "%s %s\n", at_updates ? "updates" : "home", ver[0] ? ver : "-");
		fclose(f);
	}
	char body[160];
	// (the version first: LVGL breaks lines at full stops, and would split it)
	if (ver[0]) snprintf(body, sizeof body, STR_UPD_SPRITE_RESTARTS, ver);
	else snprintf(body, sizeof body, STR_UPD_SPRITE_RESTARTS_NOVER);
	dialog_open(NULL, STR_UPD_SPRITE_UPDATED, body, false);
	sprite_lvgl_kick();
}

// After that restart: back where it was, and a word that it worked.
static void updating_resume(void) {
	const char *p = state_path("resume");
	struct stat st;
	if (stat(p, &st)) return;
	char where[16] = "", ver[48] = "";
	FILE *f = fopen(p, "r");
	if (f) { if (fscanf(f, "%15s %47s", where, ver) < 1) where[0] = 0; fclose(f); }
	unlink(p);
	if (time(NULL) - st.st_mtime > 120) return; // not this restart's
	if (!strcmp(where, "updates")) {
		settings_show_tab(TAB_UPDATES);
		show_page(page_settings);
	}
	char t[80];
	snprintf(t, sizeof t, strcmp(ver, "-") && ver[0] ? STR_UPD_SPRITE_IS_NOW : STR_UPD_SPRITE_UPDATED, ver);
	show_toast(t, 5000);
}

void shell_init(void *pixels) {
	lv_init();
	lv_tick_set_cb(tick_ms);
	disp = lv_display_create(SPRITE_W, SPRITE_H);
	lv_display_set_color_format(disp, LV_COLOR_FORMAT_XRGB8888);
	lv_display_set_buffers(disp, pixels, NULL, SPRITE_W * SPRITE_H * 4, LV_DISPLAY_RENDER_MODE_DIRECT);
	lv_display_set_flush_cb(disp, flush_cb);
	// Drawing happens in step with the display (shell_frame, from the compositor's frame event),
	// not on LVGL's own timer, which would fire out of step with the refresh. The timer stays,
	// as lv_refr_now uses it, but never comes due.
	lv_timer_set_period(lv_display_get_refr_timer(disp), 1000000);
	lv_display_add_event_cb(disp, invalidated, LV_EVENT_INVALIDATE_AREA, NULL);
	lv_display_add_event_cb(disp, refr_event, LV_EVENT_RENDER_START, NULL);
	lv_display_add_event_cb(disp, refr_event, LV_EVENT_RENDER_READY, NULL);
	pkg_fonts_init();
	lv_theme_t *th = lv_theme_default_init(disp, lv_color_hex(C_ACCENT), lv_color_hex(0x45d483), true,
					       &lv_font_montserrat_20);
	theme = *th;
	lv_theme_set_parent(&theme, th);
	lv_theme_set_apply_cb(&theme, theme_apply);
	lv_display_set_theme(disp, &theme);

	indev = lv_indev_create();
	lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
	lv_indev_set_read_cb(indev, indev_read);
	lv_indev_set_mode(indev, LV_INDEV_MODE_EVENT); // read when the compositor has input, not on a timer
	lv_indev_set_scroll_limit(indev, 24); // above PAGE_DRAG_START: sprite's drags take over first
	tt_on = getenv("SPRITE_TRACE_TOUCH") && atoi(getenv("SPRITE_TRACE_TOUCH"));
	if (tt_on) lv_indev_add_event_cb(indev, tt_event, LV_EVENT_ALL, NULL);

	lv_obj_t *scr = lv_screen_active();
	lv_obj_set_style_bg_color(scr, lv_color_hex(C_BG), 0);
	lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
	lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
	build_bar(scr);
	build_home(scr);
	build_settings(scr);
	build_wifi(scr);
	build_netinfo(scr);
	build_news(scr);
	build_shop(scr);
	build_alarms(scr);
	build_alarm(scr);
	build_entry(scr);
	screensaver_build();
	nowplaying_init(); // (over the flip clock, on the same layer)
	updating_resume();
	lv_timer_t *al = lv_timer_create(alarms_go, 500, NULL);
	lv_timer_set_repeat_count(al, 1);
	if (access(state_path("welcomed"), F_OK)) {
		lv_timer_t *w = lv_timer_create(welcome_show, 1500, NULL);
		lv_timer_set_repeat_count(w, 1);
	}
}

/* ---- Services: apps that run in the background (kind=service), whatever's on the screen. The
   helper starts those switched on at boot, and switches them on and off from here (service-set);
   it says what each is doing (service-status). A row each: its icon, its name and what it's
   doing, and a switch; while one runs with a web page of its own (web=), its address and a QR
   code to it, as it's set up from a phone or a computer. Polled every 3 s while it shows. ---- */

#define SVC_MAX 16
#define SVC_QR 112
static lv_obj_t *svc_panel;
static struct svc_state { char id[64], state[16]; bool on; int mem_mb; } svc_st[SVC_MAX];
static int n_svc_st;
// each service's options as the helper says they are (service-status' opt lines): as settings/services.txt has them, or, one a service keeps itself (Squeezelite's name, which Lyrion can change), as it has it now. Empty is its default.
#define SVC_OPT_MAX (SVC_MAX * APP_OPTIONS)
static struct svc_opt { char id[64], name[24], value[128]; } svc_opt[SVC_OPT_MAX];
static int n_svc_opt;
static int svc_opt_saving; // options being set, not yet done: a status meanwhile may be from before, so leaves them as they are
static bool svc_known, svc_asking, svc_ask_again;
static uint32_t svc_sig;   // a hash of what the panel shows (but the memory), so it's built again only when that changes (0: build it)
static char svc_ip[48];    // the address its web pages are at, as of the last poll
static char svc_pending[64]; // the service a switch has asked to change, till the helper's done
// each service's status line, put right in place as its memory changes, without building the panel again
static struct { lv_obj_t *label; const struct sprite_app *app; } svc_lines[SVC_MAX];
static int n_svc_lines;

static const struct svc_state *svc_find(const char *id) {
	for (int i = 0; i < n_svc_st; i++)
		if (!strcmp(svc_st[i].id, id)) return &svc_st[i];
	return NULL;
}

// The OpenFrame's address, as About shows it (Ethernet's, else Wi-Fi's), or "" with neither
static void svc_address(char *o, size_t n) {
	struct sprite_about ab;
	sysinfo_about(&ab);
	const char *ip = isdigit((unsigned char)ab.eth[0]) ? ab.eth : isdigit((unsigned char)ab.wifi[0]) ? ab.wifi : "";
	size_t k = strcspn(ip, " ,(");
	snprintf(o, n, "%.*s", (int)k, ip);
}

static void svc_text(char *o, size_t n, const struct svc_state *st) {
	if (!st) snprintf(o, n, "%s", "");
	else if (!strcmp(st->state, "active")) {
		if (st->mem_mb > 0) snprintf(o, n, STR_SERVICES_RUNNING_MEM, st->mem_mb);
		else snprintf(o, n, "%s", STR_SERVICES_RUNNING);
	} else if (!strcmp(st->state, "activating") || !strcmp(st->state, "reloading")) snprintf(o, n, "%s", STR_SERVICES_STARTING);
	else if (!strcmp(st->state, "failed")) snprintf(o, n, "%s", STR_SERVICES_FAILED);
	else snprintf(o, n, "%s", st->on ? STR_SERVICES_NOT_RUNNING : STR_SERVICES_OFF);
}

static void services_render(void);
static void music_render(lv_obj_t *panel);
static void services_ask(void);

// The music services can read (music-status): each USB drive and network share under /media/music, and each share that isn't mounted, and why
#define MUSIC_MAX 16
static struct music_src { bool share, mounted; char name[72], src[208], why[16]; int used_mb, size_mb; } music[MUSIC_MAX];
static int n_music;
static bool music_known, music_asking;
static char music_ask_addr[208]; // the share a removal asks about

static void music_status_done(char *reply, void *data) {
	music_asking = false;
	const char *st = helper_reply_status(reply);
	if (strcmp(st, "ok")) return; // (an older openframe-scripts: no music section)
	n_music = 0;
	for (char *save = NULL, *line = strtok_r(reply, "\n", &save); line && n_music < MUSIC_MAX; line = strtok_r(NULL, "\n", &save)) {
		char *f[5] = { 0 };
		int k = 0;
		for (char *p = line; k < 5 && p; k++) { f[k] = p; p = strchr(p, '\t'); if (p) *p++ = 0; }
		if (k < 4) continue;
		struct music_src *m = &music[n_music++];
		memset(m, 0, sizeof *m);
		m->share = !strcmp(f[0], "share");
		snprintf(m->name, sizeof m->name, "%s", f[1]);
		snprintf(m->src, sizeof m->src, "%s", f[2]);
		m->mounted = k == 5;
		if (m->mounted) { m->used_mb = atoi(f[3]); m->size_mb = atoi(f[4]); }
		else snprintf(m->why, sizeof m->why, "%s", f[3]);
	}
	music_known = true;
	services_render();
}

static void svc_opts_follow(void);
static void svc_status_done(char *reply, void *data) {
	svc_asking = false;
	// asked before a switch's change was done: perhaps from before it, so asked again
	if (svc_ask_again) { svc_ask_again = false; services_ask(); return; }
	const char *st = helper_reply_status(reply);
	if (strcmp(st, "ok")) return;
	n_svc_st = 0;
	if (!svc_opt_saving) n_svc_opt = 0;
	for (char *save = NULL, *line = strtok_r(reply, "\n", &save); line && n_svc_st < SVC_MAX; line = strtok_r(NULL, "\n", &save)) {
		if (!strncmp(line, "opt ", 4)) { // opt <id> <name> <value, perhaps with spaces, or none>
			char *id = line + 4, *name = strchr(id, ' '), *value;
			if (svc_opt_saving || !name || n_svc_opt == SVC_OPT_MAX) continue;
			*name++ = 0;
			value = strchr(name, ' ');
			if (value) *value++ = 0;
			struct svc_opt *o = &svc_opt[n_svc_opt++];
			snprintf(o->id, sizeof o->id, "%s", id);
			snprintf(o->name, sizeof o->name, "%s", name);
			snprintf(o->value, sizeof o->value, "%s", value ? value : "");
			continue;
		}
		struct svc_state *v = &svc_st[n_svc_st];
		char on[8];
		if (sscanf(line, "%63s %15s %7s %d", v->id, v->state, on, &v->mem_mb) == 4) {
			v->on = !strcmp(on, "on");
			n_svc_st++;
		}
	}
	svc_known = true;
	services_render();
	svc_opts_follow();
}

// Done: built again from a status asked for after it (one already on its way may be from before), with the switch as it now is, and usable again
static void svc_set_done(char *reply, void *data) {
	if (data && svc_opt_saving > 0) svc_opt_saving--; // (an option's)
	const char *st = helper_reply_status(reply);
	if (strcmp(st, "ok")) late_dialog(STR_SERVICES_NOT_CHANGED, reason_text(st));
	svc_pending[0] = 0;
	svc_sig = 0;
	if (svc_asking) svc_ask_again = true;
	else services_ask();
}

static void svc_switch_changed(lv_event_t *e) {
	const struct sprite_app *a = lv_event_get_user_data(e);
	lv_obj_t *sw = lv_event_get_target(e);
	bool on = lv_obj_has_state(sw, LV_STATE_CHECKED);
	if (svc_pending[0]) return; // (it's disabled meanwhile, so this is only a stray)
	snprintf(svc_pending, sizeof svc_pending, "%s", a->id);
	lv_obj_add_state(sw, LV_STATE_DISABLED); // one change at a time, till the helper's done it
	char req[96];
	snprintf(req, sizeof req, "service-set %s %s\n", a->id, on ? "on" : "off");
	helper_request(req, svc_set_done, NULL);
}

static void svc_shop_clicked(lv_event_t *e) { shop_open(); }

/* A service's settings: its options (manifest: option.<name>=, as an app's), from the cog beside
   its switch. A switch each, as an app's sheet has, and a row for one that's typed, which opens
   the keyboard; Save there comes back to Services. The helper starts a running service again
   with each change. */

static char svc_opts_id[64]; // the service whose settings are showing, or being typed
static int svc_opts_i;        // and the option being typed

static struct sprite_app *svc_app(const char *id) {
	for (int i = 0; i < apps_count(); i++) {
		struct sprite_app *a = apps_get(i);
		if (a->service && !a->gone && !strcmp(a->id, id)) return a;
	}
	return NULL;
}

// The OpenFrame's name, as a service would use it for a name left empty: OpenFrame for one never named
static void svc_own_name(char *o, size_t n) {
	char name[260], host[72];
	sysinfo_name(name, sizeof name, host, sizeof host);
	snprintf(o, n, "%s", strcmp(name, "openframe") ? name : "OpenFrame");
}

// Option i of service a as the helper last said it is (svc_opt), or "" for its default
static struct svc_opt *svc_opt_find(const struct sprite_app *a, int i) {
	for (int k = 0; k < n_svc_opt; k++)
		if (!strcmp(svc_opt[k].id, a->id) && !strcmp(svc_opt[k].name, a->options[i].name)) return &svc_opt[k];
	return NULL;
}

static const char *svc_opt_value(const struct sprite_app *a, int i) {
	const struct svc_opt *o = i >= 0 && i < a->n_options ? svc_opt_find(a, i) : NULL;
	return o ? o->value : "";
}

static bool svc_opt_on(const struct sprite_app *a, int i) {
	const char *v = svc_opt_value(a, i);
	return v[0] ? !strcmp(v, "on") : a->options[i].on_default;
}

// A name that's the OpenFrame's own, or empty (which means it): either way the OpenFrame's
static bool svc_is_own_name(const char *v) {
	char own[260];
	if (!v[0]) return true;
	svc_own_name(own, sizeof own);
	return !strcmp(v, own);
}

// Sets it, through the helper, which writes it (services.txt, or the service's own file) and starts the service again if it's running; kept here too at once, for the settings to show till the next status
static void svc_opt_set(const struct sprite_app *a, int i, const char *v) {
	if (i < 0 || i >= a->n_options) return;
	struct svc_opt *o = svc_opt_find(a, i);
	if (!o && n_svc_opt < SVC_OPT_MAX) {
		o = &svc_opt[n_svc_opt++];
		snprintf(o->id, sizeof o->id, "%s", a->id);
		snprintf(o->name, sizeof o->name, "%s", a->options[i].name);
	}
	if (o) snprintf(o->value, sizeof o->value, "%s", v);
	char req[320];
	snprintf(req, sizeof req, "set app.%s.%s %s\n", a->id, a->options[i].name, v);
	svc_opt_saving++;
	helper_request(req, svc_set_done, (void *)1);
}

static void svc_opt_switch(lv_event_t *e) {
	struct sprite_app *a = svc_app(svc_opts_id);
	if (a) svc_opt_set(a, (int)(intptr_t)lv_event_get_user_data(e), lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED) ? "on" : "off");
}

static void svc_opt_type(lv_event_t *e) {
	struct sprite_app *a = svc_app(svc_opts_id);
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	dialog_close();
	if (!a || i >= a->n_options) return;
	svc_opts_i = i;
	const struct sprite_app_option *o = &a->options[i];
	snprintf(entry_opt_label, sizeof entry_opt_label, "%s", o->label);
	entry_opt_name = o->own_name;
	snprintf(entry_opt_hint, sizeof entry_opt_hint, "%s", o->note[0] ? o->note : o->own_name ? STR_SERVICES_OWN_NAME_HINT : "");
	char v[260];
	snprintf(v, sizeof v, "%s", svc_opt_value(a, i));
	if (!v[0] && o->own_name) svc_own_name(v, sizeof v); // the name it has, to change
	open_entry(ENTRY_OPTION, v);
}

static void svc_opt_save(const char *text) {
	char v[260], own[260];
	while (*text == ' ') text++; // spaces at either end are no part of it
	snprintf(v, sizeof v, "%s", text);
	for (size_t l = strlen(v); l && v[l - 1] == ' '; l--) v[l - 1] = 0;
	show_page(page_settings);
	struct sprite_app *a = svc_app(svc_opts_id);
	if (!a || svc_opts_i >= a->n_options) return;
	// the OpenFrame's own name, as it was: kept empty, so it carries on following the OpenFrame's name
	svc_own_name(own, sizeof own);
	if (a->options[svc_opts_i].own_name && !strcmp(v, own)) v[0] = 0;
	const char *was = svc_opt_value(a, svc_opts_i);
	if (a->options[svc_opts_i].own_name ? (svc_is_own_name(v) != svc_is_own_name(was) || (!svc_is_own_name(v) && strcmp(v, was))) : strcmp(v, was) != 0) {
		svc_opt_set(a, svc_opts_i, v);
		show_toast(STR_SERVICES_SAVED, 2500);
	}
}

// What a typed option's row says it is now: as it's set, or what empty means. Something typed that isn't a name (a line of a program's own options, say) on one line, ending in ... if it's longer: wrapped, it broke after a hyphen, splitting -o from its o. It's there in full to change, a tap away.
static void svc_opt_value_label(lv_obj_t *l2, const struct sprite_app *a, int i) {
	const struct sprite_app_option *o = &a->options[i];
	char v[300];
	const char *set = svc_opt_value(a, i);
	if (o->own_name && svc_is_own_name(set)) set = ""; // (as it is now, the OpenFrame's: said so)
	if (set[0]) snprintf(v, sizeof v, "%s", set);
	else if (o->own_name) {
		char own[260];
		svc_own_name(own, sizeof own);
		snprintf(v, sizeof v, STR_SERVICES_OWN_NAME, own);
	} else snprintf(v, sizeof v, "%s", o->empty[0] ? o->empty : STR_COMMON_NONE);
	if (!strcmp(lv_label_get_text(l2), v)) return;
	lv_label_set_text(l2, v);
	if (set[0] && !o->own_name) {
		lv_label_set_long_mode(l2, LV_LABEL_LONG_DOT);
		lv_obj_set_height(l2, lv_font_get_line_height(&pkg_font_16));
	} else {
		lv_label_set_long_mode(l2, LV_LABEL_LONG_WRAP);
		lv_obj_set_height(l2, LV_SIZE_CONTENT);
	}
}

// The value labels of the settings showing, by option, to follow what the service changes itself (Lyrion renaming Squeezelite) while they're open; each forgotten as it goes
static lv_obj_t *svc_opt_labels[APP_OPTIONS];

static void svc_opt_label_gone(lv_event_t *e) {
	lv_obj_t *l = lv_event_get_target(e);
	for (int i = 0; i < APP_OPTIONS; i++)
		if (svc_opt_labels[i] == l) svc_opt_labels[i] = NULL;
}

static void svc_opts_follow(void) {
	struct sprite_app *a = svc_app(svc_opts_id);
	if (!a) return;
	for (int i = 0; i < a->n_options && i < APP_OPTIONS; i++)
		if (svc_opt_labels[i]) svc_opt_value_label(svc_opt_labels[i], a, i);
}

// A typed option's row: its name, what it is now under it, and a chevron
static void svc_opt_row(lv_obj_t *card, const struct sprite_app *a, int i) {
	const struct sprite_app_option *o = &a->options[i];
	lv_obj_t *r = lv_obj_create(card);
	lv_obj_remove_style_all(r);
	lv_obj_set_size(r, DIALOG_MIN_W - 2 * DIALOG_PAD + 2 * LIST_ROW_PAD, LV_SIZE_CONTENT);
	lv_obj_set_style_translate_x(r, -LIST_ROW_PAD, 0);
	lv_obj_set_style_pad_hor(r, LIST_ROW_PAD, 0);
	lv_obj_set_style_pad_ver(r, 8, 0);
	lv_obj_set_style_margin_ver(r, -8, 0); // (the padding is the highlight's, not a gap)
	lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(r, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(r, 12, 0);
	lv_obj_set_style_bg_color(r, lv_color_white(), LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(r, LV_OPA_20, LV_STATE_PRESSED);
	lv_obj_set_style_radius(r, 12, 0);
	lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(r, svc_opt_type, LV_EVENT_CLICKED, (void *)(intptr_t)i);
	lv_obj_t *text = lv_obj_create(r);
	lv_obj_remove_style_all(text);
	lv_obj_set_height(text, LV_SIZE_CONTENT);
	lv_obj_set_flex_grow(text, 1);
	lv_obj_set_flex_flow(text, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(text, HINT_GAP, 0);
	lv_obj_remove_flag(text, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *l1 = lv_label_create(text);
	lv_label_set_text(l1, o->label);
	lv_label_set_long_mode(l1, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(l1, LV_PCT(100));
	lv_obj_set_style_text_font(l1, &pkg_font_20, 0);
	lv_obj_set_style_text_color(l1, lv_color_hex(C_TEXT), 0);
	lv_obj_t *l2 = lv_label_create(text);
	lv_label_set_text(l2, "");
	lv_obj_set_width(l2, LV_PCT(100));
	lv_obj_set_style_text_font(l2, &pkg_font_16, 0);
	svc_opt_value_label(l2, a, i);
	lv_obj_set_style_text_color(l2, lv_color_hex(C_DIM), 0);
	if (i < APP_OPTIONS) {
		svc_opt_labels[i] = l2;
		lv_obj_add_event_cb(l2, svc_opt_label_gone, LV_EVENT_DELETE, NULL);
	}
	lv_obj_t *box = lv_obj_create(r);
	lv_obj_remove_style_all(box);
	lv_obj_set_size(box, 32, 32);
	lv_obj_set_style_bg_color(box, lv_color_hex(C_ACCENT), 0);
	lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
	lv_obj_remove_flag(box, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	rounded(box);
	lv_obj_t *c = lv_label_create(box);
	lv_label_set_text(c, LV_SYMBOL_RIGHT);
	lv_obj_set_style_text_font(c, &lv_font_montserrat_16, 0);
	lv_obj_set_style_text_color(c, lv_color_white(), 0);
	lv_obj_center(c);
}

static void svc_cog_clicked(lv_event_t *e) {
	const struct sprite_app *a = lv_event_get_user_data(e);
	snprintf(svc_opts_id, sizeof svc_opts_id, "%s", a->id);
	lv_obj_t *card = dialog_open(NULL, a->name, NULL, true);
	lv_obj_set_style_text_font(lv_obj_get_child(card, 0), &pkg_font_28, 0); // its title, the service's name
	for (int i = 0; i < a->n_options; i++) {
		if (a->options[i].text) svc_opt_row(card, a, i);
		else sheet_switch(card, a->options[i].label, a->options[i].note, svc_opt_on(a, i), svc_opt_switch, (void *)(intptr_t)i);
	}
	dialog_button(card, STR_SERVICES_DONE, BUTTON_MAIN, dialog_cancel, NULL);
	sprite_lvgl_kick();
}

static void svc_row(lv_obj_t *panel, struct sprite_app *a, const struct svc_state *st, const char *ip) {
	lv_obj_t *card = lv_obj_create(panel);
	lv_obj_remove_style_all(card);
	lv_obj_set_size(card, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_style_bg_color(card, lv_color_hex(C_CARD), 0);
	lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
	lv_obj_set_style_radius(card, 12, 0);
	lv_obj_set_style_pad_all(card, 16, 0);
	lv_obj_set_style_pad_row(card, 14, 0);
	lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
	lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *r = lv_obj_create(card);
	lv_obj_remove_style_all(r);
	lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(r, 16, 0);
	lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
	static struct shop_app badge; // (shop_badge's stand-in for it; too big for the stack)
	memset(&badge, 0, sizeof badge);
	snprintf(badge.name, sizeof badge.name, "%s", a->name);
	snprintf(badge.icon, sizeof badge.icon, "%s", a->icon);
	badge.color = a->color;
	shop_badge(r, &badge, 48);
	lv_obj_t *col = lv_obj_create(r);
	lv_obj_remove_style_all(col);
	lv_obj_set_height(col, LV_SIZE_CONTENT);
	lv_obj_set_flex_grow(col, 1);
	lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(col, 4, 0);
	lv_obj_remove_flag(col, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *n = shop_text(col, a->name, &lv_font_montserrat_20, C_TEXT);
	lv_label_set_long_mode(n, LV_LABEL_LONG_DOT);
	lv_obj_set_height(n, lv_font_get_line_height(&lv_font_montserrat_20));
	char t[192];
	svc_text(t, sizeof t, st);
	lv_obj_t *line = shop_text(col, t, &lv_font_montserrat_16, st && !strcmp(st->state, "failed") ? C_WARN : C_DIM);
	if (n_svc_lines < SVC_MAX) { svc_lines[n_svc_lines].label = line; svc_lines[n_svc_lines++].app = a; }
	if (a->n_options) { // its settings
		lv_obj_t *cog = button(r, LV_SYMBOL_SETTINGS, BUTTON_OTHER, svc_cog_clicked, a);
		lv_obj_set_size(cog, BUTTON_H, BUTTON_H);
		rounded(cog);
	}
	lv_obj_t *sw = lv_switch_create(r);
	lv_obj_set_size(sw, 72, 38);
	if (!st || st->on) lv_obj_add_state(sw, LV_STATE_CHECKED);
	if (!st || !strcmp(svc_pending, a->id)) lv_obj_add_state(sw, LV_STATE_DISABLED); // till the helper's said
	lv_obj_add_event_cb(sw, svc_switch_changed, LV_EVENT_VALUE_CHANGED, a);
	if (!a->web || !ip[0] || !st || strcmp(st->state, "active")) return;
	// its own web page: the address, and a QR code to it
	char url[96];
	snprintf(url, sizeof url, "http://%s:%d", ip, a->web);
	lv_obj_t *w = lv_obj_create(card);
	lv_obj_remove_style_all(w);
	lv_obj_set_size(w, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(w, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(w, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(w, 16, 0);
	lv_obj_remove_flag(w, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *qbox = lv_obj_create(w); // the white margin a phone needs round it
	lv_obj_remove_style_all(qbox);
	lv_obj_set_size(qbox, SVC_QR + 2 * SHOP_QR_MARGIN, SVC_QR + 2 * SHOP_QR_MARGIN);
	lv_obj_set_style_bg_color(qbox, lv_color_white(), 0);
	lv_obj_set_style_bg_opa(qbox, LV_OPA_COVER, 0);
	lv_obj_set_style_radius(qbox, 8, 0);
	lv_obj_remove_flag(qbox, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *qr = lv_qrcode_create(qbox);
	lv_qrcode_set_size(qr, SVC_QR);
	lv_qrcode_set_dark_color(qr, lv_color_black());
	lv_qrcode_set_light_color(qr, lv_color_white());
	lv_qrcode_update(qr, url, strlen(url));
	lv_obj_center(qr);
	lv_obj_t *wc = lv_obj_create(w);
	lv_obj_remove_style_all(wc);
	lv_obj_set_height(wc, LV_SIZE_CONTENT);
	lv_obj_set_flex_grow(wc, 1);
	lv_obj_set_flex_flow(wc, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(wc, 6, 0);
	lv_obj_remove_flag(wc, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	snprintf(t, sizeof t, STR_SERVICES_WEB, a->name);
	shop_text(wc, t, &lv_font_montserrat_16, C_DIM);
	shop_text(wc, url, &lv_font_montserrat_20, C_TEXT);
}

// FNV-1a, over what the panel shows, piece by piece (so nothing is cut off, however much there is)
static uint32_t svc_hash(uint32_t h, const char *fmt, ...) {
	char t[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(t, sizeof t, fmt, ap);
	va_end(ap);
	for (const char *c = t; *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
	return (h ^ '|') * 16777619u;
}

// The OpenFrame's name for music (player-set, name.txt's player=), as the Services tab shows it
static char svc_player[260];

static void player_set_done(char *reply, void *data) {
	const char *st = helper_reply_status(reply);
	if (strcmp(st, "ok")) {
		lv_obj_t *card = dialog_open(NULL, STR_NAME_NOT_CHANGED, reason_text(st), true);
		dialog_button(card, STR_COMMON_OK, BUTTON_MAIN, dialog_cancel, NULL);
	} else show_toast(STR_NAME_RENAMED, 2500);
	services_render();
}

static void player_set_now(const char *name) {
	char req[260 + 16], n[260]; // (a name of 64 characters may be 256 bytes)
	while (*name == ' ') name++; // spaces at either end are no part of a name
	snprintf(n, sizeof n, "%s", name);
	for (size_t l = strlen(n); l && n[l - 1] == ' '; l--) n[l - 1] = 0;
	snprintf(req, sizeof req, "player-set\n%s\n", n);
	helper_request(req, player_set_done, NULL);
	show_page(page_settings);
}

static void player_clicked(lv_event_t *e) {
	char name[260];
	sysinfo_player(name, sizeof name);
	open_entry(ENTRY_PLAYER, name);
}

static void services_render(void) {
	if (!svc_panel) return;
	const char *ip = svc_ip;
	sysinfo_player(svc_player, sizeof svc_player);
	uint32_t sig = svc_hash(2166136261u, "%d %s %s %s", svc_known, ip, svc_pending, svc_player);
	int n = 0;
	for (int i = 0; i < apps_count(); i++) {
		struct sprite_app *a = apps_get(i);
		if (!a->service || a->gone) continue;
		n++;
		const struct svc_state *st = svc_find(a->id);
		sig = svc_hash(sig, "%s %s %s %d %d", a->id, a->name, st ? st->state : "-", st ? st->on : -1, a->web);
	}
	for (int i = 0; i < n_music; i++)
		sig = svc_hash(sig, "m%d %s %s %d %s %d %d", music[i].share, music[i].name, music[i].src, music[i].mounted, music[i].why, music[i].used_mb / 100, music[i].size_mb / 100);
	sig = svc_hash(sig, "%d", music_known);
	if (sig == 0) sig = 1;
	if (sig == svc_sig) {
		// the same but perhaps the memory: the status lines put right where they are
		for (int i = 0; i < n_svc_lines; i++) {
			char t[192];
			svc_text(t, sizeof t, svc_find(svc_lines[i].app->id));
			if (strcmp(lv_label_get_text(svc_lines[i].label), t)) lv_label_set_text(svc_lines[i].label, t);
		}
		return;
	}
	svc_sig = sig;
	int32_t scrolled = lv_obj_get_scroll_y(svc_panel); // built again where it was scrolled to, not at the top
	lv_obj_clean(svc_panel);
	n_svc_lines = 0;
	// with services: first, the name they go by (name.txt's player=), under a heading of its own, in a row tapped to change it, as About's name, with a note under it
	if (n) {
		section(svc_panel, STR_SERVICES_PLAYER_HEAD);
		lv_obj_t *nr = lv_obj_create(svc_panel);
		lv_obj_remove_style_all(nr);
		lv_obj_set_flex_flow(nr, LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(nr, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
		lv_obj_remove_flag(nr, LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_t *l = lv_label_create(nr);
		lv_label_set_text(l, svc_player);
		lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
		lv_obj_set_style_text_color(l, lv_color_hex(C_TEXT), 0);
		lv_obj_set_flex_grow(l, 1);
		lv_obj_set_height(l, lv_font_get_line_height(lv_obj_get_style_text_font(l, 0)));
		row_pressable(nr, player_clicked, NULL);
		shop_text(svc_panel, STR_SERVICES_PLAYER_NOTE, &lv_font_montserrat_16, C_DIM);
	}
	section(svc_panel, STR_SERVICES_HEAD);
	lv_obj_set_style_margin_top(lv_obj_get_child(svc_panel, 0), 0, 0); // at the panel's top, as every first heading
	if (!n) {
		shop_text(svc_panel, STR_SERVICES_NONE, &lv_font_montserrat_20, C_TEXT);
		lv_obj_t *row = button_row(svc_panel);
		button(row, STR_SERVICES_OPEN_SHOP, BUTTON_OTHER, svc_shop_clicked, NULL);
		return;
	}
	shop_text(svc_panel, STR_SERVICES_NOTE, &lv_font_montserrat_16, C_DIM);
	for (int i = 0; i < apps_count(); i++) {
		struct sprite_app *a = apps_get(i);
		if (a->service && !a->gone) svc_row(svc_panel, a, svc_find(a->id), ip);
	}
	if (music_known) music_render(svc_panel); // (once openframe-scripts can say, with music-mount)
	lv_obj_update_layout(svc_panel);
	int32_t most = lv_obj_get_scroll_y(svc_panel) + lv_obj_get_scroll_bottom(svc_panel); // as far as it scrolls now
	lv_obj_scroll_to_y(svc_panel, LV_MAX(0, LV_MIN(scrolled, most)), LV_ANIM_OFF);
}

// Asks the helper how the services and the music are (each reply builds what's changed)
static void services_ask(void) {
	svc_address(svc_ip, sizeof svc_ip); // (once a poll: it reads all About does)
	if (!music_asking) {
		music_asking = true;
		helper_request("music-status\n", music_status_done, NULL);
	}
	if (svc_asking) return;
	svc_asking = true;
	helper_request("service-status\n", svc_status_done, NULL);
}

static void services_show(void) {
	services_render();
	services_ask();
}

/* the music: drives and shares, adding and removing shares */

static void share_done(char *reply, void *data) {
	const char *st = helper_reply_status(reply);
	bool adding = data != NULL;
	if (strcmp(st, "ok")) late_dialog(adding ? STR_MUSIC_NOT_ADDED : STR_MUSIC_NOT_REMOVED, reason_text(st));
	else if (adding) show_toast(STR_MUSIC_ADDED, 3000);
	svc_sig = 0;
	services_show();
}

static void share_add_now(const char *password) {
	static char req[600];
	snprintf(req, sizeof req, "share-add\n%s\n%s\n%s\n", share_addr, share_user, password);
	show_toast(STR_MUSIC_ADDING, 6000);
	helper_request(req, share_done, (void *)1);
	explicit_bzero(req, sizeof req); // (the helper has its copy)
	// back to Services, where it was scrolled to (the music is below the services, so not at the top)
	int32_t scrolled = svc_panel ? lv_obj_get_scroll_y(svc_panel) : 0;
	settings_show_tab(TAB_SERVICES);
	show_page(page_settings);
	if (svc_panel) lv_obj_scroll_to_y(svc_panel, scrolled, LV_ANIM_OFF);
}

static void share_add_clicked(lv_event_t *e) {
	share_addr[0] = share_user[0] = 0;
	open_entry(ENTRY_SHARE, "");
}

static void share_remove_go(lv_event_t *e) {
	dialog_close();
	char req[256];
	snprintf(req, sizeof req, "share-remove\n%s\n", music_ask_addr);
	helper_request(req, share_done, NULL);
}

static void share_remove_clicked(lv_event_t *e) {
	const struct music_src *m = lv_event_get_user_data(e);
	snprintf(music_ask_addr, sizeof music_ask_addr, "%s", m->src);
	char t[128];
	snprintf(t, sizeof t, STR_MUSIC_REMOVE_ASK, m->name);
	lv_obj_t *card = dialog_open(NULL, t, STR_MUSIC_REMOVE_NOTE, true);
	dialog_button(card, LV_SYMBOL_TRASH "  " STR_MUSIC_REMOVE, BUTTON_DANGER, share_remove_go, NULL);
	dialog_button(card, STR_COMMON_CANCEL, BUTTON_OTHER, dialog_cancel, NULL);
}

static void music_row(lv_obj_t *panel, struct music_src *m) {
	lv_obj_t *r = lv_obj_create(panel);
	lv_obj_remove_style_all(r);
	lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_style_min_height(r, ROW_H, 0);
	lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(r, 14, 0);
	lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *g = lv_label_create(r);
	lv_label_set_text(g, m->share ? UI_ICON_NETWORK : UI_ICON_HARD_DRIVE);
	lv_obj_set_style_text_font(g, &sprite_ui_24, 0);
	lv_obj_set_style_text_color(g, lv_color_hex(C_ACCENT), 0);
	lv_obj_t *col = lv_obj_create(r);
	lv_obj_remove_style_all(col);
	lv_obj_set_height(col, LV_SIZE_CONTENT);
	lv_obj_set_flex_grow(col, 1);
	lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(col, 2, 0);
	lv_obj_remove_flag(col, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *n = shop_text(col, m->name, &lv_font_montserrat_20, C_TEXT);
	lv_label_set_long_mode(n, LV_LABEL_LONG_DOT);
	lv_obj_set_height(n, lv_font_get_line_height(&lv_font_montserrat_20));
	char t[256];
	if (m->mounted && !m->share) snprintf(t, sizeof t, STR_MUSIC_USB, m->used_mb / 1024.0, m->size_mb / 1024.0);
	else if (m->mounted) snprintf(t, sizeof t, "%s", m->src);
	else snprintf(t, sizeof t, "%s", !strcmp(m->why, "password") ? STR_MUSIC_WHY_PASSWORD : !strcmp(m->why, "missing") ? STR_MUSIC_WHY_MISSING
					  : !strcmp(m->why, "unreachable") ? STR_MUSIC_WHY_UNREACHABLE : STR_MUSIC_WHY_WAITING);
	lv_obj_t *d = shop_text(col, t, &lv_font_montserrat_16, m->mounted ? C_DIM : C_WARN);
	lv_label_set_long_mode(d, LV_LABEL_LONG_DOT);
	lv_obj_set_height(d, lv_font_get_line_height(&lv_font_montserrat_16));
	if (!m->share) return;
	lv_obj_t *b = button(r, LV_SYMBOL_TRASH, BUTTON_OTHER, share_remove_clicked, m);
	lv_obj_set_width(b, BUTTON_H + 8);
}

static void music_render(lv_obj_t *panel) {
	section(panel, STR_MUSIC_HEAD);
	shop_text(panel, STR_MUSIC_NOTE, &lv_font_montserrat_16, C_DIM);
	for (int i = 0; i < n_music; i++) music_row(panel, &music[i]);
	if (music_known && !n_music) shop_text(panel, STR_MUSIC_NONE, &lv_font_montserrat_20, C_TEXT);
	lv_obj_t *row = button_row(panel);
	button(row, LV_SYMBOL_PLUS "  " STR_MUSIC_ADD_SHARE, BUTTON_OTHER, share_add_clicked, NULL);
}

static void services_build(lv_obj_t *panel) {
	svc_panel = panel;
	services_render();
}
