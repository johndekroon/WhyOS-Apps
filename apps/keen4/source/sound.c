// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Commander Keen 4's sound on the badge: the AdLib (DOSBox's OPL emulator, which Omnispeak
 * has) and the PC speaker, at 22050 Hz in one channel through bsound (sdapps/sound/bsound.h).
 *
 * The game runs the interrupt of the PC's timer in its own thread (badge.c), and that is
 * where the music and the effects change the chip's registers. Each change goes into a
 * queue, with a mark at the end of each tick, and bsound's thread plays the ticks in order:
 * a tick's changes, then that tick's samples. So a note lasts as long as the game meant,
 * also when the game ran several ticks at once. Ticks that wait more than 40 ms are played
 * a quarter shorter until the queue is back under that; past a quarter of a second, a tick's
 * changes join the next tick's.
 *
 * Without an output bsound asks for nothing and the queue fills up. From then on the game
 * only keeps what each register holds, and the sound thread starts from that when it plays
 * again.
 */
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "id_sd.h"
#include "opl/dbopl.h"

#include "bsound.h"

#define RATE		22050
#define PIT		1193182
#define QUEUE		4096			/* changes and ticks; a power of two */
#define TICK		0x10000u		/* the end of a tick */
#define SPEAKER		0x20000u		/* | the speaker's divisor, 0 for off */
#define TIMER		0x40000u		/* | the timer's divisor */
#define BLOCK		512			/* samples the emulator makes at a time */
#define BEEP		5000			/* the speaker's level */

/* between the threads, under lock */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t queue[QUEUE];
static unsigned int head, tail, ticks;
static int lost;				/* the queue was full */

/* the game's: what it set last */
static uint8_t regs[256];
static int speaker, divisor = 8514, started;

/* the sound thread's */
static Chip chip;
static int beep_div, beep_level, tick_div = 8514, left;
static uint32_t beep_count, part;

static void put(uint32_t e)
{
	if (!started)
		return;
	pthread_mutex_lock(&lock);
	if (lost || (e == TICK && ticks >= (unsigned int)(PIT / divisor / 4))) {
		/* nothing to add, or a quarter of a second waits: on with the next tick */
	} else if (head - tail < QUEUE) {
		queue[head++ & (QUEUE - 1)] = e;
		ticks += e == TICK;
	} else {
		lost = 1;
	}
	pthread_mutex_unlock(&lock);
}

static void al_out(uint8_t reg, uint8_t val)
{
	regs[reg] = val;
	put((uint32_t)reg << 8 | val);
}

static void spk_on(bool on, int freq)
{
	speaker = on ? freq & 0xffff : 0;
	put(SPEAKER | speaker);
}

void sound_timer(int16_t div)
{
	if (div <= 0)
		return;
	divisor = div;
	put(TIMER | (uint16_t)div);
}

void sound_tick(void)
{
	put(TICK);
}

/* ---- the sound thread ---------------------------------------------------- */

static void apply(uint32_t e)
{
	if (e & SPEAKER) {
		beep_div = e & 0xffff;
		beep_count = 0;
		beep_level = beep_div ? BEEP : 0;
	} else if (e & TIMER) {
		tick_div = e & 0xffff;
	} else {
		Chip__WriteReg(&chip, e >> 8, e & 0xff);
	}
}

/* The changes up to the next tick's end, and that tick's samples in left; 0 if none waits. */
static int next_tick(void)
{
	unsigned int n, behind = 0;
	int got = 0;

	pthread_mutex_lock(&lock);
	while (tail != head) {
		uint32_t e = queue[tail++ & (QUEUE - 1)];

		if (e == TICK) {
			behind = --ticks;
			got = 1;
			break;
		}
		apply(e);
	}
	pthread_mutex_unlock(&lock);
	if (!got)
		return 0;
	/* RATE * divisor / PIT samples a tick, the remainder carried on */
	part += (uint32_t)RATE * (uint32_t)tick_div;
	n = part / PIT;
	part %= PIT;
	if (behind * n > RATE / 25)
		n -= n / 4;
	left = (int)n;
	return 1;
}

static void render(int16_t *out, unsigned int n)
{
	static Bit32s buf[BLOCK];

	while (n) {
		unsigned int k = n < BLOCK ? n : BLOCK;

		Chip__GenerateBlock2(&chip, k, buf);
		for (unsigned int i = 0; i < k; i++) {
			int32_t s = 2 * buf[i];

			s = s > 16383 ? 16383 : s < -16384 ? -16384 : s;
			if (beep_div) {
				/* a square wave of PIT / divisor Hz */
				s += beep_level;
				beep_count += 2 * PIT;
				if (beep_count >= (uint32_t)RATE * beep_div) {
					beep_count %= (uint32_t)RATE * beep_div;
					beep_level = -beep_level;
				}
			}
			*out++ = (int16_t)s;
		}
		n -= k;
	}
}

static void fill(void *user, int16_t *out, unsigned int frames)
{
	(void)user;
	pthread_mutex_lock(&lock);
	if (lost) {
		/* start again from where the game is now */
		tail = head;
		ticks = 0;
		lost = 0;
		left = 0;
		for (int r = 0; r < 256; r++)
			Chip__WriteReg(&chip, r, regs[r]);
		apply(SPEAKER | speaker);
		tick_div = divisor;
	}
	pthread_mutex_unlock(&lock);
	while (frames) {
		unsigned int n;

		if (!left && !next_tick()) {
			render(out, frames);	/* the game is late: the chip as it is */
			return;
		}
		n = (unsigned int)left < frames ? (unsigned int)left : frames;
		render(out, n);
		out += n;
		frames -= n;
		left -= (int)n;
	}
}

static void start(void)
{
	DBOPL_InitTables();
	Chip__Chip(&chip);
	Chip__Setup(&chip, RATE);
	started = bsound_start(RATE, 1, fill, NULL) == 0;
}

static void stop(void)
{
	bsound_stop();
	started = 0;
}

static unsigned int detect(void)
{
	return SD_CARD_PC_SPEAKER | SD_CARD_OPL2;
}

void sound_backend(SD_Backend *b)
{
	b->startup = start;
	b->shutdown = stop;
	b->alOut = al_out;
	b->pcSpkOn = spk_on;
	b->detect = detect;
}
