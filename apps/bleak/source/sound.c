// SPDX-License-Identifier: MIT
/*
 * BLEak's sounds (sound.h), through bsound (sdapps/sound/bsound.h) to the
 * output the Sound panel chose: Hunt's tick, once a second at -100 dBm up
 * to ten times a second at -40, and a two-note chime when a watched device
 * shows up. The thread runs only while there is something to play.
 */
#include <stdint.h>

#include "bsound.h"
#include "sound.h"

#define RATE	22050

static volatile int hunt_on, hunt_gap;	/* samples between ticks */
static volatile int chime_left;		/* samples of the chime still to play */
static int running;
static unsigned int since_tick, phase;

/* a quarter of a sine in 64 steps, for the chime's notes */
static const int16_t quarter[65] = {
	0, 804, 1608, 2410, 3212, 4011, 4808, 5602, 6393, 7179, 7962, 8739, 9512, 10278, 11039, 11793,
	12539, 13279, 14010, 14732, 15446, 16151, 16846, 17530, 18204, 18868, 19519, 20159, 20787, 21403, 22005, 22594,
	23170, 23731, 24279, 24811, 25329, 25832, 26319, 26790, 27245, 27683, 28105, 28510, 28898, 29268, 29621, 29956,
	30273, 30571, 30852, 31113, 31356, 31580, 31785, 31971, 32137, 32285, 32412, 32521, 32609, 32678, 32728, 32757,
	32767
};

static int sine(unsigned int p)		/* p: 256 steps a turn */
{
	unsigned int q = p & 255;

	if (q < 64)
		return quarter[q];
	if (q < 128)
		return quarter[128 - q];
	if (q < 192)
		return -quarter[q - 128];
	return -quarter[256 - q];
}

static void fill(void *user, int16_t *out, unsigned int frames)
{
	(void)user;
	for (unsigned int i = 0; i < frames; i++) {
		int v = 0;

		if (chime_left > 0) {	/* 880 Hz, then 1320 Hz, a quarter of the volume */
			int n = chime_left--, step = n > RATE * 3 / 10 / 2 ? 880 : 1320;

			phase += (unsigned int)(step * 256 * 256 / RATE);
			v = sine(phase >> 8) / 4;
			if (n < 200)	/* no click at the end */
				v = v * n / 200;
		}
		if (hunt_on) {		/* a tick: 4 ms of a decaying 2 kHz tone */
			if (since_tick < RATE * 4 / 1000)
				v += sine(since_tick * 2000 * 256 / RATE) * (int)(RATE * 4 / 1000 - since_tick) /
				     (RATE * 4 / 1000) / 3;
			if (++since_tick >= (unsigned int)hunt_gap)
				since_tick = 0;
		}
		out[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
	}
}

static void need(int on)
{
	if (on && !running)
		running = !bsound_start(RATE, 1, fill, 0);
	else if (!on && running) {
		bsound_stop();
		running = 0;
	}
}

void snd_hunt(int on, int rssi)
{
	int per_s = snd_ticks_per_s(rssi);

	bsound_lock();
	if (on == hunt_on && RATE / per_s == hunt_gap) {
		bsound_unlock();
		return;
	}
	hunt_gap = RATE / per_s;
	if (on && !hunt_on)
		since_tick = 0;
	hunt_on = on;
	bsound_unlock();
	need(on || chime_left > 0);
}

void snd_chime(void)
{
	need(1);
	bsound_lock();
	chime_left = RATE * 3 / 10;
	phase = 0;
	bsound_unlock();
}

void snd_idle(void)
{
	if (running && !hunt_on && chime_left <= 0)
		need(0);
}

void snd_stop(void)
{
	hunt_on = 0;
	chime_left = 0;
	need(0);
}

int snd_ticks_per_s(int rssi)
{
	return rssi <= -100 ? 1 : rssi >= -40 ? 10 : 1 + (rssi + 100) * 9 / 60;
}
