// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * The part of SDL2's API that OpenTyrian uses, on the badge's panel and keypad
 * (sdl_badge.c). Scancodes have SDL's numbers: opentyrian.cfg stores their names.
 */
#ifndef BADGE_SDL_H
#define BADGE_SDL_H

#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t Uint8;
typedef int8_t Sint8;
typedef uint16_t Uint16;
typedef int16_t Sint16;
typedef uint32_t Uint32;
typedef int32_t Sint32;
typedef uint64_t Uint64;
typedef int64_t Sint64;
typedef enum { SDL_FALSE, SDL_TRUE } SDL_bool;

#define SDL_VERSION_ATLEAST(a, b, c)	0
#define SDL_PRINTF_FORMAT_STRING
#define SDL_PRINTF_VARARG_FUNC(n)	__attribute__((format(printf, n, n + 1)))
#define SDL_LIL_ENDIAN	1234
#define SDL_BIG_ENDIAN	4321
#define SDL_BYTEORDER	SDL_LIL_ENDIAN
#define SDL_SwapLE16(x)	(x)
#define SDL_SwapLE32(x)	(x)
#define SDL_SwapBE16(x)	((Uint16)(((x) << 8) | ((x) >> 8)))
#define SDL_free	free
#define SDL_vsnprintf	vsnprintf
#define SDL_RELEASED	0
#define SDL_PRESSED	1
#define SDL_strlcpy(d, s, n)	(strncpy(d, s, (n) - 1), (d)[(n) - 1] = 0, strlen(s))

#define SDL_INIT_AUDIO		0x10
#define SDL_INIT_VIDEO		0x20
#define SDL_INIT_JOYSTICK	0x200
#define SDL_DISABLE	0
#define SDL_ENABLE	1
#define SDL_IGNORE	0
#define SDL_LOG_CATEGORY_APPLICATION	0
#define SDL_LOG_PRIORITY_DEBUG		2
#define SDL_LOG_PRIORITY_CRITICAL	6
#define SDL_MESSAGEBOX_ERROR		0x10
#define SDL_WINDOWPOS_CENTERED		0
#define SDL_WINDOW_RESIZABLE		0x20
#define SDL_WINDOW_HIDDEN		0x8
#define SDL_WINDOW_FULLSCREEN_DESKTOP	0x1001
#define SDL_TEXTUREACCESS_STREAMING	1
#define SDL_PIXELFORMAT_RGB565		1
#define SDL_PIXELFORMAT_RGB888		2
#define SDL_MUSTLOCK(s)			0
#define SDL_HAT_CENTERED	0
#define SDL_HAT_UP		1
#define SDL_HAT_RIGHT		2
#define SDL_HAT_DOWN		4
#define SDL_HAT_LEFT		8
#define SDL_BUTTON(x)		(1 << ((x) - 1))
#define SDL_BUTTON_LEFT		1
#define SDL_BUTTON_MIDDLE	2
#define SDL_BUTTON_RIGHT	3
#define SDL_BUTTON_LMASK	SDL_BUTTON(1)
#define SDL_BUTTON_MMASK	SDL_BUTTON(2)
#define SDL_BUTTON_RMASK	SDL_BUTTON(3)
#define AUDIO_S8		0x8008
#define AUDIO_S16SYS		0x8010
#define AUDIO_F32SYS		0x8120
#define SDL_AUDIO_ALLOW_FREQUENCY_CHANGE	1
#define SDL_AUDIO_ALLOW_SAMPLES_CHANGE		8

enum {
	SDL_SCANCODE_UNKNOWN = 0,
	SDL_SCANCODE_A = 4, SDL_SCANCODE_B, SDL_SCANCODE_C, SDL_SCANCODE_D, SDL_SCANCODE_E,
	SDL_SCANCODE_F, SDL_SCANCODE_G, SDL_SCANCODE_H, SDL_SCANCODE_I, SDL_SCANCODE_J,
	SDL_SCANCODE_K, SDL_SCANCODE_L, SDL_SCANCODE_M, SDL_SCANCODE_N, SDL_SCANCODE_O,
	SDL_SCANCODE_P, SDL_SCANCODE_Q, SDL_SCANCODE_R, SDL_SCANCODE_S, SDL_SCANCODE_T,
	SDL_SCANCODE_U, SDL_SCANCODE_V, SDL_SCANCODE_W, SDL_SCANCODE_X, SDL_SCANCODE_Y,
	SDL_SCANCODE_Z,
	SDL_SCANCODE_1, SDL_SCANCODE_2, SDL_SCANCODE_3, SDL_SCANCODE_4, SDL_SCANCODE_5,
	SDL_SCANCODE_6, SDL_SCANCODE_7, SDL_SCANCODE_8, SDL_SCANCODE_9, SDL_SCANCODE_0,
	SDL_SCANCODE_RETURN, SDL_SCANCODE_ESCAPE, SDL_SCANCODE_BACKSPACE, SDL_SCANCODE_TAB,
	SDL_SCANCODE_SPACE, SDL_SCANCODE_MINUS, SDL_SCANCODE_EQUALS, SDL_SCANCODE_LEFTBRACKET,
	SDL_SCANCODE_RIGHTBRACKET, SDL_SCANCODE_BACKSLASH,
	SDL_SCANCODE_SEMICOLON = 51, SDL_SCANCODE_APOSTROPHE, SDL_SCANCODE_GRAVE, SDL_SCANCODE_COMMA,
	SDL_SCANCODE_PERIOD, SDL_SCANCODE_SLASH, SDL_SCANCODE_CAPSLOCK,
	SDL_SCANCODE_F1, SDL_SCANCODE_F2, SDL_SCANCODE_F3, SDL_SCANCODE_F4, SDL_SCANCODE_F5,
	SDL_SCANCODE_F6, SDL_SCANCODE_F7, SDL_SCANCODE_F8, SDL_SCANCODE_F9, SDL_SCANCODE_F10,
	SDL_SCANCODE_F11, SDL_SCANCODE_F12,
	SDL_SCANCODE_SCROLLLOCK = 71,
	SDL_SCANCODE_INSERT = 73, SDL_SCANCODE_HOME, SDL_SCANCODE_PAGEUP, SDL_SCANCODE_DELETE,
	SDL_SCANCODE_END, SDL_SCANCODE_PAGEDOWN, SDL_SCANCODE_RIGHT, SDL_SCANCODE_LEFT,
	SDL_SCANCODE_DOWN, SDL_SCANCODE_UP, SDL_SCANCODE_NUMLOCKCLEAR,
	SDL_SCANCODE_KP_ENTER = 88,
	SDL_SCANCODE_KP_2 = 90, SDL_SCANCODE_KP_3, SDL_SCANCODE_KP_4, SDL_SCANCODE_KP_5,
	SDL_SCANCODE_KP_6, SDL_SCANCODE_KP_8 = 96, SDL_SCANCODE_KP_9, SDL_SCANCODE_KP_0,
	SDL_SCANCODE_LCTRL = 224, SDL_SCANCODE_LSHIFT, SDL_SCANCODE_LALT, SDL_SCANCODE_LGUI,
	SDL_SCANCODE_RCTRL, SDL_SCANCODE_RSHIFT, SDL_SCANCODE_RALT,
	SDL_NUM_SCANCODES = 512
};
typedef int SDL_Scancode;
typedef Sint32 SDL_Keycode;
#define SDLK_RIGHTBRACKET	']'
#define SDLK_d	'd'
#define SDLK_g	'g'
#define SDLK_l	'l'
#define SDLK_o	'o'
#define SDLK_r	'r'
#define SDLK_s	's'
#define KMOD_NONE	0
#define KMOD_SHIFT	0x3
#define KMOD_CTRL	0xc0
#define KMOD_ALT	0x300
#define KMOD_GUI	0xc00
typedef Uint16 SDL_Keymod;

typedef struct { int x, y, w, h; } SDL_Rect;
typedef struct { Uint8 r, g, b, a; } SDL_Color;
typedef struct { Uint8 BitsPerPixel, BytesPerPixel; } SDL_PixelFormat;
typedef struct {
	SDL_PixelFormat *format;
	int w, h, pitch;
	void *pixels;
} SDL_Surface;
typedef struct SDL_Window SDL_Window;
typedef struct SDL_Renderer SDL_Renderer;
typedef struct SDL_Texture SDL_Texture;
typedef struct SDL_Joystick SDL_Joystick;
typedef Uint32 SDL_AudioDeviceID;
typedef Uint16 SDL_AudioFormat;
typedef void (*SDL_AudioCallback)(void *userdata, Uint8 *stream, int len);
typedef struct {
	int freq;
	SDL_AudioFormat format;
	Uint8 channels, silence;
	Uint16 samples;
	Uint32 size;
	SDL_AudioCallback callback;
	void *userdata;
} SDL_AudioSpec;
typedef struct {
	Uint8 *buf;
	int len, len_mult, len_cvt;
	SDL_AudioFormat src_format;	/* the badge's: what SDL_ConvertAudio does */
	int src_rate, dst_rate;
} SDL_AudioCVT;

enum {
	SDL_QUIT = 0x100, SDL_WINDOWEVENT = 0x200, SDL_KEYDOWN = 0x300, SDL_KEYUP, SDL_TEXTINPUT = 0x303,
	SDL_MOUSEMOTION = 0x400, SDL_MOUSEBUTTONDOWN, SDL_MOUSEBUTTONUP, SDL_MOUSEWHEEL,
	SDL_JOYAXISMOTION = 0x600
};
enum { SDL_WINDOWEVENT_RESIZED = 5, SDL_WINDOWEVENT_FOCUS_GAINED = 12, SDL_WINDOWEVENT_FOCUS_LOST = 13 };
typedef struct {
	SDL_Scancode scancode;
	SDL_Keycode sym;
	Uint16 mod;
} SDL_Keysym;
typedef union {
	Uint32 type;
	struct { Uint32 type; Uint8 event; } window;
	struct { Uint32 type; Uint8 state, repeat; SDL_Keysym keysym; } key;
	struct { Uint32 type; char text[32]; } text;
	struct { Uint32 type; Sint32 x, y, xrel, yrel; Uint32 state; } motion;
	struct { Uint32 type; Uint8 button; Sint32 x, y; } button;
	struct { Uint32 type; Sint32 x, y; } wheel;
} SDL_Event;

#define SDL_HINT_MOUSE_RELATIVE_SYSTEM_SCALE	"m"

int SDL_Init(Uint32 flags);
void SDL_Quit(void);
int SDL_InitSubSystem(Uint32 flags);
void SDL_QuitSubSystem(Uint32 flags);
const char *SDL_GetError(void);
Uint32 SDL_GetTicks(void);
void SDL_Delay(Uint32 ms);
char *SDL_GetBasePath(void);

void SDL_Log(const char *fmt, ...) SDL_PRINTF_VARARG_FUNC(1);
void SDL_LogDebug(int category, const char *fmt, ...) SDL_PRINTF_VARARG_FUNC(2);
void SDL_LogWarn(int category, const char *fmt, ...) SDL_PRINTF_VARARG_FUNC(2);
void SDL_LogError(int category, const char *fmt, ...) SDL_PRINTF_VARARG_FUNC(2);
void SDL_LogMessageV(int category, int priority, const char *fmt, va_list ap);
void SDL_LogSetPriority(int category, int priority);
typedef void (*SDL_LogOutputFunction)(void *userdata, int category, int priority, const char *message);
void SDL_LogGetOutputFunction(SDL_LogOutputFunction *callback, void **userdata);
int SDL_ShowSimpleMessageBox(Uint32 flags, const char *title, const char *message, SDL_Window *window);

SDL_Surface *SDL_CreateRGBSurface(Uint32 flags, int w, int h, int depth, Uint32 r, Uint32 g, Uint32 b, Uint32 a);
void SDL_FreeSurface(SDL_Surface *s);
int SDL_FillRect(SDL_Surface *s, const SDL_Rect *rect, Uint32 color);
int SDL_BlitSurface(SDL_Surface *src, const SDL_Rect *srcrect, SDL_Surface *dst, SDL_Rect *dstrect);
SDL_PixelFormat *SDL_AllocFormat(Uint32 format);
void SDL_FreeFormat(SDL_PixelFormat *f);
const char *SDL_GetPixelFormatName(Uint32 format);
Uint32 SDL_MapRGB(const SDL_PixelFormat *f, Uint8 r, Uint8 g, Uint8 b);

SDL_Window *SDL_CreateWindow(const char *title, int x, int y, int w, int h, Uint32 flags);
void SDL_DestroyWindow(SDL_Window *w);
void SDL_ShowWindow(SDL_Window *w);
void SDL_GetWindowSize(SDL_Window *win, int *w, int *h);
void SDL_SetWindowSize(SDL_Window *win, int w, int h);
void SDL_SetWindowPosition(SDL_Window *win, int x, int y);
int SDL_SetWindowFullscreen(SDL_Window *win, Uint32 flags);
int SDL_GetWindowDisplayIndex(SDL_Window *win);
int SDL_GetNumVideoDisplays(void);
int SDL_GetDisplayBounds(int index, SDL_Rect *rect);

SDL_Renderer *SDL_CreateRenderer(SDL_Window *win, int index, Uint32 flags);
void SDL_DestroyRenderer(SDL_Renderer *r);
int SDL_SetRenderDrawColor(SDL_Renderer *r, Uint8 cr, Uint8 cg, Uint8 cb, Uint8 ca);
int SDL_RenderClear(SDL_Renderer *r);
int SDL_RenderCopy(SDL_Renderer *r, SDL_Texture *t, const SDL_Rect *src, const SDL_Rect *dst);
void SDL_RenderPresent(SDL_Renderer *r);
int SDL_RenderFlush(SDL_Renderer *r);
SDL_Texture *SDL_CreateTexture(SDL_Renderer *r, Uint32 format, int access, int w, int h);
void SDL_DestroyTexture(SDL_Texture *t);
int SDL_QueryTexture(SDL_Texture *t, Uint32 *format, int *access, int *w, int *h);
int SDL_LockTexture(SDL_Texture *t, const SDL_Rect *rect, void **pixels, int *pitch);
void SDL_UnlockTexture(SDL_Texture *t);

int SDL_PollEvent(SDL_Event *ev);
int SDL_PushEvent(SDL_Event *ev);
void SDL_StartTextInput(void);
void SDL_StopTextInput(void);
int SDL_ShowCursor(int toggle);
int SDL_SetRelativeMouseMode(SDL_bool enabled);
SDL_bool SDL_SetHint(const char *name, const char *value);
const char *SDL_GetScancodeName(SDL_Scancode scancode);
SDL_Scancode SDL_GetScancodeFromName(const char *name);

int SDL_NumJoysticks(void);
SDL_Joystick *SDL_JoystickOpen(int index);
void SDL_JoystickClose(SDL_Joystick *j);
const char *SDL_JoystickName(SDL_Joystick *j);
int SDL_JoystickNumAxes(SDL_Joystick *j);
int SDL_JoystickNumButtons(SDL_Joystick *j);
int SDL_JoystickNumHats(SDL_Joystick *j);
Sint16 SDL_JoystickGetAxis(SDL_Joystick *j, int axis);
Uint8 SDL_JoystickGetButton(SDL_Joystick *j, int button);
Uint8 SDL_JoystickGetHat(SDL_Joystick *j, int hat);
void SDL_JoystickUpdate(void);
int SDL_JoystickEventState(int state);

SDL_AudioDeviceID SDL_OpenAudioDevice(const char *device, int iscapture, const SDL_AudioSpec *want, SDL_AudioSpec *got, int allowed);
void SDL_CloseAudioDevice(SDL_AudioDeviceID dev);
void SDL_PauseAudioDevice(SDL_AudioDeviceID dev, int pause);
void SDL_LockAudioDevice(SDL_AudioDeviceID dev);
void SDL_UnlockAudioDevice(SDL_AudioDeviceID dev);
int SDL_BuildAudioCVT(SDL_AudioCVT *cvt, SDL_AudioFormat sf, Uint8 sc, int sr, SDL_AudioFormat df, Uint8 dc, int dr);
int SDL_ConvertAudio(SDL_AudioCVT *cvt);

#endif
