// SPDX-License-Identifier: MIT
/*
 * SDRunk: the 2.4 GHz band as a spectrum and a waterfall, from the badge's
 * own radio chip (README.md, WhyOS docs/SDR.md). The ESP32-C6 runs ESP-SDR
 * instead of Wi-Fi while the app listens; sdrd switches it and the socket
 * carries ESP-SDR's protocol (engine.c). What is shown is view.c's; the
 * files store.c's. Screens and keys follow the design canvas "WhyOS SDR
 * app" (2026-11-30).
 */
#include "whyos.h"
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "engine.h"
#include "iqview.h"
#include "store.h"
#include "view.h"

#define SDRD_SOCK	"/var/run/sdrd.sock"

/* the layout, from the board "Main" */
#define PX0		64		/* the plot: x 64..696 */
#define SPEC_T		166		/* -10 dBFS */
#define SPEC_B		336		/* -80 dBFS */
#define SPEC_TOP	(VIEW_FS_CODE - 20)	/* the code at SPEC_T */
#define AXIS_Y		340
#define WF_T		376
#define WF_B		(WF_T + VIEW_ROWS)
#define TIMELINE_Y	656
#define CONTENT_B	(H - WB_HINT_BAR_H)

enum { M_ASK, M_OFF, M_STARTING, M_LIVE, M_FAILED };	/* M_OFF: Cancel, the radio stays with Wi-Fi (B5) */

static struct view live, frozen, play;	/* what the radio shows, held, played back */
static struct engine eng;
static int mode = M_ASK, holding, gain_now = -1;
static uint32_t gen_drawn;

static struct rec rec = { .fd = -1 };
static uint32_t rec_t0;
static char saved_note[96];	/* "Recording saved: ..." for after a pause */

/* playback */
static struct rec_info pinfo;
static int pfd = -1, pplaying, prow;	/* the row shown */
static uint32_t pms_at;		/* the app's clock when prow came */
static uint32_t pcur_ms;	/* prow's time in the recording */
static int pzoom, pz0;		/* 0 1 2: all, half, a quarter of the recorded columns from pz0 */

/* the burst catcher: a burst after every short run, kept when one stands out */
static int catching, caught, tried, iq_manual;
#define CATCH_MAX	25

static uint16_t lut[512];	/* a level's colour in the waterfall, by its height over the floor (+256) */

static char a_hold[8] = "hold", a_rec[8] = "rec", a_play[8] = "pause";
static char eyebrow_text[48], tune_value[24], rec_count[8];

static wos_screen spectrum_screen, play_screen, list_screen, channels_screen, iqlist_screen, burst_screen;
static void start_radio(void);
static void configure(void);
static void ask_first(void);

/* ---- settings ------------------------------------------------------------- */

static void changed(void)
{
	configure();
}

/* another gain: the levels jump, so the peak and the waterfall start again */
static void gain_changed(void)
{
	configure();
	view_clear(&live);
}

static wos_setting settings[] = {
	{ "gain", "Gain", "Auto follows strong signals; Manual holds a step", WOS_CHOICE, "auto",
	  "auto=Auto|manual=Manual", .changed = gain_changed },
	{ "step", "Manual gain step", "Used when Gain is Manual; a step, not dB", WOS_SLIDER, "40", .min = 0,
	  .max = 60, .step = 1, .changed = gain_changed },
	{ "bins", "Resolution", "More bins: finer, but slower", WOS_CHOICE, "1024",
	  "256=256 bins|512=512 bins|1024=1024 bins|2048=2048 bins", .changed = changed },
	{ "smooth", "Smoothing", "Averages the line, not the waterfall", WOS_CHOICE, "4",
	  "1=Off|2=2 frames|4=4 frames|8=8 frames", .changed = changed },
	{ "wf", "Waterfall", "How far back it reaches", WOS_CHOICE, "30", "10=10 s|30=30 s|120=2 min",
	  .changed = changed },
	{ "marks", "Channel markers", "Labels above the spectrum", WOS_CHOICE, "wifi",
	  "wifi=Wi-Fi|ble=Bluetooth|zigbee=Zigbee|none=None" },
	{ "peak", "Peak line", "The highest level since the start", WOS_SWITCH, "1" },
	{ "dc", "Suppress the center spike", "Also hides a signal exactly at the center", WOS_SWITCH, "1",
	  .changed = changed },
	{ "catch", "Catch threshold", "How far a burst must stand out from the noise", WOS_CHOICE, "10",
	  "6=6 dB|10=10 dB|15=15 dB|20=20 dB" },
	{ "ask", "Ask before the radio goes off", "Wi-Fi, Bluetooth and LoRa", WOS_SWITCH, "1" },
	{ 0 }
};

static int marks_kind(void)
{
	const char *m = wos_get("marks", 0);

	return !strcmp(m, "ble") ? MARKS_BLE : !strcmp(m, "zigbee") ? MARKS_ZIGBEE :
	       !strcmp(m, "none") ? MARKS_NONE : MARKS_WIFI;
}

static int catch_db(void)
{
	return (int)wos_get_int("catch", 10);
}

static int manual_gain(void)
{
	return strcmp(wos_get("gain", 0), "manual") ? -1 : (int)wos_get_int("step", 40);
}

/* The radio's part of the settings and the view, to the engine. */
static void configure(void)
{
	struct eng_cfg c = { 0 };
	int smooth = wos_get_int("smooth", 4), wf = wos_get_int("wf", 30);

	live.smooth = smooth < 1 ? 1 : smooth > VIEW_SMOOTH_MAX ? VIEW_SMOOTH_MAX : smooth;
	live.wf_ms = (wf < 10 ? 10 : wf) * 1000;
	live.dc_hidden = (int)wos_get_int("dc", 1);
	c.n_tunings = view_tunings(&live, c.mhz);
	c.rate_code = view_rate_hz(&live) == 16000000 ? 6 : 1;	/* 40 MS/s: 40 MHz a tuning; 16 for finer bins */
	c.bins = wos_get_int("bins", 1024);
	c.gain = manual_gain();
	c.fix_gain = live.span == SPAN_BAND;
	c.dc = live.dc_hidden;
	/* catching: short runs, a burst after each */
	c.run_ms = catching ? 100 : live.span == SPAN_BAND ? 150 : 300;
	c.catch_iq = catching;
	eng_configure(&eng, &c);
}

/* ---- the colours of the waterfall ---------------------------------------- */

/* dark, blue, cyan, yellow, white: the lightness rises with the level, so it
 * reads without colour too (the board's ramp). It starts at the noise floor
 * (view_floor), not at a fixed level: 5 dB under it is the void, 50 dB over
 * it white, whatever the gain. */
static void make_lut(void)
{
	static const int stops[][4] = { { 0, 0x0A, 0x0A, 0x14 }, { 300, 0x1B, 0x2B, 0x6E }, { 550, 0x3A, 0xA8, 0xD8 },
					{ 720, 0x61, 0xF2, 0xFF }, { 880, 0xFF, 0xFB, 0x96 }, { 1000, 0xFF, 0xFF, 0xFF } };

	for (int k = 0; k < 512; k++) {
		/* k - 256 codes (half dB) over the floor; t in thousandths */
		int t = (k - 256 + 10) * 1000 / 110, i = 0, u, r, g, b;

		t = t < 0 ? 0 : t > 1000 ? 1000 : t;
		while (i < 4 && t > stops[i + 1][0])
			i++;
		u = (t - stops[i][0]) * 256 / (stops[i + 1][0] - stops[i][0]);
		r = stops[i][1] + (stops[i + 1][1] - stops[i][1]) * u / 256;
		g = stops[i][2] + (stops[i + 1][2] - stops[i][2]) * u / 256;
		b = stops[i][3] + (stops[i + 1][3] - stops[i][3]) * u / 256;
		lut[k] = rgb((uint32_t)r << 16 | g << 8 | b);
	}
}

/* ---- drawing ---------------------------------------------------------------- */

/* the spectrum's y of a level, in codes x 16 */
static int level_y(int code16)
{
	int y = SPEC_T + (SPEC_TOP * 16 - code16) * (SPEC_B - SPEC_T) / (140 * 16);

	return y < SPEC_T ? SPEC_T : y > SPEC_B ? SPEC_B : y;
}

static void text_right(const struct wb_font *f, int right, int y, const char *s, uint32_t c)
{
	text(f, right - text_w(f, s, 0), y, s, c, 0);
}

static void text_centre(const struct wb_font *f, int cx, int y, const char *s, uint32_t c)
{
	text(f, cx - text_w(f, s, 0) / 2, y, s, c, 0);
}

/* A trace: a column's value to the next as a vertical run, so steep edges
 * stay closed. wide: two pixels. */
static void trace(const int *ys, uint32_t c, unsigned a, int wide)
{
	int prev = -1;

	for (int i = 0; i < VIEW_COLS; i++) {
		int y = ys[i], y0, y1;

		if (y < 0) {
			prev = -1;
			continue;
		}
		y0 = prev < 0 ? y : prev < y ? prev : y;
		y1 = prev < 0 ? y : prev > y ? prev : y;
		for (int yy = y0; yy <= y1; yy++) {
			put(PX0 + i, yy, c, a);
			if (wide)
				put(PX0 + i, yy + 1, c, a);
		}
		prev = y;
	}
}

/* The columns of the view a display column shows (playback zooms into what
 * was recorded). */
static int src_col(int c, int z, int z0)
{
	return z ? z0 + c * (VIEW_COLS >> z) / VIEW_COLS : c;
}

struct frame {
	const struct view *v;
	int z, z0;		/* playback's zoom */
	int lo, hi;		/* kHz across the plot */
	int marker_khz;
	int is_play, playing;
};

static int frame_col(const struct frame *f, int khz)
{
	return (int)((long long)(khz - f->lo) * VIEW_COLS / (f->hi - f->lo));
}

static void paint_header(const struct frame *f)
{
	char freq[24], lvl[24], ch[24], right[48], pill[12], *p, *end;
	uint32_t pc;
	int x, w, col = frame_col(f, f->marker_khz), t;
	int show = f->is_play || mode == M_LIVE;
	int dec = f->hi - f->lo > 12000 ? 1 : 2;	/* 10 kHz when a column is a few */

	eyebrow(24, 56, eyebrow_text);
	/* the frequency in a box of fixed width, right-aligned: what is beside it
	 * stays put as the digits change (B1) */
	w = text_w(&f_ui28b, dec > 1 ? "2 484.00 MHz" : "2 484.0 MHz", 0);
	if (show) {
		view_mhz_text(f->marker_khz, freq, sizeof(freq), dec);
		p = freq + strlen(freq);
		s_add(p, freq + sizeof(freq), " MHz");
	} else {
		strcpy(freq, "– MHz");
	}
	text_right(&f_ui28b, 24 + w, 74, freq, WB_COLOR_TEXT_HI);
	x = 24 + w + 14;
	t = show ? view_level_tenths(f->v, src_col(col, f->z, f->z0)) : -0x7fffffff - 1;
	if (t != -0x7fffffff - 1) {
		p = s_int(lvl, lvl + sizeof(lvl), (t - (t < 0 ? 5 : -5)) / 10);
		s_add(p, lvl + sizeof(lvl), " dBFS");
		x = text(&f_mono18, x, 84, lvl, WB_COLOR_TEXT_MID, 0) + 14;
	}
	if (show && view_channel(marks_kind() == MARKS_NONE ? MARKS_WIFI : marks_kind(), f->marker_khz, ch,
				 sizeof(ch))[0])
		text(&f_ui18, x, 83, ch, WB_COLOR_TEXT_MID, 0);

	/* the pill, and beside it the gain or the time */
	if (f->is_play) {
		strcpy(pill, f->playing ? "PLAY" : "PAUSED");
		pc = f->playing ? WB_COLOR_CYAN : WB_COLOR_PINK;
	} else if (mode == M_STARTING) {
		strcpy(pill, "STARTING");
		pc = WB_COLOR_YELLOW;
	} else if (mode != M_LIVE) {
		strcpy(pill, "OFF");
		pc = WB_COLOR_TEXT_LOW;
	} else if (rec.fd >= 0) {
		strcpy(pill, "REC");
		pc = WB_COLOR_ERROR;
	} else if (catching) {
		strcpy(pill, "CATCH");
		pc = WB_COLOR_YELLOW;
	} else if (holding) {
		strcpy(pill, "HOLD");
		pc = WB_COLOR_PINK;
	} else {
		strcpy(pill, "LIVE");
		pc = WB_COLOR_CYAN;
	}
	w = text_w(&f_mono14, pill, 18) + 12 + 20;
	x = 696 - w;
	box(x, 66, w, 30, 4, WB_COLOR_VOID, 0, pc, 1, 0);
	box(x + 12, 77, 8, 8, 4, pc, 255, 0, 0, 0);
	text(&f_mono14, x + 26, 73, pill, pc, 18);

	right[0] = 0;
	end = right + sizeof(right);
	if (f->is_play) {
		uint32_t at = pcur_ms;

		p = s_int(right, end, at / 60000);
		p = s_add(p, end, ":");
		p = s_add(p, end, (char[]){ '0' + at / 10000 % 6, '0' + at / 1000 % 10, 0 });
		p = s_add(p, end, " / ");
		p = s_int(p, end, pinfo.ms / 60000);
		p = s_add(p, end, ":");
		s_add(p, end, (char[]){ '0' + pinfo.ms / 10000 % 6, '0' + pinfo.ms / 1000 % 10, 0 });
		text_right(&f_mono18, x - 12, 70, right, WB_COLOR_TEXT_MID);
	} else if (mode == M_LIVE && rec.fd >= 0) {
		uint32_t at = wos_ms() - rec_t0;

		p = s_int(right, end, at / 60000);
		p = s_add(p, end, ":");
		s_add(p, end, (char[]){ '0' + at / 10000 % 6, '0' + at / 1000 % 10, 0 });
		text_right(&f_mono18, x - 12, 70, right, WB_COLOR_TEXT_MID);
	} else if (mode == M_LIVE && catching) {
		p = s_int(right, end, caught);
		p = s_add(p, end, " caught of ");
		s_int(p, end, tried);
		text_right(&f_mono18, x - 12, 70, right, WB_COLOR_TEXT_MID);
	} else if (mode == M_LIVE) {
		int g = manual_gain();

		if (g >= 0) {
			p = s_add(right, end, "gain ");
			s_int(p, end, g);
		} else if (live.span == SPAN_BAND && eng.fixed_gain >= 0) {
			p = s_add(right, end, "gain ");
			p = s_int(p, end, eng.fixed_gain);
			s_add(p, end, ", fixed for the band");
		} else {
			p = s_add(right, end, "gain Auto");
			if (gain_now >= 0) {
				p = s_add(p, end, " · ");
				s_int(p, end, gain_now);
			}
		}
		text_right(&f_mono14, x - 12, 74, right, WB_COLOR_PLACEHOLDER);
	}
}

/* failed before the chip was lent: Wi-Fi never went off */
static int radio_stayed(void)
{
	return strstr(eng.why, "not running") || strstr(eng.why, "Another app") || strstr(eng.why, "no SDR firmware");
}

static void paint_plot(const struct frame *f)
{
	static int ys[VIEW_COLS];
	char l[16];
	int khz, strong, step, marks = marks_kind();

	/* channel numbers */
	for (int i = 0; marks != MARKS_NONE && view_mark(marks, i, &khz, l, sizeof(l), &strong); i++) {
		int x;

		if (khz < f->lo || khz > f->hi)
			continue;
		x = PX0 + frame_col(f, khz);
		text_centre(&f_mono14, x, 150 - 15, l, strong ? WB_COLOR_TEXT_HI : WB_COLOR_PLACEHOLDER);
		fill(x, 156, 1, 6, strong ? WB_COLOR_TEXT_HI : WB_COLOR_PLACEHOLDER);
	}
	/* the grid: every 10 dB from -20 to -70 */
	text(&f_mono13, 24, 176 - 14, "dBFS", WB_COLOR_PLACEHOLDER, 0);
	for (int db = -20; db >= -70; db -= 10) {
		int y = level_y((VIEW_FS_CODE + 2 * db) * 16);

		for (int x = PX0; x < 696; x += 6)
			fill(x, y, 2, 1, WB_COLOR_LINE);
		s_int(l, l + sizeof(l), db);
		text_right(&f_mono14, 56, y + 5 - 15, l, WB_COLOR_PLACEHOLDER);
	}
	fill(PX0, AXIS_Y, VIEW_COLS, 1, 0x4F4F5F);
	/* MHz along the axis: every 20 (the band), 10 (40 MHz), 5 (20 MHz), 2 (10 MHz) or 1 (5 MHz and less) */
	step = (f->hi - f->lo) > 60000 ? 20000 : (f->hi - f->lo) > 25000 ? 10000 : (f->hi - f->lo) > 12000 ? 5000 :
	       (f->hi - f->lo) > 6000 ? 2000 : 1000;
	for (khz = (f->lo + step - 1) / step * step; khz <= f->hi; khz += step) {
		int x = PX0 + frame_col(f, khz);

		fill(x, AXIS_Y, 1, 6, 0x7A7A88);
		s_int(l, l + sizeof(l), khz / 1000);
		/* not under "MHz" at the right end */
		if (x + text_w(&f_mono14, l, 0) / 2 < 696 - text_w(&f_mono13, "MHz", 0) - 8)
			text_centre(&f_mono14, x, 364 - 15, l, WB_COLOR_TEXT_MID);
	}
	text_right(&f_mono13, 696, 364 - 14, "MHz", WB_COLOR_PLACEHOLDER);

	if (!f->is_play && mode != M_LIVE) {
		const char *a = mode == M_STARTING ? "Starting the radio…" : mode == M_FAILED ? eng.why : "",
			   *b = mode == M_STARTING ? "The radio chip restarts and calibrates" :
			   "";

		if (mode == M_OFF) {	/* "■" is not in the font: its key's icon */
			const char *c1 = "Enter starts listening. ", *c2 = " Options › Recordings plays them back.";
			int w1 = text_w(&f_ui18, c1, 0), x0 = 380 - (w1 + 18 + text_w(&f_ui18, c2, 0)) / 2;

			a = "The radio is off";
			b = "Wi-Fi, Bluetooth and LoRa stay on.";
			text(&f_ui18, x0, 300 - 18, c1, WB_COLOR_TEXT_MID, 0);
			icon(&kc_square, x0 + w1 + 3, 300 - 13, WB_COLOR_KEY_SQUARE, 255);
			text(&f_ui18, x0 + w1 + 18, 300 - 18, c2, WB_COLOR_TEXT_MID, 0);
		} else if (mode == M_FAILED) {
			b = radio_stayed() ? "Wi-Fi, Bluetooth and LoRa stayed on." :
			    "Wi-Fi comes back by itself; if not, restart the badge.";
		}
		text_centre(&f_ui20, 380, 246 - 20, a, WB_COLOR_TEXT_HI);
		text_centre(&f_ui18, 380, 274 - 18, b, WB_COLOR_TEXT_MID);
		return;
	}
	/* the peak, then the line on top of it */
	if (wos_get_int("peak", 1)) {
		for (int c = 0; c < VIEW_COLS; c++) {
			int s = src_col(c, f->z, f->z0);

			ys[c] = f->v->peak[s] ? level_y(f->v->peak[s] * 16) : -1;
		}
		trace(ys, WB_COLOR_PINK, 166, 0);
	}
	for (int c = 0; c < VIEW_COLS; c++) {
		int s = src_col(c, f->z, f->z0);

		ys[c] = f->v->live[s] >= 0 ? level_y(f->v->live[s]) : -1;
	}
	trace(ys, WB_COLOR_CYAN, 255, 1);
	/* the centre's spike, when it is shown: its column grey (D6) */
	for (int c = 0; c < VIEW_COLS; c++)
		if (f->v->dc_col[src_col(c, f->z, f->z0)])
			fill(PX0 + c, SPEC_T, 1, SPEC_B - SPEC_T, WB_COLOR_TEXT_LOW);
}

static void paint_waterfall(const struct frame *f)
{
	const struct view *v = f->v;
	const uint16_t *L = lut + 256 - v->floor;
	char age[16];

	text_right(&f_mono14, 56, 390 - 15, "now", WB_COLOR_PLACEHOLDER);
	if (v->wf_n > 18) {	/* 18 rows below "now" at least */
		const int oldest = (v->wf_head - v->wf_n + 1 + VIEW_ROWS) % VIEW_ROWS;
		int s = (v->wf_ms_at[v->wf_head] - v->wf_ms_at[oldest] + 500) / 1000;
		char *p = s_add(age, age + sizeof(age), "-");

		if (s < 1)
			s = 1;

		p = s_int(p, age + sizeof(age), s >= 60 ? s / 60 : s);
		s_add(p, age + sizeof(age), s >= 60 ? " min" : " s");
		/* beside the oldest row, or at the bottom once the waterfall is full */
		text_right(&f_mono14, 56, (v->wf_n < VIEW_ROWS - 8 ? WF_T + v->wf_n + 2 : 650) - 15, age,
			   WB_COLOR_PLACEHOLDER);
	}
	if (wb_rec) {	/* recorded as what decides it, not as its pixels */
		int k[] = { 0x5746, (int)v->wf_gen, v->wf_n, v->wf_head, f->z, f->z0, (int)(uintptr_t)v, v->floor };

		wb_rec_rows(WF_T, WF_B, k, sizeof(k));
		return;
	}
	for (int y = WF_T > fb_y0 ? WF_T : fb_y0; y < WF_B && y < fb_y1; y++) {
		const uint8_t *row = view_row(v, y - WF_T);
		uint16_t *d = &fb[y * W + PX0];

		if (!row) {
			uint16_t bg = rgb(WB_COLOR_CONSOLE);

			for (int c = 0; c < VIEW_COLS; c++)
				d[c] = bg;
			continue;
		}
		if (!f->z)
			for (int c = 0; c < VIEW_COLS; c++)
				d[c] = L[row[c]];
		else
			for (int c = 0; c < VIEW_COLS; c++)
				d[c] = L[row[src_col(c, f->z, f->z0)]];
	}
}

static void paint_marker(const struct frame *f)
{
	int x = PX0 + frame_col(f, f->marker_khz);

	if (x < PX0 || x >= PX0 + VIEW_COLS || (!f->is_play && mode != M_LIVE))
		return;
	for (int y = SPEC_T; y < WF_B; y++)
		put(x, y, WB_COLOR_CYAN, 217);
	for (int r = 0; r < 7; r++)	/* the head */
		fill(x - 6 + r, SPEC_T + r, 13 - 2 * r, 1, WB_COLOR_CYAN);
}

static void paint_timeline(void)
{
	int w = pinfo.rows > 1 ? (int)((long long)VIEW_COLS * prow / (pinfo.rows - 1)) : 0;

	box(PX0, TIMELINE_Y, VIEW_COLS, 4, 2, 0xFFFFFF, 36, 0, 0, 0);
	if (w)
		box(PX0, TIMELINE_Y, w, 4, 2, WB_COLOR_CYAN, 255, 0, 0, 0);
	box(PX0 + w - 5, TIMELINE_Y - 3, 10, 10, 5, WB_COLOR_TEXT_HI, 255, WB_COLOR_CYAN, 2, 0);
}

static void frame_of(struct frame *f, int is_play)
{
	memset(f, 0, sizeof(*f));
	f->is_play = is_play;
	if (is_play) {
		int lo = pinfo.lo, hi = pinfo.hi, span = hi - lo;

		f->v = &play;
		f->z = pzoom;
		f->z0 = pz0;
		f->lo = lo + (int)((long long)span * pz0 / VIEW_COLS);
		f->hi = f->lo + (span >> pzoom);
		f->marker_khz = play.marker_khz;
		f->playing = pplaying;
	} else {
		f->v = holding ? &frozen : &live;
		view_range(&live, &f->lo, &f->hi);
		f->marker_khz = live.marker_khz;
	}
}

static void paint(int x, int y, int w, int h, int is_play)
{
	struct frame f;

	(void)x;
	(void)y;
	(void)w;
	(void)h;
	frame_of(&f, is_play);
	/* the canvas takes the header's place too: the board's own header */
	fill(0, WB_STATUS_BAR_H, W, CONTENT_B - WB_STATUS_BAR_H, WB_COLOR_VOID);
	paint_header(&f);
	fill(PX0, WF_T, VIEW_COLS, VIEW_ROWS, WB_COLOR_CONSOLE);
	paint_plot(&f);
	if (f.is_play || mode == M_LIVE)
		paint_waterfall(&f);
	paint_marker(&f);
	if (is_play)
		paint_timeline();
}

static void paint_live(int x, int y, int w, int h)
{
	paint(x, y, w, h, 0);
}

static void paint_play(int x, int y, int w, int h)
{
	paint(x, y, w, h, 1);
}

/* ---- the radio ------------------------------------------------------------ */

static void rec_stop(int quiet);

/* A recording keeps every spectrum (about 30 a second), not only the
 * waterfall's rows: the columns this one did not reach as they were last. */
static void rec_add(uint32_t now)
{
	int lo, hi;

	view_range(&live, &lo, &hi);
	if (rec_row(&rec, now - rec_t0, lo, hi,
		    manual_gain() >= 0 ? manual_gain() : eng.fixed_gain >= 0 && live.span == SPAN_BAND ?
		    eng.fixed_gain : -1, live.latest)) {
		rec_stop(1);
		wos_message("The card is full: the recording stopped.");
	}
}

static void on_frame(void *ctx, int mhz, int rate, int n, const uint8_t *bins, int gain)
{
	uint32_t now = (uint32_t)wos_ms();

	(void)ctx;
	gain_now = gain;
	view_frame(&live, mhz, rate, n, bins, now);
	if (rec.fd >= 0)
		rec_add(now);
}

static void say_saved(const char *what, const char *where)
{
	char line[96], *p = s_add(line, line + sizeof(line), what);

	p = s_add(p, line + sizeof(line), ": ");
	s_add(p, line + sizeof(line), strrchr(where, '/') ? strrchr(where, '/') + 1 : where);
	wos_log(line);
}

/* APP_DATA/<sub>, made: 0 without a card */
static const char *data_dir(const char *sub, char *buf, int size)
{
	const char *base = getenv("APP_DATA");
	char *p;

	if (!base || access(base, W_OK))
		return 0;
	p = s_add(buf, buf + size, base);
	p = s_add(p, buf + size, "/");
	s_add(p, buf + size, sub);
	mkdir(buf, 0755);
	return access(buf, W_OK) ? 0 : buf;
}

static void catch_stop(const char *why)
{
	catching = 0;
	configure();
	if (why)
		wos_message(why);
}

/* A burst from the radio: saved when it was asked for, and when the
 * catcher finds one standing out in it; where it stands out goes into its
 * description. */
static void on_iq(void *ctx, const uint8_t *iq, int samples, int mhz, int rate, int gain)
{
	static int8_t fixed[2 * IQ_MAX_SAMPLES];
	char dir[200], base[240], stamp[24], line[96], *p, *q;
	int manual = iq_manual || !catching, found, at = 0, len = 0, over = 0, n = 2;
	long us;

	(void)ctx;
	iq_manual = 0;
	if (!iq) {
		if (manual)
			wos_message("The I/Q burst came damaged; try again.");
		return;
	}
	if (samples > IQ_MAX_SAMPLES)
		samples = IQ_MAX_SAMPLES;
	for (int i = 0; i < samples; i++) {	/* the C6 sends -Q */
		fixed[2 * i] = (int8_t)iq[2 * i];
		fixed[2 * i + 1] = (int8_t)(iq[2 * i + 1] == 0x80 ? 127 : -(int8_t)iq[2 * i + 1]);
	}
	found = iq_find(fixed, samples, catch_db(), &at, &len, &over);
	if (!manual) {
		tried++;
		if (!found)
			return;
	}
	if (!data_dir("iq", dir, sizeof(dir))) {
		if (!manual)
			catch_stop(0);
		wos_message("Saving needs the SD card.");
		return;
	}
	/* bursts of the same second: -2, -3 */
	p = s_add(base, base + sizeof(base), dir);
	p = s_add(p, base + sizeof(base), "/");
	p = q = s_add(p, base + sizeof(base), rec_stamp(time(0), stamp, sizeof(stamp)));
	for (;;) {
		s_add(q, base + sizeof(base), ".cs8");
		if (access(base, F_OK) || n >= 100)
			break;
		q = s_add(p, base + sizeof(base), "-");
		q = s_int(q, base + sizeof(base), n++);
	}
	*q = 0;
	if (iq_write(base, iq, samples, rate, mhz, gain, time(0), found ? at : 0, found ? len : 0)) {
		if (!manual)
			catch_stop(0);
		wos_message("The card did not take the burst.");
		return;
	}
	if (manual) {
		say_saved("I/Q burst saved", base);
		wos_message("I/Q burst saved");
		return;
	}
	caught++;
	us = (long)((long long)len * 1000000 / rate);
	p = s_add(line, line + sizeof(line), "Burst caught: ");
	p = s_add(p, line + sizeof(line), strrchr(base, '/') + 1);
	p = s_add(p, line + sizeof(line), ", ");
	p = s_tenths(p, line + sizeof(line), over);
	p = s_add(p, line + sizeof(line), " dB over the noise, ");
	p = s_int(p, line + sizeof(line), us);
	s_add(p, line + sizeof(line), " µs");
	wos_log(line);
	if (caught >= CATCH_MAX)
		catch_stop("25 bursts caught: Options › I/Q bursts shows them.");
}

static void on_state(void *ctx)
{
	(void)ctx;
	if (eng.state == ENG_RUNNING) {
		mode = M_LIVE;
		configure();
	} else if (eng.state == ENG_FAILED) {
		mode = M_FAILED;
	}
}

static void on_log(void *ctx, const char *line)
{
	(void)ctx;
	wos_log(line);
}

static void start_radio(void)
{
	const char *path = getenv("SPURIOUS_SDRD");

	mode = M_STARTING;
	view_reset(&live);
	if (eng_start(&eng, path ? path : SDRD_SOCK, (uint32_t)wos_ms()))
		mode = M_FAILED;
}

static void ask_done(int choice)
{
	if (saved_note[0]) {
		wos_message(saved_note);
		saved_note[0] = 0;
	}
	if (choice == 1)
		start_radio();
	else
		mode = M_OFF;
}

static void ask_first(void)
{
	if (!wos_get_int("ask", 1)) {
		start_radio();
		return;
	}
	mode = M_ASK;
	wos_ask("Wi-Fi, Bluetooth and LoRa go off",
		"Wi-Fi, Bluetooth, LoRa and Zigbee share this radio chip. They stop while SDRunk listens and "
		"come back when you close or pause it.",
		"Cancel|Start listening", 0, -1, ask_done);
}

/* The backlights' levels, to the SDR firmware: while it runs, the system's
 * changes (a dimmer screen, standby) reach the C6 only this way. */
static int read_level(const char *path)
{
	char b[16];
	int fd = open(path, O_RDONLY), n;

	if (fd < 0)
		return -1;
	n = read(fd, b, sizeof(b) - 1);
	close(fd);
	if (n <= 0)
		return -1;
	b[n] = 0;
	return atoi(b);
}

static void backlights(void)
{
	int d = read_level("/sys/class/backlight/backlight/brightness");
	int k = read_level("/sys/class/backlight/kbd-backlight/brightness");

	if (read_level("/sys/class/backlight/backlight/bl_power") > 0)
		d = 0;
	if (read_level("/sys/class/backlight/kbd-backlight/bl_power") > 0)
		k = 0;
	if (d >= 0 && k >= 0)
		eng_backlight(&eng, d, k);
}

/* ---- recording ----------------------------------------------------------- */

static void rec_stop(int quiet)
{
	char when[24], dur[24], *p;
	uint32_t ms = rec.last_ms;

	if (rec.fd < 0)
		return;
	rec_close(&rec);
	p = s_add(saved_note, saved_note + sizeof(saved_note), "Recording saved: ");
	p = s_add(p, saved_note + sizeof(saved_note), rec_when(rec.start, when, sizeof(when)));
	p = s_add(p, saved_note + sizeof(saved_note), ", ");
	s_add(p, saved_note + sizeof(saved_note), rec_duration(ms, dur, sizeof(dur)));
	say_saved("Recording saved", rec.path);
	if (!quiet) {
		wos_message(saved_note);
		saved_note[0] = 0;
	}
}

static void record(int arg)
{
	char dir[200];

	(void)arg;
	if (rec.fd >= 0) {
		rec_stop(0);
		return;
	}
	if (mode != M_LIVE)
		return;
	if (!data_dir("recordings", dir, sizeof(dir))) {
		wos_message("Recording needs the SD card.");
		return;
	}
	if (rec_open(&rec, dir, time(0))) {
		rec.fd = -1;
		wos_message("The card did not take the recording.");
		return;
	}
	rec_t0 = wos_ms();
	wos_log("Recording");
}

static void hold(int arg)
{
	(void)arg;
	if (mode != M_LIVE)
		return;
	holding = !holding;
	if (holding)
		frozen = live;
	else
		live.gen++;
}

/* ---- the tick ------------------------------------------------------------- */

/* How fast spectra and rows come, in the log every 10 s while listening. */
static void rates(uint32_t now)
{
	static uint32_t at, frames, rows, gen;
	char line[96], *p, *end = line + sizeof(line);

	if (!at) {
		at = now;
		frames = eng.frames;
		rows = live.wf_gen;
		return;
	}
	if (now - at < 10000)
		return;
	p = s_add(line, end, "Spectra: ");
	p = s_int(p, end, (eng.frames - frames) * 10000 / (now - at) / 10);
	p = s_add(p, end, " per second; waterfall rows: ");
	p = s_int(p, end, (live.wf_gen - rows) * 10000 / (now - at) / 10);
	p = s_add(p, end, " per second");
	if (eng.bad_frames != (int)gen) {
		p = s_add(p, end, "; damaged frames: ");
		s_int(p, end, eng.bad_frames);
		gen = eng.bad_frames;
	}
	wos_log(line);
	at = now;
	frames = eng.frames;
	rows = live.wf_gen;
}

static void playback_step(void);

static void app_tick(void)
{
	static uint32_t bl_at;
	static int fixed_seen = -1;
	uint32_t now = (uint32_t)wos_ms();

	if (pfd >= 0)
		playback_step();
	if (eng.state == ENG_OFF)
		return;
	eng_poll(&eng, now);
	if (mode != M_LIVE)
		return;
	if (now - bl_at > 1000) {
		bl_at = now;
		backlights();
	}
	view_tick(&live, now);
	if (holding)
		frozen.marker_khz = live.marker_khz;
	if (eng.fixed_gain != fixed_seen) {	/* the band's gain is fixed now: what came before was at others */
		fixed_seen = eng.fixed_gain;
		if (fixed_seen >= 0)
			view_clear(&live);
	}
	rates(now);
}

/* ---- the marker, zoom, tuning -------------------------------------------- */

static void retune(int span, int centre_mhz)
{
	if (centre_mhz < TUNE_MIN_MHZ)
		centre_mhz = TUNE_MIN_MHZ;
	if (centre_mhz > TUNE_MAX_MHZ)
		centre_mhz = TUNE_MAX_MHZ;
	live.span = span;
	live.center_mhz = centre_mhz;
	view_reset(&live);
	holding = 0;
	configure();
}

static int step_for(int code)
{
	static int last_code, run;
	static long last_ms;
	long now = wos_ms();

	/* held: one column, then 2, 4, 8 */
	run = code == last_code && now - last_ms < 150 ? run + 1 : 0;
	last_code = code;
	last_ms = now;
	return run < 6 ? 1 : run < 12 ? 2 : run < 20 ? 4 : 8;
}

static void move_marker(struct view *v, int lo, int hi, int cols)
{
	int col = (int)((long long)(v->marker_khz - lo) * VIEW_COLS / (hi - lo)) + cols;

	col = col < 0 ? 0 : col >= VIEW_COLS ? VIEW_COLS - 1 : col;
	v->marker_khz = lo + (int)(((long long)col * 2 + 1) * (hi - lo) / (2 * VIEW_COLS));
}

static int key_live(int code, int ch)
{
	int lo, hi;

	(void)ch;
	view_range(&live, &lo, &hi);
	switch (code) {
	case WOS_KEY_LEFT:
	case WOS_KEY_RIGHT:
		move_marker(&live, lo, hi, (code == WOS_KEY_LEFT ? -1 : 1) * step_for(code));
		if (holding)
			frozen.marker_khz = live.marker_khz;
		return 1;
	case WOS_KEY_UP:	/* in, around the marker */
		if (live.span < SPAN_N - 1 && mode == M_LIVE)
			retune(live.span + 1, live.marker_khz / 1000);
		return 1;
	case WOS_KEY_DOWN:
		if (live.span > SPAN_BAND && mode == M_LIVE)
			retune(live.span - 1, live.span - 1 == SPAN_BAND ? live.center_mhz : live.marker_khz / 1000);
		return 1;
	case WOS_KEY_ENTER:
		if (mode == M_OFF || mode == M_FAILED)
			ask_first();
		else if (mode == M_LIVE)
			retune(live.span == SPAN_BAND ? SPAN_40 : live.span, live.marker_khz / 1000);
		return 1;
	}
	return 0;
}

/* ---- options ------------------------------------------------------------- */

static const char *tune_done(const char *text)
{
	const char *end;
	long mhz = strtol(text, (char **)&end, 10);

	while (*end == ' ')
		end++;
	if (!*text || *end || mhz < TUNE_MIN_MHZ || mhz > TUNE_MAX_MHZ)
		return "The badge radio tunes from 1900 to 2850 MHz.";
	retune(live.span == SPAN_BAND ? SPAN_40 : live.span, (int)mhz);
	live.marker_khz = (int)mhz * 1000;
	return 0;
}

static void tune_to(int arg)
{
	char now[12];

	(void)arg;
	s_int(now, now + sizeof(now), live.span == SPAN_BAND ? live.marker_khz / 1000 : live.center_mhz);
	wos_ask_text_as("Tune to",
			"The center of the view in whole MHz, 1900 to 2850. The radio hears best from 2300 to "
			"2650 MHz. Wi-Fi channel 11 is 2462.",
			now, "tune", tune_done);
}

static void snapshot(int arg)
{
	char dir[200], path[240], stamp[24], *p;
	static char line[64];
	uint16_t *save_fb = fb, *pix;
	int save_y0 = fb_y0, save_y1 = fb_y1, fd, ret;
	struct frame f;

	(void)arg;
	if (!data_dir("snapshots", dir, sizeof(dir))) {
		wos_message("Saving needs the SD card.");
		return;
	}
	pix = malloc((size_t)W * H * 2);
	if (!pix) {
		wos_message("No memory for a screenshot.");
		return;
	}
	/* the canvas drawn once more, into memory */
	fb = pix;
	fb_y0 = 0;
	fb_y1 = H;
	paint_live(0, WB_ROWS_TOP, W, CONTENT_B - WB_ROWS_TOP);
	fb = save_fb;
	fb_y0 = save_y0;
	fb_y1 = save_y1;
	p = s_add(path, path + sizeof(path), dir);
	p = s_add(p, path + sizeof(path), "/");
	p = s_add(p, path + sizeof(path), rec_stamp(time(0), stamp, sizeof(stamp)));
	s_add(p, path + sizeof(path), ".png");
	ret = png_write(path, pix + WB_STATUS_BAR_H * W, W, CONTENT_B - WB_STATUS_BAR_H, W);
	free(pix);
	/* the spectrum's numbers */
	s_add(path + strlen(path) - 4, path + sizeof(path), ".csv");
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	frame_of(&f, 0);
	if (fd >= 0) {
		write_all_fd(fd, "MHz,dBFS,peak dBFS\n", 19);
		for (int c = 0; c < VIEW_COLS; c++) {
			int khz = view_khz(&live, c), t = view_level_tenths(f.v, c);

			p = s_int(line, line + sizeof(line), khz / 1000);
			p = s_add(p, line + sizeof(line), ".");
			p = s_int(p, line + sizeof(line), khz % 1000 / 100);
			p = s_add(p, line + sizeof(line), ",");
			if (t != -0x7fffffff - 1)
				p = s_tenths(p, line + sizeof(line), t);
			p = s_add(p, line + sizeof(line), ",");
			if (f.v->peak[c])
				p = s_tenths(p, line + sizeof(line), view_code_tenths(f.v->peak[c]));
			p = s_add(p, line + sizeof(line), "\n");
			ret |= write_all_fd(fd, line, p - line);
		}
		fsync(fd);
		close(fd);
	} else {
		ret = -1;
	}
	if (ret) {
		wos_message("The card did not take the screenshot.");
		return;
	}
	say_saved("Screenshot saved", path);
	wos_message("Screenshot saved");
}

static void save_iq(int arg)
{
	(void)arg;
	if (mode != M_LIVE) {
		wos_message("The radio is not listening.");
		return;
	}
	iq_manual = 1;
	eng_ask_iq(&eng);
	wos_message("Fetching an I/Q burst…");
}

static void catch_toggle(int arg)
{
	char dir[200];

	(void)arg;
	if (catching) {
		catch_stop(0);
		wos_log("Catching stopped");
		return;
	}
	if (mode != M_LIVE) {
		wos_message("The radio is not listening.");
		return;
	}
	if (!data_dir("iq", dir, sizeof(dir))) {
		wos_message("Catching needs the SD card.");
		return;
	}
	catching = 1;
	caught = tried = 0;
	configure();
	eng_ask_iq(&eng);
	wos_log("Catching bursts");
}

static void clear_wf(int arg)
{
	(void)arg;
	view_clear(&live);
	if (holding)
		view_clear(&frozen);
}

static void open_channels(int arg);
static void open_recordings(int arg);
static void open_bursts(int arg);
static char catch_value[16], iq_count[8];

#define OPT_CATCH	6	/* its word changes: Catch bursts, Stop catching */
static wos_action options[] = {
	{ 1, "Tune to…", 0, tune_to, 0, 0, tune_value },
	{ 1, "Go to a channel…", 0, open_channels, 0, 0, "Wi-Fi, BLE, Zigbee" },
	{ 1, "Recordings…", 0, open_recordings, 0, 0, rec_count },
	{ 1, "I/Q bursts…", 0, open_bursts, 0, 0, iq_count },
	{ 1, "Save screenshot", 0, snapshot, 0, 0, "PNG + CSV" },
	{ 1, "Save I/Q burst", 0, save_iq, 0, 0, ".cs8" },
	{ 1, "Catch bursts", 0, catch_toggle, 0, 0, catch_value },
	{ 1, "Clear the waterfall", 0, clear_wf, 0, WOS_SEP, 0 },
	{ 0 }
};

/* the radio off: only what works without it (B5) */
static wos_action options_off[] = {
	{ 1, "Recordings…", 0, open_recordings, 0, 0, rec_count },
	{ 1, "I/Q bursts…", 0, open_bursts, 0, 0, iq_count },
	{ 0 }
};

/* The SDK opens a ■ menu for lists; the canvas opens its own, and has .menu
 * only while it is open, so the key bar keeps "options". */
static void open_options(int arg)
{
	(void)arg;
	spectrum_screen.menu = mode == M_LIVE ? options : options_off;
	wos_open_menu(&spectrum_screen);
}

static wos_action off_keys[] = {
	{ WOS_KEY_ENTER, "listen", "Start listening: Wi-Fi, Bluetooth and LoRa go off" },
	{ WOS_KEY_OPTIONS, "options", "Options: the recordings", open_options },
	{ 0 }
};

static wos_action failed_keys[] = {
	{ WOS_KEY_ENTER, "try again", "Ask for the radio again" },
	{ WOS_KEY_OPTIONS, "options", "Options: the recordings", open_options },
	{ 0 }
};

static wos_action starting_keys[] = {
	{ WOS_KEY_OPTIONS, "options", "Options: the recordings", open_options },
	{ 0 }
};

static wos_action spectrum_keys[] = {
	{ WOS_KEY_ENTER, "center", "Center on the marker" },
	{ WOS_KEY_OPTIONS, "options", "Options: tune, channels, recordings, save", open_options },
	{ WOS_KEY_MAIN, a_hold, "Hold or go on", hold },
	{ WOS_KEY_SECOND, a_rec, "Record or stop", record },
	{ WOS_KEY_LEFTRIGHT, 0, "Move the marker" },
	{ WOS_KEY_UPDOWN, 0, "Zoom in or out" },
	{ 0 }
};

/* what the spectrum and the waterfall show: the live help and the playback's */
#define SEEING_NOTES \
	{ "THE CYAN LINE", "Now. Left to right is frequency in MHz; higher means a stronger signal." }, \
	{ "THE WATERFALL", "The same over time: one row per moment, newest on top, brighter is stronger. A " \
			   "signal that keeps sending draws a stripe downwards." }, \
	{ "THE PINK LINE", "The strongest each frequency has been since the start, so short signals stay " \
			   "visible." }, \
	{ "THE NUMBERS", "Above the line: Wi-Fi channels (Settings can show Bluetooth's or Zigbee's). A " \
			 "Wi-Fi network sends on one of them, often 1, 6 or 11." }, \
	{ "WI-FI LOOKS LIKE", "A block about 20 MHz wide on a channel, coming and going with the traffic." }, \
	{ "BLUETOOTH LOOKS LIKE", "Short narrow dots, often at 2402, 2426 and 2480 MHz, where devices " \
				  "announce themselves." }, \
	{ "A MICROWAVE OVEN LOOKS LIKE", "A wide, ragged hump around 2450 MHz while it heats." }, \
	{ "NOTHING LOOKS LIKE", "Dark and even: the radio's own noise." }, \
	{ "LEVELS", "In dBFS, relative to the radio: compare signals with each other, not with numbers " \
		    "from other devices." }

static const struct help_note spectrum_notes[] = {
	SEEING_NOTES,
	{ "TRY THIS: 1", "Start a download on your phone: the block on its Wi-Fi channel grows and lights up "
			 "the waterfall." },
	{ "TRY THIS: 2", "Move the marker onto it with left and right: the top shows its frequency and "
			 "channel. Enter centers it, up zooms in." },
	{ "ZOOMING", "Up and down: the band, 40, 20, 10 and 5 MHz. At 10 and 5 MHz the radio samples "
		     "slower, so narrow signals such as Bluetooth show sharper." },
	{ "TRY THIS: 3", "The cross key records a few minutes, to look at again later under Options, "
			 "Recordings." },
	{ "SHORT SIGNALS", "The radio listens in short bursts, so brief signals show now and then. Options, Catch "
			   "bursts keeps the moments a signal stands out, to look at closely under I/Q bursts." },
	{ "THE WHOLE BAND", "It takes three tunings and moves slower than a zoomed view." },
	{ "THE CENTER", "A signal exactly at the center is hidden; tune 1 MHz beside it." },
	{ "WI-FI", "While this app listens, Wi-Fi, Bluetooth and LoRa are off. They come back when you "
		   "close or pause it." },
	{ 0 }
};

static void update_spectrum(wos_screen *s)
{
	char dir[200];
	static uint32_t list_at;
	static int count, count_iq;

	static int asked;

	if (wos.pop != WOS_POP_MENU)
		s->menu = 0;
	if (!asked) {
		asked = 1;
		ask_first();
	}
	s->actions = mode == M_LIVE ? spectrum_keys : mode == M_FAILED ? failed_keys :
		     mode == M_STARTING ? starting_keys : off_keys;
	strcpy(a_hold, holding ? "resume" : "hold");
	strcpy(a_rec, rec.fd >= 0 ? "stop" : "rec");
	strcpy(eyebrow_text, "SDRUNK › 2.4 GHZ");
	s->eyebrow = eyebrow_text;
	view_mhz_text((live.span == SPAN_BAND ? live.marker_khz / 1000 : live.center_mhz) * 1000, tune_value,
		      sizeof(tune_value), 0);
	s_add(tune_value + strlen(tune_value), tune_value + sizeof(tune_value), " MHz");
	/* how many recordings and bursts: counted now and then, not at every frame */
	if (!list_at || (uint32_t)wos_ms() - list_at > 5000) {
		static struct rec_info all[REC_MAX_LIST];
		static struct iq_info alliq[IQ_MAX_LIST];

		list_at = wos_ms();
		count = data_dir("recordings", dir, sizeof(dir)) ? rec_list(dir, all, REC_MAX_LIST) : 0;
		count_iq = data_dir("iq", dir, sizeof(dir)) ? iq_list(dir, alliq, IQ_MAX_LIST) : 0;
	}
	s_int(rec_count, rec_count + sizeof(rec_count), count);
	s_int(iq_count, iq_count + sizeof(iq_count), count_iq);
	options[OPT_CATCH].word = catching ? "Stop catching" : "Catch bursts";
	s_add(s_int(catch_value, catch_value + sizeof(catch_value), catch_db()), catch_value + sizeof(catch_value),
	      " dB over");
}

/* the ■ menu's title: the SDK asks the screen's row for it */
static void spectrum_row(int i, wos_row *r)
{
	(void)i;
	memset(r, 0, sizeof(*r));
	r->label = "Spectrum";
}

static wos_screen spectrum_screen = {
	.kind = WOS_CANVAS,
	.title = "Spectrum",
	.about = "The badge listens to the 2.4 GHz band, where Wi-Fi, Bluetooth, Zigbee and microwave ovens send. "
		 "This screen shows how strong each frequency is.",
	.notes = spectrum_notes,
	.actions = spectrum_keys,
	.esc = "close",
	.update = update_spectrum,
	.row = spectrum_row,
	.paint = paint_live,
	.key = key_live,
};

/* ---- go to a channel ------------------------------------------------------ */

struct chan {
	const char *group;
	char label[16];
	int khz;
};

static struct chan chans[3 + 14 + 3 + 16];
static int n_chans, chan_idx[40], n_shown;
static char chan_filter[16];

static void make_chans(void)
{
	static const char *const groups[] = { "WI-FI", "BLUETOOTH", "ZIGBEE" };
	static const char *const names[] = { "Wi-Fi ", "BLE ", "Zigbee " };
	static const int kinds[] = { MARKS_WIFI, MARKS_BLE, MARKS_ZIGBEE };
	char l[8];
	int khz, strong;

	n_chans = 0;
	for (int g = 0; g < 3; g++) {
		chans[n_chans].group = groups[g];
		chans[n_chans++].khz = 0;
		for (int i = 0; view_mark(kinds[g], i, &khz, l, sizeof(l), &strong); i++) {
			if (kinds[g] == MARKS_WIFI && khz == 2484000)
				continue;	/* 14: Japan only */
			chans[n_chans].group = 0;
			s_add(s_add(chans[n_chans].label, chans[n_chans].label + 16, names[g]), chans[n_chans].label + 16, l);
			chans[n_chans++].khz = khz;
		}
	}
}

static int matches(const char *label, const char *filter)
{
	for (const char *s = label; *s; s++) {
		int i = 0;

		while (filter[i] && s[i] && (s[i] | 32) == (filter[i] | 32))
			i++;
		if (!filter[i])
			return 1;
	}
	return !filter[0];
}

static void chan_rows(void)
{
	n_shown = 0;
	for (int i = 0; i < n_chans; i++) {
		if (chans[i].group) {
			/* a heading only above a channel that shows */
			int any = 0;

			for (int j = i + 1; j < n_chans && !chans[j].group; j++)
				any |= matches(chans[j].label, chan_filter);
			if (any && !chan_filter[0])
				chan_idx[n_shown++] = i;
			continue;
		}
		if (matches(chans[i].label, chan_filter))
			chan_idx[n_shown++] = i;
	}
}

static void chan_row(int i, wos_row *r)
{
	static char value[24];
	const struct chan *c = &chans[chan_idx[i]];

	memset(r, 0, sizeof(*r));
	if (c->group) {
		r->label = c->group;
		r->kind = WOS_ROW_INFO;
		return;
	}
	r->label = c->label;
	view_mhz_text(c->khz, value, sizeof(value), 0);
	s_add(value + strlen(value), value + sizeof(value), " MHz");
	r->value = value;
	r->kind = WOS_ROW_PLAIN;
	/* the channel the view is centred on */
	if (live.span != SPAN_BAND && live.center_mhz * 1000 == c->khz)
		r->icon = &r_check;
}

static void chan_choose(int i)
{
	const struct chan *c = &chans[chan_idx[i]];

	if (c->group)
		return;
	retune(c->khz % 5000 && c->khz < 2410000 ? SPAN_20 : live.span == SPAN_BAND ? SPAN_40 : live.span,
	       c->khz / 1000);
	live.marker_khz = c->khz;
	wos_pop();
}

/* the first row that is a channel, not a group's heading */
static int first_channel(void)
{
	for (int i = 0; i < n_shown; i++)
		if (!chans[chan_idx[i]].group)
			return i;
	return 0;
}

static int chan_key(int code, int ch)
{
	size_t n = strlen(chan_filter);

	if (code == WOS_KEY_ESC && n) {
		chan_filter[0] = 0;
		chan_rows();
		channels_screen.focus = first_channel();
		return 1;
	}
	if (code == WOS_KEY_BACKSPACE && n) {
		chan_filter[n - 1] = 0;
		chan_rows();
		channels_screen.focus = first_channel();
		return 1;
	}
	if (ch >= ' ' && ch < 127 && (ch != ' ' || n) && n + 1 < sizeof(chan_filter)) {
		chan_filter[n] = ch;
		chan_filter[n + 1] = 0;
		chan_rows();
		channels_screen.focus = first_channel();
		return 1;
	}
	return 0;
}

static void update_channels(wos_screen *s)
{
	s->n = n_shown;
	s->title_right = chan_filter[0] ? chan_filter : 0;
}

static const wos_action channel_keys[] = {
	{ WOS_KEY_ENTER, "tune", "Tune to the channel" },
	{ 0 }
};

static wos_screen channels_screen = {
	.kind = WOS_LIST,
	.eyebrow = "OPTIONS ›",
	.title = "Go to a channel",
	.about = "The channels of Wi-Fi, Bluetooth's advertising and Zigbee. Enter tunes to one; typing "
		 "filters the list (\"6\", \"ble\").",
	.actions = channel_keys,
	.row = chan_row,
	.choose = chan_choose,
	.key = chan_key,
	.update = update_channels,
};

static void open_channels(int arg)
{
	(void)arg;
	chan_filter[0] = 0;
	chan_rows();
	channels_screen.focus = first_channel();
	for (int i = 0; i < n_shown; i++)
		if (!chans[chan_idx[i]].group && live.span != SPAN_BAND && chans[chan_idx[i]].khz == live.center_mhz * 1000)
			channels_screen.focus = i;
	wos_push(&channels_screen);
}

/* ---- recordings ------------------------------------------------------------- */

static struct rec_info recs[REC_MAX_LIST];
static int n_recs;
static char rec_label[REC_MAX_LIST][32], rec_sub[REC_MAX_LIST][64], rec_size[REC_MAX_LIST][16];
static char recs_right[24];

static void load_recordings(void)
{
	char dir[200];

	n_recs = data_dir("recordings", dir, sizeof(dir)) ? rec_list(dir, recs, REC_MAX_LIST) : 0;
	for (int i = 0; i < n_recs; i++) {
		char a[16], b[16], dur[24], *p, *end = rec_sub[i] + sizeof(rec_sub[i]);
		int stamp_name = strlen(recs[i].name) == 15 && recs[i].name[8] == '-';

		if (stamp_name)
			rec_when(recs[i].start, rec_label[i], sizeof(rec_label[i]));
		else
			s_add(rec_label[i], rec_label[i] + sizeof(rec_label[i]), recs[i].name);
		view_mhz_text(recs[i].lo, a, sizeof(a), 0);
		view_mhz_text(recs[i].hi, b, sizeof(b), 0);
		p = rec_sub[i];
		*p = 0;
		if (!stamp_name) {
			char when[32];

			p = s_add(p, end, rec_when(recs[i].start, when, sizeof(when)));
			p = s_add(p, end, " · ");
		}
		p = s_add(p, end, a);
		p = s_add(p, end, "–");
		p = s_add(p, end, b);
		p = s_add(p, end, " MHz · ");
		s_add(p, end, rec_duration(recs[i].ms, dur, sizeof(dur)));
		p = s_int(rec_size[i], rec_size[i] + 16, (recs[i].bytes + 1023) / 1024);
		s_add(p, rec_size[i] + 16, " KB");
	}
	s_int(recs_right, recs_right + sizeof(recs_right), n_recs);
	s_add(recs_right + strlen(recs_right), recs_right + sizeof(recs_right),
	      n_recs == 1 ? " recording" : " recordings");
}

static void rec_row_of(int i, wos_row *r)
{
	memset(r, 0, sizeof(*r));
	r->label = rec_label[i];
	r->sub = rec_sub[i];
	r->value = rec_size[i];
	r->icon = &r_file;
	r->kind = WOS_ROW_PLAIN;
}

static void open_playback(const struct rec_info *i);

static void rec_play(int i)
{
	if (i >= 0 && i < n_recs)
		open_playback(&recs[i]);
}

static int rename_at;

static const char *rename_done(const char *text)
{
	const char *err = rec_rename(&recs[rename_at], text);

	if (!err)
		load_recordings();
	return err;
}

static void rec_rename_ask(int i)
{
	static char start[32];
	int n = 0;

	/* the label without what a name may not hold: "1 Dec, 00:22" is "1 Dec 0022" */
	for (const char *c = rec_label[i]; *c && n < (int)sizeof(start) - 1; c++)
		if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') ||
		    *c == ' ' || *c == '-' || *c == '_')
			start[n++] = *c;
	start[n] = 0;
	rename_at = i;
	wos_ask_text_as("Rename", "Letters, digits, spaces, - and _; up to 40.", start, "rename", rename_done);
}

static void rec_export(int i)
{
	char out[220];

	if (rec_export_csv(&recs[i], out, sizeof(out))) {
		wos_message("The card did not take the CSV.");
		return;
	}
	say_saved("Exported", out);
	wos_message("Exported as CSV beside the recording");
}

static int delete_at;

static void delete_done(int choice)
{
	if (choice != 1)
		return;
	if (unlink(recs[delete_at].path))
		wos_message("The card did not delete it.");
	else
		wos_message("Recording deleted");
	load_recordings();
	if (list_screen.focus >= n_recs && n_recs)
		list_screen.focus = n_recs - 1;
}

static void rec_delete(int i)
{
	static char body[128];
	char *p = s_add(body, body + sizeof(body), rec_sub[i]);

	delete_at = i;
	s_add(p, body + sizeof(body), ". It cannot be brought back.");
	wos_ask("Delete this recording?", body, "Cancel|Delete", 0, 1, delete_done);
}

static const wos_action rec_menu[] = {
	{ 1, "Play", 0, rec_play },
	{ 1, "Rename…", 0, rec_rename_ask },
	{ 1, "Export as CSV", 0, rec_export, 0, 0, "for a computer" },
	{ 1, "Delete", 0, rec_delete, 0, WOS_SEP | WOS_DANGER },
	{ 0 }
};

static const wos_action rec_keys[] = {
	{ WOS_KEY_ENTER, "play", "Play the recording" },
	{ 0 }
};

static const struct help_note rec_notes[] = {
	{ "WHAT IT KEEPS", "The levels, not the radio signal itself. You cannot listen to a recording or decode "
			   "what was sent." },
	{ "RECORDING", "The cross key on the spectrum: every spectrum, about 30 a second, to look at here." },
	{ "SCREENSHOT", "Options, Save screenshot: one moment as a picture, plus its numbers." },
	{ "I/Q BURST", "Options, Save I/Q burst: up to a thousandth of a second of the raw signal, shown under "
		       "I/Q bursts and read by SDR programs on a computer." },
	{ "WHERE", "On the SD card in appdata/spurious: recordings, snapshots and iq." },
	{ "PLAYING", "The triangle key pauses or plays; Fn with left or right goes 5 s back or on." },
	{ 0 }
};

static void paint_no_recordings(int x, int y, int w, int h)
{
	(void)x;
	(void)w;
	(void)h;
	if (n_recs)
		return;
	wb_card(48, y + 40, 624, 160, 4, 0, 0);
	icon(&r_file, 360 - r_file.w / 2, y + 74 - r_file.h / 2, WB_COLOR_TEXT_MID, 255);
	text_centre(&f_ui22, 360, y + 96, "No recordings yet", WB_COLOR_TEXT_HI);
	{
		const char *a = "On the spectrum, ", *b = " starts one and stops it again.";
		int x0 = 360 - (text_w(&f_ui18, a, 0) + 18 + text_w(&f_ui18, b, 0)) / 2;

		x0 = text(&f_ui18, x0, y + 136, a, WB_COLOR_TEXT_MID, 0);
		icon(&kc_cross, x0 + 3, y + 136 + 5, WB_COLOR_KEY_CROSS, 255);
		text(&f_ui18, x0 + 18, y + 136, b, WB_COLOR_TEXT_MID, 0);
	}
}

static void update_list(wos_screen *s)
{
	s->n = n_recs;
	s->actions = n_recs ? rec_keys : 0;
	s->title_right = n_recs ? recs_right : 0;
	s->paint = n_recs ? 0 : paint_no_recordings;
	s->menu = n_recs ? rec_menu : 0;
}

static wos_screen list_screen = {
	.kind = WOS_LIST,
	.eyebrow = "SDRUNK ›",
	.title = "Recordings",
	.about = "A recording keeps the waterfall over time, so you can look again at what sent, where and when: "
		 "a neighbour's Wi-Fi at night, a device that only wakes now and then.",
	.notes = rec_notes,
	.actions = rec_keys,
	.row = rec_row_of,
	.choose = rec_play,
	.update = update_list,
};

static void open_recordings(int arg)
{
	(void)arg;
	load_recordings();
	list_screen.focus = 0;
	wos_push(&list_screen);
}

/* ---- playback ---------------------------------------------------------------- */

/* The rows up to r into the playback view: the waterfall as it looked then. */
static void play_seek(int r)
{
	struct rec_row row;
	int first;

	if (r < 0)
		r = 0;
	if (pinfo.rows && r >= (int)pinfo.rows)
		r = pinfo.rows - 1;
	first = r - VIEW_ROWS + 1 < 0 ? 0 : r - VIEW_ROWS + 1;
	memset(play.peak, 0, sizeof(play.peak));
	play.wf_n = 0;
	play.wf_head = 0;
	for (int i = first; i <= r; i++) {
		if (rec_read_row(pfd, i, &row))
			break;
		play.wf_head = (play.wf_head + 1) % VIEW_ROWS;
		memcpy(play.wf[play.wf_head], row.cols, VIEW_COLS);
		play.wf_ms_at[play.wf_head] = row.ms;
		if (play.wf_n < VIEW_ROWS)
			play.wf_n++;
		view_floor(&play, row.cols);
		for (int c = 0; c < VIEW_COLS; c++) {
			if (row.cols[c] > play.peak[c])
				play.peak[c] = row.cols[c];
			play.live[c] = row.cols[c] * 16;
		}
	}
	prow = r;
	pcur_ms = play.wf_n ? play.wf_ms_at[play.wf_head] : 0;
	pms_at = wos_ms();
	play.gen++;
	play.wf_gen++;
}

static void playback_step(void)
{
	struct rec_row cur, next;
	uint32_t now = wos_ms();

	if (!pplaying || pfd < 0 || prow + 1 >= (int)pinfo.rows)
		return;
	if (rec_read_row(pfd, prow, &cur) || rec_read_row(pfd, prow + 1, &next))
		return;
	/* as fast as it was recorded */
	while (now - pms_at >= next.ms - cur.ms) {
		pms_at += next.ms - cur.ms;
		play.wf_head = (play.wf_head + 1) % VIEW_ROWS;
		memcpy(play.wf[play.wf_head], next.cols, VIEW_COLS);
		play.wf_ms_at[play.wf_head] = next.ms;
		if (play.wf_n < VIEW_ROWS)
			play.wf_n++;
		view_floor(&play, next.cols);
		for (int c = 0; c < VIEW_COLS; c++) {
			if (next.cols[c] > play.peak[c])
				play.peak[c] = next.cols[c];
			play.live[c] = next.cols[c] * 16;
		}
		play.wf_gen++;
		prow++;
		pcur_ms = next.ms;
		if (prow + 1 >= (int)pinfo.rows) {
			pplaying = 0;
			break;
		}
		cur = next;
		if (rec_read_row(pfd, prow + 1, &next))
			break;
	}
}

static void play_toggle(int arg)
{
	(void)arg;
	if (!pplaying && prow + 1 >= (int)pinfo.rows)
		play_seek(0);
	pplaying = !pplaying;
	pms_at = wos_ms();
}

static int key_play(int code, int ch)
{
	int lo = pinfo.lo + (int)((long long)(pinfo.hi - pinfo.lo) * pz0 / VIEW_COLS);
	int hi = lo + ((pinfo.hi - pinfo.lo) >> pzoom);

	(void)ch;
	if ((code == WOS_KEY_LEFT || code == WOS_KEY_RIGHT) && (wos.mods & WOS_FN)) {
		/* 5 s back or on: the row nearest that time */
		struct rec_row r;
		int target, i = prow;

		if (rec_read_row(pfd, prow, &r))
			return 1;
		target = (int)r.ms + (code == WOS_KEY_LEFT ? -5000 : 5000);
		while (code == WOS_KEY_LEFT && i > 0 && !rec_read_row(pfd, i - 1, &r) && (int)r.ms >= target)
			i--;
		while (code == WOS_KEY_RIGHT && i + 1 < (int)pinfo.rows && !rec_read_row(pfd, i + 1, &r) &&
		       (int)r.ms <= target)
			i++;
		play_seek(i);
		return 1;
	}
	switch (code) {
	case WOS_KEY_LEFT:
	case WOS_KEY_RIGHT:
		move_marker(&play, lo, hi, (code == WOS_KEY_LEFT ? -1 : 1) * step_for(code));
		return 1;
	case WOS_KEY_UP:
	case WOS_KEY_DOWN:
		/* zoom into what was recorded, around the marker */
		if (code == WOS_KEY_UP ? pzoom < 2 : pzoom > 0) {
			int span = pinfo.hi - pinfo.lo, mcol;

			pzoom += code == WOS_KEY_UP ? 1 : -1;
			mcol = (int)((long long)(play.marker_khz - pinfo.lo) * VIEW_COLS / span);
			pz0 = mcol - (VIEW_COLS >> pzoom) / 2;
			if (pz0 < 0)
				pz0 = 0;
			if (pz0 > VIEW_COLS - (VIEW_COLS >> pzoom))
				pz0 = VIEW_COLS - (VIEW_COLS >> pzoom);
			play.gen++;
		}
		return 1;
	case WOS_KEY_ENTER:	/* centre the zoomed part on the marker */
		if (pzoom) {
			int mcol = (int)((long long)(play.marker_khz - pinfo.lo) * VIEW_COLS / (pinfo.hi - pinfo.lo));

			pz0 = mcol - (VIEW_COLS >> pzoom) / 2;
			pz0 = pz0 < 0 ? 0 : pz0 > VIEW_COLS - (VIEW_COLS >> pzoom) ? VIEW_COLS - (VIEW_COLS >> pzoom) : pz0;
		}
		return 1;
	}
	return 0;
}

static char play_eyebrow[48];

static wos_action play_keys[] = {
	{ WOS_KEY_ENTER, "center", "Center the zoomed view on the marker" },
	{ WOS_KEY_MAIN, a_play, "Pause or play", play_toggle },
	{ WOS_KEY_LEFTRIGHT, 0, "Move the marker; with Fn: 5 s back or on" },
	{ WOS_KEY_UPDOWN, 0, "Zoom in or out" },
	{ 0 }
};

static const struct help_note play_notes[] = {
	{ "YOU ARE LOOKING AT A RECORDING", "The waterfall as it was recorded, newest on top; the line is the "
					    "moment the bar below the waterfall points at. It plays at the speed it "
					    "was recorded; Fn with left or right goes 5 s back or on." },
	SEEING_NOTES,
	{ 0 }
};

static void update_play(wos_screen *s)
{
	char when[24], *p;

	strcpy(a_play, pplaying ? "pause" : "play");
	p = s_add(play_eyebrow, play_eyebrow + sizeof(play_eyebrow), "RECORDING › ");
	rec_when(pinfo.start, when, sizeof(when));
	for (char *c = when; *c; c++)
		if (*c >= 'a' && *c <= 'z')
			*c -= 32;
	s_add(p, play_eyebrow + sizeof(play_eyebrow), when);
	strcpy(eyebrow_text, play_eyebrow);
	s->eyebrow = eyebrow_text;
}

static wos_screen play_screen = {
	.kind = WOS_CANVAS,
	.title = "Recording",
	.about = "A recording played back: the same screen as live, without the radio.",
	.notes = play_notes,
	.actions = play_keys,
	.esc = "back",
	.update = update_play,
	.paint = paint_play,
	.key = key_play,
};

/* 0 when it can be played */
static int load_playback(const struct rec_info *i)
{
	if (pfd >= 0)
		close(pfd);
	pinfo = *i;
	pfd = open(pinfo.path, O_RDONLY);
	if (pfd < 0 || !pinfo.rows || pinfo.hi <= pinfo.lo) {
		if (pfd >= 0)
			close(pfd);
		pfd = -1;
		wos_message("This recording is empty or damaged.");
		return -1;
	}
	view_init(&play);
	play.marker_khz = (pinfo.lo + pinfo.hi) / 2;
	pzoom = pz0 = 0;
	play_seek(0);
	pplaying = 1;
	return 0;
}

static void open_playback(const struct rec_info *i)
{
	if (!load_playback(i))
		wos_push(&play_screen);
}

/* ---- I/Q bursts ---------------------------------------------------------------- */

static struct iq_info iqs[IQ_MAX_LIST];
static int n_iqs;
static char iq_label[IQ_MAX_LIST][32], iq_sub[IQ_MAX_LIST][80], iq_size[IQ_MAX_LIST][16];
static char iqs_right[24];

/* "1.02 ms" or "312.5 µs", from tenths of a microsecond */
static char *dur_text(char *p, char *end, long us10)
{
	if (us10 >= 10000) {
		long h = (us10 + 50) / 100;	/* hundredths of a ms */

		p = s_int(p, end, h / 100);
		p = s_add(p, end, (char[]){ '.', '0' + h / 10 % 10, '0' + h % 10, 0 });
		return s_add(p, end, " ms");
	}
	p = s_tenths(p, end, (int)us10);
	return s_add(p, end, " µs");
}

/* "9 Dec, 00:43:05" from a name such as 20261209-004305 (or -2 after it); 0 if it is not one */
static int stamp_label(const char *name, char *buf, int size)
{
	char *p = buf, *end = buf + size;
	int mon;

	for (int i = 0; i < 15; i++)
		if (i == 8 ? name[i] != '-' : name[i] < '0' || name[i] > '9')
			return 0;
	if (name[15] && name[15] != '-')
		return 0;
	mon = (name[4] - '0') * 10 + name[5] - '0';
	if (mon < 1 || mon > 12)
		return 0;
	p = s_int(p, end, (name[6] - '0') * 10 + name[7] - '0');
	p = s_add(p, end, " ");
	p = s_add(p, end, (const char *const[]){ "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep",
						 "Oct", "Nov", "Dec" }[mon - 1]);
	p = s_add(p, end, ", ");
	s_add(p, end, (char[]){ name[9], name[10], ':', name[11], name[12], ':', name[13], name[14], 0 });
	return 1;
}

static void load_bursts(void)
{
	char dir[200];

	n_iqs = data_dir("iq", dir, sizeof(dir)) ? iq_list(dir, iqs, IQ_MAX_LIST) : 0;
	for (int i = 0; i < n_iqs; i++) {
		char *p = iq_sub[i], *end = p + sizeof(iq_sub[i]), f[16];
		const struct iq_info *b = &iqs[i];

		if (!stamp_label(b->name, iq_label[i], sizeof(iq_label[i])))
			s_add(iq_label[i], iq_label[i] + sizeof(iq_label[i]), b->name);
		*p = 0;
		if (b->mhz) {
			p = s_add(p, end, view_mhz_text(b->mhz * 1000, f, sizeof(f), 0));
			p = s_add(p, end, " MHz · ");
		}
		p = s_int(p, end, b->rate_hz / 1000000);
		p = s_add(p, end, " MS/s · ");
		p = dur_text(p, end, (long)((long long)b->samples * 10000000 / b->rate_hz));
		if (b->mark_len) {
			p = s_add(p, end, " · burst ");
			dur_text(p, end, (long)((long long)b->mark_len * 10000000 / b->rate_hz));
		}
		p = s_int(iq_size[i], iq_size[i] + 16, (b->bytes + 1023) / 1024);
		s_add(p, iq_size[i] + 16, " KB");
	}
	s_int(iqs_right, iqs_right + sizeof(iqs_right), n_iqs);
	s_add(iqs_right + strlen(iqs_right), iqs_right + sizeof(iqs_right), n_iqs == 1 ? " burst" : " bursts");
}

static void iq_row_of(int i, wos_row *r)
{
	memset(r, 0, sizeof(*r));
	r->label = iq_label[i];
	r->sub = iq_sub[i];
	r->value = iq_size[i];
	r->icon = &r_file;
	r->kind = WOS_ROW_PLAIN;
}

static void open_burst(const struct iq_info *i);

static void iq_open_at(int i)
{
	if (i >= 0 && i < n_iqs)
		open_burst(&iqs[i]);
}

static struct iq_info iq_deleting;

static void iq_delete_done(int choice)
{
	if (choice != 1)
		return;
	if (iq_delete(&iq_deleting))
		wos_message("The card did not delete it.");
	else
		wos_message("Burst deleted");
	load_bursts();
	if (iqlist_screen.focus >= n_iqs && n_iqs)
		iqlist_screen.focus = n_iqs - 1;
	if (wos_top() == &burst_screen)
		wos_pop();
}

static void iq_delete_ask(const struct iq_info *b, const char *what)
{
	static char body[128];
	char *p = s_add(body, body + sizeof(body), what);

	iq_deleting = *b;
	s_add(p, body + sizeof(body), ". It cannot be brought back.");
	wos_ask("Delete this burst?", body, "Cancel|Delete", 0, 1, iq_delete_done);
}

static void iq_delete_at(int i)
{
	if (i >= 0 && i < n_iqs)
		iq_delete_ask(&iqs[i], iq_sub[i]);
}

static const wos_action iq_menu[] = {
	{ 1, "Open", 0, iq_open_at },
	{ 1, "Delete", 0, iq_delete_at, 0, WOS_SEP | WOS_DANGER },
	{ 0 }
};

static const wos_action iq_keys[] = {
	{ WOS_KEY_ENTER, "open", "Look at the burst over time" },
	{ 0 }
};

static const struct help_note iq_notes[] = {
	{ "WHAT IT KEEPS", "The radio signal itself for a moment: 16,380 samples, 0.4 ms at 40 MS/s or 1 ms at "
			   "16 MS/s. Between bursts the radio is deaf." },
	{ "SAVING ONE", "On the spectrum, Options: Save I/Q burst keeps the next one, Catch bursts keeps only "
			"those in which a signal stands out." },
	{ "ON A COMPUTER", "In appdata/spurious/iq on the SD card: the .cs8 (signed bytes, I then Q) with its SigMF "
			   "description, for inspectrum, URH or GNU Radio." },
	{ 0 }
};

static void paint_no_bursts(int x, int y, int w, int h)
{
	(void)x;
	(void)w;
	(void)h;
	if (n_iqs)
		return;
	wb_card(48, y + 40, 624, 160, 4, 0, 0);
	icon(&r_file, 360 - r_file.w / 2, y + 74 - r_file.h / 2, WB_COLOR_TEXT_MID, 255);
	text_centre(&f_ui22, 360, y + 96, "No I/Q bursts yet", WB_COLOR_TEXT_HI);
	text_centre(&f_ui18, 360, y + 136, "On the spectrum, Options: Save I/Q burst or Catch bursts.",
		    WB_COLOR_TEXT_MID);
}

static void update_iqlist(wos_screen *s)
{
	s->n = n_iqs;
	s->actions = n_iqs ? iq_keys : 0;
	s->title_right = n_iqs ? iqs_right : 0;
	s->paint = n_iqs ? 0 : paint_no_bursts;
	s->menu = n_iqs ? iq_menu : 0;
}

static wos_screen iqlist_screen = {
	.kind = WOS_LIST,
	.eyebrow = "SDRUNK ›",
	.title = "I/Q bursts",
	.about = "A burst keeps the radio signal itself for up to a thousandth of a second, so a short "
		 "signal can be looked at closely: when it starts and stops, and on which frequency.",
	.notes = iq_notes,
	.actions = iq_keys,
	.row = iq_row_of,
	.choose = iq_open_at,
	.update = update_iqlist,
};

static void open_bursts(int arg)
{
	(void)arg;
	load_bursts();
	iqlist_screen.focus = 0;
	wos_push(&iqlist_screen);
}

/* ---- a burst over time -------------------------------------------------------------- */

static struct iqview bv;
static int8_t bbuf[2 * IQ_MAX_SAMPLES];
static struct iq_info binfo;
static int bdirty;
static char a_fft[12], burst_right[32];

/* the power's y: 0 dBFS at the top, -70 at the bottom */
static int env_y(int code)
{
	int y = SPEC_T + (VIEW_FS_CODE - code) * (SPEC_B - SPEC_T) / 140;

	return y < SPEC_T ? SPEC_T : y > SPEC_B ? SPEC_B : y;
}

static void paint_burst(int x, int y, int w, int h)
{
	static int ys[VIEW_COLS];
	char l[32], *p;
	int mcol, span = iq_span(&bv), step, c0, c1;
	long t0_us10, span_us10;

	(void)y;
	(void)h;
	if (bdirty) {
		iq_compute(&bv);
		bdirty = 0;
	}
	fill(0, WB_STATUS_BAR_H, W, CONTENT_B - WB_STATUS_BAR_H, WB_COLOR_VOID);
	mcol = iq_col(&bv, bv.marker);

	/* the header: the marker's time, the power there and the strongest frequency */
	eyebrow(24, 56, eyebrow_text);
	w = text_w(&f_ui28b, "1023.8 µs", 0);
	p = s_tenths(l, l + sizeof(l), (int)iq_tenths_us(&bv, bv.marker));
	s_add(p, l + sizeof(l), " µs");
	text_right(&f_ui28b, 24 + w, 74, l, WB_COLOR_TEXT_HI);
	x = 24 + w + 14;
	if (mcol >= 0 && mcol < VIEW_COLS) {
		int t = view_code_tenths(bv.env[mcol]), khz = iq_peak_khz(&bv, mcol);

		p = s_int(l, l + sizeof(l), (t - (t < 0 ? 5 : -5)) / 10);
		s_add(p, l + sizeof(l), " dBFS");
		x = text(&f_mono18, x, 84, l, WB_COLOR_TEXT_MID, 0) + 14;
		if (binfo.mhz) {
			view_mhz_text(binfo.mhz * 1000 + khz, l, sizeof(l), 2);
		} else {	/* no description: from the centre */
			p = s_add(l, l + sizeof(l), khz < 0 ? "-" : "+");
			view_mhz_text(khz < 0 ? -khz : khz, p, l + sizeof(l) - p, 2);
		}
		s_add(l + strlen(l), l + sizeof(l), " MHz");
		text(&f_ui18, x, 83, l, WB_COLOR_TEXT_MID, 0);
	}
	w = text_w(&f_mono14, "I/Q", 18) + 12 + 20;
	x = 696 - w;
	box(x, 66, w, 30, 4, WB_COLOR_VOID, 0, WB_COLOR_CYAN, 1, 0);
	box(x + 12, 77, 8, 8, 4, WB_COLOR_CYAN, 255, 0, 0, 0);
	text(&f_mono14, x + 26, 73, "I/Q", WB_COLOR_CYAN, 18);
	text_right(&f_mono18, x - 12, 70, burst_right, WB_COLOR_TEXT_MID);

	/* the power over time, the burst behind it */
	text(&f_mono13, 24, 176 - 14, "dBFS", WB_COLOR_PLACEHOLDER, 0);
	for (int db = -10; db >= -60; db -= 10) {
		int yy = env_y(VIEW_FS_CODE + 2 * db);

		for (int xx = PX0; xx < 696; xx += 6)
			fill(xx, yy, 2, 1, WB_COLOR_LINE);
		s_int(l, l + sizeof(l), db);
		text_right(&f_mono14, 56, yy + 5 - 15, l, WB_COLOR_PLACEHOLDER);
	}
	if (bv.burst_len) {
		c0 = iq_col(&bv, bv.burst_start);
		c1 = iq_col(&bv, bv.burst_start + bv.burst_len);
		c0 = c0 < 0 ? 0 : c0;
		c1 = c1 > VIEW_COLS ? VIEW_COLS : c1;
		if (c1 > c0)
			box(PX0 + c0, SPEC_T, c1 - c0, SPEC_B - SPEC_T, 0, WB_COLOR_PINK, 36, 0, 0, 0);
	}
	for (int c = 0; c < VIEW_COLS; c++)
		ys[c] = env_y(bv.env[c]);
	trace(ys, WB_COLOR_CYAN, 255, 1);

	/* the time along the axis: about every 1/5 of what is shown, a round number of µs */
	fill(PX0, AXIS_Y, VIEW_COLS, 1, 0x4F4F5F);
	t0_us10 = iq_tenths_us(&bv, bv.t0);
	span_us10 = iq_tenths_us(&bv, span);
	{
		static const int steps[] = { 10, 20, 50, 100, 200, 500, 1000, 2000, 5000 };
		int k = 0;

		while (k < 8 && span_us10 / steps[k] > 6)
			k++;
		step = steps[k];
	}
	for (long t = (t0_us10 + step - 1) / step * step; t <= t0_us10 + span_us10; t += step) {
		int xx = PX0 + iq_col(&bv, (int)((long long)t * bv.rate_hz / 10000000));

		if (xx < PX0 || xx >= PX0 + VIEW_COLS)
			continue;
		fill(xx, AXIS_Y, 1, 6, 0x7A7A88);
		s_int(l, l + sizeof(l), t / 10);
		if (xx + text_w(&f_mono14, l, 0) / 2 < 696 - text_w(&f_mono13, "µs", 0) - 8)
			text_centre(&f_mono14, xx, 364 - 15, l, WB_COLOR_TEXT_MID);
	}
	text_right(&f_mono13, 696, 364 - 14, "µs", WB_COLOR_PLACEHOLDER);

	/* the spectrogram: the frequency up, its MHz on the left */
	{
		int half = bv.rate_hz / 2000000, mid = binfo.mhz;
		int at[3] = { WF_T + 14, WF_T + IQ_ROWS / 2 + 5, WF_B - 4 }, f[3] = { mid + half, mid, mid - half };

		for (int i = 0; i < 3; i++) {
			p = l;
			if (!binfo.mhz && f[i] > 0)
				p = s_add(p, l + sizeof(l), "+");
			s_int(p, l + sizeof(l), f[i]);
			text_right(&f_mono14, 56, at[i] - 15, l, WB_COLOR_PLACEHOLDER);
		}
	}
	if (wb_rec) {	/* recorded as what decides it, not as its pixels */
		int k[] = { 0x4951, (int)bv.gen, bv.floor, bv.fft, bv.zoom, bv.t0 };

		wb_rec_rows(WF_T, WF_B, k, sizeof(k));
	} else {
		const uint16_t *L = lut + 256 - bv.floor;

		for (int yy = WF_T > fb_y0 ? WF_T : fb_y0; yy < WF_B && yy < fb_y1; yy++) {
			const uint8_t *row = bv.img[yy - WF_T];
			uint16_t *d = &fb[yy * W + PX0];

			for (int c = 0; c < VIEW_COLS; c++)
				d[c] = L[row[c]];
		}
	}

	/* the marker */
	if (mcol >= 0 && mcol < VIEW_COLS) {
		for (int yy = SPEC_T; yy < WF_B; yy++)
			put(PX0 + mcol, yy, WB_COLOR_CYAN, 217);
		for (int r = 0; r < 7; r++)
			fill(PX0 + mcol - 6 + r, SPEC_T + r, 13 - 2 * r, 1, WB_COLOR_CYAN);
	}

	/* the whole burst below: what is shown in cyan, the burst found in pink */
	box(PX0, TIMELINE_Y, VIEW_COLS, 4, 2, 0xFFFFFF, 36, 0, 0, 0);
	if (bv.burst_len) {
		c0 = (int)((long long)bv.burst_start * VIEW_COLS / bv.n);
		c1 = (int)((long long)(bv.burst_start + bv.burst_len) * VIEW_COLS / bv.n);
		box(PX0 + c0, TIMELINE_Y, c1 - c0 > 2 ? c1 - c0 : 2, 4, 2, WB_COLOR_PINK, 255, 0, 0, 0);
	}
	c0 = (int)((long long)bv.t0 * VIEW_COLS / bv.n);
	c1 = (int)((long long)(bv.t0 + span) * VIEW_COLS / bv.n);
	box(PX0 + c0, TIMELINE_Y - 2, c1 - c0 > 4 ? c1 - c0 : 4, 8, 3, WB_COLOR_CYAN, 90, WB_COLOR_CYAN, 1, 0);
	c0 = (int)((long long)bv.marker * VIEW_COLS / bv.n);
	box(PX0 + c0 - 5, TIMELINE_Y - 3, 10, 10, 5, WB_COLOR_TEXT_HI, 255, WB_COLOR_CYAN, 2, 0);
}

static int key_burst(int code, int ch)
{
	int t0 = bv.t0, z = bv.zoom;

	(void)ch;
	switch (code) {
	case WOS_KEY_LEFT:
	case WOS_KEY_RIGHT:
		iq_move(&bv, (code == WOS_KEY_LEFT ? -1 : 1) * step_for(code));
		break;
	case WOS_KEY_UP:
	case WOS_KEY_DOWN:
		iq_zoom(&bv, code == WOS_KEY_UP ? 1 : -1);
		break;
	case WOS_KEY_ENTER:
		iq_center(&bv);
		break;
	default:
		return 0;
	}
	if (bv.t0 != t0 || bv.zoom != z)
		bdirty = 1;
	return 1;
}

static void fft_next(int arg)
{
	(void)arg;
	bv.fft = bv.fft >= IQ_FFT_MAX ? IQ_FFT_MIN : bv.fft * 2;
	bdirty = 1;
}

static void to_burst(int arg)
{
	(void)arg;
	if (!bv.burst_len) {
		wos_message("Nothing stands out from the noise in this burst.");
		return;
	}
	iq_show_burst(&bv);
	bdirty = 1;
}

static void burst_delete(int arg)
{
	(void)arg;
	iq_delete_ask(&binfo, binfo.name);
}

static const wos_action burst_menu[] = {
	{ 1, "Delete", 0, burst_delete, 0, WOS_DANGER },
	{ 0 }
};

static void open_burst_menu(int arg)
{
	(void)arg;
	burst_screen.menu = burst_menu;
	wos_open_menu(&burst_screen);
}

static wos_action burst_keys[] = {
	{ WOS_KEY_ENTER, "center", "Center the view on the marker" },
	{ WOS_KEY_OPTIONS, "options", "Options: delete", open_burst_menu },
	{ WOS_KEY_MAIN, a_fft, "The FFT's size: smaller is sharper in time, larger in frequency", fft_next },
	{ WOS_KEY_SECOND, "burst", "Show the burst that stands out", to_burst },
	{ WOS_KEY_LEFTRIGHT, 0, "Move the marker in time" },
	{ WOS_KEY_UPDOWN, 0, "Zoom in or out in time" },
	{ 0 }
};

static const struct help_note burst_notes[] = {
	{ "THE LINE", "The power over time, left to right. The pink band is where a signal stands out from the "
		      "noise." },
	{ "BELOW IT", "Time left to right, frequency up: brighter is stronger. A Bluetooth packet is a short "
		      "stripe about 1 MHz high; Wi-Fi a block about 20 MHz high." },
	{ "THE TOP", "The marker's time from the start, the power there and the strongest frequency at that "
		     "moment." },
	{ "ZOOMING", "Up and down zoom in time around the marker, down to 256 samples. The bar at the bottom "
		     "shows which part of the burst is on screen." },
	{ "FFT", "The triangle key: a small FFT shows quick changes, a large one tells frequencies close "
		 "together apart." },
	{ 0 }
};

static void update_burst(wos_screen *s)
{
	char when[32], *p;

	if (wos.pop != WOS_POP_MENU)
		s->menu = 0;
	s_int(s_add(a_fft, a_fft + sizeof(a_fft), "fft "), a_fft + sizeof(a_fft), bv.fft);
	p = s_int(burst_right, burst_right + sizeof(burst_right), bv.rate_hz / 1000000);
	s_add(p, burst_right + sizeof(burst_right), " MS/s");
	p = s_add(eyebrow_text, eyebrow_text + sizeof(eyebrow_text), "I/Q BURST › ");
	if (!stamp_label(binfo.name, when, sizeof(when)))
		s_add(when, when + sizeof(when), binfo.name);
	for (char *c = when; *c; c++)
		if (*c >= 'a' && *c <= 'z')
			*c -= 32;
	s_add(p, eyebrow_text + sizeof(eyebrow_text), when);
	s->eyebrow = eyebrow_text;
}

static void burst_row(int i, wos_row *r)
{
	(void)i;
	memset(r, 0, sizeof(*r));
	r->label = "Burst";
}

static wos_screen burst_screen = {
	.kind = WOS_CANVAS,
	.title = "Burst",
	.about = "An I/Q burst over time: its power along the top, its frequencies below, zoomable to the "
		 "microsecond.",
	.notes = burst_notes,
	.actions = burst_keys,
	.esc = "back",
	.update = update_burst,
	.row = burst_row,
	.paint = paint_burst,
	.key = key_burst,
};

/* 0 when it can be shown */
static int load_burst(const struct iq_info *i)
{
	int n = iq_read(i, bbuf, IQ_MAX_SAMPLES);

	if (n < IQ_SPAN_MIN) {
		wos_message("This burst is empty or damaged.");
		return -1;
	}
	binfo = *i;
	if (!bv.fft)
		bv.fft = 128;
	iq_open(&bv, bbuf, n, i->rate_hz, catch_db());
	if (i->mark_len > 0 && i->mark_start + i->mark_len <= n) {	/* what was found when it was caught */
		bv.burst_start = i->mark_start;
		bv.burst_len = i->mark_len;
		iq_show_burst(&bv);
	}
	bdirty = 1;
	return 0;
}

static void open_burst(const struct iq_info *i)
{
	if (!load_burst(i))
		wos_push(&burst_screen);
}

/* ---- the app's life ----------------------------------------------------------- */

static void suspend(void)
{
	/* paused: the radio goes back, a recording is kept (D4) */
	rec_stop(1);
	catching = 0;
	if (eng.state != ENG_OFF)
		eng_stop(&eng);
	holding = 0;
}

static void resume(void)
{
	/* the radio went back at the pause: ask again before it goes off (B5) */
	if (mode == M_LIVE || mode == M_STARTING)
		ask_first();
	if (saved_note[0] && mode != M_ASK) {	/* else after the question */
		wos_message(saved_note);
		saved_note[0] = 0;
	}
}

static void quit(void)
{
	rec_stop(1);
	if (eng.state != ENG_OFF)
		eng_stop(&eng);
	if (pfd >= 0)
		close(pfd);
}

int main(int argc, char **argv)
{
	static const wos_app app = {
		.name = "SDRunk",
		.about = "The 2.4 GHz band as a spectrum and a waterfall, from the badge's own radio chip.",
		.settings = settings,
		.keep_on = 1,
		.tick = app_tick,
		.tick_ms = 40,
		.quit = quit,
		.suspend = suspend,
		.resume = resume,
	};

	make_lut();
	make_chans();
	view_init(&live);
	eng_init(&eng);
	eng.frame = on_frame;
	eng.iq_done = on_iq;
	eng.changed = on_state;
	eng.log = on_log;
	configure();
	/* Files opens a recording with the app: played without the radio */
	if (argc > 1 && strlen(argv[1]) > 5 && !strcmp(argv[1] + strlen(argv[1]) - 5, ".spur")) {
		struct rec_info i;

		if (!rec_info_of(argv[1], &i) && !load_playback(&i)) {
			play_screen.esc = "close";
			return wos_run(&app, &play_screen);
		}
	}
	/* and a burst, shown over time */
	if (argc > 1 && strlen(argv[1]) > 4 && !strcmp(argv[1] + strlen(argv[1]) - 4, ".cs8")) {
		struct iq_info i;

		if (!iq_info_of(argv[1], &i) && !load_burst(&i)) {
			burst_screen.esc = "close";
			return wos_run(&app, &burst_screen);
		}
	}
	return wos_run(&app, &spectrum_screen);
}
