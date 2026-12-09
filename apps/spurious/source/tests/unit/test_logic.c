// SPDX-License-Identifier: MIT
/* SDRunk's logic without its screen: the view, the parser, the files. */
#include "whyos/check.h"
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>
#include "../../view.h"
#include "../../engine.h"
#include "../../store.h"
#include "../../iqview.h"
#include <math.h>

static struct view v;

/* a spectrum of n bins at level `floor`, with `level` from lo to hi kHz off the centre */
static void spectrum(uint8_t *b, int n, int rate_khz, int floor, int lo, int hi, int level)
{
	for (int k = 0; k < n; k++) {
		int off = (k < n / 2 ? k : k - n) * rate_khz / n;

		b[k] = off >= lo && off < hi ? level : floor;
	}
}

CHECK_TEST(range_and_columns)
{
	int lo, hi, mhz[3];

	view_init(&v);
	view_range(&v, &lo, &hi);
	CHECK_EQ(lo, 2400000);
	CHECK_EQ(hi, 2484000);
	CHECK_EQ(view_tunings(&v, mhz), 3);
	CHECK_EQ(view_col(&v, 2400000), 0);
	CHECK_EQ(view_col(&v, 2442000), 316);
	CHECK_EQ(view_col(&v, 2399000), -1);
	CHECK_EQ(view_col(&v, 2490000), VIEW_COLS);
	v.span = SPAN_40;
	v.center_mhz = 2437;
	view_range(&v, &lo, &hi);
	CHECK_EQ(lo, 2417000);
	CHECK_EQ(hi, 2457000);
	CHECK_EQ(view_tunings(&v, mhz), 1);
	CHECK_EQ(mhz[0], 2437);
	/* a column and back: within a column's width */
	for (int c = 0; c < VIEW_COLS; c += 37)
		CHECK_EQ(view_col(&v, view_khz(&v, c)), c);
}

CHECK_TEST(a_signal_lands_in_its_columns)
{
	static uint8_t b[1024];

	view_init(&v);
	v.span = SPAN_40;
	v.center_mhz = 2437;
	v.smooth = 1;
	view_reset(&v);
	/* 2 MHz wide, 5 MHz above the centre: 2442 .. 2444 MHz */
	spectrum(b, 1024, 40000, 40, 5000, 7000, 120);
	view_frame(&v, 2437, 40000000, 1024, b, 0);
	CHECK_EQ(v.latest[view_col(&v, 2443000)], 120);
	CHECK_EQ(v.latest[view_col(&v, 2437500)], 40);
	CHECK_EQ(v.latest[view_col(&v, 2441000)], 40);
	CHECK_EQ(v.peak[view_col(&v, 2443000)], 120);
	CHECK_EQ(view_level_tenths(&v, view_col(&v, 2443000)), (120 - VIEW_FS_CODE) * 5);
	/* every column heard something: no gaps at 1024 bins over 632 columns */
	for (int c = 0; c < VIEW_COLS; c++)
		CHECK(v.live[c] >= 0);
}

CHECK_TEST(coarse_bins_fill_every_column)
{
	static uint8_t b[256];

	view_init(&v);
	v.span = SPAN_20;	/* 20 MHz of a 40 MS/s capture: 156 kHz bins, 32 kHz columns */
	v.center_mhz = 2440;
	view_reset(&v);
	spectrum(b, 256, 40000, 50, -100000, 100000, 50);
	view_frame(&v, 2440, 40000000, 256, b, 0);
	for (int c = 0; c < VIEW_COLS; c++)
		CHECK(v.live[c] >= 0);
}

CHECK_TEST(narrow_spans_sample_slower)
{
	static uint8_t b[1024];
	int lo, hi;
	char t[16];

	view_init(&v);
	CHECK_EQ(view_rate_hz(&v), 40000000);
	v.span = SPAN_20;
	CHECK_EQ(view_rate_hz(&v), 40000000);
	v.span = SPAN_5;	/* 5 MHz of a 16 MS/s capture: 15.6 kHz bins, 7.9 kHz columns */
	v.center_mhz = 2426;
	view_reset(&v);
	CHECK_EQ(view_rate_hz(&v), 16000000);
	view_range(&v, &lo, &hi);
	CHECK_EQ(lo, 2423500);
	CHECK_EQ(hi, 2428500);
	/* a 1 MHz wide signal at the centre covers a fifth of the plot, no more */
	spectrum(b, 1024, 16000, 50, -500, 500, 90);
	view_frame(&v, 2426, 16000000, 1024, b, 0);
	for (int c = 0; c < VIEW_COLS; c++)
		CHECK(v.live[c] >= 0);
	CHECK_EQ(v.latest[view_col(&v, 2426200)], 90);
	CHECK_EQ(v.latest[view_col(&v, 2426600)], 50);
	CHECK_EQ(v.latest[view_col(&v, 2425400)], 50);
	CHECK_EQ_STR(view_mhz_text(2426250, t, sizeof(t), 2), "2 426.25");
}

CHECK_TEST(the_band_uses_each_tunings_middle)
{
	static uint8_t b[1024];
	int mhz[3];

	view_init(&v);
	view_tunings(&v, mhz);
	/* the first tuning alone covers only its middle 30 MHz */
	spectrum(b, 1024, 40000, 60, -20000, 20000, 60);
	view_frame(&v, mhz[0], 40000000, 1024, b, 0);
	CHECK(v.live[view_col(&v, mhz[0] * 1000)] >= 0);
	CHECK(v.live[view_col(&v, (mhz[0] + 14) * 1000)] >= 0);
	CHECK(v.live[view_col(&v, (mhz[0] + 17) * 1000)] < 0);
	/* all three cover the band */
	view_frame(&v, mhz[1], 40000000, 1024, b, 0);
	view_frame(&v, mhz[2], 40000000, 1024, b, 0);
	for (int c = 0; c < VIEW_COLS; c++)
		CHECK(v.live[c] >= 0);
}

CHECK_TEST(smoothing_and_peak)
{
	static uint8_t lo[512], hi[512];

	view_init(&v);
	v.span = SPAN_40;
	v.smooth = 4;
	view_reset(&v);
	spectrum(lo, 512, 40000, 40, 0, 0, 0);
	spectrum(hi, 512, 40000, 80, 0, 0, 0);
	view_frame(&v, v.center_mhz, 40000000, 512, lo, 0);
	CHECK_EQ(v.live[100], 40 * 16);
	view_frame(&v, v.center_mhz, 40000000, 512, hi, 10);
	CHECK_EQ(v.live[100], 50 * 16);	/* a quarter of the way */
	CHECK_EQ(v.peak[100], 80);
	view_frame(&v, v.center_mhz, 40000000, 512, lo, 20);
	CHECK_EQ(v.peak[100], 80);
	view_clear(&v);
	CHECK_EQ(v.peak[100], 0);
}

CHECK_TEST(waterfall_rows_take_the_highest)
{
	static uint8_t a[512], b[512];

	view_init(&v);
	v.span = SPAN_40;
	v.wf_ms = 27600;	/* a row every 100 ms */
	view_reset(&v);
	spectrum(a, 512, 40000, 30, 0, 0, 0);
	spectrum(b, 512, 40000, 90, 0, 0, 0);
	view_frame(&v, v.center_mhz, 40000000, 512, a, 1000);
	CHECK_EQ(view_tick(&v, 1050), 0);	/* not due */
	view_frame(&v, v.center_mhz, 40000000, 512, b, 1060);
	view_frame(&v, v.center_mhz, 40000000, 512, a, 1080);
	CHECK_EQ(view_tick(&v, 1100), 1);
	CHECK_EQ(v.wf_n, 1);
	CHECK_EQ(view_row(&v, 0)[200], 90);
	/* nothing new: no row */
	CHECK_EQ(view_tick(&v, 1300), 0);
	view_frame(&v, v.center_mhz, 40000000, 512, a, 1310);
	CHECK_EQ(view_tick(&v, 1320), 1);
	CHECK_EQ(view_row(&v, 0)[200], 30);
	CHECK_EQ(view_row(&v, 1)[200], 90);
	CHECK(view_row(&v, 2) == 0);
}

CHECK_TEST(dc_column_marked_when_shown)
{
	static uint8_t b[1024];

	view_init(&v);
	v.span = SPAN_40;
	v.dc_hidden = 0;
	view_reset(&v);
	spectrum(b, 1024, 40000, 40, 0, 0, 0);
	view_frame(&v, v.center_mhz, 40000000, 1024, b, 0);
	CHECK(v.dc_col[view_col(&v, v.center_mhz * 1000)]);
	CHECK(!v.dc_col[view_col(&v, v.center_mhz * 1000 + 3000)]);
}

CHECK_TEST(channels)
{
	char buf[24], l[8];
	int khz, strong, n = 0;

	CHECK_EQ_STR(view_channel(MARKS_WIFI, 2437000, buf, sizeof(buf)), "Wi-Fi 6");
	CHECK_EQ_STR(view_channel(MARKS_WIFI, 2444000, buf, sizeof(buf)), "Wi-Fi 7");
	CHECK_EQ_STR(view_channel(MARKS_WIFI, 2390000, buf, sizeof(buf)), "");
	CHECK_EQ_STR(view_channel(MARKS_BLE, 2426400, buf, sizeof(buf)), "BLE 38");
	CHECK_EQ_STR(view_channel(MARKS_BLE, 2430000, buf, sizeof(buf)), "");
	CHECK_EQ_STR(view_channel(MARKS_ZIGBEE, 2475000, buf, sizeof(buf)), "Zigbee 25");
	while (view_mark(MARKS_WIFI, n, &khz, l, sizeof(l), &strong))
		n++;
	CHECK_EQ(n, 13);
	CHECK(view_mark(MARKS_WIFI, 5, &khz, l, sizeof(l), &strong) && khz == 2437000 && strong && !strcmp(l, "6"));
	CHECK_EQ_STR(view_mhz_text(2437500, buf, sizeof(buf), 1), "2 437.5");
	CHECK_EQ_STR(view_mhz_text(2442000, buf, sizeof(buf), 0), "2 442");
	CHECK_EQ_STR(view_mhz_text(900000, buf, sizeof(buf), 0), "900");
}

/* ---- the parser ---- */

static int got_frames, got_n, got_mhz, got_gain;
static uint8_t got_bin5;

static void on_frame(void *ctx, int mhz, int rate, int n, const uint8_t *bins, int gain)
{
	(void)ctx;
	(void)rate;
	got_frames++;
	got_n = n;
	got_mhz = mhz;
	got_gain = gain;
	got_bin5 = bins[5];
}

static int frame_bytes(uint8_t *f, int n, int gain, int seq)
{
	int log2n = 0;
	uint32_t crc;

	while ((1 << log2n) < n)
		log2n++;
	memset(f, 0, 28);
	memcpy(f, "SPC1", 4);
	f[4] = seq;
	f[16] = n & 255;
	f[17] = n >> 8;
	f[20] = 1;
	f[22] = 9;
	f[23] = gain;
	f[26] = log2n;
	f[27] = 2;
	for (int k = 0; k < n; k++)
		f[28 + k] = k & 255;
	crc = eng_crc32(0, f, 28 + n);
	f[28 + n] = crc;
	f[29 + n] = crc >> 8;
	f[30 + n] = crc >> 16;
	f[31 + n] = crc >> 24;
	return 32 + n;
}

static struct engine e;

static void start_run(void)
{
	eng_init(&e);
	e.frame = on_frame;
	e.state = ENG_RUNNING;
	e.expect = 3;	/* EX_SPEC_HEAD */
	e.run_mhz = 2442;
	e.run_rate = 40000000;
	got_frames = 0;
}

CHECK_TEST(parser_frames_in_pieces)
{
	static uint8_t f[4096];
	const char *head = "SPEC 512 40000000 512 2442\n";
	int n;

	start_run();
	eng_feed(&e, (const uint8_t *)head, strlen(head), 0);
	n = frame_bytes(f, 512, 37, 0);
	/* byte by byte: a frame whole only at its end */
	for (int i = 0; i < n; i++)
		eng_feed(&e, f + i, 1, 0);
	CHECK_EQ(got_frames, 1);
	CHECK_EQ(got_n, 512);
	CHECK_EQ(got_mhz, 2442);
	CHECK_EQ(got_gain, 37);
	CHECK_EQ(got_bin5, 5);
	eng_feed(&e, (const uint8_t *)"SPECEND 0 0 1 512 300000 0 0 1 0 0 1 0\n", 40, 0);
	CHECK_EQ(e.expect, 0);
	CHECK_EQ(e.runs, 1);
}

CHECK_TEST(parser_skips_a_damaged_frame)
{
	static uint8_t f[8192];
	int n;

	start_run();
	eng_feed(&e, (const uint8_t *)"SPEC 256 40000000 256 2442\n", 27, 0);
	n = frame_bytes(f, 256, 40, 0);
	f[100] ^= 0xff;		/* broken */
	n += frame_bytes(f + n, 256, 41, 1);
	memcpy(f + n, "SPECEND 0 0 2 512 300000 0 0 2 0 0 2 0\n", 40);
	n += 40;
	eng_feed(&e, f, n, 0);
	CHECK_EQ(got_frames, 1);
	CHECK_EQ(got_gain, 41);
	CHECK_EQ(e.bad_frames, 1);
	CHECK_EQ(e.expect, 0);
}

CHECK_TEST(parser_limits_and_hello)
{
	eng_init(&e);
	e.expect = 1;	/* EX_HELLO */
	e.state = ENG_STARTING;
	eng_feed(&e, (const uint8_t *)"SDRD 1\nSTATE starting\n", 22, 0);
	CHECK_EQ(e.state, ENG_STARTING);
	eng_feed(&e, (const uint8_t *)"STATE ready\n", 12, 0);
	CHECK_EQ(e.state, ENG_RUNNING);
	e.expect = 2;	/* EX_LINE */
	eng_feed(&e, (const uint8_t *)"LIMITS {\"gain\":[0,66,1],\"bandwidth\":[12,54,1,0]}\n", 50, 0);
	CHECK_EQ(e.gain_max, 66);
}

CHECK_TEST(parser_failed_start)
{
	eng_init(&e);
	e.expect = 1;
	e.state = ENG_STARTING;
	eng_feed(&e, (const uint8_t *)"SDRD 1\nSTATE failed the radio is busy\n", 38, 0);
	CHECK_EQ(e.state, ENG_FAILED);
	CHECK_EQ_STR(e.why, "Another app is using the radio.");
}

/* ---- the files ---- */

CHECK_TEST(recording_round_trip)
{
	char dir[256];
	struct rec r;
	struct rec_info list[4];
	struct rec_row row;
	uint8_t cols[REC_COLS];
	char buf[32];
	int fd;

	snprintf(dir, sizeof(dir), "%s/spurious-test-XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
	CHECK(mkdtemp(dir) != 0);
	for (int c = 0; c < REC_COLS; c++)
		cols[c] = c & 255;
	CHECK_EQ(rec_open(&r, dir, 1764544920), 0);
	CHECK_EQ(rec_row(&r, 0, 2400000, 2484000, -1, cols), 0);
	cols[7] = 200;
	CHECK_EQ(rec_row(&r, 72000, 2400000, 2484000, 38, cols), 0);
	CHECK_EQ(rec_close(&r), 0);
	CHECK_EQ(rec_list(dir, list, 4), 1);
	CHECK_EQ(list[0].rows, 2);
	CHECK_EQ(list[0].ms, 72000);
	CHECK_EQ(list[0].lo, 2400000);
	CHECK_EQ(list[0].bytes, REC_HEAD + 2 * REC_ROW);
	fd = open(list[0].path, O_RDONLY);
	CHECK_EQ(rec_read_row(fd, 1, &row), 0);
	close(fd);
	CHECK_EQ(row.gain, 38);
	CHECK_EQ(row.cols[7], 200);
	CHECK_EQ_STR(rec_duration(72000, buf, sizeof(buf)), "1 min 12 s");
	CHECK_EQ_STR(rec_duration(22400, buf, sizeof(buf)), "22 s");
	CHECK(rec_rename(&list[0], "bad/name") != 0);
	CHECK(rec_rename(&list[0], "") != 0);
	CHECK(rec_rename(&list[0], "kitchen oven") == 0);
	CHECK_EQ_STR(list[0].name, "kitchen oven");
	CHECK_EQ(rec_list(dir, list, 4), 1);
	CHECK_EQ_STR(list[0].name, "kitchen oven");
}

/* ---- an I/Q burst over time --------------------------------------------------- */

static int8_t iqb[2 * IQ_MAX_SAMPLES];
static struct iqview iv;

/* noise of +-3, and a tone of amplitude amp at khz from sample a to b (b <= a: none) */
static void burst(int n, int rate, int khz, int amp, int a, int b)
{
	unsigned r = 1;

	for (int s = 0; s < n; s++) {
		double i, q;

		r = r * 1103515245 + 12345;
		i = (int)(r >> 16) % 7 - 3;
		r = r * 1103515245 + 12345;
		q = (int)(r >> 16) % 7 - 3;
		if (s >= a && s < b) {
			double ph = 2 * M_PI * khz * 1000.0 * s / rate;

			i += amp * cos(ph);
			q += amp * sin(ph);
		}
		iqb[2 * s] = (int8_t)lrint(i);
		iqb[2 * s + 1] = (int8_t)lrint(q);
	}
}

CHECK_TEST(a_burst_is_found_where_it_is)
{
	int at, len, over;

	burst(16380, 16000000, 1500, 60, 6000, 7000);
	CHECK_EQ(iq_find(iqb, 16380, 10, &at, &len, &over), 1);
	/* to the block: 64 samples */
	CHECK(at <= 6000 && at > 6000 - IQ_BLOCK);
	CHECK(at + len >= 7000 && at + len < 7000 + IQ_BLOCK);
	CHECK(over > 200);	/* 20 dB and more over noise of +-3 */
	/* none in noise, none in a tone all the way through, none under a threshold too high */
	burst(16380, 16000000, 0, 0, 0, 0);
	CHECK_EQ(iq_find(iqb, 16380, 6, &at, &len, &over), 0);
	burst(16380, 16000000, 1500, 60, 0, 16380);
	CHECK_EQ(iq_find(iqb, 16380, 6, &at, &len, &over), 0);
	burst(16380, 16000000, 1500, 6, 6000, 7000);
	CHECK_EQ(iq_find(iqb, 16380, 20, &at, &len, &over), 0);
}

CHECK_TEST(the_burst_view_opens_on_the_burst)
{
	int c;

	burst(16380, 16000000, 1500, 60, 6000, 7000);
	memset(&iv, 0, sizeof(iv));
	iq_open(&iv, iqb, 16380, 16000000, 10);
	CHECK(iv.burst_len > 0);
	CHECK_EQ(iv.fft, 128);
	CHECK_EQ(iv.marker, iv.burst_start);
	/* zoomed in, the burst inside, at least half of what is shown */
	CHECK(iv.zoom > 0);
	CHECK(iv.t0 <= iv.burst_start && iv.t0 + iq_span(&iv) >= iv.burst_start + iv.burst_len);
	CHECK(iq_span(&iv) >= 2 * iv.burst_len && iq_span(&iv) < 4 * iv.burst_len + 2 * IQ_BLOCK);
	iq_compute(&iv);
	c = iq_col(&iv, 6500);
	CHECK(c >= 0 && c < VIEW_COLS);
	CHECK_EQ(iq_peak_khz(&iv, c), 1500);	/* 125 kHz bins: 1500 is one */
	CHECK(iv.env[c] > iv.env[iq_col(&iv, iv.t0 + 10)] + 30);
	/* the spectrogram: bright on its row, dark far from it */
	{
		int row = (8000 - 1500) * IQ_ROWS / 16000;

		CHECK(iv.img[row][c] > iv.floor + 40);
		CHECK(iv.img[20][c] < iv.floor + 20);
	}
	CHECK_EQ(iq_tenths_us(&iv, 16000), 10000);	/* 1 ms */
}

CHECK_TEST(full_scale_is_0_dbfs)
{
	burst(16380, 16000000, -3000, 124, 0, 16380);
	memset(&iv, 0, sizeof(iv));
	iq_open(&iv, iqb, 16380, 16000000, 10);
	iq_compute(&iv);
	CHECK_EQ(iq_peak_khz(&iv, 300), -3000);
	/* a tone of 124 (+-3 noise): -0.2 dB, so a code under 0 dBFS */
	CHECK(iv.env[300] >= VIEW_FS_CODE - 2 && iv.env[300] <= VIEW_FS_CODE + 1);
	{
		int m = 0;

		for (int r = 0; r < IQ_ROWS; r++)
			if (iv.img[r][300] > m)
				m = iv.img[r][300];
		CHECK(m >= VIEW_FS_CODE - 2 && m <= VIEW_FS_CODE);
	}
}

CHECK_TEST(burst_view_zoom_and_marker)
{
	burst(16380, 40000000, 0, 0, 0, 0);
	memset(&iv, 0, sizeof(iv));
	iq_open(&iv, iqb, 16380, 40000000, 10);
	CHECK_EQ(iv.burst_len, 0);
	CHECK_EQ(iv.zoom, 0);
	CHECK_EQ(iq_span(&iv), 16380);
	CHECK_EQ(iq_zoom_max(&iv), 5);	/* 16380 >> 5 = 511, >> 6 = 255: under IQ_SPAN_MIN */
	iv.marker = 16300;	/* centred, the view would run past the end */
	iq_zoom(&iv, 9);
	CHECK_EQ(iv.zoom, 5);
	CHECK_EQ(iv.t0 + iq_span(&iv), 16380);	/* at the end, not past it */
	iq_move(&iv, 10000);
	CHECK_EQ(iv.marker, 16379);
	iq_move(&iv, -VIEW_COLS * 3);	/* the view follows the marker */
	CHECK(iv.marker >= iv.t0 && iv.marker < iv.t0 + iq_span(&iv));
	iq_zoom(&iv, -9);
	CHECK_EQ(iv.zoom, 0);
	CHECK_EQ(iv.t0, 0);
}

CHECK_TEST(bursts_on_the_card)
{
	char dir[256], base[300], meta[320];
	static uint8_t raw[2 * 2000];
	struct iq_info list[4];
	static int8_t back[2 * 2000];
	int fd, n;

	snprintf(dir, sizeof(dir), "%s/spurious-iq-XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
	CHECK(mkdtemp(dir) != 0);
	for (int i = 0; i < 2000; i++) {
		raw[2 * i] = (uint8_t)(i & 127);
		raw[2 * i + 1] = (uint8_t)(-(int8_t)(i & 63));	/* the C6's -Q */
	}
	snprintf(base, sizeof(base), "%s/20261209-004305", dir);
	CHECK_EQ(iq_write(base, raw, 2000, 16000000, 2426, 40, 1765237385, 320, 448), 0);
	snprintf(base, sizeof(base), "%s/20261209-004305-2", dir);
	CHECK_EQ(iq_write(base, raw, 1000, 40000000, 2442, 40, 1765237385, 0, 0), 0);
	CHECK_EQ(iq_list(dir, list, 4), 2);
	/* the same second: the later name first */
	CHECK_EQ_STR(list[0].name, "20261209-004305-2");
	CHECK_EQ(list[0].mark_len, 0);
	CHECK_EQ(list[0].samples, 1000);
	CHECK_EQ(list[1].rate_hz, 16000000);
	CHECK_EQ(list[1].mhz, 2426);
	CHECK_EQ(list[1].mark_start, 320);
	CHECK_EQ(list[1].mark_len, 448);
	CHECK_EQ(iq_read(&list[1], back, 2000), 2000);
	CHECK_EQ(back[2 * 100], 100);
	CHECK_EQ(back[2 * 100 + 1], 100 & 63);	/* Q the right way round in the file */
	/* the annotation is SigMF's */
	snprintf(meta, sizeof(meta), "%s/20261209-004305.sigmf-meta", dir);
	fd = open(meta, O_RDONLY);
	CHECK(fd >= 0);
	{
		static char json[2048];

		n = read(fd, json, sizeof(json) - 1);
		close(fd);
		json[n > 0 ? n : 0] = 0;
		CHECK(strstr(json, "\"annotations\": [\n    {\n      \"core:sample_start\": 320,\n"
				   "      \"core:sample_count\": 448,") != 0);
	}
	CHECK_EQ(iq_delete(&list[1]), 0);
	CHECK(access(meta, F_OK) != 0);
	CHECK_EQ(iq_list(dir, list, 4), 1);
}

CHECK_MAIN
