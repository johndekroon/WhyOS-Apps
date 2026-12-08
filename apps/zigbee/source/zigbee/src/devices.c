/* SPDX-License-Identifier: MIT */
/*
 * devices.c — the device table and what zigbeed keeps on disk: network.json
 * (channel, PAN ID, keys, frame counters) and devices.json, in the data
 * directory (/data/zigbee on the badge).
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "zcrypt.h"
#include "zcl.h"
#include "zigbeed.h"

struct dev devs[MAX_DEVICES];
static bool dirty;
static int64_t dirty_since;

/* Frame counters are saved this far ahead, so a restart never reuses one
 * without writing to flash for every frame. */
#define COUNTER_STEP	1024

struct dev *dev_by_ext(const uint8_t ext[8])
{
	for (int i = 0; i < MAX_DEVICES; i++)
		if (devs[i].used && !memcmp(devs[i].ext, ext, 8))
			return &devs[i];
	return NULL;
}

struct dev *dev_by_nwk(uint16_t nwk)
{
	for (int i = 0; i < MAX_DEVICES; i++)
		if (devs[i].used && devs[i].nwk == nwk && !devs[i].left)
			return &devs[i];
	return NULL;
}

struct dev *dev_find(const char *s)
{
	uint8_t ext[8];

	if (!s || !*s)
		return NULL;
	for (int i = 0; i < MAX_DEVICES; i++)
		if (devs[i].used && !strcasecmp(devs[i].name, s))
			return &devs[i];
	if (ext_parse(s, ext) == 0)
		return dev_by_ext(ext);
	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
		char *e;
		long v = strtol(s, &e, 16);

		if (!*e && v >= 0 && v <= 0xffff)
			return dev_by_nwk(v);
	}
	return NULL;
}

struct dev *dev_new(const uint8_t ext[8])
{
	struct dev *d = dev_by_ext(ext);

	if (d)
		return d;
	for (int i = 0; i < MAX_DEVICES; i++) {
		if (!devs[i].used) {
			d = &devs[i];
			memset(d, 0, sizeof(*d));
			d->used = true;
			memcpy(d->ext, ext, 8);
			d->parent = 0xffff;
			d->power_source = -1;
			d->logical_type = 0xff;
			memcpy(d->link_key, zb_default_tc_link_key, 16);
			dev_dirty();
			return d;
		}
	}
	return NULL;
}

void dev_remove(struct dev *d)
{
	memset(d, 0, sizeof(*d));
	dev_dirty();
}

bool dev_sleepy(const struct dev *d)
{
	return !(d->cap & CAP_RX_ON);
}

const char *dev_label(const struct dev *d, char buf[24])
{
	if (d->name[0])
		return d->name;
	snprintf(buf, 24, "0x%04x", d->nwk);
	return buf;
}

const uint8_t *dev_link_key(const struct dev *d)
{
	return d && d->unique_key ? d->link_key : zb_default_tc_link_key;
}

void dev_set_val(struct dev *d, uint8_t ep, uint16_t cluster, uint16_t attr, uint8_t type,
		 const uint8_t *p, int size)
{
	struct aval *slot = NULL, *oldest = &d->vals[0];

	if (size > 8)
		return;
	for (int i = 0; i < MAX_VALS; i++) {
		struct aval *v = &d->vals[i];

		if (v->when && v->ep == ep && v->cluster == cluster && v->attr == attr) {
			slot = v;
			break;
		}
		if (!v->when && !slot)
			slot = v;
		if (v->when < oldest->when)
			oldest = v;
	}
	if (!slot)
		slot = oldest;
	slot->ep = ep;
	slot->cluster = cluster;
	slot->attr = attr;
	slot->type = type;
	slot->size = size;
	memcpy(slot->data, p, size);
	slot->when = now_ms();
}

uint8_t dev_ep_for(const struct dev *d, uint16_t cluster)
{
	for (int i = 0; i < d->nep; i++)
		for (int j = 0; j < d->eps[i].nin; j++)
			if (d->eps[i].in[j] == cluster)
				return d->eps[i].id;
	return 0;
}

static const char *dev_type(const struct dev *d)
{
	if (d->cap & CAP_FFD)
		return "router";
	return dev_sleepy(d) ? "sleepy end device" : "end device";
}

/* A kind for the app's icons, from the clusters. */
static const char *dev_kind(const struct dev *d)
{
	if (dev_ep_for(d, CL_COLOR) || dev_ep_for(d, CL_LEVEL))
		return "light";
	if (dev_ep_for(d, CL_ELECTRICAL) || dev_ep_for(d, CL_METERING))
		return "plug";
	if (dev_ep_for(d, CL_ONOFF))
		return "switch";
	if (dev_ep_for(d, CL_IAS_ZONE))
		return "contact";
	if (dev_ep_for(d, CL_OCCUPANCY))
		return "motion";
	if (dev_ep_for(d, CL_TEMPERATURE) || dev_ep_for(d, CL_HUMIDITY))
		return "sensor";
	for (int i = 0; i < d->nep; i++)
		for (int j = 0; j < d->eps[i].nout; j++)
			if (d->eps[i].out[j] == CL_ONOFF)
				return "remote";
	return "device";
}

static void hex_arr(struct jbuf *b, const char *key, const uint16_t *v, int n)
{
	jb_arr(b, key);
	for (int i = 0; i < n; i++)
		jb_int(b, NULL, v[i]);
	jb_end_arr(b);
}

void dev_json(struct jbuf *b, const char *key, const struct dev *d, bool full)
{
	char s[24];
	int64_t now = now_ms();

	jb_obj(b, key);
	ext_str(d->ext, s);
	jb_str(b, "ieee", s);
	snprintf(s, sizeof(s), "0x%04x", d->nwk);
	jb_str(b, "nwk", s);
	jb_str(b, "name", d->name);
	jb_str(b, "room", d->room);
	jb_str(b, "type", dev_type(d));
	jb_str(b, "kind", dev_kind(d));
	jb_str(b, "manufacturer", d->manuf);
	jb_str(b, "model", d->model);
	if (d->power_source >= 0)
		jb_str(b, "power", (d->power_source & 0x7f) == 3 ? "battery" : "mains");
	else
		jb_str(b, "power", d->cap & CAP_MAINS ? "mains" : "battery");
	jb_bool(b, "joined", d->joined && !d->left);
	jb_bool(b, "interviewed", d->interviewed);
	jb_int(b, "lqi", d->lqi);
	jb_int(b, "rssi", d->rssi);
	if (d->last_seen)
		jb_int(b, "seen_ago", (now - d->last_seen) / 1000);
	else
		jb_null(b, "seen_ago");
	jb_obj(b, "state");
	for (int i = 0; i < MAX_VALS; i++)
		if (d->vals[i].when)
			zcl_state(b, d->vals[i].cluster, d->vals[i].attr, d->vals[i].type, d->vals[i].data,
				  d->vals[i].size);
	jb_end_obj(b);
	if (full) {
		snprintf(s, sizeof(s), "0x%04x", d->parent);
		jb_str(b, "parent", d->parent == 0xffff ? "" : s);
		jb_bool(b, "unique_key", d->unique_key);
		jb_arr(b, "route");
		for (int i = 0; i < d->nrelay; i++) {
			snprintf(s, sizeof(s), "0x%04x", d->relays[i]);
			jb_str(b, NULL, s);
		}
		jb_end_arr(b);
		jb_arr(b, "endpoints");
		for (int i = 0; i < d->nep; i++) {
			const struct zep *e = &d->eps[i];

			jb_obj(b, NULL);
			jb_int(b, "id", e->id);
			jb_int(b, "profile", e->profile);
			jb_int(b, "device_id", e->device_id);
			hex_arr(b, "in", e->in, e->nin);
			hex_arr(b, "out", e->out, e->nout);
			jb_end_obj(b);
		}
		jb_end_arr(b);
		jb_arr(b, "attributes");
		for (int i = 0; i < MAX_VALS; i++) {
			const struct aval *v = &d->vals[i];
			const char *n;

			if (!v->when)
				continue;
			jb_obj(b, NULL);
			jb_int(b, "ep", v->ep);
			jb_int(b, "cluster", v->cluster);
			jb_int(b, "attr", v->attr);
			if ((n = zcl_attr_name(v->cluster, v->attr)))
				jb_str(b, "name", n);
			jb_str(b, "type", zcl_type_name(v->type));
			zcl_value_json(b, "value", v->type, v->data, v->size);
			jb_int(b, "age", (now - v->when) / 1000);
			jb_end_obj(b);
		}
		jb_end_arr(b);
	}
	jb_end_obj(b);
}

/* ---- on disk ----------------------------------------------------------------- */

void dev_dirty(void)
{
	if (!dirty)
		dirty_since = now_ms();
	dirty = true;
}

static int write_file(const char *name, const char *text, size_t len)
{
	char path[256], tmp[264];
	int fd;

	snprintf(path, sizeof(path), "%s/%s", net.data_dir, name);
	snprintf(tmp, sizeof(tmp), "%s.new", path);
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd < 0) {
		logf_("cannot write %s: %s", tmp, strerror(errno));
		return -1;
	}
	if (write(fd, text, len) != (ssize_t)len || fsync(fd) || close(fd)) {
		logf_("cannot write %s", tmp);
		return -1;
	}
	if (rename(tmp, path)) {
		logf_("cannot rename %s", tmp);
		return -1;
	}
	return 0;
}

static char *read_file(const char *name, size_t *len)
{
	char path[256];
	FILE *f;
	char *buf;
	long n;

	snprintf(path, sizeof(path), "%s/%s", net.data_dir, name);
	if (!(f = fopen(path, "r")))
		return NULL;
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	fseek(f, 0, SEEK_SET);
	buf = malloc(n + 1);
	if (buf && fread(buf, 1, n, f) != (size_t)n) {
		free(buf);
		buf = NULL;
	}
	fclose(f);
	if (buf)
		*len = n;
	return buf;
}

static int unhex(const char *s, uint8_t *out, int n)
{
	for (int i = 0; i < n; i++) {
		unsigned v;

		if (!s[0] || !s[1] || sscanf(s, "%2x", &v) != 1)
			return -1;
		out[i] = v;
		s += 2;
	}
	return 0;
}

/* One line for Settings > Connection > Zigbee (SERVICE_SHOW in app.conf). */
static void status_write(void)
{
	char line[96];
	int n = 0, joined = 0;

	for (int i = 0; i < MAX_DEVICES; i++) {
		n += devs[i].used;
		joined += devs[i].used && devs[i].joined && !devs[i].left;
	}
	if (net.formed)
		snprintf(line, sizeof(line), "Channel %d, PAN 0x%04x, %d of %d devices on\n", net.channel, net.pan,
			 joined, n);
	else
		snprintf(line, sizeof(line), "Starting\n");
	write_file("status", line, strlen(line));
}

void devs_save_if_dirty(void)
{
	if (dirty && now_ms() - dirty_since >= 2000)
		devs_save_now();
}

void devs_save_now(void)
{
	struct jbuf b;

	jb_init(&b);
	jb_arr(&b, NULL);
	for (int i = 0; i < MAX_DEVICES; i++) {
		struct dev *d = &devs[i];
		char s[24];

		if (!d->used)
			continue;
		jb_obj(&b, NULL);
		ext_str(d->ext, s);
		jb_str(&b, "ieee", s);
		jb_int(&b, "nwk", d->nwk);
		jb_str(&b, "name", d->name);
		jb_str(&b, "room", d->room);
		jb_int(&b, "cap", d->cap);
		jb_int(&b, "parent", d->parent);
		jb_bool(&b, "joined", d->joined);
		jb_bool(&b, "left", d->left);
		if (d->unique_key)
			jb_hex(&b, "link_key", d->link_key, 16);
		jb_str(&b, "manufacturer", d->manuf);
		jb_str(&b, "model", d->model);
		jb_int(&b, "power_source", d->power_source);
		jb_int(&b, "manuf_code", d->manuf_code);
		jb_int(&b, "logical_type", d->logical_type);
		jb_bool(&b, "interviewed", d->interviewed);
		jb_int(&b, "nwk_in", d->nwk_in);
		jb_int(&b, "last_seen", d->last_seen_wall);
		jb_arr(&b, "relays");
		for (int k = 0; k < d->nrelay; k++)
			jb_int(&b, NULL, d->relays[k]);
		jb_end_arr(&b);
		jb_arr(&b, "endpoints");
		for (int k = 0; k < d->nep; k++) {
			const struct zep *e = &d->eps[k];

			jb_obj(&b, NULL);
			jb_int(&b, "id", e->id);
			jb_int(&b, "profile", e->profile);
			jb_int(&b, "device_id", e->device_id);
			hex_arr(&b, "in", e->in, e->nin);
			hex_arr(&b, "out", e->out, e->nout);
			jb_end_obj(&b);
		}
		jb_end_arr(&b);
		jb_end_obj(&b);
	}
	jb_end_arr(&b);
	if (!b.oom && write_file("devices.json", b.buf, b.len) == 0)
		dirty = false;
	jb_free(&b);
	status_write();
}

static int load_u16_arr(const struct jnode *a, uint16_t *out, int max)
{
	int n = 0;

	if (!a || a->type != J_ARR)
		return 0;
	for (struct jnode *c = a->child; c && n < max; c = c->next)
		out[n++] = (uint16_t)c->num;
	return n;
}

static struct jdoc load_doc;

int devs_load(void)
{
	size_t len;
	char *text = read_file("devices.json", &len);
	struct jnode *root;
	int n = 0;

	if (!text)
		return 0;
	root = json_parse(&load_doc, text, len);
	free(text);
	if (!root || root->type != J_ARR) {
		logf_("devices.json: cannot parse");
		json_free(&load_doc);
		return -1;
	}
	for (struct jnode *o = root->child; o; o = o->next) {
		uint8_t ext[8];
		struct dev *d;
		const char *k;
		struct jnode *eps;

		if (ext_parse(json_str(o, "ieee", ""), ext) || !(d = dev_new(ext)))
			continue;
		d->nwk = json_num(o, "nwk", 0xfffe);
		snprintf(d->name, sizeof(d->name), "%s", json_str(o, "name", ""));
		snprintf(d->room, sizeof(d->room), "%s", json_str(o, "room", ""));
		d->cap = json_num(o, "cap", 0);
		d->parent = json_num(o, "parent", 0xffff);
		d->joined = json_bool(o, "joined", false);
		d->left = json_bool(o, "left", false);
		k = json_str(o, "link_key", NULL);
		if (k && unhex(k, d->link_key, 16) == 0)
			d->unique_key = true;
		snprintf(d->manuf, sizeof(d->manuf), "%s", json_str(o, "manufacturer", ""));
		snprintf(d->model, sizeof(d->model), "%s", json_str(o, "model", ""));
		d->power_source = json_num(o, "power_source", -1);
		d->manuf_code = json_num(o, "manuf_code", 0);
		d->logical_type = json_num(o, "logical_type", 0xff);
		d->interviewed = json_bool(o, "interviewed", false);
		d->nwk_in = json_num(o, "nwk_in", 0);
		d->last_seen_wall = json_num(o, "last_seen", 0);
		d->nrelay = load_u16_arr(json_get(o, "relays"), d->relays, NWK_MAX_RELAYS);
		eps = json_get(o, "endpoints");
		if (eps && eps->type == J_ARR) {
			for (struct jnode *e = eps->child; e && d->nep < MAX_EPS; e = e->next) {
				struct zep *z = &d->eps[d->nep++];

				z->id = json_num(e, "id", 0);
				z->profile = json_num(e, "profile", 0);
				z->device_id = json_num(e, "device_id", 0);
				z->nin = load_u16_arr(json_get(e, "in"), z->in, MAX_CLUSTERS);
				z->nout = load_u16_arr(json_get(e, "out"), z->out, MAX_CLUSTERS);
			}
		}
		n++;
	}
	json_free(&load_doc);
	dirty = false;
	return n;
}

void net_save(void)
{
	struct jbuf b;

	/* Save the counters ahead: after a crash they continue from there. */
	net.nwk_saved = net.nwk_counter + COUNTER_STEP;
	net.aps_saved = net.aps_counter + COUNTER_STEP;
	jb_init(&b);
	jb_obj(&b, NULL);
	jb_int(&b, "channel", net.channel);
	jb_int(&b, "power", net.power);
	jb_int(&b, "pan", net.pan);
	jb_hex(&b, "ext_pan", net.ext_pan, 8);
	jb_hex(&b, "key", net.key, 16);
	jb_int(&b, "key_seq", net.key_seq);
	jb_int(&b, "nwk_counter", net.nwk_saved);
	jb_int(&b, "aps_counter", net.aps_saved);
	jb_hex(&b, "ext", net.ext, 8);
	jb_end_obj(&b);
	if (!b.oom)
		write_file("network.json", b.buf, b.len);
	jb_free(&b);
	status_write();
}

int net_load(void)
{
	size_t len;
	char *text = read_file("network.json", &len);
	struct jnode *root;
	int ret = -1;

	if (!text)
		return -1;
	root = json_parse(&load_doc, text, len);
	free(text);
	if (root && root->type == J_OBJ &&
	    unhex(json_str(root, "key", ""), net.key, 16) == 0 &&
	    unhex(json_str(root, "ext_pan", ""), net.ext_pan, 8) == 0 &&
	    unhex(json_str(root, "ext", ""), net.ext, 8) == 0) {
		net.channel = json_num(root, "channel", 15);
		net.power = json_num(root, "power", net.power);
		net.pan = json_num(root, "pan", 0);
		net.key_seq = json_num(root, "key_seq", 0);
		net.nwk_counter = net.nwk_saved = json_num(root, "nwk_counter", 0);
		net.aps_counter = net.aps_saved = json_num(root, "aps_counter", 0);
		net.formed = true;
		ret = 0;
	} else {
		logf_("network.json: cannot parse");
	}
	json_free(&load_doc);
	if (ret == 0)
		net_save();	/* moves the saved counters ahead again */
	return ret;
}
