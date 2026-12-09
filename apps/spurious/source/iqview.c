// SPDX-License-Identifier: MIT
/* An I/Q burst over time: see iqview.h. */
#include "iqview.h"
#include <string.h>

/* sin(2 pi k / 512) in Q15, a quarter of the way round */
static const int16_t sin_q[129] = {
	0, 402, 804, 1206, 1608, 2009, 2410, 2811, 3212, 3612, 4011, 4410, 4808, 5205, 5602, 5998, 6393,
	6786, 7179, 7571, 7962, 8351, 8739, 9126, 9512, 9896, 10278, 10659, 11039, 11417, 11793, 12167,
	12539, 12910, 13279, 13645, 14010, 14372, 14732, 15090, 15446, 15800, 16151, 16499, 16846, 17189,
	17530, 17869, 18204, 18537, 18868, 19195, 19519, 19841, 20159, 20475, 20787, 21096, 21403, 21705,
	22005, 22301, 22594, 22884, 23170, 23452, 23731, 24007, 24279, 24547, 24811, 25072, 25329, 25582,
	25832, 26077, 26319, 26556, 26790, 27019, 27245, 27466, 27683, 27896, 28105, 28310, 28510, 28706,
	28898, 29085, 29268, 29447, 29621, 29791, 29956, 30117, 30273, 30424, 30571, 30714, 30852, 30985,
	31113, 31237, 31356, 31470, 31580, 31685, 31785, 31880, 31971, 32057, 32137, 32213, 32285, 32351,
	32412, 32469, 32521, 32567, 32609, 32646, 32678, 32705, 32728, 32745, 32757, 32765, 32767,
};

/* log2(1 + i / 32) in 1024ths */
static const int16_t log2_frac[33] = {
	0, 45, 90, 132, 174, 214, 254, 292, 330, 366, 402, 436, 470, 504, 536, 568, 599,
	629, 659, 689, 717, 745, 773, 800, 827, 853, 879, 904, 929, 953, 977, 1001, 1024,
};

/* sin and cos of 2 pi k / 512 */
static int sin512(int k)
{
	k &= 511;
	if (k <= 128)
		return sin_q[k];
	if (k <= 256)
		return sin_q[256 - k];
	if (k <= 384)
		return -sin_q[k - 256];
	return -sin_q[512 - k];
}

static int cos512(int k)
{
	return sin512(k + 128);
}

/* log2 in 1024ths, of p > 0 */
static int log2_1024(uint64_t p)
{
	int e = 63, i, f;

	while (!(p >> e))
		e--;
	/* the 10 bits under the top one: 5 index the table, 5 between its entries */
	f = e >= 10 ? (int)((p >> (e - 10)) & 1023) : (int)((p << (10 - e)) & 1023);
	i = f >> 5;
	return e * 1024 + log2_frac[i] + ((log2_frac[i + 1] - log2_frac[i]) * (f & 31) >> 5);
}

int iq_code(uint64_t power, int log2_fs)
{
	/* 20 log10 p = 6.0206 log2 p: codes are half dB, so 2 * 10 log10 */
	int c;

	if (!power)
		return 1;
	c = VIEW_FS_CODE + (int)(((long long)log2_1024(power) - log2_fs * 1024) * 6165 / 1048576);
	return c < 1 ? 1 : c > 255 ? 255 : c;
}

/* ---- the FFT --------------------------------------------------------------- */

/* In place, n a power of two up to 512, halved at every stage: the result
 * is the DFT over n, so a full-scale tone keeps its amplitude. */
static void fft(int32_t *re, int32_t *im, int n)
{
	for (int i = 1, j = 0; i < n; i++) {
		int bit = n >> 1;

		for (; j & bit; bit >>= 1)
			j ^= bit;
		j |= bit;
		if (i < j) {
			int32_t t = re[i];

			re[i] = re[j];
			re[j] = t;
			t = im[i];
			im[i] = im[j];
			im[j] = t;
		}
	}
	for (int len = 2; len <= n; len <<= 1) {
		int half = len >> 1, step = 512 / len;

		for (int k = 0; k < half; k++) {
			/* exp(-2 pi i k / len) */
			int64_t wr = cos512(k * step), wi = -sin512(k * step);

			for (int j = k; j < n; j += len) {
				int32_t tr = (int32_t)((re[j + half] * wr - im[j + half] * wi) >> 15);
				int32_t ti = (int32_t)((re[j + half] * wi + im[j + half] * wr) >> 15);

				re[j + half] = (re[j] - tr) >> 1;
				im[j + half] = (im[j] - ti) >> 1;
				re[j] = (re[j] + tr) >> 1;
				im[j] = (im[j] + ti) >> 1;
			}
		}
	}
}

/* ---- the view ---------------------------------------------------------------- */

static void dc_of(const int8_t *iq, int n, int *di, int *dq)
{
	long si = 0, sq = 0;

	for (int s = 0; s < n; s++) {
		si += iq[2 * s];
		sq += iq[2 * s + 1];
	}
	*di = n ? (int)(si / n) : 0;
	*dq = n ? (int)(sq / n) : 0;
}

int iq_zoom_max(const struct iqview *v)
{
	int z = 0;

	while ((v->n >> (z + 1)) >= IQ_SPAN_MIN)
		z++;
	return z;
}

int iq_span(const struct iqview *v)
{
	int s = v->n >> v->zoom;

	return s < 1 ? 1 : s;
}

int iq_col(const struct iqview *v, int s)
{
	long long d = (long long)(s - v->t0) * VIEW_COLS;

	return (int)(d >= 0 ? d / iq_span(v) : -((-d + iq_span(v) - 1) / iq_span(v)));
}

int iq_sample(const struct iqview *v, int c)
{
	return v->t0 + (int)((long long)c * iq_span(v) / VIEW_COLS);
}

static void clamp_view(struct iqview *v)
{
	int span = iq_span(v);

	if (v->t0 > v->n - span)
		v->t0 = v->n - span;
	if (v->t0 < 0)
		v->t0 = 0;
	if (v->marker < 0)
		v->marker = 0;
	if (v->marker >= v->n)
		v->marker = v->n - 1;
}

void iq_center(struct iqview *v)
{
	v->t0 = v->marker - iq_span(v) / 2;
	clamp_view(v);
}

void iq_zoom(struct iqview *v, int step)
{
	int z = v->zoom + step, zmax = iq_zoom_max(v);

	v->zoom = z < 0 ? 0 : z > zmax ? zmax : z;
	iq_center(v);
}

void iq_move(struct iqview *v, int cols)
{
	int d = (int)((long long)cols * iq_span(v) / VIEW_COLS), span;

	if (!d)
		d = cols < 0 ? -1 : 1;
	v->marker += d;
	clamp_view(v);
	span = iq_span(v);
	/* the view follows the marker past its edges */
	if (v->marker < v->t0)
		v->t0 = v->marker;
	if (v->marker >= v->t0 + span)
		v->t0 = v->marker - span + 1;
	clamp_view(v);
}

void iq_show_burst(struct iqview *v)
{
	int zmax = iq_zoom_max(v);

	v->zoom = 0;
	if (!v->burst_len) {
		v->marker = 0;
		v->t0 = 0;
		return;
	}
	/* the deepest zoom that still shows the burst twice over */
	while (v->zoom < zmax && (v->n >> (v->zoom + 1)) >= 2 * v->burst_len)
		v->zoom++;
	v->marker = v->burst_start;
	v->t0 = v->burst_start + v->burst_len / 2 - iq_span(v) / 2;
	clamp_view(v);
}

void iq_open(struct iqview *v, const int8_t *iq, int n, int rate_hz, int thr_db)
{
	int over;

	v->iq = iq;
	v->n = n > IQ_MAX_SAMPLES ? IQ_MAX_SAMPLES : n < 1 ? 1 : n;
	v->rate_hz = rate_hz > 0 ? rate_hz : 1;
	if (v->fft < IQ_FFT_MIN || v->fft > IQ_FFT_MAX)
		v->fft = 128;
	if (!iq_find(iq, v->n, thr_db, &v->burst_start, &v->burst_len, &over))
		v->burst_start = v->burst_len = 0;
	iq_show_burst(v);
}

int iq_peak_khz(const struct iqview *v, int c)
{
	if (c < 0 || c >= VIEW_COLS)
		return 0;
	return (int)((long long)v->peak_bin[c] * (v->rate_hz / 1000) / v->fft);
}

long iq_tenths_us(const struct iqview *v, int s)
{
	return (long)((long long)s * 10000000 / v->rate_hz);
}

void iq_compute(struct iqview *v)
{
	static int32_t re[IQ_FFT_MAX], im[IQ_FFT_MAX];
	static uint8_t bins[IQ_FFT_MAX];
	static int16_t hann[IQ_FFT_MAX];
	static int hann_n;
	uint16_t hist[256] = { 0 };
	int n = v->fft, di, dq, q, code, got;

	if (hann_n != n) {	/* sin^2 (pi i / n) = (1 - cos (2 pi i / n)) / 2 */
		for (int i = 0; i < n; i++)
			hann[i] = (int16_t)((32767 - cos512(i * (512 / n))) / 2);
		hann_n = n;
	}
	dc_of(v->iq, v->n, &di, &dq);
	for (int c = 0; c < VIEW_COLS; c++) {
		int a = iq_sample(v, c), b = iq_sample(v, c + 1), mid, best = 0, best_k = 0;
		uint32_t top = 0;

		if (b <= a)
			b = a + 1;
		/* the power: the strongest sample in the column */
		for (int s = a; s < b && s < v->n; s++) {
			int i = v->iq[2 * s] - di, qq = v->iq[2 * s + 1] - dq;
			uint32_t p = (uint32_t)(i * i + qq * qq);

			if (p > top)
				top = p;
		}
		v->env[c] = (uint8_t)iq_code(top, 14);	/* full scale: 128^2 */
		/* the spectrum of a window around the column's middle */
		mid = (a + b) / 2;
		for (int i = 0; i < n; i++) {
			int s = mid - n / 2 + i;

			if (s < 0 || s >= v->n) {
				re[i] = im[i] = 0;
				continue;
			}
			re[i] = (v->iq[2 * s] - di) * hann[i];
			im[i] = (v->iq[2 * s + 1] - dq) * hann[i];
		}
		fft(re, im, n);
		for (int k = 0; k < n; k++) {
			/* a full-scale tone: 128 * 32767 / 2, about 2^21; its power 2^42 */
			int c2 = iq_code((uint64_t)((int64_t)re[k] * re[k] + (int64_t)im[k] * im[k]), 42);

			bins[k] = (uint8_t)c2;
			if (c2 > best) {
				best = c2;
				best_k = k < n / 2 ? k : k - n;
			}
		}
		v->peak_bin[c] = (int16_t)best_k;
		/* row r: the bins from the top, the highest frequency first */
		for (int r = 0; r < IQ_ROWS; r++) {
			int hi = n / 2 - 1 - (int)((long long)r * n / IQ_ROWS);
			int lo = n / 2 - (int)((long long)(r + 1) * n / IQ_ROWS);
			int m = 0;

			if (lo > hi)
				lo = hi;
			for (int k = lo; k <= hi; k++)
				if (bins[(k + n) % n] > m)
					m = bins[(k + n) % n];
			v->img[r][c] = (uint8_t)m;
			hist[m]++;
		}
	}
	/* the floor: the level a fifth of the picture stays below */
	q = IQ_ROWS * VIEW_COLS / 5;
	for (code = 0, got = 0; code < 255 && got + hist[code] < q; code++)
		got += hist[code];
	v->floor = code;
	v->gen++;
}

/* ---- finding a burst ------------------------------------------------------------ */

int iq_find(const int8_t *iq, int n, int thr_db, int *start, int *len, int *over_tenths)
{
	static uint32_t blk[IQ_MAX_SAMPLES / IQ_BLOCK], sorted[IQ_MAX_SAMPLES / IQ_BLOCK];
	int nb = n / IQ_BLOCK, di, dq, noise, top = 0, first = -1, last = -1;

	if (n > IQ_MAX_SAMPLES)
		nb = IQ_MAX_SAMPLES / IQ_BLOCK;
	if (nb < 5)
		return 0;
	dc_of(iq, nb * IQ_BLOCK, &di, &dq);
	for (int b = 0; b < nb; b++) {
		uint32_t sum = 0;

		for (int s = b * IQ_BLOCK; s < (b + 1) * IQ_BLOCK; s++) {
			int i = iq[2 * s] - di, q = iq[2 * s + 1] - dq;

			sum += (uint32_t)(i * i + q * q);
		}
		blk[b] = sum;
		/* in order, for the fifth */
		{
			int k = b;

			while (k > 0 && sorted[k - 1] > sum) {
				sorted[k] = sorted[k - 1];
				k--;
			}
			sorted[k] = sum;
		}
		if (sum > blk[top])
			top = b;
	}
	/* a block at full scale: 64 * 128^2 = 2^20 */
	noise = iq_code(sorted[nb / 5] ? sorted[nb / 5] : 1, 20);
	for (int b = 0; b < nb; b++)
		if (iq_code(blk[b] ? blk[b] : 1, 20) - noise >= 2 * thr_db) {
			if (first < 0)
				first = b;
			last = b;
		}
	if (first < 0)
		return 0;
	*start = first * IQ_BLOCK;
	*len = (last - first + 1) * IQ_BLOCK;
	*over_tenths = (iq_code(blk[top], 20) - noise) * 5;
	return 1;
}
