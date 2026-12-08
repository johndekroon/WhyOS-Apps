// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Duke Nukem 3D's SDL on the badge: the panel, the keypad and the clock.
 *
 * Video: the engine draws 320x200 in 8 bits. Each frame goes through the palette
 * to RGB565 and /dev/ppa scales it to the panel's whole width, 720x550 in the
 * middle: the tall pixels of a VGA screen. Not repeated twice first as wbppa.h
 * says for pixel art: that takes four times the memory traffic of a frame, and a
 * 3D game wants the frames more than sharp edges. In the sandbox the PPA reads
 * while the game goes on, so two buffers take turns. Without the PPA, or while it
 * refuses, the frame goes through /dev/fb0.
 *
 * Keys: evdev events from the keypad, not grabbed (apprun reads it for the logo
 * key). The symbol keys are what the thumbs need most; see key_map.
 *
 * Audio: the game's mixer (audiolib/, 22050 Hz in one channel, patches/) is SDL's
 * callback, called by bsound's thread (sdapps/sound/bsound.h). The game takes the
 * lock around every change to the mixer's lists, and the mixer takes it again
 * inside the callback when a sound ends: there it already has it.
 *
 * Tests: test_duke3d.py runs this code in the sandbox's simulation. On the badge
 * decimal key codes written to /tmp/duke3d.keys press keys for 100 ms (in the
 * sandbox /tmp/app-duke3d/duke3d.keys), and from then on what was drawn is in
 * /tmp/duke3d.where, once a second.
 */
#include "SDL.h"

#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "bsound.h"
#include "wbppa.h"

#define PANEL		720
#define GAME_W		320
#define GAME_H		200
#define SHOW_H		550
#define SHOW_Y		((PANEL - SHOW_H) / 2)
#define PPA_Q		36			/* from 320 to 720, in sixteenths */
#define PPA_QY		44			/* from 200 to 550 */
#define FB_BAND		10			/* rows at a time through /dev/fb0 */

#define FIFO		"/tmp/duke3d.keys"
#define WHERE		"/tmp/duke3d.where"

void setGameDir(char *dir);

int16_t lcdpal[256];
int keyMode;		/* the menu's, here since the engine's port keeps it with the keys */

static int fb_fd = -1, ppa_fd = -1, ev_fd = -1, fifo_fd = -1, fifo_used;
static long frames_ppa, frames_fb;
static Uint16 *frame[2];
static int turn;
static SDL_Surface screen;
static SDL_PixelFormat format8 = { .BitsPerPixel = 8, .BytesPerPixel = 1 };
static volatile sig_atomic_t quit_sig;
static int shift, ctrl, alt;

static SDL_Event queue[16];
static int queue_n;

/* ---- time ---------------------------------------------------------------- */

Uint32 SDL_GetTicks(void)
{
	static long t0_s;
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	if (!t0_s)
		t0_s = t.tv_sec;
	return (Uint32)(t.tv_sec - t0_s) * 1000 + (Uint32)(t.tv_nsec / 1000000);
}

void SDL_Delay(Uint32 ms)
{
	struct timespec t = { (time_t)(ms / 1000), (long)(ms % 1000) * 1000000 };

	nanosleep(&t, 0);
}

/* ---- the system ---------------------------------------------------------- */

static void on_signal(int s)
{
	(void)s;
	quit_sig = 1;
}

/*
 * The card keeps what is written in memory for a while: a reset would lose a game the game
 * has called saved. (Its own headers take the name sync for something else.)
 */
void keep_on_card(void)
{
	sync();
}

int SDL_Init(Uint32 flags)
{
	static char dir[256];
	const char *data = getenv("APP_DATA");

	(void)flags;
	signal(SIGTERM, on_signal);
	signal(SIGHUP, on_signal);
	/* settings and saves, and the player's duke3d.grp (or one in APP_DIR) */
	snprintf(dir, sizeof(dir), "%s", data ? data : ".");
	setGameDir(dir);
	return 0;
}

void SDL_Quit(void)
{
	if (fifo_fd >= 0)
		unlink(FIFO);
	keep_on_card();		/* the settings */
}

int SDL_InitSubSystem(Uint32 flags) { return flags & SDL_INIT_AUDIO ? 0 : -1; }
void SDL_QuitSubSystem(Uint32 flags) { (void)flags; }
void SDL_InitSD(void) { }
Uint32 SDL_WasInit(Uint32 flags) { return flags; }
void SDL_ClearError(void) { }
char *SDL_GetError(void) { return "not on the badge"; }
int SDL_putenv(const char *var) { (void)var; return 0; }

const SDL_version *SDL_Linked_Version(void)
{
	static const SDL_version v = { SDL_MAJOR_VERSION, SDL_MINOR_VERSION, SDL_PATCHLEVEL };

	return &v;
}

/* only the reverb takes these, and the mixer has none (patches/): nothing to wait for */
SDL_mutex *SDL_CreateMutex(void) { return (SDL_mutex *)&queue_n; }
void SDL_DestroyMutex(SDL_mutex *m) { (void)m; }
int SDL_LockMutex(SDL_mutex *m) { (void)m; return 0; }
int SDL_UnlockMutex(SDL_mutex *m) { (void)m; return 0; }

void *heap_caps_malloc(size_t size, uint32_t caps) { (void)caps; return malloc(size); }
void heap_caps_free(void *p) { free(p); }
void heap_caps_print_heap_info(uint32_t caps) { (void)caps; }

/* ---- audio --------------------------------------------------------------- */

static SDL_AudioSpec audio;
static int audio_open, lock_depth, locked;
static pthread_t cb_thread;
static volatile int in_cb;

static void audio_fill(void *user, int16_t *out, unsigned int frames)
{
	(void)user;
	cb_thread = pthread_self();
	in_cb = 1;
	audio.callback(audio.userdata, (Uint8 *)out, (int)(frames * audio.channels * 2));
	in_cb = 0;
}

/* 16 bits at the rate and channels asked for; opened paused, as SDL does */
int SDL_OpenAudio(SDL_AudioSpec *want, SDL_AudioSpec *got)
{
	if (audio_open || want->format != AUDIO_S16SYS || !want->callback)
		return -1;
	audio = *want;
	bsound_pause(1);
	if (bsound_start((unsigned int)want->freq, want->channels, audio_fill, 0))
		return -1;
	audio.samples = (Uint16)bsound_period();
	audio.size = audio.samples * audio.channels * 2U;
	audio_open = 1;
	if (got)
		*got = audio;
	return 0;
}

void SDL_PauseAudio(int on)
{
	bsound_pause(on);
}

/* the callback's own calls: it has the lock */
static int in_callback(void)
{
	return in_cb && pthread_equal(pthread_self(), cb_thread);
}

void SDL_LockAudio(void)
{
	if (in_callback())
		return;
	if (lock_depth++ == 0 && audio_open) {
		bsound_lock();
		locked = 1;
	}
}

void SDL_UnlockAudio(void)
{
	if (in_callback() || lock_depth == 0)
		return;
	if (--lock_depth == 0 && locked) {
		locked = 0;
		bsound_unlock();
	}
}

/* The game closes it with the lock held: the thread must get past it to end. */
void SDL_CloseAudio(void)
{
	if (!audio_open)
		return;
	if (locked) {
		locked = 0;
		bsound_unlock();
	}
	bsound_stop();
	audio_open = 0;
}

/* ---- the panel ----------------------------------------------------------- */

static void panel_rows(const Uint16 *rows, int y0, int n)
{
	pwrite(fb_fd, rows, (size_t)n * PANEL * 2, (off_t)y0 * PANEL * 2);
	/* c1urun answers before it has copied them, and the buffer is used again:
	 * any other call waits for it */
	lseek(fb_fd, 0, SEEK_CUR);
}

static void panel_clear(void)
{
	static Uint16 black[PANEL * FB_BAND];

	for (int y = 0; y < PANEL; y += FB_BAND)
		panel_rows(black, y, y + FB_BAND <= PANEL ? FB_BAND : PANEL - y);
}

/* Scaled here, one band at a time. */
static void draw_fb(const Uint16 *pic)
{
	static Uint16 band[PANEL * FB_BAND];

	for (int y0 = 0; y0 < SHOW_H; y0 += FB_BAND) {
		int n = y0 + FB_BAND <= SHOW_H ? FB_BAND : SHOW_H - y0;

		for (int y = 0; y < n; y++) {
			const Uint16 *in = pic + (y0 + y) * GAME_H / SHOW_H * GAME_W;
			Uint16 *out = band + y * PANEL;

			for (int x = 0; x < PANEL; x++)
				out[x] = in[x * GAME_W / PANEL];
		}
		panel_rows(band, SHOW_Y + y0, n);
	}
}

/* 0 if the PPA would not. */
static int draw_ppa(const Uint16 *pic)
{
	struct wb_ppa_scale s = { (uint32_t)(uintptr_t)pic, GAME_W, GAME_W, GAME_H, 0, SHOW_Y, PPA_Q, PPA_QY };

	if (ppa_fd < 0 || ioctl(ppa_fd, WB_PPA_SCALE, &s) < 0)
		return 0;
	turn ^= 1;
	return 1;
}

SDL_Surface *SDL_GetVideoSurface(void) { return screen.pixels ? &screen : 0; }

SDL_Surface *SDL_SetVideoMode(int w, int h, int bpp, Uint32 flags)
{
	(void)w, (void)h, (void)bpp, (void)flags;
	if (screen.pixels)
		return &screen;
	fb_fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	ppa_fd = open(WB_PPA_DEV, O_RDONLY | O_CLOEXEC);
	ev_fd = open("/dev/input/event0", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fb_fd < 0)
		return 0;
	if (mkfifo(FIFO, 0600) == 0 || access(FIFO, R_OK) == 0)
		fifo_fd = open(FIFO, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	screen.format = &format8;
	screen.w = GAME_W;
	screen.h = GAME_H;
	screen.pitch = GAME_W;
	screen.pixels = calloc(GAME_W, GAME_H);
	frame[0] = malloc(GAME_W * GAME_H * 2);
	frame[1] = malloc(GAME_W * GAME_H * 2);
	if (!screen.pixels || !frame[0] || !frame[1])
		return 0;
	panel_clear();
	return &screen;
}

void SDL_FreeSurface(SDL_Surface *s) { (void)s; }
int SDL_LockSurface(SDL_Surface *s) { (void)s; return 0; }
void SDL_UnlockSurface(SDL_Surface *s) { (void)s; }
void SDL_LockDisplay(void) { }
void SDL_UnlockDisplay(void) { }
int SDL_SaveBMP(SDL_Surface *s, const char *file) { (void)s, (void)file; return -1; }
int SDL_ShowCursor(int on) { (void)on; return 0; }
void SDL_WM_SetCaption(const char *title, const char *icon) { (void)title, (void)icon; }
void SDL_WM_SetIcon(SDL_Surface *icon, Uint8 *mask) { (void)icon, (void)mask; }
SDL_GrabMode SDL_WM_GrabInput(SDL_GrabMode mode) { return mode; }

int SDL_FillRect(SDL_Surface *s, SDL_Rect *rect, Uint32 color)
{
	(void)rect;
	memset(s->pixels, (int)color, (size_t)s->pitch * (size_t)s->h);
	return 0;
}

int SDL_SetColors(SDL_Surface *s, SDL_Color *colors, int first, int n)
{
	(void)s;
	for (int i = first; i < first + n && i < 256; i++)
		lcdpal[i] = (int16_t)((colors[i].r & 0xf8) << 8 | (colors[i].g & 0xfc) << 3 | colors[i].b >> 3);
	return 1;
}

void SDL_UpdateRect(SDL_Surface *s, Sint32 x, Sint32 y, Sint32 w, Sint32 h)
{
	const Uint8 *in = s->pixels;
	Uint16 *out = frame[turn];

	(void)x, (void)y, (void)w, (void)h;
	for (int i = 0; i < GAME_W * GAME_H; i++)
		out[i] = (Uint16)lcdpal[in[i]];
	if (draw_ppa(out)) {
		frames_ppa++;
	} else {
		draw_fb(out);
		frames_fb++;
	}
}

int SDL_Flip(SDL_Surface *s)
{
	SDL_UpdateRect(s, 0, 0, 0, 0);
	return 0;
}

SDL_VideoInfo *SDL_GetVideoInfo(void)
{
	static SDL_VideoInfo info;

	return &info;
}

char *SDL_VideoDriverName(char *name, int n)
{
	snprintf(name, (size_t)n, "badge");
	return name;
}

SDL_Rect **SDL_ListModes(SDL_PixelFormat *f, Uint32 flags)
{
	static SDL_Rect mode = { 0, 0, GAME_W, GAME_H };
	static SDL_Rect *modes[] = { &mode, 0 };

	(void)f, (void)flags;
	return modes;
}

/* ---- keys ---------------------------------------------------------------- */

/* Linux key codes (linux/input-event-codes.h) as SDL's. */
static const int key_map[128] = {
	[1] = SDLK_ESCAPE,
	[2] = SDLK_1, [3] = SDLK_2, [4] = SDLK_3, [5] = SDLK_4, [6] = SDLK_5,
	[7] = SDLK_6, [8] = SDLK_7, [9] = SDLK_8, [10] = SDLK_9, [11] = SDLK_0,
	[12] = SDLK_MINUS, [13] = SDLK_EQUALS, [14] = SDLK_BACKSPACE, [15] = SDLK_TAB,
	[16] = SDLK_q, [17] = SDLK_w, [18] = SDLK_e, [19] = SDLK_r, [20] = SDLK_t,
	[21] = SDLK_y, [22] = SDLK_u, [23] = SDLK_i, [24] = SDLK_o, [25] = SDLK_p,
	[26] = SDLK_LEFTBRACKET, [27] = SDLK_RIGHTBRACKET, [28] = SDLK_RETURN, [29] = SDLK_LCTRL,
	[30] = SDLK_a, [31] = SDLK_s, [32] = SDLK_d, [33] = SDLK_f, [34] = SDLK_g,
	[35] = SDLK_h, [36] = SDLK_j, [37] = SDLK_k, [38] = SDLK_l, [39] = SDLK_SEMICOLON,
	[40] = SDLK_QUOTE, [41] = SDLK_BACKQUOTE, [42] = SDLK_LSHIFT, [43] = SDLK_BACKSLASH,
	[44] = SDLK_z, [45] = SDLK_x, [46] = SDLK_c, [47] = SDLK_v, [48] = SDLK_b,
	[49] = SDLK_n, [50] = SDLK_m, [51] = SDLK_COMMA, [52] = SDLK_PERIOD, [53] = SDLK_SLASH,
	[54] = SDLK_RSHIFT, [56] = SDLK_LALT, [57] = SDLK_SPACE,
	/* square, triangle, cross, circle (F1..F4): fire, open, jump, crouch */
	[59] = SDLK_LCTRL, [60] = SDLK_SPACE, [61] = SDLK_a, [62] = SDLK_z,
	/* cloud and diamond (F5, F6): the map and the item in hand */
	[63] = SDLK_TAB, [64] = SDLK_RETURN,
	[97] = SDLK_RCTRL, [100] = SDLK_RALT,
	[103] = SDLK_UP, [105] = SDLK_LEFT, [106] = SDLK_RIGHT, [108] = SDLK_DOWN,
	[111] = SDLK_DELETE,
};

static void push(const SDL_Event *ev)
{
	if (queue_n < (int)(sizeof(queue) / sizeof(queue[0])))
		queue[queue_n++] = *ev;
}

static void key_event(int code, int value)
{
	int sym = code >= 0 && code < 128 ? key_map[code] : 0;
	SDL_Event ev;

	if (!sym || value == 2)		/* the game keeps a key down itself */
		return;
	if (sym == SDLK_LSHIFT || sym == SDLK_RSHIFT)
		shift = value != 0;
	if (sym == SDLK_LCTRL || sym == SDLK_RCTRL)
		ctrl = value != 0;
	if (sym == SDLK_LALT || sym == SDLK_RALT)
		alt = value != 0;
	memset(&ev, 0, sizeof(ev));
	ev.key.type = value ? SDL_KEYDOWN : SDL_KEYUP;
	ev.key.state = value ? SDL_PRESSED : SDL_RELEASED;
	ev.key.keysym.sym = sym;
	ev.key.keysym.mod = (Uint16)((shift ? KMOD_SHIFT : 0) | (ctrl ? KMOD_CTRL : 0) | (alt ? KMOD_ALT : 0));
	push(&ev);
}

SDL_Keymod SDL_GetModState(void)
{
	return (SDL_Keymod)((shift ? KMOD_SHIFT : 0) | (ctrl ? KMOD_CTRL : 0) | (alt ? KMOD_ALT : 0));
}

void SDL_SetModState(SDL_Keymod mod) { (void)mod; }

/* ---- tests --------------------------------------------------------------- */

static struct { int code; Uint32 up; } held[8];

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
					held[k].up = SDL_GetTicks() + 100;
					break;
				}
			fifo_used = 1;
			code = -1;
		}
	}
	for (int k = 0; k < 8; k++)
		if (held[k].code && SDL_GetTicks() >= held[k].up) {
			key_event(held[k].code, 0);
			held[k].code = 0;
		}
}

static void where_write(void)
{
	static Uint32 next;
	char b[80];
	int fd, n;

	if (!fifo_used || SDL_GetTicks() < next)
		return;
	next = SDL_GetTicks() + 1000;
	n = snprintf(b, sizeof(b), "ms %u\nppa %ld\nfb %ld\n", (unsigned)SDL_GetTicks(), frames_ppa, frames_fb);
	fd = open(WHERE ".new", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0)
		return;
	if (write(fd, b, (size_t)n) == n)
		rename(WHERE ".new", WHERE);
	close(fd);
}

int SDL_PollEvent(SDL_Event *ev)
{
	struct { unsigned int sec, usec; unsigned short type, code; int value; } e;	/* 32-bit input_event */

	while (queue_n < 12 && ev_fd >= 0 && read(ev_fd, &e, sizeof(e)) == (ssize_t)sizeof(e))
		if (e.type == 1)
			key_event(e.code, e.value);
	fifo_keys();
	where_write();
	if (quit_sig) {
		memset(ev, 0, sizeof(*ev));
		ev->type = SDL_QUIT;
		return 1;
	}
	if (!queue_n)
		return 0;
	*ev = queue[0];
	memmove(queue, queue + 1, (size_t)--queue_n * sizeof(queue[0]));
	return 1;
}

/* ---- what a badge does not have ------------------------------------------ */

Uint8 SDL_GetMouseState(int *x, int *y) { if (x) *x = 0; if (y) *y = 0; return 0; }
Uint8 SDL_GetRelativeMouseState(int *x, int *y) { return SDL_GetMouseState(x, y); }
void SDL_WarpMouse(Uint16 x, Uint16 y) { (void)x, (void)y; }

int SDL_NumJoysticks(void) { return 0; }
const char *SDL_JoystickName(int i) { (void)i; return "none"; }
SDL_Joystick *SDL_JoystickOpen(int i) { (void)i; return 0; }
void SDL_JoystickClose(SDL_Joystick *j) { (void)j; }
int SDL_JoystickNumAxes(SDL_Joystick *j) { (void)j; return 0; }
int SDL_JoystickNumButtons(SDL_Joystick *j) { (void)j; return 0; }
int SDL_JoystickNumHats(SDL_Joystick *j) { (void)j; return 0; }
int SDL_JoystickNumBalls(SDL_Joystick *j) { (void)j; return 0; }
void SDL_JoystickUpdate(void) { }
Sint16 SDL_JoystickGetAxis(SDL_Joystick *j, int a) { (void)j, (void)a; return 0; }
Uint8 SDL_JoystickGetHat(SDL_Joystick *j, int h) { (void)j, (void)h; return 0; }
Uint8 SDL_JoystickGetButton(SDL_Joystick *j, int b) { (void)j, (void)b; return 0; }

void Setup_UnstableNetworking(void) { }
void Setup_StableNetworking(void) { }

/* one player, alone */
extern short numplayers, myconnectindex, connecthead, connectpoint2[];

void initmultiplayers(int mode, int rate, int priority)
{
	(void)mode, (void)rate, (void)priority;
	numplayers = 1;
	myconnectindex = connecthead = 0;
	connectpoint2[0] = -1;
}

void sendlogon(void) { }
void sendlogoff(void) { }
void sendpacket(long to, char *data, long n) { (void)to, (void)data, (void)n; }
void setpackettimeout(long a, long b) { (void)a, (void)b; }
short getpacket(short *from, char *data) { (void)from, (void)data; return 0; }
int getoutputcirclesize(void) { return 0; }
void flushpackets(void) { }
void genericmultifunction(long to, char *data, long n, long what) { (void)to, (void)data, (void)n, (void)what; }

/* ---- what the port's linker left out ------------------------------------- */

/*
 * What the tile cache may take. The game asks for 0.9 MB more after it, apprun ends an app
 * that leaves the user pool under 1 MB, and just after a boot netd's ntpd and another program
 * run beside the game, 636 KB each, so the cache stops short of POOL_KEEP. Without
 * /proc/userpool: what it asks for.
 */
#define POOL_KEEP	(3584L << 10)
#define CACHE_MIN	(1L << 20)

long tile_cache_size(long want)
{
	char b[128], *p;
	int fd = open("/proc/userpool", O_RDONLY | O_CLOEXEC), n;
	long room;

	if (fd < 0)
		return want;
	n = (int)read(fd, b, sizeof(b) - 1);
	close(fd);
	b[n > 0 ? n : 0] = 0;
	p = strstr(b, "free ");
	if (!p)
		return want;
	room = atol(p + 5) - POOL_KEEP;
	return room > want ? want : room < CACHE_MIN ? CACHE_MIN : room;
}

void *kmalloc(size_t n) { return malloc(n); }
void *kkmalloc(size_t n) { return malloc(n); }
void kkfree(void *p) { free(p); }
void printchrasm(int x, int n, int c) { (void)x, (void)n, (void)c; }	/* a DOS text screen */
void spi_lcd_clear(void) { }
int getch(void) { return 0; }
int Z_AvailHeap(void) { return 8 * 1024 * 1024; }	/* above what the game asks for: the tiles take what they get */
#undef assert
void assert(int ok) { (void)ok; }			/* the game calls it without assert.h */
