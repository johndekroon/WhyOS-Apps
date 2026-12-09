/* SPDX-License-Identifier: MIT */
/*
 * SDRunk's side of the radio (README.md): sdrd's socket, then ESP-SDR's
 * serial protocol on the C6 (WhyOS docs/SDR.md). It asks for spectra in
 * short runs, one tuning after another, and hands each frame to the app;
 * a change (a tuning, the gain) takes effect at the next run. No drawing.
 */
#pragma once
#include <stdint.h>

enum {
	ENG_OFF,		/* not connected */
	ENG_STARTING,		/* sdrd switches the C6 */
	ENG_RUNNING,		/* spectra come */
	ENG_FAILED,		/* eng.why says what; the C6 is back with esp-hosted or on its way */
};

#define ENG_IQ_SAMPLES	16380
#define ENG_MAX_BINS	2048
#define ENG_TUNINGS	3

struct eng_cfg {
	int mhz[ENG_TUNINGS], n_tunings;
	int rate_code;		/* ESP-SDR's: 0 80, 1 40, 6 16 MS/s */
	int bins;		/* 256 .. 2048 */
	int gain;		/* -1 automatic, else the gain table's step */
	int fix_gain;		/* the band: fix the lowest automatic gain of the tunings (D10) */
	int dc;			/* the C6 suppresses the centre spike */
	int run_ms;		/* each SPEC run */
	int catch_iq;		/* an I/Q burst after every run (the burst catcher) */
};

struct engine {
	int fd;
	int state;
	char why[80];			/* ENG_FAILED: for the user */
	struct eng_cfg cfg, sent;	/* wanted, and what the C6 has */
	int have_sent;
	int synced;			/* our SYNC came back: the line is clean */
	int specms_sent;
	int lost;			/* replies lost on the line since the last good run */
	int sync_tries;
	char sync_want[24];
	int freq_mhz;			/* the C6's tuning */
	int gain_sent;			/* -2 unknown, -1 hardware, else manual */
	int dc_sent;
	int gain_max;			/* from LIMITS? */
	int gain_seen;			/* the last frame's gain step */
	int fixed_gain;			/* the band's, -1 until found */
	int probe_min;			/* the lowest automatic gain seen while finding it */
	int probing;
	int next;			/* the tuning to run next */
	int bl[2], bl_sent[2];		/* backlights: wanted and told */
	int want_iq;
	int iq_tries;			/* the burst asked again after it was lost or damaged */
	int iq_rate;			/* the burst's sample rate, in Hz */
	/* parser */
	int expect;			/* what the reply in flight is */
	int run_mhz, run_rate, run_bins;	/* the SPEC run in flight */
	uint8_t in[16384];
	int in_n;
	int data_left;			/* DATA: bytes still to come */
	uint32_t data_crc;
	uint8_t iq[ENG_IQ_SAMPLES * 2];
	int iq_n;
	uint32_t last_rx_ms, asked_ms, started_ms;
	char last_cmd[40];		/* the command in flight, for the log */
	/* counters, for the log */
	int frames, bad_frames, runs;
	/* the app's */
	void *ctx;
	void (*frame)(void *ctx, int mhz, int rate_hz, int n, const uint8_t *bins, int gain);
	void (*iq_done)(void *ctx, const uint8_t *iq, int samples, int mhz, int rate_hz, int gain);
	void (*changed)(void *ctx);	/* the state */
	void (*log)(void *ctx, const char *line);
};

void eng_init(struct engine *e);
/* Connect to sdrd (path: its socket); 0, or -1 with eng.why. */
int eng_start(struct engine *e, const char *path, uint32_t now_ms);
/* Let go: sdrd gives the C6 back. */
void eng_stop(struct engine *e);
/* Read what came, act on it, send what is next. Call often. */
void eng_poll(struct engine *e, uint32_t now_ms);
void eng_configure(struct engine *e, const struct eng_cfg *cfg);
void eng_ask_iq(struct engine *e);
void eng_backlight(struct engine *e, int display, int keyboard);
/* The sample rate of a rate code, in Hz. */
int eng_rate_hz(int code);

/* the parser, alone, for the tests: feed bytes as they come */
void eng_feed(struct engine *e, const uint8_t *p, int n, uint32_t now_ms);
uint32_t eng_crc32(uint32_t crc, const uint8_t *p, int n);
