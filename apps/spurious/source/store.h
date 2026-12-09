/* SPDX-License-Identifier: MIT */
/*
 * What SDRunk keeps on the card (README.md): recordings of the waterfall
 * (.spur), their CSV, a screenshot (PNG and the spectrum as CSV) and an
 * I/Q burst (.cs8 with a SigMF description). No stdio, no drawing.
 *
 * A .spur file: a 64-byte header, then a row per spectrum (each row
 * carries its own time, so any rate plays back as it came):
 *   header  "SPUR1\n\0\0", u32 columns, u32 start (Unix time), u32 rows,
 *           u32 duration (ms), i32 lo, i32 hi (kHz, the first row's), 0s
 *   row     u32 ms since the start, i32 lo, i32 hi (kHz), u8 gain step
 *           (255: automatic, not known), u8 flags, u16 0, then a byte per
 *           column: the C6's level code (0.5 dB, view.h)
 * All little-endian.
 */
#pragma once
#include <stdint.h>

#define REC_HEAD	64
#define REC_ROW_HEAD	16
#define REC_COLS	632
#define REC_ROW		(REC_ROW_HEAD + REC_COLS)
#define REC_MAX_LIST	64

struct rec {
	int fd;
	char path[200];
	uint32_t start, rows, last_ms;
	int lo, hi;
};

struct rec_info {
	char path[200];
	char name[48];		/* the file's name without .spur */
	uint32_t start, rows, ms;
	int lo, hi;
	long bytes;
};

struct rec_row {
	uint32_t ms;
	int lo, hi, gain;
	uint8_t cols[REC_COLS];
};

/* A new recording in dir, named after its start; 0 or -1. */
int rec_open(struct rec *r, const char *dir, uint32_t unix_now);
int rec_row(struct rec *r, uint32_t ms, int lo, int hi, int gain, const uint8_t *cols);
/* The header gets its length; the file is synced. */
int rec_close(struct rec *r);

/* The recordings in dir, newest first; how many. */
int rec_list(const char *dir, struct rec_info *out, int max);
int rec_info_of(const char *path, struct rec_info *i);
int rec_read_row(int fd, uint32_t i, struct rec_row *row);
/* The recording as CSV beside it (.csv): the time, then dBFS per column. */
int rec_export_csv(const struct rec_info *i, char *out_path, int size);
/* A new name for it (letters, digits, - and _; 1..40): 0, or what is wrong. */
const char *rec_rename(struct rec_info *i, const char *name);

/* "30 Nov, 22:41" and "1 min 12 s" */
char *rec_when(uint32_t unix_time, char *buf, int size);
char *rec_duration(uint32_t ms, char *buf, int size);
/* "20261201-001200": a file name from a time */
char *rec_stamp(uint32_t unix_time, char *buf, int size);

/* An RGB565 picture as a PNG (uncompressed deflate): 0 or -1. */
int png_write(const char *path, const uint16_t *pix, int w, int h, int stride);
/* An I/Q burst: I and -Q signed bytes from the C6, written as I and Q
 * (.cs8) with a SigMF description (.sigmf-meta) beside it; a burst found
 * in it (mark_len > 0, in samples) is the description's annotation. */
int iq_write(const char *base, const uint8_t *iq, int samples, int rate_hz, int mhz, int gain,
	     uint32_t unix_time, int mark_start, int mark_len);

/* An I/Q burst on the card: the .cs8, and what its .sigmf-meta says. */
#define IQ_MAX_LIST	64

struct iq_info {
	char path[200];		/* the .cs8 */
	char name[48];		/* without .cs8 */
	uint32_t start;		/* when it was saved */
	int samples, rate_hz, mhz;
	int mark_start, mark_len;	/* the first annotation; 0 long: none */
	long bytes;		/* both files */
};

/* The bursts in dir, newest first; how many. */
int iq_list(const char *dir, struct iq_info *out, int max);
int iq_info_of(const char *cs8_path, struct iq_info *i);
/* Its samples (I, Q) into buf, at most max: how many, or -1. */
int iq_read(const struct iq_info *i, int8_t *buf, int max);
/* Both files: 0 or -1. */
int iq_delete(const struct iq_info *i);

/* text helpers, without stdio */
char *s_add(char *p, char *end, const char *s);
char *s_int(char *p, char *end, long v);
char *s_tenths(char *p, char *end, int tenths);	/* -525 -> "-52.5" */
int write_all_fd(int fd, const void *buf, long n);
