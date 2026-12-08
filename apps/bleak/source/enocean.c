// SPDX-License-Identifier: MIT
/*
 * EnOcean's Bluetooth LE telegrams (enocean.h), after EnOcean's PTM 215B
 * (v2.2), PTM 216B (v1.6) and STM 550B (v2.0) user manuals.
 */
#include <stdio.h>
#include <string.h>

#include "ble.h"
#include "crypt.h"
#include "enocean.h"

struct eno_key eno_keys[ENO_KEYS];
int eno_n_keys;
int eno_keys_dirty;
struct eno_seen eno_log[ENO_LOG];
int eno_n_log;

static uint32_t le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* ---- the telegrams ------------------------------------------------------------------ */

/* a sensor's fields: a descriptor (the size in bits 7-6, the type in 5-0) and its value, until
 * exactly n bytes are used */
static int sensor_fields(const uint8_t *p, int n, struct eno *e)
{
	int at = 0;

	e->n = 0;
	while (at < n) {
		int sz = p[at] >> 6, type = p[at] & 0x3F, off = at + 1, len;

		if (sz == 3) {			/* extended: the first byte is the size */
			if (off >= n)
				return 0;
			len = p[off++];
		} else {
			len = type == 0x3E && !sz ? 22 : 1 << sz;	/* commissioning info: 22 bytes */
		}
		if (off + len > n)
			return 0;
		if (e->n < ENO_FIELDS) {
			e->f[e->n].type = (uint8_t)type;
			e->f[e->n].off = (uint8_t)off;
			e->f[e->n].len = (uint8_t)len;
			e->n++;
		}
		at = off + len;
	}
	return n > 0;
}

int eno_parse(const uint8_t *addr, const uint8_t *v, int n, struct eno *e)
{
	const uint8_t *p = v + 2;
	int m = n - 2, prefix = addr ? addr[5] << 8 | addr[4] : 0;

	memset(e, 0, sizeof(*e));
	if (n < 2 || (v[0] | v[1] << 8) != 0x03DA)
		return e->kind = ENO_NONE;
	e->kind = ENO_OTHER;
	if (m < 4)
		return e->kind;
	e->seq = le32(p);
	if (m == 26 && (!addr || !memcmp(p + 20, addr, 6))) {	/* counter, key, the address again */
		e->key = p + 4;
		e->addr = p + 20;
		return e->kind = ENO_SWITCH_LEARN;
	}
	if (m == 27 && p[4] == 0x3E) {				/* counter, 0x3E, key, address */
		e->key = p + 5;
		e->addr = p + 21;
		return e->kind = ENO_SENSOR_LEARN;
	}
	if (m - 8 < 1 || m - 8 > ENO_DATA)
		return e->kind;
	e->auth = v - 2;
	e->auth_len = n - 2;			/* the length byte, the type and all but the signature */
	e->sig = p + m - 4;
	e->data = p + 4;
	e->data_len = m - 8;
	/* a switch: status and 0, 1, 2 or 4 bytes of optional data. Without its address the status
	 * (bits 0-4) tells a switch from a sensor's first descriptor. */
	if ((m == 9 || m == 10 || m == 11 || m == 13) &&
	    (prefix == 0xE215 || (prefix != 0xE500 && !(p[4] & 0xE0))))
		return e->kind = ENO_SWITCH;
	if (prefix != 0xE215 && sensor_fields(e->data, e->data_len, e))
		return e->kind = ENO_SENSOR;
	e->auth = e->sig = e->data = 0;
	e->data_len = 0;
	return e->kind;
}

const char *eno_device(const uint8_t *addr)
{
	switch (addr[5] << 8 | addr[4]) {
	case 0xE215: return "PTM 215B/216B pushbutton";
	case 0xE500: return "EnOcean sensor (STM 550B, EMDCB)";
	}
	return 0;
}

const char *eno_switch(int status, char *buf, int size)
{
	static const char *const btn[] = { "A0", "A1", "B0", "B1" };
	int k = 0;

	buf[0] = 0;
	for (int i = 0; i < 4; i++)
		if (status & 2 << i)
			k += snprintf(buf + k, size - k, "%s%s", k ? " + " : "", btn[i]);
	snprintf(buf + k, size - k, "%s%s", k ? " " : "no button ", status & 1 ? "pressed" : "released");
	return buf;
}

const char *eno_field_name(int type)
{
	switch (type) {
	case 0x00: return "Temperature";
	case 0x01: return "Voltage";
	case 0x02: return "Energy level";
	case 0x04: case 0x05: return "Light";
	case 0x06: return "Humidity";
	case 0x0A: return "Acceleration";
	case 0x23: return "Magnet contact";
	case 0x3C: return "Optional data";
	case 0x3E: return "Commissioning";
	}
	return 0;
}

static unsigned uval(const uint8_t *v, int n)
{
	unsigned x = 0;

	for (int i = n - 1; i >= 0; i--)
		x = x << 8 | v[i];
	return x;
}

static void hex(const uint8_t *v, int n, char *buf, int size)
{
	int k = 0;

	buf[0] = 0;
	for (int i = 0; i < n && k + 4 < size; i++)
		k += snprintf(buf + k, size - k, i ? " %02X" : "%02X", v[i]);
}

void eno_field_value(int type, const uint8_t *v, int n, char *buf, int size)
{
	int s;

	switch (n == 1 ? type | 0x100 : n == 2 ? type | 0x200 : n == 4 ? type | 0x400 : -1) {
	case 0x200:			/* 0.01 °C, signed */
		s = (int16_t)uval(v, 2);
		snprintf(buf, size, "%s%d.%02d °C", s < 0 ? "-" : "", (s < 0 ? -s : s) / 100, (s < 0 ? -s : s) % 100);
		return;
	case 0x201:			/* 0.5 mV, signed */
		s = (int16_t)uval(v, 2);
		snprintf(buf, size, "%s%d.%d mV", s < 0 ? "-" : "", (s < 0 ? -s : s) / 2, (s < 0 ? -s : s) % 2 * 5);
		return;
	case 0x102:			/* 0.5 % */
	case 0x106:
		snprintf(buf, size, "%d.%d %%%s", v[0] / 2, v[0] % 2 * 5, type == 6 ? " rh" : "");
		return;
	case 0x204:
	case 0x205:
		snprintf(buf, size, "%u lx", uval(v, 2));
		return;
	case 0x40A: {			/* status in bits 31-30, then three 10-bit values, (v - 512) / 100 g */
		static const char *const st[] = { "out of range", "periodic", "woken by motion", "sensor off" };
		unsigned x = uval(v, 4);
		int a[3] = { (int)(x >> 20 & 0x3FF) - 512, (int)(x >> 10 & 0x3FF) - 512, (int)(x & 0x3FF) - 512 };
		int k = 0;

		for (int i = 0; i < 3; i++)
			k += snprintf(buf + k, size - k, "%s%s%d.%02d", i ? " " : "", a[i] < 0 ? "-" : "",
				      (a[i] < 0 ? -a[i] : a[i]) / 100, (a[i] < 0 ? -a[i] : a[i]) % 100);
		snprintf(buf + k, size - k, " g · %s", st[x >> 30]);
		return;
	}
	case 0x123:
		snprintf(buf, size, "%s", v[0] == 1 ? "open" : v[0] == 2 ? "closed" : "?");
		return;
	}
	hex(v, n, buf, size);
}

void eno_describe(const struct eno *e, const uint8_t *plain, char *buf, int size)
{
	char b[48];
	int k = 0;

	if (!plain)
		plain = e->data;
	buf[0] = 0;
	switch (e->kind) {
	case ENO_SWITCH:
		k = snprintf(buf, size, "%s", eno_switch(plain[0], b, sizeof(b)));
		if (e->data_len > 1) {
			hex(plain + 1, e->data_len - 1, b, sizeof(b));
			k += snprintf(buf + k, size - k, " · data %s", b);
		}
		break;
	case ENO_SENSOR:
		for (int i = 0; i < e->n && k < size - 8; i++) {
			eno_field_value(e->f[i].type, plain + e->f[i].off, e->f[i].len, b, sizeof(b));
			if (eno_field_name(e->f[i].type) && e->f[i].type != 0x01 && e->f[i].type != 0x02 &&
			    e->f[i].type != 0x0A &&
			    e->f[i].type != 0x3C)	/* the measurements: not the battery, motion, data */
				k += snprintf(buf + k, size - k, "%s%s", k ? " · " : "", b);
		}
		if (!k)
			k = snprintf(buf, size, "sensor status");
		break;
	case ENO_SWITCH_LEARN:
	case ENO_SENSOR_LEARN:
		k = snprintf(buf, size, "commissioning: its key");
		break;
	default:
		k = snprintf(buf, size, "a telegram BLEak does not know");
		break;
	}
	if (e->kind != ENO_OTHER || e->seq)
		snprintf(buf + k, size - k, " · #%u", (unsigned)e->seq);
}

void eno_seen_parse(const struct eno_seen *s, struct eno *e)
{
	memset(e, 0, sizeof(*e));
	e->kind = s->kind;
	e->seq = s->seq;
	e->data = s->data;
	e->data_len = s->len;
	if (e->kind == ENO_SENSOR)
		sensor_fields(s->data, s->len, e);
}

void eno_seen_describe(const struct eno_seen *s, char *buf, int size)
{
	struct eno e;

	eno_seen_parse(s, &e);
	eno_describe(&e, s->data, buf, size);
}

/* ---- AES-128 CCM ------------------------------------------------------------------- */

/* the CBC-MAC over p, zero-padded to whole blocks */
static void mac(const uint8_t key[16], uint8_t x[16], const uint8_t *p, int n)
{
	for (int at = 0; at < n; at += 16) {
		for (int i = 0; i < 16 && at + i < n; i++)
			x[i] ^= p[at + i];
		aes128(key, x, x);
	}
}

/* p xor the key stream from counter block 1 on */
static void ctr(const uint8_t key[16], const uint8_t nonce[13], uint8_t *p, int n)
{
	uint8_t a[16], s[16];

	for (int at = 0, i = 1; at < n; at += 16, i++) {
		a[0] = 0x01;			/* L - 1 */
		memcpy(a + 1, nonce, 13);
		a[14] = (uint8_t)(i >> 8);
		a[15] = (uint8_t)i;
		aes128(key, a, s);
		for (int j = 0; j < 16 && at + j < n; j++)
			p[at + j] ^= s[j];
	}
}

void eno_ccm(const uint8_t key[16], const uint8_t nonce[13], const uint8_t *aad, int alen, uint8_t *msg, int mlen,
	     int enc, uint8_t *tag, int m)
{
	uint8_t x[16], a[16], s[16], ad[2 + 256];

	if (alen > 256)
		alen = 256;
	if (!enc)
		ctr(key, nonce, msg, mlen);
	x[0] = (uint8_t)((alen ? 0x40 : 0) | (m - 2) / 2 << 3 | (2 - 1));	/* Adata, M, L = 2 */
	memcpy(x + 1, nonce, 13);
	x[14] = (uint8_t)(mlen >> 8);
	x[15] = (uint8_t)mlen;
	aes128(key, x, x);
	if (alen) {
		ad[0] = (uint8_t)(alen >> 8);
		ad[1] = (uint8_t)alen;
		memcpy(ad + 2, aad, (size_t)alen);
		mac(key, x, ad, alen + 2);
	}
	mac(key, x, msg, mlen);
	if (enc)
		ctr(key, nonce, msg, mlen);
	a[0] = 0x01;
	memcpy(a + 1, nonce, 13);
	a[14] = a[15] = 0;
	aes128(key, a, s);
	for (int i = 0; i < m; i++)
		tag[i] = x[i] ^ s[i];
}

int eno_check(const uint8_t key[16], const uint8_t *addr, const struct eno *e, uint8_t *plain, int *encrypted)
{
	uint8_t nonce[13] = { 0 }, tag[4], buf[ENO_DATA];

	*encrypted = 0;
	if (e->kind != ENO_SWITCH && e->kind != ENO_SENSOR)
		return 0;
	memcpy(plain, e->data, (size_t)e->data_len);
	memcpy(nonce, addr, 6);				/* the address and the counter, least significant first */
	for (int i = 0; i < 4; i++)
		nonce[6 + i] = (uint8_t)(e->seq >> 8 * i);
	eno_ccm(key, nonce, e->auth, e->auth_len, 0, 0, 0, tag, 4);
	if (!memcmp(tag, e->sig, 4))
		return 1;
	if (e->kind == ENO_SWITCH) {			/* a PTM 216B can encrypt its status and data */
		memcpy(buf, e->data, (size_t)e->data_len);
		eno_ccm(key, nonce, e->auth, 8, buf, e->data_len, 0, tag, 4);
		if (!memcmp(tag, e->sig, 4)) {
			memcpy(plain, buf, (size_t)e->data_len);
			*encrypted = 1;
			return 1;
		}
	}
	return 0;
}

/* ---- the keys -------------------------------------------------------------------------- */

int eno_key_of(const uint8_t *addr)
{
	for (int i = 0; i < eno_n_keys; i++)
		if (!memcmp(eno_keys[i].addr, addr, 6))
			return i;
	return -1;
}

int eno_key_set(const uint8_t *addr, const uint8_t key[16], int learned, long long at_us)
{
	int i = eno_key_of(addr);

	if (i >= 0 && !memcmp(eno_keys[i].key, key, 16))
		return 0;
	if (i < 0) {
		if (eno_n_keys == ENO_KEYS) {		/* full: the oldest goes */
			int old = 0;

			for (int j = 1; j < eno_n_keys; j++)
				if (eno_keys[j].at_us < eno_keys[old].at_us)
					old = j;
			eno_key_forget(old);
		}
		i = eno_n_keys++;
	}
	memcpy(eno_keys[i].addr, addr, 6);
	memcpy(eno_keys[i].key, key, 16);
	eno_keys[i].seq = 0;
	eno_keys[i].at_us = at_us;
	eno_keys[i].learned = (uint8_t)learned;
	eno_keys_dirty = 1;
	return 1;
}

void eno_key_forget(int i)
{
	if (i < 0 || i >= eno_n_keys)
		return;
	eno_keys[i] = eno_keys[--eno_n_keys];
	eno_keys_dirty = 1;
}

static int hexval(int c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* n bytes from 2n hex digits at s; spaces and colons between them are skipped. The digits used, 0 bad */
static int unhex(const char *s, uint8_t *out, int n)
{
	const char *p = s;

	for (int i = 0; i < n; i++) {
		int hi, lo;

		while (*p == ' ' || *p == ':')
			p++;
		if ((hi = hexval(p[0])) < 0 || (lo = hexval(p[1])) < 0)
			return 0;
		out[i] = (uint8_t)(hi << 4 | lo);
		p += 2;
	}
	return (int)(p - s);
}

int eno_parse_key(const char *s, uint8_t key[16], uint8_t addr[6], int *has_addr)
{
	const char *z;
	uint8_t a[6];
	int k;

	*has_addr = 0;
	while (*s == ' ')
		s++;
	if (!strncmp(s, "30S", 3) && (z = strstr(s, "+Z"))) {	/* the label's code: address, then key */
		if (unhex(s + 3, a, 6) != 12 || unhex(z + 2, key, 16) != 32)
			return 0;
		for (int i = 0; i < 6; i++)			/* written most significant first */
			addr[i] = a[5 - i];
		*has_addr = 1;
		return 1;
	}
	k = unhex(s, key, 16);
	if (!k)
		return 0;
	for (s += k; *s == ' '; s++)
		;
	return !*s;
}

/* "ADDR LEARNED SEQ AT_US KEY", the address as written and the key in hex */
int eno_keys_load(const char *path)
{
	FILE *f = fopen(path, "r");
	char line[160], a[24], k[40];

	eno_n_keys = 0;
	if (!f)
		return 0;
	while (eno_n_keys < ENO_KEYS && fgets(line, sizeof(line), f)) {
		struct eno_key *e = &eno_keys[eno_n_keys];
		unsigned learned, seq;
		uint8_t w[6];

		if (sscanf(line, "%23s %u %u %lld %39s", a, &learned, &seq, &e->at_us, k) != 5 || strlen(a) != 17 ||
		    unhex(k, e->key, 16) != 32)
			continue;
		for (int i = 0; i < 6; i++) {
			if (!unhex(a + 3 * i, w + i, 1))
				break;
			e->addr[5 - i] = w[i];
		}
		e->learned = (uint8_t)learned;
		e->seq = seq;
		eno_n_keys++;
	}
	fclose(f);
	eno_keys_dirty = 0;
	return eno_n_keys;
}

int eno_keys_save(const char *path)
{
	char tmp[256];
	FILE *f;

	snprintf(tmp, sizeof(tmp), "%s.new", path);
	if (!(f = fopen(tmp, "w")))
		return -1;
	for (int i = 0; i < eno_n_keys; i++) {
		const struct eno_key *e = &eno_keys[i];

		fprintf(f, "%02X:%02X:%02X:%02X:%02X:%02X %u %u %lld ", e->addr[5], e->addr[4], e->addr[3], e->addr[2],
			e->addr[1], e->addr[0], e->learned, (unsigned)e->seq, e->at_us);
		for (int j = 0; j < 16; j++)
			fprintf(f, "%02x", e->key[j]);
		fputc('\n', f);
	}
	fflush(f);
	if (fclose(f))
		return -1;
	if (rename(tmp, path))
		return -1;
	eno_keys_dirty = 0;
	return 0;
}

/* ---- the telegrams heard ------------------------------------------------------------------ */

void eno_clear_log(void)
{
	eno_n_log = 0;
}

/* the newest telegram from addr in the log, 0 none */
static struct eno_seen *last_of(const uint8_t *addr)
{
	for (int i = eno_n_log - 1; i >= 0 && i >= eno_n_log - ENO_LOG; i--)
		if (!memcmp(eno_log[i % ENO_LOG].addr, addr, 6))
			return &eno_log[i % ENO_LOG];
	return 0;
}

int eno_take(const uint8_t *addr, const uint8_t *data, int len, uint32_t now_ms, long long wall_us)
{
	int at = 0, flags = 0, n, type;
	const uint8_t *v;

	while (ble_ad_next(data, len, &at, &type, &v, &n)) {
		int k, enc = 0, auth = ENO_NOKEY;
		struct eno e;
		struct eno_seen *s;
		uint8_t plain[ENO_DATA];

		if (type != 0xFF || eno_parse(addr, v, n, &e) <= ENO_OTHER)
			continue;
		if ((s = last_of(addr)) && s->seq == e.seq && s->kind == e.kind) {
			if (s->repeats < 255)
				s->repeats++;
			continue;		/* the same telegram, sent again */
		}
		if (e.kind == ENO_SWITCH_LEARN || e.kind == ENO_SENSOR_LEARN) {
			if (eno_key_set(addr, e.key, 1, wall_us))
				flags |= ENO_LEARNED;
			memcpy(plain, e.key, 16);
			e.data_len = 16;
		} else if ((k = eno_key_of(addr)) >= 0) {
			auth = eno_check(eno_keys[k].key, addr, &e, plain, &enc) ? ENO_VALID : ENO_BAD;
			if (auth == ENO_VALID && e.seq < eno_keys[k].seq && eno_keys[k].seq)
				auth = ENO_REPLAY;
			else if (auth == ENO_VALID)
				eno_keys[k].seq = e.seq;
		} else {
			memcpy(plain, e.data, (size_t)e.data_len);
		}
		s = &eno_log[eno_n_log++ % ENO_LOG];
		memcpy(s->addr, addr, 6);
		s->ms = now_ms;
		s->seq = e.seq;
		s->kind = (uint8_t)e.kind;
		s->auth = (uint8_t)auth;
		s->encrypted = (uint8_t)enc;
		s->len = (uint8_t)e.data_len;
		memcpy(s->data, plain, (size_t)e.data_len);
		s->repeats = 0;
		flags |= ENO_TOOK;
	}
	return flags;
}
