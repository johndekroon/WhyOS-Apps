/* SPDX-License-Identifier: MIT */
/* BLEak's sounds (sound.c): Hunt's tick and the watch list's chime. */
#pragma once

void snd_hunt(int on, int rssi);	/* the tick, at the rate for rssi; off with on 0 */
void snd_chime(void);			/* a watched device showed up */
void snd_idle(void);			/* stops the sound thread when nothing plays */
void snd_stop(void);			/* everything off (a pause, the end) */
int snd_ticks_per_s(int rssi);		/* 1 at -100 dBm to 10 at -40 */
