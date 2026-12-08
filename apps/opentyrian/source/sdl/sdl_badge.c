// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * OpenTyrian's SDL on the badge: the panel, the keypad and the clock.
 *
 * Video: the game draws 320x200 through its palette into a texture in RGB565
 * (patches/, where upstream's is 32 bits, with the scaler None). Each frame is repeated twice and
 * /dev/ppa scales that to the panel's whole width, 720x550 in the middle: the
 * tall pixels of a VGA screen. In the sandbox the PPA reads while the game goes
 * on, so two buffers take turns. Without the PPA, or while it refuses, the frame
 * goes through /dev/fb0.
 *
 * Keys: evdev events from the keypad, not grabbed (apprun reads it for the logo
 * key). The symbol keys stand in for what a keyboard has further away; see
 * key_map.
 *
 * Audio: the callback runs in bsound's thread (sdapps/sound/bsound.h), at 22050 Hz
 * rather than the 44100 the game asks for: the OPL emulation of its music costs
 * core 1 half as much. Its effects are 8-bit at 11025 Hz; SDL_ConvertAudio makes
 * them 16-bit at the rate the device has.
 *
 * Tests: test_opentyrian.py runs this code in the sandbox's simulation. On the badge
 * decimal key codes written to /tmp/opentyrian.keys press keys for 100 ms (in the
 * sandbox /tmp/app-opentyrian/opentyrian.keys), and from then on what was drawn is in
 * /tmp/opentyrian.where, once a second.
 */
#include "SDL.h"

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "bsound.h"
#include "wbppa.h"

#define PANEL		720
#define GAME_W		320
#define GAME_H		200
#define SHOW_H		550			/* 200 at 22/16 of 2x */
#define SHOW_Y		((PANEL - SHOW_H) / 2)
#define PPA_Q		18			/* from 640 to 720, in sixteenths */
#define PPA_QY		22			/* from 400 to 550 */
#define FB_BAND		10			/* rows at a time through /dev/fb0 */

struct SDL_Texture {
	int w, h;
	Uint16 *pixels;
};

#define FIFO		"/tmp/opentyrian.keys"
#define WHERE		"/tmp/opentyrian.where"

static int fb_fd = -1, ppa_fd = -1, ev_fd = -1, fifo_fd = -1, fifo_used;
static long frames_ppa, frames_fb;
static Uint16 *doubled[2];
static int turn;
static SDL_Texture *shown;
static volatile sig_atomic_t quit_sig;
static int text_input;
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

int SDL_Init(Uint32 flags)
{
	const char *config = getenv("APP_CONFIG");

	(void)flags;
	signal(SIGTERM, on_signal);
	signal(SIGHUP, on_signal);
	if (config)		/* the game's settings and saves: $XDG_CONFIG_HOME/opentyrian */
		setenv("XDG_CONFIG_HOME", config, 1);
	return 0;
}

void SDL_Quit(void)
{
	if (fifo_fd >= 0)
		unlink(FIFO);
}

int SDL_InitSubSystem(Uint32 flags)
{
	return flags & SDL_INIT_JOYSTICK ? -1 : 0;
}

void SDL_QuitSubSystem(Uint32 flags) { (void)flags; }
const char *SDL_GetError(void) { return "not on the badge"; }
char *SDL_GetBasePath(void) { return 0; }

static void log_line(const char *fmt, va_list ap)
{
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
}

#define LOG_BODY(last) { va_list ap; va_start(ap, last); log_line(fmt, ap); va_end(ap); }
void SDL_Log(const char *fmt, ...) LOG_BODY(fmt)
void SDL_LogWarn(int c, const char *fmt, ...) { (void)c; LOG_BODY(fmt) }
void SDL_LogError(int c, const char *fmt, ...) { (void)c; LOG_BODY(fmt) }
void SDL_LogDebug(int c, const char *fmt, ...) { (void)c; (void)fmt; }
void SDL_LogMessageV(int c, int p, const char *fmt, va_list ap) { (void)c, (void)p; log_line(fmt, ap); }
void SDL_LogSetPriority(int c, int p) { (void)c; (void)p; }
void SDL_LogGetOutputFunction(SDL_LogOutputFunction *cb, void **u) { *cb = 0; *u = 0; }

int SDL_ShowSimpleMessageBox(Uint32 flags, const char *title, const char *message, SDL_Window *w)
{
	(void)flags;
	(void)w;
	fprintf(stderr, "%s: %s\n", title, message);
	return 0;
}

/* ---- surfaces ------------------------------------------------------------ */

static SDL_PixelFormat format8 = { 8, 1 }, format16 = { 16, 2 };

SDL_Surface *SDL_CreateRGBSurface(Uint32 flags, int w, int h, int depth, Uint32 r, Uint32 g, Uint32 b, Uint32 a)
{
	SDL_Surface *s = malloc(sizeof(*s));

	(void)flags, (void)depth, (void)r, (void)g, (void)b, (void)a;
	if (!s)
		return 0;
	s->format = &format8;
	s->w = s->pitch = w;
	s->h = h;
	s->pixels = calloc((size_t)w, (size_t)h);
	if (!s->pixels) {
		free(s);
		return 0;
	}
	return s;
}

void SDL_FreeSurface(SDL_Surface *s)
{
	if (s) {
		free(s->pixels);
		free(s);
	}
}

int SDL_FillRect(SDL_Surface *s, const SDL_Rect *rect, Uint32 color)
{
	SDL_Rect all = { 0, 0, s->w, s->h }, r = rect ? *rect : all;

	if (r.x < 0)
		r.w += r.x, r.x = 0;
	if (r.y < 0)
		r.h += r.y, r.y = 0;
	if (r.x + r.w > s->w)
		r.w = s->w - r.x;
	if (r.y + r.h > s->h)
		r.h = s->h - r.y;
	for (int y = r.y; r.w > 0 && y < r.y + r.h; y++)
		memset((Uint8 *)s->pixels + y * s->pitch + r.x, (int)color, (size_t)r.w);
	return 0;
}

int SDL_BlitSurface(SDL_Surface *src, const SDL_Rect *srcrect, SDL_Surface *dst, SDL_Rect *dstrect)
{
	SDL_Rect sr = { 0, 0, src->w, src->h };
	int dx = dstrect ? dstrect->x : 0, dy = dstrect ? dstrect->y : 0;

	if (srcrect)
		sr = *srcrect;
	for (int y = 0; y < sr.h; y++) {
		int w = sr.w, sx = sr.x, x = dx, ty = dy + y;

		if (ty < 0 || ty >= dst->h || sr.y + y < 0 || sr.y + y >= src->h)
			continue;
		if (x < 0)
			w += x, sx -= x, x = 0;
		if (x + w > dst->w)
			w = dst->w - x;
		if (w > 0)
			memcpy((Uint8 *)dst->pixels + ty * dst->pitch + x,
			       (Uint8 *)src->pixels + (sr.y + y) * src->pitch + sx, (size_t)w);
	}
	return 0;
}

SDL_PixelFormat *SDL_AllocFormat(Uint32 format) { (void)format; return &format16; }
void SDL_FreeFormat(SDL_PixelFormat *f) { (void)f; }
const char *SDL_GetPixelFormatName(Uint32 format) { (void)format; return "RGB565"; }

Uint32 SDL_MapRGB(const SDL_PixelFormat *f, Uint8 r, Uint8 g, Uint8 b)
{
	(void)f;
	return (Uint32)(r >> 3) << 11 | (Uint32)(g >> 2) << 5 | b >> 3;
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
static void draw_fb(const SDL_Texture *t)
{
	static Uint16 band[PANEL * FB_BAND];

	for (int y0 = 0; y0 < SHOW_H; y0 += FB_BAND) {
		int n = y0 + FB_BAND <= SHOW_H ? FB_BAND : SHOW_H - y0;

		for (int y = 0; y < n; y++) {
			const Uint16 *in = t->pixels + (y0 + y) * t->h / SHOW_H * t->w;
			Uint16 *out = band + y * PANEL;

			for (int x = 0; x < PANEL; x++)
				out[x] = in[x * t->w / PANEL];
		}
		panel_rows(band, SHOW_Y + y0, n);
	}
}

/* The frame at twice its size, by repeating pixels unless a scaler of the game's menu
 * has done so: the PPA interpolates, and from there it looks the same as repeated
 * pixels (wbppa.h). It does not make pictures smaller. 0 if the PPA would not. */
static int draw_ppa(const SDL_Texture *t)
{
	struct wb_ppa_scale s;
	Uint16 *d = doubled[turn];

	if (!d || t->w > GAME_W * 2)
		return 0;
	if (t->w == GAME_W * 2)
		memcpy(d, t->pixels, GAME_W * 2 * GAME_H * 2 * 2);
	else for (int y = 0; y < GAME_H; y++) {
		const Uint16 *in = t->pixels + y * GAME_W;
		Uint32 *out = (Uint32 *)(d + y * 2 * GAME_W * 2);

		for (int x = 0; x < GAME_W; x++)
			out[x] = in[x] * 0x10001u;
		memcpy(d + (y * 2 + 1) * GAME_W * 2, out, GAME_W * 2 * 2);
	}
	s = (struct wb_ppa_scale){ (uint32_t)(uintptr_t)d, GAME_W * 2, GAME_W * 2, GAME_H * 2, 0, SHOW_Y, PPA_Q, PPA_QY };
	if (ioctl(ppa_fd, WB_PPA_SCALE, &s) < 0)
		return 0;
	turn ^= 1;
	return 1;
}

SDL_Window *SDL_CreateWindow(const char *title, int x, int y, int w, int h, Uint32 flags)
{
	(void)title, (void)x, (void)y, (void)w, (void)h, (void)flags;
	fb_fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	ev_fd = open("/dev/input/event0", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fb_fd < 0 || ev_fd < 0)
		return 0;
	ppa_fd = open(WB_PPA_DEV, O_RDONLY | O_CLOEXEC);
	if (ppa_fd >= 0)
		for (int i = 0; i < 2; i++)
			doubled[i] = malloc(GAME_W * 2 * GAME_H * 2 * 2);
	if (ppa_fd >= 0 && (!doubled[0] || !doubled[1]))
		doubled[0] = 0;
	if (!mkfifo(FIFO, 0600))
		fifo_fd = open(FIFO, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	panel_clear();
	return (SDL_Window *)&fb_fd;
}

void SDL_DestroyWindow(SDL_Window *w) { (void)w; }
void SDL_ShowWindow(SDL_Window *w) { (void)w; }

void SDL_GetWindowSize(SDL_Window *win, int *w, int *h)
{
	(void)win;
	*w = PANEL;
	*h = PANEL;
}

void SDL_SetWindowSize(SDL_Window *win, int w, int h) { (void)win, (void)w, (void)h; }
void SDL_SetWindowPosition(SDL_Window *win, int x, int y) { (void)win, (void)x, (void)y; }
int SDL_SetWindowFullscreen(SDL_Window *win, Uint32 flags) { (void)win, (void)flags; return 0; }
int SDL_GetWindowDisplayIndex(SDL_Window *win) { (void)win; return 0; }
int SDL_GetNumVideoDisplays(void) { return 1; }

int SDL_GetDisplayBounds(int index, SDL_Rect *rect)
{
	(void)index;
	*rect = (SDL_Rect){ 0, 0, PANEL, PANEL };
	return 0;
}

SDL_Renderer *SDL_CreateRenderer(SDL_Window *win, int index, Uint32 flags)
{
	(void)index, (void)flags;
	return (SDL_Renderer *)win;
}

void SDL_DestroyRenderer(SDL_Renderer *r) { (void)r; }
int SDL_SetRenderDrawColor(SDL_Renderer *r, Uint8 a, Uint8 b, Uint8 c, Uint8 d) { (void)r, (void)a, (void)b, (void)c, (void)d; return 0; }
int SDL_RenderClear(SDL_Renderer *r) { (void)r; return 0; }
int SDL_RenderFlush(SDL_Renderer *r) { (void)r; return 0; }

int SDL_RenderCopy(SDL_Renderer *r, SDL_Texture *t, const SDL_Rect *src, const SDL_Rect *dst)
{
	(void)r, (void)src, (void)dst;
	shown = t;
	return 0;
}

void SDL_RenderPresent(SDL_Renderer *r)
{
	(void)r;
	if (!shown)
		return;
	if (draw_ppa(shown)) {
		frames_ppa++;
		return;
	}
	draw_fb(shown);
	frames_fb++;
}

SDL_Texture *SDL_CreateTexture(SDL_Renderer *r, Uint32 format, int access, int w, int h)
{
	SDL_Texture *t = malloc(sizeof(*t));

	(void)r, (void)format, (void)access;
	if (!t)
		return 0;
	t->w = w;
	t->h = h;
	t->pixels = malloc((size_t)w * (size_t)h * 2);
	if (!t->pixels) {
		free(t);
		return 0;
	}
	return t;
}

void SDL_DestroyTexture(SDL_Texture *t)
{
	if (t) {
		if (shown == t)
			shown = 0;
		free(t->pixels);
		free(t);
	}
}

int SDL_QueryTexture(SDL_Texture *t, Uint32 *format, int *access, int *w, int *h)
{
	if (format)
		*format = SDL_PIXELFORMAT_RGB565;
	if (access)
		*access = SDL_TEXTUREACCESS_STREAMING;
	if (w)
		*w = t->w;
	if (h)
		*h = t->h;
	return 0;
}

int SDL_LockTexture(SDL_Texture *t, const SDL_Rect *rect, void **pixels, int *pitch)
{
	(void)rect;
	*pixels = t->pixels;
	*pitch = t->w * 2;
	return 0;
}

void SDL_UnlockTexture(SDL_Texture *t) { (void)t; }

/* ---- keys ---------------------------------------------------------------- */

/* Linux key codes (linux/input-event-codes.h) as scancodes. */
static const Uint8 key_map[128] = {
	[1] = SDL_SCANCODE_ESCAPE,
	[2] = SDL_SCANCODE_1, [3] = SDL_SCANCODE_2, [4] = SDL_SCANCODE_3, [5] = SDL_SCANCODE_4,
	[6] = SDL_SCANCODE_5, [7] = SDL_SCANCODE_6, [8] = SDL_SCANCODE_7, [9] = SDL_SCANCODE_8,
	[10] = SDL_SCANCODE_9, [11] = SDL_SCANCODE_0, [12] = SDL_SCANCODE_MINUS, [13] = SDL_SCANCODE_EQUALS,
	[14] = SDL_SCANCODE_BACKSPACE, [15] = SDL_SCANCODE_TAB,
	[16] = SDL_SCANCODE_Q, [17] = SDL_SCANCODE_W, [18] = SDL_SCANCODE_E, [19] = SDL_SCANCODE_R,
	[20] = SDL_SCANCODE_T, [21] = SDL_SCANCODE_Y, [22] = SDL_SCANCODE_U, [23] = SDL_SCANCODE_I,
	[24] = SDL_SCANCODE_O, [25] = SDL_SCANCODE_P, [26] = SDL_SCANCODE_LEFTBRACKET,
	[27] = SDL_SCANCODE_RIGHTBRACKET, [28] = SDL_SCANCODE_RETURN, [29] = SDL_SCANCODE_LCTRL,
	[30] = SDL_SCANCODE_A, [31] = SDL_SCANCODE_S, [32] = SDL_SCANCODE_D, [33] = SDL_SCANCODE_F,
	[34] = SDL_SCANCODE_G, [35] = SDL_SCANCODE_H, [36] = SDL_SCANCODE_J, [37] = SDL_SCANCODE_K,
	[38] = SDL_SCANCODE_L, [39] = SDL_SCANCODE_SEMICOLON, [40] = SDL_SCANCODE_APOSTROPHE,
	[41] = SDL_SCANCODE_GRAVE, [42] = SDL_SCANCODE_LSHIFT, [43] = SDL_SCANCODE_BACKSLASH,
	[44] = SDL_SCANCODE_Z, [45] = SDL_SCANCODE_X, [46] = SDL_SCANCODE_C, [47] = SDL_SCANCODE_V,
	[48] = SDL_SCANCODE_B, [49] = SDL_SCANCODE_N, [50] = SDL_SCANCODE_M, [51] = SDL_SCANCODE_COMMA,
	[52] = SDL_SCANCODE_PERIOD, [53] = SDL_SCANCODE_SLASH, [54] = SDL_SCANCODE_RSHIFT,
	[56] = SDL_SCANCODE_LALT, [57] = SDL_SCANCODE_SPACE,
	/* square, triangle, cross, circle (F1..F4): fire, its mode, the sidekicks */
	[59] = SDL_SCANCODE_SPACE, [60] = SDL_SCANCODE_RETURN, [61] = SDL_SCANCODE_LCTRL, [62] = SDL_SCANCODE_LALT,
	/* cloud and diamond (F5, F6): the game's own F1 help and F2 */
	[63] = SDL_SCANCODE_F2, [64] = SDL_SCANCODE_F1,
	[97] = SDL_SCANCODE_RCTRL, [100] = SDL_SCANCODE_RALT,
	[103] = SDL_SCANCODE_UP, [105] = SDL_SCANCODE_LEFT, [106] = SDL_SCANCODE_RIGHT, [108] = SDL_SCANCODE_DOWN,
	[111] = SDL_SCANCODE_DELETE,
};

/* What a scancode types: letters, digits and the US layout's punctuation. */
static int key_char(int sc, int up)
{
	static const char lower[] = "1234567890\0\0\0\0 -=[]\\\0;'`,./", upper[] = "!@#$%^&*()\0\0\0\0 _+{}|\0:\"~<>?";

	if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z)
		return (up ? 'A' : 'a') + sc - SDL_SCANCODE_A;
	if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_SLASH)
		return (up ? upper : lower)[sc - SDL_SCANCODE_1];
	return 0;
}

static void push(const SDL_Event *ev)
{
	if (queue_n < (int)(sizeof(queue) / sizeof(queue[0])))
		queue[queue_n++] = *ev;
}

/* value: 0 up, 1 down, 2 repeat */
static void key_event(int code, int value)
{
	int sc = code >= 0 && code < 128 ? key_map[code] : 0, ch;
	SDL_Event ev;

	if (!sc)
		return;
	if (sc == SDL_SCANCODE_LSHIFT || sc == SDL_SCANCODE_RSHIFT)
		shift = value != 0;
	if (sc == SDL_SCANCODE_LCTRL || sc == SDL_SCANCODE_RCTRL)
		ctrl = value != 0;
	if (sc == SDL_SCANCODE_LALT || sc == SDL_SCANCODE_RALT)
		alt = value != 0;
	ch = key_char(sc, shift);
	memset(&ev, 0, sizeof(ev));
	ev.type = value ? SDL_KEYDOWN : SDL_KEYUP;
	ev.key.repeat = value == 2;
	ev.key.keysym.scancode = sc;
	ev.key.keysym.sym = key_char(sc, 0);
	ev.key.keysym.mod = (Uint16)((shift ? KMOD_SHIFT : 0) | (ctrl ? KMOD_CTRL : 0) | (alt ? KMOD_ALT : 0));
	push(&ev);
	if (value && ch && text_input) {
		memset(&ev, 0, sizeof(ev));
		ev.type = SDL_TEXTINPUT;
		ev.text.text[0] = (char)ch;
		push(&ev);
	}
}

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

	while (queue_n < 12 && read(ev_fd, &e, sizeof(e)) == (ssize_t)sizeof(e))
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

int SDL_PushEvent(SDL_Event *ev)
{
	push(ev);
	return 1;
}

void SDL_StartTextInput(void) { text_input = 1; }
void SDL_StopTextInput(void) { text_input = 0; }
int SDL_ShowCursor(int toggle) { (void)toggle; return 0; }
int SDL_SetRelativeMouseMode(SDL_bool enabled) { (void)enabled; return -1; }
SDL_bool SDL_SetHint(const char *name, const char *value) { (void)name, (void)value; return SDL_FALSE; }

/* opentyrian.cfg names keys by these */
const char *SDL_GetScancodeName(SDL_Scancode sc)
{
	static char name[12];

	snprintf(name, sizeof(name), "%d", sc);
	return name;
}

SDL_Scancode SDL_GetScancodeFromName(const char *name)
{
	return atoi(name);
}

/* ---- what the badge does not have ---------------------------------------- */

int SDL_NumJoysticks(void) { return 0; }
SDL_Joystick *SDL_JoystickOpen(int i) { (void)i; return 0; }
void SDL_JoystickClose(SDL_Joystick *j) { (void)j; }
const char *SDL_JoystickName(SDL_Joystick *j) { (void)j; return ""; }
int SDL_JoystickNumAxes(SDL_Joystick *j) { (void)j; return 0; }
int SDL_JoystickNumButtons(SDL_Joystick *j) { (void)j; return 0; }
int SDL_JoystickNumHats(SDL_Joystick *j) { (void)j; return 0; }
Sint16 SDL_JoystickGetAxis(SDL_Joystick *j, int a) { (void)j, (void)a; return 0; }
Uint8 SDL_JoystickGetButton(SDL_Joystick *j, int b) { (void)j, (void)b; return 0; }
Uint8 SDL_JoystickGetHat(SDL_Joystick *j, int h) { (void)j, (void)h; return 0; }
void SDL_JoystickUpdate(void) {}
int SDL_JoystickEventState(int s) { (void)s; return 0; }

/* ---- audio: one device, bsound's ---- */

#define AUDIO_RATE	22050

static SDL_AudioCallback audio_cb;
static void *audio_user;
static int audio_channels;

static void audio_fill(void *user, int16_t *out, unsigned int frames)
{
	(void)user;
	audio_cb(audio_user, (Uint8 *)out, frames * audio_channels * 2);
}

SDL_AudioDeviceID SDL_OpenAudioDevice(const char *d, int c, const SDL_AudioSpec *w, SDL_AudioSpec *g, int a)
{
	int rate = a & SDL_AUDIO_ALLOW_FREQUENCY_CHANGE ? AUDIO_RATE : w->freq;

	(void)d;
	if (c || audio_cb || w->format != AUDIO_S16SYS || (w->channels != 1 && w->channels != 2))
		return 0;
	audio_cb = w->callback;
	audio_user = w->userdata;
	audio_channels = w->channels;
	bsound_pause(1);		/* SDL opens a device paused */
	if (bsound_start(rate, w->channels, audio_fill, NULL)) {
		audio_cb = NULL;
		return 0;
	}
	*g = *w;
	g->freq = rate;
	g->samples = bsound_period();
	g->silence = 0;
	g->size = g->samples * g->channels * 2;
	return 1;
}

void SDL_CloseAudioDevice(SDL_AudioDeviceID d)
{
	(void)d;
	bsound_stop();
	audio_cb = NULL;
}

void SDL_PauseAudioDevice(SDL_AudioDeviceID d, int p) { (void)d; bsound_pause(p); }
void SDL_LockAudioDevice(SDL_AudioDeviceID d) { (void)d; bsound_lock(); }
void SDL_UnlockAudioDevice(SDL_AudioDeviceID d) { (void)d; bsound_unlock(); }

/* The one conversion the game asks for: 8- or 16-bit mono to 16-bit mono at another rate. */
int SDL_BuildAudioCVT(SDL_AudioCVT *c, SDL_AudioFormat sf, Uint8 sc, int sr, SDL_AudioFormat df, Uint8 dc, int dr)
{
	if ((sf != AUDIO_S8 && sf != AUDIO_S16SYS) || df != AUDIO_S16SYS || sc != 1 || dc != 1 ||
	    sr <= 0 || dr <= 0)
		return -1;
	c->src_format = sf;
	c->src_rate = sr;
	c->dst_rate = dr;
	/* the buffer holds the source and the result: 2 bytes a sample, dr / sr as many */
	c->len_mult = 2 * ((dr + sr - 1) / sr);
	return 1;
}

int SDL_ConvertAudio(SDL_AudioCVT *c)
{
	int bytes = c->src_format == AUDIO_S8 ? 1 : 2;
	int in = c->len / bytes, out = (int)((long long)in * c->dst_rate / c->src_rate);
	Sint16 *dst = (Sint16 *)c->buf;
	const Sint8 *s8 = (const Sint8 *)c->buf;
	const Sint16 *s16 = (const Sint16 *)c->buf;

	/* from the end, as the result is longer than the source and in the same buffer */
	for (int i = out - 1; i >= 0; i--) {
		int k = (int)((long long)i * c->src_rate / c->dst_rate);

		dst[i] = bytes == 1 ? s8[k] * 256 : s16[k];
	}
	c->len_cvt = out * 2;
	return 0;
}
