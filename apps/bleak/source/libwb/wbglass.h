/* SPDX-License-Identifier: MIT */
/*
 * Glass: boxes of the void over what
 * is drawn, and frosted pop-ups over a blurred copy of what is under them;
 * the focus's glow; box() from a shape worked out once (box_shaped()).
 * Part of libwb: include wb.h, and call wb_init() once before drawing.
 */
#pragma once

static long tm_glass;		/* us spent in glass(), for a program's timing */

/* The focus: the design's "neon tube". Outside a glow of 4 px at 70 % and
 * one of 28 px at 28 %; inside the border a core of 1 px in a light cyan at
 * 55 % and a glow of 16 px at 28 % falling inward (the profiles of their
 * edges: wb_assets.h's glow_f4, glow_f28 and glow_f16). */
#define WB_FOCUS_CORE	0xD6FCFF
static const struct glow GLOW_FOCUS = {
	.n = sizeof(glow_f28), .in_n = sizeof(glow_f16), .core_c = WB_FOCUS_CORE, .core_a = 140,
	.out = { { glow_f4, sizeof(glow_f4), 179 }, { glow_f28, sizeof(glow_f28), 71 } },
	.inside = { glow_f16, sizeof(glow_f16), 71 },
};
/* a pop-up option's: the same, its faint end cut at 28 px for the rows
 * around it */
static const struct glow GLOW_POP = {
	.n = 28 * 4, .in_n = sizeof(glow_f16), .core_c = WB_FOCUS_CORE, .core_a = 140,
	.out = { { glow_f4, sizeof(glow_f4), 179 }, { glow_f28, 28 * 4, 71 } },
	.inside = { glow_f16, sizeof(glow_f16), 71 },
};


/* ------------------------------------------------------------------ */
/* Glass: boxes of the void over the scene; pop-ups over a blurred copy  */

/*
 * The design: tiles, rows, the hint bar and the temperature
 * are the void at 85 % over the scene, unblurred, with a faint sheen from
 * the top and a light edge; on the badge they are one flat colour (see
 * glass()). Only the pop-ups (the Apps panel, dialogs, the choices) are
 * frosted: the void at 60 % over what is under them blurred
 * (18 px) and a little more saturated. For those glass_backdrop() blurs
 * the drawn picture under the pop-up into gb first: averaged into cells of
 * GLASS_DS x GLASS_DS pixels, three box blurs of 9 cells across and down
 * (sigma about 18 px), read back bilinearly.
 */
#define GLASS_DS	4
#define GB_W		(W / GLASS_DS)
#define GB_H		(H / GLASS_DS)

enum { GLASS_TILE, GLASS_HOME, GLASS_BAR, GLASS_PANEL, GLASS_APPS };

/*
 * Per kind (the design's CSS): the void's alpha; the sheen's colour, its
 * alpha at the top and at at_pct % of the height, falling to 0 at the
 * bottom; the 1 px edge (white); the inset highlights inside the top and
 * the bottom edge (inset is the row the top one is on: inside a 2 px
 * border for the focus); and whether it is frosted.
 */
static const struct glass_style {
	uint8_t tint, s0, s1, at_pct, edge, hi, lo, inset, frosted;
	uint32_t sheen;
} glass_styles[] = {
	[GLASS_TILE]  = { 217, 18, 5, 50, 66, 51, 0, 1, 0, 0xFFFFFF },	/* rows */
	[GLASS_HOME]  = { 217, 18, 5, 45, 66, 61, 13, 1, 0, 0xFFFFFF },	/* home tiles, the pill */
	[GLASS_BAR]   = { 217, 10, 5, 50, 56, 0, 0, 1, 0, 0xFFFFFF },	/* edge: the top line */
	/* every frosted panel alike: the design's Apps
	 * panel; its dialogs had a fainter sheen and edge (20 -> 8 at 45 %,
	 * edge 51, highlight 66) */
	[GLASS_PANEL] = { 153, 26, 8, 40, 71, 77, 0, 1, 1, 0xFFFFFF },	/* pop-ups, dialogs */
	[GLASS_APPS]  = { 153, 26, 8, 40, 71, 77, 0, 1, 1, 0xFFFFFF },	/* the Apps panel */
};

/* the blurred backdrop, 8 bits a channel: 97 KB, taken at the first
 * frosted pop-up (a program drawing in bands never needs it) */
static uint8_t (*gb)[GB_H][GB_W];
static int gb_ok;			/* gb holds the backdrop of this frame's pop-up */
static uint32_t wb_gb_want, wb_gb_have;	/* wb_glass_panel() */
static int wb_rec_whole;	/* recording a frame drawn whole: frosted */
static int wb_rec_drawing;	/* drawing a recorded frame (wb_frame) */
static int wb_rec_panels;	/* frosted panels in the frame recorded */
/*
 * With the PPA (wbaccel.h) the backdrop is blurred in cells of GP_DS x GP_DS,
 * which the engine averages down to and draws back up from (glass_ppa()); gb
 * is then made from them only when the CPU has to draw the glass after all.
 * gp: GP_H rows of GP_W cells, 8 bits blue, green, red; cells u0..u1, v0..v1
 * hold this backdrop.
 */
#define GP_DS		8
#define GP_W		(W / GP_DS)
#define GP_H		(H / GP_DS)
static uint8_t (*gp)[GP_W][3];
static int gp_ok, gp_u0, gp_v0, gp_u1, gp_v1;
static short gb_u0[W], gb_u1[W];	/* screen column -> its two cells */
static uint8_t gb_fu[W];		/* and the share of the second, in eighths */
static int scene_shown;			/* this frame has the scene under it */

/* Where pixel i lies between two cells (n cells): u0, u1 and the share of
 * u1 in eighths. */
static void glass_pos(int i, int n, short *u0, short *u1, uint8_t *f)
{
	int p8 = 2 * i + 1 - GLASS_DS;		/* (i + 0.5) / 4 - 0.5, in eighths */
	int u = p8 >> 3;

	*f = (uint8_t)(p8 - 8 * u);
	if (u < 0) {
		u = 0;
		*f = 0;
	}
	*u0 = (short)(u < n ? u : n - 1);
	*u1 = (short)(u + 1 < n ? u + 1 : n - 1);
}

/* Three box blurs of 9 cells over t[0..n), in place (edges repeat). */
static void blur9(uint8_t *t, int n, int step)
{
	uint8_t c[GB_W > GB_H ? GB_W : GB_H];

	for (int pass = 0; pass < 3; pass++) {
		unsigned sum = 0;

		for (int i = 0; i < n; i++)
			c[i] = t[i * step];
		for (int i = -4; i <= 4; i++)
			sum += c[i < 0 ? 0 : i >= n ? n - 1 : i];
		for (int i = 0; i < n; i++) {
			t[i * step] = (uint8_t)(sum * 7282u >> 16);	/* / 9 */
			sum += c[i + 5 < n ? i + 5 : n - 1];
			sum -= c[i - 4 > 0 ? i - 4 : 0];
		}
	}
}

/*
 * What is drawn now under a pop-up at x, y, w, h, blurred into gb, with
 * the CSS saturate(1.4): cells reaching 48 px past the box (the blur's
 * reach), the rest of gb as it was. A cell is the mean of 4 of its 16
 * pixels (blurred by 18 px, the rest adds nothing one can see). dim_a:
 * the void over it at that alpha first, for a backdrop not dimmed in fb.
 */
static void glass_backdrop_dim(int x, int y, int w, int h, unsigned dim_a);

static void glass_backdrop(int x, int y, int w, int h)
{
	glass_backdrop_dim(x, y, w, h, 0);
}

/* Three box blurs of 5 cells along n cells of gp from p, step cells apart,
 * all three colours (edges repeat): sigma about 2.4 cells, 20 px. */
static void blur5_gp(uint8_t *p, int n, int step)
{
	uint8_t c[(GP_W > GP_H ? GP_W : GP_H) * 3];

	for (int pass = 0; pass < 3; pass++) {
		for (int i = 0; i < n; i++) {
			c[3 * i] = p[i * step * 3];
			c[3 * i + 1] = p[i * step * 3 + 1];
			c[3 * i + 2] = p[i * step * 3 + 2];
		}
		for (int k = 0; k < 3; k++) {
			unsigned sum = 0;

			for (int i = -2; i <= 2; i++)
				sum += c[3 * (i < 0 ? 0 : i >= n ? n - 1 : i) + k];
			for (int i = 0; i < n; i++) {
				p[i * step * 3 + k] = (uint8_t)((sum * 13108u) >> 16);	/* / 5 */
				sum += c[3 * (i + 3 < n ? i + 3 : n - 1) + k];
				sum -= c[3 * (i - 2 > 0 ? i - 2 : 0) + k];
			}
		}
	}
}

/*
 * glass_backdrop_dim() by the engine: the picture under the pop-up and 48 px
 * around it averaged into gp's cells, then dimmed, saturated and blurred
 * there. 0: not done (no engine, fb not whole, the screen turning).
 */
static int glass_backdrop_ppa(int x, int y, int w, int h, unsigned dim_a)
{
	int u0 = (x - 48) / GP_DS, u1 = (x + w + 48 + GP_DS - 1) / GP_DS;
	int v0 = (y - 48) / GP_DS, v1 = (y + h + 48 + GP_DS - 1) / GP_DS;
	struct wb_ppa_pic in, out;

	if (wb_accel_fd < 0 || W % GP_DS || H % GP_DS || !(fb_whole || (fb_y0 == 0 && fb_y1 == H)))
		return 0;
	if (!gp && !(gp = malloc(sizeof(*gp) * GP_H)))
		return 0;
	u0 = u0 < 0 ? 0 : u0;
	v0 = v0 < 0 ? 0 : v0;
	u1 = u1 > GP_W ? GP_W : u1;
	v1 = v1 > GP_H ? GP_H : v1;
	in = wb_accel_rows(v0 * GP_DS, (v1 - v0) * GP_DS);
	in.x = (uint32_t)(u0 * GP_DS);
	out = (struct wb_ppa_pic){ (uint32_t)(uintptr_t)gp, WB_PPA_RGB888, GP_W, GP_H, (uint32_t)u0, (uint32_t)v0 };
	if (!wb_accel_scale(&in, &out, (u1 - u0) * GP_DS, (v1 - v0) * GP_DS, 16 / GP_DS))
		return 0;
	for (int v = v0; v < v1; v++)
		for (int u = u0; u < u1; u++) {
			uint8_t *c = gp[v][u];
			int s[3] = { c[2], c[1], c[0] }, lum;	/* red, green, blue */

			for (int k = 0; k < 3; k++)
				if (dim_a)
					s[k] = (int)div255((unsigned)s[k] * (255 - dim_a) +
							   ((WB_COLOR_VOID >> (16 - 8 * k)) & 255) * dim_a);
			/* saturate(1.4), as glass_backdrop_dim() */
			lum = (s[0] * 213 + s[1] * 715 + s[2] * 72) / 1000;
			for (int k = 0; k < 3; k++) {
				int ch = lum + (s[k] - lum) * 7 / 5;

				c[2 - k] = (uint8_t)(ch < 0 ? 0 : ch > 255 ? 255 : ch);
			}
		}
	for (int v = v0; v < v1; v++)
		blur5_gp(gp[v][u0], u1 - u0, 1);
	for (int u = u0; u < u1; u++)
		blur5_gp(gp[v0][u], v1 - v0, GP_W);
	gp_u0 = u0;
	gp_u1 = u1;
	gp_v0 = v0;
	gp_v1 = v1;
	gp_ok = 1;
	return 1;
}

/* gp's cell value (8 bits; c 0 red, 1 green, 2 blue) at pixel (px, py), between cells */
static unsigned gp_at(int px, int py, int c)
{
	int fx = px * 2 + 1 - GP_DS, fy = py * 2 + 1 - GP_DS;	/* in 16ths of a cell */
	int u = fx < 0 ? 0 : fx / (2 * GP_DS), v = fy < 0 ? 0 : fy / (2 * GP_DS);
	int au = fx < 0 ? 0 : fx % (2 * GP_DS), av = fy < 0 ? 0 : fy % (2 * GP_DS);
	int un = u + 1, vn = v + 1;

	u = u < gp_u0 ? gp_u0 : u >= gp_u1 ? gp_u1 - 1 : u;
	v = v < gp_v0 ? gp_v0 : v >= gp_v1 ? gp_v1 - 1 : v;
	un = un < gp_u0 ? gp_u0 : un >= gp_u1 ? gp_u1 - 1 : un;
	vn = vn < gp_v0 ? gp_v0 : vn >= gp_v1 ? gp_v1 - 1 : vn;
	return (unsigned)((gp[v][u][2 - c] * (16 - au) + gp[v][un][2 - c] * au) * (16 - av) +
			  (gp[vn][u][2 - c] * (16 - au) + gp[vn][un][2 - c] * au) * av + 128) >> 8;
}

/* The CPU draws the glass after all: gb from gp, as glass_backdrop_dim() would
 * have left it */
static void gp_to_gb(void)
{
	gp_ok = 0;
	if (!gb && !(gb = calloc(3, sizeof(*gb)))) {
		gb_ok = 0;
		return;
	}
	for (int v = gp_v0 * GP_DS / GLASS_DS; v < gp_v1 * GP_DS / GLASS_DS; v++)
		for (int u = gp_u0 * GP_DS / GLASS_DS; u < gp_u1 * GP_DS / GLASS_DS; u++)
			for (int k = 0; k < 3; k++)
				gb[k][v][u] = (uint8_t)gp_at(u * GLASS_DS + GLASS_DS / 2, v * GLASS_DS + GLASS_DS / 2, k);
	if (!gb_fu[W - 1])
		for (int i = 0; i < W; i++)
			glass_pos(i, GB_W, &gb_u0[i], &gb_u1[i], &gb_fu[i]);
}

/* gb's cell (u, v) from the pixels from p (its top left, rows W apart) */
static void gb_cell(int u, int v, const uint16_t *p, unsigned dim_a)
{
	unsigned s[3] = { 0, 0, 0 }, c[3];
	int lum;

	for (int j = 0; j < GLASS_DS; j += 2)
		for (int i = 0; i < GLASS_DS; i += 2) {
			rgb565_split(p[(j + (i >> 1)) * W + i + (j >> 1)], &c[0], &c[1], &c[2]);
			s[0] += c[0];
			s[1] += c[1];
			s[2] += c[2];
		}
	for (int k = 0; k < 3; k++) {
		s[k] /= 4;
		if (dim_a)
			s[k] = div255(s[k] * (255 - dim_a) + ((WB_COLOR_VOID >> (16 - 8 * k)) & 255) * dim_a);
	}
	/* saturate(1.4): away from the grey of the same luminance */
	lum = (int)(s[0] * 213 + s[1] * 715 + s[2] * 72) / 1000;
	for (int k = 0; k < 3; k++) {
		int ch = (int)s[k];

		ch = lum + (ch - lum) * 7 / 5;
		gb[k][v][u] = (uint8_t)(ch < 0 ? 0 : ch > 255 ? 255 : ch);
	}
}

/* gb's cells u0..u1, v0..v1 blurred; gb ready for glass() */
static void gb_blur(int u0, int v0, int u1, int v1)
{
	for (int k = 0; k < 3; k++) {
		for (int v = v0; v < v1; v++)
			blur9(&gb[k][v][u0], u1 - u0, 1);
		for (int u = u0; u < u1; u++)
			blur9(&gb[k][v0][u], v1 - v0, GB_W);
	}
	if (!gb_fu[W - 1])
		for (int i = 0; i < W; i++)
			glass_pos(i, GB_W, &gb_u0[i], &gb_u1[i], &gb_fu[i]);
	gb_ok = 1;
}

static void glass_backdrop_dim(int x, int y, int w, int h, unsigned dim_a)
{
	int u0 = (x - 48) / GLASS_DS, u1 = (x + w + 48 + GLASS_DS - 1) / GLASS_DS;
	int v0 = (y - 48) / GLASS_DS, v1 = (y + h + 48 + GLASS_DS - 1) / GLASS_DS;
	long t0 = wb_now_us();

	if (wb_rec)		/* it reads the frame: nothing to record */
		return;
	if (glass_backdrop_ppa(x, y, w, h, dim_a)) {
		gb_ok = 1;
		tm_glass += wb_now_us() - t0;
		return;
	}
	gp_ok = 0;
	if (!gb && !(gb = calloc(3, sizeof(*gb)))) {
		gb_ok = 0;	/* no memory: the pop-up is unblurred glass */
		return;
	}
	u0 = u0 < 0 ? 0 : u0;
	v0 = v0 < 0 ? 0 : v0;
	u1 = u1 > GB_W ? GB_W : u1;
	v1 = v1 > GB_H ? GB_H : v1;
	for (int v = v0; v < v1; v++)
		for (int u = u0; u < u1; u++)
			gb_cell(u, v, &fb[v * GLASS_DS * W + u * GLASS_DS], dim_a);
	gb_blur(u0, v0, u1, v1);
	tm_glass += wb_now_us() - t0;
}

/*
 * For a program that draws in bands and never holds the whole picture
 * (sysui): the backdrop built from strips of it as they come, rows y0 to
 * y0 + n (whole cells: multiples of GLASS_DS), then blurred once by
 * glass_backdrop_end(). -1: no memory for it.
 */
static int glass_backdrop_rows(const uint16_t *rows, int y0, int n, unsigned dim_a)
{
	gp_ok = 0;
	if (!gb && !(gb = calloc(3, sizeof(*gb))))
		return -1;
	for (int v = y0 / GLASS_DS; v < (y0 + n) / GLASS_DS && v < GB_H; v++)
		for (int u = 0; u < GB_W; u++)
			gb_cell(u, v, &rows[(v * GLASS_DS - y0) * W + u * GLASS_DS], dim_a);
	return 0;
}

static void glass_backdrop_end(void)
{
	if (gb)
		gb_blur(0, 0, GB_W, GB_H);
}

/* One channel of colour c over v at alpha a (0..255). */
static inline unsigned over8(unsigned v, uint32_t c, int sh, unsigned a)
{
	return div255(((c >> sh) & 255) * a + v * (255 - a));
}

/* A pixel of plain glass: x 2048 a channel, plus the dither (o5 for red
 * and blue, o6 for green), in RGB565. */
static inline uint32_t glass_565(int32_t r, int32_t g, int32_t b, unsigned o5, unsigned o6)
{
	unsigned rr = (unsigned)(r >> 3) + o5, gg = (unsigned)(g >> 3) + o6, bb = (unsigned)(b >> 3) + o5;

	return (rr & 0xF800) | (gg >> 5 & 0x7E0) | bb >> 11;
}

/* This row of the blurred backdrop between its two cell rows (v0 and v1,
 * fv eighths of the way), cell u, x8. */
#define GB_ROW(c, u)	(gb[c][v0][u] * (8 - fv) + gb[c][v1][u] * fv)

/*
 * The plain glass of one row over the backdrop, columns x0..x1 of fb row
 * q: the blurred backdrop of this row tinted per cell (v * k + m), read
 * between cells and dithered into RGB565. As glass() below, within a
 * level; a fraction of its cost a pixel.
 */
static void glass_span(uint16_t *q, int x0, int x1, const uint8_t *dth,
		       int v0, int v1, int fv, unsigned k16, const unsigned *m16)
{
	static int32_t cv[GB_W + 1][3];		/* per cell, 8.8 */
	int ua = gb_u0[x0], ub = gb_u1[x1 - 1];
	unsigned o5[4], o6[4], mr = m16[0] >> 8, mg = m16[1] >> 8, mb = m16[2] >> 8;

	/* kept below where the dither would carry into the next channel (no
	 * clamp per pixel) */
	for (int u = ua; u <= ub; u++) {
		int32_t r = (int32_t)((GB_ROW(0, u) * k16 >> 11) + mr);
		int32_t g = (int32_t)((GB_ROW(1, u) * k16 >> 11) + mg);
		int32_t b = (int32_t)((GB_ROW(2, u) * k16 >> 11) + mb);

		cv[u][0] = r > 63487 ? 63487 : r;
		cv[u][1] = g > 64575 ? 64575 : g;
		cv[u][2] = b > 63487 ? 63487 : b;
	}
	cv[ub + 1][0] = cv[ub][0];		/* no step past the last cell */
	cv[ub + 1][1] = cv[ub][1];
	cv[ub + 1][2] = cv[ub][2];
	for (int p = 0; p < 4; p++) {
		o5[p] = dth[p] * 128u;
		o6[p] = dth[p] * 64u;
	}
	/* a cell at a time: from column 2 on, cell u covers columns 4u + 2 to
	 * 4u + 5 at 1, 3, 5 and 7 eighths of the way to the next (glass_pos) */
	for (int px = x0; px < x1;) {
		int u = gb_u0[px], f = gb_fu[px], stop = px < 2 ? 2 : 4 * u + 6, st = px < 2 ? 0 : 2;
		const int32_t *a = cv[u], *n = cv[u < ub ? u + 1 : ub + 1];
		int32_t dr = n[0] - a[0], dg = n[1] - a[1], db = n[2] - a[2];
		int32_t vr = a[0] * 8 + dr * f, sr = dr * st;
		int32_t vg = a[1] * 8 + dg * f, sg = dg * st;
		int32_t vb = a[2] * 8 + db * f, sb = db * st;

		if (stop > x1)
			stop = x1;
		if (stop - px == 4 && px == 4 * u + 2) {	/* a whole cell: two words */
			uint32_t p0 = glass_565(vr, vg, vb, o5[2], o6[2]);
			uint32_t p1 = glass_565(vr + sr, vg + sg, vb + sb, o5[3], o6[3]);
			uint32_t p2 = glass_565(vr + 2 * sr, vg + 2 * sg, vb + 2 * sb, o5[0], o6[0]);
			uint32_t p3 = glass_565(vr + 3 * sr, vg + 3 * sg, vb + 3 * sb, o5[1], o6[1]);

			*(u32_alias *)&q[px] = p0 | p1 << 16;
			*(u32_alias *)&q[px + 2] = p2 | p3 << 16;
			px += 4;
			continue;
		}
		for (; px < stop; px++) {
			q[px] = (uint16_t)glass_565(vr, vg, vb, o5[px & 3], o6[px & 3]);
			vr += sr;
			vg += sg;
			vb += sb;
		}
	}
}

/* The same over what is drawn in fb (unfrosted glass): v * k + m a pixel. */
static void glass_span_fb(uint16_t *q, int x0, int x1, const uint8_t *dth,
			  unsigned k16, const unsigned *m16)
{
	if (!k16) {	/* opaque (the flat cards): the same four pixels over and over */
		uint16_t pat[4];

		for (int i = 0; i < 4; i++) {
			unsigned r = ((m16[0] + 32768) >> 16) + dth[i] / 2, g = ((m16[1] + 32768) >> 16) + dth[i] / 4;
			unsigned b = ((m16[2] + 32768) >> 16) + dth[i] / 2;

			r >>= 3;
			g >>= 2;
			b >>= 3;
			pat[i] = (uint16_t)((r > 31 ? 31 : r) << 11 | (g > 63 ? 63 : g) << 5 | (b > 31 ? 31 : b));
		}
		fill4(q, x0, x1 - x0, pat);
		return;
	}
	for (int px = x0; px < x1; px++) {
		unsigned r, g, b, d = dth[px & 3];

		rgb565_split(q[px], &r, &g, &b);
		r = ((r * k16 + m16[0] + 32768) >> 16) + d / 2;
		g = ((g * k16 + m16[1] + 32768) >> 16) + d / 4;
		b = ((b * k16 + m16[2] + 32768) >> 16) + d / 2;
		r >>= 3;
		g >>= 2;
		b >>= 3;
		q[px] = (uint16_t)((r > 31 ? 31 : r) << 11 | (g > 63 ? 63 : g) << 5 | (b > 31 ? 31 : b));
	}
}

/* A pixel's cover (a) and white edge plus highlights (e) in a box of glass
 * of style st, 0..255 each. */
static void glass_ae(uint8_t *ae, int px, int py, int x, int y, int w, int h, int r,
		     const struct glass_style *st)
{
	unsigned a = cover(rr_dist(px, py, x, y, w, h, r)), e = 0;
	int b = st->inset, rb = r > b ? r - b : 0;

	if (st->edge) {
		unsigned ai = cover(rr_dist(px, py, x + 1, y + 1, w - 2, h - 2, r > 1 ? r - 1 : 0));

		e = a > ai ? div255((a - ai) * st->edge) : 0;
	}
	if (st->hi || st->lo) {
		unsigned ai = cover(rr_dist(px, py, x + b, y + b, w - 2 * b, h - 2 * b, rb));
		unsigned ah = cover(rr_dist(px, py, x + b, y + b + 1, w - 2 * b, h - 2 * b - 2, rb));

		if (ai > ah)	/* the highlight inside the top (or bottom) */
			e += div255((ai - ah) * (py - y < h / 2 ? st->hi : st->lo));
	}
	ae[0] = (uint8_t)a;
	ae[1] = (uint8_t)(e > 255 ? 255 : e);
}

/*
 * The cover and edge of a box's corners (n = r + 3 rows and columns from
 * each corner) and of the 3 columns at its sides in between: the same for
 * every box of a style with that radius that is at least 2 n across and
 * down (left and right mirror). Kept for the last few.
 */
#define GC_MAX		8
struct glass_corner {
	int n, kind;			/* n 0: unused */
	uint8_t top[GC_MAX][GC_MAX][2], bot[GC_MAX][GC_MAX][2], side[3][2];
};

static const struct glass_corner *glass_corner(int x, int y, int w, int h, int r, int kind)
{
	static struct glass_corner gcs[6];
	static int next;
	struct glass_corner *g;
	int n = r + 3;

	if (n > GC_MAX || w < 2 * n || h < 2 * n)
		return NULL;
	for (int k = 0; k < 6; k++)
		if (gcs[k].n == n && gcs[k].kind == kind)
			return &gcs[k];
	g = &gcs[next];
	next = (next + 1) % 6;
	for (int j = 0; j < n; j++)
		for (int i = 0; i < n; i++) {
			glass_ae(g->top[j][i], x + i, y + j, x, y, w, h, r, &glass_styles[kind]);
			glass_ae(g->bot[j][i], x + i, y + h - n + j, x, y, w, h, r, &glass_styles[kind]);
		}
	for (int i = 0; i < 3; i++)
		glass_ae(g->side[i], x + i, y + h / 2, x, y, w, h, r, &glass_styles[kind]);
	g->n = n;
	g->kind = kind;
	return g;
}

/*
 * A box of glass of a kind (glass_styles) over what is drawn: the void and
 * the sheen worked out in 8 bits a channel and dithered into RGB565 (a 4 x
 * 4 Bayer matrix: a few percent of white over the dark scene are less than
 * one RGB565 step, and would show as bands). A frosted kind reads gb, as
 * glass_backdrop() left it; without it (drawn in bands), what is drawn
 * under the box, with the void at 95 % instead of 60 %.
 */
/* The sheen's alpha on row j of a box h high (glass()) */
static unsigned glass_sheen(const struct glass_style *st, int j, int h)
{
	int mid = h * st->at_pct / 100;

	return j < mid ? st->s0 - (st->s0 - st->s1) * (unsigned)j / (unsigned)mid :
	       st->s1 * (unsigned)(h - j) / (unsigned)(h - mid);
}

/* Row j's glass over v as v * k + m, 16.16 (glass()) */
static void glass_km(const struct glass_style *st, unsigned ta, unsigned sa, unsigned *k16, unsigned *m16)
{
	*k16 = (unsigned)(((255u - ta) * (255 - sa) * 65536ull + 32512) / 65025);
	for (int c = 0; c < 3; c++) {
		unsigned t = (WB_COLOR_VOID >> (16 - 8 * c)) & 255, sv = (st->sheen >> (16 - 8 * c)) & 255;

		m16[c] = (unsigned)(((t * ta * (255 - sa) + sv * sa * 255u) * 65536ull + 32512) / 65025);
	}
}

/*
 * A frosted box by the engine, from gp: each cell tinted as its row's glass
 * (the void and the sheen), drawn up 8 times bands of a few cells at a time
 * with a cell more around them (so the bands meet without a seam), and
 * dithered into fb by blending a 4 x 4 pattern of alpha 0..7 in white over it
 * (the engine has no dither of its own, and the steps of RGB565 would show as
 * bands). The edge, the highlight and the corners, which blend with what is
 * under the box, the CPU draws as glass() does. 0: nothing drawn, the CPU's
 * turn.
 */
#define GP_BAND		6	/* cell rows a band */
static int glass_ppa(int x, int y, int w, int h, int r, int kind)
{
	static const uint8_t bayer[4][4] = {
		{ 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 },
	};
	const struct glass_style *st = &glass_styles[kind];
	const struct glass_corner *gc = glass_corner(x, y, w, h, r, kind);
	int cu0 = x / GP_DS - 1, cu1 = (x + w + GP_DS - 1) / GP_DS + 1;
	int cv0 = y / GP_DS - 1, cv1 = (y + h + GP_DS - 1) / GP_DS + 1;
	int ya = y > fb_y0 ? y : fb_y0, yb = y + h < fb_y1 ? y + h : fb_y1, n, tw, pw = W + 4;
	uint8_t *t, *band, *pat;
	int ok = 1;

	if (!gp_ok || wb_accel_fd < 0 || wb_rec || !gc || w < 2 * gc->n + 2 || h < 2 * gc->n + 2)
		return 0;
	cu0 = cu0 < gp_u0 ? gp_u0 : cu0;
	cv0 = cv0 < gp_v0 ? gp_v0 : cv0;
	cu1 = cu1 > gp_u1 ? gp_u1 : cu1;
	cv1 = cv1 > gp_v1 ? gp_v1 : cv1;
	if (cu0 * GP_DS > x || cu1 * GP_DS < x + w || cv0 * GP_DS > y || cv1 * GP_DS < y + h)
		return 0;	/* gp holds another box's backdrop */
	if (ya >= yb)
		return 1;
	n = gc->n;
	tw = cu1 - cu0;
	t = malloc((size_t)tw * (cv1 - cv0) * 3);
	band = malloc((size_t)tw * GP_DS * (GP_BAND + 2) * GP_DS * 3);
	pat = malloc((size_t)pw * (GP_BAND * GP_DS + 4));
	if (!t || !band || !pat) {
		free(t);
		free(band);
		free(pat);
		return 0;
	}
	/* each cell as the glass of the row through its middle; green 2 lower,
	 * for what the pattern adds to it (0..7 where its steps are 4) */
	for (int v = cv0; v < cv1; v++) {
		int j = v * GP_DS + GP_DS / 2 - y;
		unsigned k16, m16[3];

		j = j < 0 ? 0 : j >= h ? h - 1 : j;
		glass_km(st, st->tint, glass_sheen(st, j, h), &k16, m16);
		for (int u = cu0; u < cu1; u++)
			for (int c = 0; c < 3; c++) {
				int val = (int)((gp[v][u][2 - c] * k16 + m16[c] + 32768) >> 16) - (c == 1 ? 2 : 0);

				t[((v - cv0) * tw + u - cu0) * 3 + 2 - c] = (uint8_t)(val < 0 ? 0 : val > 255 ? 255 : val);
			}
	}
	for (int j = 0; j < GP_BAND * GP_DS + 4; j++)
		for (int i = 0; i < pw; i++)
			pat[j * pw + i] = (uint8_t)(bayer[j & 3][i & 3] / 2);
	/* bands of GP_BAND cell rows, each drawn up with a cell row more on both sides */
	for (int c0 = ya / GP_DS; ok && c0 * GP_DS < yb; c0 += GP_BAND) {
		int i0 = c0 - 1 < cv0 ? cv0 : c0 - 1, i1 = c0 + GP_BAND + 1 > cv1 ? cv1 : c0 + GP_BAND + 1;
		int ra = c0 * GP_DS > ya ? c0 * GP_DS : ya, rb = (c0 + GP_BAND) * GP_DS < yb ? (c0 + GP_BAND) * GP_DS : yb;
		struct wb_ppa_pic in = { (uint32_t)(uintptr_t)t, WB_PPA_RGB888, (uint32_t)tw, (uint32_t)(cv1 - cv0),
					 0, (uint32_t)(i0 - cv0) };
		struct wb_ppa_pic out = { (uint32_t)(uintptr_t)band, WB_PPA_RGB888, (uint32_t)(tw * GP_DS),
					  (uint32_t)((GP_BAND + 2) * GP_DS), 0, 0 };

		if (!wb_accel_scale(&in, &out, tw, i1 - i0, 16 * GP_DS)) {
			ok = 0;
			break;
		}
		/* the rows of this band: the corners' rows leave n columns each side to
		 * the CPU, the others 3 (the edge and the highlight's corner) */
		for (int py = ra; py < rb && ok;) {
			int j = py - y, in_c = j < n || j >= h - n, side = in_c ? n : 3;
			int end = in_c ? (j < n ? y + n : rb) : y + h - n;
			struct wb_ppa_blend b = { .w = 0 };

			end = end > rb ? rb : end;
			b.bg = (struct wb_ppa_pic){ (uint32_t)(uintptr_t)band, WB_PPA_RGB888, (uint32_t)(tw * GP_DS),
						    (uint32_t)((GP_BAND + 2) * GP_DS), (uint32_t)(x + side - cu0 * GP_DS),
						    (uint32_t)(py - i0 * GP_DS) };
			b.fg = (struct wb_ppa_pic){ (uint32_t)(uintptr_t)pat, WB_PPA_A8, (uint32_t)pw,
						    (uint32_t)(GP_BAND * GP_DS + 4), (uint32_t)((x + side) & 3),
						    (uint32_t)(py & 3) };
			b.out = wb_accel_rows(py, end - py);
			b.out.x = (uint32_t)(x + side);
			b.w = (uint32_t)(w - 2 * side);
			b.h = (uint32_t)(end - py);
			b.rgb = 0xFFFFFF;
			ok = wb_accel_call(WB_PPA_BLEND, &b);
			py = end;
		}
	}
	free(band);
	free(pat);
	if (!ok) {
		free(t);
		return 0;
	}
	/* the CPU's part: the sides and corners from the cells, over what is under
	 * them; the edge and highlight along the top and bottom over the glass */
	for (int py = ya; py < yb; py++) {
		int j = py - y, in_c = j < n || j >= h - n, side = in_c ? n : 3;
		const uint8_t (*ct)[2] = j < n ? gc->top[j] : j >= h - n ? gc->bot[j - (h - n)] : NULL;
		unsigned rowe = ct ? ct[n - 1][1] : 0, k16, m16[3];
		const uint8_t *dth = bayer[py & 3];
		uint16_t *q = &fb[py * W];

		glass_km(st, st->tint, glass_sheen(st, j, h), &k16, m16);
		for (int i = 0; i < w; i++) {
			int px = x + i, ci = i < w / 2 ? i : w - 1 - i;
			const uint8_t *ae;
			unsigned a, e, rgb[3], d = dth[px & 3];

			if (i == side) {	/* the engine's part */
				if (rowe)
					for (; i < w - side; i++) {
						rgb565_split(q[x + i], &rgb[0], &rgb[1], &rgb[2]);
						for (int c = 0; c < 3; c++)
							rgb[c] = div255(rgb[c] * (255 - rowe) + 255 * rowe);
						d = dth[(x + i) & 3];
						q[x + i] = (uint16_t)(((rgb[0] + d / 2) >> 3 > 31 ? 31 : (rgb[0] + d / 2) >> 3) << 11 |
								      ((rgb[1] + d / 4) >> 2 > 63 ? 63 : (rgb[1] + d / 4) >> 2) << 5 |
								      ((rgb[2] + d / 2) >> 3 > 31 ? 31 : (rgb[2] + d / 2) >> 3));
					}
				i = w - side - 1;
				continue;
			}
			ae = ct ? ct[ci] : gc->side[ci];
			a = ae[0];
			e = ae[1];
			if (!a)
				continue;
			rgb565_split(q[px], &rgb[0], &rgb[1], &rgb[2]);
			for (int c = 0; c < 3; c++) {
				unsigned v = (gp_at(px, py, c) * k16 + m16[c] + 32768) >> 16;

				v = v > 255 ? 255 : v;
				if (e)
					v = div255(v * (255 - e) + 255 * e);
				rgb[c] = div255(v * a + rgb[c] * (255 - a));
			}
			q[px] = (uint16_t)(((rgb[0] + d / 2) >> 3 > 31 ? 31 : (rgb[0] + d / 2) >> 3) << 11 |
					   ((rgb[1] + d / 4) >> 2 > 63 ? 63 : (rgb[1] + d / 4) >> 2) << 5 |
					   ((rgb[2] + d / 2) >> 3 > 31 ? 31 : (rgb[2] + d / 2) >> 3));
		}
	}
	free(t);
	return 1;
}

static void glass(int x, int y, int w, int h, int r, int kind)
{
	static const uint8_t bayer[4][4] = {
		{ 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 },
	}, round8[4][4] = {
		{ 8, 8, 8, 8 }, { 8, 8, 8, 8 }, { 8, 8, 8, 8 }, { 8, 8, 8, 8 },
	};
	const struct glass_style *st = &glass_styles[kind];
	int based = st->frosted && gb_ok, bar = kind == GLASS_BAR;
	/*
	 * Not frosted (tiles, rows, bars, the focus): one flat colour, the
	 * sheen's mean over the opaque void, rounded, the scene not through
	 * it. The design's 85 %
	 * with a sheen falling 7 % to 2 % spans 2-4 levels of RGB565 here:
	 * rounded they showed as stripes on the panel, dithered as a grain
	 * behind the text, and the rows must look calm and flat.
	 */
	int flat = !st->frosted, mid0 = h * st->at_pct / 100;
	unsigned sa_flat = h > 0 ? (unsigned)(((st->s0 + st->s1) * mid0 + st->s1 * (h - mid0)) / (2 * h)) : 0;
	const uint8_t (*dt)[4] = flat ? round8 : bayer;
	const struct glass_corner *gc = NULL;
	long t0 = wb_now_us();

	if (r > WB_SQUARE)
		r = WB_SQUARE;
	if (x < 0 || y < 0 || x + w > W || y + h > H || w <= 0 || h <= 0)
		return;
	if (wb_rec) {
		int k[] = { 8, x, w, r, kind, based ? (int)wb_gb_want : 0 };

		wb_rec_rows(y, y + h, k, sizeof(k));
		return;
	}
	if (based && gp_ok) {
		if (glass_ppa(x, y, w, h, r, kind)) {
			tm_glass += wb_now_us() - t0;
			return;
		}
		gp_to_gb();	/* the CPU's way after all */
		based = gb_ok;
	}
	if (!bar)
		gc = glass_corner(x, y, w, h, r, kind);
	for (int j = 0; j < h; j++) {
		int py = y + j, mid = h * st->at_pct / 100;
		/* a frosted kind without its blurred backdrop (drawn in bands):
		 * the void at 95 %, or the text under it shows through (90 %
		 * was enough while pop-ups dimmed by 68 %; under the 35 % of
		 * WB_DIM_A Write's text read through it) */
		unsigned sa, ta = flat ? 255 : !gb_ok ? 242 : st->tint;
		unsigned k16, m16[3], kp, mp[3];	/* with the row's edge; without */
		short v0 = 0, v1 = 0;
		uint8_t fv = 0;
		int lo = 0, hi = 0;		/* this row's plain glass: [lo, hi) */
		const uint8_t (*ct)[2] = NULL;	/* this row's corners, if it has them */
		unsigned rowe = 0;		/* an edge or highlight along the whole row */

		if (py < fb_y0 || py >= fb_y1)
			continue;
		/* the sheen: s0 at the top, s1 at mid, 0 at the bottom */
		sa = flat ? sa_flat : j < mid ? st->s0 - (st->s0 - st->s1) * (unsigned)j / (unsigned)mid :
		     st->s1 * (unsigned)(h - j) / (unsigned)(h - mid);
		if (based)
			glass_pos(py, GB_H, &v0, &v1, &fv);
		/* the void and then this row's sheen over v, as one v * k + m in
		 * 16.16 (within a level of the two blends) */
		k16 = (unsigned)(((255u - ta) * (255 - sa) * 65536ull + 32512) / 65025);
		for (int c = 0; c < 3; c++) {
			unsigned t = (WB_COLOR_VOID >> (16 - 8 * c)) & 255, sv = (st->sheen >> (16 - 8 * c)) & 255;

			m16[c] = (unsigned)(((t * ta * (255 - sa) + sv * sa * 255u) * 65536ull + 32512) / 65025);
		}
		if (bar) {
			lo = 0;
			hi = w;
			rowe = j == 0 ? st->edge : 0;
		} else if (gc) {
			int n = gc->n;

			ct = j < n ? gc->top[j] : j >= h - n ? gc->bot[j - (h - n)] : NULL;
			lo = ct ? n : 3;
			hi = w - lo;
			if (ct)		/* the edge or highlight along the top or bottom */
				rowe = ct[n - 1][1];
		}
		kp = k16;
		mp[0] = m16[0];
		mp[1] = m16[1];
		mp[2] = m16[2];
		if (rowe) {
			k16 = (unsigned)((uint64_t)k16 * (255 - rowe) / 255);
			for (int c = 0; c < 3; c++)
				m16[c] = (unsigned)((uint64_t)m16[c] * (255 - rowe) / 255) + rowe * 65536u;
		}
		if (lo < hi) {
			if (based)
				glass_span(&fb[py * W], x + lo, x + hi, dt[py & 3], v0, v1, fv, k16, m16);
			else
				glass_span_fb(&fb[py * W], x + lo, x + hi, dt[py & 3], k16, m16);
		}
		for (int i = 0; i < w; i++) {
			int px = x + i, dth = dt[py & 3][px & 3];
			unsigned a, e, rgb[3], base[3];
			uint16_t *q = &fb[py * W + px];
			uint8_t own[2];
			const uint8_t *ae = own;

			if (i == lo && lo < hi) {
				i = hi - 1;
				continue;
			}
			if (gc) {
				int ci = i < w / 2 ? i : w - 1 - i;

				ae = ct ? ct[ci] : gc->side[ci];
			} else {
				glass_ae(own, px, py, x, y, w, h, r, st);
			}
			a = ae[0];
			e = ae[1];
			if (!a)
				continue;
			rgb565_split(*q, &rgb[0], &rgb[1], &rgb[2]);
			if (based) {	/* the blurred backdrop, bilinearly */
				unsigned fu = gb_fu[px], u0 = (unsigned)gb_u0[px], u1 = (unsigned)gb_u1[px];

				for (int c = 0; c < 3; c++)
					base[c] = (GB_ROW(c, u0) * (8 - fu) + GB_ROW(c, u1) * fu + 32) >> 6;
			} else {
				base[0] = rgb[0];
				base[1] = rgb[1];
				base[2] = rgb[2];
			}
			for (int c = 0; c < 3; c++) {
				int sh = 16 - 8 * c;
				unsigned v = (base[c] * kp + mp[c] + 32768) >> 16;	/* the glass */

				if (e)
					v = over8(v > 255 ? 255 : v, 0xFFFFFF, sh, e);
				rgb[c] = div255(v * a + rgb[c] * (255 - a));
			}
			rgb[0] = (rgb[0] + dth / 2) >> 3;
			rgb[1] = (rgb[1] + dth / 4) >> 2;
			rgb[2] = (rgb[2] + dth / 2) >> 3;
			*q = (uint16_t)((rgb[0] > 31 ? 31 : rgb[0]) << 11 | (rgb[1] > 63 ? 63 : rgb[1]) << 5 |
					(rgb[2] > 31 ? 31 : rgb[2]));
		}
	}
	tm_glass += wb_now_us() - t0;
}

/*
 * box() (wbdraw.h) with its shape worked out once: per pixel the glow's
 * alpha, the cover (for the fill) and the border's alpha, as box() finds
 * them, kept for a quarter of the box with its glow (the rest mirrors
 * it). Drawing it then only blends. box() works out the distance to the
 * rounded rectangle per pixel, with a square root in the corners: ~15 ms
 * for the focus of a tile with its glow, ~2 ms for a 52 px badge.
 */
struct shape {
	int w, h, r, bw;
	const struct glow *g;
	int ext, qw, qh;	/* the glow's reach; the quarter's size */
	uint8_t *m;		/* qw x qh x 4: glow (outside and inside), cover, border, core */
	uint16_t *in;		/* per row of the quarter: where glow and border end; */
	uint16_t *c0, *c1;	/* and where the core is */
};

#define SHAPES_MAX	6
static struct shape shapes[SHAPES_MAX];

static const struct shape *shape_get(int w, int h, int r, int bw, const struct glow *g)
{
	struct shape *sh = 0;

	for (int i = 0; i < SHAPES_MAX; i++) {
		struct shape *t = &shapes[i];

		if (t->m && t->w == w && t->h == h && t->r == r && t->bw == bw && t->g == g)
			return t;
		if (!t->m && !sh)
			sh = t;
	}
	if (!sh) {			/* all taken: the first goes */
		sh = &shapes[0];
		kept_bytes -= (long)sh->qw * sh->qh * 4 + sh->qh * 6;
		free(sh->m);
		free(sh->in);
		sh->m = 0;
	}
	sh->ext = g ? g->n / 4 + 1 : 1;
	sh->qw = (w + 2 * sh->ext + 1) / 2;
	sh->qh = (h + 2 * sh->ext + 1) / 2;
	sh->m = malloc((size_t)sh->qw * sh->qh * 4);
	sh->in = malloc((size_t)sh->qh * 6);
	if (!sh->m || !sh->in) {
		free(sh->m);
		free(sh->in);
		sh->m = 0;
		return 0;
	}
	sh->c0 = sh->in + sh->qh;
	sh->c1 = sh->c0 + sh->qh;
	sh->w = w;
	sh->h = h;
	sh->r = r;
	sh->bw = bw;
	sh->g = g;
	kept_bytes += (long)sh->qw * sh->qh * 4 + sh->qh * 6;
	for (int j = 0; j < sh->qh; j++) {
		int py = j - sh->ext;		/* the box at 0, 0 */

		sh->in[j] = (uint16_t)sh->qw;
		sh->c0[j] = sh->c1[j] = 0;
		for (int i = 0; i < sh->qw; i++) {
			int px = i - sh->ext, d = rr_dist(px, py, 0, 0, w, h, r), di = 0;
			uint8_t *q = &sh->m[(j * sh->qw + i) * 4];
			unsigned ao = d < 8 + 16 ? cover(d) : 0, ba = 0, go, gi, ca;

			if (d < 8 + 16) {
				di = rr_dist(px, py, bw, bw, w - 2 * bw, h - 2 * bw, r > bw ? r - bw : 0);
				if (bw) {
					unsigned ai = cover(di);

					ba = ao > ai ? ao - ai : 0;
				}
			}
			glow_at(g, px, py, 0, 0, w, h, bw, d, di, &go, &gi, &ca);
			q[0] = (uint8_t)(gi > go ? gi : go);
			q[1] = (uint8_t)ao;
			q[2] = (uint8_t)ba;
			q[3] = (uint8_t)ca;
			if (ca && !sh->c1[j])
				sh->c0[j] = (uint16_t)i;
			if (ca)
				sh->c1[j] = (uint16_t)(i + 1);
		}
		/* from the outside in: past the last glow, border or core, nothing */
		for (int i = sh->qw - 1; i >= 0; i--) {
			const uint8_t *q = &sh->m[(j * sh->qw + i) * 4];

			if (q[0] || q[2] || q[3])
				break;
			sh->in[j] = (uint16_t)i;
		}
	}
	return sh;
}

/*
 * A shape's glow and border as one 8-bit mask of the whole box with its glow,
 * for the engine (wb_accel_mask): what box_shaped() puts in cyan, in one
 * blend. Kept for the last shape (the focus moves between boxes of one size);
 * the inside is 0.
 */
#define MASKS_MAX	1
static struct { const struct shape *sh; int w, h, r, bw; uint8_t *m; } shape_masks[MASKS_MAX];

static const uint8_t *shape_mask(const struct shape *sh)
{
	static int next;
	int tw = sh->w + 2 * sh->ext, th = sh->h + 2 * sh->ext, k;
	uint8_t *m;

	for (k = 0; k < MASKS_MAX; k++)
		if (shape_masks[k].sh == sh && shape_masks[k].w == sh->w && shape_masks[k].h == sh->h &&
		    shape_masks[k].r == sh->r && shape_masks[k].bw == sh->bw && shape_masks[k].m)
			return shape_masks[k].m;
	k = next;
	next = (next + 1) % MASKS_MAX;
	free(shape_masks[k].m);
	shape_masks[k].m = m = malloc((size_t)tw * th);
	if (!m)
		return NULL;
	for (int jj = 0; jj < th; jj++) {
		int j = jj < sh->qh ? jj : th - 1 - jj;

		for (int ii = 0; ii < tw; ii++) {
			int i = ii < sh->qw ? ii : tw - 1 - ii;
			const uint8_t *q = &sh->m[(j * sh->qw + i) * 4];

			/* the glow, then the border over it */
			m[jj * tw + ii] = (uint8_t)(255 - div255((255u - q[0]) * (255u - q[2])));
		}
	}
	shape_masks[k].sh = sh;
	shape_masks[k].w = sh->w;
	shape_masks[k].h = sh->h;
	shape_masks[k].r = sh->r;
	shape_masks[k].bw = sh->bw;
	return m;
}

/* box(), from its shape: the same pixels. */
static void box_shaped(int x, int y, int w, int h, int r, uint32_t fill_c, unsigned fill_a,
		       uint32_t border_c, int bw, const struct glow *g)
{
	const struct shape *sh;
	int tw, th;

	if (r > WB_SQUARE)
		r = WB_SQUARE;
	sh = shape_get(w, h, r, bw, g);

	if (wb_rec && sh) {
		int k[] = { 9, x, y, w, h, r, (int)fill_c, (int)fill_a, (int)border_c, bw, WB_P(g) };

		wb_rec_rows(y - sh->ext, y + h + sh->ext, k, sizeof(k));
		return;
	}
	if (!sh) {
		box(x, y, w, h, r, fill_c, fill_a, border_c, bw, g);
		return;
	}
	tw = w + 2 * sh->ext;
	th = h + 2 * sh->ext;
	/* the focus (cyan, no fill) by the engine, in one call: where the mask
	 * is 0 the engine leaves the pixel as it is (ppatest, badge) */
	if (!fill_a && border_c == WB_COLOR_CYAN && wb_accel_fd >= 0) {
		const uint8_t *m = shape_mask(sh);

		if (m && wb_accel_mask(m, tw, th, x - sh->ext, y - sh->ext, x - sh->ext, y - sh->ext, tw, th,
				       WB_COLOR_CYAN)) {
			/* the core, in its own colour, over it */
			for (int jj = 0; g && g->core_a && jj < th; jj++) {
				int py = y - sh->ext + jj, j = jj < sh->qh ? jj : th - 1 - jj;
				const uint8_t *row = &sh->m[j * sh->qw * 4];

				for (int i = sh->c0[j]; i < sh->c1[j]; i++) {
					put(x - sh->ext + i, py, g->core_c, row[i * 4 + 3]);
					if (tw - 1 - i != i)
						put(x - sh->ext + tw - 1 - i, py, g->core_c, row[i * 4 + 3]);
				}
			}
			return;
		}
	}
	for (int jj = 0; jj < th; jj++) {
		int py = y - sh->ext + jj, j = jj < sh->qh ? jj : th - 1 - jj, in = sh->in[j];
		const uint8_t *row = &sh->m[j * sh->qw * 4];

		if (py < fb_y0 || py >= fb_y1)
			continue;
		for (int ii = 0; ii < tw; ii++) {
			int i = ii < sh->qw ? ii : tw - 1 - ii;
			const uint8_t *q = &row[i * 4];

			if (i >= in && !fill_a) {	/* the inside: nothing to draw */
				ii = tw - 1 - in;
				continue;
			}
			if (fill_a && q[1])
				put(x - sh->ext + ii, py, fill_c, q[1] * fill_a / 255);
			if (q[0])
				put(x - sh->ext + ii, py, WB_COLOR_CYAN, q[0]);
			if (q[3])
				put(x - sh->ext + ii, py, g->core_c, q[3]);
			if (q[2])
				put(x - sh->ext + ii, py, border_c, q[2]);
		}
	}
}


/* A pop-up's panel and a card (wbdraw.h) as glass over the scene: 1, or 0
 * to leave them plain. The panel is frosted when fb holds the whole
 * picture; drawn in bands, fb has only the band, so it is plain glass. */
/*
 * The blur under a frosted panel is kept between frames drawn with
 * wb_frame(): recorded, a panel's backdrop is everything drawn before it
 * (wb_gb_want: the calls so far and the panel's box); drawn, the blur in gb
 * is used again while it is of the same backdrop (wb_gb_have), as when only
 * the pop-up's focus moved, and the panel's bands are drawn alone.
 */
/*
 * The soft shadow a pop-up casts on what is under it: black (what is under a
 * pop-up is dimmed to near the void already), at most SHADOW_A where the panel's edge is, fading to nothing SHADOW_R px out, the
 * light from a little above (the shadow SHADOW_DY lower). Dithered, as the
 * glass: the steps of RGB565 in the dark would show as rings. Only around
 * the box; under it the glass covers it. Drawn with what is around the panel
 * (wb_glass_panel(), the menu's dim around the Apps panel), not again over
 * itself.
 */
#define SHADOW_R	32
#define SHADOW_DY	10
#define SHADOW_A	170
static void glass_shadow(int x, int y, int w, int h)
{
	static const uint8_t bayer[4][4] = {
		{ 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 },
	};
	static uint8_t lut[SHADOW_R];
	int sy = y + SHADOW_DY, y0 = sy - SHADOW_R, y1 = sy + h + SHADOW_R;
	if (wb_rec) {
		int k[] = { 14, x, y, w, h };

		wb_rec_rows(y0, y1, k, sizeof(k));
		return;
	}
	if (!lut[0])
		for (int d = 0; d < SHADOW_R; d++) {	/* (1 - d/R)^2: soft at its end */
			unsigned t = (unsigned)(SHADOW_R - d) * 256 / SHADOW_R;

			lut[d] = (uint8_t)(SHADOW_A * t * t >> 16);
		}
	y0 = y0 < fb_y0 ? fb_y0 : y0;
	y1 = y1 > fb_y1 ? fb_y1 : y1;
	for (int py = y0; py < y1; py++) {
		int dy = py < sy ? sy - py : py >= sy + h ? py - (sy + h - 1) : 0;
		int under = py >= y && py < y + h;
		const uint8_t *dth = bayer[py & 3];

		for (int px = x - SHADOW_R < 0 ? 0 : x - SHADOW_R; px < x + w + SHADOW_R && px < W; px++) {
			int dx = px < x ? x - px : px >= x + w ? px - (x + w - 1) : 0, d;
			unsigned a, na, r, g, b, dd = dth[px & 3];
			uint16_t *q = &fb[py * W + px];

			if (under && !dx) {		/* under the panel */
				px = x + w - 1;
				continue;
			}
			d = dx && dy ? isqrt((unsigned)(dx * dx + dy * dy)) : dx + dy;
			if (d >= SHADOW_R || !(a = lut[d]))
				continue;
			na = 255 - a;
			rgb565_split(*q, &r, &g, &b);
			r = r * na / 255 + dd / 2;
			g = g * na / 255 + dd / 4;
			b = b * na / 255 + dd / 2;
			r >>= 3;
			g >>= 2;
			b >>= 3;
			*q = (uint16_t)((r > 31 ? 31 : r) << 11 | (g > 63 ? 63 : g) << 5 | (b > 31 ? 31 : b));
		}
	}
}

/* gb holds the backdrop of the pop-ups drawn now, built by the program
 * (glass_backdrop_rows: it draws in bands, as sysui does) */
static int wb_gb_given;

static int wb_glass_panel(int x, int y, int w, int h, int r)
{
	if (!scene_shown && !(wb_gb_given && gb))
		return 0;
	glass_shadow(x, y, w, h);
	if (wb_rec) {
		if (wb_rec_whole) {	/* frosted when drawn: of this backdrop */
			int k[] = { 13, x, y, w, h };

			wb_rec_rows(y, y + h, k, sizeof(k));
			wb_gb_want = wb_rec_run;
			wb_rec_panels++;
			gb_ok = 1;
		} else {
			gb_ok = 0;
		}
	} else if (wb_gb_given && gb) {
		gb_ok = 1;		/* the program's own */
		gp_ok = 0;
	} else if (wb_rec_drawing && (gb || gp_ok) && wb_gb_have == wb_gb_want) {
		gb_ok = 1;		/* the same backdrop's blur, kept */
	} else if (fb_whole || (fb_y0 == 0 && fb_y1 == H)) {
		glass_backdrop(x, y, w, h);
		wb_gb_have = wb_rec_drawing ? wb_gb_want : 0;
	} else {
		gb_ok = 0;
	}
	glass(x, y, w, h, r, GLASS_PANEL);
	return 1;
}

static int wb_glass_card(int x, int y, int w, int h, int r, int on, const struct glow *g)
{
	if (!scene_shown)
		return 0;
	(void)g;
	if (on) {	/* the focus: opaque, the scene not through it */
		focus_sheen(x, y, w, h, r, WB_FOCUS_BORDER_W);
		box_shaped(x, y, w, h, r, WB_COLOR_CYAN, 0, WB_COLOR_CYAN, WB_FOCUS_BORDER_W, &GLOW_FOCUS);
	} else {
		glass(x, y, w, h, r, GLASS_TILE);
	}
	return 1;
}

/* The hint bar (wbdraw.h) as glass over the scene; plain elsewhere. */
static void hint_glass(int y0)
{
	if (scene_shown) {
		glass(0, y0, W, WB_HINT_BAR_H, 0, GLASS_BAR);
	} else {
		fill(0, y0, W, WB_HINT_BAR_H, WB_COLOR_SURFACE1);
		fill(0, y0, W, 1, WB_COLOR_LINE);
	}
}


/* dim() (the void at a) but for the box x0..x1, y0..y1 (a panel goes
 * there) */
static void dim_outside(unsigned a, int x0, int y0, int x1, int y1)
{
	uint16_t lr[32], lg[64], lb[32];
	unsigned na = 255 - a;
	uint32_t c = WB_COLOR_VOID;
	int top = y0 < fb_y0 ? fb_y0 : y0 > fb_y1 ? fb_y1 : y0;
	int bot = y1 < top ? top : y1 > fb_y1 ? fb_y1 : y1;
	/* above, below, left and right of the box: x, y, w, h */
	int r[4][4] = {
		{ 0, fb_y0, W, top - fb_y0 }, { 0, bot, W, fb_y1 - bot },
		{ 0, top, x0, bot - top }, { x1, top, W - x1, bot - top },
	};

	if (wb_rec) {
		int k[] = { 10, (int)a, x0, y0, x1, y1 };

		wb_rec_rows(0, H, k, sizeof(k));
		return;
	}
	for (unsigned i = 0; i < 64; i++) {
		unsigned e5 = (i & 31) << 3 | (i & 31) >> 2, e6 = i << 2 | i >> 4;

		if (i < 32) {
			lr[i] = (uint16_t)(((((c >> 16) & 255) * a + e5 * na) / 255 >> 3) << 11);
			lb[i] = (uint16_t)(((c & 255) * a + e5 * na) / 255 >> 3);
		}
		lg[i] = (uint16_t)(((((c >> 8) & 255) * a + e6 * na) / 255 >> 2) << 5);
	}
	for (int k = 0; k < 4; k++) {
		int x = r[k][0] < 0 ? 0 : r[k][0], y = r[k][1], w = r[k][2] - (x - r[k][0]), h = r[k][3];

		if (x + w > W)
			w = W - x;
		if (y < 0) {
			h += y;
			y = 0;
		}
		if (y + h > H)
			h = H - y;
		if (w <= 0 || h <= 0 || wb_accel_tint(x, y, w, h, c, a))
			continue;
		for (int yy = y; yy < y + h; yy++)
			for (uint16_t *p = &fb[yy * W + x], *e = p + w; p < e; p++)
				*p = lr[*p >> 11] | lg[(*p >> 5) & 63] | lb[*p & 31];
	}
}
