// SPDX-License-Identifier: MIT
/*
 * What devices' adverts and GATT values say (formats.h). The sources per
 * format are in README.md; where a source is a reverse engineering, not the
 * maker's own, the README says so.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "ble.h"
#include "formats.h"

static unsigned le16(const uint8_t *p) { return (unsigned)(p[0] | p[1] << 8); }
static unsigned be16(const uint8_t *p) { return (unsigned)(p[0] << 8 | p[1]); }
static unsigned long le24(const uint8_t *p) { return (unsigned long)p[0] | (unsigned long)p[1] << 8 | (unsigned long)p[2] << 16; }
static unsigned long le32(const uint8_t *p) { return le24(p) | (unsigned long)p[3] << 24; }
static unsigned long be32(const uint8_t *p) { return (unsigned long)p[0] << 24 | (unsigned long)p[1] << 16 | (unsigned long)p[2] << 8 | p[3]; }

/* v / 10^dec with dec decimals: "-7.70", "1008.83" */
static const char *fx(long long v, int dec, char *b, int size)
{
	long long p = 1, a = v < 0 ? -v : v;

	for (int i = 0; i < dec; i++)
		p *= 10;
	if (dec)
		snprintf(b, size, "%s%lld.%0*lld", v < 0 ? "-" : "", a / p, dec, a % p);
	else
		snprintf(b, size, "%lld", v);
	return b;
}

static void hex(const uint8_t *v, int n, char *b, int size, const char *sep)
{
	int k = 0;

	b[0] = 0;
	for (int i = 0; i < n && k + 4 < size; i++)
		k += snprintf(b + k, size - k, "%s%02X", i ? sep : "", v[i]);
}

static void add(struct fm *m, const char *label, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void add(struct fm *m, const char *label, const char *fmt, ...)
{
	va_list ap;

	if (m->n == FM_FIELDS)
		return;
	snprintf(m->f[m->n].label, sizeof(m->f[m->n].label), "%s", label);
	va_start(ap, fmt);
	vsnprintf(m->f[m->n].value, sizeof(m->f[m->n].value), fmt, ap);
	va_end(ap);
	m->n++;
}

/* a battery level of 0 to 100, 0x7F or above 100 unknown, and whether it charges */
static void level(struct fm *m, const char *label, int pct, int charging)
{
	if (pct > 100)
		add(m, label, "unknown%s", charging ? ", charging" : "");
	else
		add(m, label, "%d %%%s", pct, charging ? ", charging" : "");
}

static int start(struct fm *m, const char *kind, const char *name, int tags)
{
	m->kind = kind;
	snprintf(m->name, sizeof(m->name), "%s", name ? name : "");
	m->tags |= tags;
	return 1;
}

void fm_line(const struct fm *m, char *out, int size)
{
	int k = 0;

	out[0] = 0;
	for (int i = 0; i < m->n && k < size - 8; i++)
		k += snprintf(out + k, size - k, "%s%s %s", i ? " · " : "", m->f[i].label, m->f[i].value);
}

/* ---- BTHome v2 (bthome.io) ------------------------------------------------------------ */

static const struct bth {
	uint8_t id, size, sgn, dec;
	uint16_t mul;
	const char *name, *unit;
} bth[] = {
	{ 0x00, 1, 0, 0, 1, "Packet", "" },		{ 0x01, 1, 0, 0, 1, "Battery", "%" },
	{ 0x02, 2, 1, 2, 1, "Temperature", "°C" },	{ 0x03, 2, 0, 2, 1, "Humidity", "%" },
	{ 0x04, 3, 0, 2, 1, "Pressure", "hPa" },	{ 0x05, 3, 0, 2, 1, "Illuminance", "lx" },
	{ 0x06, 2, 0, 2, 1, "Mass", "kg" },		{ 0x07, 2, 0, 2, 1, "Mass", "lb" },
	{ 0x08, 2, 1, 2, 1, "Dew point", "°C" },	{ 0x09, 1, 0, 0, 1, "Count", "" },
	{ 0x0A, 3, 0, 3, 1, "Energy", "kWh" },		{ 0x0B, 3, 0, 2, 1, "Power", "W" },
	{ 0x0C, 2, 0, 3, 1, "Voltage", "V" },		{ 0x0D, 2, 0, 0, 1, "PM2.5", "ug/m3" },
	{ 0x0E, 2, 0, 0, 1, "PM10", "ug/m3" },		{ 0x12, 2, 0, 0, 1, "CO2", "ppm" },
	{ 0x13, 2, 0, 0, 1, "TVOC", "ug/m3" },		{ 0x14, 2, 0, 2, 1, "Moisture", "%" },
	{ 0x2E, 1, 0, 0, 1, "Humidity", "%" },		{ 0x2F, 1, 0, 0, 1, "Moisture", "%" },
	{ 0x3D, 2, 0, 0, 1, "Count", "" },		{ 0x3E, 4, 0, 0, 1, "Count", "" },
	{ 0x3F, 2, 1, 1, 1, "Rotation", "°" },		{ 0x40, 2, 0, 0, 1, "Distance", "mm" },
	{ 0x41, 2, 0, 1, 1, "Distance", "m" },		{ 0x42, 3, 0, 3, 1, "Duration", "s" },
	{ 0x43, 2, 0, 3, 1, "Current", "A" },		{ 0x44, 2, 0, 2, 1, "Speed", "m/s" },
	{ 0x45, 2, 1, 1, 1, "Temperature", "°C" },	{ 0x46, 1, 0, 1, 1, "UV index", "" },
	{ 0x47, 2, 0, 1, 1, "Volume", "L" },		{ 0x48, 2, 0, 0, 1, "Volume", "mL" },
	{ 0x49, 2, 0, 3, 1, "Volume flow", "m3/h" },	{ 0x4A, 2, 0, 1, 1, "Voltage", "V" },
	{ 0x4B, 3, 0, 3, 1, "Gas", "m3" },		{ 0x4C, 4, 0, 3, 1, "Gas", "m3" },
	{ 0x4D, 4, 0, 3, 1, "Energy", "kWh" },		{ 0x4E, 4, 0, 3, 1, "Volume", "L" },
	{ 0x4F, 4, 0, 3, 1, "Water", "L" },		{ 0x50, 4, 0, 0, 1, "Timestamp", "" },
	{ 0x51, 2, 0, 3, 1, "Acceleration", "m/s2" },	{ 0x52, 2, 0, 3, 1, "Gyroscope", "°/s" },
	{ 0x55, 4, 0, 3, 1, "Volume storage", "L" },	{ 0x56, 2, 0, 0, 1, "Conductivity", "uS/cm" },
	{ 0x57, 1, 1, 0, 1, "Temperature", "°C" },	{ 0x58, 1, 1, 2, 35, "Temperature", "°C" },
	{ 0x59, 1, 1, 0, 1, "Count", "" },		{ 0x5A, 2, 1, 0, 1, "Count", "" },
	{ 0x5B, 4, 1, 0, 1, "Count", "" },		{ 0x5C, 4, 1, 2, 1, "Power", "W" },
	{ 0x5D, 2, 1, 3, 1, "Current", "A" },		{ 0x5E, 2, 0, 2, 1, "Direction", "°" },
	{ 0x5F, 2, 0, 1, 1, "Precipitation", "mm" },	{ 0x60, 1, 0, 0, 1, "Channel", "" },
	{ 0x61, 2, 0, 0, 1, "Rotational speed", "rpm" },{ 0x62, 4, 1, 6, 1, "Speed", "m/s" },
	{ 0x63, 4, 1, 6, 1, "Acceleration", "m/s2" },	{ 0x64, 1, 0, 0, 1, "Light level", "" },
	{ 0x65, 1, 0, 0, 1, "Settings revision", "" },	{ 0x66, 2, 0, 2, 1, "Frequency", "Hz" },
	{ 0x67, 1, 0, 0, 1, "Progress", "%" },		{ 0xF0, 2, 0, 0, 1, "Device type", "" },
};

/* binary sensors 0x0F to 0x2D: the name, and the words for 0 and 1 */
static const char *const bth_bin[][3] = {
	{ "Generic", "off", "on" },	{ "Power", "off", "on" },	{ "Opening", "closed", "open" },
	{ 0 }, { 0 }, { 0 },
	{ "Battery", "normal", "low" },	{ "Charging", "no", "yes" },	{ "Carbon monoxide", "clear", "detected" },
	{ "Cold", "normal", "cold" },	{ "Connectivity", "disconnected", "connected" },
	{ "Door", "closed", "open" },	{ "Garage door", "closed", "open" },	{ "Gas", "clear", "detected" },
	{ "Heat", "normal", "hot" },	{ "Light", "dark", "light" },	{ "Lock", "locked", "unlocked" },
	{ "Moisture", "dry", "wet" },	{ "Motion", "clear", "detected" },	{ "Moving", "still", "moving" },
	{ "Occupancy", "clear", "detected" },	{ "Plug", "unplugged", "plugged in" },
	{ "Presence", "away", "home" },	{ "Problem", "OK", "problem" },	{ "Running", "no", "running" },
	{ "Safety", "unsafe", "safe" },	{ "Smoke", "clear", "detected" },	{ "Sound", "clear", "detected" },
	{ "Tamper", "off", "on" },	{ "Vibration", "clear", "detected" },	{ "Window", "closed", "open" },
};

static void bthome(const uint8_t *v, int n, struct fm *m)
{
	static const char *const press[] = { "none", "press", "double press", "triple press", "long press",
					     "long double press", "long triple press" };
	static const char *const cmd[] = { "off", "on", "toggle", "step up", "step down" };
	int at = 1;
	char b[32];

	if (n < 1)
		return;
	start(m, "BTHome", "BTHome sensor", TAG_SENSOR);
	if ((v[0] >> 5) != 2) {
		add(m, "Version", "%d: BLEak reads version 2", v[0] >> 5);
		return;
	}
	if (v[0] & 1) {
		add(m, "Data", "encrypted (AES-CCM; it needs the device's key)");
		return;
	}
	if (v[0] & 4)
		add(m, "Sends", "on events (a button)");
	while (at < n) {
		int id = v[at++], sz = 0;
		const struct bth *t = 0;

		for (int i = 0; i < (int)(sizeof(bth) / sizeof(bth[0])); i++)
			if (bth[i].id == id)
				t = &bth[i];
		if (id >= 0x0F && id <= 0x2D && bth_bin[id - 0x0F][0]) {
			if (at >= n)
				return;
			add(m, bth_bin[id - 0x0F][0], "%s", bth_bin[id - 0x0F][1 + !!v[at]]);
			at++;
			continue;
		}
		switch (id) {
		case 0x3A:		/* button event */
			if (at >= n)
				return;
			add(m, "Button", "%s", v[at] < 7 ? press[v[at]] : v[at] == 0x80 ? "hold" : v[at] == 0x81 ?
			    "released after hold" : "?");
			at++;
			continue;
		case 0x3B:		/* command: length (low 5 bits of the arguments), opcode, arguments */
			if (at + 2 > n || at + 2 + (v[at] & 0x1F) > n)
				return;
			sz = v[at] & 0x1F;
			if (sz && (v[at + 1] == 3 || v[at + 1] == 4))
				add(m, "Command", "%s %d", cmd[v[at + 1]], v[at + 2]);
			else
				add(m, "Command", "%s", v[at + 1] < 5 ? cmd[v[at + 1]] : "?");
			at += 2 + sz;
			continue;
		case 0x3C:		/* dimmer: event, steps */
			if (at + 2 > n)
				return;
			add(m, "Dimmer", "%s%s%d steps", v[at] == 1 ? "left " : v[at] == 2 ? "right " : "",
			    v[at] ? "" : "none ", v[at + 1]);
			at += 2;
			continue;
		case 0x53:		/* text, raw: a length, then that many bytes */
		case 0x54:
			if (at >= n || at + 1 + v[at] > n)
				return;
			if (id == 0x53)
				add(m, "Text", "\"%.*s\"", v[at], (const char *)v + at + 1);
			else {
				hex(v + at + 1, v[at], b, sizeof(b), " ");
				add(m, "Raw", "%s", b);
			}
			at += 1 + v[at];
			continue;
		case 0xF1:		/* firmware, highest part last */
		case 0xF2:
			sz = id == 0xF1 ? 4 : 3;
			if (at + sz > n)
				return;
			if (sz == 4)
				add(m, "Firmware", "%d.%d.%d.%d", v[at + 3], v[at + 2], v[at + 1], v[at]);
			else
				add(m, "Firmware", "%d.%d.%d", v[at + 2], v[at + 1], v[at]);
			at += sz;
			continue;
		}
		if (!t || at + t->size > n)
			return;		/* an unknown object: its size is unknown, so nothing after it either */
		{
			long long x = 0;

			for (int i = t->size - 1; i >= 0; i--)
				x = x << 8 | v[at + i];
			if (t->sgn && (x & 1LL << (8 * t->size - 1)))
				x -= 1LL << (8 * t->size);
			if (id == 0x64)
				add(m, t->name, "%s", x == 0 ? "dark" : x == 1 ? "twilight" : x == 2 ? "bright" : "?");
			else if (id == 0x50)
				add(m, t->name, "%lld s since 1970", x);
			else if (id != 0x00)
				add(m, t->name, "%s%s%s", fx(x * t->mul, t->dec, b, sizeof(b)), t->unit[0] ? " " : "", t->unit);
		}
		at += t->size;
	}
}

/* ---- Ruuvi data format 5 (docs.ruuvi.com) ------------------------------------------------ */

static void ruuvi(const uint8_t *v, int n, struct fm *m)
{
	char b[3][24];
	int t, a[3];
	unsigned pw;

	if (n < 24 || v[0] != 5)
		return;
	start(m, "Ruuvi", "Ruuvi tag", TAG_SENSOR);
	if ((t = (int16_t)be16(v + 1)) != -32768)	/* 0.005 °C */
		add(m, "Temperature", "%s °C", fx(t * 5 / 10, 2, b[0], 24));
	if (be16(v + 3) != 0xFFFF)			/* 0.0025 % */
		add(m, "Humidity", "%s %%", fx((long long)be16(v + 3) * 25 / 100, 2, b[0], 24));
	if (be16(v + 5) != 0xFFFF)			/* Pa - 50000 */
		add(m, "Pressure", "%s hPa", fx(be16(v + 5) + 50000, 2, b[0], 24));
	for (int i = 0; i < 3; i++)
		a[i] = (int16_t)be16(v + 7 + 2 * i);
	if (a[0] != -32768)
		add(m, "Acceleration", "%s %s %s g", fx(a[0], 3, b[0], 24), fx(a[1], 3, b[1], 24), fx(a[2], 3, b[2], 24));
	pw = be16(v + 13);
	if (pw >> 5 != 2047)
		add(m, "Battery", "%s V", fx((pw >> 5) + 1600, 3, b[0], 24));
	if ((pw & 31) != 31)
		add(m, "TX power", "%d dBm", (int)(pw & 31) * 2 - 40);
	if (v[15] != 255)
		add(m, "Movements", "%d", v[15]);
	if (be16(v + 16) != 0xFFFF)
		add(m, "Sequence", "%u", be16(v + 16));
}

/* ---- Xiaomi thermometers with pvvx's or atc1441's firmware (service data 0x181A) ------------- */

static void atc(const uint8_t *v, int n, struct fm *m)
{
	char b[24];

	if (n == 15) {			/* pvvx: little-endian */
		start(m, "Thermometer (pvvx)", "Xiaomi thermometer", TAG_SENSOR);
		add(m, "Temperature", "%s °C", fx((int16_t)le16(v + 6), 2, b, sizeof(b)));
		add(m, "Humidity", "%s %%", fx(le16(v + 8), 2, b, sizeof(b)));
		add(m, "Battery", "%d %% · %s V", v[12], fx(le16(v + 10), 3, b, sizeof(b)));
		add(m, "Count", "%d", v[13]);
	} else if (n == 13) {		/* atc1441: big-endian */
		start(m, "Thermometer (ATC)", "Xiaomi thermometer", TAG_SENSOR);
		add(m, "Temperature", "%s °C", fx((int16_t)be16(v + 6), 1, b, sizeof(b)));
		add(m, "Humidity", "%d %%", v[8]);
		add(m, "Battery", "%d %% · %s V", v[9], fx(be16(v + 10), 3, b, sizeof(b)));
		add(m, "Count", "%d", v[12]);
	}
}

/* ---- Xiaomi MiBeacon (service data 0xFE95, after xiaomi-ble and ble_monitor) -------------------- */

static const struct { uint16_t id; const char *name; } mi_products[] = {
	{ 0x01AA, "LYWSDCGQ" }, { 0x055B, "LYWSD03MMC" }, { 0x0347, "CGG1" }, { 0x0B48, "CGG1" },
	{ 0x066F, "CGDK2" }, { 0x4F59, "CGDK3" }, { 0x0576, "CGD1" }, { 0x0C3C, "CGC1" }, { 0x045B, "LYWSD02" },
	{ 0x16E4, "LYWSD02MMC" }, { 0x2542, "LYWSD02MMC" }, { 0x2832, "MJWSD05MMC" }, { 0x4C47, "MJWSD05MMC" },
	{ 0x55B5, "MJWSD06MMC" }, { 0x5BEA, "MJWSD06MMC" }, { 0x0387, "MHO-C401" }, { 0x06D3, "MHO-C303" },
	{ 0x1203, "XMWSDJ04MMC" }, { 0x0098, "Flower care HHCCJCY01" }, { 0x015D, "Flower pot HHCCPOT002" },
	{ 0x03BC, "GCLS002" }, { 0x02DF, "JQJCY01YM" }, { 0x098B, "Door sensor MCCGQ02HL" },
	{ 0x0A8D, "Motion sensor RTCGQ02LM" }, { 0x07F6, "Night light MJYD02YL" }, { 0x0863, "Water leak SJWS01LM" },
	{ 0x00DB, "Thermometer MMC-T201-1" },
};

static void mibeacon(const uint8_t *v, int n, struct fm *m)
{
	unsigned fc, pid;
	int at = 5;
	const char *prod = 0;
	char b[24];

	if (n < 5)
		return;
	fc = le16(v);
	pid = le16(v + 2);
	for (int i = 0; i < (int)(sizeof(mi_products) / sizeof(mi_products[0])); i++)
		if (mi_products[i].id == pid)
			prod = mi_products[i].name;
	start(m, "Xiaomi MiBeacon", 0, TAG_SENSOR);
	snprintf(m->name, sizeof(m->name), "Xiaomi %s", prod ? prod : "device");
	add(m, "Product", "0x%04X%s%s", pid, prod ? " " : "", prod ? prod : "");
	if (fc & 0x10)			/* its address */
		at += 6;
	if (fc & 0x20 && at < n)	/* capability, and the I/O capability after it */
		at += 1 + !!(v[at] & 0x20);
	if (fc & 0x08) {
		add(m, "Data", "encrypted (it needs the device's bind key)");
		return;
	}
	while (fc & 0x40 && at + 3 <= n && at + 3 + v[at + 2] <= n) {
		unsigned id = le16(v + at);
		const uint8_t *d = v + at + 3;
		int len = v[at + 2];

		if (id == 0x1004 && len == 2)
			add(m, "Temperature", "%s °C", fx((int16_t)le16(d), 1, b, sizeof(b)));
		else if (id == 0x1006 && len == 2)
			add(m, "Humidity", "%s %%", fx(le16(d), 1, b, sizeof(b)));
		else if (id == 0x100D && len == 4) {
			add(m, "Temperature", "%s °C", fx((int16_t)le16(d), 1, b, sizeof(b)));
			add(m, "Humidity", "%s %%", fx(le16(d + 2), 1, b, sizeof(b)));
		} else if (id == 0x100A && len == 1)
			add(m, "Battery", "%d %%", d[0]);
		else if (id == 0x1007 && len == 3)
			add(m, "Illuminance", "%lu lx", le24(d));
		else if (id == 0x1008 && len == 1)
			add(m, "Moisture", "%d %%", d[0]);
		else if (id == 0x1009 && len == 2)
			add(m, "Conductivity", "%u uS/cm", le16(d));
		else {
			char lab[24];

			hex(d, len, b, sizeof(b), " ");
			snprintf(lab, sizeof(lab), "Object 0x%04X", id);
			add(m, lab, "%s", b);
		}
		at += 3 + len;
	}
}

/* ---- SwitchBot (service data 0xFD3D, before 0x0D00; SwitchBot's BLE API) ------------------------ */

static void switchbot(const uint8_t *v, int n, struct fm *m)
{
	int t, deg;
	char b[24];

	if (n < 1)
		return;
	t = v[0] & 0x7F;
	switch (t) {
	case 'T': case 't': case 'i': case 'I': case 0x34: case 0x14: case 0x35: case 0x15:
		start(m, "SwitchBot", t == 'i' || t == 'I' ? "SwitchBot Meter Plus" : t == 'T' || t == 't' ?
		      "SwitchBot Meter" : t == 0x35 || t == 0x15 ? "SwitchBot Meter Pro CO2" : "SwitchBot Meter Pro",
		      TAG_SENSOR);
		if (n >= 6) {		/* tenths, sign and degrees, humidity */
			deg = (v[4] & 0x7F) * 10 + (v[3] & 0x0F);
			add(m, "Temperature", "%s °C", fx(v[4] & 0x80 ? deg : -deg, 1, b, sizeof(b)));
			add(m, "Humidity", "%d %%", v[5] & 0x7F);
		}
		break;
	case 'w': case 'W':
		start(m, "SwitchBot", "SwitchBot Outdoor Meter", TAG_SENSOR);
		break;
	case 'd': case 'D':
		start(m, "SwitchBot", "SwitchBot Contact Sensor", TAG_SENSOR);
		if (n >= 9) {
			add(m, "Door", "%s", (v[3] >> 1 & 3) == 0 ? "closed" : (v[3] >> 1 & 3) == 1 ? "open" :
			    "open too long");
			add(m, "Motion", "%s", v[1] & 0x40 ? "detected" : "clear");
			add(m, "Light", "%s", v[3] & 1 ? "light" : "dark");
			add(m, "Button", "pressed %d times", v[8] & 0x0F);
		}
		break;
	case 's': case 'S':
		start(m, "SwitchBot", "SwitchBot Motion Sensor", TAG_SENSOR);
		if (n >= 6) {
			add(m, "Motion", "%s", v[1] & 0x40 ? "detected" : "clear");
			add(m, "Last motion", "%lu s ago", (unsigned long)be16(v + 3) | (unsigned long)(v[5] >> 7) << 16);
			add(m, "Light", "%s", (v[5] & 3) == 1 ? "dark" : (v[5] & 3) == 2 ? "bright" : "?");
		}
		break;
	case 'H':
		start(m, "SwitchBot", "SwitchBot Bot", 0);
		if (n >= 2)
			add(m, "Mode", "%s", v[1] & 0x80 ? (v[1] & 0x40 ? "switch, off" : "switch, on") : "press");
		break;
	case 'g': case 'G': case 'j': case 'J': case 0x3F: case 0x1F:
		start(m, "SwitchBot", "SwitchBot Plug Mini", 0);
		break;
	case 'c': case 'C':
		start(m, "SwitchBot", "SwitchBot Curtain", 0);
		break;
	case 'o': case 'O':
		start(m, "SwitchBot", "SwitchBot Lock", 0);
		break;
	case 'v': case 'V':
		start(m, "SwitchBot", "SwitchBot Hub 2", 0);
		break;
	default:
		start(m, "SwitchBot", "SwitchBot device", 0);
		add(m, "Type", "0x%02X", t);
		return;
	}
	if (n >= 3)
		add(m, "Battery", "%d %%", v[2] & 0x7F);
}

/* ---- Govee thermometers (manufacturer data, after govee-ble) -------------------------------- */

/* 24 bits: sign, then temperature * 10000 + humidity * 10; then battery and an error bit */
static void govee_packed(const uint8_t *p, struct fm *m)
{
	unsigned long x = (unsigned long)p[0] << 16 | p[1] << 8 | p[2];
	long t = (long)((x & 0x7FFFFF) / 1000);
	char b[24];

	if (x & 0x800000)
		t = -t;
	if (p[3] & 0x80 || t < -400 || t > 1000)
		add(m, "Reading", "an error");
	else {
		add(m, "Temperature", "%s °C", fx(t, 1, b, sizeof(b)));
		add(m, "Humidity", "%s %%", fx((x & 0x7FFFFF) % 1000, 1, b, sizeof(b)));
	}
	add(m, "Battery", "%d %%", p[3] & 0x7F);
}

static void govee_le(const uint8_t *p, struct fm *m)	/* temperature, humidity (0.01), battery */
{
	char b[24];

	add(m, "Temperature", "%s °C", fx((int16_t)le16(p), 2, b, sizeof(b)));
	add(m, "Humidity", "%s %%", fx(le16(p + 2), 2, b, sizeof(b)));
	add(m, "Battery", "%d %%", p[4]);
}

static int govee(int company, const char *name, const uint8_t *v, int n, struct fm *m)
{
	int named = name && (strstr(name, "Govee") || strstr(name, "GV") || strstr(name, "H5"));

	if (company == 0xEC88 && n == 6) {
		start(m, "Govee", "Govee H5072/H5075", TAG_SENSOR);
		govee_packed(v + 1, m);
	} else if (company == 0xEC88 && (n == 7 || n == 9)) {
		start(m, "Govee", n == 7 ? "Govee H5074" : "Govee H5051/H5071", TAG_SENSOR);
		govee_le(v + 1, m);
	} else if (company == 0x8801 && n == 9 && (!name || !name[0] || strstr(name, "5179"))) {
		start(m, "Govee", "Govee H5179", TAG_SENSOR);
		govee_le(v + 4, m);
	} else if (company == 0x0001 && named && (n == 6 || n == 8)) {
		start(m, "Govee", "Govee thermometer", TAG_SENSOR);
		govee_packed(v + 2, m);
	} else if (company == 0x0001 && named && n == 9) {
		start(m, "Govee", "Govee H5178", TAG_SENSOR);
		add(m, "Sensor", "%s", v[2] ? "remote" : "main");
		govee_packed(v + 3, m);
	} else {
		return 0;
	}
	return 1;
}

/* ---- Apple Continuity (after furiousMAC's reverse engineering) ------------------------------- */

static const struct { uint16_t id; const char *name; } apple_models[] = {
	{ 0x0220, "AirPods" }, { 0x0F20, "AirPods 2" }, { 0x1320, "AirPods 3" }, { 0x0E20, "AirPods Pro" },
	{ 0x1420, "AirPods Pro 2" }, { 0x0A20, "AirPods Max" }, { 0x0320, "Powerbeats3" }, { 0x0520, "BeatsX" },
	{ 0x0620, "Beats Solo3" }, { 0x0920, "Beats Studio3" }, { 0x0B20, "Powerbeats Pro" },
	{ 0x0C20, "Beats Solo Pro" }, { 0x1020, "Beats Flex" }, { 0x1120, "Beats Studio Buds" },
	{ 0x1220, "Beats Fit Pro" }, { 0x1620, "Beats Studio Buds+" }, { 0x1720, "Beats Studio Pro" },
};

static const char *pp_status(int s)
{
	switch (s) {
	case 0x0B: case 0x2B: return "both in ear";
	case 0x01: return "both out of the case";
	case 0x21: return "both out of the ears";
	case 0x02: return "right in ear, left in the case";
	case 0x22: return "left in ear, right in the case";
	case 0x55: case 0x75: return "both in the case";
	case 0x03: return "right in ear, left out";
	case 0x23: return "left in ear, right out";
	case 0x33: case 0x53: return "left in ear, right in the case";
	case 0x13: case 0x73: return "right in ear, left in the case";
	case 0x11: case 0x71: return "right out, left in the case";
	case 0x31: case 0x51: return "left out, right in the case";
	}
	return 0;
}

static const char *const ni_activity[16] = {
	"unknown", "reporting off", 0, "idle or locked", 0, "playing audio, screen off", 0, "screen on",
	0, "screen on, video", "watch on wrist, unlocked", "in use", 0, "driving (CarPlay)", "on a call", 0,
};

static const char *const na_actions[] = {
	0, "Apple TV setup", 0, 0, "mobile backup", "Watch setup", "Apple TV pairing", "Internet relay",
	"Wi-Fi password", "iOS setup", "repair", "speaker setup", "Apple Pay", "whole-home audio setup",
	"developer tools pairing", "answered call", "ended call", "DD ping", "DD pong", "remote autofill",
	"companion link", "remote management", "remote autofill pong", "remote display",
};

static void apple(const uint8_t *v, int n, struct fm *m)
{
	int at = 0;
	char b[24];

	start(m, "Apple", 0, 0);
	while (at + 2 <= n && at + 2 + v[at + 1] <= n) {
		int t = v[at], len = v[at + 1];
		const uint8_t *d = v + at + 2;

		switch (t) {
		case 0x07:		/* Proximity Pairing: AirPods and Beats */
			if (len >= 9 && d[0] == 0x01) {
				int model = d[1] << 8 | d[2];
				const char *nm = 0;

				for (int i = 0; i < (int)(sizeof(apple_models) / sizeof(apple_models[0])); i++)
					if (apple_models[i].id == model)
						nm = apple_models[i].name;
				snprintf(m->name, sizeof(m->name), "%s", nm ? nm : "Apple headphones");
				add(m, "Model", "%s (0x%04X)", nm ? nm : "?", model);
				if (pp_status(d[3]))
					add(m, "Where", "%s", pp_status(d[3]));
				level(m, "Left", (d[4] & 15) * 10, d[5] & 0x10);	/* in tens, above 10 unknown */
				level(m, "Right", (d[4] >> 4) * 10, d[5] & 0x20);
				level(m, "Case", (d[5] & 15) * 10, d[5] & 0x40);
				add(m, "Lid opened", "%d times", d[6]);
			} else {
				add(m, "Proximity Pairing", "%d bytes", len);
			}
			break;
		case 0x10:		/* Nearby Info */
			if (len >= 2) {
				const char *a = ni_activity[d[0] & 15];

				add(m, "Nearby Info", "%s", a ? a : "?");
				add(m, "Wi-Fi", "%s", d[1] & 0x04 ? "on" : "off");
				if (d[0] & 0x40)
					add(m, "AirDrop", "receiving");
			}
			break;
		case 0x12:		/* Find My: near its owner (2 bytes) or apart from it (25) */
			if (len >= 1) {
				static const char *const bat[] = { "full", "medium", "low", "critically low" };

				add(m, "Find My", "%s", len >= 25 ? "away from its owner" : "near its owner");
				if (d[0] & 0x04)
					add(m, "Battery", "%s", bat[d[0] >> 6]);
			}
			break;
		case 0x0F:		/* Nearby Action */
			if (len >= 2)
				add(m, "Nearby Action", "%s", d[1] < (int)(sizeof(na_actions) / sizeof(na_actions[0])) &&
				    na_actions[d[1]] ? na_actions[d[1]] : "?");
			break;
		case 0x0C:
			add(m, "Handoff", "%s", len >= 1 && d[0] == 0x08 ? "clipboard has data" : "encrypted");
			break;
		case 0x09:		/* AirPlay target: flags, seed, IPv4 */
			if (len >= 6)
				add(m, "AirPlay target", "%d.%d.%d.%d", d[2], d[3], d[4], d[5]);
			break;
		case 0x05:
			add(m, "AirDrop", "looking for contacts");
			break;
		case 0x02:
			break;		/* iBeacon: the line says it */
		default:
			snprintf(b, sizeof(b), "Type 0x%02X", t);
			add(m, b, "%d bytes", len);
		}
		at += 2 + len;
	}
}

/* ---- Microsoft (manufacturer data 0x0006): Swift Pair and the Connected Devices Platform ------- */

static void microsoft(const uint8_t *v, int n, struct fm *m)
{
	static const char *const types[] = { 0, "Xbox One", 0, 0, 0, 0, "iPhone", "iPad", "Android", "Windows desktop",
					     0, "Windows phone", "Linux", "Windows IoT", "Surface Hub", "Windows laptop",
					     "Windows tablet" };
	int at;

	if (n < 2)
		return;
	if (v[0] == 0x03) {		/* Swift Pair: scenario, RSSI byte, then the name */
		start(m, "Swift Pair", 0, 0);
		at = v[1] == 0x00 ? 3 : v[1] == 0x02 ? 6 : v[1] == 0x01 ? 12 : n;
		add(m, "Pairs over", "%s", v[1] == 0x00 ? "LE" : v[1] == 0x02 ? "LE and BR/EDR" : v[1] == 0x01 ?
		    "BR/EDR" : "?");
		if (at < n) {
			add(m, "Name", "\"%.*s\"", n - at, (const char *)v + at);
			snprintf(m->name, sizeof(m->name), "%.*s", n - at, (const char *)v + at);
		}
	} else if (v[0] == 0x01) {	/* the Connected Devices Platform's beacon */
		int t = v[1] & 0x1F;

		start(m, "Microsoft CDP", 0, 0);
		add(m, "Device", "%s", t < (int)(sizeof(types) / sizeof(types[0])) && types[t] ? types[t] : "?");
		if (t < (int)(sizeof(types) / sizeof(types[0])) && types[t])
			snprintf(m->name, sizeof(m->name), "%s", types[t]);
	}
}

/* ---- Google Fast Pair (service data 0xFE2C) --------------------------------------------- */

static void fastpair(const uint8_t *v, int n, struct fm *m)
{
	static const char *const who[] = { "Left", "Right", "Case" };
	char b[24];
	int at = 1;

	start(m, "Fast Pair", 0, 0);
	if (n == 3) {
		add(m, "Pairing mode", "model ID %02X%02X%02X", v[0], v[1], v[2]);
		return;
	}
	if (n < 1)
		return;
	while (at < n) {
		int len = v[at] >> 4, t = v[at] & 15;

		at++;
		if (at + len > n)
			break;
		if ((t == 3 || t == 4) && len <= 3)
			for (int i = 0; i < len; i++)
				level(m, who[i], v[at + i] & 0x7F, v[at + i] & 0x80);
		else if (t == 0 || t == 2) {
			hex(v + at, len, b, sizeof(b), "");
			add(m, "Paired", "account key filter %s", b);
		} else if (t == 7 && len == 3)
			add(m, "Model ID", "%02X%02X%02X", v[at], v[at + 1], v[at + 2]);
		at += len;
	}
}

/* ---- beacons -------------------------------------------------------------------------------- */

static const char *uptime(unsigned long tenths, char *b, int size)
{
	unsigned long s = tenths / 10;

	if (s >= 86400)
		snprintf(b, size, "%lu d %lu h", s / 86400, s % 86400 / 3600);
	else if (s >= 3600)
		snprintf(b, size, "%lu h %lu min", s / 3600, s % 3600 / 60);
	else
		snprintf(b, size, "%lu.%lu s", s, tenths % 10);
	return b;
}

static void eddystone(const uint8_t *v, int n, struct fm *m)
{
	char b[40];

	if (n < 1)
		return;
	switch (v[0]) {
	case 0x00:			/* UID: TX power at 0 m, namespace, instance */
		if (n < 18)
			return;
		start(m, "Eddystone", "Eddystone UID", TAG_BEACON);
		hex(v + 2, 10, b, sizeof(b), "");
		add(m, "Namespace", "%s", b);
		hex(v + 12, 6, b, sizeof(b), "");
		add(m, "Instance", "%s", b);
		add(m, "TX at 0 m", "%d dBm", (int8_t)v[1]);
		break;
	case 0x20:			/* TLM */
		if (n < 14)
			return;
		start(m, "Eddystone", "Eddystone TLM", TAG_BEACON);
		if (v[1]) {
			add(m, "Telemetry", "encrypted");
			break;
		}
		if (be16(v + 2))
			add(m, "Battery", "%s V", fx(be16(v + 2), 3, b, sizeof(b)));
		if (be16(v + 4) != 0x8000)
			add(m, "Temperature", "%s °C", fx((long long)(int16_t)be16(v + 4) * 100 / 256, 2, b, sizeof(b)));
		add(m, "Adverts", "%lu since boot", be32(v + 6));
		add(m, "Up", "%s", uptime(be32(v + 10), b, sizeof(b)));
		break;
	case 0x30:			/* EID */
		if (n < 10)
			return;
		start(m, "Eddystone", "Eddystone EID", TAG_BEACON);
		hex(v + 2, 8, b, sizeof(b), "");
		add(m, "Ephemeral ID", "%s", b);
		add(m, "TX at 0 m", "%d dBm", (int8_t)v[1]);
		break;
	case 0x40:			/* Google's Find My Device network */
	case 0x41:
		start(m, "Find My Device", "Find My Device tracker", TAG_TRACKER);
		add(m, "Tracker", "%s", v[0] == 0x41 ? "in unwanted-tracking mode" : "on Google's network");
		break;
	}
}

static void altbeacon(const uint8_t *v, int n, struct fm *m)
{
	char b[48];

	start(m, "AltBeacon", "AltBeacon", TAG_BEACON);
	hex(v + 2, 16, b, sizeof(b), "");
	add(m, "ID", "%.8s-%.4s-%.4s-%.4s-%s", b, b + 8, b + 12, b + 16, b + 20);
	add(m, "Major, minor", "%u, %u", be16(v + 18), be16(v + 20));
	add(m, "RSSI at 1 m", "%d dBm", (int8_t)v[22]);
	(void)n;
}

/* ---- Matter, LE Audio, Samsung, trackers ------------------------------------------------------ */

static void matter(const uint8_t *v, int n, struct fm *m)
{
	if (n < 8 || v[0] != 0x00)
		return;
	start(m, "Matter", "Matter device", 0);
	add(m, "Commissionable", "discriminator %u", le16(v + 1) & 0xFFF);
	add(m, "Vendor, product", "0x%04X, 0x%04X", le16(v + 3), le16(v + 5));
	if (v[7] & 2)
		add(m, "Announcement", "extended");
}

static void pba(const uint8_t *v, int n, struct fm *m)
{
	int at = 2;

	if (n < 2 || 2 + v[1] > n)
		return;
	start(m, "Auracast", 0, 0);
	add(m, "Public broadcast", "%s%s%s", v[0] & 1 ? "encrypted" : "open", v[0] & 2 ? " · standard quality" : "",
	    v[0] & 4 ? " · high quality" : "");
	while (at + 1 < 2 + v[1] && at + 1 + v[at] <= 2 + v[1] && v[at]) {
		int len = v[at] - 1, t = v[at + 1];

		if (t == 0x03)
			add(m, "Programme", "\"%.*s\"", len, (const char *)v + at + 2);
		else if (t == 0x04 && len == 3)
			add(m, "Language", "%.3s", (const char *)v + at + 2);
		at += 1 + v[at];
	}
}

/* the Basic Audio Announcement's BASE (service data 0x1851, in a broadcast's periodic advertising): how its
 * audio is coded, after the SIG's BAP and the Assigned Numbers' Generic Audio LTVs */
static const char *allocation(unsigned long a, char *b, int size)
{
	static const char *const pos[] = { "front left", "front right", "front centre", "low frequency", "back left",
					   "back right" };
	int k = 0;

	b[0] = 0;
	if (!a) {
		snprintf(b, size, "mono, for both ears");
		return b;
	}
	for (int i = 0; i < 6; i++)
		if (a & 1UL << i)
			k += snprintf(b + k, size - k, "%s%s", k ? " + " : "", pos[i]);
	if (a & ~0x3FUL)
		snprintf(b + k, size - k, "%s0x%08lX", k ? " + " : "", a & ~0x3FUL);
	return b;
}

static void codec_ltv(const uint8_t *v, int n, const char *pre, struct fm *m)
{
	static const char *const khz[] = { "?", "8", "11.025", "16", "22.05", "24", "32", "44.1", "48", "88.2", "96",
					   "176.4", "192", "384" };
	char l[24], b[64];
	int ms10 = 0;

	for (int at = 0; at < n && v[at] && at + 1 + v[at] <= n; at += 1 + v[at]) {
		const uint8_t *p = v + at + 2;
		int len = v[at] - 1;

		switch (v[at + 1]) {
		case 0x01:
			if (len == 1)
				snprintf(l, sizeof(l), "%sSampling", pre), add(m, l, "%s kHz", p[0] < 14 ? khz[p[0]] : "?");
			break;
		case 0x02:
			if (len == 1)
				ms10 = p[0] ? 100 : 75, snprintf(l, sizeof(l), "%sFrame", pre),
				add(m, l, "%s ms", p[0] ? "10" : "7.5");
			break;
		case 0x03:
			if (len == 4)
				snprintf(l, sizeof(l), "%sChannels", pre), add(m, l, "%s", allocation(le32(p), b, sizeof(b)));
			break;
		case 0x04:
			if (len == 2) {
				snprintf(l, sizeof(l), "%sOctets per frame", pre);
				if (ms10)
					add(m, l, "%u · %u kbit/s", le16(p), le16(p) * 80 / ms10);
				else
					add(m, l, "%u", le16(p));
			}
			break;
		}
	}
}

static void base(const uint8_t *v, int n, struct fm *m)
{
	static const char *const ctx[] = { "unspecified", "conversation", "media", "game", "instructional", "voice assistant",
					   "live", "sound effects", "notifications", "ringtone", "alerts", "emergency alarm" };
	char b[64], pre[16], l[24];
	int at = 4, subs;

	if (n < 4)
		return;
	start(m, "Audio stream", 0, 0);
	if (le24(v) % 1000)
		add(m, "Presentation delay", "%s ms", fx((long long)le24(v), 3, b, sizeof(b)));
	else
		add(m, "Presentation delay", "%lu ms", le24(v) / 1000);
	subs = v[3];
	for (int s = 0; s < subs && at + 7 <= n; s++) {
		int bis = v[at], cl = v[at + 6], ml;

		pre[0] = 0;
		if (subs > 1)
			snprintf(pre, sizeof(pre), "Group %d ", s + 1);
		snprintf(l, sizeof(l), "%sCodec", pre);
		if (v[at + 1] == 0x06)
			add(m, l, "LC3 · %d BIS%s", bis, bis == 1 ? "" : "es");
		else if (v[at + 1] == 0xFF)
			add(m, l, "vendor 0x%04X, codec 0x%04X · %d BIS", le16(v + at + 2), le16(v + at + 4), bis);
		else
			add(m, l, "0x%02X · %d BIS", v[at + 1], bis);
		at += 7;
		if (at + cl > n)
			return;
		codec_ltv(v + at, cl, pre, m);
		at += cl;
		if (at >= n)
			return;
		ml = v[at++];
		if (at + ml > n)
			return;
		for (int k = at; k < at + ml && v[k] && k + 1 + v[k] <= at + ml; k += 1 + v[k]) {
			const uint8_t *p = v + k + 2;
			int len = v[k] - 1, o = 0;

			if ((v[k + 1] == 0x01 || v[k + 1] == 0x02) && len == 2) {
				b[0] = 0;
				for (int c = 0; c < 12; c++)
					if (le16(p) & 1u << c)
						o += snprintf(b + o, sizeof(b) - o, "%s%s", o ? ", " : "", ctx[c]);
				snprintf(l, sizeof(l), "%s%s", pre, v[k + 1] == 0x02 ? "Content" : "Preferred");
				add(m, l, "%s", b[0] ? b : "none");
			} else if (v[k + 1] == 0x03) {
				snprintf(l, sizeof(l), "%sProgramme", pre);
				add(m, l, "\"%.*s\"", len, (const char *)p);
			} else if (v[k + 1] == 0x04 && len == 3) {
				snprintf(l, sizeof(l), "%sLanguage", pre);
				add(m, l, "%.3s", (const char *)p);
			}
		}
		at += ml;
		for (int i = 0; i < bis && at + 2 <= n; i++) {
			int idx = v[at], bl = v[at + 1];
			unsigned long a = 0;
			int has = 0;

			if (at + 2 + bl > n)
				return;
			for (int k = at + 2; k < at + 2 + bl && v[k] && k + 1 + v[k] <= at + 2 + bl; k += 1 + v[k])
				if (v[k + 1] == 0x03 && v[k] == 5)
					a = le32(v + k + 2), has = 1;
			snprintf(l, sizeof(l), "BIS %d", idx);
			add(m, l, "%s", has ? allocation(a, b, sizeof(b)) : "as its group");
			at += 2 + bl;
		}
	}
}

static void smarttag(const uint8_t *v, int n, struct fm *m)
{
	static const char *const state[] = { "?", "lost a little while", "lost", "lost over a day", "paired",
					     "connected to a phone", "connected to two phones", "?" };
	static const char *const bat[] = { "very low", "low", "medium", "full" };

	start(m, "SmartTag", "Samsung SmartTag", TAG_TRACKER);
	if (n < 13)
		return;
	add(m, "State", "%s", state[v[0] & 7]);
	add(m, "Battery", "%s", bat[v[12] & 3]);
}

/* ---- one AD structure ------------------------------------------------------------------------ */

int fm_ad(const uint8_t *addr, const char *name, int type, const uint8_t *v, int n, struct fm *m)
{
	unsigned u;

	(void)addr;
	memset(m, 0, sizeof(*m));
	if (type == 0x16 && n >= 2) {		/* service data */
		u = le16(v);
		switch (u) {
		case 0xFCD2: bthome(v + 2, n - 2, m); break;
		case 0x181A: atc(v + 2, n - 2, m); break;
		case 0xFE95: mibeacon(v + 2, n - 2, m); break;
		case 0xFD3D: case 0x0D00: switchbot(v + 2, n - 2, m); break;
		case 0xFE2C: fastpair(v + 2, n - 2, m); break;
		case 0xFEAA: eddystone(v + 2, n - 2, m); break;
		case 0xFFF6: matter(v + 2, n - 2, m); break;
		case 0x1852:
			if (n >= 5) {
				start(m, "Auracast", 0, 0);
				add(m, "Broadcast ID", "0x%06lX", le24(v + 2));
			}
			break;
		case 0x1856: pba(v + 2, n - 2, m); break;
		case 0x1851: base(v + 2, n - 2, m); break;
		case 0xFD5A: smarttag(v + 2, n - 2, m); break;
		case 0xFD59: start(m, "SmartTag", "Samsung SmartTag", TAG_TRACKER); add(m, "State", "not registered"); break;
		case 0xFEED: case 0xFEEC: case 0xFD84: start(m, "Tile", "Tile", TAG_TRACKER); add(m, "Tracker", "Tile"); break;
		case 0xFE33: case 0xFE65: start(m, "Chipolo", "Chipolo", TAG_TRACKER); add(m, "Tracker", "Chipolo"); break;
		case 0xFA25: start(m, "Pebblebee", "Pebblebee", TAG_TRACKER); add(m, "Tracker", "Pebblebee"); break;
		}
	} else if (type == 0xFF && n >= 2) {	/* manufacturer data */
		u = le16(v);
		if (u == 0x0499)
			ruuvi(v + 2, n - 2, m);
		else if (u == 0x004C)
			apple(v + 2, n - 2, m);
		else if (u == 0x0006)
			microsoft(v + 2, n - 2, m);
		else if (n == 26 && v[2] == 0xBE && v[3] == 0xAC)
			altbeacon(v + 2, n - 2, m);
		else
			govee((int)u, name, v + 2, n - 2, m);
	} else if (type == 0x07 || type == 0x06) {	/* 128-bit service UUIDs */
		static const uint8_t okin[16] = { 0x0b, 0x95, 0x65, 0x8d, 0x3a, 0x3b, 0xab, 0xb1, 0x64, 0x88, 0xf9, 0x52,
						  0x23, 0x15, 0x74, 0x62 };

		for (int i = 0; i + 16 <= n; i += 16)
			if (!memcmp(v + i, okin, 16)) {
				start(m, "OKIN", "OKIN bed motor", 0);
				add(m, "Device", "adjustable bed motor (OKIN, Okimat)");
			}
	}
	if (!m->kind)
		m->n = 0;
	return m->kind ? (m->n ? m->n : 1) : 0;
}

/* ---- the Bluetooth SIG's characteristics ----------------------------------------------------- */

/* IEEE 11073: mantissa * 10^exponent; the special values first */
static const char *ieee(long mant, int exp, char *out, int size)
{
	char b[32];

	if (exp >= 0) {
		long long x = mant;

		for (int i = 0; i < exp; i++)
			x *= 10;
		snprintf(out, size, "%lld", x);
	} else {
		snprintf(out, size, "%s", fx(mant, -exp, b, sizeof(b)));
	}
	return out;
}

const char *fm_float(const uint8_t *p, char *out, int size)
{
	unsigned long r = le32(p);
	long mant = (long)(r & 0xFFFFFF);

	switch (r & 0xFFFFFF) {
	case 0x7FFFFF: return strcpy(out, "NaN");
	case 0x800000: return strcpy(out, "NRes");
	case 0x7FFFFE: return strcpy(out, "+INF");
	case 0x800002: return strcpy(out, "-INF");
	case 0x800001: return strcpy(out, "reserved");
	}
	if (mant & 0x800000)
		mant -= 0x1000000;
	return ieee(mant, (int8_t)(r >> 24), out, size);
}

const char *fm_sfloat(const uint8_t *p, char *out, int size)
{
	unsigned r = le16(p);
	long mant = (long)(r & 0xFFF);
	int exp = (int)(r >> 12);

	switch (r & 0xFFF) {
	case 0x7FF: return strcpy(out, "NaN");
	case 0x800: return strcpy(out, "NRes");
	case 0x7FE: return strcpy(out, "+INF");
	case 0x802: return strcpy(out, "-INF");
	case 0x801: return strcpy(out, "reserved");
	}
	if (mant & 0x800)
		mant -= 0x1000;
	if (exp & 8)
		exp -= 16;
	return ieee(mant, exp, out, size);
}

static const char *datetime(const uint8_t *p, char *out, int size)
{
	snprintf(out, size, "%04u-%02u-%02u %02u:%02u:%02u", le16(p), p[2], p[3], p[4], p[5], p[6]);
	return out;
}

const char *fm_char(int u, const uint8_t *v, int n, char *out, int size)
{
	static const char *const where[] = { "other", "chest", "wrist", "finger", "hand", "ear lobe", "foot" };
	static const char *const ttype[] = { 0, "armpit", "body", "ear", "finger", "gastrointestinal tract", "mouth",
					     "rectum", "toe", "eardrum" };
	static const char *const days[] = { "", "Monday ", "Tuesday ", "Wednesday ", "Thursday ", "Friday ",
					    "Saturday ", "Sunday " };
	char b[3][32];
	int k = 0, at;

	out[0] = 0;
	switch (u) {
	case 0x2A37:			/* Heart Rate Measurement */
		if (n < 2 || n < 2 + (v[0] & 1))
			return 0;
		k = snprintf(out, size, "%u bpm", v[0] & 1 ? le16(v + 1) : v[1]);
		at = 2 + (v[0] & 1);
		if ((v[0] & 6) == 4)
			k += snprintf(out + k, size - k, " · no skin contact");
		if (v[0] & 8 && at + 2 <= n) {
			k += snprintf(out + k, size - k, " · %u kJ", le16(v + at));
			at += 2;
		}
		if (v[0] & 16 && at + 2 <= n)	/* the newest RR interval, in 1/1024 s */
			snprintf(out + k, size - k, " · RR %u ms", (le16(v + n - 2) * 1000 + 512) / 1024);
		return out;
	case 0x2A38:
		if (n != 1)
			return 0;
		snprintf(out, size, "%s", v[0] < 7 ? where[v[0]] : "?");
		return out;
	case 0x2A6E:			/* Temperature: 0.01 °C */
		if (n != 2)
			return 0;
		if (le16(v) == 0x8000)
			return strcpy(out, "unknown");
		snprintf(out, size, "%s °C", fx((int16_t)le16(v), 2, b[0], 32));
		return out;
	case 0x2A6F:			/* Humidity: 0.01 % */
		if (n != 2)
			return 0;
		if (le16(v) == 0xFFFF)
			return strcpy(out, "unknown");
		snprintf(out, size, "%s %%", fx(le16(v), 2, b[0], 32));
		return out;
	case 0x2A6D:			/* Pressure: 0.1 Pa */
		if (n != 4)
			return 0;
		snprintf(out, size, "%s hPa", fx((long long)le32(v), 3, b[0], 32));
		return out;
	case 0x2A1C:			/* Temperature Measurement */
		if (n < 5)
			return 0;
		k = snprintf(out, size, "%s %s", fm_float(v + 1, b[0], 32), v[0] & 1 ? "°F" : "°C");
		at = 5 + (v[0] & 2 ? 7 : 0);
		if (v[0] & 4 && at < n && v[at] < 10 && ttype[v[at]])
			snprintf(out + k, size - k, " · %s", ttype[v[at]]);
		return out;
	case 0x2A50:			/* PnP ID: source, vendor, product, version 0xJJMN */
		if (n != 7)
			return 0;
		snprintf(out, size, "%s 0x%04X · product 0x%04X · version %u.%u.%u", v[0] == 1 ? "Bluetooth company" :
			 v[0] == 2 ? "USB vendor" : "vendor", le16(v + 1), le16(v + 3), v[6], v[5] >> 4, v[5] & 15);
		return out;
	case 0x2A5B:			/* CSC Measurement */
		if (n < 1)
			return 0;
		at = 1;
		if (v[0] & 1 && at + 6 <= n) {
			k += snprintf(out + k, size - k, "wheel %lu revs at %s s", le32(v + at),
				      fx(le16(v + at + 4) * 1000LL / 1024, 3, b[0], 32));
			at += 6;
		}
		if (v[0] & 2 && at + 4 <= n)
			snprintf(out + k, size - k, "%scrank %u revs at %s s", k ? " · " : "", le16(v + at),
				 fx(le16(v + at + 2) * 1000LL / 1024, 3, b[0], 32));
		return out;
	case 0x2A53:			/* RSC Measurement: speed 1/256 m/s, cadence */
		if (n < 4)
			return 0;
		k = snprintf(out, size, "%s km/h · %d steps/min · %s", fx(le16(v + 1) * 36LL / 256, 1, b[0], 32), v[3],
			     v[0] & 4 ? "running" : "walking");
		at = 4;
		if (v[0] & 1 && at + 2 <= n) {
			k += snprintf(out + k, size - k, " · stride %s m", fx(le16(v + at), 2, b[1], 32));
			at += 2;
		}
		if (v[0] & 2 && at + 4 <= n)
			snprintf(out + k, size - k, " · %s m", fx((long long)le32(v + at), 1, b[2], 32));
		return out;
	case 0x2A63:			/* Cycling Power Measurement */
		if (n < 4)
			return 0;
		snprintf(out, size, "%d W", (int16_t)le16(v + 2));
		return out;
	case 0x2A9D:			/* Weight Measurement */
		if (n < 3)
			return 0;
		if (le16(v + 1) == 0xFFFF)
			return strcpy(out, "measurement failed");
		k = snprintf(out, size, "%s %s", v[0] & 1 ? fx(le16(v + 1), 2, b[0], 32) :
			     fx(le16(v + 1) * 5LL, 3, b[0], 32), v[0] & 1 ? "lb" : "kg");
		at = 3 + (v[0] & 2 ? 7 : 0) + (v[0] & 4 ? 1 : 0);
		if (v[0] & 8 && at + 4 <= n)
			snprintf(out + k, size - k, " · BMI %s · %s %s", fx(le16(v + at), 1, b[1], 32),
				 v[0] & 1 ? fx(le16(v + at + 2), 1, b[2], 32) : fx(le16(v + at + 2), 3, b[2], 32),
				 v[0] & 1 ? "in" : "m");
		return out;
	case 0x2A35:			/* Blood Pressure Measurement: three SFLOATs */
		if (n < 7)
			return 0;
		k = snprintf(out, size, "%s/%s %s", fm_sfloat(v + 1, b[0], 32), fm_sfloat(v + 3, b[1], 32),
			     v[0] & 1 ? "kPa" : "mmHg");
		at = 7 + (v[0] & 2 ? 7 : 0);
		if (v[0] & 4 && at + 2 <= n)
			snprintf(out + k, size - k, " · pulse %s", fm_sfloat(v + at, b[2], 32));
		return out;
	case 0x2A08:			/* Date Time */
		if (n != 7)
			return 0;
		return datetime(v, out, size);
	case 0x2A2B:			/* Current Time: Date Time, day of the week, 1/256 s, why it changed */
		if (n < 9)
			return 0;
		snprintf(out, size, "%s%s", v[7] < 8 ? days[v[7]] : "", datetime(v, b[0], 32));
		return out;
	case 0x2A0F:			/* Local Time Information */
		if (n != 2)
			return 0;
		if ((int8_t)v[0] == -128)
			k = snprintf(out, size, "time zone unknown");
		else {
			int q = (int8_t)v[0], a = q < 0 ? -q : q;	/* quarter hours */

			k = snprintf(out, size, "UTC%c%d:%02d", q < 0 ? '-' : '+', a / 4, a % 4 * 15);
		}
		snprintf(out + k, size - k, " · %s", v[1] == 0 ? "standard time" : v[1] == 2 ? "DST +0:30" : v[1] == 4 ?
			 "DST +1:00" : v[1] == 8 ? "DST +2:00" : "DST unknown");
		return out;
	case 0x2A07:
		if (n != 1)
			return 0;
		snprintf(out, size, "%d dBm", (int8_t)v[0]);
		return out;
	case 0x2A04:			/* Peripheral Preferred Connection Parameters */
		if (n != 8)
			return 0;
		snprintf(out, size, "%s–%s ms · latency %u · timeout %u ms", fx(le16(v) * 125LL, 2, b[0], 32),
			 fx(le16(v + 2) * 125LL, 2, b[1], 32), le16(v + 4), le16(v + 6) * 10);
		return out;
	case 0x2AA6:
		if (n != 1)
			return 0;
		snprintf(out, size, "%s", v[0] == 1 ? "resolves private addresses" : "does not resolve");
		return out;
	case 0x2A05:
		if (n != 4)
			return 0;
		snprintf(out, size, "handles 0x%04X–0x%04X", le16(v), le16(v + 2));
		return out;
	case 0x2B29:			/* Client Supported Features */
		if (n < 1)
			return 0;
		snprintf(out, size, "%s%s%s%s", v[0] & 1 ? "robust caching " : "", v[0] & 2 ? "EATT " : "",
			 v[0] & 4 ? "multiple notifications" : "", v[0] & 7 ? "" : "none");
		return out;
	case 0x2B3A:
		if (n < 1)
			return 0;
		snprintf(out, size, "%s", v[0] & 1 ? "EATT" : "none");
		return out;
	case 0x2A4A:			/* HID Information */
		if (n != 4)
			return 0;
		snprintf(out, size, "HID %x.%02x · country %d%s%s", v[1], v[0], v[2], v[3] & 1 ? " · remote wake" : "",
			 v[3] & 2 ? " · normally connectable" : "");
		return out;
	case 0x2A4E:
		if (n != 1)
			return 0;
		snprintf(out, size, "%s", v[0] == 0 ? "boot protocol" : v[0] == 1 ? "report protocol" : "?");
		return out;
	}
	return 0;
}
