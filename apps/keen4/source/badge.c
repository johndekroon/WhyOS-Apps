// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Omnispeak on the badge: the panel, the keypad and the clock, on top of its null
 * backends, which keep the surfaces in memory at a byte a pixel.
 *
 * Video: the 320x200 window on the scrolling surface goes through the palette to
 * RGB565, repeated twice, and /dev/ppa scales that to the panel's whole width, 720x550
 * in the middle: the tall pixels of an EGA screen. In the sandbox the PPA reads while
 * the game goes on, so two buffers take turns. Without the PPA, or while it refuses,
 * the frame goes through /dev/fb0.
 *
 * Clock: the game counts in the interrupt of the PC's timer, and spins until that has
 * moved. There is no interrupt here: SD_GetTimeCount (patches/) calls SD_Badge_Clock,
 * which runs what the interrupt ran for the time that has passed. Whoever keeps asking
 * is waiting, so that is where the game sleeps.
 *
 * Sound: sound.c. The interrupt plays the music and the effects, so what it changes on the
 * AdLib or the PC speaker goes to sound.c with the end of each of its ticks, and is played
 * at the pace of those ticks.
 *
 * Keys: evdev events from the keypad, not grabbed (apprun reads it for the logo key).
 * Linux's key codes up to F10 are the PC's scan codes. The keypad's driver can send a
 * short press and its release together; the release then waits for the next look at
 * the keys, as the game only sees what is down when it looks.
 *
 * Tests: test_keen4.py runs this code in the sandbox's simulation. On the badge decimal
 * key codes written to /tmp/keen4.keys press keys for 100 ms (in the sandbox
 * /tmp/app-keen4/keen4.keys), and from then on what was drawn is in /tmp/keen4.where,
 * once a second.
 */
#define VL_Impl_GetBackend VL_NULL_GetBackend
#include "id_vl_null.c"
#undef VL_Impl_GetBackend
#define IN_Impl_GetBackend IN_NULL_GetBackend
#include "id_in_null.c"
#undef IN_Impl_GetBackend
#define SD_Impl_GetBackend SD_NULL_GetBackend
#include "id_sd_null.c"
#undef SD_Impl_GetBackend

#include <fcntl.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "wbppa.h"

#define PANEL		720
#define GAME_W		VL_EGAVGA_GFX_WIDTH
#define GAME_H		VL_EGAVGA_GFX_HEIGHT
#define SHOW_H		550			/* 200 at 22/16 of 2x */
#define SHOW_Y		((PANEL - SHOW_H) / 2)
#define PPA_Q		18			/* from 640 to 720, in sixteenths */
#define PPA_QY		22			/* from 400 to 550 */
#define FB_BAND		10			/* rows at a time through /dev/fb0 */
#define SPIN		32			/* looks at the clock that found no change */

#define FIFO		"/tmp/keen4.keys"
#define WHERE		"/tmp/keen4.where"

void Quit(const char *msg);

/* sound.c */
void sound_backend(SD_Backend *b);
void sound_timer(int16_t divisor);
void sound_tick(void);

static int fb_fd = -1, ppa_fd = -1, ev_fd = -1, fifo_fd = -1, fifo_used;
static long frames_ppa, frames_fb;
static uint16_t *doubled[2];
static int turn;
static volatile sig_atomic_t quit_sig;

/* ---- time ---------------------------------------------------------------- */

static int t0_rate = 140;

static long long now_us(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (long long)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static void sleep_ms(int ms)
{
	struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000 };

	nanosleep(&t, 0);
}

void SD_Badge_Clock(void)
{
	static long long next;
	static int idle;
	long long t = now_us();
	int ran = 0;

	if (SD_NULL_IsLocked)
		return;
	if (t - next > 1000000)		/* the first look, or back from standby */
		next = t;
	while (t >= next) {
		SDL_t0Service();
		sound_tick();
		next += 1000000 / t0_rate;
		ran = 1;
	}
	if (ran) {
		idle = 0;
	} else if (++idle >= SPIN) {
		idle = 0;
		sleep_ms(2);
	}
}

static void set_timer0(int16_t divisor)
{
	if (divisor > 0)
		t0_rate = PC_PIT_RATE / divisor;
	sound_timer(divisor);
}

/* The game waits here for a sound to end, without looking at the clock. */
static void wait_tick(void)
{
	sleep_ms(1);
	SD_Badge_Clock();
}

/* ---- the panel ----------------------------------------------------------- */

static void panel_rows(const uint16_t *rows, int y0, int n)
{
	pwrite(fb_fd, rows, (size_t)n * PANEL * 2, (off_t)y0 * PANEL * 2);
	/* c1urun answers before it has copied them, and the buffer is used again:
	 * any other call waits for it */
	lseek(fb_fd, 0, SEEK_CUR);
}

static void panel_open(void)
{
	static uint16_t black[PANEL * FB_BAND];

	fb_fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	ppa_fd = open(WB_PPA_DEV, O_RDONLY | O_CLOEXEC);
	for (int i = 0; i < 2; i++)
		doubled[i] = malloc(GAME_W * 2 * GAME_H * 2 * 2);
	if (fb_fd < 0 || !doubled[0] || !doubled[1])
		Quit("No panel, or no memory for its picture");
	for (int y = 0; y < PANEL; y += FB_BAND)
		panel_rows(black, y, y + FB_BAND <= PANEL ? FB_BAND : PANEL - y);
}

/* Scaled here, one band at a time. */
static void draw_fb(const uint16_t *picture)
{
	static uint16_t band[PANEL * FB_BAND];

	for (int y0 = 0; y0 < SHOW_H; y0 += FB_BAND) {
		int n = y0 + FB_BAND <= SHOW_H ? FB_BAND : SHOW_H - y0;

		for (int y = 0; y < n; y++) {
			const uint16_t *in = picture + (y0 + y) * GAME_H * 2 / SHOW_H * GAME_W * 2;
			uint16_t *out = band + y * PANEL;

			for (int x = 0; x < PANEL; x++)
				out[x] = in[x * GAME_W * 2 / PANEL];
		}
		panel_rows(band, SHOW_Y + y0, n);
	}
}

static void where_write(void)
{
	static long long next;
	char b[80];
	int fd, n;

	if (!fifo_used || now_us() < next)
		return;
	next = now_us() + 1000000;
	n = snprintf(b, sizeof(b), "ms %lld\nppa %ld\nfb %ld\n", now_us() / 1000, frames_ppa, frames_fb);
	fd = open(WHERE ".new", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0)
		return;
	if (write(fd, b, (size_t)n) == n)
		rename(WHERE ".new", WHERE);
	close(fd);
}

/* The game shows a frame the way a VGA did, at the next of 70 retraces a second, and
 * its waits for a key and its fades count on that. */
static void retrace(void)
{
	static long long next;
	long long t = now_us();

	if (t < next) {
		struct timespec w = { 0, (long)(next - t) * 1000 };

		nanosleep(&w, 0);
	} else {
		next = t;
	}
	next += 1000000 / 70;
}

/* A surface can end inside the window: the intro's is as wide as its text. */
static void present(void *surface, int scrlX, int scrlY, bool singleBuffered)
{
	const VL_NULL_Surface *s = surface;
	struct wb_ppa_scale p;
	uint32_t pal[16];
	uint16_t *d;
	int w = s->w - scrlX < GAME_W ? s->w - scrlX : GAME_W;
	int h = s->h - scrlY < GAME_H ? s->h - scrlY : GAME_H;

	(void)singleBuffered;
	if (fb_fd < 0)
		panel_open();
	retrace();
	d = doubled[turn];
	for (int i = 0; i < 16; i++) {
		const uint8_t *c = VL_EGARGBColorTable[vl_emuegavgaadapter.palette[i]];

		pal[i] = (uint32_t)((c[0] >> 3) << 11 | (c[1] >> 2) << 5 | c[2] >> 3) * 0x10001u;
	}
	if (w < GAME_W || h < GAME_H)
		memset(d, 0, GAME_W * 2 * GAME_H * 2 * 2);
	for (int y = 0; y < h; y++) {
		const uint8_t *in = (const uint8_t *)s->data + (y + scrlY) * s->w + scrlX;
		uint32_t *out = (uint32_t *)(d + y * 2 * GAME_W * 2);

		for (int x = 0; x < w; x++)
			out[x] = pal[in[x] & 15];
		memcpy(d + (y * 2 + 1) * GAME_W * 2, out, GAME_W * 2 * 2);
	}
	p = (struct wb_ppa_scale){ (uint32_t)(uintptr_t)d, GAME_W * 2, GAME_W * 2, GAME_H * 2, 0, SHOW_Y, PPA_Q, PPA_QY };
	if (ppa_fd >= 0 && ioctl(ppa_fd, WB_PPA_SCALE, &p) >= 0) {
		turn ^= 1;
		frames_ppa++;
	} else {
		draw_fb(d);
		frames_fb++;
	}
	where_write();
}

/* The game counts on a new surface being black. */
static void *create_surface(int w, int h, VL_SurfaceUsage usage)
{
	VL_NULL_Surface *s = VL_NULL_CreateSurface(w, h, usage);

	memset(s->data, 0, (size_t)w * (size_t)h);
	return s;
}

static void wait_vbls(int vbls) { sleep_ms(vbls > 0 ? vbls * 1000 / 70 : 1); }

/* ---- keys ---------------------------------------------------------------- */

static IN_ScanCode scan_code(int code)
{
	switch (code) {
	case 59: return IN_SC_Control;		/* square: jump */
	case 60: return IN_SC_Alt;		/* triangle: pogo */
	case 61: return IN_SC_Space;		/* cross: fire */
	case 62: return IN_SC_Enter;		/* circle: the status screen */
	case 63: return IN_SC_Backspace;	/* cloud: the score box */
	case 64: return IN_SC_F1;		/* diamond: help */
	case 97: return IN_SC_Control;
	case 100: return IN_SC_Alt;
	case 103: return IN_SC_UpArrow;
	case 105: return IN_SC_LeftArrow;
	case 106: return IN_SC_RightArrow;
	case 108: return IN_SC_DownArrow;
	case 111: return IN_SC_Delete;
	}
	return code < 59 ? code : IN_SC_None;
}

static void key_event(int code, int value)
{
	IN_ScanCode sc = scan_code(code);

	if (sc == IN_SC_None)
		return;
	if (value)
		IN_HandleKeyDown(sc, false);
	else
		IN_HandleKeyUp(sc, false);
}

static struct { int code; long long up; } held[8];

static void fifo_keys(void)
{
	char b[64];
	int n = fifo_fd >= 0 ? (int)read(fifo_fd, b, sizeof(b)) : 0, code = -1;

	for (int i = 0; i < n; i++) {
		if (b[i] >= '0' && b[i] <= '9') {
			code = (code < 0 ? 0 : code) * 10 + b[i] - '0';
		} else if (code >= 0) {
			key_event(code, 1);
			for (int k = 0; k < 8; k++)
				if (!held[k].code) {
					held[k].code = code;
					held[k].up = now_us() + 100000;
					break;
				}
			fifo_used = 1;
			code = -1;
		}
	}
	for (int k = 0; k < 8; k++)
		if (held[k].code && now_us() >= held[k].up) {
			key_event(held[k].code, 0);
			held[k].code = 0;
		}
}

static void pump_events(void)
{
	static int later[8], later_n;
	struct { unsigned int sec, usec; unsigned short type, code; int value; } e;	/* 32-bit input_event */
	int down[8], down_n = 0, n = later_n;

	if (quit_sig)
		Quit(0);
	later_n = 0;
	for (int i = 0; i < n; i++)
		key_event(later[i], 0);
	while (read(ev_fd, &e, sizeof(e)) == (ssize_t)sizeof(e)) {
		int now = 0;

		if (e.type != 1)
			continue;
		for (int i = 0; i < down_n; i++)
			now |= down[i] == e.code;
		if (!e.value && now && later_n < 8) {
			later[later_n++] = e.code;
			continue;
		}
		key_event(e.code, e.value);
		if (e.value && down_n < 8)
			down[down_n++] = e.code;
	}
	fifo_keys();
}

static void wait_key(void)
{
	IN_SetLastScan(IN_SC_None);
	while (IN_GetLastScan() == IN_SC_None) {
		pump_events();
		sleep_ms(4);
	}
}

static void on_signal(int s)
{
	(void)s;
	quit_sig = 1;
}

static void keys_end(void)
{
	if (fifo_fd >= 0)
		unlink(FIFO);
}

static void keys_start(bool disableJoysticks)
{
	(void)disableJoysticks;
	signal(SIGTERM, on_signal);
	signal(SIGHUP, on_signal);
	ev_fd = open("/dev/input/event0", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (!mkfifo(FIFO, 0600))
		fifo_fd = open(FIFO, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	atexit(keys_end);
}

/* ---- the backends -------------------------------------------------------- */

VL_Backend *VL_Impl_GetBackend(void)
{
	VL_Backend *b = VL_NULL_GetBackend();

	b->createSurface = create_surface;
	b->present = present;
	b->waitVBLs = wait_vbls;
	return b;
}

IN_Backend *IN_Impl_GetBackend(void)
{
	IN_Backend *b = IN_NULL_GetBackend();

	b->startup = keys_start;
	b->pumpEvents = pump_events;
	b->waitKey = wait_key;
	return b;
}

SD_Backend *SD_Impl_GetBackend(void)
{
	SD_Backend *b = SD_NULL_GetBackend();

	sound_backend(b);
	b->setTimer0 = set_timer0;
	b->waitTick = wait_tick;
	return b;
}
