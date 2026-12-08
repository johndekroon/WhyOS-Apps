/* SPDX-License-Identifier: MIT */
/*
 * zcl.c — see zcl.h. Types and identifiers from the Zigbee Cluster Library
 * specification (revision 8).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zcl.h"
#include "zframe.h"

int zcl_parse(const uint8_t *p, int len, struct zcl_hdr *h)
{
	int pos = 1;

	memset(h, 0, sizeof(*h));
	if (len < 3)
		return -1;
	h->fc = p[0];
	if (h->fc & ZCL_MANUF) {
		if (len < 5)
			return -1;
		h->manuf = get16(p + 1);
		pos += 2;
	}
	h->tsn = p[pos++];
	h->cmd = p[pos++];
	h->len = pos;
	return 0;
}

int zcl_build_hdr(uint8_t *out, uint8_t fc, uint16_t manuf, uint8_t tsn, uint8_t cmd)
{
	int pos = 0;

	out[pos++] = fc;
	if (fc & ZCL_MANUF) {
		put16(out + pos, manuf);
		pos += 2;
	}
	out[pos++] = tsn;
	out[pos++] = cmd;
	return pos;
}

static const struct {
	uint8_t type;
	int8_t size;		/* -1: length-prefixed */
	const char *name;
} types[] = {
	{ 0x08, 1, "data8" }, { 0x09, 2, "data16" }, { 0x0a, 3, "data24" }, { 0x0b, 4, "data32" },
	{ 0x10, 1, "bool" },
	{ 0x18, 1, "map8" }, { 0x19, 2, "map16" }, { 0x1a, 3, "map24" }, { 0x1b, 4, "map32" },
	{ 0x20, 1, "uint8" }, { 0x21, 2, "uint16" }, { 0x22, 3, "uint24" }, { 0x23, 4, "uint32" },
	{ 0x24, 5, "uint40" }, { 0x25, 6, "uint48" }, { 0x27, 8, "uint64" },
	{ 0x28, 1, "int8" }, { 0x29, 2, "int16" }, { 0x2a, 3, "int24" }, { 0x2b, 4, "int32" },
	{ 0x2d, 6, "int48" },
	{ 0x30, 1, "enum8" }, { 0x31, 2, "enum16" },
	{ 0x38, 2, "semi" }, { 0x39, 4, "single" },
	{ 0x41, -1, "octstr" }, { 0x42, -1, "string" },
	{ 0xe0, 4, "tod" }, { 0xe1, 4, "date" }, { 0xe2, 4, "utc" },
	{ 0xe8, 2, "cluster" }, { 0xe9, 2, "attrib" }, { 0xf0, 8, "eui64" }, { 0xf1, 16, "key128" },
};

static int type_index(uint8_t t)
{
	for (unsigned i = 0; i < sizeof(types) / sizeof(types[0]); i++)
		if (types[i].type == t)
			return i;
	return -1;
}

int zcl_value_size(uint8_t type, const uint8_t *p, int len)
{
	int i = type_index(type);

	if (i < 0)
		return -1;
	if (types[i].size >= 0)
		return types[i].size <= len ? types[i].size : -1;
	if (len < 1)
		return -1;
	if (p[0] == 0xff)	/* an invalid string: no characters */
		return 1;
	return 1 + p[0] <= len ? 1 + p[0] : -1;
}

bool zcl_type_analog(uint8_t type)
{
	return (type >= 0x20 && type <= 0x2f) || (type >= 0x38 && type <= 0x3a) ||
	       (type >= 0xe0 && type <= 0xe2);
}

const char *zcl_type_name(uint8_t type)
{
	int i = type_index(type);

	return i < 0 ? "unknown" : types[i].name;
}

int zcl_type_parse(const char *s)
{
	char *e;
	long v;

	for (unsigned i = 0; i < sizeof(types) / sizeof(types[0]); i++)
		if (!strcmp(types[i].name, s))
			return types[i].type;
	v = strtol(s, &e, 0);
	if (*e || v < 0 || v > 255 || type_index(v) < 0)
		return -1;
	return v;
}

static uint64_t get_le(const uint8_t *p, int n)
{
	uint64_t v = 0;

	for (int i = n - 1; i >= 0; i--)
		v = v << 8 | p[i];
	return v;
}

static double half_float(uint16_t h)
{
	int e = (h >> 10) & 0x1f, m = h & 0x3ff;
	double v;

	if (e == 0)
		v = m / 1024.0 / 16384.0;
	else if (e == 31)
		v = 0;	/* infinity or NaN: no JSON for them */
	else {
		v = (1 + m / 1024.0);
		for (; e > 15; e--)
			v *= 2;
		for (; e < 15; e++)
			v /= 2;
	}
	return (h & 0x8000) ? -v : v;
}

void zcl_value_json(struct jbuf *b, const char *key, uint8_t type, const uint8_t *p, int size)
{
	if (type == 0x10) {
		jb_bool(b, key, p[0] != 0);
	} else if ((type >= 0x18 && type <= 0x27) || type == 0x30 || type == 0x31 ||
		   (type >= 0xe8 && type <= 0xe9) || type == 0xe2) {
		jb_int(b, key, (long long)get_le(p, size));
	} else if (type >= 0x28 && type <= 0x2f) {
		uint64_t v = get_le(p, size);
		int bits = size * 8;

		if (bits < 64 && (v & (1ULL << (bits - 1))))
			v |= ~0ULL << bits;
		jb_int(b, key, (long long)v);
	} else if (type == 0x38) {
		jb_num(b, key, half_float(get16(p)));
	} else if (type == 0x39) {
		float f;
		uint32_t u = get32(p);

		memcpy(&f, &u, 4);
		jb_num(b, key, f);
	} else if (type == 0x42) {
		jb_strn(b, key, (const char *)p + 1, p[0] == 0xff ? 0 : p[0]);
	} else if (type == 0x41) {
		jb_hex(b, key, p + 1, p[0] == 0xff ? 0 : p[0]);
	} else if (type == 0xf0) {
		char s[24];

		snprintf(s, sizeof(s), "%02x:%02x:%02x:%02x:%02x:%02x:%02x:%02x",
			 p[7], p[6], p[5], p[4], p[3], p[2], p[1], p[0]);
		jb_str(b, key, s);
	} else {
		jb_hex(b, key, p, size);
	}
}

static int unhex(const char *s, uint8_t *out, int max)
{
	int n = 0;

	while (s[0] && s[1] && n < max) {
		unsigned v;

		if (sscanf(s, "%2x", &v) != 1)
			return -1;
		out[n++] = v;
		s += 2;
	}
	return s[0] ? -1 : n;
}

int zcl_value_encode(uint8_t type, const struct jnode *v, uint8_t *out, int max)
{
	int i = type_index(type), size;

	if (i < 0 || !v)
		return -1;
	size = types[i].size;
	if (type == 0x42) {
		int n;

		if (v->type != J_STR || (n = strlen(v->str)) > 254 || n + 1 > max)
			return -1;
		out[0] = n;
		memcpy(out + 1, v->str, n);
		return n + 1;
	}
	if (type == 0x41) {
		int n;

		if (v->type != J_STR || max < 1 || (n = unhex(v->str, out + 1, max - 1)) < 0)
			return -1;
		out[0] = n;
		return n + 1;
	}
	if (size > max)
		return -1;
	if (type == 0xf0 && v->type == J_STR) {
		unsigned x[8];

		if (sscanf(v->str, "%x:%x:%x:%x:%x:%x:%x:%x", &x[0], &x[1], &x[2], &x[3], &x[4], &x[5],
			   &x[6], &x[7]) != 8)
			return -1;
		for (int k = 0; k < 8; k++)
			out[k] = x[7 - k];
		return 8;
	}
	if (type == 0x39) {
		float f = v->num;
		uint32_t u;

		if (v->type != J_NUM)
			return -1;
		memcpy(&u, &f, 4);
		put32(out, u);
		return 4;
	}
	if (v->type == J_STR) {		/* raw bytes for the rest */
		return unhex(v->str, out, size) == size ? size : -1;
	}
	if (v->type != J_NUM && v->type != J_BOOL)
		return -1;
	{
		long long n = (long long)v->num;

		for (int k = 0; k < size; k++)
			out[k] = (uint8_t)(n >> (8 * k));
	}
	return size;
}

const char *zcl_cluster_name(uint16_t c)
{
	switch (c) {
	case CL_BASIC: return "Basic";
	case CL_POWER: return "Power";
	case CL_IDENTIFY: return "Identify";
	case CL_GROUPS: return "Groups";
	case CL_SCENES: return "Scenes";
	case CL_ONOFF: return "On/Off";
	case CL_LEVEL: return "Level";
	case CL_OTA: return "OTA";
	case 0x000a: return "Time";
	case 0x0020: return "Poll control";
	case 0x0102: return "Window covering";
	case 0x0201: return "Thermostat";
	case CL_COLOR: return "Color";
	case CL_ILLUMINANCE: return "Illuminance";
	case CL_TEMPERATURE: return "Temperature";
	case CL_PRESSURE: return "Pressure";
	case CL_HUMIDITY: return "Humidity";
	case CL_OCCUPANCY: return "Occupancy";
	case CL_IAS_ZONE: return "IAS zone";
	case CL_METERING: return "Metering";
	case CL_ELECTRICAL: return "Electrical";
	case 0x0b05: return "Diagnostics";
	case 0x1000: return "Touchlink";
	}
	return NULL;
}

const char *zcl_attr_name(uint16_t c, uint16_t a)
{
	switch (c) {
	case CL_BASIC:
		switch (a) {
		case 0x0000: return "zcl_version";
		case 0x0001: return "app_version";
		case 0x0003: return "hw_version";
		case 0x0004: return "manufacturer";
		case 0x0005: return "model";
		case 0x0006: return "date_code";
		case 0x0007: return "power_source";
		case 0x4000: return "sw_build";
		}
		break;
	case CL_POWER:
		if (a == 0x0020) return "battery_voltage";
		if (a == 0x0021) return "battery_percentage";
		break;
	case CL_ONOFF:
		if (a == 0x0000) return "on_off";
		break;
	case CL_LEVEL:
		if (a == 0x0000) return "current_level";
		break;
	case CL_COLOR:
		if (a == 0x0003) return "current_x";
		if (a == 0x0004) return "current_y";
		if (a == 0x0007) return "color_temperature";
		if (a == 0x0008) return "color_mode";
		break;
	case CL_TEMPERATURE:
	case CL_HUMIDITY:
	case CL_PRESSURE:
	case CL_ILLUMINANCE:
		if (a == 0x0000) return "measured_value";
		break;
	case CL_OCCUPANCY:
		if (a == 0x0000) return "occupancy";
		break;
	case CL_IAS_ZONE:
		if (a == 0x0000) return "zone_state";
		if (a == 0x0001) return "zone_type";
		if (a == 0x0002) return "zone_status";
		if (a == 0x0010) return "cie_address";
		break;
	case CL_METERING:
		if (a == 0x0000) return "summation_delivered";
		if (a == 0x0400) return "instantaneous_demand";
		break;
	case CL_ELECTRICAL:
		if (a == 0x0505) return "rms_voltage";
		if (a == 0x0508) return "rms_current";
		if (a == 0x050b) return "active_power";
		break;
	}
	return NULL;
}

const char *zcl_cmd_name(uint16_t c, const struct zcl_hdr *h)
{
	if (!(h->fc & ZCL_SPECIFIC)) {
		switch (h->cmd) {
		case ZCL_READ: return "Read";
		case ZCL_READ_RSP: return "Read response";
		case ZCL_WRITE: return "Write";
		case 0x03: return "Write undivided";
		case ZCL_WRITE_RSP: return "Write response";
		case 0x05: return "Write no response";
		case ZCL_CONFIG_REPORT: return "Configure reporting";
		case ZCL_CONFIG_REPORT_RSP: return "Configure reporting response";
		case 0x08: return "Read reporting";
		case 0x09: return "Read reporting response";
		case ZCL_REPORT: return "Report";
		case ZCL_DEFAULT_RSP: return "Default response";
		case 0x0c: return "Discover attributes";
		case 0x0d: return "Discover attributes response";
		}
		return "Global command";
	}
	if (h->fc & ZCL_TO_CLIENT) {
		if (c == CL_IAS_ZONE && h->cmd == 0x00) return "Zone status";
		if (c == CL_IAS_ZONE && h->cmd == 0x01) return "Zone enroll request";
		if (c == CL_OTA && h->cmd == 0x00) return "Image notify";
		return "Command";
	}
	switch (c) {
	case CL_ONOFF:
		if (h->cmd == 0x00) return "Off";
		if (h->cmd == 0x01) return "On";
		if (h->cmd == 0x02) return "Toggle";
		if (h->cmd == 0x40) return "Off with effect";
		if (h->cmd == 0x42) return "On with timed off";
		break;
	case CL_LEVEL:
		if (h->cmd == 0x00 || h->cmd == 0x04) return "Move to level";
		if (h->cmd == 0x01 || h->cmd == 0x05) return "Move";
		if (h->cmd == 0x02 || h->cmd == 0x06) return "Step";
		if (h->cmd == 0x03 || h->cmd == 0x07) return "Stop";
		break;
	case CL_COLOR:
		if (h->cmd == 0x0a) return "Move to color temperature";
		if (h->cmd == 0x07) return "Move to color";
		break;
	case CL_IDENTIFY:
		if (h->cmd == 0x00) return "Identify";
		if (h->cmd == 0x40) return "Trigger effect";
		break;
	case CL_IAS_ZONE:
		if (h->cmd == 0x00) return "Zone enroll response";
		break;
	case CL_OTA:
		if (h->cmd == 0x01) return "Query next image";
		break;
	}
	return "Command";
}

const char *zdo_name(uint16_t c)
{
	switch (c) {
	case 0x0000: return "NWK address request";
	case 0x0001: return "IEEE address request";
	case 0x0002: return "Node descriptor request";
	case 0x0004: return "Simple descriptor request";
	case 0x0005: return "Active endpoints request";
	case 0x0006: return "Match descriptor request";
	case 0x0013: return "Device announce";
	case 0x001f: return "Parent announce";
	case 0x0021: return "Bind request";
	case 0x0022: return "Unbind request";
	case 0x0031: return "Mgmt LQI request";
	case 0x0032: return "Mgmt routing request";
	case 0x0034: return "Mgmt leave request";
	case 0x0036: return "Mgmt permit joining";
	case 0x0038: return "Mgmt NWK update";
	case 0x8000: return "NWK address response";
	case 0x8001: return "IEEE address response";
	case 0x8002: return "Node descriptor response";
	case 0x8004: return "Simple descriptor response";
	case 0x8005: return "Active endpoints response";
	case 0x8006: return "Match descriptor response";
	case 0x8021: return "Bind response";
	case 0x8022: return "Unbind response";
	case 0x8031: return "Mgmt LQI response";
	case 0x8032: return "Mgmt routing response";
	case 0x8034: return "Mgmt leave response";
	case 0x8036: return "Mgmt permit joining response";
	case 0x8038: return "Mgmt NWK update notify";
	}
	return "ZDO";
}

int zcl_state(struct jbuf *b, uint16_t c, uint16_t a, uint8_t type, const uint8_t *p, int size)
{
	long long u = size > 0 && size <= 8 ? (long long)get_le(p, size) : 0;
	long long s = u;

	if (type >= 0x28 && type <= 0x2f && size < 8 && (u & (1LL << (size * 8 - 1))))
		s = u - (1LL << (size * 8));
	switch (c) {
	case CL_ONOFF:
		if (a == 0x0000) { jb_bool(b, "on", u != 0); return 1; }
		break;
	case CL_LEVEL:
		/* 1..254 shown as 0..100 % */
		if (a == 0x0000) { jb_int(b, "level", (u * 100 + 127) / 254); return 1; }
		break;
	case CL_COLOR:
		if (a == 0x0007 && u) { jb_int(b, "color_temp", 1000000 / u); return 1; }
		break;
	case CL_TEMPERATURE:
		if (a == 0x0000 && s != -0x8000) { jb_num(b, "temperature", s / 100.0); return 1; }
		break;
	case CL_HUMIDITY:
		if (a == 0x0000 && u != 0xffff) { jb_num(b, "humidity", u / 100.0); return 1; }
		break;
	case CL_PRESSURE:
		if (a == 0x0000 && s != -0x8000) { jb_num(b, "pressure", (double)s); return 1; }
		break;
	case CL_ILLUMINANCE:
		if (a == 0x0000) { jb_int(b, "illuminance_raw", u); return 1; }
		break;
	case CL_OCCUPANCY:
		if (a == 0x0000) { jb_bool(b, "occupancy", u & 1); return 1; }
		break;
	case CL_IAS_ZONE:
		/* zone status bit 0: alarm 1 (open, motion, ...), bit 3: battery low */
		if (a == 0x0002) {
			jb_bool(b, "alarm", u & 1);
			jb_bool(b, "battery_low", u & 8);
			return 1;
		}
		break;
	case CL_POWER:
		if (a == 0x0021 && u != 0xff) { jb_int(b, "battery", u / 2); return 1; }
		if (a == 0x0020 && u != 0xff) { jb_num(b, "battery_voltage", u / 10.0); return 1; }
		break;
	case CL_ELECTRICAL:
		if (a == 0x050b && s != -0x8000) { jb_num(b, "power", (double)s); return 1; }
		break;
	case CL_METERING:
		if (a == 0x0400) { jb_num(b, "demand", (double)s); return 1; }
		if (a == 0x0000) { jb_num(b, "summation", (double)u); return 1; }
		break;
	}
	return 0;
}
