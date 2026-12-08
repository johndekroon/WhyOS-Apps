/* SPDX-License-Identifier: MIT */
/*
 * traffic.c — every frame zigbeed hears or sends: a ring of the last ones,
 * decoded (NWK and APS decrypted with the keys zigbeed holds) for the
 * traffic view, and a capture to a pcap file (802.15.4 without FCS,
 * LINKTYPE_IEEE802_15_4_NOFCS) that Wireshark reads. A frame of another
 * network (heard while discovering or listening) is decoded as far as its
 * headers go: its payload is under that network's key, which zigbeed does
 * not have, and the view says so.
 */
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "../esp_zb_proto.h"
#include "zcl.h"
#include "zcrypt.h"
#include "zigbeed.h"

#define RING		256

struct entry {
	uint32_t id;
	int64_t ms;
	struct timeval tv;
	uint8_t dir;
	uint8_t channel;	/* the radio's, when it came */
	int8_t rssi;
	uint8_t lqi;
	int16_t seq;		/* TX: the radio seq, until TX_DONE */
	int16_t status;		/* TX: ZB_TX_*, -1 pending */
	uint8_t len;
	uint8_t raw[ZB_FRAME_MAX];
};

static struct entry ring[RING];
static uint32_t next_id = 1;
static int64_t start_ms;
static FILE *cap;

struct field_list {
	struct jbuf *b;
	bool on;
};

struct decoded {
	char from[32], to[32], layer[8], what[96], error[48];
};

/* Decoding a frame of another network: no names, no keys. */
static bool foreign;

static void addr_label(uint16_t a, char out[32])
{
	struct dev *d;

	if (a == 0x0000 && foreign)
		snprintf(out, 32, "Coordinator");
	else if (a == 0x0000)
		snprintf(out, 32, "Badge");
	else if (a == 0xffff)
		snprintf(out, 32, "all");
	else if (a == 0xfffd)
		snprintf(out, 32, "all awake");
	else if (a == 0xfffc)
		snprintf(out, 32, "all routers");
	else if (!foreign && (d = dev_by_nwk(a)) && d->name[0])
		snprintf(out, 32, "%s", d->name);
	else
		snprintf(out, 32, "0x%04x", a);
}

static void ext_label(const uint8_t ext[8], char out[32])
{
	struct dev *d = foreign ? NULL : dev_by_ext(ext);

	if (!foreign && !memcmp(ext, net.ext, 8))
		snprintf(out, 32, "Badge");
	else if (d && d->name[0])
		snprintf(out, 32, "%s", d->name);
	else
		ext_str(ext, out);
}

static void field(struct field_list *f, const char *k, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void field(struct field_list *f, const char *k, const char *fmt, ...)
{
	char v[96];
	va_list ap;

	if (!f->on)
		return;
	va_start(ap, fmt);
	vsnprintf(v, sizeof(v), fmt, ap);
	va_end(ap);
	jb_arr(f->b, NULL);
	jb_str(f->b, NULL, k);
	jb_str(f->b, NULL, v);
	jb_end_arr(f->b);
}

static void layer_begin(struct field_list *f, const char *name, const char *summary)
{
	if (!f->on)
		return;
	jb_obj(f->b, NULL);
	jb_str(f->b, "name", name);
	jb_str(f->b, "summary", summary);
	jb_arr(f->b, "fields");
}

static void layer_end(struct field_list *f)
{
	if (!f->on)
		return;
	jb_end_arr(f->b);
	jb_end_obj(f->b);
}

static const char *mac_cmd_name(uint8_t c)
{
	switch (c) {
	case MAC_ASSOC_REQ: return "Association request";
	case MAC_ASSOC_RSP: return "Association response";
	case MAC_DISASSOC: return "Disassociation";
	case MAC_DATA_REQ: return "Data request";
	case MAC_ORPHAN: return "Orphan notification";
	case MAC_BEACON_REQ: return "Beacon request";
	case 0x08: return "Coordinator realignment";
	}
	return "MAC command";
}

static const char *nwk_cmd_name(uint8_t c)
{
	switch (c) {
	case NWK_ROUTE_REQ: return "Route request";
	case NWK_ROUTE_REPLY: return "Route reply";
	case NWK_STATUS: return "Network status";
	case NWK_LEAVE: return "Leave";
	case NWK_ROUTE_RECORD: return "Route record";
	case NWK_REJOIN_REQ: return "Rejoin request";
	case NWK_REJOIN_RSP: return "Rejoin response";
	case NWK_LINK_STATUS: return "Link status";
	case NWK_REPORT: return "Network report";
	case NWK_UPDATE: return "Network update";
	case NWK_ED_TIMEOUT_REQ: return "End device timeout request";
	case NWK_ED_TIMEOUT_RSP: return "End device timeout response";
	case NWK_LINK_POWER_DELTA: return "Link power delta";
	}
	return "NWK command";
}

static const char *aps_cmd_name(uint8_t c)
{
	switch (c) {
	case APS_TRANSPORT_KEY: return "Transport key";
	case APS_UPDATE_DEVICE: return "Update device";
	case APS_REMOVE_DEVICE: return "Remove device";
	case APS_REQUEST_KEY: return "Request key";
	case APS_SWITCH_KEY: return "Switch key";
	case APS_TUNNEL: return "Tunnel";
	case APS_VERIFY_KEY: return "Verify key";
	case APS_CONFIRM_KEY: return "Confirm key";
	}
	return "APS command";
}

static const char *key_name(uint8_t k)
{
	static const char *names[] = { "link key", "network key", "key-transport key", "key-load key" };

	return names[k & 3];
}

/* The first attribute of a report or read response, as "name=value". */
static void first_attr(char *out, int max, uint16_t cluster, const uint8_t *p, int len, bool status)
{
	struct jbuf v;
	int k = 2, sz;
	uint16_t attr;
	const char *n;

	*out = 0;
	if (len < 3)
		return;
	attr = get16(p);
	if (status && p[k++] != 0)
		return;
	if (k + 1 > len || (sz = zcl_value_size(p[k], p + k + 1, len - k - 1)) < 0)
		return;
	jb_init(&v);
	zcl_value_json(&v, NULL, p[k], p + k + 1, sz);
	n = zcl_attr_name(cluster, attr);
	if (n)
		snprintf(out, max, " · %s=%s", n, v.buf ? v.buf : "");
	else
		snprintf(out, max, " · 0x%04x=%s", attr, v.buf ? v.buf : "");
	jb_free(&v);
}

/* The frame's PAN, from its header: false for one without (a beacon request). */
static bool pan_of(const struct entry *e, char out[8])
{
	struct mac_frame m;
	uint16_t pan;

	if (mac_parse(e->raw, e->len, &m) || (!m.dst_mode && !m.src_mode))
		return false;
	pan = m.dst_mode && m.dst_pan != 0xffff ? m.dst_pan : m.src_mode ? m.src_pan : m.dst_pan;
	if (pan == 0xffff)
		return false;
	snprintf(out, 8, "0x%04x", pan);
	return true;
}

/* Another network's frame: on another channel than ours, or with another PAN. */
static bool frame_foreign(const struct entry *e, const struct mac_frame *m)
{
	uint16_t pan;

	if (e->dir == DIR_TX)
		return false;
	if (!net.formed || e->channel != net.channel)
		return true;
	if (!m->dst_mode && !m->src_mode)
		return false;
	pan = m->dst_mode && m->dst_pan != 0xffff ? m->dst_pan : m->src_mode ? m->src_pan : m->dst_pan;
	return pan != 0xffff && pan != net.pan;
}

static void decode(const struct entry *e, struct decoded *o, struct field_list *f)
{
	struct mac_frame m;
	struct nwk_frame n;
	struct aps_frame a;
	uint8_t buf[ZB_FRAME_MAX];
	char s[32], t[32];

	memset(o, 0, sizeof(*o));
	snprintf(o->layer, sizeof(o->layer), "MAC");
	foreign = false;
	if (mac_parse(e->raw, e->len, &m)) {
		snprintf(o->what, sizeof(o->what), "Malformed frame");
		return;
	}
	foreign = frame_foreign(e, &m);
	if (m.src_mode == ADDR_SHORT)
		addr_label(m.src_short, o->from);
	else if (m.src_mode == ADDR_LONG)
		ext_label(m.src_ext, o->from);
	if (m.dst_mode == ADDR_SHORT)
		addr_label(m.dst_short, o->to);
	else if (m.dst_mode == ADDR_LONG)
		ext_label(m.dst_ext, o->to);

	{
		static const char *types[] = { "Beacon", "Data", "Ack", "Command" };
		char sum[128];

		snprintf(sum, sizeof(sum), "%s · seq %u", types[m.type & 3], m.seq);
		layer_begin(f, "MAC", sum);
		field(f, "Frame type", "%s", types[m.type & 3]);
		field(f, "Sequence", "%u", m.seq);
		if (m.dst_mode) {
			field(f, "Destination PAN", "0x%04x", m.dst_pan);
			if (m.dst_mode == ADDR_SHORT)
				field(f, "Destination", "0x%04x", m.dst_short);
			else
				ext_str(m.dst_ext, s), field(f, "Destination", "%s", s);
		}
		if (m.src_mode) {
			field(f, "Source PAN", "0x%04x", m.src_pan);
			if (m.src_mode == ADDR_SHORT)
				field(f, "Source", "0x%04x", m.src_short);
			else
				ext_str(m.src_ext, s), field(f, "Source", "%s", s);
		}
		field(f, "Ack request", "%s", m.ack_req ? "yes" : "no");
		if (m.pending)
			field(f, "Frame pending", "yes");
		if (e->dir == DIR_RX)
			field(f, "Signal", "RSSI %d dBm, LQI %u", e->rssi, e->lqi);
		layer_end(f);
	}

	if (m.type == MAC_BEACON) {
		const uint8_t *p = m.payload;
		bool permit = m.payload_len >= 2 && (p[1] & 0x80);

		snprintf(o->what, sizeof(o->what), "Beacon · PAN 0x%04x · %s", m.src_pan,
			 permit ? "open for joining" : "closed");
		if (f->on && m.payload_len >= 2) {
			layer_begin(f, "Beacon", permit ? "open for joining" : "closed");
			field(f, "PAN coordinator", "%s", p[1] & 0x40 ? "yes" : "no (a router)");
			field(f, "Association permit", "%s", permit ? "yes" : "no");
			if (m.payload_len >= 4 + 11 && p[4] == 0x00) {
				field(f, "Stack profile", "%u%s", p[5] & 0x0f, (p[5] & 0x0f) == 2 ? " (Zigbee PRO)" : "");
				field(f, "Protocol version", "%u", p[5] >> 4);
				field(f, "Router capacity", "%s", p[6] & 0x04 ? "yes" : "no");
				field(f, "End device capacity", "%s", p[6] & 0x80 ? "yes" : "no");
				field(f, "Depth", "%u", (p[6] >> 3) & 0x0f);
				ext_str(p + 7, s);
				field(f, "Extended PAN ID", "%s", s);
				if (m.payload_len >= 4 + 15)
					field(f, "Update ID", "%u", p[18]);
			}
			layer_end(f);
		}
		return;
	}
	if (m.type == MAC_ACK) {
		snprintf(o->what, sizeof(o->what), "Ack%s", m.pending ? " · frame pending" : "");
		return;
	}
	if (m.type == MAC_CMD) {
		if (m.payload_len >= 1) {
			snprintf(o->what, sizeof(o->what), "%s", mac_cmd_name(m.payload[0]));
			if (m.payload[0] == MAC_ASSOC_RSP && m.payload_len >= 4)
				snprintf(o->what + strlen(o->what), sizeof(o->what) - strlen(o->what),
					 " · 0x%04x%s", get16(m.payload + 1), m.payload[3] ? " · refused" : "");
		}
		return;
	}
	if (m.type != MAC_DATA)
		return;

	memcpy(buf, m.payload, m.payload_len);
	snprintf(o->layer, sizeof(o->layer), "NWK");
	if (nwk_parse(buf, m.payload_len, &n)) {
		snprintf(o->what, sizeof(o->what), "Malformed NWK frame");
		return;
	}
	addr_label(n.src, o->from);
	addr_label(n.dst, o->to);
	if (n.security && foreign) {
		/* that network's key: the payload stays as it is */
		snprintf(o->what, sizeof(o->what), "Encrypted %s",
			 n.type == NWK_CMD ? (n.dst == NWK_BCAST_ROUTERS && n.radius == 1 ? "link status?" : "command") :
			 "data");
	} else if (n.security && nwk_decrypt(buf, m.payload_len, &n, net.key)) {
		snprintf(o->what, sizeof(o->what), "Encrypted");
		snprintf(o->error, sizeof(o->error), "NWK MIC check failed");
	}
	{
		char sum[128];

		addr_label(n.src, s);
		addr_label(n.dst, t);
		snprintf(sum, sizeof(sum), "%s → %s · radius %u · seq %u%s", s, t, n.radius, n.seq,
			 !n.security ? "" : foreign ? " · encrypted, key unknown" :
			 o->error[0] ? " · not decrypted" : " · decrypted");
		layer_begin(f, "NWK", sum);
		field(f, "Type", "%s", n.type == NWK_CMD ? "command" : "data");
		field(f, "Destination", "0x%04x", n.dst);
		field(f, "Source", "0x%04x", n.src);
		field(f, "Radius", "%u", n.radius);
		field(f, "Sequence", "%u", n.seq);
		if (n.has_dst_ext)
			ext_str(n.dst_ext, s), field(f, "Destination IEEE", "%s", s);
		if (n.has_src_ext)
			ext_str(n.src_ext, s), field(f, "Source IEEE", "%s", s);
		if (n.source_route) {
			char r[64] = "";

			for (int i = 0; i < n.relay_count && strlen(r) < 56; i++)
				snprintf(r + strlen(r), sizeof(r) - strlen(r), "%s0x%04x", i ? " " : "", n.relays[i]);
			field(f, "Source route", "%s (index %u)", r, n.relay_index);
		}
		if (n.security) {
			ext_str(n.sec_src, s);
			field(f, "Security", "%s, counter %u, from %s", key_name(n.sec_control >> 3), n.counter, s);
		}
		if (n.security && foreign)
			field(f, "Payload", "%d bytes, encrypted with that network's key (not known here)",
			      n.payload_len - 4);
		layer_end(f);
	}
	if (o->error[0] || (n.security && foreign))
		return;
	if (n.type == NWK_CMD) {
		if (n.payload_len >= 1)
			snprintf(o->what, sizeof(o->what), "%s", nwk_cmd_name(n.payload[0]));
		if (n.payload_len >= 1 && n.payload[0] == NWK_ROUTE_RECORD && n.payload_len >= 2)
			snprintf(o->what + strlen(o->what), sizeof(o->what) - strlen(o->what), " · %u relays",
				 n.payload[1]);
		return;
	}

	snprintf(o->layer, sizeof(o->layer), "APS");
	if (aps_parse(n.payload, n.payload_len, &a)) {
		snprintf(o->what, sizeof(o->what), "Malformed APS frame");
		return;
	}
	if (a.security) {
		struct dev *d = a.sec_has_src ? dev_by_ext(a.sec_src) : dev_by_nwk(n.src);
		const uint8_t *sender = a.sec_has_src ? a.sec_src : (d ? d->ext : n.sec_src);
		uint8_t save[ZB_FRAME_MAX];
		int plen = n.payload_len;
		bool ok;

		/* the keys this frame could be under: the device's, the default */
		memcpy(save, n.payload, plen);
		ok = !aps_decrypt(n.payload, plen, &a, dev_link_key(d), sender);
		if (!ok) {
			memcpy(n.payload, save, plen);
			aps_parse(n.payload, plen, &a);
			ok = !aps_decrypt(n.payload, plen, &a, zb_default_tc_link_key, sender);
		}
		if (!ok) {
			snprintf(o->what, sizeof(o->what), "Encrypted APS frame");
			snprintf(o->error, sizeof(o->error), "APS MIC check failed");
			return;
		}
	}
	{
		static const char *types[] = { "data", "command", "ack", "inter-PAN" };
		char sum[128];

		if (a.type == APS_DATA)
			snprintf(sum, sizeof(sum), "Data · ep %u → %u · cluster 0x%04x", a.src_ep, a.dst_ep, a.cluster);
		else
			snprintf(sum, sizeof(sum), "%s · counter %u", types[a.type], a.counter);
		layer_begin(f, "APS", sum);
		field(f, "Type", "%s", types[a.type]);
		if (a.type == APS_DATA) {
			field(f, "Endpoints", "%u → %u", a.src_ep, a.dst_ep);
			field(f, "Cluster", "0x%04x%s%s", a.cluster, zcl_cluster_name(a.cluster) ? " " : "",
			      zcl_cluster_name(a.cluster) ? zcl_cluster_name(a.cluster) : "");
			field(f, "Profile", "0x%04x", a.profile);
		}
		field(f, "Counter", "%u", a.counter);
		field(f, "Ack request", "%s", a.ack_req ? "yes" : "no");
		if (a.security)
			field(f, "Security", "%s, counter %u", key_name(a.key_id), a.sec_counter);
		layer_end(f);
	}
	if (a.type == APS_ACK) {
		snprintf(o->what, sizeof(o->what), "APS ack");
		return;
	}
	if (a.type == APS_CMD) {
		if (a.payload_len >= 1)
			snprintf(o->what, sizeof(o->what), "%s", aps_cmd_name(a.payload[0]));
		if (a.payload_len >= 2 && a.payload[0] == APS_TRANSPORT_KEY)
			snprintf(o->what + strlen(o->what), sizeof(o->what) - strlen(o->what), " · %s",
				 a.payload[1] == TK_NETWORK ? "network key" : a.payload[1] == TK_TC_LINK ? "link key" : "key");
		return;
	}
	if (a.type != APS_DATA)
		return;
	if (a.profile == PROFILE_ZDO && a.dst_ep == 0) {
		snprintf(o->layer, sizeof(o->layer), "ZDO");
		snprintf(o->what, sizeof(o->what), "%s", zdo_name(a.cluster));
		if (f->on) {
			char sum[128];

			snprintf(sum, sizeof(sum), "%s", zdo_name(a.cluster));
			layer_begin(f, "ZDO", sum);
			if (a.payload_len >= 1)
				field(f, "Sequence", "%u", a.payload[0]);
			if ((a.cluster & 0x8000) && a.payload_len >= 2)
				field(f, "Status", "0x%02x", a.payload[1]);
			layer_end(f);
		}
		return;
	}
	{
		struct zcl_hdr h;
		const char *cn = zcl_cluster_name(a.cluster);
		char extra[48] = "";

		snprintf(o->layer, sizeof(o->layer), "ZCL");
		if (zcl_parse(a.payload, a.payload_len, &h)) {
			snprintf(o->what, sizeof(o->what), "Malformed ZCL frame");
			return;
		}
		if (!(h.fc & ZCL_SPECIFIC) && (h.cmd == ZCL_REPORT || h.cmd == ZCL_READ_RSP))
			first_attr(extra, sizeof(extra), a.cluster, a.payload + h.len, a.payload_len - h.len,
				   h.cmd == ZCL_READ_RSP);
		if (!(h.fc & ZCL_SPECIFIC) && h.cmd == ZCL_DEFAULT_RSP && a.payload_len - h.len >= 2)
			snprintf(extra, sizeof(extra), " · %s", a.payload[h.len + 1] ? "error" : "OK");
		if (cn)
			snprintf(o->what, sizeof(o->what), "%s · %s%s", cn, zcl_cmd_name(a.cluster, &h), extra);
		else
			snprintf(o->what, sizeof(o->what), "0x%04x · %s%s", a.cluster, zcl_cmd_name(a.cluster, &h), extra);
		if (f->on) {
			layer_begin(f, "ZCL", o->what);
			field(f, "Frame type", "%s", h.fc & ZCL_SPECIFIC ? "cluster specific" : "global");
			field(f, "Direction", "%s", h.fc & ZCL_TO_CLIENT ? "server → client" : "client → server");
			field(f, "Default response", "%s", h.fc & ZCL_NO_DEFAULT_RSP ? "not wanted" : "wanted");
			if (h.fc & ZCL_MANUF)
				field(f, "Manufacturer", "0x%04x", h.manuf);
			field(f, "Sequence", "0x%02x", h.tsn);
			field(f, "Command", "0x%02x %s", h.cmd, zcl_cmd_name(a.cluster, &h));
			if (a.payload_len > h.len) {
				char hex[3 * 24 + 1] = "";
				int k;

				for (k = h.len; k < a.payload_len && k - h.len < 24; k++)
					snprintf(hex + strlen(hex), sizeof(hex) - strlen(hex), "%02x ", a.payload[k]);
				field(f, "Payload", "%s%s", hex, k < a.payload_len ? "…" : "");
			}
			layer_end(f);
		}
	}
}

static const char *tx_status_name(int s)
{
	switch (s) {
	case -1: return "pending";
	case ZB_TX_OK: return "sent";
	case ZB_TX_NO_ACK: return "no ack";
	case ZB_TX_CCA_BUSY: return "channel busy";
	case ZB_TX_ABORTED: return "aborted";
	case ZB_TX_EXPIRED: return "not polled for";
	case ZB_TX_QUEUE_FULL: return "queue full";
	}
	return "failed";
}

static void entry_json(struct jbuf *b, const struct entry *e, bool full)
{
	struct decoded o;
	struct field_list f = { b, false };
	struct tm tm;
	char ts[16], s[8];

	jb_obj(b, NULL);
	jb_int(b, "id", e->id);
	jb_num(b, "t", (e->ms - start_ms) / 1000.0);
	localtime_r(&e->tv.tv_sec, &tm);
	snprintf(ts, sizeof(ts), "%02d:%02d:%02d.%03d", tm.tm_hour, tm.tm_min, tm.tm_sec, (int)(e->tv.tv_usec / 1000));
	jb_str(b, "time", ts);
	jb_str(b, "dir", e->dir == DIR_RX ? "rx" : "tx");
	if (e->dir == DIR_RX) {
		jb_int(b, "rssi", e->rssi);
		jb_int(b, "lqi", e->lqi);
	} else {
		jb_str(b, "status", tx_status_name(e->status));
	}
	jb_int(b, "len", e->len);
	jb_int(b, "channel", e->channel);
	if (full) {
		/* the layers first, then the summary from the same pass */
		f.on = true;
		jb_arr(b, "layers");
		decode(e, &o, &f);
		jb_end_arr(b);
		jb_hex(b, "raw", e->raw, e->len);
	} else {
		decode(e, &o, &f);
	}
	if (pan_of(e, s))
		jb_str(b, "pan", s);
	jb_bool(b, "foreign", foreign);
	jb_str(b, "from", o.from);
	jb_str(b, "to", o.to);
	jb_str(b, "layer", o.layer);
	jb_str(b, "what", o.what);
	if (o.error[0])
		jb_str(b, "error", o.error);
	else if (e->dir == DIR_TX && e->status > 0)
		jb_str(b, "error", tx_status_name(e->status));
	jb_end_obj(b);
}

static void emit(const struct entry *e)
{
	struct jbuf b;

	if (!api_wants(EV_FRAME))
		return;
	jb_init(&b);
	entry_json(&b, e, false);
	/* api_event wants the members without the braces around them */
	if (!b.oom && b.len >= 2) {
		struct jbuf inner = { .buf = b.buf + 1, .len = b.len - 2 };

		b.buf[b.len - 1] = 0;
		api_event(EV_FRAME, "frame", &inner);
	}
	jb_free(&b);
}

static void pcap_write(const struct entry *e)
{
	uint32_t rec[4];

	if (!cap)
		return;
	rec[0] = e->tv.tv_sec;
	rec[1] = e->tv.tv_usec;
	rec[2] = rec[3] = e->len;
	fwrite(rec, sizeof(rec), 1, cap);
	fwrite(e->raw, e->len, 1, cap);
	fflush(cap);
}

void traffic_add(int dir, const uint8_t *f, int len, int8_t rssi, uint8_t lqi, int seq)
{
	struct entry *e = &ring[next_id % RING];

	if (!start_ms)
		start_ms = now_ms();
	if (len > ZB_FRAME_MAX)
		len = ZB_FRAME_MAX;
	e->id = next_id++;
	e->ms = now_ms();
	gettimeofday(&e->tv, NULL);
	e->dir = dir;
	e->channel = radio_channel();
	e->rssi = rssi;
	e->lqi = lqi;
	e->seq = dir == DIR_TX ? seq : -1;
	e->status = dir == DIR_TX ? -1 : 0;
	e->len = len;
	memcpy(e->raw, f, len);
	pcap_write(e);
	emit(e);
}

void traffic_tx_status(uint8_t seq, uint8_t status)
{
	/* the newest TX with that seq */
	for (int i = 0; i < RING; i++) {
		struct entry *e = &ring[(next_id - 1 - i + RING) % RING];

		if (!e->id)
			break;
		if (e->dir == DIR_TX && e->seq == seq && e->status == -1) {
			e->status = status;
			e->seq = -1;
			if (status != ZB_TX_OK)
				emit(e);
			return;
		}
	}
}

void traffic_json_list(struct jbuf *b, int count, uint32_t since)
{
	uint32_t first;

	if (count < 1)
		count = 1;
	if (count > RING)
		count = RING;
	first = next_id > (uint32_t)count ? next_id - count : 1;
	if (since && since + 1 > first)
		first = since + 1;
	if (next_id > RING && first < next_id - RING)
		first = next_id - RING;
	jb_arr(b, NULL);
	for (uint32_t id = first; id < next_id; id++)
		entry_json(b, &ring[id % RING], false);
	jb_end_arr(b);
}

int traffic_json_frame(struct jbuf *b, uint32_t id)
{
	const struct entry *e = &ring[id % RING];

	if (!id || e->id != id)
		return -1;
	entry_json(b, e, true);
	return 0;
}

int traffic_capture(const char *path)
{
	static const uint32_t hdr[6] = { 0xa1b2c3d4, 0x00040002, 0, 0, 256, 230 };

	if (cap) {
		fclose(cap);
		cap = NULL;
	}
	if (!path)
		return 0;
	if (!(cap = fopen(path, "wb")))
		return -1;
	fwrite(hdr, sizeof(hdr), 1, cap);
	fflush(cap);
	return 0;
}
