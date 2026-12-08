/* SPDX-License-Identifier: MIT */
/*
 * Drawing through the PPA (/dev/ppa's SRM and BLEND, kernel patch 0082,
 * wbppa.h): fills, a colour at one alpha over a block (the dim behind a
 * pop-up), an 8-bit mask in one colour (the focus's glow), and scaling between
 * pictures (the frosted glass, wbglass.h). The engine does a whole panel's
 * dim in about 9 ms where the CPU takes 36.
 *
 * A program asks for it with wb_accel_init() after it has its fb; fb must be
 * one block of whole rows of W pixels (the menu's shadow of the panel). Every
 * helper returns 1 when the engine did it and 0 when the caller draws with
 * the CPU: no engine (the host, an older kernel, the sandbox), the screen
 * turning on or off (EAGAIN), recording (wb_rec) or a block too small to be
 * worth a call. WB_ACCEL=0 in the environment keeps it off, to compare.
 * Blended pixels can differ from the CPU's by one RGB565 step; fills are the
 * same.
 */
#pragma once

#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <time.h>

#include "wbppa.h"

static int wb_accel_fd = -1;
static long wb_accel_calls, wb_accel_fails;	/* for a program's timing */

#define WB_ACCEL_MIN	4096	/* pixels: less is quicker on the CPU than a call */

static void wb_accel_init(void)
{
	const char *e = getenv("WB_ACCEL");

	if (wb_accel_fd >= 0 || (e && *e == '0'))
		return;
	wb_accel_fd = open(WB_PPA_DEV, O_RDONLY | O_CLOEXEC);
}

/* WB_ACCEL_LOG=1: a call that took 30 ms or more, on stderr (looking for engine trouble); 2: every call.
 * No stdio: the programs are FLAT (overlay-src/Makefile). */
static char *wb_accel_hex(char *e, uint32_t v)
{
	char t[8];
	int n = 0;

	*e++ = ' ';
	do {
		t[n++] = "0123456789abcdef"[v & 15];
		v >>= 4;
	} while (v);
	while (n)
		*e++ = t[--n];
	return e;
}

static void wb_accel_slow(unsigned long req, const void *arg, long us)
{
	const uint32_t *v = arg;
	char b[256], *e = b;
	int n = req == WB_PPA_SRM ? 16 : 24;

	memcpy(e, req == WB_PPA_SRM ? "ppa srm us" : "ppa blend us", req == WB_PPA_SRM ? 10 : 12);
	e += req == WB_PPA_SRM ? 10 : 12;
	e = wb_accel_hex(e, (uint32_t)us);
	*e++ = ':';
	for (int i = 0; i < n; i++)
		e = wb_accel_hex(e, v[i]);
	*e++ = '\n';
	if (write(2, b, (size_t)(e - b)) < 0) {
	}	/* a note on stderr, nothing more */
}

/* Off for good after a refusal that will not change (ENOTTY: an old kernel) */
static int wb_accel_call(unsigned long req, void *arg)
{
	static int log = -1;
	struct timespec t0, t1;
	int r;

	if (log < 0)
		log = getenv("WB_ACCEL_LOG") ? atoi(getenv("WB_ACCEL_LOG")) : 0;
	wb_accel_calls++;
	if (log)
		clock_gettime(CLOCK_MONOTONIC, &t0);
	r = ioctl(wb_accel_fd, req, arg);
	if (log) {
		long us;

		clock_gettime(CLOCK_MONOTONIC, &t1);
		us = (t1.tv_sec - t0.tv_sec) * 1000000L + (t1.tv_nsec - t0.tv_nsec) / 1000;
		if (us >= 30000 || log > 1)
			wb_accel_slow(req, arg, us);
	}
	if (!r)
		return 1;
	wb_accel_fails++;
	if (errno != EAGAIN) {
		close(wb_accel_fd);
		wb_accel_fd = -1;
	}
	return 0;
}

/* Rows y..y+h of fb as a picture of W x h; x, y of its block are 0 */
static struct wb_ppa_pic wb_accel_rows(int y, int h)
{
	struct wb_ppa_pic p = { (uint32_t)(uintptr_t)&fb[y * W], WB_PPA_RGB565, W, (uint32_t)h, 0, 0 };

	return p;
}

/* Clip x, y, w, h to the panel and to fb's rows; 0 when nothing is left,
 * when the engine is not there, or when recording */
static int wb_accel_clip(int *x, int *y, int *w, int *h)
{
	if (wb_accel_fd < 0 || wb_rec)
		return 0;
	if (*x < 0) {
		*w += *x;
		*x = 0;
	}
	if (*y < fb_y0) {
		*h -= fb_y0 - *y;
		*y = fb_y0;
	}
	if (*x + *w > W)
		*w = W - *x;
	if (*y + *h > fb_y1)
		*h = fb_y1 - *y;
	return *w > 0 && *h > 0;
}

/* fb's block filled with colour c (0xRRGGBB): what fill() draws */
static int wb_accel_fill(int x, int y, int w, int h, uint32_t c)
{
	struct wb_ppa_blend b = { .w = 0 };

	if (!wb_accel_clip(&x, &y, &w, &h) || w * h < WB_ACCEL_MIN)
		return 0;
	b.out = wb_accel_rows(y, h);
	b.out.x = (uint32_t)x;
	b.w = (uint32_t)w;
	b.h = (uint32_t)h;
	b.flags = WB_PPA_FILL;
	b.fill = 0xFF000000u | c;
	return wb_accel_call(WB_PPA_BLEND, &b);
}

/* Colour c at alpha a over fb's block, in place: what put_span() does to each
 * of its rows, within an RGB565 step */
static int wb_accel_tint(int x, int y, int w, int h, uint32_t c, unsigned a)
{
	struct wb_ppa_blend b = { .w = 0 };

	if (!wb_accel_clip(&x, &y, &w, &h) || w * h < WB_ACCEL_MIN)
		return 0;
	b.bg = wb_accel_rows(y, h);
	b.bg.x = (uint32_t)x;
	b.out = b.bg;
	/* the colour's alpha is fixed: the engine reads a mask it does not
	 * use, so give it the block's own rows as one */
	b.fg = b.bg;
	b.fg.cm = WB_PPA_A8;
	b.fg.pw = W * 2;
	b.fg.x = 0;
	b.w = (uint32_t)w;
	b.h = (uint32_t)h;
	b.rgb = c & 0xFFFFFF;
	b.flags = WB_PPA_FG_FIX;
	b.alpha = a > 255 ? 255 : a;
	return wb_accel_call(WB_PPA_BLEND, &b);
}

/*
 * Mask m (mw bytes a row, 8 bits of alpha a pixel) in colour c over fb, its
 * pixel (0, 0) at x0, y0; only the part of it in x, y, w, h (and fb's rows).
 * m must stay as it is until the call returns: it does.
 */
static int wb_accel_mask(const uint8_t *m, int mw, int mh, int x0, int y0, int x, int y, int w, int h, uint32_t c)
{
	struct wb_ppa_blend b = { .w = 0 };

	if (x < x0) {
		w -= x0 - x;
		x = x0;
	}
	if (y < y0) {
		h -= y0 - y;
		y = y0;
	}
	if (x + w > x0 + mw)
		w = x0 + mw - x;
	if (y + h > y0 + mh)
		h = y0 + mh - y;
	if (!wb_accel_clip(&x, &y, &w, &h) || w * h < WB_ACCEL_MIN / 4)
		return 0;
	b.bg = wb_accel_rows(y, h);
	b.bg.x = (uint32_t)x;
	b.out = b.bg;
	b.fg = (struct wb_ppa_pic){ (uint32_t)(uintptr_t)m, WB_PPA_A8, (uint32_t)mw, (uint32_t)mh,
				    (uint32_t)(x - x0), (uint32_t)(y - y0) };
	b.w = (uint32_t)w;
	b.h = (uint32_t)h;
	b.rgb = c & 0xFFFFFF;
	return wb_accel_call(WB_PPA_BLEND, &b);
}

/* Picture p (RGB565, pw pixels a row, w x h) over fb at x, y at alpha a,
 * in place; all of it must lie in fb's rows */
static int wb_accel_over(const uint16_t *p, int pw, int x, int y, int w, int h, unsigned a)
{
	struct wb_ppa_blend b = { .w = 0 };
	int cx = x, cy = y, cw = w, ch = h;

	if (!wb_accel_clip(&cx, &cy, &cw, &ch) || cx != x || cy != y || cw != w || ch != h)
		return 0;
	b.bg = wb_accel_rows(y, h);
	b.bg.x = (uint32_t)x;
	b.out = b.bg;
	b.fg = (struct wb_ppa_pic){ (uint32_t)(uintptr_t)p, WB_PPA_RGB565, (uint32_t)pw, (uint32_t)h, 0, 0 };
	b.w = (uint32_t)w;
	b.h = (uint32_t)h;
	b.flags = WB_PPA_FG_FIX;
	b.alpha = a > 255 ? 255 : a;
	return wb_accel_call(WB_PPA_BLEND, &b);
}

/* A block of one picture scaled by q/16 into another (wbppa.h's SRM) */
static int wb_accel_scale(const struct wb_ppa_pic *in, const struct wb_ppa_pic *out, int w, int h, int q)
{
	struct wb_ppa_srm s;

	if (wb_accel_fd < 0 || wb_rec)
		return 0;
	s.in = *in;
	s.out = *out;
	s.w = (uint32_t)w;
	s.h = (uint32_t)h;
	s.q = s.qy = (uint32_t)q;
	return wb_accel_call(WB_PPA_SRM, &s);
}
