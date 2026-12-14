// SPDX-License-Identifier: GPL-3.0-or-later
// nowplaying.c: Now Playing, what the OpenFrame is playing, full screen: the artwork, the
// title, artist and album, where it's coming from, and how far through it is. It shows as the
// screensaver (when it's the one chosen, while something plays: the flip clock otherwise), or
// when the music note in the status bar is tapped; a touch ends it, as the screensaver's does.
//
// What's playing comes from the services playing it. Shairport Sync (ofapp-shairport-sync)
// sends its metadata to 127.0.0.1:5555 over UDP, in its own form: each item a 4-byte type and
// code then the data, items too big for a datagram in chunks ("ssnc" "chnk": the chunk's index,
// how many, then the item's type and code). AirPlay 1 senders give the title, artist and album
// as "core" items (minm, asar, asal) and the artwork as "ssnc" PICT; AirPlay 2 senders give
// them in Apple's now-playing messages, binary property lists that shairport-sync passes on as
// "ssnc" copl (updateMRNowPlayingInfo, with the artwork in it too). The session's start and end
// (abeg, aend), pauses (paus, pres, prsm) and the sender's name (snam) are "ssnc" items as well.
// Anything on this OpenFrame could send to that port; the worst it could do is show the wrong
// title, and everything read is checked against the datagram's length.
//
// An app that plays (Radio) sends the same items, in the same form, and says what it is first:
// "sprt" srce, its id (its manifest's name), which starts its session, and shows the app's name
// where AirPlay's would be. Then, as they change: "sprt" name, where it's playing from (a
// station), "sprt" live (a live stream: no times), core minm, asar and asal, ssnc PICT, a
// heartbeat (ssnc phbt) every few seconds while it plays, and ssnc aend as it stops. It can ask
// for Now Playing to show, over everything till a touch, as the bar's note does ("sprt" show,
// in its session, while it's the app showing or opening: Radio, opening with its first station,
// so a unit that opens it at startup comes up playing). Now Playing only shows things: an app's
// own screen has its controls. An app that ends (or crashes) ends its session, said or not.
// Started with nobody's finger on it (Radio's station as it opens, at startup or as it's reopened
// for a change of sound output), it says "sprt" asrc in place of srce: that doesn't take over from
// anything already playing (it's told stop at once), and a service found playing on from before
// Sprite started again (its heartbeat) wins over it.
//
// A service plays the same way (Squeezelite, telling us what Lyrion's playing on it), with two
// items more, for a player that isn't on the screen and carries on while Sprite is started again
// (an update): "sprt" time, how far into the track it is and how long the track is, in seconds
// ("12.5 241.3"; a duration of 0 for none), as it starts, pauses, carries on or jumps; and "sprt"
// beat in place of the heartbeat, its id, which a Sprite that doesn't know its session (started
// again since) answers with "sprt" anew: it says everything again, from srce. An empty ssnc PICT
// takes away the artwork (a track without any).
//
// One thing plays at a time, and the newest wins, with nothing carrying on after it: someone's
// there to listen, and can start again whatever they like. An app or service that starts while
// another plays takes over, and the other's told "sprt" stop, to the address its srce came from,
// and what it still sends is left aside till it starts again itself. AirPlay starting does the
// same to an app that plays. An app starting while AirPlay plays ends AirPlay's session: the
// helper starts Shairport Sync's service again (its sender sees the speaker go), and what it
// still sends for a moment after is left aside.
//
// An alarm isn't something playing: what plays carries on under it, muted (the shell's doing),
// and is heard again once it's over, and anything that starts while it rings is muted too.
// Where what plays can't be muted (a DAC direct, with no control that silences it), the alarm
// stops it, in the same way as anything newer, and anything that starts while it rings is
// stopped at once.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <setjmp.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <jpeglib.h>
#include <png.h>
#include "lvgl.h"
#include "sprite.h"

extern const lv_font_t sprite_text_32, sprite_text_24, sprite_text_20, sprite_text_14, sprite_ui_16;
#include "ui_icons.h"

#define NP_PORT 5555
#define NP_ITEM_MAX (2 * 1024 * 1024) // the biggest item put together from chunks (artwork, in a plist)
#define NP_ART 360                    // the artwork's side on screen
#define NP_MARGIN 60                  // the artwork from the screen's top (and foot)
#define NP_LEFT 44                    // ... and from its left, as the text's room is from its right (text seldom fills its width, so with even margins everything looked shifted right)
#define NP_GAP 40                     // between it and the text
#define NP_TEXT_W (SPRITE_W - NP_LEFT - NP_ART - NP_GAP - 44)
#define NP_INSET 16                   // the text's top and the times' foot, in from the artwork's

#define C_NP_BG 0x131920
#define C_NP_TEXT 0xe8edf2
#define C_NP_DIM 0x9aa6b2
#define C_NP_TRACK 0x2a3440 // the progress bar's empty part
#define C_NP_CARD 0x1c242c  // where artwork would be, without any

/* ---- what's playing ---- */

static struct {
	bool active;            // a session's going (shairport-sync's active state: from playing till a while after it stops)
	bool playing;           // ... and not paused
	char title[256], artist[256], album[256], sender[128];
	char playlist[128];     // the playlist it's playing from (an AirPlay 2 sender's collection, when it isn't the album)
	bool live;              // a live stream (radio): no times, which mean nothing for one
	char item[96];          // the sender's id for what's playing (AirPlay 2's ContentItemIdentifier), to know a new one
	char in_fmt[32], out_fmt[32]; // what shairport-sync receives (sdsc: "AAC/48000/F24/2") and sends on (odsc: "44100/S32_LE/2"), told as a sender connects: kept till it goes
	double duration;        // seconds, 0 if not known
	double elapsed;         // seconds into it, at 'at'
	uint32_t at;            // lv_tick when elapsed was so
	lv_draw_buf_t *art;     // NP_ART square, or NULL
	uint32_t art_hash;      // of the encoded artwork shown, so the same picture twice is decoded once
	uint32_t tint;          // the background's colour, from the artwork
	uint32_t stopped;       // lv_tick when it stopped playing (Paused shows only once it's lasted: a track change stops it for a moment)
	uint32_t heard;         // lv_tick when anything last came
	bool heartbeat;         // shairport-sync sends one while playing (phbt: its progress_interval), so silence means it's gone
	char app[64];           // the app playing it (its id), or "" for AirPlay
	char app_name[64];      // ... and its name, as its tile has it
	const char *app_glyph;  // ... its glyph, if it's a radio, a boom box or a music list (Now Playing has those, and AirPlay's, at its size), else ""
	char station[128];      // where the app's playing from (sprt name)
} np;

// The app that last said it was playing, and where it's told things
static struct {
	bool set;
	bool by_itself;         // started with nobody's finger on it (sprt asrc: Radio's station as it opens): something already playing wins over it
	bool gone;              // (not set: the app at addr has gone, and anything still on its way from there is dropped)
	struct sockaddr_in addr;
	char id[64];            // which app it is (its session ends if it does: nowplaying_app_gone)
} np_src;
static const struct sockaddr_in *np_from; // where the item being read came from (NULL: put together from chunks)

// Apps told to stop as another took over: what they still send is left aside, till they start again themselves
#define NP_OLD 4
#define NP_OLD_MS 60000 // (forgotten after a minute: what's still on its way comes in moments, and the address may be another's later)
static struct sockaddr_in np_old[NP_OLD];
static uint32_t np_old_at[NP_OLD];
static int np_old_n;

static bool same_addr(const struct sockaddr_in *a, const struct sockaddr_in *b) {
	return a->sin_port == b->sin_port && a->sin_addr.s_addr == b->sin_addr.s_addr;
}

static void np_old_drop(int i) {
	memmove(np_old + i, np_old + i + 1, sizeof np_old[0] * (np_old_n - i - 1));
	memmove(np_old_at + i, np_old_at + i + 1, sizeof np_old_at[0] * (np_old_n - i - 1));
	np_old_n--;
}

static int np_old_find(const struct sockaddr_in *a) {
	for (int i = 0; i < np_old_n; i++) {
		if (lv_tick_elaps(np_old_at[i]) >= NP_OLD_MS) { np_old_drop(i--); continue; }
		if (same_addr(&np_old[i], a)) return i;
	}
	return -1;
}

static void np_old_add(const struct sockaddr_in *a) {
	int i = np_old_find(a);
	if (i >= 0) { np_old_at[i] = lv_tick_get(); return; }
	if (np_old_n == NP_OLD) np_old_drop(0); // (the oldest forgotten)
	np_old[np_old_n] = *a;
	np_old_at[np_old_n++] = lv_tick_get();
}

static void np_old_remove(const struct sockaddr_in *a) {
	int i = np_old_find(a);
	if (i >= 0) np_old_drop(i);
}

#define NP_PAUSED_MS 1500
static bool np_log; // SPRITE_NP_LOG=1: each item that arrives, in the journal

static bool np_saver, np_opened, np_asleep; // shown as the screensaver; opened from the bar; the screen off
static int np_fd = -1;
static uint8_t *chunk_buf;
static size_t chunk_len;
static uint32_t chunk_next, chunk_count, chunk_type, chunk_code;
static bool chunk_ok; // an item's chunks are coming, in turn

static void np_refresh(void);
static void session_forget(void);
static void art_keep(const uint8_t *d, size_t n);

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint32_t code4(const char *s) { return be32((const uint8_t *)s); }

static uint32_t fnv(const uint8_t *p, size_t n) {
	uint32_t h = 2166136261u;
	for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
	return h;
}

// Text from a sender into one of ours: what fits, cut at a character's start, with control characters as spaces
static void set_str(char *dst, size_t n, const uint8_t *s, size_t len) {
	if (len >= n) {
		len = n - 1;
		while (len && (s[len] & 0xc0) == 0x80) len--;
	}
	for (size_t i = 0; i < len; i++) dst[i] = s[i] < 0x20 ? ' ' : (char)s[i];
	dst[len] = 0;
}

static void progress_at(double elapsed, double duration) {
	np.elapsed = elapsed < 0 ? 0 : elapsed;
	if (duration > 0) np.duration = duration;
	np.at = lv_tick_get();
}

static double elapsed_now(void) {
	double e = np.elapsed + (np.playing ? lv_tick_elaps(np.at) / 1000.0 : 0);
	return np.duration > 0 && e > np.duration ? np.duration : e;
}

// Playing or not: the time so far kept as it stops, and counted on from now as it starts again, whichever item says so first
static void set_playing(bool on) {
	if (np.playing == on) return;
	if (!on) {
		np.elapsed = elapsed_now();
		np.stopped = lv_tick_get();
	}
	np.at = lv_tick_get();
	np.playing = on;
}

static void clear_track(void) {
	np.title[0] = np.artist[0] = np.album[0] = np.playlist[0] = 0;
	np.live = false;
	np.duration = 0;
	progress_at(0, 0);
}

// A picture that's done with. The screen may still be drawing it (fading out, or until np_fill
// gives it the next), so while it's showing it's kept till then (art_unused), else freed now.
static lv_obj_t *scr, *art_img; // (the screen's, below)
static lv_draw_buf_t *art_retired;

static void art_free(lv_draw_buf_t *b) {
	lv_image_cache_drop(b);
	lv_draw_buf_destroy(b);
}

static void art_retire(lv_draw_buf_t *b) {
	if (!b) return;
	if (art_img && lv_image_get_src(art_img) == b) {
		if (!lv_obj_has_flag(scr, LV_OBJ_FLAG_HIDDEN)) { // (drawn: kept till it isn't)
			if (art_retired) art_free(art_retired);
			art_retired = b;
			return;
		}
		lv_image_set_src(art_img, NULL);
	}
	art_free(b);
}

// The kept one, once the screen no longer shows it
static void art_unused(void) {
	if (!art_retired || (art_img && lv_image_get_src(art_img) == art_retired && !lv_obj_has_flag(scr, LV_OBJ_FLAG_HIDDEN))) return;
	if (art_img && lv_image_get_src(art_img) == art_retired) lv_image_set_src(art_img, NULL);
	art_free(art_retired);
	art_retired = NULL;
}

static void drop_art(void) {
	art_retire(np.art);
	np.art = NULL;
	np.art_hash = 0;
	art_keep(NULL, 0);
}

static void clear_all(void) {
	clear_track();
	np.item[0] = np.app[0] = np.app_name[0] = np.station[0] = 0;
	np.app_glyph = "";
	np.heartbeat = false;
	np.active = np.playing = false;
	drop_art();
	session_forget();
}

/* ---- artwork: JPEG or PNG, decoded (JPEG scaled down as it's decoded), then cropped to a
   square from its middle and fitted to NP_ART, once, so drawing it is a plain copy ---- */

struct jerr { struct jpeg_error_mgr mgr; jmp_buf jb; };
static void jerr_exit(j_common_ptr c) { longjmp(((struct jerr *)c->err)->jb, 1); }

// RGBA (as LVGL's ARGB8888 lies in memory: B, G, R, A), w x h, malloc'd
static uint8_t *decode_jpeg(const uint8_t *d, size_t n, int *w, int *h) {
	struct jpeg_decompress_struct c;
	struct jerr e;
	uint8_t *volatile px = NULL;
	c.err = jpeg_std_error(&e.mgr);
	e.mgr.error_exit = jerr_exit;
	if (setjmp(e.jb)) {
		jpeg_destroy_decompress(&c);
		free(px);
		return NULL;
	}
	jpeg_create_decompress(&c);
	c.mem->max_memory_to_use = 64L << 20; // (a progressive one reads all of itself first, at full size)
	jpeg_mem_src(&c, d, n);
	jpeg_read_header(&c, TRUE);
	// artwork is 3000 a side at most: bigger is a picture made to cost (and progressive, to fill memory)
	if (c.image_width > 4096 || c.image_height > 4096) longjmp(e.jb, 1);
	// scaled by M/8 as it's decoded, to the smallest that still covers NP_ART
	unsigned side = c.image_width < c.image_height ? c.image_width : c.image_height;
	unsigned m = side ? (NP_ART * 8 + side - 1) / side : 8;
	c.scale_num = m < 1 ? 1 : m > 8 ? 8 : m;
	c.scale_denom = 8;
	c.out_color_space = JCS_EXT_BGRA;
	jpeg_start_decompress(&c);
	if (c.output_width > 8192 || c.output_height > 8192) longjmp(e.jb, 1);
	*w = c.output_width;
	*h = c.output_height;
	px = malloc((size_t)*w * *h * 4);
	if (!px) longjmp(e.jb, 1);
	while (c.output_scanline < c.output_height) {
		JSAMPROW row = px + (size_t)c.output_scanline * *w * 4;
		jpeg_read_scanlines(&c, &row, 1);
	}
	jpeg_finish_decompress(&c);
	jpeg_destroy_decompress(&c);
	return px;
}

static uint8_t *decode_png(const uint8_t *d, size_t n, int *w, int *h) {
	png_image im = { .version = PNG_IMAGE_VERSION };
	if (!png_image_begin_read_from_memory(&im, d, n)) return NULL;
	if (im.width > 2048 || im.height > 2048) { png_image_free(&im); return NULL; } // (16 MB decoded, and averaged on the UI's own thread)
	im.format = PNG_FORMAT_BGRA;
	uint8_t *px = malloc(PNG_IMAGE_SIZE(im));
	if (!px || !png_image_finish_read(&im, NULL, px, 0, NULL)) { free(px); png_image_free(&im); return NULL; }
	*w = im.width;
	*h = im.height;
	return px;
}

static void set_art(const uint8_t *d, size_t n) {
	if (n < 8) return;
	uint32_t hash = fnv(d, n);
	if (np.art && hash == np.art_hash) return;
	int w = 0, h = 0;
	uint8_t *px = d[0] == 0xff && d[1] == 0xd8 ? decode_jpeg(d, n, &w, &h) :
		!memcmp(d, "\x89PNG", 4) ? decode_png(d, n, &w, &h) : NULL;
	if (!px || w < 1 || h < 1) { free(px); return; }
	lv_draw_buf_t *b = lv_draw_buf_create(NP_ART, NP_ART, LV_COLOR_FORMAT_ARGB8888, 0);
	if (!b) { free(px); return; }
	// the middle square, each of ours the average of the pixels it covers (or the one it's in)
	int side = w < h ? w : h, x0 = (w - side) / 2, y0 = (h - side) / 2;
	uint64_t sum[3] = { 0 };
	for (int y = 0; y < NP_ART; y++) {
		int sy0 = y0 + y * side / NP_ART, sy1 = y0 + (y + 1) * side / NP_ART;
		if (sy1 <= sy0) sy1 = sy0 + 1;
		uint8_t *out = b->data + (size_t)y * b->header.stride;
		for (int x = 0; x < NP_ART; x++) {
			int sx0 = x0 + x * side / NP_ART, sx1 = x0 + (x + 1) * side / NP_ART;
			if (sx1 <= sx0) sx1 = sx0 + 1;
			uint32_t acc[4] = { 0 }, cnt = 0;
			for (int sy = sy0; sy < sy1; sy++)
				for (int sx = sx0; sx < sx1; sx++) {
					const uint8_t *p = px + ((size_t)sy * w + sx) * 4;
					acc[0] += p[0], acc[1] += p[1], acc[2] += p[2], acc[3] += p[3], cnt++;
				}
			for (int k = 0; k < 4; k++) out[x * 4 + k] = acc[k] / cnt;
			for (int k = 0; k < 3; k++) sum[k] += out[x * 4 + k];
		}
	}
	free(px);
	art_retire(np.art);
	np.art = b;
	np.art_hash = hash;
	art_keep(d, n);
	// the background: the picture's average colour, darkened well under the text
	uint32_t n2 = NP_ART * NP_ART, bl = sum[0] / n2, g = sum[1] / n2, r = sum[2] / n2;
	np.tint = (r * 35 / 100 + 0x13 * 65 / 100) << 16 | (g * 35 / 100 + 0x19 * 65 / 100) << 8 | (bl * 35 / 100 + 0x20 * 65 / 100);
}

/* ---- binary property lists (Apple's bplist00), enough to read a now-playing message: a
   dictionary's values by key, and strings, numbers, dates and data. Every offset is checked
   against the list's length. ---- */

struct bp {
	const uint8_t *d;
	size_t n;
	unsigned osize, rsize;  // the offset table's integers, and object references, in bytes
	uint64_t count, table;  // objects, and where the offset table is
};

static uint64_t be_n(const uint8_t *p, unsigned k) {
	uint64_t v = 0;
	for (unsigned i = 0; i < k; i++) v = v << 8 | p[i];
	return v;
}

static bool bp_open(struct bp *b, const uint8_t *d, size_t n, uint64_t *top) {
	if (n < 40 || memcmp(d, "bplist00", 8)) return false;
	const uint8_t *t = d + n - 32;
	b->d = d, b->n = n, b->osize = t[6], b->rsize = t[7];
	b->count = be_n(t + 8, 8), *top = be_n(t + 16, 8), b->table = be_n(t + 24, 8);
	if (!b->osize || b->osize > 8 || !b->rsize || b->rsize > 8 || *top >= b->count) return false;
	if (b->table >= n || b->count > (n - b->table) / b->osize) return false;
	return true;
}

// Where object i starts, or 0 if it's out of bounds (an object never starts at 0: the header's there)
static size_t bp_at(const struct bp *b, uint64_t i) {
	if (i >= b->count) return 0;
	uint64_t o = be_n(b->d + b->table + i * b->osize, b->osize);
	return o >= 8 && o < b->n ? (size_t)o : 0;
}

// An object's marker type (its high nibble), and its count and where its contents start
static int bp_head(const struct bp *b, uint64_t i, uint64_t *count, size_t *body) {
	size_t o = bp_at(b, i);
	if (!o) return -1;
	int type = b->d[o] >> 4;
	uint64_t c = b->d[o] & 15;
	size_t p = o + 1;
	if (c == 15 && type != 0 && type != 1 && type != 2 && type != 3) { // the count follows, as an int
		if (p >= b->n || b->d[p] >> 4 != 1) return -1;
		unsigned k = 1u << (b->d[p] & 15);
		if (k > 8 || p + 1 + k > b->n) return -1;
		c = be_n(b->d + p + 1, k);
		p += 1 + k;
	}
	*count = c;
	*body = p;
	return type;
}

static bool bp_str(const struct bp *b, uint64_t i, char *out, size_t n) {
	uint64_t c;
	size_t p;
	int t = bp_head(b, i, &c, &p);
	if (t == 5) { // ASCII
		if (c > b->n - p) return false;
		set_str(out, n, b->d + p, c);
		return true;
	}
	if (t == 6) { // UTF-16, big-endian: into UTF-8
		if (c > (b->n - p) / 2) return false;
		size_t o = 0;
		for (uint64_t k = 0; k < c; k++) {
			uint32_t u = b->d[p + 2 * k] << 8 | b->d[p + 2 * k + 1];
			if (u >= 0xd800 && u < 0xdc00 && k + 1 < c) { // a surrogate pair
				uint32_t lo = b->d[p + 2 * k + 2] << 8 | b->d[p + 2 * k + 3];
				if (lo >= 0xdc00 && lo < 0xe000) { u = 0x10000 + ((u - 0xd800) << 10) + (lo - 0xdc00); k++; }
			}
			if (u >= 0xd800 && u < 0xe000) u = 0xfffd; // (half a pair, alone: not a character)
			char e[4];
			int m = u < 0x80 ? (e[0] = u < 0x20 ? ' ' : u, 1) :
				u < 0x800 ? (e[0] = 0xc0 | u >> 6, e[1] = 0x80 | (u & 63), 2) :
				u < 0x10000 ? (e[0] = 0xe0 | u >> 12, e[1] = 0x80 | (u >> 6 & 63), e[2] = 0x80 | (u & 63), 3) :
				(e[0] = 0xf0 | u >> 18, e[1] = 0x80 | (u >> 12 & 63), e[2] = 0x80 | (u >> 6 & 63), e[3] = 0x80 | (u & 63), 4);
			if (o + m >= n) break;
			memcpy(out + o, e, m);
			o += m;
		}
		out[o] = 0;
		return true;
	}
	return false;
}

// A number: an integer, a real, or a date (seconds since 2001), as a double
static bool bp_num(const struct bp *b, uint64_t i, double *v) {
	size_t o = bp_at(b, i);
	if (!o) return false;
	int t = b->d[o] >> 4;
	unsigned k = 1u << (b->d[o] & 15);
	if (k > 8 || o + 1 + k > b->n) return false;
	uint64_t raw = be_n(b->d + o + 1, k);
	if (t == 1) { *v = k == 8 ? (double)(int64_t)raw : (double)raw; return true; }
	if ((t == 2 || t == 3) && k == 8) { double x; memcpy(&x, &raw, 8); *v = x; return true; }
	if (t == 2 && k == 4) { uint32_t r32 = raw; float f; memcpy(&f, &r32, 4); *v = f; return true; }
	return false;
}

static bool bp_data(const struct bp *b, uint64_t i, const uint8_t **d, size_t *n) {
	uint64_t c;
	size_t p;
	if (bp_head(b, i, &c, &p) != 4 || c > b->n - p) return false;
	*d = b->d + p;
	*n = c;
	return true;
}

// A dictionary's value for a key, as its object
static bool bp_get(const struct bp *b, uint64_t dict, const char *key, uint64_t *val) {
	uint64_t c;
	size_t p;
	// (Apple's have a few dozen keys: one of thousands is made to cost, as each lookup reads them all)
	if (bp_head(b, dict, &c, &p) != 13 || c > 512 || c > (b->n - p) / (2 * b->rsize)) return false;
	char k[96];
	for (uint64_t j = 0; j < c; j++) {
		if (!bp_str(b, be_n(b->d + p + j * b->rsize, b->rsize), k, sizeof k) || strcmp(k, key)) continue;
		*val = be_n(b->d + p + (c + j) * b->rsize, b->rsize);
		return true;
	}
	return false;
}

#define MR "kMRMediaRemoteNowPlayingInfo"

// One of Apple's now-playing messages (shairport-sync's ssnc copl)
// True if it says it's playing (which starts a session: an iPhone that's connected but idle sends messages too, and they mustn't)
static bool now_playing_plist(const uint8_t *d, size_t n) {
	struct bp b;
	uint64_t top, o, params, info;
	char s[64];
	if (!bp_open(&b, d, n, &top) || !bp_get(&b, top, "type", &o) || !bp_str(&b, o, s, sizeof s)) return false;
	if (strcmp(s, "updateMRNowPlayingInfo") || !bp_get(&b, top, "params", &params) || !bp_get(&b, params, "params", &info)) return false;
	// "replace" starts a new track's details; "update" changes some of them
	if (bp_get(&b, params, "mergePolicy", &o) && bp_str(&b, o, s, sizeof s) && !strcmp(s, "replace")) clear_track();
	// a different item, without a picture of its own: not the last one's
	char item[sizeof np.item];
	if (bp_get(&b, info, MR "ContentItemIdentifier", &o) && bp_str(&b, o, item, sizeof item) && strcmp(item, np.item)) {
		if (np.item[0] && !bp_get(&b, info, MR "ArtworkData", &o)) drop_art();
		snprintf(np.item, sizeof np.item, "%s", item);
	}
	if (bp_get(&b, info, MR "Title", &o)) bp_str(&b, o, np.title, sizeof np.title);
	if (bp_get(&b, info, MR "Artist", &o)) bp_str(&b, o, np.artist, sizeof np.artist);
	if (bp_get(&b, info, MR "Album", &o)) bp_str(&b, o, np.album, sizeof np.album);
	uint64_t coll;
	if (bp_get(&b, info, MR "CollectionInfo", &coll) && bp_get(&b, coll, "kMRMediaRemoteNowPlayingCollectionInfoKeyTitle", &o)) {
		bp_str(&b, o, np.playlist, sizeof np.playlist);
		if (!strcmp(np.playlist, np.album)) np.playlist[0] = 0; // (an album's own: nothing to add)
	}
	if (bp_get(&b, info, MR "IsAlwaysLive", &o)) {
		size_t at = bp_at(&b, o);
		if (at) np.live = b.d[at] == 0x09; // (bplist's true)
	}
	double v, rate = -1, el = -1, ts = 0;
	if (bp_get(&b, info, MR "Duration", &o) && bp_num(&b, o, &v) && v > 0 && v < 86400) np.duration = v;
	if (bp_get(&b, info, MR "PlaybackRate", &o) && bp_num(&b, o, &v)) rate = v;
	if (bp_get(&b, info, MR "ElapsedTime", &o) && bp_num(&b, o, &v) && v >= 0 && v < 86400) el = v;
	if (bp_get(&b, info, MR "Timestamp", &o)) bp_num(&b, o, &ts);
	if (rate >= 0) set_playing(rate > 0);
	if (el >= 0) {
		// as of the sender's timestamp (seconds since 2001), if both clocks agree to within a minute
		struct timespec now;
		clock_gettime(CLOCK_REALTIME, &now);
		double since = now.tv_sec + now.tv_nsec / 1e9 - 978307200.0 - ts;
		if (np_log) fprintf(stderr, "sprite: now playing: elapsed %.3f at %.3f s ago, rate %.3f\n", el, ts > 0 ? since : -1, rate);
		if (ts > 0 && since > 0 && since < 60 && np.playing) el += since;
		progress_at(el, 0);
	} else if (rate > 0 && ts > 0 && np.playing && lv_tick_elaps(np.at) < 3000) {
		// playing again, from where it stopped (an iPad says when, but not where): from when it says, rather than when the word came
		struct timespec now;
		clock_gettime(CLOCK_REALTIME, &now);
		double since = now.tv_sec + now.tv_nsec / 1e9 - 978307200.0 - ts;
		if (since > 0 && since < 5) {
			np.at = lv_tick_get() - (uint32_t)(since * 1000);
			if (np_log) fprintf(stderr, "sprite: now playing: started %.3f s ago\n", since);
		}
	}
	const uint8_t *art;
	size_t an;
	if (bp_get(&b, info, MR "ArtworkData", &o) && bp_data(&b, o, &art, &an)) set_art(art, an);
	return rate > 0;
}

/* ---- shairport-sync's items ---- */

// The sender's name and the stream's description come once, as it connects (to shairport-sync, which a restart of Sprite doesn't end), so they're kept where Sprite finds them again: its runtime folder, gone at the next boot. A line each.
static bool sender_path(char *p, size_t n) {
	const char *d = getenv("XDG_RUNTIME_DIR");
	if (!d || !d[0]) return false; // (nowhere of Sprite's own: not kept)
	snprintf(p, n, "%s/sprite-nowplaying-sender", d);
	return true;
}

static void sender_keep(void) {
	char p[256];
	if (!sender_path(p, sizeof p)) return;
	if (!np.sender[0] && !np.in_fmt[0]) { unlink(p); return; }
	FILE *f = fopen(p, "w");
	if (f) { fprintf(f, "%s\n%s\n%s\n", np.sender, np.in_fmt, np.out_fmt); fclose(f); }
}

static void sender_load(void) {
	char p[256], line[3][160];
	if (!sender_path(p, sizeof p)) return;
	FILE *f = fopen(p, "r");
	if (!f) return;
	for (int i = 0; i < 3; i++) {
		if (!fgets(line[i], sizeof line[i], f)) line[i][0] = 0;
		line[i][strcspn(line[i], "\n")] = 0;
	}
	fclose(f);
	set_str(np.sender, sizeof np.sender, (const uint8_t *)line[0], strlen(line[0]));
	set_str(np.in_fmt, sizeof np.in_fmt, (const uint8_t *)line[1], strlen(line[1]));
	set_str(np.out_fmt, sizeof np.out_fmt, (const uint8_t *)line[2], strlen(line[2]));
}

// The session too, as it changes (its details and where it's got to, and the artwork as it came), so a Sprite started again part way through one (an update, say) picks it up from shairport-sync's next heartbeat, rather than showing nothing till the next track. Gone as the session ends.
static bool keep_path(char *p, size_t n, const char *what) {
	const char *d = getenv("XDG_RUNTIME_DIR");
	if (!d || !d[0]) return false;
	snprintf(p, n, "%s/sprite-nowplaying-%s", d, what);
	return true;
}

static void session_keep(void) {
	char p[256];
	// (an app's isn't kept: apps stop as Sprite does)
	if (!np.active || np.app[0] || !keep_path(p, sizeof p, "session")) return;
	FILE *f = fopen(p, "w");
	if (!f) return;
	struct timespec now;
	clock_gettime(CLOCK_BOOTTIME, &now); // (since the OpenFrame started: the wall clock moves when NTP sets it)
	fprintf(f, "%s\n%s\n%s\n%s\n%s\n%.3f %d %d %.3f %lld\n", np.title, np.artist, np.album, np.playlist, np.item,
		np.duration, np.live, np.playing, elapsed_now(), (long long)now.tv_sec);
	fclose(f);
}

// (NULL: there's none now)
static void art_keep(const uint8_t *d, size_t n) {
	char p[256];
	if (!keep_path(p, sizeof p, "art")) return;
	if (!d) { unlink(p); return; }
	FILE *f = fopen(p, "wb");
	if (!f) return;
	if (fwrite(d, 1, n, f) != n) { fclose(f); unlink(p); return; }
	fclose(f);
}

static void session_forget(void) {
	char p[256];
	if (keep_path(p, sizeof p, "session")) unlink(p);
	art_keep(NULL, 0);
}

// Picks up a session that was going as Sprite started (from what's kept, if anything is): playing, as a heartbeat only comes while it is
static void session_resume(void) {
	char p[256], line[6][sizeof np.title + 2]; // (a full field, its newline and NUL: one shorter and it splits, shifting every line after it)
	int got = 0;
	FILE *f = keep_path(p, sizeof p, "session") ? fopen(p, "r") : NULL;
	if (f) {
		for (got = 0; got < 6 && fgets(line[got], sizeof line[got], f); got++) line[got][strcspn(line[got], "\n")] = 0;
		fclose(f);
	}
	double dur = 0, el = 0;
	int live = 0, was_playing = 0;
	long long then = 0;
	struct timespec now;
	clock_gettime(CLOCK_BOOTTIME, &now);
	// what was kept, if it's from this session: written at the last heartbeat (every few seconds while playing), so a minute old at most for a restart part way through, and older if it's from one that ended while Sprite was down
	bool kept = got == 6 && sscanf(line[5], "%lf %d %d %lf %lld", &dur, &live, &was_playing, &el, &then) == 5 &&
		now.tv_sec >= then && now.tv_sec - then < 60;
	if (kept) {
		set_str(np.title, sizeof np.title, (const uint8_t *)line[0], strlen(line[0]));
		set_str(np.artist, sizeof np.artist, (const uint8_t *)line[1], strlen(line[1]));
		set_str(np.album, sizeof np.album, (const uint8_t *)line[2], strlen(line[2]));
		set_str(np.playlist, sizeof np.playlist, (const uint8_t *)line[3], strlen(line[3]));
		set_str(np.item, sizeof np.item, (const uint8_t *)line[4], strlen(line[4]));
		np.live = live;
		// on from where it was, by the time since, if it was playing
		if (was_playing) el += (double)(now.tv_sec - then);
		progress_at(el, dur > 0 && dur < 86400 ? dur : 0);
		FILE *a = keep_path(p, sizeof p, "art") ? fopen(p, "rb") : NULL;
		uint8_t *buf = a ? malloc(NP_ITEM_MAX) : NULL;
		if (buf) {
			size_t n = fread(buf, 1, NP_ITEM_MAX, a);
			if (n) set_art(buf, n);
			free(buf);
		}
		if (a) fclose(a);
	}
	if (np_log) fprintf(stderr, "sprite: now playing: a heartbeat with no session: picked up%s\n", kept ? " from what was kept" : ", with nothing kept (or none from this session)");
	np.active = true;
	set_playing(true);
	np_refresh();
	shell_nowplaying_changed();
}

// Tells an app something (sprt stop or anew), at the address it sends from. Before stop, pause: an app from before Sprite said stop (the Radio, till 26.12) knows only pause and play, and, never told to play again, stays paused; one that knows stop pays pause no heed.
static void tell_at(const struct sockaddr_in *to, const char *what) {
	uint8_t m[8];
	if (!strcmp(what, "stop")) tell_at(to, "paus");
	memcpy(m, "sprt", 4);
	memcpy(m + 4, what, 4);
	if (np_log) fprintf(stderr, "sprite: now playing: telling an app %.4s\n", what);
	sendto(np_fd, m, sizeof m, MSG_DONTWAIT, (const struct sockaddr *)to, sizeof *to);
}

// ... the app that's playing something
static void tell_app(const char *what) { tell_at(&np_src.addr, what); }

// The app that last played, told to stop: something newer's playing. What it still sends is left aside, till it starts again itself
static void app_stop(const char *why) {
	if (!np_src.set || np_src.gone) return;
	if (np_log) fprintf(stderr, "sprite: now playing: %s told to stop: %s\n", np_src.id, why);
	tell_app("stop");
	np_old_add(&np_src.addr);
	np_src.set = false;
}

static void airplay_dropped(char *reply, void *ctx) {
	(void)ctx;
	const char *st = helper_reply_status(reply);
	if (strcmp(st, "ok")) fprintf(stderr, "sprite: now playing: AirPlay's session couldn't be ended: %s\n", st);
}

// AirPlay's session ended, something newer playing: Shairport Sync started again, by the helper (its sender sees the speaker go, and stops). Only while AirPlay's session is going.
// What it still sends meanwhile (it plays on for a moment, till the helper's stopped it) is left aside, a new session's start included, for AIRPLAY_GONE_MS: after that, a start is a new one
#define AIRPLAY_SERVICE "shairport-sync"
#define AIRPLAY_GONE_MS 3000
static bool airplay_gone;
static uint32_t airplay_gone_at;
static void airplay_drop_now(const char *why) {
	if (airplay_gone && lv_tick_elaps(airplay_gone_at) < AIRPLAY_GONE_MS) return; // (asked already)
	if (np_log) fprintf(stderr, "sprite: now playing: AirPlay's session ended: %s\n", why);
	airplay_gone = true;
	airplay_gone_at = lv_tick_get();
	helper_request("service-restart " AIRPLAY_SERVICE "\n", airplay_dropped, NULL);
}
static void airplay_drop(const char *why) {
	if (np.active && !np.app[0]) airplay_drop_now(why);
}

static bool np_ringing; // an alarm's ringing, stopping what plays: nothing starts playing under it

// A service's heartbeat (sprt beat, its id): its session kept going, or, one we don't know (Sprite started again since, or the session ended for want of a word), asked to say it all again.
// One we don't know while another session's going is playing too (Sprite started again as it played on, and something else began first meanwhile): one of them stops. The service, unless what's showing started by itself (Radio's station as it opened with Sprite): the service was there first, so that one stops, and the service says it all again (its srce takes over).
// (One told to stop has stopped beating: what's still on its way from it was dropped already.)
static void app_beat(bool from) {
	if (from && np.app[0] && !strcmp(np.app, np_src.id)) {
		np.heartbeat = true;
		np.heard = lv_tick_get();
		return;
	}
	if (!np_from || np_old_find(np_from) >= 0) return;
	if (np.active && !(np.app[0] && np_src.set && np_src.by_itself)) {
		if (np_log) fprintf(stderr, "sprite: now playing: a heartbeat from an app we don't know, as another plays: told to stop\n");
		tell_at(np_from, "stop");
		np_old_add(np_from);
		return;
	}
	if (np.active) {
		app_stop("a service that was playing first");
		clear_all();
	}
	if (np_log) fprintf(stderr, "sprite: now playing: a heartbeat from an app we don't know: asked to say it again\n");
	tell_at(np_from, "anew");
}

// An app's own items: which it is (its session starts), where it's playing from, and live
static void app_item(uint32_t code, const uint8_t *d, size_t n) {
	if (code == code4("srce") || code == code4("asrc")) {
		char id[64];
		set_str(id, sizeof id, d, n);
		struct sprite_app *a = NULL;
		for (int i = 0; i < apps_count() && !a; i++) {
			struct sprite_app *x = apps_get(i);
			if (!x->builtin && !x->hidden && !x->gone && !strcmp(x->id, id)) a = x;
		}
		if (!a || !np_from) return; // (only an app that's installed: its name is what shows. And said in one datagram, so it's known where it's from)
		// where it's told things from now on (its items are known by that address)
		bool same = np_src.set && same_addr(&np_src.addr, np_from), by_itself = code == code4("asrc");
		// nothing starts under an alarm, and nothing started by itself (nobody's finger on it) takes over from what's playing: told to stop at once
		if (!same && (np_ringing || (by_itself && np.active))) {
			if (np_log) fprintf(stderr, "sprite: now playing: %s told to stop as it starts: %s\n", a->id, np_ringing ? "an alarm's ringing" : "it started by itself, and something's playing");
			tell_at(np_from, "stop");
			np_old_add(np_from);
			return;
		}
		// the newest wins: another app that had it is told to stop, and AirPlay's session ends
		if (!same) app_stop(a->id);
		airplay_drop(a->id);
		np_old_remove(np_from); // (started again itself: heard again)
		np_src.addr = *np_from;
		np_src.set = true;
		np_src.by_itself = by_itself && (!same || np_src.by_itself); // (a finger on it since, a srce from it: no longer by itself)
		np_src.gone = false;
		snprintf(np_src.id, sizeof np_src.id, "%s", a->id);
		if (np.active) clear_all(); // (whatever was shown goes)
		snprintf(np.app, sizeof np.app, "%s", a->id);
		snprintf(np.app_name, sizeof np.app_name, "%s", a->name);
		np.app_glyph = !strcmp(a->icon, "boom-box") ? UI_ICON_BOOM_BOX : !strncmp(a->icon, "radio", 5) ? UI_ICON_RADIO : !strcmp(a->icon, "list-music") ? UI_ICON_LIST_MUSIC : "";
		np.active = true;
		set_playing(true);
		np.heartbeat = true; // (an app beats every few seconds while it plays: gone quiet for 30 s, its session's over)
	} else if (!np.app[0]) {
		return; // (the rest only as part of an app's session)
	} else if (code == code4("name")) {
		set_str(np.station, sizeof np.station, d, n);
	} else if (code == code4("live")) {
		np.live = true;
	} else if (code == code4("time") && n < 64) {
		// how far in, and how long (a service's, for a track it doesn't hear itself): a duration of 0 for none
		char t[64];
		double el, dur;
		memcpy(t, d, n);
		t[n] = 0;
		if (sscanf(t, "%lf %lf", &el, &dur) != 2 || !isfinite(el) || !isfinite(dur)) return;
		np.duration = dur > 0 && dur < 86400 ? dur : 0;
		progress_at(el, np.duration);
	} else if (code == code4("show")) {
		// only from the app that's showing, or opening to the front (from its tile, or at startup): not one playing behind Settings, reopened there for a change of sound output
		struct sprite_app *f = sprite_foreground(), *h = sprite_held_for(), *a = NULL;
		for (int i = 0; i < apps_count() && !a; i++) if (!strcmp(apps_get(i)->id, np.app)) a = apps_get(i);
		bool opening = a && (a->pending || a->pid > 0) && !a->view && !a->reopen_behind;
		if (a && (a == f || a == h || opening)) shell_nowplaying_show(); // (as the bar's note does)
		return;
	} else {
		return;
	}
	np_refresh();
	shell_nowplaying_changed();
}

static void item(uint32_t type, uint32_t code, const uint8_t *d, size_t n) {
	bool starts = false; // it says something's playing: a session starts, if one hasn't
	np.heard = lv_tick_get();
	if (type == code4("sprt")) { app_item(code, d, n); return; }
	if (type == code4("ssnc") && code == code4("phbt")) {
		np.heartbeat = true;
		if (!np.active) session_resume(); // (Sprite started part way through)
		else session_keep(); // (kept as of now: a restart part way through a long track picks it up from here)
		return;
	}
	if (np_log) fprintf(stderr, "sprite: now playing: %.4s %.4s, %zu bytes\n", (const char *)&(uint32_t){ __builtin_bswap32(type) }, (const char *)&(uint32_t){ __builtin_bswap32(code) }, n);
	if (type == code4("core")) {
		if (code == code4("minm")) set_str(np.title, sizeof np.title, d, n);
		else if (code == code4("asar")) set_str(np.artist, sizeof np.artist, d, n);
		else if (code == code4("asal")) set_str(np.album, sizeof np.album, d, n);
		else return;
	} else if (type == code4("ssnc")) {
		if (code == code4("abeg") || code == code4("pbeg")) {
			set_playing(true);
			starts = true;
		} else if (code == code4("aend")) {
			clear_all(); // (the session's over: nothing's shown till the next)
			np_refresh();
			shell_nowplaying_changed();
			return;
		} else if (code == code4("pend") || code == code4("paus") || code == code4("pfls")) {
			set_playing(false);
		} else if (code == code4("pres") || code == code4("prsm")) {
			set_playing(true);
		} else if (code == code4("disc")) {
			np.sender[0] = np.in_fmt[0] = np.out_fmt[0] = 0; // (its name and the stream's description came as it connected, not with each session: kept till it goes)
			sender_keep();
			return;
		} else if (code == code4("sdsc") || code == code4("odsc")) {
			if (code == code4("sdsc")) set_str(np.in_fmt, sizeof np.in_fmt, d, n);
			else set_str(np.out_fmt, sizeof np.out_fmt, d, n);
			sender_keep();
			return; // (Settings, Audio, shows it, as it looks each second)
		} else if (code == code4("snam")) {
			set_str(np.sender, sizeof np.sender, d, n);
			sender_keep();
		} else if (code == code4("PICT")) {
			if (n) set_art(d, n);
			else drop_art(); // (none, for this track)
		} else if (code == code4("prgr") && n < 64) {
			// RTP frames, at 44.1 kHz: start/now/end (AirPlay 1's progress; AirPlay 2's comes in its messages)
			char s[64];
			memcpy(s, d, n);
			s[n] = 0;
			unsigned long a, c, e;
			if (sscanf(s, "%lu/%lu/%lu", &a, &c, &e) == 3 && e > a) {
				int32_t at = (int32_t)(uint32_t)(c - a); // (a moment before the start, as a track begins: nothing gone yet)
				progress_at(at < 0 ? 0 : at / 44100.0, (double)(uint32_t)(e - a) / 44100);
			}
			starts = true; // (it comes as playing starts: AirPlay 1's session, when Sprite started part way through)
		} else if (code == code4("copl")) {
			if (np_log && getenv("XDG_RUNTIME_DIR")) { // (each kept, to read)
				static int k;
				char path[256];
				snprintf(path, sizeof path, "%s/np-copl-%03d.bin", getenv("XDG_RUNTIME_DIR"), k++ % 200);
				FILE *f = fopen(path, "wb");
				if (f) { fwrite(d, 1, n, f); fclose(f); }
			}
			starts = now_playing_plist(d, n);
		} else {
			return;
		}
	} else {
		return;
	}
	// a stream starting, or an iPhone saying it's playing (Sprite may have started part way through a session), starts one; anything else only changes the one that's going
	if (starts) np.active = true;
	if (!np.active) return;
	np_refresh();
	shell_nowplaying_changed();
	session_keep();
}

// An item, from an app (from) or not (AirPlay): the hand-over between them, then the item
static void deliver(uint32_t type, uint32_t code, const uint8_t *d, size_t n, bool from) {
	if (type == code4("sprt") && code == code4("beat")) { app_beat(from); return; }
	bool srce = type == code4("sprt") && (code == code4("srce") || code == code4("asrc"));
	if (type == code4("sprt") && !from && !srce) return; // (an app's items only from where its srce came from)
	// an app's items count only in its own session, which its srce starts (else a heartbeat would pick up AirPlay's, kept)
	if (from && !srce && !np.app[0]) return;
	bool begins = type == code4("ssnc") && (code == code4("abeg") || code == code4("pbeg"));
	if (!from && !srce) {
		// AirPlay's, as its session's being ended (by something newer, or an alarm): left aside, so it doesn't start again. A new session, after a moment, is a new one
		if (airplay_gone) {
			if (!begins || lv_tick_elaps(airplay_gone_at) < AIRPLAY_GONE_MS) return;
			airplay_gone = false;
		}
		// AirPlay starting under an alarm: ended too
		if (np_ringing) {
			if (begins) airplay_drop_now("an alarm's ringing");
			return;
		}
	}
	if (!from && np.app[0] && !srce) {
		if (begins) {
			// AirPlay starts while an app plays: the newest wins, so the app's told to stop, and what it showed goes
			app_stop("AirPlay");
			clear_all();
		} else if (!(type == code4("ssnc") && (code == code4("snam") || code == code4("disc") || code == code4("sdsc") || code == code4("odsc")))) {
			return; // (AirPlay's, ending as an app took over: not shown over it. Who's connected, and how, still kept)
		}
	}
	item(type, code, d, n);
}

static int np_readable(int fd, uint32_t mask, void *data) {
	static uint8_t pkt[65536];
	// (a few at a time: the event loop comes back while there's more, and the screen's drawn between)
	for (int i = 0; i < 64; i++) {
		struct sockaddr_in sa;
		socklen_t sl = sizeof sa;
		ssize_t r = recvfrom(fd, pkt, sizeof pkt, MSG_DONTWAIT, (struct sockaddr *)&sa, &sl);
		if (r < 0) break;
		if (r < 8) continue;
		uint32_t type = be32(pkt), code = be32(pkt + 4);
		bool there = sl == sizeof sa && sa.sin_port == np_src.addr.sin_port && sa.sin_addr.s_addr == np_src.addr.sin_addr.s_addr;
		bool from = np_src.set && there;
		// from an app that's gone (a crash, its last items behind it): not AirPlay's, so dropped. Unless it's an app starting again from there
		if (np_src.gone && there && !(type == code4("sprt") && (code == code4("srce") || code == code4("asrc")))) continue;
		// from an app told to stop as another took over (its end, its last picture): left aside, not taken as AirPlay's. Unless it's starting again
		if (sl == sizeof sa && np_old_find(&sa) >= 0 && !(type == code4("sprt") && (code == code4("srce") || code == code4("asrc")))) continue;
		if (type == code4("ssnc") && code == code4("chnk")) {
			if (r < 24) continue;
			uint32_t ix = be32(pkt + 8), count = be32(pkt + 12), ct = be32(pkt + 16), cc = be32(pkt + 20);
			size_t len = r - 24;
			if (ix == 0) { chunk_len = 0; chunk_count = count; chunk_type = ct; chunk_code = cc; chunk_next = 0; chunk_ok = true; }
			// a chunk out of turn (one lost): the item's dropped
			if (!chunk_ok || ix != chunk_next || ix >= count || count != chunk_count || ct != chunk_type || cc != chunk_code || chunk_len + len > NP_ITEM_MAX) {
				chunk_ok = false;
				continue;
			}
			if (!chunk_buf && !(chunk_buf = malloc(NP_ITEM_MAX))) continue;
			memcpy(chunk_buf + chunk_len, pkt + 24, len);
			chunk_len += len;
			if (++chunk_next == chunk_count) {
				chunk_ok = false;
				np_from = NULL;
				deliver(chunk_type, chunk_code, chunk_buf, chunk_len, from);
			}
			continue;
		}
		np_from = sl == sizeof sa && sa.sin_family == AF_INET ? &sa : NULL;
		deliver(type, code, pkt + 8, r - 8, from);
		np_from = NULL;
	}
	return 0;
}

/* ---- the screen ---- */

static lv_obj_t *scr, *art_box, *art_img, *art_none, *src_row, *l_glyph, *l_from, *col, *l_title, *l_artist, *l_album, *l_station, *bar, *l_el, *l_left, *l_paused;
static lv_timer_t *tick;

static void fmt_time(char *o, size_t n, double s) {
	int t = (int)s;
	if (t >= 3600) snprintf(o, n, "%d:%02d:%02d", t / 3600, t / 60 % 60, t % 60);
	else snprintf(o, n, "%d:%02d", t / 60, t % 60);
}

static void set_label(lv_obj_t *l, const char *s) {
	if (strcmp(lv_label_get_text(l), s)) lv_label_set_text(l, s);
	if (s[0]) lv_obj_remove_flag(l, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(l, LV_OBJ_FLAG_HIDDEN);
}

static void np_progress(void) {
	bool known = np.duration > 0 && !np.live;
	double e = elapsed_now();
	char a[16] = "", b[20] = "";
	if (known) {
		fmt_time(a, sizeof a, e);
		b[0] = '-';
		fmt_time(b + 1, sizeof b - 1, np.duration - e);
		lv_bar_set_value(bar, (int)(e * 1000 / np.duration), LV_ANIM_OFF);
	}
	if (known) lv_obj_remove_flag(bar, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(bar, LV_OBJ_FLAG_HIDDEN);
	if (np.live) snprintf(a, sizeof a, "%s", STR_NOWPLAYING_LIVE);
	set_label(l_el, a);
	set_label(l_left, b);
	if (np.playing || lv_tick_elaps(np.stopped) < NP_PAUSED_MS) lv_obj_add_flag(l_paused, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_remove_flag(l_paused, LV_OBJ_FLAG_HIDDEN);
}

// Each second as the time shown turns over (a timer of a fixed second, started whenever, showed
// it up to a second late), so the next one is set from where it's got to; stopped, as Paused is due
static void np_tick(lv_timer_t *t) {
	np_progress();
	double e = elapsed_now();
	bool ended = np.duration > 0 && e >= np.duration; // (held at the end till the next track's details: nothing turns over)
	uint32_t ms = np.playing && !ended ? (uint32_t)((1.0 - (e - floor(e))) * 1000) + 15 :
		np.playing ? 1000 :
		lv_tick_elaps(np.stopped) < NP_PAUSED_MS ? NP_PAUSED_MS - lv_tick_elaps(np.stopped) + 15 : 1000; // (stopped: Paused, as soon as it's due)
	lv_timer_set_period(t, ms < 50 ? 50 : ms);
}

// The title, artist, album and station, in full: the largest sizes they all fit at, together, in the column beside the artwork.
// Smaller sizes in turn, none under 14 px; only should even the smallest not fit is anything cut short (ending in ...), by as few lines as will do
static const lv_font_t *const np_sizes[][3] = { // title, artist, album and station
	{ &sprite_text_32, &sprite_text_24, &sprite_text_20 },
	{ &sprite_text_24, &sprite_text_20, &sprite_text_20 },
	{ &sprite_text_20, &sprite_text_20, &sprite_text_14 },
	{ &sprite_text_20, &sprite_text_14, &sprite_text_14 },
};
#define NP_SIZES (int)(sizeof np_sizes / sizeof np_sizes[0])
#define NP_ROW_GAP 10

// (measured from the text itself: a label cut short holds what it shows, ending in ...)
static int32_t text_h(const char *t, const lv_font_t *f) {
	lv_point_t p;
	lv_text_get_size(&p, t, f, 0, 2, NP_TEXT_W, LV_TEXT_FLAG_NONE);
	return p.y;
}

static void np_fit(const char *const ts[4]) {
	lv_obj_t *ls[4] = { l_title, l_artist, l_album, l_station };
	lv_obj_update_layout(col);
	int32_t room = lv_obj_get_content_height(col);
	int k = 0;
	for (; k < NP_SIZES; k++) {
		int32_t h = 0;
		int shown = 0;
		for (int i = 0; i < 4; i++) {
			if (!ts[i][0]) continue;
			h += text_h(ts[i], np_sizes[k][i < 2 ? i : 2]);
			shown++;
		}
		if (shown) h += NP_ROW_GAP * (shown - 1);
		if (h <= room) break;
	}
	bool cut = k == NP_SIZES; // (too long even at the smallest: lines taken off, as few as will do, ending in ...)
	if (cut) k = NP_SIZES - 1;
	int lines[4] = { 0 }, total = 0, shown = 0;
	const lv_font_t *fs[4];
	for (int i = 0; i < 4; i++) {
		fs[i] = np_sizes[k][i < 2 ? i : 2];
		if (lv_obj_get_style_text_font(ls[i], 0) != fs[i]) lv_obj_set_style_text_font(ls[i], fs[i], 0);
		if (!ts[i][0]) continue;
		int32_t lh = lv_font_get_line_height(fs[i]) + 2;
		lines[i] = (text_h(ts[i], fs[i]) + 2 + lh - 1) / lh;
		total += lines[i] * lh - 2;
		shown++;
	}
	if (shown) total += NP_ROW_GAP * (shown - 1);
	// a line at a time, from whichever has most to spare (the station first, then the album and artist, and the title last, keeping two)
	while (cut && total > room) {
		int pick = -1;
		for (int i = 3; i >= 0; i--) {
			int spare = lines[i] - (i == 0 ? 2 : 1);
			if (spare > 0 && (pick < 0 || spare > lines[pick] - (pick == 0 ? 2 : 1))) pick = i;
		}
		if (pick < 0) break;
		lines[pick]--;
		total -= lv_font_get_line_height(fs[pick]) + 2;
	}
	for (int i = 0; i < 4; i++)
		lv_obj_set_style_max_height(ls[i], cut && lines[i] ? lines[i] * (lv_font_get_line_height(fs[i]) + 2) - 2 : LV_COORD_MAX, 0);
}

static void np_fill(void) {
	// where it's from, by its glyph and a name: AirPlay's, with the sender's name (or AirPlay's, unknown); an app's (a radio's glyph, or none), its name
	// its station, or AirPlay's playlist, is a line of its own under the album (an app's, unless it's the title already, or the same as a line above)
	const char *who = np.app[0] ? np.app_name : np.sender[0] ? np.sender : STR_NOWPLAYING_AIRPLAY;
	const char *title = np.title[0] ? np.title : np.app[0] ? (np.station[0] ? np.station : np.app_name) : STR_NOWPLAYING_AIRPLAY;
	const char *more = np.app[0] ? (np.title[0] ? np.station : "") : np.playlist;
	if (!strcmp(more, title) || !strcmp(more, np.artist) || !strcmp(more, np.album)) more = "";
	set_label(l_from, who);
	set_label(l_glyph, np.app[0] ? np.app_glyph : UI_ICON_AIRPLAY);
	set_label(l_title, title);
	set_label(l_artist, np.artist);
	set_label(l_album, np.album);
	set_label(l_station, more);
	const char *ts[4] = { title, np.artist, np.album, more };
	np_fit(ts);
	if (np.art) {
		if (lv_image_get_src(art_img) != np.art) lv_image_set_src(art_img, np.art);
		lv_obj_remove_flag(art_img, LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(art_none, LV_OBJ_FLAG_HIDDEN);
	} else {
		lv_image_set_src(art_img, NULL);
		lv_obj_add_flag(art_img, LV_OBJ_FLAG_HIDDEN);
		lv_obj_remove_flag(art_none, LV_OBJ_FLAG_HIDDEN);
	}
	art_unused();
	uint32_t tint = np.art ? np.tint : C_NP_BG;
	lv_obj_set_style_bg_color(scr, lv_color_hex(tint), 0);
	np_progress();
}

static lv_obj_t *text(lv_obj_t *parent, const lv_font_t *f, uint32_t color, int lines) {
	lv_obj_t *l = lv_label_create(parent);
	lv_obj_set_width(l, NP_TEXT_W);
	lv_obj_set_style_text_font(l, f, 0);
	lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
	lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
	lv_obj_set_height(l, lv_font_get_line_height(f) * lines + 2 * (lines - 1));
	lv_obj_set_style_text_line_space(l, 2, 0);
	lv_label_set_text(l, "");
	return l;
}

static void np_build(void) {
	scr = lv_obj_create(lv_layer_sys());
	lv_obj_remove_style_all(scr);
	lv_obj_set_size(scr, SPRITE_W, SPRITE_H);
	lv_obj_set_style_bg_color(scr, lv_color_hex(C_NP_BG), 0);
	lv_obj_set_style_bg_grad_color(scr, lv_color_hex(C_NP_BG), 0);
	lv_obj_set_style_bg_grad_dir(scr, LV_GRAD_DIR_VER, 0);
	lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
	lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

	// the artwork, its corners rounded, or a card with a note on it
	art_box = lv_obj_create(scr);
	lv_obj_remove_style_all(art_box);
	lv_obj_set_size(art_box, NP_ART, NP_ART);
	lv_obj_set_pos(art_box, NP_LEFT, NP_MARGIN);
	lv_obj_set_style_radius(art_box, 14, 0);
	lv_obj_set_style_clip_corner(art_box, true, 0);
	lv_obj_set_style_bg_color(art_box, lv_color_hex(C_NP_CARD), 0);
	lv_obj_set_style_bg_opa(art_box, LV_OPA_COVER, 0);
	lv_obj_remove_flag(art_box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	art_img = lv_image_create(art_box);
	lv_obj_set_pos(art_img, 0, 0);
	art_none = lv_label_create(art_box);
	lv_label_set_text(art_none, LV_SYMBOL_AUDIO);
	lv_obj_set_style_text_font(art_none, &lv_font_montserrat_40, 0);
	lv_obj_set_style_text_color(art_none, lv_color_hex(C_NP_DIM), 0);
	lv_obj_center(art_none);

	// Beside it, a little in from its top and foot: the title, artist, album and station (or playlist), from the top;
	// and from the foot up, the times (gone, and left), the bar, and where it's coming from
	int x = NP_LEFT + NP_ART + NP_GAP, foot = NP_MARGIN + NP_ART - NP_INSET;
	int times_y = foot - lv_font_get_line_height(&sprite_text_20), bar_y = times_y - 14, src_y = bar_y - 14 - 20;
	col = lv_obj_create(scr);
	lv_obj_remove_style_all(col);
	lv_obj_set_size(col, NP_TEXT_W, src_y - 16 - (NP_MARGIN + NP_INSET));
	lv_obj_set_pos(col, x, NP_MARGIN + NP_INSET);
	lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(col, NP_ROW_GAP, 0);
	lv_obj_remove_flag(col, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	// each only as tall as it is, at the sizes np_fit chooses
	l_title = text(col, &sprite_text_32, C_NP_TEXT, 1);
	l_artist = text(col, &sprite_text_24, C_NP_TEXT, 1);
	l_album = text(col, &sprite_text_20, C_NP_DIM, 1);
	l_station = text(col, &sprite_text_20, C_NP_DIM, 1);
	lv_obj_t *ls[] = { l_title, l_artist, l_album, l_station };
	for (int i = 0; i < 4; i++) lv_obj_set_height(ls[i], LV_SIZE_CONTENT);

	src_row = lv_obj_create(scr);
	lv_obj_remove_style_all(src_row);
	lv_obj_set_size(src_row, NP_TEXT_W, 20);
	lv_obj_set_pos(src_row, x, src_y);
	lv_obj_set_flex_flow(src_row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(src_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(src_row, 7, 0);
	lv_obj_remove_flag(src_row, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	l_glyph = lv_label_create(src_row);
	lv_label_set_text(l_glyph, UI_ICON_AIRPLAY);
	lv_obj_set_style_text_font(l_glyph, &sprite_ui_16, 0);
	lv_obj_set_style_text_color(l_glyph, lv_color_hex(C_NP_DIM), 0);
	l_from = lv_label_create(src_row);
	lv_obj_set_style_text_font(l_from, &sprite_text_14, 0);
	lv_obj_set_style_text_color(l_from, lv_color_hex(C_NP_DIM), 0);
	lv_label_set_long_mode(l_from, LV_LABEL_LONG_DOT);
	lv_obj_set_width(l_from, NP_TEXT_W - 24);
	lv_obj_set_height(l_from, lv_font_get_line_height(&sprite_text_14)); // (one line, ending in ...: without a height of its own it wraps, and the row cuts the second line in half, as a long station name from Lyrion did)
	lv_label_set_text(l_from, "");

	bar = lv_bar_create(scr);
	lv_obj_set_size(bar, NP_TEXT_W, 6);
	lv_obj_set_pos(bar, x, bar_y);
	lv_bar_set_range(bar, 0, 1000);
	lv_obj_set_style_bg_color(bar, lv_color_hex(C_NP_TRACK), LV_PART_MAIN);
	lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
	lv_obj_set_style_bg_color(bar, lv_color_hex(C_NP_TEXT), LV_PART_INDICATOR);
	lv_obj_set_style_radius(bar, 3, LV_PART_MAIN);
	lv_obj_set_style_radius(bar, 3, LV_PART_INDICATOR);
	l_el = lv_label_create(scr);
	lv_obj_set_style_text_font(l_el, &sprite_text_20, 0);
	lv_obj_set_style_text_color(l_el, lv_color_hex(C_NP_DIM), 0);
	lv_obj_set_pos(l_el, x, times_y);
	l_left = lv_label_create(scr);
	lv_obj_set_style_text_font(l_left, &sprite_text_20, 0);
	lv_obj_set_style_text_color(l_left, lv_color_hex(C_NP_DIM), 0);
	lv_obj_set_width(l_left, NP_TEXT_W);
	lv_obj_set_style_text_align(l_left, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_set_pos(l_left, x, times_y);
	// while it's paused, a pause sign between the times: two solid bars, their corners rounded (Lucide's is an outline)
	l_paused = lv_obj_create(scr);
	lv_obj_remove_style_all(l_paused);
	lv_obj_set_size(l_paused, 18, 20);
	lv_obj_set_pos(l_paused, x + (NP_TEXT_W - 18) / 2, times_y + (lv_font_get_line_height(&sprite_text_20) - 20) / 2);
	lv_obj_remove_flag(l_paused, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	for (int i = 0; i < 2; i++) {
		lv_obj_t *b = lv_obj_create(l_paused);
		lv_obj_remove_style_all(b);
		lv_obj_set_size(b, 6, 20);
		lv_obj_set_pos(b, i * 12, 0);
		lv_obj_set_style_radius(b, 2, 0);
		lv_obj_set_style_bg_color(b, lv_color_hex(C_NP_TEXT), 0);
		lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
	}
	lv_obj_add_flag(l_paused, LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_flag(scr, LV_OBJ_FLAG_HIDDEN);
}

// It fades in over what's under it (the screensaver's flip clock, the home screen, Settings,
// an app), and out again, rather than cutting; at once only with the screen off, where nobody
// would see it. Over an app, the shell keeps covering it till it's faded out.
#define NP_FADE_MS 300
static bool np_vis;        // showing, or fading in (what the rest goes by)
static bool cover_release; // the shell's cover to be let go once it's faded out

static bool shown(void) { return np_vis; }

static void fade_cb(void *o, int32_t v) { lv_obj_set_style_opa(o, (lv_opa_t)v, 0); }

static void faded_out(void) {
	lv_obj_add_flag(scr, LV_OBJ_FLAG_HIDDEN);
	art_unused();
	shell_nowplaying_shown(false);
	if (cover_release) {
		cover_release = false;
		if (!np_vis && !screensaver_active()) sprite_set_covered(false);
	}
}

static void fade_done(lv_anim_t *a) { if (!np_vis) faded_out(); }

static void fade(bool in) {
	lv_anim_delete(scr, fade_cb);
	lv_opa_t from = lv_obj_get_style_opa(scr, 0), to = in ? LV_OPA_COVER : LV_OPA_TRANSP;
	// over an app (not the screensaver), at once: the shell's own page is what would show through, not the app (its windows aren't drawn while the shell covers them). So too over an app opening (Radio at startup, asking for it before its window's up): the home screen would show through, where it's black till the app comes. And with the screen off: there when it lights
	if (((sprite_foreground() || sprite_holding()) && !screensaver_active()) || np_asleep) {
		lv_obj_set_style_opa(scr, to, 0);
		from = to;
	}
	if (from == to) { if (!in) faded_out(); return; }
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, scr);
	lv_anim_set_exec_cb(&a, fade_cb);
	lv_anim_set_values(&a, from, to);
	lv_anim_set_duration(&a, NP_FADE_MS * abs(to - from) / 255);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
	lv_anim_set_completed_cb(&a, fade_done);
	lv_anim_start(&a);
}

// Shown while there's something to show and it's asked for (the screensaver, or the bar's
// note); the screensaver's flip clock under it when that's what it is. Left up with the screen
// off, its clock stopped, so it's there as it was when the screen lights
static void np_refresh(void) {
	if (!scr) return;
	bool want = np.active && (np_saver || np_opened);
	if (!want) {
		if (np_vis) {
			np_vis = false;
			if (tick) lv_timer_delete(tick);
			tick = NULL;
			if (np_asleep) { // (the screen's off: at once)
				lv_anim_delete(scr, fade_cb);
				lv_obj_set_style_opa(scr, LV_OPA_TRANSP, 0);
				faded_out();
			} else {
				fade(false);
			}
		}
		// opened from the bar, and the session's over: back to what was showing (but still the
		// screensaver, if it's that too, for when something plays again), once it's faded
		if (np_opened && !np.active) {
			np_opened = false;
			if (!screensaver_active()) {
				if (lv_obj_has_flag(scr, LV_OBJ_FLAG_HIDDEN)) sprite_set_covered(false);
				else cover_release = true;
			}
		}
		return;
	}
	np_fill();
	if (!np_vis) {
		np_vis = true;
		cover_release = false;
		if (lv_obj_has_flag(scr, LV_OBJ_FLAG_HIDDEN)) lv_obj_set_style_opa(scr, LV_OPA_TRANSP, 0);
		lv_obj_move_foreground(scr);
		lv_obj_remove_flag(scr, LV_OBJ_FLAG_HIDDEN);
		tick = lv_timer_create(np_tick, 1000, NULL);
		if (np_asleep) lv_timer_pause(tick); // (put up with the screen off: its clock goes from the wake)
		shell_nowplaying_shown(true);
		fade(true);
	}
	// (the time's turning over from where it is now)
	np_tick(tick);
	lv_timer_reset(tick);
	sprite_request_frame();
}

// A session whose end never came (shairport-sync stopped, from Services, or by an update, or
// failed): over once nothing's come for a while. Playing, with its heartbeat, 30 s; stopped, a
// minute (it says the session's over 10 s after it stops). Playing without a heartbeat (an older
// Shairport Sync), it's left: a minute without a word is usual then.
static void np_watch(lv_timer_t *t) {
	if (!np.active) return;
	uint32_t quiet = lv_tick_elaps(np.heard);
	if (np.playing ? !(np.heartbeat && quiet > 30000) : quiet <= 60000) return;
	if (np_log) fprintf(stderr, "sprite: now playing: nothing for %u s: the session's over\n", quiet / 1000);
	clear_all();
	np_refresh();
	shell_nowplaying_changed();
}

/* ---- for the shell ---- */

// What AirPlay's sending and the rate it's played at, for Settings, Audio: "AAC at 48 kHz, converted to 44.1 kHz" (rates in rate(), the shell's way of saying them). mixed: the mixer's rate, which it ends up at whatever shairport-sync passes on (it sends 48 kHz on, and the mixer converts it, now it sets the OpenFrame's volume rather than its own); 0 (direct) for what shairport-sync sends the DAC. False if nothing's playing.
bool nowplaying_format(char *o, size_t n, int mixed, void (*rate)(int, char *, size_t)) {
	char codec[16];
	int in = 0, out = 0;
	if (!np.active || np.app[0] || sscanf(np.in_fmt, "%15[^/]/%d", codec, &in) != 2 || in <= 0) return false;
	if (np.out_fmt[0]) sscanf(np.out_fmt, "%d", &out);
	if (mixed > 0) out = mixed;
	char a[16], b[16];
	rate(in, a, sizeof a);
	const char *name = !strcmp(codec, "ALAC") ? STR_AUDIO_AIRPLAY_ALAC : codec;
	if (out > 0 && out != in) {
		rate(out, b, sizeof b);
		snprintf(o, n, STR_AUDIO_AIRPLAY_CONVERTED, name, a, b);
	} else {
		snprintf(o, n, STR_AUDIO_AIRPLAY, name, a);
	}
	return true;
}

void nowplaying_init(void) {
	np_log = getenv("SPRITE_NP_LOG") && !strcmp(getenv("SPRITE_NP_LOG"), "1");
	sender_load();
	np_build();
	lv_timer_create(np_watch, 5000, NULL);
	np_fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (np_fd < 0) return;
	struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(NP_PORT), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
	int big = 1 << 20;
	setsockopt(np_fd, SOL_SOCKET, SO_RCVBUF, &big, sizeof big); // artwork comes as a burst of chunks
	if (bind(np_fd, (struct sockaddr *)&a, sizeof a) < 0) {
		fprintf(stderr, "sprite: now playing: can't listen on 127.0.0.1:%d\n", NP_PORT);
		close(np_fd);
		np_fd = -1;
		return;
	}
	wl_event_loop_add_fd(sprite_event_loop(), np_fd, WL_EVENT_READABLE, np_readable, NULL);
}

bool nowplaying_active(void) { return np.active; }
bool nowplaying_shown(void) { return shown(); }

void nowplaying_saver(bool on) {
	np_saver = on;
	np_refresh();
}

void nowplaying_asleep(bool asleep) {
	np_asleep = asleep;
	np_refresh();
	if (!tick) return;
	if (asleep) lv_timer_pause(tick);
	else {
		lv_timer_resume(tick);
		np_tick(tick); // (the time put right before the light comes up)
	}
}

// An alarm's ringing (on). Muted (the shell's muted what plays): it plays on, unheard, and nothing's told anything. Or not (it couldn't be muted): whatever plays stops for good, as for anything newer (an app told to stop, AirPlay's session ended), and nothing carries on after it, nor starts while it rings; true if something was playing, so its sound has a moment to go before the alarm's starts. Or it's over (off): things can start again
bool nowplaying_alarm(bool on, bool muted) {
	np_ringing = on && !muted;
	if (!np_ringing || !np.active) return false;
	bool playing = np.playing; // (paused: nothing to wait for, though it's ended all the same)
	if (np.app[0]) app_stop("an alarm");
	else airplay_drop("an alarm");
	clear_all();
	np_refresh();
	shell_nowplaying_changed();
	return playing;
}

// An app's gone (closed, or crashed): its session with it, said or not
void nowplaying_app_gone(const char *id) {
	if (np_src.set && !strcmp(np_src.id, id)) { np_src.set = false; np_src.gone = true; }
	if (!np.app[0] || strcmp(np.app, id)) return;
	if (np_log) fprintf(stderr, "sprite: now playing: %s has gone: its session's over\n", id);
	clear_all();
	np_refresh();
	shell_nowplaying_changed();
}

// Opened from the bar's note: over everything, as the screensaver is, till a touch
void nowplaying_open(void) {
	if (!np.active) return;
	np_opened = true;
	sprite_set_covered(true);
	np_refresh();
}

void nowplaying_close(void) {
	bool was = np_opened, vis = scr && !lv_obj_has_flag(scr, LV_OBJ_FLAG_HIDDEN); // (showing, or still fading out)
	np_opened = np_saver = false;
	np_refresh();
	// fading out: the shell covers what's under it till it's gone, though the screensaver's just let go
	if (vis && !lv_obj_has_flag(scr, LV_OBJ_FLAG_HIDDEN)) {
		sprite_set_covered(true);
		cover_release = true;
	} else if ((was || vis) && !screensaver_active()) {
		sprite_set_covered(false);
	}
}
