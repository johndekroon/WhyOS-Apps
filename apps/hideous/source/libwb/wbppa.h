/*
 * /dev/ppa: the panel's PPA scales a small picture onto the screen, which costs a
 * game far less than drawing and writing it at that size. The engine interpolates,
 * so pixel art wants to be repeated twice first: from there it looks the same as
 * repeated pixels. The ioctl fails with EAGAIN while the screen is off or the PPA
 * is not there; draw through /dev/fb0 then. In the sandbox the call returns before
 * the picture is done: a failure shows at the next one, and that picture is not drawn.
 *
 * WB_PPA_SRM and WB_PPA_BLEND work between pictures in the program's own memory
 * (kernel patch 0082): SRM scales a block of one picture into another, averaging
 * on the way down and interpolating on the way up; BLEND lays fg over bg into out
 * (out may be bg), where fg is a picture or an 8- or 4-bit mask in one colour, or
 * fills out with one colour. The call returns when the pixels are there. Both fail
 * with EAGAIN while the screen turns on or off or the PPA is off: draw with the CPU
 * then. The sandbox refuses them (ENOTTY): only programs outside it, such as the
 * menu, use them. Blended pixels can differ from libwb's by one RGB565 step.
 */
#ifndef WBPPA_H
#define WBPPA_H

#include <stdint.h>

#define WB_PPA_DEV	"/dev/ppa"
#define WB_PPA_SCALE	0x40205001u	/* _IOW('P', 1, struct wb_ppa_scale) */
#define WB_PPA_SRM	0x40405002u	/* _IOW('P', 2, struct wb_ppa_srm) */
#define WB_PPA_BLEND	0x40605003u	/* _IOW('P', 3, struct wb_ppa_blend) */

struct wb_ppa_scale {
	uint32_t src;		/* RGB565, 2 bytes a pixel */
	uint32_t stride;	/* its pixels from one line to the next */
	uint32_t w, h;		/* what to take from it */
	uint32_t x, y;		/* where on the screen */
	uint32_t q, qy;		/* the scale across and down in sixteenths, at least 16 */
};

/* Colour modes, as the engine numbers them. A8 and A4 only as fg. */
#define WB_PPA_ARGB8888	0
#define WB_PPA_RGB888	1	/* bytes blue, green, red */
#define WB_PPA_RGB565	2
#define WB_PPA_A8	6
#define WB_PPA_A4	7	/* two pixels a byte: x, w and pw even */

/* A picture (pw x ph pixels at buf; pixels the engine writes start on a word)
 * and the block of it at x, y */
struct wb_ppa_pic {
	uint32_t buf, cm, pw, ph, x, y;
};

struct wb_ppa_srm {
	struct wb_ppa_pic in, out;	/* out's block is (w x h) * q / 16, rounded up */
	uint32_t w, h;
	uint32_t q, qy;			/* the scale across and down in sixteenths, 1..4095 */
};

#define WB_PPA_FG_FIX	1u	/* fg's alpha is alpha (fg RGB565, or a mask's colour at one alpha) */
#define WB_PPA_FG_SCALE	2u	/* fg's alpha times alpha / 256 */
#define WB_PPA_FILL	4u	/* out filled with fill (0xAARRGGBB); bg and fg unused */
#define WB_PPA_PANEL	8u	/* bg and out are the panel's picture at out.x, out.y; turned after */

struct wb_ppa_blend {
	struct wb_ppa_pic bg, fg, out;	/* blocks of w x h each */
	uint32_t w, h;
	uint32_t rgb;			/* a mask's colour, 0xRRGGBB */
	uint32_t flags, alpha, fill;
};

#endif
