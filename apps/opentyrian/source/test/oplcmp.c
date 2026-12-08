// SPDX-License-Identifier: MIT
/*
 * oplcmp — the OPL emulation as patched (0003-opl-float.patch) against the
 * original, on the build host: the same register writes, notes on all nine
 * channels with fast and slow envelopes, waveforms, feedback, tremolo and
 * vibrato, at 22050 Hz. Prints the largest and the mean difference per sample,
 * and the loudest sample. Built twice by test_oplcmp.sh, once per opl.c.
 */
#include <stdio.h>
#include <stdlib.h>
#include "opl.h"

int audioSampleRate = 22050;

static void w(int r, int v) { adlib_write(r, v); }

int main(void)
{
	static Bit16s out[22050 * 8];
	int n = 0;

	adlib_init(22050);
	w(0x01, 0x20);			/* waveform select on */
	w(0xbd, 0xc0);			/* deep tremolo and vibrato */
	for (int ch = 0; ch < 9; ch++) {
		int op = ch % 3 + ch / 3 * 8;

		w(0x20 + op, 0x21 + (ch & 3) * 0x40);	/* AM/VIB, multiplier */
		w(0x23 + op, 0x01 + (ch & 1) * 0x80);
		w(0x40 + op, 0x10 + ch * 3);		/* output level */
		w(0x43 + op, 0x00 + ch);
		w(0x60 + op, 0xf0 - ch * 0x11);		/* attack, decay */
		w(0x63 + op, 0xa3 + ch * 0x05);
		w(0x80 + op, 0x15 + ch * 0x10);		/* sustain, release */
		w(0x83 + op, 0x27 + ch * 0x10);
		w(0xe0 + op, ch & 3);			/* waveform */
		w(0xe3 + op, (ch + 1) & 3);
		w(0xc0 + ch, (ch & 7) << 1 | (ch & 1));	/* feedback, connection */
	}
	for (int step = 0; step < 16; step++) {
		for (int ch = 0; ch < 9; ch++) {
			int f = 0x150 + ch * 37 + step * 11;

			w(0xa0 + ch, f & 0xff);
			w(0xb0 + ch, (step + ch) % 3 ? 0x20 | (3 + ch % 4) << 2 | f >> 8 : (3 + ch % 4) << 2);
		}
		adlib_getsample(out + n, 22050 / 2);
		n += 22050 / 2;
	}
	fwrite(out, 2, n, stdout);
	return 0;
}
