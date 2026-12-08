/* SPDX-License-Identifier: MIT */
/*
 * sniff.c — finding Zigbee networks and devices without knowing them, and
 * listening to a channel.
 *
 * Discover: on each channel in turn the radio listens to everything
 * (promiscuous, no acks) and sends a beacon request twice; routers and
 * coordinators of every network there answer with a beacon. What the
 * beacons and the other frames heard say goes into a list of networks
 * (channel and PAN) and their devices: the short address from the MAC
 * header, the IEEE address from the NWK auxiliary header (in the clear,
 * also when the payload is encrypted), the signal, and a guess at the role
 * from what a device sends. Listen: one channel, every frame into the
 * traffic view, for a time; the list learns from it too.
 *
 * Meanwhile the badge's own network pauses: zigbeed sends nothing of its
 * own and handles nothing for it, and the radio comes back to its channel
 * and filter afterwards.
 */
#include <stdio.h>
#include <string.h>

#include "../esp_zb_proto.h"
#include "zigbeed.h"

#define MAX_NETS	16
#define MAX_SEEN	96

enum { ROLE_COORD = 1, ROLE_ROUTER = 2, ROLE_END = 4 };

struct snet {
	bool used, beacon, permit, router_cap, ed_cap;
	uint8_t channel, profile, version, depth;
	uint16_t pan;
	uint8_t ext_pan[8];
	int8_t rssi;
	uint8_t lqi;
	uint32_t frames, encrypted;
	int64_t last;
};

struct sdev {
	bool used, ext_known;
	uint8_t net;
	uint16_t nwk;			/* 0xffff: not known */
	uint8_t ext[8];
	uint8_t role;
	int8_t rssi;
	uint8_t lqi;
	uint32_t frames;
	int64_t last;
};

static struct snet nets[MAX_NETS];
static struct sdev seen[MAX_SEEN];

static int mode = SNIFF_OFF;
static uint8_t channel;
static uint32_t channels;		/* discover: the ones to visit */
static int dwell_ms, step_index, steps;
static int64_t step_end, second_request, listen_until;
static bool sending;
static int64_t finished;

int sniff_mode(void)
{
	return mode;
}

int radio_channel(void)
{
	return mode ? channel : net.channel;
}

bool sniff_may_send(void)
{
	return !mode || sending;
}

/* ---- what is heard -------------------------------------------------------------- */

static struct snet *net_for(uint8_t ch, uint16_t pan)
{
	struct snet *free_ = NULL, *oldest = NULL;

	for (int i = 0; i < MAX_NETS; i++) {
		if (nets[i].used && nets[i].channel == ch && nets[i].pan == pan)
			return &nets[i];
		if (!nets[i].used && !free_)
			free_ = &nets[i];
		if (nets[i].used && (!oldest || nets[i].last < oldest->last))
			oldest = &nets[i];
	}
	if (!free_) {
		/* the quietest goes, with its devices */
		for (int i = 0; i < MAX_SEEN; i++)
			if (seen[i].used && seen[i].net == oldest - nets)
				seen[i].used = false;
		free_ = oldest;
	}
	memset(free_, 0, sizeof(*free_));
	free_->used = true;
	free_->channel = ch;
	free_->pan = pan;
	return free_;
}

static struct sdev *dev_for(struct snet *n, uint16_t nwk, const uint8_t *ext)
{
	int ni = n - nets;
	struct sdev *free_ = NULL, *oldest = NULL, *by_ext = NULL;

	for (int i = 0; i < MAX_SEEN; i++) {
		struct sdev *d = &seen[i];

		if (!d->used) {
			if (!free_)
				free_ = d;
			continue;
		}
		if (d->net != ni) {
			if (!oldest || d->last < oldest->last)
				oldest = d;
			continue;
		}
		if (nwk != 0xffff && d->nwk == nwk)
			return d;
		if (ext && d->ext_known && !memcmp(d->ext, ext, 8))
			by_ext = d;
		if (!oldest || d->last < oldest->last)
			oldest = d;
	}
	if (by_ext) {
		if (nwk != 0xffff)
			by_ext->nwk = nwk;
		return by_ext;
	}
	if (!free_)
		free_ = oldest;
	memset(free_, 0, sizeof(*free_));
	free_->used = true;
	free_->net = ni;
	free_->nwk = nwk;
	if (ext) {
		memcpy(free_->ext, ext, 8);
		free_->ext_known = true;
	}
	return free_;
}

static void heard(struct sdev *d, int8_t rssi, uint8_t lqi, int64_t now)
{
	d->rssi = rssi;
	d->lqi = lqi;
	d->frames++;
	d->last = now;
}

static void take_ext(struct sdev *d, const uint8_t ext[8])
{
	static const uint8_t none[8];

	if (memcmp(ext, none, 8)) {
		memcpy(d->ext, ext, 8);
		d->ext_known = true;
	}
}

void sniff_rx(const uint8_t *f, int len, int8_t rssi, uint8_t lqi)
{
	struct mac_frame m;
	struct nwk_frame n;
	struct snet *sn;
	struct sdev *d = NULL;
	uint8_t buf[ZB_FRAME_MAX];
	uint16_t pan;
	int64_t now = now_ms();

	if (!mode || mac_parse(f, len, &m) || m.type == MAC_ACK)
		return;
	pan = m.dst_mode ? m.dst_pan : m.src_pan;
	if (m.type == MAC_CMD && m.payload_len >= 1 && m.payload[0] == MAC_BEACON_REQ)
		return;		/* someone looking, as we do: no network in it */
	if (!m.dst_mode && !m.src_mode)
		return;
	if (pan == 0xffff && m.src_mode)
		pan = m.src_pan;
	if (pan == 0xffff)
		return;		/* a joining device's request: no network yet */
	sn = net_for(channel, pan);
	sn->rssi = rssi;
	sn->lqi = lqi;
	sn->frames++;
	sn->last = now;
	if (m.src_mode == ADDR_SHORT)
		d = dev_for(sn, m.src_short, NULL);
	else if (m.src_mode == ADDR_LONG)
		d = dev_for(sn, 0xffff, m.src_ext);
	if (d)
		heard(d, rssi, lqi, now);

	if (m.type == MAC_BEACON) {
		/* superframe spec, GTS, pending addresses, then Zigbee's payload */
		const uint8_t *p = m.payload;

		sn->beacon = true;
		if (m.payload_len >= 2) {
			sn->permit = p[1] & 0x80;
			if (d)
				d->role |= (p[1] & 0x40) ? ROLE_COORD : ROLE_ROUTER;
		}
		if (m.payload_len >= 4 + 11 && p[4] == 0x00) {
			sn->profile = p[5] & 0x0f;
			sn->version = p[5] >> 4;
			sn->router_cap = p[6] & 0x04;
			sn->depth = (p[6] >> 3) & 0x0f;
			sn->ed_cap = p[6] & 0x80;
			memcpy(sn->ext_pan, p + 7, 8);
		}
		return;
	}
	if (m.type == MAC_CMD) {
		if (d && m.payload_len >= 1 && m.payload[0] == MAC_DATA_REQ)
			d->role |= ROLE_END;	/* it polls: it sleeps */
		return;
	}
	if (m.type != MAC_DATA)
		return;
	memcpy(buf, m.payload, m.payload_len);
	if (nwk_parse(buf, m.payload_len, &n))
		return;
	if (n.security) {
		sn->encrypted++;
		/* the auxiliary header names the last hop, which is the MAC sender */
		if (d && m.src_mode == ADDR_SHORT)
			take_ext(d, n.sec_src);
	}
	if (n.src == 0x0000 || (d && d->nwk == 0x0000))
		dev_for(sn, 0x0000, NULL)->role |= ROLE_COORD;
	/* a hop that passes on someone else's frame routes */
	if (d && m.src_mode == ADDR_SHORT && n.src != m.src_short)
		d->role |= ROLE_ROUTER;
	/* a link status: a command to all routers, one hop */
	if (d && n.type == NWK_CMD && n.dst == NWK_BCAST_ROUTERS && n.radius == 1)
		d->role |= ROLE_ROUTER;
	if (n.src < 0xfff8 && n.src != (m.src_mode == ADDR_SHORT ? m.src_short : 0xffff)) {
		struct sdev *o = dev_for(sn, n.src, n.has_src_ext ? n.src_ext : NULL);

		o->last = now;
		o->frames++;
	} else if (d && n.has_src_ext) {
		take_ext(d, n.src_ext);
	}
	if (n.dst < 0xfff8 && n.has_dst_ext)
		take_ext(dev_for(sn, n.dst, NULL), n.dst_ext);
}

/* ---- the radio ------------------------------------------------------------------ */

static void tune(uint8_t ch)
{
	struct zb_config c = { 0 };

	channel = ch;
	c.channel = ch;
	c.tx_power_dbm = net.power;
	c.pan_id = 0xffff;
	c.short_addr = 0xfffe;
	c.flags = ZB_CFG_PROMISC;
	memcpy(c.ext_addr, net.c6_ext, 8);
	radio_cmd(ZB_CMD_CONFIG, &c, sizeof(c));
	radio_cmd(ZB_CMD_ENABLE, NULL, 0);
}

void sniff_radio(void)
{
	if (mode)
		tune(channel);
}

static void beacon_request(void)
{
	struct mac_frame m = { 0 };
	uint8_t out[ZB_FRAME_MAX], cmd = MAC_BEACON_REQ;
	int n;

	m.type = MAC_CMD;
	m.dst_mode = ADDR_SHORT;
	m.dst_pan = 0xffff;
	m.dst_short = 0xffff;
	m.seq = net.mac_seq++;
	n = mac_build(out, &m, &cmd, 1);
	if (n > 0) {
		sending = true;
		radio_tx(out, n, true, false, 0, NULL);
		sending = false;
	}
}

static void back_to_network(const char *why)
{
	mode = SNIFF_OFF;
	finished = now_ms();
	radio_configure();
	logf_("%s; back on channel %d", why, net.channel);
	ev_network();
}

static void next_channel(void)
{
	while (++step_index < 16 && !(channels & (1u << (11 + step_index))))
		;
	if (step_index >= 16) {
		back_to_network("discovery done");
		return;
	}
	tune(11 + step_index);
	beacon_request();
	step_end = now_ms() + dwell_ms;
	second_request = now_ms() + dwell_ms / 2;
}

int sniff_discover(int dwell, uint32_t mask)
{
	if (!net_up())
		return -1;
	memset(nets, 0, sizeof(nets));
	memset(seen, 0, sizeof(seen));
	mode = SNIFF_DISCOVER;
	dwell_ms = dwell;
	channels = mask & 0x07fff800u;
	steps = __builtin_popcount(channels);
	step_index = -1;
	logf_("discovering on %d channels, %d ms each", steps, dwell);
	next_channel();
	ev_network();
	return 0;
}

int sniff_listen(int ch, int seconds)
{
	if (!net_up())
		return -1;
	if (mode == SNIFF_LISTEN && ch == channel) {
		listen_until = now_ms() + seconds * 1000LL;
		return 0;
	}
	mode = SNIFF_LISTEN;
	listen_until = now_ms() + seconds * 1000LL;
	tune(ch);
	logf_("listening on channel %d for %d s", ch, seconds);
	ev_network();
	return 0;
}

void sniff_stop(void)
{
	if (mode)
		back_to_network(mode == SNIFF_LISTEN ? "listening stopped" : "discovery stopped");
}

void sniff_tick(void)
{
	int64_t now = now_ms();

	if (mode == SNIFF_DISCOVER) {
		if (second_request && now >= second_request) {
			second_request = 0;
			beacon_request();
		}
		if (now >= step_end)
			next_channel();
	} else if (mode == SNIFF_LISTEN && now >= listen_until) {
		back_to_network("listening ended");
	}
}

/* ---- the list for clients ------------------------------------------------------------ */

/* The maker of a device's radio chip or of the device, from the top of its
 * IEEE address (IEEE's register of OUIs); NULL when not in this list. */
static const char *vendor(const uint8_t ext[8])
{
	static const struct { uint8_t oui[3]; const char *name; } ouis[] = {
		{ { 0x00, 0x17, 0x88 }, "Philips Hue" },
		{ { 0x00, 0x15, 0x8d }, "Xiaomi (Lumi)" },
		{ { 0x54, 0xef, 0x44 }, "Xiaomi (Lumi)" },
		{ { 0x00, 0x12, 0x4b }, "Texas Instruments" },
		{ { 0x00, 0x0d, 0x6f }, "Silicon Labs" },
		{ { 0x00, 0x0b, 0x57 }, "Silicon Labs" },
		{ { 0xec, 0x1b, 0xbd }, "Silicon Labs" },
		{ { 0x84, 0x2e, 0x14 }, "Silicon Labs" },
		{ { 0x68, 0x0a, 0xe2 }, "Silicon Labs" },
		{ { 0x90, 0xfd, 0x9f }, "Silicon Labs" },
		{ { 0xcc, 0x86, 0xec }, "Silicon Labs" },
		{ { 0x58, 0x8e, 0x81 }, "Silicon Labs" },
		{ { 0x00, 0x1f, 0xee }, "ubisys" },
		{ { 0x28, 0x6d, 0x97 }, "SmartThings" },
		{ { 0x24, 0xfd, 0x5b }, "SmartThings" },
	};

	for (unsigned i = 0; i < sizeof(ouis) / sizeof(ouis[0]); i++)
		if (ext[7] == ouis[i].oui[0] && ext[6] == ouis[i].oui[1] && ext[5] == ouis[i].oui[2])
			return ouis[i].name;
	return NULL;
}

static const char *role_name(uint8_t r)
{
	if (r & ROLE_COORD)
		return "coordinator";
	if (r & ROLE_ROUTER)
		return "router";
	if (r & ROLE_END)
		return "end device";
	return NULL;
}

static void dev_json_seen(struct jbuf *b, const struct sdev *d, int64_t now)
{
	char s[24];
	const char *v;

	jb_obj(b, NULL);
	if (d->nwk != 0xffff) {
		snprintf(s, sizeof(s), "0x%04x", d->nwk);
		jb_str(b, "nwk", s);
	} else {
		jb_null(b, "nwk");
	}
	if (d->ext_known) {
		ext_str(d->ext, s);
		jb_str(b, "ieee", s);
	} else {
		jb_null(b, "ieee");
	}
	if (d->ext_known && (v = vendor(d->ext)))
		jb_str(b, "vendor", v);
	else
		jb_null(b, "vendor");
	if ((v = role_name(d->role)))
		jb_str(b, "role", v);
	else
		jb_null(b, "role");
	if (d->frames && d->rssi) {
		jb_int(b, "rssi", d->rssi);
		jb_int(b, "lqi", d->lqi);
	}
	jb_int(b, "frames", d->frames);
	jb_int(b, "seen", (now - d->last) / 1000);
	jb_end_obj(b);
}

void sniff_json(struct jbuf *b)
{
	static const char *modes[] = { "off", "discover", "listen" };
	int64_t now = now_ms();
	int order[MAX_NETS], n = 0;
	char s[24];

	jb_obj(b, NULL);
	jb_str(b, "mode", modes[mode]);
	if (mode)
		jb_int(b, "channel", channel);
	if (mode == SNIFF_DISCOVER) {
		int done = 0;

		for (int i = 0; i < step_index && i < 16; i++)
			if (channels & (1u << (11 + i)))
				done++;
		jb_int(b, "step", done);
		jb_int(b, "steps", steps);
	}
	if (mode == SNIFF_LISTEN)
		jb_int(b, "seconds_left", (listen_until - now + 999) / 1000);
	if (finished)
		jb_int(b, "finished", (now - finished) / 1000);
	/* by channel, then PAN */
	for (int i = 0; i < MAX_NETS; i++) {
		int k = n;

		if (!nets[i].used)
			continue;
		while (k > 0 && (nets[order[k - 1]].channel > nets[i].channel ||
				 (nets[order[k - 1]].channel == nets[i].channel && nets[order[k - 1]].pan > nets[i].pan))) {
			order[k] = order[k - 1];
			k--;
		}
		order[k] = i;
		n++;
	}
	jb_arr(b, "networks");
	for (int j = 0; j < n; j++) {
		const struct snet *sn = &nets[order[j]];

		jb_obj(b, NULL);
		jb_int(b, "channel", sn->channel);
		snprintf(s, sizeof(s), "0x%04x", sn->pan);
		jb_str(b, "pan", s);
		jb_bool(b, "ours", net.formed && sn->channel == net.channel && sn->pan == net.pan);
		jb_bool(b, "beacon", sn->beacon);
		if (sn->beacon) {
			jb_bool(b, "open", sn->permit);
			ext_str(sn->ext_pan, s);
			jb_str(b, "ext_pan", s);
			jb_int(b, "stack_profile", sn->profile);
			jb_bool(b, "router_capacity", sn->router_cap);
			jb_bool(b, "end_device_capacity", sn->ed_cap);
		}
		jb_int(b, "rssi", sn->rssi);
		jb_int(b, "lqi", sn->lqi);
		jb_int(b, "frames", sn->frames);
		jb_int(b, "encrypted", sn->encrypted);
		jb_int(b, "seen", (now - sn->last) / 1000);
		jb_arr(b, "devices");
		for (int i = 0; i < MAX_SEEN; i++)
			if (seen[i].used && seen[i].net == order[j])
				dev_json_seen(b, &seen[i], now);
		jb_end_arr(b);
		jb_end_obj(b);
	}
	jb_end_arr(b);
	jb_end_obj(b);
}
