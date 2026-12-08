// SPDX-License-Identifier: MIT
/*
 * BLEak's files (rec.h). A recording goes straight to the card: /tmp is
 * memory on the badge. The pcapng uses link type 201
 * (BLUETOOTH_HCI_H4_WITH_PHDR): four bytes of direction, then the H4
 * packet, so Wireshark decodes every command, event and ATT PDU.
 */
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "ble.h"
#include "rec.h"

struct rec rec;
struct watch watches[WATCH_MAX];
int n_watches;

static FILE *pcap, *json;
static char comment[128];
static long long wall0;
static uint32_t ms0;

void rec_clock(uint32_t now)
{
	struct timeval tv;

	gettimeofday(&tv, 0);
	wall0 = (long long)tv.tv_sec * 1000000 + tv.tv_usec;
	ms0 = now;
}

long long rec_wall_us(uint32_t ms)
{
	return wall0 + (long long)(int32_t)(ms - ms0) * 1000;
}

const char *rec_time(uint32_t ms, char *buf, int with_ms)
{
	long long us = rec_wall_us(ms);
	time_t s = (time_t)(us / 1000000);
	struct tm tm;

	localtime_r(&s, &tm);
	if (with_ms)
		sprintf(buf, "%02d:%02d:%02d.%03d", tm.tm_hour, tm.tm_min, tm.tm_sec, (int)(us / 1000 % 1000));
	else
		sprintf(buf, "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
	return buf;
}

static void iso(long long us, char *buf)
{
	time_t s = (time_t)(us / 1000000);
	struct tm tm;

	localtime_r(&s, &tm);
	strftime(buf, 32, "%Y-%m-%dT%H:%M:%S", &tm);
}

void rec_default_name(char *buf, int size)
{
	time_t s = time(0);
	struct tm tm;

	localtime_r(&s, &tm);
	strftime(buf, (size_t)size, "bleak-%Y%m%d-%H%M", &tm);
}

/* ---- pcapng --------------------------------------------------------------------------- */

static void w32(uint8_t *p, uint32_t v)
{
	memcpy(p, &v, 4);	/* the section's own byte order */
}

static int put(FILE *f, const void *p, size_t n)
{
	int ours = f == pcap || f == json;	/* the recording's; not a file saved beside it */

	if (fwrite(p, 1, n, f) != n) {
		if (ours)
			rec.error = strerror(errno);
		return -1;
	}
	if (ours)
		rec.bytes += (long)n;
	return 0;
}

static int pcap_head(FILE *f)
{
	uint8_t shb[28], idb[20];

	w32(shb, 0x0A0D0D0A);
	w32(shb + 4, 28);
	w32(shb + 8, 0x1A2B3C4D);
	shb[12] = 1, shb[13] = 0, shb[14] = 0, shb[15] = 0;	/* version 1.0 */
	memset(shb + 16, 0xFF, 8);				/* section length unknown */
	w32(shb + 24, 28);
	w32(idb, 1);
	w32(idb + 4, 20);
	idb[8] = 201, idb[9] = 0, idb[10] = 0, idb[11] = 0;	/* link type, reserved */
	w32(idb + 12, 0);					/* no snap length */
	w32(idb + 16, 20);
	return put(f, shb, 28) || put(f, idb, 20);
}

void rec_comment(const char *text)
{
	snprintf(comment, sizeof(comment), "%s", text);
}

void rec_packet(int in, const uint8_t *h4, int len, uint32_t now)
{
	uint8_t head[28], pad[4] = { 0 }, opt[4];
	long long us = rec_wall_us(now);
	int data = 4 + len, padded = (data + 3) & ~3, clen = (int)strlen(comment), opts = 0;

	if (!rec.on || !pcap)
		return;
	if (clen)
		opts = 4 + ((clen + 3) & ~3) + 4;	/* opt_comment, opt_endofopt */
	w32(head, 6);
	w32(head + 4, (uint32_t)(28 + padded + opts + 4));
	w32(head + 8, 0);
	w32(head + 12, (uint32_t)((unsigned long long)us >> 32));
	w32(head + 16, (uint32_t)us);
	w32(head + 20, (uint32_t)data);
	w32(head + 24, (uint32_t)data);
	{
		uint8_t dir[4] = { 0, 0, 0, (uint8_t)(in ? 1 : 0) };	/* big-endian: 1 received */

		if (put(pcap, head, 28) || put(pcap, dir, 4) || put(pcap, h4, (size_t)len) ||
		    put(pcap, pad, (size_t)(padded - data)))
			goto bad;
	}
	if (clen) {
		opt[0] = 1, opt[1] = 0;
		opt[2] = (uint8_t)clen, opt[3] = 0;
		if (put(pcap, opt, 4) || put(pcap, comment, (size_t)clen) || put(pcap, pad, (size_t)(((clen + 3) & ~3) - clen)))
			goto bad;
		memset(opt, 0, 4);
		if (put(pcap, opt, 4))
			goto bad;
		comment[0] = 0;
	}
	w32(head, (uint32_t)(28 + padded + opts + 4));
	if (put(pcap, head, 4))
		goto bad;
	rec.packets++;
	return;
bad:
	rec_stop(now);
}

int rec_save_packets(const char *path, int n, int (*get)(int i, int *in, const uint8_t **h4, int *len,
							    long long *us))
{
	static const uint8_t pad[4];
	FILE *f = fopen(path, "wb");
	int bad;

	if (!f)
		return -1;
	bad = pcap_head(f);
	for (int i = 0; i < n && !bad; i++) {
		uint8_t head[28], dir[4] = { 0 };
		const uint8_t *h4;
		long long us;
		int in, len, data, padded;

		if (get(i, &in, &h4, &len, &us) < 0)
			continue;
		data = 4 + len;
		padded = (data + 3) & ~3;
		w32(head, 6);
		w32(head + 4, (uint32_t)(28 + padded + 4));
		w32(head + 8, 0);
		w32(head + 12, (uint32_t)((unsigned long long)us >> 32));
		w32(head + 16, (uint32_t)us);
		w32(head + 20, (uint32_t)data);
		w32(head + 24, (uint32_t)data);
		dir[3] = (uint8_t)(in ? 1 : 0);		/* big-endian: 1 received */
		bad = put(f, head, 28) || put(f, dir, 4) || put(f, h4, (size_t)len) ||
		      put(f, pad, (size_t)(padded - data)) || put(f, head + 4, 4);
	}
	bad |= fflush(f) != 0 || fsync(fileno(f)) != 0;
	bad |= fclose(f) != 0;
	if (bad)
		unlink(path);
	return bad ? -1 : 0;
}

/* ---- JSON lines ------------------------------------------------------------------------ */

static const char *const ev_names[] = { "ADV_IND", "ADV_DIRECT_IND", "ADV_SCAN_IND", "ADV_NONCONN_IND", "SCAN_RSP",
					"ADV_EXT" };

/* s as a JSON string */
static int jstr(char *out, int size, const char *s)
{
	int k = 0;

	if (size < 3)
		return 0;
	out[k++] = '"';
	for (; *s && k < size - 8; s++) {
		unsigned char c = (unsigned char)*s;

		if (c == '"' || c == '\\') {
			out[k++] = '\\';
			out[k++] = (char)c;
		} else if (c < 0x20) {
			k += snprintf(out + k, size - k, "\\u%04x", c);
		} else {
			out[k++] = (char)c;
		}
	}
	out[k++] = '"';
	out[k] = 0;
	return k;
}

static int advert_json(char *out, int size, long long us, const struct dev *d, int evtype, const uint8_t *data,
		       int len, int rssi, int phy)
{
	char a[18], v[200], q[260];
	int k, at = 0, type, n, first = 1;
	const uint8_t *p;

	k = snprintf(out, size, "{\"ts\":%lld.%06lld,\"address\":\"%s\",\"address_type\":\"%s\",\"rssi\":%d,"
		     "\"phy\":\"%s\",\"event_type\":\"%s\",\"data_hex\":\"", us / 1000000, us % 1000000,
		     ble_addr_str(d->addr, a), ble_kind_name(d->kind), rssi, phy == 3 ? "Coded" : phy == 2 ? "2M" : "1M",
		     evtype >= 0 && evtype <= ADV_EXT ? ev_names[evtype] : "?");
	for (int i = 0; i < len && k < size - 4; i++)
		k += snprintf(out + k, size - k, "%02x", data[i]);
	k += snprintf(out + k, size - k, "\",\"fields\":[");
	while (ble_ad_next(data, len, &at, &type, &p, &n) && k < size - 300) {
		ble_ad_addr = d->addr;
		ble_ad_devname = d->name;
		ble_ad_decode(type, p, n, v, sizeof(v));
		ble_ad_addr = 0;
		ble_ad_devname = 0;
		jstr(q, sizeof(q), v);
		k += snprintf(out + k, size - k, "%s{\"type\":%d,\"name\":\"%s\",\"value\":%s}", first ? "" : ",", type,
			      ble_ad_name(type), q);
		first = 0;
	}
	k += snprintf(out + k, size - k, "]}\n");
	return k < size ? k : size - 1;
}

void rec_advert(const struct dev *d, int evtype, const uint8_t *data, int len, int rssi, int phy, uint32_t now)
{
	char line[2048];
	int k;

	if (!rec.on || !json)
		return;
	k = advert_json(line, sizeof(line), rec_wall_us(now), d, evtype, data, len, rssi, phy);
	if (put(json, line, (size_t)k)) {
		rec_stop(now);
		return;
	}
	rec.adverts++;
}

/* ---- starting and stopping ------------------------------------------------------------- */

static FILE *open_in(const char *dir, const char *name, const char *ext)
{
	char path[256];

	snprintf(path, sizeof(path), "%s/%s.%s", dir, name, ext);
	return fopen(path, "wb");
}

int rec_start(const char *dir, const char *name, int formats, uint32_t now)
{
	memset(&rec, 0, sizeof(rec));
	snprintf(rec.dir, sizeof(rec.dir), "%s", dir);
	snprintf(rec.name, sizeof(rec.name), "%s", name);
	rec.formats = formats;
	mkdir(dir, 0755);
	if ((formats & REC_PCAP) && (!(pcap = open_in(dir, name, "pcapng")) || pcap_head(pcap)))
		goto bad;
	if ((formats & REC_JSON) && !(json = open_in(dir, name, "jsonl")))
		goto bad;
	if (formats & REC_CSV) {	/* written at the stop: check that it can be */
		FILE *f = open_in(dir, name, "csv");

		if (!f)
			goto bad;
		fclose(f);
	}
	rec.on = 1;
	rec.start_ms = now;
	comment[0] = 0;
	return 0;
bad:
	rec.error = strerror(errno);
	if (pcap)
		fclose(pcap);
	if (json)
		fclose(json);
	pcap = json = 0;
	return -1;
}

static void sync_close(FILE **f)
{
	if (!*f)
		return;
	fflush(*f);
	fsync(fileno(*f));
	fclose(*f);
	*f = 0;
}

void rec_flush(void)
{
	if (pcap) {
		fflush(pcap);
		fsync(fileno(pcap));
	}
	if (json) {
		fflush(json);
		fsync(fileno(json));
	}
}

static const char *tags_str(int t, char *buf)
{
	buf[0] = 0;
	if (t & TAG_CONN)
		strcat(buf, "CONN ");
	if (t & TAG_TRACKER)
		strcat(buf, "TRACKER ");
	if (t & TAG_BEACON)
		strcat(buf, "BEACON ");
	if (t & TAG_SENSOR)
		strcat(buf, "SENSOR ");
	if (t & TAG_PHONE)
		strcat(buf, "PHONE ");
	if (buf[0])
		buf[strlen(buf) - 1] = 0;
	return buf;
}

static void csv_field(FILE *f, const char *s)
{
	fputc('"', f);
	for (; *s; s++) {
		if (*s == '"')
			fputc('"', f);
		fputc(*s, f);
	}
	fputc('"', f);
}

static void write_csv(void)
{
	char path[256], a[18], t1[32], t2[32], nm[48], co[64], tg[48];
	FILE *f;
	int der;

	snprintf(path, sizeof(path), "%s/%s.csv", rec.dir, rec.name);
	if (!(f = fopen(path, "wb")))
		return;
	fputs("address,address_type,name,vendor,company_id,first_seen,last_seen,adverts,rssi_last,rssi_max,tags,watch_name,"
	      "name_guess\n", f);
	for (int i = 0; i < ble_n_devs; i++) {
		const struct dev *d = &ble_devs[i];
		const char *vendor = d->has_company ? ids_company(d->company) : 0;

		iso(rec_wall_us(d->first_ms), t1);
		iso(rec_wall_us(d->last_ms), t2);
		fprintf(f, "%s,%s,", ble_addr_str(d->addr, a), ble_kind_name(d->kind));
		csv_field(f, d->name[0] || d->known >= 0 ? ble_show_name(d, nm, sizeof(nm), &der) : "");
		fputc(',', f);
		snprintf(co, sizeof(co), "%s", vendor ? vendor : "");
		csv_field(f, co);
		if (d->has_company)
			fprintf(f, ",0x%04X,", d->company);
		else
			fputs(",,", f);
		fprintf(f, "%s,%s,%u,%d,%d,%s,", t1, t2, (unsigned)d->n_adv, d->rssi, d->rssi_max, tags_str(d->tags, tg));
		csv_field(f, d->watch >= 0 && d->watch < n_watches ? watches[(int)d->watch].name : "");
		fputc(',', f);
		csv_field(f, d->name[0] || d->known >= 0 ? "" : ble_show_name(d, nm, sizeof(nm), &der));	/* BLEak's guess */
		fputc('\n', f);
	}
	fflush(f);
	fsync(fileno(f));
	fclose(f);
}

void rec_stop(uint32_t now)
{
	(void)now;
	if (!rec.on)
		return;
	rec.on = 0;
	sync_close(&pcap);
	sync_close(&json);
	if (rec.formats & REC_CSV)
		write_csv();
}

/* ---- recordings on the card --------------------------------------------------------------- */

static const char *const rec_ext[] = { "pcapng", "jsonl", "csv" };	/* REC_PCAP, REC_JSON, REC_CSV */

static int cmp_entry(const void *a, const void *b)
{
	const struct rec_entry *x = a, *y = b;

	return x->mtime != y->mtime ? (x->mtime < y->mtime ? 1 : -1) : strcmp(x->name, y->name);
}

int rec_find(const char *dir, struct rec_entry *out, int max)
{
	DIR *d = opendir(dir);
	struct dirent *e;
	int n = 0;

	if (!d)
		return 0;
	while ((e = readdir(d))) {
		const char *dot = strrchr(e->d_name, '.');
		char path[256];
		struct stat st;
		int k = -1, i, len;

		if (!dot || !strncmp(e->d_name, "adverts-", 8))	/* Save adverts…, not a recording */
			continue;
		for (i = 0; i < 3; i++)
			if (!strcmp(dot + 1, rec_ext[i]))
				k = i;
		len = (int)(dot - e->d_name);
		if (k < 0 || len <= 0 || len >= (int)sizeof(out->name))
			continue;
		snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
		if (stat(path, &st))
			continue;
		for (i = 0; i < n; i++)
			if ((int)strlen(out[i].name) == len && !strncmp(out[i].name, e->d_name, (size_t)len))
				break;
		if (i == n) {
			if (n == max)
				continue;
			memset(&out[n], 0, sizeof(out[n]));
			memcpy(out[n].name, e->d_name, (size_t)len);
			n++;
		}
		out[i].formats |= 1 << k;
		out[i].bytes += st.st_size;
		if (st.st_mtime > out[i].mtime)
			out[i].mtime = st.st_mtime;
	}
	closedir(d);
	qsort(out, (size_t)n, sizeof(out[0]), cmp_entry);
	return n;
}

/* the next field of a CSV line, quotes taken off; 0 at the end of the line */
static const char *csv_next(const char *p, char *out, int size)
{
	int k = 0;

	if (!p || !*p || *p == '\n')
		return 0;
	if (*p == '"') {
		for (p++; *p && !(*p == '"' && p[1] != '"'); p++) {
			if (*p == '"')
				p++;
			if (k < size - 1)
				out[k++] = *p;
		}
		if (*p == '"')
			p++;
	} else {
		for (; *p && *p != ',' && *p != '\n' && *p != '\r'; p++)
			if (k < size - 1)
				out[k++] = *p;
	}
	out[k] = 0;
	return *p == ',' ? p + 1 : p;
}

static int cmp_rdev(const void *a, const void *b)
{
	const struct rec_dev *x = a, *y = b;

	return y->rssi_max - x->rssi_max;
}

int rec_load_csv(const char *path, struct rec_dev *out, int max)
{
	FILE *f = fopen(path, "rb");
	char line[512], v[64];
	int n = 0;

	if (!f)
		return -1;
	if (!fgets(line, sizeof(line), f) || strncmp(line, "address,", 8)) {	/* the header */
		fclose(f);
		return -1;
	}
	while (n < max && fgets(line, sizeof(line), f)) {
		struct rec_dev *r = &out[n];
		const char *p = line;

		memset(r, 0, sizeof(*r));
		p = csv_next(p, r->addr, sizeof(r->addr));
		p = csv_next(p, r->type, sizeof(r->type));
		p = csv_next(p, r->name, sizeof(r->name));
		p = csv_next(p, r->vendor, sizeof(r->vendor));
		p = csv_next(p, v, sizeof(v));		/* company_id */
		p = csv_next(p, v, sizeof(v));		/* first_seen */
		p = csv_next(p, v, sizeof(v));		/* last_seen */
		p = csv_next(p, v, sizeof(v));
		r->adverts = atoi(v);
		p = csv_next(p, v, sizeof(v));
		r->rssi_last = atoi(v);
		p = csv_next(p, v, sizeof(v));
		r->rssi_max = atoi(v);
		p = csv_next(p, r->tags, sizeof(r->tags));
		p = csv_next(p, r->watch, sizeof(r->watch));
		p = csv_next(p, r->guess, sizeof(r->guess));	/* not in recordings before 2026-11-25 */
		if (r->addr[0])
			n++;
	}
	fclose(f);
	qsort(out, (size_t)n, sizeof(out[0]), cmp_rdev);
	return n;
}

int rec_delete(const char *dir, const char *name)
{
	char path[256];
	int n = 0;

	for (int i = 0; i < 3; i++) {
		snprintf(path, sizeof(path), "%s/%s.%s", dir, name, rec_ext[i]);
		n += !unlink(path);
	}
	sync();
	return n;
}

/* ---- one device -------------------------------------------------------------------------- */

int rec_save_device(const char *path, const struct dev *d)
{
	char line[2048];
	FILE *f = fopen(path, "wb");
	int n = 0;

	if (!f)
		return -1;
	if (ble_watching_payloads == d && ble_n_payloads) {
		int count = ble_n_payloads < BLE_PAYLOADS ? ble_n_payloads : BLE_PAYLOADS;

		for (int i = 0; i < count; i++) {
			const struct payload *p = &ble_payloads[(ble_n_payloads - count + i) % BLE_PAYLOADS];

			fwrite(line, 1, (size_t)advert_json(line, sizeof(line), rec_wall_us(p->ms), d,
							    p->rsp ? SCAN_RSP : d->adv_type, p->data, p->len,
							    p->rsp ? d->rssi_rsp : d->rssi_adv, d->phy), f);
			n++;
		}
	} else {
		if (d->adv_len) {
			fwrite(line, 1, (size_t)advert_json(line, sizeof(line), rec_wall_us(d->adv_ms), d, d->adv_type,
							    d->adv, d->adv_len, d->rssi_adv, d->phy), f);
			n++;
		}
		if (d->rsp_len) {
			fwrite(line, 1, (size_t)advert_json(line, sizeof(line), rec_wall_us(d->rsp_ms), d, SCAN_RSP,
							    d->rsp, d->rsp_len, d->rssi_rsp, d->phy), f);
			n++;
		}
	}
	fflush(f);
	fsync(fileno(f));
	if (fclose(f))
		return -1;
	return n;
}

int rec_device_json(const struct dev *d, char *out, int size)
{
	char a[18], nm[48], q[64], tg[48];
	int der;

	jstr(q, sizeof(q), ble_show_name(d, nm, sizeof(nm), &der));
	return snprintf(out, size, "{\"address\":\"%s\",\"type\":\"%s\",\"name\":%s,\"company\":%d,\"rssi\":%d,"
			"\"adverts\":%u,\"tags\":\"%s\"}", ble_addr_str(d->addr, a), ble_kind_name(d->kind), q,
			d->has_company ? d->company : -1, d->rssi, (unsigned)d->n_adv, tags_str(d->tags, tg));
}

int rec_save_gatt(const char *path)
{
	FILE *f = fopen(path, "wb");
	char a[18], u[40], pr[32];

	if (!f)
		return -1;
	fprintf(f, "{\"address\":\"%s\",\"mtu\":%d,\"services\":[", ble_addr_str(gatt.addr, a), gatt.mtu);
	for (int s = 0; s < gatt.n_svc; s++) {
		fprintf(f, "%s{\"uuid\":\"%s\",\"start\":%d,\"end\":%d,\"characteristics\":[", s ? "," : "",
			ble_uuid_str(gatt.svc[s].uuid, gatt.svc[s].uuid_len, u), gatt.svc[s].start, gatt.svc[s].end);
		for (int i = 0, first = 1; i < gatt.n_char; i++) {
			const struct gchar *c = &gatt.ch[i];

			if (c->svc != s)
				continue;
			fprintf(f, "%s{\"uuid\":\"%s\",\"handle\":%d,\"properties\":\"%s\"", first ? "" : ",",
				ble_uuid_str(c->uuid, c->uuid_len, u), c->value, ble_props_str(c->props, pr, sizeof(pr)));
			if (c->has_val) {
				fputs(",\"value\":\"", f);
				for (int k = 0; k < c->val_len; k++)
					fprintf(f, "%02x", c->val[k]);
				fputc('"', f);
			}
			if (c->sec)
				fprintf(f, ",\"security\":\"%s\"", c->sec == SEC_OPEN ? "no auth" : c->sec == SEC_AUTH ?
					"auth required" : ble_att_error(c->err));
			fputc('}', f);
			first = 0;
		}
		fputs("]}", f);
	}
	fputs("]}\n", f);
	fflush(f);
	fsync(fileno(f));
	return fclose(f);
}

/* ---- what devices said over GATT ------------------------------------------------------------ */

/* "ADDR TYPE AT_US" and the name, the model and the maker, each after a tab */
int known_load(const char *path)
{
	FILE *f = fopen(path, "r");
	char line[200], a[24];

	ble_n_known = 0;
	if (!f)
		return 0;
	while (ble_n_known < BLE_KNOWN && fgets(line, sizeof(line), f)) {
		struct known *k = &ble_known[ble_n_known];
		char *t[3];
		int type, off = 0;

		memset(k, 0, sizeof(*k));
		line[strcspn(line, "\n")] = 0;
		if (sscanf(line, "%23s %d %lld%n", a, &type, &k->at_us, &off) < 3 || !ble_parse_addr(a, k->addr) ||
		    line[off] != '\t')
			continue;
		t[0] = line + off + 1;
		for (int i = 1; i < 3; i++) {
			t[i] = t[i - 1] ? strchr(t[i - 1], '\t') : 0;
			if (t[i])
				*t[i]++ = 0;
		}
		k->raw_type = (uint8_t)type;
		snprintf(k->name, sizeof(k->name), "%s", t[0]);
		snprintf(k->model, sizeof(k->model), "%s", t[1] ? t[1] : "");
		snprintf(k->maker, sizeof(k->maker), "%s", t[2] ? t[2] : "");
		if (k->name[0] || k->model[0])
			ble_n_known++;
	}
	fclose(f);
	return ble_n_known;
}

int known_save(const char *path)
{
	char tmp[256], a[18];
	FILE *f;

	snprintf(tmp, sizeof(tmp), "%s.new", path);
	if (!(f = fopen(tmp, "w")))
		return -1;
	for (int i = 0; i < ble_n_known; i++) {
		const struct known *k = &ble_known[i];

		if (k->guess)
			continue;
		fprintf(f, "%s %d %lld\t%s\t%s\t%s\n", ble_addr_str(k->addr, a), k->raw_type, k->at_us, k->name, k->model,
			k->maker);
	}
	fflush(f);
	fsync(fileno(f));
	if (fclose(f))
		return -1;
	return rename(tmp, path);
}

/* ---- bonds -------------------------------------------------------------------------------- */

static void hexs(char *out, const uint8_t *p, int n)
{
	for (int i = 0; i < n; i++)
		sprintf(out + 2 * i, "%02x", p[i]);
}

static int unhexs(const char *s, uint8_t *p, int n)
{
	for (int i = 0; i < n; i++) {
		unsigned v;

		if (sscanf(s + 2 * i, "%2x", &v) != 1)
			return -1;
		p[i] = (uint8_t)v;
	}
	return 0;
}

/* "ADDR TYPE AT_US SC AUTH KEYSIZE EDIV LTK RAND IRK|- IDADDR|- IDTYPE", the keys as on air */
int bonds_load(const char *path)
{
	FILE *f = fopen(path, "r");
	char line[256], a[24], ltk[40], rnd[24], irk[40], id[24];

	ble_n_bonds = 0;
	if (!f)
		return 0;
	while (ble_n_bonds < BLE_BONDS && fgets(line, sizeof(line), f)) {
		struct bond *b = &ble_bonds[ble_n_bonds];
		int type, sc, auth, ks, ediv, idtype;

		memset(b, 0, sizeof(*b));
		if (sscanf(line, "%23s %d %lld %d %d %d %d %39s %23s %39s %23s %d", a, &type, &b->at_us, &sc, &auth, &ks,
			   &ediv, ltk, rnd, irk, id, &idtype) != 12 || !ble_parse_addr(a, b->addr) ||
		    unhexs(ltk, b->ltk, 16) || unhexs(rnd, b->rand, 8))
			continue;
		b->raw_type = (uint8_t)type;
		b->sc = (uint8_t)sc;
		b->authenticated = (uint8_t)auth;
		b->key_size = (uint8_t)ks;
		b->ediv = (uint16_t)ediv;
		b->has_irk = strcmp(irk, "-") && !unhexs(irk, b->irk, 16);
		b->has_id = strcmp(id, "-") && ble_parse_addr(id, b->id_addr);
		b->id_type = (uint8_t)idtype;
		ble_n_bonds++;
	}
	fclose(f);
	return ble_n_bonds;
}

int bonds_save(const char *path)
{
	char tmp[256], a[18], id[18], ltk[33], rnd[17], irk[33];
	FILE *f;

	snprintf(tmp, sizeof(tmp), "%s.new", path);
	if (!(f = fopen(tmp, "w")))
		return -1;
	for (int i = 0; i < ble_n_bonds; i++) {
		const struct bond *b = &ble_bonds[i];

		hexs(ltk, b->ltk, 16);
		hexs(rnd, b->rand, 8);
		if (b->has_irk)
			hexs(irk, b->irk, 16);
		else
			strcpy(irk, "-");
		fprintf(f, "%s %d %lld %d %d %d %d %s %s %s %s %d\n", ble_addr_str(b->addr, a), b->raw_type, b->at_us, b->sc,
			b->authenticated, b->key_size, b->ediv, ltk, rnd, irk, b->has_id ? ble_addr_str(b->id_addr, id) : "-",
			b->id_type);
	}
	fflush(f);
	fsync(fileno(f));
	if (fclose(f))
		return -1;
	chmod(tmp, 0600);
	return rename(tmp, path);
}

/* ---- the watch list ----------------------------------------------------------------------- */

int watch_load(const char *path)
{
	FILE *f = fopen(path, "r");
	char line[160], a[24];

	n_watches = 0;
	if (!f)
		return 0;
	while (n_watches < WATCH_MAX && fgets(line, sizeof(line), f)) {
		struct watch *w = &watches[n_watches];
		int type, off = 0;

		memset(w, 0, sizeof(*w));
		if (sscanf(line, "%23s %d %lld %lld %lld %n", a, &type, &w->seen_us, &w->before_first_us,
			   &w->before_last_us, &off) < 5 || !ble_parse_addr(a, w->addr))
			continue;
		w->raw_type = (uint8_t)type;
		snprintf(w->name, sizeof(w->name), "%s", line + off);
		w->name[strcspn(w->name, "\n")] = 0;
		n_watches++;
	}
	fclose(f);
	return n_watches;
}

int watch_save(const char *path)
{
	char tmp[256], a[18];
	FILE *f;

	snprintf(tmp, sizeof(tmp), "%s.new", path);
	if (!(f = fopen(tmp, "w")))
		return -1;
	for (int i = 0; i < n_watches; i++) {
		const struct watch *w = &watches[i];

		fprintf(f, "%s %d %lld %lld %lld %s\n", ble_addr_str(w->addr, a), w->raw_type, w->seen_us,
			w->before_first_us, w->before_last_us, w->name);
	}
	fflush(f);
	fsync(fileno(f));
	if (fclose(f))
		return -1;
	return rename(tmp, path);
}

int watch_of(const uint8_t *addr, int raw_type)
{
	for (int i = 0; i < n_watches; i++)
		if (!memcmp(watches[i].addr, addr, 6) && (watches[i].raw_type & 1) == (raw_type & 1))
			return i;
	return -1;
}

int watch_add(const struct dev *d, const char *name)
{
	int i = watch_of(d->addr, d->raw_type);
	struct watch *w;

	if (i < 0) {
		if (n_watches == WATCH_MAX)
			return -1;
		i = n_watches++;
		w = &watches[i];
		memset(w, 0, sizeof(*w));
		memcpy(w->addr, d->addr, 6);
		w->raw_type = d->raw_type;
		w->last_ms = d->last_ms;	/* seen now: no alert until it was away */
		w->run_first_ms = d->first_ms;
		w->seen_us = rec_wall_us(d->last_ms);
	}
	w = &watches[i];
	snprintf(w->name, sizeof(w->name), "%s", name);
	for (char *p = w->name; *p; p++)
		if (*p == '\n')
			*p = ' ';
	for (int k = 0; k < ble_n_devs; k++)
		if (&ble_devs[k] == d)
			ble_devs[k].watch = (int8_t)i;
	return i;
}

void watch_remove(int i)
{
	if (i < 0 || i >= n_watches)
		return;
	memmove(&watches[i], &watches[i + 1], sizeof(watches[0]) * (size_t)(n_watches - i - 1));
	n_watches--;
	for (int k = 0; k < ble_n_devs; k++) {
		if (ble_devs[k].watch == i)
			ble_devs[k].watch = -1;
		else if (ble_devs[k].watch > i)
			ble_devs[k].watch--;
	}
}

#define AWAY_MS	(5 * 60 * 1000)

int watch_seen(int i, uint32_t now)
{
	struct watch *w = &watches[i];
	int alert = 0;

	if (!w->last_ms || now - w->last_ms >= AWAY_MS) {
		if (w->last_ms) {	/* the stay before this one */
			w->before_first_us = rec_wall_us(w->run_first_ms);
			w->before_last_us = rec_wall_us(w->last_ms);
		} else if (w->seen_us) {
			w->before_first_us = 0;
			w->before_last_us = w->seen_us;
		}
		w->run_first_ms = now;
		alert = (int32_t)(now - w->quiet_until) >= 0 || !w->quiet_until;
	}
	w->last_ms = now;
	w->seen_us = rec_wall_us(now);
	return alert;
}
