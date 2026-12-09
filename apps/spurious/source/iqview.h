/* SPDX-License-Identifier: MIT */
/*
 * An I/Q burst over time, without drawing it (README.md): its power along
 * the time, a spectrogram (time across, frequency up), and where a burst
 * stands out from the noise. Integer only: apps are soft-float.
 *
 * Samples are I, Q pairs of signed bytes, Q the right way round (as in the
 * .cs8; the C6 sends -Q). Levels are codes as in view.h, 0.5 dB each, with
 * VIEW_FS_CODE for a full-scale tone (exact here: our own FFT's scaling).
 */
#pragma once
#include <stdint.h>
#include "view.h"

#define IQ_MAX_SAMPLES	16380
#define IQ_ROWS		VIEW_ROWS	/* the spectrogram's rows: the frequency, the highest on top */
#define IQ_FFT_MIN	32
#define IQ_FFT_MAX	512
#define IQ_SPAN_MIN	256		/* the shortest view, in samples */
#define IQ_BLOCK	64		/* iq_find's blocks, in samples */

struct iqview {
	const int8_t *iq;	/* I, Q */
	int n;			/* samples */
	int rate_hz;
	int fft;		/* IQ_FFT_MIN .. IQ_FFT_MAX, a power of two */
	int zoom, t0;		/* n >> zoom samples across, from t0 */
	int marker;		/* a sample */
	int burst_start, burst_len;	/* the burst iq_find found; 0 long: none */
	/* iq_compute's */
	uint8_t env[VIEW_COLS];		/* per column: its strongest sample, a code */
	int16_t peak_bin[VIEW_COLS];	/* per column: the strongest bin, from -fft/2 */
	uint8_t img[IQ_ROWS][VIEW_COLS];	/* the spectrogram, codes; img[0] the highest frequency */
	int floor;		/* the spectrogram's noise floor, a code */
	uint32_t gen;		/* bumps when it was computed again */
};

/* A burst to look at: the view on what iq_find finds in it (thr_db). */
void iq_open(struct iqview *v, const int8_t *iq, int n, int rate_hz, int thr_db);
/* the samples across the plot now, and the deepest zoom */
int iq_span(const struct iqview *v);
int iq_zoom_max(const struct iqview *v);
/* the column of a sample (may lie outside 0..VIEW_COLS-1), and a column's first sample */
int iq_col(const struct iqview *v, int s);
int iq_sample(const struct iqview *v, int c);
/* What the plot shows, for the view as it is now. */
void iq_compute(struct iqview *v);
/* zoom in (+1) or out (-1) around the marker */
void iq_zoom(struct iqview *v, int step);
/* the marker by cols columns (at least a sample); the view follows it */
void iq_move(struct iqview *v, int cols);
void iq_center(struct iqview *v);
/* the view on the burst iq_find found, or on all of it */
void iq_show_burst(struct iqview *v);
/* the strongest frequency at a column, in kHz from the centre */
int iq_peak_khz(const struct iqview *v, int c);
/* a sample's time in tenths of a microsecond */
long iq_tenths_us(const struct iqview *v, int s);

/*
 * Where a burst stands out by thr_db over the noise (the level a fifth of
 * the IQ_BLOCK blocks stay below): 1 with its start and length in samples
 * (from the first to the last block over it) and its height over the noise
 * in tenths of a dB; 0 when nothing does.
 */
int iq_find(const int8_t *iq, int n, int thr_db, int *start, int *len, int *over_tenths);

/* 20 log10 of a power in codes, with the power of full scale at 2^log2_fs */
int iq_code(uint64_t power, int log2_fs);
