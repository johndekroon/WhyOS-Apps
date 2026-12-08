// SPDX-License-Identifier: MIT
/*
 * bsound (bsound.h) in the sandbox's simulation (sandbox/test/sbsim.c) for a program that
 * cannot start a thread, as under qemu-riscv32. On the simulation's clock: what bsound's
 * thread would have asked of fill by now is asked for when the game takes the lock (before
 * it changes what fill reads), when it pauses or stops, and at the end. BSOUND_FILE=path
 * writes it there as bsound.c does; the file is then exact to a period of the game's time.
 *
 * Linked instead of bsound.c, and built without sbsim.h: the file is the computer's.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "bsound.h"

#define PERIOD_MAX	1008

int sim_clock_gettime(clockid_t id, struct timespec *t);

static unsigned int rate, channels, period;
static bsound_fill fill;
static void *user;
static int running, paused, locked;
static unsigned long long start_us, done;
static FILE *out;

static unsigned long long now_us(void)
{
	struct timespec t;

	sim_clock_gettime(CLOCK_MONOTONIC, &t);
	return (unsigned long long)t.tv_sec * 1000000 + (unsigned long long)t.tv_nsec / 1000;
}

static void catch_up(void)
{
	static int16_t buf[PERIOD_MAX * 2];
	unsigned long long due;

	if (!running || locked)
		return;
	due = (now_us() - start_us) * rate / 1000000 / period;
	for (; done < due; done++) {
		if (paused) {
			memset(buf, 0, period * 4);
		} else {
			fill(user, buf, period);
			if (channels == 1)
				for (int i = period - 1; i >= 0; i--)
					buf[2 * i] = buf[2 * i + 1] = buf[i];
		}
		if (out)
			fwrite(buf, 4, period, out);
	}
}

int bsound_start(unsigned int r, unsigned int ch, bsound_fill f, void *u)
{
	if (running || r < 8000 || r > 48000 || (ch != 1 && ch != 2) || !f)
		return -1;
	rate = r;
	channels = ch;
	fill = f;
	user = u;
	period = (rate / 50 + 8) & ~15u;
	if (period > PERIOD_MAX)
		period = PERIOD_MAX & ~15u;
	if (getenv("BSOUND_FILE") && !out) {
		out = fopen(getenv("BSOUND_FILE"), "wb");
		atexit(bsound_stop);
	}
	start_us = now_us();
	done = 0;
	running = 1;
	return 0;
}

unsigned int bsound_period(void)
{
	return period;
}

void bsound_lock(void)
{
	catch_up();
	locked = 1;
}

void bsound_unlock(void)
{
	locked = 0;
}

void bsound_pause(int on)
{
	catch_up();
	paused = on;
}

void bsound_stop(void)
{
	catch_up();
	running = 0;
	if (out)
		fflush(out);
}
