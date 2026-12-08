// SPDX-License-Identifier: MIT
/*
 * What an advert says (ble.h): addresses, the AD structures decoded, the
 * tags and notes BLEak derives from them, and the devices seen. The rules
 * for trackers, beacons and sensors follow public descriptions of those
 * adverts; they are a guide, not proof.
 */
#include <stdio.h>
#include <string.h>

#include "ble.h"
#include "enocean.h"
#include "formats.h"

struct dev ble_devs[BLE_MAX_DEV];
int ble_n_devs;
int ble_forgot;
struct payload ble_payloads[BLE_PAYLOADS];
int ble_n_payloads;
struct dev *ble_watching_payloads;

/* ---- addresses and small things ------------------------------------------------- */

const char *ble_addr_str(const uint8_t *a, char *buf)
{
	snprintf(buf, 18, "%02X:%02X:%02X:%02X:%02X:%02X", a[5], a[4], a[3], a[2], a[1], a[0]);
	return buf;
}

static int hexval(int c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
	       c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

int ble_parse_addr(const char *s, uint8_t *a)
{
	for (int i = 5; i >= 0; i--) {
		int h = hexval(s[0]), l = h < 0 ? -1 : hexval(s[1]);

		if (h < 0 || l < 0 || (i && s[2] != ':'))
			return 0;
		a[i] = (uint8_t)(h << 4 | l);
		s += i ? 3 : 2;
	}
	return !*s;
}

int ble_addr_kind(int raw_type, const uint8_t *a)
{
	if (!(raw_type & 1))		/* 0 public, 2 a public identity the controller resolved */
		return AT_PUBLIC;
	switch (a[5] >> 6) {
	case 3:
		return AT_STATIC;
	case 1:
		return AT_RPA;
	case 0:
		return AT_NRPA;
	}
	return AT_RANDOM;
}

const char *ble_kind_name(int kind)
{
	static const char *const n[] = { "Public", "Static", "RPA", "NRPA", "Random" };

	return kind >= 0 && kind <= AT_RANDOM ? n[kind] : "?";
}

int ble_bars(int rssi)
{
	return rssi >= -55 ? 4 : rssi >= -67 ? 3 : rssi >= -80 ? 2 : 1;
}

const char *ble_seen(uint32_t ago, char *buf)
{
	if (ago < 1000)
		return strcpy(buf, "now");
	if (ago < 60000)
		sprintf(buf, "%us", (unsigned)(ago / 1000));
	else if (ago < 3600000)
		sprintf(buf, "%um", (unsigned)(ago / 60000));
	else
		sprintf(buf, "%uh", (unsigned)(ago / 3600000));
	return buf;
}

uint32_t ble_interval(const struct dev *d)
{
	uint16_t g[BLE_GAPS];
	int n = d->n_gaps;

	if (n < 2)
		return 0;
	memcpy(g, d->gaps, sizeof(g));
	for (int i = 1; i < n; i++)		/* 32 at most: insertion sort */
		for (int j = i; j > 0 && g[j - 1] > g[j]; j--) {
			uint16_t t = g[j];

			g[j] = g[j - 1];
			g[j - 1] = t;
		}
	return n & 1 ? g[n / 2] : (g[n / 2 - 1] + g[n / 2]) / 2;
}

/* ---- AD structures ---------------------------------------------------------------- */

int ble_ad_next(const uint8_t *data, int len, int *at, int *type, const uint8_t **v, int *vlen)
{
	while (*at < len) {
		int l = data[*at];

		if (!l) {			/* padding: the rest is zeros */
			*at = len;
			return 0;
		}
		if (*at + 1 + l > len && !(*at + l == len && l == 0x1E && data[*at + 1] == 0xFF &&
					     data[*at + 2] == 0xDA && data[*at + 3] == 0x03))
			return 0;	/* past the end; but EnOcean's pushbuttons before DC-06 count one byte
					 * too many in their commissioning telegram (PTM 215B manual, 4.6.3) */
		*type = data[*at + 1];
		*v = data + *at + 2;
		*vlen = *at + 1 + l > len ? l - 2 : l - 1;
		*at += 1 + l;
		return 1;
	}
	return 0;
}

const char *ble_ad_name(int type)
{
	switch (type) {
	case 0x01: return "Flags";
	case 0x02: return "16-bit service UUIDs, incomplete";
	case 0x03: return "16-bit service UUIDs, complete";
	case 0x04: return "32-bit service UUIDs, incomplete";
	case 0x05: return "32-bit service UUIDs, complete";
	case 0x06: return "128-bit service UUIDs, incomplete";
	case 0x07: return "128-bit service UUIDs, complete";
	case 0x08: return "Shortened local name";
	case 0x09: return "Complete local name";
	case 0x0A: return "TX power level";
	case 0x0D: return "Class of device";
	case 0x10: return "Device ID";
	case 0x12: return "Peripheral connection interval";
	case 0x14: return "16-bit service solicitation";
	case 0x15: return "128-bit service solicitation";
	case 0x16: return "Service data · 16-bit";
	case 0x17: return "Public target address";
	case 0x18: return "Random target address";
	case 0x19: return "Appearance";
	case 0x1A: return "Advertising interval";
	case 0x1B: return "LE Bluetooth device address";
	case 0x1C: return "LE role";
	case 0x20: return "Service data · 32-bit";
	case 0x21: return "Service data · 128-bit";
	case 0x24: return "URI";
	case 0x27: return "LE supported features";
	case 0x2A: return "Mesh message";
	case 0x2B: return "Mesh beacon";
	case 0x2C: return "BIGInfo";
	case 0x2D: return "Broadcast_Code";
	case 0x2E: return "Resolvable set identifier";
	case 0x30: return "Broadcast name";
	case 0x31: return "Encrypted advertising data";
	case 0xFF: return "Manufacturer data";
	}
	return "Unknown type";
}

static int hexs(const uint8_t *v, int n, char *out, int size)
{
	int k = 0;

	for (int i = 0; i < n && k + 4 < size; i++)
		k += snprintf(out + k, size - k, i ? " %02X" : "%02X", v[i]);
	if (k + 4 >= size && size > 4)
		strcpy(out + size - 4, "…");
	return k;
}

static uint16_t le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

/* "https://" and the like, as Eddystone-URL encodes them */
static void eddystone_url(const uint8_t *v, int n, char *out, int size)
{
	static const char *const scheme[] = { "http://www.", "https://www.", "http://", "https://" };
	static const char *const ext[] = { ".com/", ".org/", ".edu/", ".net/", ".info/", ".biz/", ".gov/",
					   ".com", ".org", ".edu", ".net", ".info", ".biz", ".gov" };
	int k;

	if (n < 1 || v[0] > 3) {
		snprintf(out, size, "?");
		return;
	}
	k = snprintf(out, size, "%s", scheme[v[0]]);
	for (int i = 1; i < n && k < size - 8; i++)
		k += v[i] < 14 ? snprintf(out + k, size - k, "%s", ext[v[i]]) :
		     snprintf(out + k, size - k, "%c", v[i] >= 0x20 && v[i] < 0x7f ? v[i] : '?');
}

const uint8_t *ble_ad_addr;
const char *ble_ad_devname;

/* " · " and what formats.c reads in it; 0 when it reads nothing */
static int fm_part(int type, const uint8_t *v, int n, char *out, int size)
{
	struct fm m;
	int k;

	if (!fm_ad(ble_ad_addr, ble_ad_devname, type, v, n, &m) || !m.n)
		return 0;
	k = snprintf(out, size, " · ");
	fm_line(&m, out + k, size - k);
	return 1;
}

void ble_ad_decode(int type, const uint8_t *v, int n, char *out, int size)
{
	int k = 0;
	const char *nm;

	out[0] = 0;
	switch (type) {
	case 0x01:
		if (n < 1)
			break;
		k = snprintf(out, size, "0x%02X", v[0]);
		if (v[0] & 1)
			k += snprintf(out + k, size - k, " · LE Limited Discoverable");
		if (v[0] & 2)
			k += snprintf(out + k, size - k, " · LE General Discoverable");
		if (v[0] & 4)
			snprintf(out + k, size - k, " · no BR/EDR");
		return;
	case 0x02:
	case 0x03:
	case 0x14:
		for (int i = 0; i + 1 < n && k < size - 8; i += 2) {
			nm = ids_uuid16(le16(v + i));
			k += snprintf(out + k, size - k, "%s0x%04X%s%s", i ? ", " : "", le16(v + i), nm ? " " : "",
				      nm ? nm : "");
		}
		return;
	case 0x06:
	case 0x07:
	case 0x15:
		for (int i = 0; i + 15 < n && k < size - 40; i += 16) {
			char u[40];

			k += snprintf(out + k, size - k, "%s%s", i ? ", " : "", ble_uuid_str(v + i, 16, u));
		}
		return;
	case 0x08:
	case 0x09:
	case 0x30:
		snprintf(out, size, "\"%.*s\"", n, (const char *)v);
		return;
	case 0x0A:
		if (n >= 1)
			snprintf(out, size, "%d dBm", (int8_t)v[0]);
		return;
	case 0x19:
		if (n >= 2)
			snprintf(out, size, "0x%04X", le16(v));
		return;
	case 0x16:
		if (n < 2)
			break;
		nm = ids_uuid16(le16(v));
		k = snprintf(out, size, "0x%04X%s%s", le16(v), nm ? " " : "", nm ? nm : "");
		if (le16(v) == 0xFEAA && n >= 3 && v[2] == 0x10) {
			char url[64];

			eddystone_url(v + 3 + 1, n - 4, url, sizeof(url));	/* after the TX power */
			snprintf(out + k, size - k, " · URL %s", url);
		} else if (fm_part(type, v, n, out + k, size - k)) {
		} else if (n > 2) {
			k += snprintf(out + k, size - k, " · ");
			hexs(v + 2, n - 2, out + k, size - k);
		}
		return;
	case 0xFF:
		if (n < 2)
			break;
		nm = ids_company(le16(v));
		k = snprintf(out, size, "0x%04X %s", le16(v), nm ? nm : "unknown company");
		if (le16(v) == 0x004C && n >= 4 && v[2] == 0x02 && v[3] == 0x15 && n >= 25) {
			char u[40];

			uint8_t be[16];

			for (int i = 0; i < 16; i++)	/* iBeacon's UUID is big-endian */
				be[i] = v[19 - i];
			snprintf(out + k, size - k, " · iBeacon %s major %u minor %u", ble_uuid_str(be, 16, u),
				 v[20] << 8 | v[21], v[22] << 8 | v[23]);
			return;
		}
		if (le16(v) == 0x03DA) {
			struct eno e;

			if (eno_parse(ble_ad_addr, v, n, &e) > ENO_OTHER) {
				k += snprintf(out + k, size - k, " · ");
				eno_describe(&e, 0, out + k, size - k);
				return;
			}
		}
		if (fm_part(type, v, n, out + k, size - k))
			return;
		if (n > 2) {
			k += snprintf(out + k, size - k, " · ");
			hexs(v + 2, n - 2, out + k, size - k);
		}
		return;
	}
	hexs(v, n, out, size);
}

/* a 16-bit UUID in a list of them or as service data */
static int has16(const uint8_t *data, int len, uint16_t want, const uint8_t **sd, int *sdn)
{
	int at = 0, type, n;
	const uint8_t *v;

	while (ble_ad_next(data, len, &at, &type, &v, &n)) {
		if ((type == 0x02 || type == 0x03) && n >= 2 && !sd)	/* service data wanted: only that */
			for (int i = 0; i + 1 < n; i += 2)
				if (le16(v + i) == want)
					return 1;
		if (type == 0x16 && n >= 2 && le16(v) == want) {
			if (sd) {
				*sd = v + 2;
				*sdn = n - 2;
			}
			return 1;
		}
	}
	return 0;
}

/* tags and notes from one payload */
static void classify(struct dev *d, const uint8_t *data, int len)
{
	int at = 0, type, n, sdn = 0;
	const uint8_t *v, *sd = 0;

	while (ble_ad_next(data, len, &at, &type, &v, &n)) {
		if (type == 0xFF && n >= 2) {
			uint16_t c = le16(v);

			if (c == 0x004C && n >= 3) {
				switch (v[2]) {
				case 0x02:
					if (n >= 4 && v[3] == 0x15) {
						d->tags |= TAG_BEACON;
						d->notes |= NOTE_IBEACON;
					}
					break;
				case 0x12:
					d->tags |= TAG_TRACKER;
					d->notes |= NOTE_FINDMY;
					break;
				case 0x05: case 0x09: case 0x0C: case 0x0D: case 0x0E: case 0x0F: case 0x10:
					d->tags |= TAG_PHONE;
					break;
				}
			} else if (c == 0x0006 && n >= 3) {
				if (v[2] == 0x03)
					d->notes |= NOTE_SWIFTPAIR;
				d->tags |= TAG_PHONE;	/* Swift Pair or the Connected Devices Platform */
			}
			if (n >= 4 && v[2] == 0xBE && v[3] == 0xAC)
				d->tags |= TAG_BEACON;	/* AltBeacon */
			if (c == 0x03DA) {
				struct eno e;
				int k = eno_parse(d->addr, v, n, &e);

				if (k > ENO_OTHER)
					d->notes |= NOTE_ENOCEAN;
				if (k == ENO_SENSOR || k == ENO_SENSOR_LEARN)
					d->tags |= TAG_SENSOR;
			}
		}
	}
	if (has16(data, len, 0xFEED, 0, 0) || has16(data, len, 0xFEEC, 0, 0) || has16(data, len, 0xFD5A, 0, 0))
		d->tags |= TAG_TRACKER;
	if (has16(data, len, 0xFEAA, &sd, &sdn) && sdn >= 1) {
		if (sd[0] == 0x40 || sd[0] == 0x41)
			d->tags |= TAG_TRACKER;
		else if (sd[0] == 0x00 || sd[0] == 0x10 || sd[0] == 0x20 || sd[0] == 0x30) {
			d->tags |= TAG_BEACON;
			d->notes |= NOTE_EDDYSTONE;
		}
	}
	at = 0;
	while (ble_ad_next(data, len, &at, &type, &v, &n)) {
		struct fm m;

		if (fm_ad(d->addr, d->name, type, v, n, &m))
			d->tags |= (uint8_t)m.tags;
	}
	if (has16(data, len, 0xFCD2, 0, 0)) {
		d->tags |= TAG_SENSOR;
		d->notes |= NOTE_BTHOME;
	}
	if (has16(data, len, 0xFE95, 0, 0))
		d->tags |= TAG_SENSOR;
	if (has16(data, len, 0xFE2C, 0, 0))
		d->notes |= NOTE_FASTPAIR;
	if (has16(data, len, 0x1852, 0, 0))
		d->notes |= NOTE_AURACAST;
	if (has16(data, len, 0xFFF6, 0, 0))
		d->notes |= NOTE_MATTER;
}

static void take_fields(struct dev *d, const uint8_t *data, int len)
{
	int at = 0, type, n;
	const uint8_t *v;

	while (ble_ad_next(data, len, &at, &type, &v, &n)) {
		if ((type == 0x09 || (type == 0x08 && (!d->name[0] || d->name_short)) || type == 0x30) && n > 0) {
			int k = n < (int)sizeof(d->name) - 1 ? n : (int)sizeof(d->name) - 1;

			if (type == 0x30 && d->name[0] && !d->name_short)
				continue;	/* a broadcast name after the device's own */
			memcpy(d->name, v, (size_t)k);
			d->name[k] = 0;
			for (int i = 0; i < k; i++)
				if ((unsigned char)d->name[i] < 0x20)
					d->name[i] = ' ';
			d->name_short = type == 0x08;
		} else if (type == 0xFF && n >= 2) {
			d->has_company = 1;
			d->company = le16(v);
		} else if (type == 0x0A && n >= 1) {
			d->has_tx = 1;
			d->tx = (int8_t)v[0];
		} else if (type == 0x19 && n >= 2) {
			d->has_appearance = 1;
			d->appearance = le16(v);
		}
	}
	if ((!strncmp(d->name, "GV", 2) || !strncmp(d->name, "Govee", 5)))
		d->tags |= TAG_SENSOR;
}

static void keep_payload(struct dev *d, int rsp, const uint8_t *data, int len, uint32_t now)
{
	struct payload *p;

	if (d != ble_watching_payloads)
		return;
	for (int i = 0; i < ble_n_payloads && i < BLE_PAYLOADS; i++) {
		p = &ble_payloads[i];
		if (p->rsp == rsp && p->len == len && !memcmp(p->data, data, (size_t)len))
			return;
	}
	p = &ble_payloads[ble_n_payloads++ % BLE_PAYLOADS];
	p->ms = now;
	p->rsp = (uint8_t)rsp;
	p->len = (uint8_t)len;
	memcpy(p->data, data, (size_t)len);
}

void ble_take_adv(struct dev *d, int evtype, const uint8_t *data, int len, int rssi, uint32_t now)
{
	int rsp = evtype == SCAN_RSP;
	uint32_t sec = now / 1000;

	if (len > (rsp ? BLE_RSP_MAX : BLE_ADV_MAX))
		len = rsp ? BLE_RSP_MAX : BLE_ADV_MAX;
	if (rsp) {
		if (d->rsp_len != len || memcmp(d->rsp, data, (size_t)len)) {
			d->changed_ms = now;
			d->changes++;
		}
		memcpy(d->rsp, data, (size_t)len);
		d->rsp_len = (uint8_t)len;
		d->rsp_ms = now;
		d->rssi_rsp = (int8_t)rssi;
	} else {
		if (d->adv_ms && now > d->adv_ms) {
			uint32_t g = now - d->adv_ms;

			d->gaps[d->gap_at] = (uint16_t)(g > 65535 ? 65535 : g);
			d->gap_at = (d->gap_at + 1) % BLE_GAPS;
			if (d->n_gaps < BLE_GAPS)
				d->n_gaps++;
		}
		if (d->n_adv && (d->adv_len != len || memcmp(d->adv, data, (size_t)len))) {
			d->changed_ms = now;
			d->changes++;
		}
		memcpy(d->adv, data, (size_t)len);
		d->adv_len = (uint8_t)len;
		d->adv_ms = now;
		d->adv_type = (uint8_t)evtype;
		d->rssi_adv = (int8_t)rssi;
		if (evtype == ADV_IND || evtype == ADV_DIRECT_IND)
			d->tags |= TAG_CONN;
	}
	if (!d->n_adv && !d->changed_ms)
		d->changed_ms = now;
	keep_payload(d, rsp, data, len, now);
	take_fields(d, data, len);
	classify(d, data, len);
	if (rssi != 127) {
		d->rssi = (int8_t)rssi;
		if (!d->n_adv || rssi > d->rssi_max)
			d->rssi_max = (int8_t)rssi;
		/* smoothed by time, not by advert: a device that sends often weighs no more */
		if (!d->rssi16_ms) {
			d->rssi16 = (int16_t)(rssi * 16);
		} else {
			int32_t dt = (int32_t)(now - d->rssi16_ms);

			d->rssi16 = (int16_t)(d->rssi16 + (rssi * 16 - d->rssi16) * dt / (BLE_SMOOTH_MS + dt));
		}
		d->rssi16_ms = now ? now : 1;
		/* the strongest each second */
		if (!d->n_adv || sec > d->hist_sec + BLE_HIST - 1) {
			memset(d->hist, -128, sizeof(d->hist));
		} else {
			for (uint32_t s = d->hist_sec + 1; s <= sec; s++)
				d->hist[s % BLE_HIST] = -128;
		}
		if (!d->n_adv || sec >= d->hist_sec) {
			if (rssi > d->hist[sec % BLE_HIST])
				d->hist[sec % BLE_HIST] = (int8_t)rssi;
			d->hist_sec = sec;
		}
	}
	d->n_adv++;
	d->last_ms = now;
}

const char *ble_show_name(const struct dev *d, char *buf, int size, int *derived)
{
	char co[40];
	int at = 0, type, n;
	const uint8_t *v;

	*derived = 0;
	if (d->name[0]) {
		snprintf(buf, size, "%s%s", d->name, d->name_short ? "…" : "");
		return buf;
	}
	if (d->known < 0 && d->bond >= 0) {	/* a paired device at a new address: its name, for sure */
		const struct bond *b = &ble_bonds[(int)d->bond];
		int k = ble_known_of(b->addr, b->raw_type);

		if (k < 0 && b->has_id)
			k = ble_known_of(b->id_addr, b->id_type);
		if (k >= 0) {
			snprintf(buf, size, "%s", ble_known[k].name[0] ? ble_known[k].name : ble_known[k].model);
			return buf;
		}
	}
	if (d->known >= 0) {
		const struct known *k = &ble_known[(int)d->known];

		*derived = k->guess;	/* from an earlier address: shown as a guess, with a ? */
		snprintf(buf, size, "%s%s", k->name[0] ? k->name : k->model, k->guess ? "?" : "");
		return buf;
	}
	*derived = 1;
	for (int rsp = 0; rsp < 2; rsp++) {	/* a name from what formats.c reads ("Ruuvi tag", "AirPods Pro") */
		const uint8_t *data = rsp ? d->rsp : d->adv;
		int len = rsp ? d->rsp_len : d->adv_len, a = 0, t, m;
		const uint8_t *p;
		struct fm f;

		while (ble_ad_next(data, len, &a, &t, &p, &m))
			if (fm_ad(d->addr, d->name, t, p, m, &f) && f.name[0]) {
				snprintf(buf, size, "%s", f.name);
				return buf;
			}
	}
	if (d->notes & NOTE_FINDMY)
		return strcpy(buf, "Find My accessory");
	if (d->notes & NOTE_IBEACON)
		return strcpy(buf, "iBeacon");
	if (d->has_company && d->company == 0x004C) {
		while (ble_ad_next(d->adv, d->adv_len, &at, &type, &v, &n))
			if (type == 0xFF && n >= 3 && le16(v) == 0x004C) {
				switch (v[2]) {
				case 0x10: return strcpy(buf, "Apple device · Nearby Info");
				case 0x0C: return strcpy(buf, "Apple device · Handoff");
				case 0x0F: return strcpy(buf, "Apple device · Nearby Action");
				case 0x07: return strcpy(buf, "Apple audio · Proximity Pairing");
				case 0x09: return strcpy(buf, "Apple device · AirPlay");
				}
			}
	}
	if (d->notes & NOTE_EDDYSTONE) {
		const uint8_t *sd = 0;
		int sdn = 0;

		if (has16(d->adv, d->adv_len, 0xFEAA, &sd, &sdn) && sdn >= 1)
			switch (sd[0]) {
			case 0x10: return strcpy(buf, "Eddystone URL");
			case 0x00: return strcpy(buf, "Eddystone UID");
			case 0x20: return strcpy(buf, "Eddystone TLM");
			case 0x30: return strcpy(buf, "Eddystone EID");
			}
	}
	if (has16(d->adv, d->adv_len, 0xFEED, 0, 0) || has16(d->adv, d->adv_len, 0xFEEC, 0, 0))
		return strcpy(buf, "Tile");
	if (has16(d->adv, d->adv_len, 0xFD5A, 0, 0))
		return strcpy(buf, "Samsung SmartTag");
	if (d->notes & NOTE_BTHOME)
		return strcpy(buf, "BTHome sensor");
	if (has16(d->adv, d->adv_len, 0xFE0F, 0, 0) || has16(d->rsp, d->rsp_len, 0xFE0F, 0, 0))
		return strcpy(buf, "Philips Hue device");
	if (d->notes & NOTE_ENOCEAN)
		return strcpy(buf, d->tags & TAG_SENSOR ? "EnOcean sensor" : "EnOcean switch");
	if (d->tags & TAG_BEACON)
		return strcpy(buf, "AltBeacon");
	if (d->has_company && d->company == 0x0006)
		return strcpy(buf, "Microsoft device");
	if (d->has_company && ids_short_company(d->company, co, sizeof(co))) {
		snprintf(buf, size, "%s device", co);
		return buf;
	}
	return strcpy(buf, "Unnamed device");
}

/* ---- what devices said over GATT ------------------------------------------------- */

struct known ble_known[BLE_KNOWN];
int ble_n_known;

/* entry i gone: the last takes its place */
static void known_drop(int i)
{
	int last = --ble_n_known;

	for (int j = 0; j < ble_n_devs; j++)
		if (ble_devs[j].known == i)
			ble_devs[j].known = -1;
		else if (ble_devs[j].known == last)
			ble_devs[j].known = (int8_t)i;
	if (i != last)
		ble_known[i] = ble_known[last];
}

int ble_known_of(const uint8_t *addr, int raw_type)
{
	for (int i = 0; i < ble_n_known; i++)
		if (!memcmp(ble_known[i].addr, addr, 6) && (ble_known[i].raw_type & 1) == (raw_type & 1))
			return i;
	return -1;
}

static int take(char *to, int size, const char *from)
{
	if (!from || !from[0] || !strncmp(to, from, (size_t)size - 1))
		return 0;
	snprintf(to, (size_t)size, "%s", from);
	return 1;
}

int ble_know(const uint8_t *addr, int raw_type, const char *name, const char *model, const char *maker,
	     long long at_us)
{
	int i = ble_known_of(addr, raw_type), changed;
	struct known *k;

	if (!(name && name[0]) && !(model && model[0]))
		return 0;
	if (i < 0) {
		if (ble_n_known < BLE_KNOWN) {
			i = ble_n_known++;
		} else {	/* full: the one read longest ago goes */
			i = 0;
			for (int j = 1; j < BLE_KNOWN; j++)
				if (ble_known[j].at_us < ble_known[i].at_us)
					i = j;
			for (int j = 0; j < ble_n_devs; j++)
				if (ble_devs[j].known == i)
					ble_devs[j].known = -1;
		}
		memset(&ble_known[i], 0, sizeof(ble_known[i]));
		memcpy(ble_known[i].addr, addr, 6);
		ble_known[i].raw_type = (uint8_t)raw_type;
	}
	k = &ble_known[i];
	if (k->guess) {		/* what the device says itself replaces a guess */
		k->guess = 0;
		k->name[0] = k->model[0] = k->maker[0] = 0;
	}
	changed = take(k->name, sizeof(k->name), name) | take(k->model, sizeof(k->model), model) |
		  take(k->maker, sizeof(k->maker), maker);
	if (!changed)
		return 0;
	k->at_us = at_us;
	for (int j = 0; j < ble_n_devs; j++)
		if (!memcmp(ble_devs[j].addr, addr, 6) && (ble_devs[j].raw_type & 1) == (raw_type & 1))
			ble_devs[j].known = (int8_t)i;
	return 1;
}

/* ---- following an address that changes ------------------------------------------- */

#define FOLLOW_ADVERTS	6	/* each address heard this often before they are compared */
#define FOLLOW_NEW_MS	3000	/* the scan ran this long before the new address: it is new */
#define FOLLOW_OVERLAP	150	/* ms the two may overlap (a report late) */
#define FOLLOW_GAP_MAX	5000	/* ms between the old one's last advert and the new one's first */
#define FOLLOW_RSSI	6	/* dB apart at most */
#define FOLLOW_GIVE_UP	30000	/* a new address not judged by then stays unfollowed */

int ble_follow_on = 1;

/* the same AD structures in the same order and lengths, the same values where they do not change
 * with the address (flags, name, TX power, service UUIDs, appearance, the vendor), and for Apple
 * the same Continuity messages and lengths */
static int same_shape(const uint8_t *a, int al, const uint8_t *b, int bl)
{
	int ia = 0, ib = 0, ta, tb, na, nb;
	const uint8_t *va, *vb;

	for (;;) {
		int ma = ble_ad_next(a, al, &ia, &ta, &va, &na), mb = ble_ad_next(b, bl, &ib, &tb, &vb, &nb);

		if (!ma || !mb)
			return !ma && !mb;
		if (ta != tb || na != nb)
			return 0;
		switch (ta) {
		case 0x01: case 0x02: case 0x03: case 0x04: case 0x05: case 0x06: case 0x07:
		case 0x08: case 0x09: case 0x0A: case 0x19:
			if (memcmp(va, vb, (size_t)na))
				return 0;
			break;
		case 0x16:		/* service data: the UUID */
			if (na >= 2 && memcmp(va, vb, 2))
				return 0;
			break;
		case 0xFF:
			if (na >= 2 && memcmp(va, vb, 2))
				return 0;
			if (na >= 2 && le16(va) == 0x004C)
				for (int k = 2; k + 1 < na; k += 2 + va[k + 1])
					if (va[k] != vb[k] || va[k + 1] != vb[k + 1])
						return 0;
			break;
		}
	}
}

static int rpa(const struct dev *d)
{
	return d->kind == AT_RPA;
}

/* could be the same device by what its adverts are, whatever their timing */
static int alike(const struct dev *o, const struct dev *n)
{
	return rpa(o) && rpa(n) && (o->raw_type & 1) == (n->raw_type & 1) && o->adv_type == n->adv_type &&
	       o->ext == n->ext && o->phy == n->phy && o->has_company == n->has_company && o->company == n->company &&
	       o->notes == n->notes && o->has_tx == n->has_tx && o->tx == n->tx && !strcmp(o->name, n->name) &&
	       o->has_appearance == n->has_appearance && o->appearance == n->appearance &&
	       same_shape(o->adv, o->adv_len, n->adv, n->adv_len) && !o->rsp_len == !n->rsp_len &&
	       same_shape(o->rsp, o->rsp_len, n->rsp, n->rsp_len);
}

/* and the same rhythm (median interval within a quarter) and signal */
static int alike_closely(const struct dev *o, const struct dev *n)
{
	uint32_t io = ble_interval(o), in = ble_interval(n);
	uint32_t hi = io > in ? io : in, lo = io > in ? in : io;
	int ro = o->rssi16 / 16, rn = n->rssi16 / 16;

	return alike(o, n) && lo && (hi - lo) * 4 <= hi && (ro > rn ? ro - rn : rn - ro) <= FOLLOW_RSSI;
}

/* the time after its last advert within which a device's next address must start */
static uint32_t follow_window(const struct dev *o)
{
	uint32_t w = 3 * ble_interval(o);

	return w < 1000 ? 1000 : w > FOLLOW_GAP_MAX ? FOLLOW_GAP_MAX : w;
}

/* o's last advert and n's first close enough for n to be o's next address */
static int in_window(const struct dev *o, const struct dev *n)
{
	int32_t gap = (int32_t)(n->first_ms - o->last_ms);

	return o->first_ms < n->first_ms && gap >= -FOLLOW_OVERLAP && gap <= (int32_t)follow_window(o);
}

static void unfollow(struct dev *n, struct dev *o)
{
	char a[18], b[18], line[96];

	n->has_prev = 0;
	if (o)
		o->has_next = 0;
	if (n->known >= 0 && ble_known[(int)n->known].guess)
		known_drop(n->known);
	snprintf(line, sizeof(line), "%s heard again: not %s's earlier address", ble_addr_str(n->prev, a),
		 ble_addr_str(n->addr, b));
	if (ble_log)
		ble_log(line);
}

static void follow(struct dev *n, struct dev *o)
{
	char a[18], b[18], line[96];

	memcpy(n->prev, o->addr, 6);
	n->has_prev = 1;
	n->prev_last_ms = o->last_ms;
	o->has_next = 1;
	memcpy(o->next, n->addr, 6);
	if (o->known >= 0 && n->known < 0) {	/* its name from GATT, as a guess */
		struct known k = ble_known[(int)o->known];

		if (ble_know(n->addr, n->raw_type, k.name, k.model, k.maker, k.at_us) && n->known >= 0)
			ble_known[(int)n->known].guess = 1;
	}
	snprintf(line, sizeof(line), "%s is probably %s with a new address", ble_addr_str(n->addr, a),
		 ble_addr_str(o->addr, b));
	if (ble_log)
		ble_log(line);
}

void ble_follow(uint32_t now)
{
	for (int i = 0; i < ble_n_devs; i++) {
		struct dev *n = &ble_devs[i], *o;

		if (n->has_prev && (o = ble_find(n->prev, n->raw_type, 0, now)) && (int32_t)(o->last_ms - n->first_ms) >
		    FOLLOW_OVERLAP)
			unfollow(n, o);
	}
	if (!ble_follow_on || ble.state != BLE_SCANNING)
		return;
	for (int i = 0; i < ble_n_devs; i++) {
		struct dev *n = &ble_devs[i], *match = 0;
		int olds = 0, news = 0, quiet = 1;

		if (n->followed || !rpa(n) || n->bond >= 0)	/* a paired one's address resolves: no guess */
			continue;
		if ((int32_t)(n->first_ms - ble.scan_since) < FOLLOW_NEW_MS || now - n->first_ms > FOLLOW_GIVE_UP) {
			n->followed = 1;	/* there before the scan, or never alike enough */
			continue;
		}
		if (n->n_adv < FOLLOW_ADVERTS)
			continue;
		/* the old addresses it could be: alike by their adverts, silent since (one heard only
		 * a few times counts too: it makes the guess doubtful) */
		for (int j = 0; j < ble_n_devs; j++) {
			struct dev *o = &ble_devs[j];

			if (o == n || o->has_next || (int32_t)(o->last_ms - ble.scan_since) < 0 || !in_window(o, n) ||
			    !alike(o, n))
				continue;
			olds++;
			match = o;
			if (now - o->last_ms < follow_window(o))
				quiet = 0;	/* not silent long enough to tell yet */
		}
		if (!quiet)
			continue;
		n->followed = 1;
		if (olds != 1 || match->n_adv < FOLLOW_ADVERTS || !alike_closely(match, n))
			continue;
		/* and no other new address that the old one could have become */
		for (int j = 0; j < ble_n_devs; j++) {
			struct dev *m = &ble_devs[j];

			if (m != match && in_window(match, m) && alike(match, m))
				news++;
		}
		if (news == 1)
			follow(n, match);
	}
}

/* ---- the devices ------------------------------------------------------------------ */

struct dev *ble_find(const uint8_t *addr, int raw_type, int make, uint32_t now)
{
	int old = -1;
	struct dev *d;

	for (int i = 0; i < ble_n_devs; i++)
		if (!memcmp(ble_devs[i].addr, addr, 6) && (ble_devs[i].raw_type & 1) == (raw_type & 1))
			return &ble_devs[i];
	if (!make)
		return 0;
	if (ble_n_devs == BLE_MAX_DEV) {	/* full: the one not seen for longest goes */
		for (int i = 0; i < ble_n_devs; i++)
			if (ble_devs[i].watch < 0 && &ble_devs[i] != ble_watching_payloads &&
			    (old < 0 || ble_devs[i].last_ms < ble_devs[old].last_ms))
				old = i;
		if (old < 0)
			return 0;
		ble_forgot++;
		d = &ble_devs[old];
	} else {
		d = &ble_devs[ble_n_devs++];
	}
	memset(d, 0, sizeof(*d));
	memcpy(d->addr, addr, 6);
	d->raw_type = (uint8_t)raw_type;
	d->kind = (uint8_t)ble_addr_kind(raw_type, addr);
	d->first_ms = now;
	d->watch = -1;
	d->known = (int8_t)ble_known_of(addr, raw_type);
	d->bond = (int8_t)ble_bond_of(addr, raw_type);
	d->rank = 0xFFFF;
	memset(d->hist, -128, sizeof(d->hist));
	return d;
}

void ble_forget_old(uint32_t now, uint32_t after)
{
	int k = 0;
	uint8_t open[6];
	int has_open = ble_watching_payloads != 0;

	if (has_open)
		memcpy(open, ble_watching_payloads->addr, 6);
	for (int i = 0; i < ble_n_devs; i++) {
		struct dev *d = &ble_devs[i];

		if (d->watch >= 0 || d == ble_watching_payloads || now - d->last_ms < after) {
			if (k != i)
				ble_devs[k] = *d;
			k++;
		}
	}
	ble_n_devs = k;
	if (has_open)
		for (int i = 0; i < ble_n_devs; i++)
			if (!memcmp(ble_devs[i].addr, open, 6))
				ble_watching_payloads = &ble_devs[i];
}

void ble_clear(void)
{
	int k = 0;

	for (int i = 0; i < ble_n_devs; i++)
		if (ble_devs[i].watch >= 0)
			ble_devs[k++] = ble_devs[i];
	ble_n_devs = k;
	ble_watching_payloads = 0;
	ble_n_payloads = 0;
}
