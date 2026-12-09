// SPDX-License-Identifier: MIT
/* What SDRunk shows, without drawing it: see view.h. */
#include "view.h"
#include <limits.h>
#include <string.h>

static const int span_khz[SPAN_N] = { BAND_HI_KHZ - BAND_LO_KHZ, 40000, 20000, 10000, 5000 };
/* the band's tunings: their middles (+-15 MHz) overlap a little */
static const int band_mhz[BAND_TUNINGS] = { 2414, 2442, 2470 };

void view_range(const struct view *v, int *lo_khz, int *hi_khz)
{
	if (v->span == SPAN_BAND) {
		*lo_khz = BAND_LO_KHZ;
		*hi_khz = BAND_HI_KHZ;
	} else {
		*lo_khz = v->center_mhz * 1000 - span_khz[v->span] / 2;
		*hi_khz = *lo_khz + span_khz[v->span];
	}
}

int view_tunings(const struct view *v, int mhz[BAND_TUNINGS])
{
	if (v->span == SPAN_BAND) {
		memcpy(mhz, band_mhz, sizeof(band_mhz));
		return BAND_TUNINGS;
	}
	mhz[0] = v->center_mhz;
	return 1;
}

int view_rate_hz(const struct view *v)
{
	return span_khz[v->span] < 16000 ? 16000000 : 40000000;
}

int view_usable_khz(const struct view *v, int rate_hz)
{
	int half = rate_hz / 2000;

	/* the band uses each tuning's middle, where the analog filter is flat */
	return v->span == SPAN_BAND ? half * 3 / 4 : half;
}

int view_col(const struct view *v, int khz)
{
	int lo, hi;
	long long c;

	view_range(v, &lo, &hi);
	if (khz < lo)
		return -1;
	c = (long long)(khz - lo) * VIEW_COLS / (hi - lo);
	return c > VIEW_COLS ? VIEW_COLS : (int)c;
}

int view_khz(const struct view *v, int col)
{
	int lo, hi;

	view_range(v, &lo, &hi);
	/* the middle of the column */
	return lo + (int)(((long long)col * 2 + 1) * (hi - lo) / (2 * VIEW_COLS));
}

void view_clear(struct view *v)
{
	memset(v->peak, 0, sizeof(v->peak));
	v->wf_n = 0;
	v->wf_head = 0;
	v->gen++;
	v->wf_gen++;
}

void view_reset(struct view *v)
{
	for (int c = 0; c < VIEW_COLS; c++)
		v->live[c] = -1;
	memset(v->latest, 0, sizeof(v->latest));
	memset(v->acc, 0, sizeof(v->acc));
	memset(v->acc_has, 0, sizeof(v->acc_has));
	memset(v->dc_col, 0, sizeof(v->dc_col));
	v->frames = 0;
	v->floor = 0;
	v->floor64 = 0;
	view_clear(v);
}

void view_init(struct view *v)
{
	memset(v, 0, sizeof(*v));
	v->span = SPAN_BAND;
	v->center_mhz = 2442;
	v->marker_khz = 2437000;
	v->smooth = 4;
	v->wf_ms = 30000;
	v->dc_hidden = 1;
	view_reset(v);
}

/* a / b rounded up, and to the nearest, for b > 0 and any a */
static long long div_up(long long a, long long b)
{
	return a >= 0 ? (a + b - 1) / b : -((-a) / b);
}

static long long div_near(long long a, long long b)
{
	return a >= 0 ? (a + b / 2) / b : -((-a + b / 2) / b);
}

/* The highest bin from k0 to k1 (bin offsets from the centre, may be negative). */
static int bins_max(const uint8_t *bins, int n, int k0, int k1)
{
	int m = 0;

	for (int k = k0; k <= k1; k++)
		if (bins[(k + n) % n] > m)
			m = bins[(k + n) % n];
	return m;
}

void view_frame(struct view *v, int centre_mhz, int rate_hz, int n, const uint8_t *bins, uint32_t now_ms)
{
	int lo, hi, use = view_usable_khz(v, rate_hz), rate_khz = rate_hz / 1000;
	int centre = centre_mhz * 1000;

	if (n < 2 || rate_khz <= 0)
		return;
	view_range(v, &lo, &hi);
	for (int c = 0; c < VIEW_COLS; c++) {
		/* the column's edges, as bin offsets from this tuning's centre */
		long long fa = lo + (long long)c * (hi - lo) / VIEW_COLS - centre;
		long long fb = lo + (long long)(c + 1) * (hi - lo) / VIEW_COLS - centre;
		int k0, k1, val;

		if (fb <= -use || fa >= use)
			continue;
		/* the bins whose centres (k * rate / n) fall in [fa, fb), or the
		 * nearest one when the bins are wider than a column */
		k0 = (int)div_up(fa * n, rate_khz);
		k1 = (int)div_up(fb * n, rate_khz) - 1;
		if (k1 < k0)
			k0 = k1 = (int)div_near((fa + fb) * n, 2LL * rate_khz);
		if (k0 < -n / 2)
			k0 = -n / 2;
		if (k1 > n / 2 - 1)
			k1 = n / 2 - 1;
		if (k1 < k0)
			continue;
		val = bins_max(bins, n, k0, k1);
		v->dc_col[c] = !v->dc_hidden && k0 <= 0 && k1 >= 0;
		v->latest[c] = val;
		if (v->live[c] < 0 || v->smooth <= 1)
			v->live[c] = val * 16;
		else
			v->live[c] += (val * 16 - v->live[c]) / v->smooth;
		if (val > v->peak[c])
			v->peak[c] = val;
		if (!v->acc_has[c] || val > v->acc[c])
			v->acc[c] = val;
		v->acc_has[c] = 1;
	}
	if (!v->frames++)
		v->last_row_ms = now_ms;
	v->gen++;
}

int view_tick(struct view *v, uint32_t now_ms)
{
	uint32_t every = v->wf_ms / VIEW_ROWS;
	uint8_t *row;
	int any = 0;

	if (!every)
		every = 1;
	if (now_ms - v->last_row_ms < every)
		return 0;
	for (int c = 0; c < VIEW_COLS && !any; c++)
		any = v->acc_has[c];
	if (!any)
		return 0;
	/* a column this row did not hear keeps what it showed before */
	v->wf_head = (v->wf_head + 1) % VIEW_ROWS;
	row = v->wf[v->wf_head];
	for (int c = 0; c < VIEW_COLS; c++)
		row[c] = v->acc_has[c] ? v->acc[c] : v->latest[c];
	v->wf_ms_at[v->wf_head] = now_ms;
	if (v->wf_n < VIEW_ROWS)
		v->wf_n++;
	view_floor(v, row);
	memset(v->acc_has, 0, sizeof(v->acc_has));
	v->last_row_ms = now_ms;
	v->gen++;
	v->wf_gen++;
	return 1;
}

void view_floor(struct view *v, const uint8_t *row)
{
	uint16_t hist[256] = { 0 };
	int n = 0, q, code = 0;

	for (int c = 0; c < VIEW_COLS; c++)
		hist[row[c]]++;
	/* the level a fifth of the band stays below: the noise between signals */
	for (q = VIEW_COLS / 5; code < 255 && n + hist[code] < q; code++)
		n += hist[code];
	/* slowly, so a signal coming in does not change the waterfall's colours (B7):
	 * 1/24 of the way a row, about 3 s in the band view */
	v->floor64 = v->floor64 ? v->floor64 + (code * 64 - v->floor64) / 24 : code * 64;
	v->floor = (v->floor64 + 32) / 64;
}

int view_level_tenths(const struct view *v, int col)
{
	if (col < 0 || col >= VIEW_COLS || v->live[col] < 0)
		return INT_MIN;
	return (v->live[col] - VIEW_FS_CODE * 16) * 5 / 16;
}

static char *add(char *p, char *end, const char *s)
{
	while (*s && p < end - 1)
		*p++ = *s++;
	*p = 0;
	return p;
}

static char *add_int(char *p, char *end, int n)
{
	char d[12], *q = d + sizeof(d);

	*--q = 0;
	if (n < 0) {
		p = add(p, end, "-");
		n = -n;
	}
	do
		*--q = '0' + n % 10;
	while (n /= 10);
	return add(p, end, q);
}

char *view_mhz_text(int khz, char *buf, int size, int decimals)
{
	char *p = buf, *end = buf + size;
	int mhz = khz / 1000;

	*p = 0;
	if (mhz >= 1000) {
		p = add_int(p, end, mhz / 1000);
		p = add(p, end, " ");
		p = add(p, end, (const char[]){ '0' + mhz / 100 % 10, '0' + mhz / 10 % 10, '0' + mhz % 10, 0 });
	} else {
		p = add_int(p, end, mhz);
	}
	if (decimals) {
		p = add(p, end, ".");
		p = add(p, end, (const char[]){ '0' + (khz % 1000) / 100, 0 });
		if (decimals > 1)
			add(p, end, (const char[]){ '0' + (khz % 100) / 10, 0 });
	}
	return buf;
}

/* Wi-Fi 1-13 at 2412 + 5 (n - 1) MHz, 14 at 2484; BLE's advertising
 * channels; Zigbee 11-26 at 2405 + 5 (n - 11) MHz */
static int mark_at(int marks, int i, int *khz, int *num, int *strong)
{
	static const int ble[3][2] = { { 2402, 37 }, { 2426, 38 }, { 2480, 39 } };

	switch (marks) {
	case MARKS_WIFI:	/* 1 to 13: 14 is Japan's only */
		if (i >= 13)
			return 0;
		*num = i + 1;
		*khz = (2412 + 5 * i) * 1000;
		*strong = *num == 1 || *num == 6 || *num == 11;
		return 1;
	case MARKS_BLE:
		if (i >= 3)
			return 0;
		*khz = ble[i][0] * 1000;
		*num = ble[i][1];
		*strong = 1;
		return 1;
	case MARKS_ZIGBEE:
		if (i >= 16)
			return 0;
		*num = 11 + i;
		*khz = (2405 + 5 * i) * 1000;
		*strong = 0;
		return 1;
	}
	return 0;
}

int view_mark(int marks, int i, int *khz, char *label, int size, int *strong)
{
	int num;

	if (!mark_at(marks, i, khz, &num, strong))
		return 0;
	label[0] = 0;
	add_int(label, label + size, num);
	return 1;
}

const char *view_channel(int marks, int khz, char *buf, int size)
{
	/* the nearest channel within its own width: 10 MHz either side of a
	 * Wi-Fi channel's centre, 1 MHz for BLE and Zigbee */
	int best = -1, best_d = INT_MAX, k, num, strong;
	const char *name = marks == MARKS_WIFI ? "Wi-Fi " : marks == MARKS_BLE ? "BLE " : "Zigbee ";
	int reach = marks == MARKS_WIFI ? 10000 : 1000;

	buf[0] = 0;
	for (int i = 0; mark_at(marks, i, &k, &num, &strong); i++) {
		int d = khz > k ? khz - k : k - khz;

		if (d <= reach && d < best_d) {
			best_d = d;
			best = num;
		}
	}
	if (best >= 0)
		add_int(add(buf, buf + size, name), buf + size, best);
	return buf;
}
