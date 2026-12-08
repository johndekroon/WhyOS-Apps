/* SPDX-License-Identifier: MIT */
/*
 * What devices' adverts and GATT values say, for the formats BLEak knows
 * (formats.c): sensors (BTHome, Ruuvi, Xiaomi, SwitchBot, Govee), phones and
 * accessories (Apple, Google Fast Pair, Microsoft, Samsung), beacons
 * (Eddystone, AltBeacon), Matter, LE Audio broadcasts, trackers, and the
 * Bluetooth SIG's characteristics. Each follows its specification where
 * there is one, else a well-known decoder (README.md names them).
 */
#pragma once

#include <stdint.h>

#define FM_FIELDS	16

struct fm_field {
	char label[24];
	char value[64];
};

struct fm {
	const char *kind;	/* "BTHome", "Ruuvi", "Apple"…: the heading */
	char name[32];		/* a name for a device without one ("Ruuvi tag", "AirPods Pro"), or empty */
	int tags;		/* TAG_* it earns */
	int n;
	struct fm_field f[FM_FIELDS];
};

/* What one AD structure says (type, v its bytes after the type), from the device at addr (as in the
 * report; 0 not known) named name (0 none: some Govee models are known only by their name).
 * The number of fields, 0 when BLEak does not know the format. */
int fm_ad(const uint8_t *addr, const char *name, int type, const uint8_t *v, int n, struct fm *m);
/* the fields in a line: "24.30 °C · 53.49 % · battery 100 %" */
void fm_line(const struct fm *m, char *out, int size);

/* A Bluetooth SIG characteristic's value (uuid16) in words; 0 when BLEak does not know it */
const char *fm_char(int uuid16, const uint8_t *v, int n, char *out, int size);

/* IEEE 11073 FLOAT (32 bits) and SFLOAT (16 bits), least significant byte first, in words */
const char *fm_float(const uint8_t *p, char *out, int size);
const char *fm_sfloat(const uint8_t *p, char *out, int size);
