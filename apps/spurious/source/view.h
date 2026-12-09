/* SPDX-License-Identifier: MIT */
/*
 * What SDRunk shows, without drawing it (README.md): the span on screen,
 * the spectra the C6 sends folded into the 632 columns of the plot, the
 * line (smoothed), the peak, the waterfall's rows, the marker and the
 * channel it is on. Integer only: apps are soft-float.
 *
 * Levels are the C6's codes: 20 log10 of the FFT power, so a code is 0.5 dB
 * (ESP-SDR, docs/spectrum.md). VIEW_FS_CODE is 0 dBFS: a full-scale tone
 * through the Hann window (derived from ESP-SDR's scaling, not measured).
 */
#pragma once
#include <stdint.h>

#define VIEW_COLS	632	/* the plot, x 64..696 */
#define VIEW_ROWS	276	/* the waterfall, y 376..652, a row per pixel */
#define VIEW_FS_CODE	169
#define VIEW_SMOOTH_MAX	8

/* the band view (three tunings), 40 and 20 MHz at 40 MS/s, 10 and 5 MHz at 16 MS/s */
enum { SPAN_BAND, SPAN_40, SPAN_20, SPAN_10, SPAN_5, SPAN_N };
enum { MARKS_WIFI, MARKS_BLE, MARKS_ZIGBEE, MARKS_NONE };

#define BAND_LO_KHZ	2400000
#define BAND_HI_KHZ	2484000
#define TUNE_MIN_MHZ	1900
#define TUNE_MAX_MHZ	2850
#define BAND_TUNINGS	3

struct view {
	int span;
	int center_mhz;			/* SPAN_40 and SPAN_20 */
	int marker_khz;
	int smooth;			/* 1, 2, 4, 8 frames */
	int wf_ms;			/* how far back the waterfall reaches */
	int dc_hidden;			/* the C6 suppresses the centre spike */
	int16_t live[VIEW_COLS];	/* the line, in codes x 16 (smoothed); -1: nothing yet */
	uint8_t peak[VIEW_COLS];	/* the highest since the start, 0: nothing */
	uint8_t latest[VIEW_COLS];	/* the newest value of each column */
	uint8_t acc[VIEW_COLS];		/* the row being gathered: highest since the last row */
	uint8_t acc_has[VIEW_COLS];
	uint8_t dc_col[VIEW_COLS];	/* columns of a tuned centre, when the spike is shown */
	uint8_t wf[VIEW_ROWS][VIEW_COLS];	/* the waterfall, wf[wf_head] newest */
	uint32_t wf_ms_at[VIEW_ROWS];	/* when each row was made */
	int wf_head, wf_n;
	uint32_t last_row_ms;
	uint32_t gen;			/* bumps when anything shown changes */
	uint32_t wf_gen;		/* bumps when the waterfall moves */
	int frames;			/* since the view started */
	int floor;			/* the noise floor, a code: the waterfall's dark (view_floor) */
	int floor64;			/* the same in 64ths, as it moves */
};

/* The span shown: [lo, hi) in kHz. */
void view_range(const struct view *v, int *lo_khz, int *hi_khz);
/* The tunings this span needs, their centres in MHz; returns how many. */
int view_tunings(const struct view *v, int mhz[BAND_TUNINGS]);
/* The sample rate a span is captured at, in Hz: 16 MS/s when it fits, for finer bins. */
int view_rate_hz(const struct view *v);
/* How far from its centre a tuning's bins are used, in kHz. */
int view_usable_khz(const struct view *v, int rate_hz);

void view_init(struct view *v);
/* A new span or centre: the plot starts empty (the waterfall too). */
void view_reset(struct view *v);
void view_clear(struct view *v);	/* the waterfall and the peak */

/*
 * One spectrum from the C6: n bins in natural FFT order (DC first) of a
 * tuning at centre_mhz sampled at rate_hz. now_ms is the app's clock.
 */
void view_frame(struct view *v, int centre_mhz, int rate_hz, int n, const uint8_t *bins, uint32_t now_ms);
/* Time passes: a waterfall row when one is due and something came. 1 if a row was made. */
int view_tick(struct view *v, uint32_t now_ms);

/* A row's noise floor (its fifth quantile) into v->floor, smoothed: the waterfall's
 * colours start there, whatever the gain. */
void view_floor(struct view *v, const uint8_t *row);

/* the column of a frequency (-1 left of the plot, VIEW_COLS right of it) and back */
int view_col(const struct view *v, int khz);
int view_khz(const struct view *v, int col);

/* The line's level at a column in tenths of dBFS (INT32_MIN: nothing). */
int view_level_tenths(const struct view *v, int col);
/* a code in tenths of dBFS */
static inline int view_code_tenths(int code)
{
	return (code - VIEW_FS_CODE) * 5;
}

/* The channel a frequency is on, for the header ("Wi-Fi 6", "BLE 38",
 * "Zigbee 15"), or "" */
const char *view_channel(int marks, int khz, char *buf, int size);
/* The channel labels of a kind within [lo, hi): the i-th's centre and label; 0 past the last. */
int view_mark(int marks, int i, int *khz, char *label, int size, int *strong);

/* Waterfall row r (0 the newest), or 0 past the last. */
static inline const uint8_t *view_row(const struct view *v, int r)
{
	if (r < 0 || r >= v->wf_n)
		return 0;
	return v->wf[(v->wf_head - r + VIEW_ROWS) % VIEW_ROWS];
}

/* "2 437.0" (MHz with a space between thousands; decimals 0, 1 or 2) */
char *view_mhz_text(int khz, char *buf, int size, int decimals);
