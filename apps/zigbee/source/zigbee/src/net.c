/* SPDX-License-Identifier: MIT */
/*
 * net.c — the Zigbee stack of zigbeed: a coordinator and trust centre.
 *
 * MAC: beacons, association (the response always indirect: the C6 keeps it
 * until the device polls). NWK: security with the network key, source
 * routes from route records, many-to-one route requests, link status,
 * leave, rejoin, end device timeout. APS: acks and retries, the trust
 * centre's commands (transport key, request key, verify key, update device,
 * tunnel). ZDO: answers about ourselves, and the interview of a new device.
 * ZCL: reports, read and write, commands.
 *
 * Not done: relaying other devices' frames (the coordinator does not route
 * for others), fragmentation, groups, install codes, Green Power.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../esp_zb_proto.h"
#include "zcrypt.h"
#include "zcl.h"
#include "zigbeed.h"

#define RADIUS		30
#define MAC_HDR_DATA	9	/* FC, seq, PAN, two short addresses */
#define NWK_MAX		(ZB_FRAME_MAX - MAC_HDR_DATA)
#define APS_RETRIES	3
#define NBR_FRESH_MS	(5 * 60 * 1000)

/* nwk_send flags */
#define NS_NOSEC	(1 << 0)
#define NS_RADIUS1	(1 << 1)
#define NS_SRC_EXT	(1 << 2)

struct nbr {
	uint16_t nwk;
	int8_t rssi;
	uint8_t lqi;
	int64_t last;
	bool router;
	uint8_t out_cost;
};

struct apsq {
	bool used;
	uint16_t dst;
	uint8_t counter;
	uint8_t buf[NWK_MAX];
	int len;
	unsigned nflags;
	int tries;
	int64_t next;
	bool sleepy;
};

enum { RT_NONE, RT_ASSOC };

struct rtx {
	bool used;
	uint8_t seq, kind;
	uint8_t ext[8];
};

static struct nbr nbrs[MAX_NBRS];
static struct apsq apsq[MAX_APSQ];
static struct rtx rtx[MAX_RTX];
static struct { uint16_t src; uint8_t seq; int64_t when; } bcasts[32];
static int bcast_next;

static enum { S_STATUS, S_SCAN, S_UP } state = S_STATUS;
static int form_channel;
static int64_t next_link_status, next_mtorr, mtorr_soon, permit_announced;
static bool permit_was_open;

static void dev_step_done(struct dev *d);

/* ---- helpers ----------------------------------------------------------------- */

static bool permit_open(void)
{
	return net.permit_until > now_ms();
}

static uint8_t lqi_cost(uint8_t lqi)
{
	if (lqi >= 200)
		return 1;
	if (lqi >= 150)
		return 3;
	if (lqi >= 100)
		return 5;
	return 7;
}

static struct nbr *nbr_get(uint16_t nwk, bool create)
{
	struct nbr *oldest = &nbrs[0];

	for (int i = 0; i < MAX_NBRS; i++) {
		if (nbrs[i].last && nbrs[i].nwk == nwk)
			return &nbrs[i];
		if (nbrs[i].last < oldest->last)
			oldest = &nbrs[i];
	}
	if (!create)
		return NULL;
	memset(oldest, 0, sizeof(*oldest));
	oldest->nwk = nwk;
	return oldest;
}

static bool nbr_fresh(uint16_t nwk)
{
	struct nbr *n = nbr_get(nwk, false);

	return n && now_ms() - n->last < NBR_FRESH_MS;
}

static void ev_device(const char *what, const struct dev *d)
{
	struct jbuf b;

	if (!api_wants(EV_DEVICE))
		return;
	jb_init(&b);
	jb_str(&b, "what", what);
	dev_json(&b, "device", d, false);
	api_event(EV_DEVICE, "device", &b);
	jb_free(&b);
}

void ev_network(void)
{
	struct jbuf b;

	if (!api_wants(EV_NETWORK))
		return;
	jb_init(&b);
	jb_int(&b, "permit_join", permit_open() ? (net.permit_until - now_ms() + 999) / 1000 : 0);
	jb_int(&b, "channel", net.channel);
	jb_str(&b, "radio_mode", sniff_mode() == SNIFF_DISCOVER ? "discover" : sniff_mode() ? "listen" : "network");
	jb_int(&b, "radio_channel", radio_channel());
	api_event(EV_NETWORK, "network", &b);
	jb_free(&b);
}

/* ---- sending ----------------------------------------------------------------- */

static int mac_send(uint16_t mac_dst, const uint8_t *payload, int len, bool indirect)
{
	struct mac_frame m = { 0 };
	uint8_t out[ZB_FRAME_MAX], dst[2];
	int n;

	m.type = MAC_DATA;
	m.ack_req = mac_dst != 0xffff;
	m.panid_comp = true;
	m.dst_mode = ADDR_SHORT;
	m.src_mode = ADDR_SHORT;
	m.dst_pan = net.pan;
	m.dst_short = mac_dst;
	m.src_short = 0x0000;
	m.seq = net.mac_seq++;
	n = mac_build(out, &m, payload, len);
	if (n < 0)
		return -1;
	put16(dst, mac_dst);
	return radio_tx(out, n, true, indirect, ZB_ADDR_SHORT, dst);
}

struct route {
	uint16_t mac_dst;
	bool indirect;
	uint8_t nrelay;
	uint16_t relays[NWK_MAX_RELAYS];
};

static void route_for(uint16_t dst, struct route *r)
{
	struct dev *d = dev_by_nwk(dst);

	memset(r, 0, sizeof(*r));
	r->mac_dst = dst;
	if (dst >= 0xfff8) {
		r->mac_dst = 0xffff;
		return;
	}
	if (d && d->parent == 0x0000) {
		r->indirect = dev_sleepy(d);
		return;
	}
	if (nbr_fresh(dst))
		return;
	if (d && d->nrelay) {
		r->nrelay = d->nrelay;
		memcpy(r->relays, d->relays, sizeof(r->relays));
		r->mac_dst = d->relays[d->nrelay - 1];
		return;
	}
	if (d && d->parent != 0xffff) {
		r->nrelay = 1;
		r->relays[0] = d->parent;
		r->mac_dst = d->parent;
		return;
	}
	/* no route known: try it directly, and ask for routes */
	if (!mtorr_soon)
		mtorr_soon = now_ms() + 200;
}

static int nwk_send(uint16_t dst, uint8_t type, const uint8_t *payload, int len, unsigned flags)
{
	struct nwk_frame n = { 0 };
	struct route r;
	uint8_t buf[NWK_MAX];
	int l;

	route_for(dst, &r);
	n.type = type;
	n.version = 2;
	n.security = !(flags & NS_NOSEC);
	n.dst = dst;
	n.src = 0x0000;
	n.radius = (flags & NS_RADIUS1) ? 1 : RADIUS;
	n.seq = net.nwk_seq++;
	if (r.nrelay) {
		n.source_route = true;
		n.relay_count = r.nrelay;
		n.relay_index = r.nrelay - 1;
		memcpy(n.relays, r.relays, sizeof(n.relays));
	}
	if (flags & NS_SRC_EXT) {
		n.has_src_ext = true;
		memcpy(n.src_ext, net.ext, 8);
	}
	if (n.security) {
		n.counter = net.nwk_counter++;
		memcpy(n.sec_src, net.ext, 8);
		n.key_seq = net.key_seq;
	}
	l = nwk_build(buf, sizeof(buf), &n, payload, len, net.key);
	if (l < 0) {
		logf_("frame for 0x%04x too long", dst);
		return -1;
	}
	return mac_send(r.mac_dst, buf, l, r.indirect);
}

static void apsq_add(uint16_t dst, uint8_t counter, const uint8_t *buf, int len, unsigned nflags)
{
	struct dev *d = dev_by_nwk(dst);

	for (int i = 0; i < MAX_APSQ; i++) {
		struct apsq *q = &apsq[i];

		if (q->used)
			continue;
		q->used = true;
		q->dst = dst;
		q->counter = counter;
		memcpy(q->buf, buf, len);
		q->len = len;
		q->nflags = nflags;
		q->tries = 1;
		q->sleepy = d && dev_sleepy(d);
		/* a sleeping device answers after its next poll */
		q->next = now_ms() + (q->sleepy ? 9000 : 1600);
		return;
	}
}

/* Sends an APS frame; with a->ack_req it is sent again until acked. key: for
 * APS security, as aps_build takes it. */
static int aps_send(uint16_t dst, struct aps_frame *a, const uint8_t *payload, int len,
		    const uint8_t *key, unsigned nflags)
{
	uint8_t buf[NWK_MAX];
	int l;

	a->counter = net.aps_seq++;
	if (a->security) {
		a->sec_counter = net.aps_counter++;
		memcpy(a->sec_src, net.ext, 8);
	}
	l = aps_build(buf, sizeof(buf) - 30, a, payload, len, key);
	if (l < 0)
		return -1;
	if (a->ack_req && dst < 0xfff8)
		apsq_add(dst, a->counter, buf, l, nflags);
	return nwk_send(dst, NWK_DATA, buf, l, nflags);
}

static int aps_data(uint16_t dst, uint8_t dst_ep, uint16_t cluster, uint16_t profile, uint8_t src_ep,
		    const uint8_t *payload, int len, bool ack)
{
	struct aps_frame a = { 0 };

	a.type = APS_DATA;
	a.delivery = dst >= 0xfff8 ? APS_BROADCAST : APS_UNICAST;
	a.ack_req = ack && dst < 0xfff8;
	a.dst_ep = dst_ep;
	a.cluster = cluster;
	a.profile = profile;
	a.src_ep = src_ep;
	return aps_send(dst, &a, payload, len, NULL, 0);
}

int zcl_send(struct dev *d, uint8_t ep, uint16_t cluster, uint8_t fc, uint16_t manuf, uint8_t cmd,
	     const uint8_t *payload, int len, int txn)
{
	uint8_t buf[100];
	uint8_t tsn = net.zcl_tsn++;
	int n = zcl_build_hdr(buf, fc, manuf, tsn, cmd);

	if (len + n > (int)sizeof(buf))
		return -1;
	memcpy(buf + n, payload, len);
	if (txn >= 0) {
		txns[txn].nwk = d->nwk;
		txns[txn].tsn = tsn;
		txns[txn].cluster = cluster;
		txns[txn].cmd = cmd;
	}
	if (aps_data(d->nwk, ep, cluster, PROFILE_HA, OUR_EP, buf, n + len, true) < 0)
		return -1;
	return tsn;
}

int zdo_send(struct dev *d, uint16_t cluster, const uint8_t *payload, int len, int txn)
{
	uint8_t buf[100];
	uint8_t tsn = net.zdo_tsn++;

	if (len + 1 > (int)sizeof(buf))
		return -1;
	buf[0] = tsn;
	memcpy(buf + 1, payload, len);
	if (txn >= 0) {
		txns[txn].nwk = d->nwk;
		txns[txn].tsn = tsn;
		txns[txn].cluster = cluster | 0x8000;
	}
	if (aps_data(d->nwk, 0, cluster, PROFILE_ZDO, 0, buf, len + 1, true) < 0)
		return -1;
	return tsn;
}

static void zdo_reply(uint16_t dst, uint16_t cluster, uint8_t tsn, const uint8_t *payload, int len)
{
	uint8_t buf[100];

	buf[0] = tsn;
	memcpy(buf + 1, payload, len);
	aps_data(dst, 0, cluster, PROFILE_ZDO, 0, buf, len + 1, false);
}

static void aps_ack(uint16_t dst, const struct aps_frame *in)
{
	struct aps_frame a = { 0 };
	uint8_t buf[16];
	int l;

	a.type = APS_ACK;
	if (in->type == APS_CMD) {
		a.ack_format = true;
	} else {
		a.dst_ep = in->src_ep;
		a.src_ep = in->dst_ep;
		a.cluster = in->cluster;
		a.profile = in->profile;
	}
	a.counter = in->counter;
	l = aps_build(buf, sizeof(buf), &a, NULL, 0, NULL);
	nwk_send(dst, NWK_DATA, buf, l, 0);
}

/* ---- the trust centre -------------------------------------------------------- */

/* The network key for d: directly (our child), or tunnelled through the
 * router it joined through. */
static void send_network_key(struct dev *d, uint16_t parent)
{
	uint8_t p[35], inner[NWK_MAX];
	struct aps_frame a = { 0 };
	int l;

	p[0] = APS_TRANSPORT_KEY;
	p[1] = TK_NETWORK;
	memcpy(p + 2, net.key, 16);
	p[18] = net.key_seq;
	memcpy(p + 19, d->ext, 8);
	memcpy(p + 27, net.ext, 8);
	a.type = APS_CMD;
	a.security = true;
	a.key_id = KEY_TRANSPORT;
	if (parent == 0x0000 || parent == 0xffff) {
		aps_send(d->nwk, &a, p, sizeof(p), dev_link_key(d), NS_NOSEC);
		return;
	}
	/* the tunnel: the router passes the inner APS frame on, unsecured at NWK */
	a.counter = net.aps_seq++;
	a.sec_counter = net.aps_counter++;
	memcpy(a.sec_src, net.ext, 8);
	inner[0] = APS_TUNNEL;
	memcpy(inner + 1, d->ext, 8);
	l = aps_build(inner + 9, sizeof(inner) - 9 - 40, &a, p, sizeof(p), dev_link_key(d));
	if (l < 0)
		return;
	{
		struct aps_frame t = { 0 };

		t.type = APS_CMD;
		aps_send(parent, &t, inner, 9 + l, NULL, 0);
	}
}

static void on_request_key(struct dev *d, const uint8_t *p, int len)
{
	uint8_t tk[34];
	struct aps_frame a = { 0 };

	if (len < 2 || p[1] != TK_TC_LINK)
		return;
	random_bytes(d->pending_key, 16);
	d->key_pending = true;
	tk[0] = APS_TRANSPORT_KEY;
	tk[1] = TK_TC_LINK;
	memcpy(tk + 2, d->pending_key, 16);
	memcpy(tk + 18, d->ext, 8);
	memcpy(tk + 26, net.ext, 8);
	a.type = APS_CMD;
	a.security = true;
	a.key_id = KEY_LOAD;
	aps_send(d->nwk, &a, tk, sizeof(tk), dev_link_key(d), 0);
	logv("0x%04x: new link key sent", d->nwk);
}

static void on_verify_key(struct dev *d, const uint8_t *p, int len)
{
	uint8_t hash[16], ck[11];
	struct aps_frame a = { 0 };

	if (len < 26 || p[1] != TK_TC_LINK)
		return;
	ck[0] = APS_CONFIRM_KEY;
	ck[2] = TK_TC_LINK;
	memcpy(ck + 3, d->ext, 8);
	if (d->key_pending) {
		zb_verify_key_hash(d->pending_key, hash);
		if (!memcmp(hash, p + 10, 16)) {
			memcpy(d->link_key, d->pending_key, 16);
			d->unique_key = true;
			d->key_pending = false;
			dev_dirty();
			ck[1] = 0x00;
			a.type = APS_CMD;
			a.security = true;
			a.key_id = KEY_DATA;
			aps_send(d->nwk, &a, ck, sizeof(ck), d->link_key, 0);
			logv("0x%04x: link key verified", d->nwk);
			return;
		}
	}
	ck[1] = 0xad;	/* SECURITY_FAILURE */
	a.type = APS_CMD;
	aps_send(d->nwk, &a, ck, sizeof(ck), NULL, 0);
	logf_("0x%04x: link key not verified", d->nwk);
}

static uint16_t new_address(const uint8_t ext[8])
{
	for (;;) {
		uint16_t a;
		struct dev *o;

		random_bytes(&a, 2);
		if (a == 0x0000 || a >= 0xfff8)
			continue;
		o = dev_by_nwk(a);
		if (!o || !memcmp(o->ext, ext, 8))
			return a;
	}
}

static void on_update_device(uint16_t router, const uint8_t *p, int len)
{
	uint8_t ext[8];
	uint16_t nwk;
	uint8_t status;
	struct dev *d;

	if (len < 12)
		return;
	memcpy(ext, p + 1, 8);
	nwk = get16(p + 9);
	status = p[11];
	d = dev_by_ext(ext);
	switch (status) {
	case 0x01:	/* standard device unsecured join */
	case 0x03:	/* trust centre rejoin */
		if (status == 0x01 && !permit_open())
			return;
		if (status == 0x03 && !d)
			return;
		if (!(d = dev_new(ext)))
			return;
		d->nwk = nwk;
		d->parent = router;
		d->nrelay = 0;
		d->left = false;
		if (status == 0x01) {
			d->unique_key = false;
			d->interviewed = false;
		}
		dev_dirty();
		send_network_key(d, router);
		ev_device("joining", d);
		break;
	case 0x00:	/* secured rejoin */
		if (d) {
			d->nwk = nwk;
			d->parent = router;
			d->nrelay = 0;
			d->left = false;
			dev_dirty();
		}
		break;
	case 0x02:	/* left */
		if (d) {
			d->left = true;
			d->joined = false;
			dev_dirty();
			ev_device("left", d);
		}
		break;
	}
}

/* ---- MAC ---------------------------------------------------------------------- */

static void send_beacon(void)
{
	struct mac_frame m = { 0 };
	uint8_t p[19], out[ZB_FRAME_MAX];
	int n;

	p[0] = 0xff;				/* beacon and superframe order 15 */
	p[1] = permit_open() ? 0xcf : 0x4f;	/* final CAP slot 15, PAN coordinator, permit */
	p[2] = 0;				/* GTS */
	p[3] = 0;				/* pending addresses */
	p[4] = 0x00;				/* protocol ID */
	p[5] = 0x22;				/* stack profile 2 (PRO), protocol version 2 */
	p[6] = 0x84;				/* router and end device capacity, depth 0 */
	memcpy(p + 7, net.ext_pan, 8);
	p[15] = p[16] = p[17] = 0xff;		/* TX offset */
	p[18] = 0;				/* update ID */
	m.type = MAC_BEACON;
	m.src_mode = ADDR_SHORT;
	m.src_pan = net.pan;
	m.src_short = 0x0000;
	m.seq = net.mac_seq++;
	n = mac_build(out, &m, p, sizeof(p));
	if (n > 0)
		radio_tx(out, n, true, false, 0, NULL);
}

static void rtx_add(int seq, uint8_t kind, const uint8_t ext[8])
{
	if (seq < 0)
		return;
	for (int i = 0; i < MAX_RTX; i++) {
		if (!rtx[i].used) {
			rtx[i].used = true;
			rtx[i].seq = seq;
			rtx[i].kind = kind;
			memcpy(rtx[i].ext, ext, 8);
			return;
		}
	}
}

static void on_assoc_req(const struct mac_frame *m)
{
	struct mac_frame r = { 0 };
	uint8_t p[4], out[ZB_FRAME_MAX], status = 0x00;
	struct dev *d = NULL;
	uint16_t nwk = 0xfffe;
	int n;

	if (m->src_mode != ADDR_LONG || m->payload_len < 2)
		return;
	if (!permit_open())
		status = 0x02;		/* PAN access denied */
	else if (!(d = dev_new(m->src_ext)))
		status = 0x01;		/* PAN at capacity */
	if (d) {
		struct dev *o = dev_by_nwk(d->nwk);

		if (!d->nwk || d->nwk >= 0xfff8 || (o && o != d))
			d->nwk = new_address(d->ext);
		nwk = d->nwk;
		d->cap = m->payload[1];
		d->parent = 0x0000;
		d->nrelay = 0;
		d->joined = false;
		d->left = false;
		d->unique_key = false;
		d->interviewed = false;
		dev_dirty();
	}
	p[0] = MAC_ASSOC_RSP;
	put16(p + 1, nwk);
	p[3] = status;
	r.type = MAC_CMD;
	r.ack_req = true;
	r.panid_comp = true;
	r.dst_mode = ADDR_LONG;
	r.src_mode = ADDR_LONG;
	r.dst_pan = net.pan;
	memcpy(r.dst_ext, m->src_ext, 8);
	memcpy(r.src_ext, net.ext, 8);
	r.seq = net.mac_seq++;
	n = mac_build(out, &r, p, sizeof(p));
	if (n > 0) {
		int seq = radio_tx(out, n, true, true, ZB_ADDR_LONG, m->src_ext);

		if (status == 0x00)
			rtx_add(seq, RT_ASSOC, m->src_ext);
	}
	{
		char s[24];

		ext_str(m->src_ext, s);
		logf_("association from %s: %s, 0x%04x", s, status ? "refused" : "accepted", nwk);
	}
	if (d)
		ev_device("joining", d);
}

void net_tx_done(uint8_t seq, uint8_t status, uint8_t flags)
{
	(void)flags;
	for (int i = 0; i < MAX_RTX; i++) {
		struct rtx *r = &rtx[i];
		struct dev *d;

		if (!r->used || r->seq != seq)
			continue;
		r->used = false;
		if (r->kind == RT_ASSOC && (d = dev_by_ext(r->ext))) {
			if (status == ZB_TX_OK)
				send_network_key(d, 0x0000);
			else
				logf_("0x%04x: association response not delivered (%u)", d->nwk, status);
		}
	}
}

/* ---- NWK ---------------------------------------------------------------------- */

static void send_link_status(void)
{
	uint8_t p[2 + 3 * 20];
	int n = 0;
	int64_t now = now_ms();

	p[0] = NWK_LINK_STATUS;
	for (int i = 0; i < MAX_NBRS && n < 20; i++) {
		struct nbr *b = &nbrs[i];

		if (!b->last || !b->router || now - b->last > 60000)
			continue;
		put16(p + 2 + 3 * n, b->nwk);
		p[4 + 3 * n] = lqi_cost(b->lqi) | (b->out_cost & 7) << 4;
		n++;
	}
	p[1] = n | 0x20 | 0x40;	/* first and last frame */
	nwk_send(NWK_BCAST_ROUTERS, NWK_CMD, p, 2 + 3 * n, NS_RADIUS1);
}

void net_mtorr(void)
{
	uint8_t p[6];

	p[0] = NWK_ROUTE_REQ;
	p[1] = 1 << 3;		/* many-to-one, with route records */
	p[2] = net.route_req_id++;
	put16(p + 3, NWK_BCAST_ROUTERS);
	p[5] = 0;		/* path cost */
	nwk_send(NWK_BCAST_ROUTERS, NWK_CMD, p, sizeof(p), 0);
	next_mtorr = now_ms() + 60000;
	mtorr_soon = 0;
}

/* A NWK frame to a device that may not have its short address settled yet:
 * MAC to its long address, with both long addresses in the NWK header. */
static void nwk_send_long(struct dev *d, bool mac_long, const uint8_t *payload, int len, bool secure)
{
	struct nwk_frame n = { 0 };
	struct mac_frame m = { 0 };
	uint8_t buf[NWK_MAX], out[ZB_FRAME_MAX];
	int l, ml;

	n.type = NWK_CMD;
	n.version = 2;
	n.security = secure;
	n.dst = d->nwk;
	n.src = 0x0000;
	n.radius = 1;
	n.seq = net.nwk_seq++;
	n.has_dst_ext = n.has_src_ext = true;
	memcpy(n.dst_ext, d->ext, 8);
	memcpy(n.src_ext, net.ext, 8);
	if (secure) {
		n.counter = net.nwk_counter++;
		memcpy(n.sec_src, net.ext, 8);
		n.key_seq = net.key_seq;
	}
	l = nwk_build(buf, sizeof(buf) - 8, &n, payload, len, net.key);
	if (l < 0)
		return;
	m.type = MAC_DATA;
	m.ack_req = true;
	m.panid_comp = true;
	m.dst_mode = mac_long ? ADDR_LONG : ADDR_SHORT;
	m.src_mode = ADDR_SHORT;
	m.dst_pan = net.pan;
	m.dst_short = d->nwk;
	memcpy(m.dst_ext, d->ext, 8);
	m.src_short = 0x0000;
	m.seq = net.mac_seq++;
	ml = mac_build(out, &m, buf, l);
	if (ml > 0) {
		uint8_t dst[8];

		if (mac_long)
			memcpy(dst, d->ext, 8);
		else
			put16(dst, d->nwk);
		radio_tx(out, ml, true, dev_sleepy(d), mac_long ? ZB_ADDR_LONG : ZB_ADDR_SHORT, dst);
	}
}

static void on_rejoin(const struct mac_frame *m, const struct nwk_frame *n, const uint8_t *p, int len)
{
	uint8_t ext[8], r[4];
	struct dev *d;
	bool secure = n->security;

	if (len < 2)
		return;
	if (n->has_src_ext)
		memcpy(ext, n->src_ext, 8);
	else if (m->src_mode == ADDR_LONG)
		memcpy(ext, m->src_ext, 8);
	else
		return;
	d = dev_by_ext(ext);
	if (!d && !(secure || permit_open()))
		return;
	if (!d && !(d = dev_new(ext)))
		return;
	{
		struct dev *o = dev_by_nwk(n->src);

		if (n->src && n->src < 0xfff8 && (!o || o == d))
			d->nwk = n->src;
		else if (!d->nwk || (o && o != d))
			d->nwk = new_address(ext);
	}
	d->cap = p[1];
	d->parent = 0x0000;
	d->nrelay = 0;
	d->left = false;
	if (secure)
		d->joined = true;
	dev_dirty();
	r[0] = NWK_REJOIN_RSP;
	put16(r + 1, d->nwk);
	r[3] = 0x00;
	nwk_send_long(d, m->src_mode == ADDR_LONG, r, sizeof(r), secure);
	if (!secure)
		send_network_key(d, 0x0000);
	ev_device("rejoined", d);
	logf_("0x%04x: %s rejoin", d->nwk, secure ? "secured" : "trust centre");
}

static void on_nwk_cmd(const struct mac_frame *m, const struct nwk_frame *n, uint8_t *p, int len)
{
	struct dev *d = dev_by_nwk(n->src);

	if (len < 1)
		return;
	switch (p[0]) {
	case NWK_ROUTE_REQ:
		/* someone looks for a route to us: answer to the hop it came from */
		if (len >= 6 && get16(p + 3) == 0x0000 && !((p[1] >> 3) & 3) && m->src_mode == ADDR_SHORT) {
			uint8_t r[8];

			r[0] = NWK_ROUTE_REPLY;
			r[1] = 0;
			r[2] = p[2];
			put16(r + 3, n->src);
			put16(r + 5, 0x0000);
			r[7] = p[5] + 1;
			nwk_send(m->src_short, NWK_CMD, r, sizeof(r), NS_RADIUS1);
		}
		break;
	case NWK_ROUTE_RECORD:
		if (d && len >= 2 && p[1] <= NWK_MAX_RELAYS && len >= 2 + 2 * p[1]) {
			d->nrelay = p[1];
			for (int i = 0; i < p[1]; i++)
				d->relays[i] = get16(p + 2 + 2 * i);
		}
		break;
	case NWK_STATUS:
		/* a route failed: forget the route we had for it */
		if (len >= 4) {
			struct dev *t = dev_by_nwk(get16(p + 2));

			logv("network status 0x%02x for 0x%04x from 0x%04x", p[1], get16(p + 2), n->src);
			if (t)
				t->nrelay = 0;
		}
		break;
	case NWK_LEAVE:
		if (d && len >= 2 && !(p[1] & 0x40)) {	/* not a request: it left */
			if (!(p[1] & 0x20)) {			/* and will not rejoin */
				d->left = true;
				d->joined = false;
				dev_dirty();
				ev_device("left", d);
			}
		}
		break;
	case NWK_REJOIN_REQ:
		on_rejoin(m, n, p, len);
		break;
	case NWK_LINK_STATUS:
		if (m->src_mode == ADDR_SHORT && len >= 2) {
			struct nbr *b = nbr_get(n->src, true);
			int cnt = p[1] & 0x1f;

			b->router = true;
			b->last = now_ms();
			for (int i = 0; i < cnt && 2 + 3 * i + 3 <= len; i++)
				if (get16(p + 2 + 3 * i) == 0x0000)
					b->out_cost = p[4 + 3 * i] & 7;
		}
		break;
	case NWK_ED_TIMEOUT_REQ:
		if (d && len >= 3) {
			uint8_t r[3] = { NWK_ED_TIMEOUT_RSP, 0x00, 0x03 };

			d->parent = 0x0000;
			nwk_send(d->nwk, NWK_CMD, r, sizeof(r), NS_RADIUS1);
		}
		break;
	}
}

/* ---- ZDO ---------------------------------------------------------------------- */

static void node_desc(uint8_t *p)
{
	p[0] = 0x00;			/* coordinator */
	p[1] = 0x40;			/* 2.4 GHz */
	p[2] = 0x8f;			/* alt PAN coord, FFD, mains, RX on, allocate */
	put16(p + 3, 0x0000);		/* manufacturer code: none */
	p[5] = 82;			/* max buffer size */
	put16(p + 6, 82);		/* max incoming transfer */
	put16(p + 8, 0x2c41);		/* primary trust centre, network manager, R22 */
	put16(p + 10, 82);		/* max outgoing transfer */
	p[12] = 0;
}

static void zdo_answer(uint16_t src, uint16_t cluster, const uint8_t *p, int len)
{
	uint8_t r[64];
	uint8_t tsn = p[0];

	switch (cluster) {
	case 0x0000:	/* NWK address request */
		if (len >= 9 && !memcmp(p + 1, net.ext, 8)) {
			r[0] = 0;
			memcpy(r + 1, net.ext, 8);
			put16(r + 9, 0x0000);
			zdo_reply(src, 0x8000, tsn, r, 11);
		}
		break;
	case 0x0001:	/* IEEE address request */
		if (len >= 3 && get16(p + 1) == 0x0000) {
			r[0] = 0;
			memcpy(r + 1, net.ext, 8);
			put16(r + 9, 0x0000);
			zdo_reply(src, 0x8001, tsn, r, 11);
		}
		break;
	case 0x0002:	/* node descriptor */
		r[0] = 0;
		put16(r + 1, 0x0000);
		node_desc(r + 3);
		zdo_reply(src, 0x8002, tsn, r, 16);
		break;
	case 0x0005:	/* active endpoints */
		r[0] = 0;
		put16(r + 1, 0x0000);
		r[3] = 1;
		r[4] = OUR_EP;
		zdo_reply(src, 0x8005, tsn, r, 5);
		break;
	case 0x0004:	/* simple descriptor */
		if (len >= 4 && p[3] == OUR_EP) {
			static const uint16_t in[] = { CL_BASIC, CL_IDENTIFY, CL_OTA, 0x000a };
			static const uint16_t out[] = { CL_BASIC, CL_IDENTIFY, CL_ONOFF, CL_LEVEL, CL_COLOR,
							CL_IAS_ZONE, CL_TEMPERATURE, CL_HUMIDITY, CL_OCCUPANCY };
			int k = 0;

			r[k++] = 0;
			put16(r + k, 0x0000);
			k += 2;
			r[k++] = 0;	/* length, below */
			r[k++] = OUR_EP;
			put16(r + k, PROFILE_HA);
			k += 2;
			put16(r + k, 0x0005);	/* configuration tool */
			k += 2;
			r[k++] = 0;
			r[k++] = 4;
			for (int i = 0; i < 4; i++, k += 2)
				put16(r + k, in[i]);
			r[k++] = 9;
			for (int i = 0; i < 9; i++, k += 2)
				put16(r + k, out[i]);
			r[3] = k - 4;
			zdo_reply(src, 0x8004, tsn, r, k);
		} else {
			r[0] = 0x82;	/* invalid endpoint */
			put16(r + 1, 0x0000);
			r[3] = 0;
			zdo_reply(src, 0x8004, tsn, r, 4);
		}
		break;
	case 0x0006:	/* match descriptor: nothing matches */
		r[0] = 0;
		put16(r + 1, 0x0000);
		r[3] = 0;
		zdo_reply(src, 0x8006, tsn, r, 4);
		break;
	}
}

static void on_announce(const struct mac_frame *m, const uint8_t *p, int len)
{
	struct dev *d, *o;
	uint16_t nwk;

	if (len < 12)
		return;
	nwk = get16(p + 1);
	if (!(d = dev_new(p + 3)))
		return;
	o = dev_by_nwk(nwk);
	if (o && o != d)
		o->nwk = 0xfffe;	/* that one has moved */
	d->nwk = nwk;
	d->cap = p[11];
	d->joined = true;
	d->left = false;
	if (m->src_mode == ADDR_SHORT && m->src_short == nwk && d->parent == 0xffff && !(d->cap & CAP_FFD))
		d->parent = 0x0000;
	dev_dirty();
	ev_device("announce", d);
	if (!d->interviewed && !d->interviewing)
		dev_interview(d);
}

struct zdo_result {
	const uint8_t *p;
	int len;
};

static void zdo_result_json(struct jbuf *b, void *arg)
{
	const struct zdo_result *r = arg;

	jb_obj(b, NULL);
	jb_int(b, "status", r->len > 0 ? r->p[0] : -1);
	jb_hex(b, "payload", r->p, r->len > 0 ? r->len : 0);
	jb_end_obj(b);
}

static void on_zdo(const struct mac_frame *m, struct dev *d, uint16_t src, uint16_t cluster,
		   const uint8_t *p, int len)
{
	if (len < 1)
		return;
	if (cluster == 0x0013) {
		on_announce(m, p, len);
		return;
	}
	if (!(cluster & 0x8000)) {
		zdo_answer(src, cluster, p, len);
		return;
	}
	/* a response: to a client, or to the interview */
	for (int i = 0; i < MAX_TXNS; i++) {
		struct txn *t = &txns[i];

		if (t->used && (t->kind == TX_ZDO || t->kind == TX_LEAVE) && t->nwk == src &&
		    t->tsn == p[0] && t->cluster == cluster) {
			bool ok = len >= 2 && p[1] == 0;
			struct zdo_result r = { p + 1, len - 1 };

			if (t->kind == TX_LEAVE && d && ok) {
				ev_device("removed", d);
				dev_remove(d);
				d = NULL;
			}
			txn_finish(i, ok, ok ? NULL : "the device refused", zdo_result_json, &r);
		}
	}
	if (!d || !d->interviewing || d->step_tsn != p[0])
		return;
	switch (cluster) {
	case 0x8002:	/* node descriptor */
		if (len >= 17 && p[1] == 0) {
			d->logical_type = p[4] & 7;
			d->manuf_code = get16(p + 7);
		}
		dev_step_done(d);
		break;
	case 0x8005:	/* active endpoints */
		if (len >= 5 && p[1] == 0) {
			int cnt = p[4];

			for (int i = 0; i < cnt && 5 + i < len && d->nsteps < MAX_STEPS; i++)
				d->steps[d->nsteps++] = (struct step){ ST_SIMPLE, p[5 + i], 0 };
		}
		d->nep = 0;
		dev_step_done(d);
		break;
	case 0x8004:	/* simple descriptor */
		if (len >= 13 && p[1] == 0 && d->nep < MAX_EPS) {
			struct zep *e = &d->eps[d->nep];
			int k = 5, nin, nout;

			e->id = p[k];
			e->profile = get16(p + k + 1);
			e->device_id = get16(p + k + 3);
			k += 6;
			nin = p[k++];
			e->nin = 0;
			for (int i = 0; i < nin && k + 2 <= len; i++, k += 2)
				if (e->nin < MAX_CLUSTERS)
					e->in[e->nin++] = get16(p + k);
			if (k < len) {
				nout = p[k++];
				e->nout = 0;
				for (int i = 0; i < nout && k + 2 <= len; i++, k += 2)
					if (e->nout < MAX_CLUSTERS)
						e->out[e->nout++] = get16(p + k);
			}
			if (e->profile != PROFILE_ZDO && e->id != 242)	/* not Green Power */
				d->nep++;
		}
		dev_step_done(d);
		break;
	case 0x8021:	/* bind */
		dev_step_done(d);
		break;
	}
}

/* ---- the interview ------------------------------------------------------------ */

static const struct report_cfg {
	uint16_t cluster, attr;
	uint8_t type;
	uint16_t min, max, change;
} report_cfgs[] = {
	{ CL_ONOFF, 0x0000, 0x10, 0, 300, 0 },
	{ CL_LEVEL, 0x0000, 0x20, 1, 300, 1 },
	{ CL_COLOR, 0x0007, 0x21, 1, 300, 1 },
	{ CL_TEMPERATURE, 0x0000, 0x29, 10, 300, 10 },
	{ CL_HUMIDITY, 0x0000, 0x21, 10, 300, 100 },
	{ CL_PRESSURE, 0x0000, 0x29, 10, 300, 1 },
	{ CL_OCCUPANCY, 0x0000, 0x18, 0, 300, 0 },
	{ CL_POWER, 0x0021, 0x20, 3600, 21600, 2 },
	{ CL_ELECTRICAL, 0x050b, 0x29, 5, 300, 1 },
	{ CL_METERING, 0x0400, 0x2a, 5, 300, 1 },
};

static const struct report_cfg *report_cfg_for(uint16_t cluster)
{
	for (unsigned i = 0; i < sizeof(report_cfgs) / sizeof(report_cfgs[0]); i++)
		if (report_cfgs[i].cluster == cluster)
			return &report_cfgs[i];
	return NULL;
}

/* Once the endpoints are known: Basic, then per known cluster bind, report
 * and a first read; IAS zone gets our address as its CIE. */
static void plan_config(struct dev *d)
{
	uint8_t ep = dev_ep_for(d, CL_BASIC);

	if (ep && d->nsteps < MAX_STEPS)
		d->steps[d->nsteps++] = (struct step){ ST_BASIC, ep, CL_BASIC };
	for (int i = 0; i < d->nep; i++) {
		const struct zep *e = &d->eps[i];

		for (int j = 0; j < e->nin; j++) {
			uint16_t c = e->in[j];

			if (c == CL_IAS_ZONE && d->nsteps < MAX_STEPS) {
				d->steps[d->nsteps++] = (struct step){ ST_CIE, e->id, c };
				continue;
			}
			if (!report_cfg_for(c) || d->nsteps + 3 > MAX_STEPS)
				continue;
			d->steps[d->nsteps++] = (struct step){ ST_BIND, e->id, c };
			d->steps[d->nsteps++] = (struct step){ ST_REPORT, e->id, c };
			d->steps[d->nsteps++] = (struct step){ ST_READ, e->id, c };
		}
	}
}

static void run_step(struct dev *d)
{
	struct step *s;
	uint8_t p[32];
	int tsn = -1;

	if (d->step >= d->nsteps) {
		d->interviewing = false;
		d->interviewed = true;
		dev_dirty();
		ev_device("interviewed", d);
		logf_("0x%04x: interview done: %s %s, %d endpoints", d->nwk, d->manuf, d->model, d->nep);
		return;
	}
	s = &d->steps[d->step];
	switch (s->kind) {
	case ST_NODE:
		put16(p, d->nwk);
		tsn = zdo_send(d, 0x0002, p, 2, -1);
		break;
	case ST_ACTIVE_EP:
		put16(p, d->nwk);
		tsn = zdo_send(d, 0x0005, p, 2, -1);
		break;
	case ST_SIMPLE:
		put16(p, d->nwk);
		p[2] = s->ep;
		tsn = zdo_send(d, 0x0004, p, 3, -1);
		break;
	case ST_BASIC:
		put16(p, 0x0004);
		put16(p + 2, 0x0005);
		put16(p + 4, 0x0007);
		tsn = zcl_send(d, s->ep, CL_BASIC, 0, 0, ZCL_READ, p, 6, -1);
		break;
	case ST_BIND:
		memcpy(p, d->ext, 8);
		p[8] = s->ep;
		put16(p + 9, s->cluster);
		p[11] = 0x03;
		memcpy(p + 12, net.ext, 8);
		p[20] = OUR_EP;
		tsn = zdo_send(d, 0x0021, p, 21, -1);
		break;
	case ST_REPORT: {
		const struct report_cfg *c = report_cfg_for(s->cluster);
		int k = 0;

		p[k++] = 0;	/* reported by the device */
		put16(p + k, c->attr);
		k += 2;
		p[k++] = c->type;
		put16(p + k, c->min);
		k += 2;
		put16(p + k, c->max);
		k += 2;
		if (zcl_type_analog(c->type)) {
			int sz = zcl_value_size(c->type, NULL, 8);

			for (int i = 0; i < sz; i++)
				p[k++] = (uint8_t)(c->change >> (8 * i));
		}
		tsn = zcl_send(d, s->ep, s->cluster, 0, 0, ZCL_CONFIG_REPORT, p, k, -1);
		break;
	}
	case ST_READ: {
		const struct report_cfg *c = report_cfg_for(s->cluster);

		put16(p, c->attr);
		tsn = zcl_send(d, s->ep, s->cluster, 0, 0, ZCL_READ, p, 2, -1);
		break;
	}
	case ST_CIE:
		put16(p, 0x0010);
		p[2] = 0xf0;
		memcpy(p + 3, net.ext, 8);
		tsn = zcl_send(d, s->ep, CL_IAS_ZONE, 0, 0, ZCL_WRITE, p, 11, -1);
		break;
	}
	d->step_tsn = tsn < 0 ? 0 : tsn;
	d->step_deadline = now_ms() + (dev_sleepy(d) ? 10000 : 5000);
}

static void dev_step_done(struct dev *d)
{
	if (d->steps[d->step].kind == ST_SIMPLE && (d->step + 1 >= d->nsteps ||
						    d->steps[d->step + 1].kind != ST_SIMPLE))
		plan_config(d);
	d->step++;
	d->tries = 0;
	run_step(d);
}

void dev_interview(struct dev *d)
{
	d->nsteps = 0;
	d->steps[d->nsteps++] = (struct step){ ST_NODE, 0, 0 };
	d->steps[d->nsteps++] = (struct step){ ST_ACTIVE_EP, 0, 0 };
	d->step = 0;
	d->tries = 0;
	d->nep = 0;
	d->interviewing = true;
	d->interviewed = false;
	logf_("0x%04x: interview", d->nwk);
	run_step(d);
}

static void interview_tick(void)
{
	int64_t now = now_ms();

	for (int i = 0; i < MAX_DEVICES; i++) {
		struct dev *d = &devs[i];

		if (!d->used || !d->interviewing || now < d->step_deadline)
			continue;
		if (++d->tries <= 2) {
			run_step(d);
			continue;
		}
		logf_("0x%04x: no answer to interview step %d", d->nwk, d->steps[d->step].kind);
		if (d->steps[d->step].kind == ST_ACTIVE_EP) {
			/* without endpoints there is nothing to go on */
			d->interviewing = false;
			dev_dirty();
			ev_device("interview failed", d);
			continue;
		}
		dev_step_done(d);
	}
}

void dev_leave(struct dev *d, int txn)
{
	uint8_t p[9];

	memcpy(p, d->ext, 8);
	p[8] = 0;
	zdo_send(d, 0x0034, p, 9, txn);
}

/* ---- ZCL ---------------------------------------------------------------------- */

struct read_result {
	const uint8_t *p;
	int len;
	uint16_t cluster;
};

static void read_result_json(struct jbuf *b, void *arg)
{
	const struct read_result *r = arg;
	int k = 0;

	jb_obj(b, NULL);
	while (k + 3 <= r->len) {
		uint16_t attr = get16(r->p + k);
		uint8_t status = r->p[k + 2];
		char key[48];
		const char *n = zcl_attr_name(r->cluster, attr);
		int sz;

		k += 3;
		if (n)
			snprintf(key, sizeof(key), "%s", n);
		else
			snprintf(key, sizeof(key), "0x%04x", attr);
		if (status) {
			jb_null(b, key);
			continue;
		}
		if (k + 1 > r->len || (sz = zcl_value_size(r->p[k], r->p + k + 1, r->len - k - 1)) < 0)
			break;
		zcl_value_json(b, key, r->p[k], r->p + k + 1, sz);
		k += 1 + sz;
	}
	jb_end_obj(b);
}

static void status_json(struct jbuf *b, void *arg)
{
	jb_obj(b, NULL);
	jb_int(b, "status", *(uint8_t *)arg);
	jb_end_obj(b);
}

static void ev_report(struct dev *d, uint8_t ep, uint16_t cluster, uint16_t attr, uint8_t type,
		      const uint8_t *v, int size)
{
	struct jbuf b;
	char s[24];
	const char *n;

	if (!api_wants(EV_REPORT))
		return;
	jb_init(&b);
	jb_str(&b, "device", dev_label(d, s));
	ext_str(d->ext, s);
	jb_str(&b, "ieee", s);
	jb_int(&b, "ep", ep);
	jb_int(&b, "cluster", cluster);
	jb_int(&b, "attr", attr);
	if ((n = zcl_attr_name(cluster, attr)))
		jb_str(&b, "name", n);
	zcl_value_json(&b, "value", type, v, size);
	jb_obj(&b, "state");
	zcl_state(&b, cluster, attr, type, v, size);
	jb_end_obj(&b);
	api_event(EV_REPORT, "report", &b);
	jb_free(&b);
}

/* Attribute records: id, [status,] type, value. */
static void take_attrs(struct dev *d, uint8_t ep, uint16_t cluster, const uint8_t *p, int len,
		       bool with_status, bool report)
{
	int k = 0;

	while (k + 3 <= len) {
		uint16_t attr = get16(p + k);
		uint8_t type;
		int sz;

		k += 2;
		if (with_status) {
			if (p[k++] != 0)
				continue;
		}
		if (k + 1 > len)
			break;
		type = p[k++];
		if ((sz = zcl_value_size(type, p + k, len - k)) < 0)
			break;
		if (cluster == CL_BASIC && (attr == 0x0004 || attr == 0x0005) && type == 0x42) {
			char *dst = attr == 0x0004 ? d->manuf : d->model;
			int n = p[k] == 0xff ? 0 : p[k];

			if (n > 32)
				n = 32;
			memcpy(dst, p + k + 1, n);
			dst[n] = 0;
			/* some vendors pad with zeros */
			dst[strlen(dst)] = 0;
			dev_dirty();
		} else if (cluster == CL_BASIC && attr == 0x0007 && sz == 1) {
			d->power_source = p[k];
			dev_dirty();
		}
		if (sz <= 8) {
			dev_set_val(d, ep, cluster, attr, type, p + k, sz);
			if (report)
				ev_report(d, ep, cluster, attr, type, p + k, sz);
		}
		k += sz;
	}
}

static void zcl_default_rsp(struct dev *d, uint8_t ep, uint16_t cluster, const struct zcl_hdr *h, uint8_t status)
{
	uint8_t buf[8];
	int n = zcl_build_hdr(buf, ((h->fc & ZCL_TO_CLIENT) ? 0 : ZCL_TO_CLIENT) | ZCL_NO_DEFAULT_RSP |
			      (h->fc & ZCL_MANUF), h->manuf, h->tsn, ZCL_DEFAULT_RSP);

	buf[n++] = h->cmd;
	buf[n++] = status;
	aps_data(d->nwk, ep, cluster, PROFILE_HA, OUR_EP, buf, n, false);
}

static void on_zcl(struct dev *d, uint8_t src_ep, uint16_t cluster, const uint8_t *p, int len)
{
	struct zcl_hdr h;
	const uint8_t *pl;
	int pll;

	if (zcl_parse(p, len, &h))
		return;
	pl = p + h.len;
	pll = len - h.len;

	/* a client waiting for this answer */
	for (int i = 0; i < MAX_TXNS; i++) {
		struct txn *t = &txns[i];

		if (!t->used || t->kind != TX_ZCL || t->nwk != d->nwk || t->tsn != h.tsn || t->cluster != cluster)
			continue;
		if (!(h.fc & ZCL_SPECIFIC) && h.cmd == ZCL_READ_RSP) {
			struct read_result r = { pl, pll, cluster };

			take_attrs(d, src_ep, cluster, pl, pll, true, false);
			txn_finish(i, true, NULL, read_result_json, &r);
		} else if (!(h.fc & ZCL_SPECIFIC) && h.cmd == ZCL_DEFAULT_RSP && pll >= 2) {
			uint8_t st = pl[1];

			txn_finish(i, st == 0, st ? "the device refused the command" : NULL, status_json, &st);
		} else if (!(h.fc & ZCL_SPECIFIC) && (h.cmd == ZCL_WRITE_RSP || h.cmd == ZCL_CONFIG_REPORT_RSP)) {
			uint8_t st = pll >= 1 ? pl[0] : 0;

			txn_finish(i, st == 0, st ? "the device refused it" : NULL, status_json, &st);
		} else {
			uint8_t st = 0;

			txn_finish(i, true, NULL, status_json, &st);
		}
	}

	if (!(h.fc & ZCL_SPECIFIC)) {
		switch (h.cmd) {
		case ZCL_READ_RSP:
			take_attrs(d, src_ep, cluster, pl, pll, true, true);
			break;
		case ZCL_REPORT:
			take_attrs(d, src_ep, cluster, pl, pll, false, true);
			if (!(h.fc & ZCL_NO_DEFAULT_RSP))
				zcl_default_rsp(d, src_ep, cluster, &h, 0);
			break;
		case ZCL_READ: {
			/* we have no attributes to give */
			uint8_t buf[64];
			int n = zcl_build_hdr(buf, ZCL_TO_CLIENT | ZCL_NO_DEFAULT_RSP, 0, h.tsn, ZCL_READ_RSP);

			for (int k = 0; k + 2 <= pll && n + 3 <= (int)sizeof(buf); k += 2) {
				put16(buf + n, get16(pl + k));
				buf[n + 2] = 0x86;	/* unsupported attribute */
				n += 3;
			}
			aps_data(d->nwk, src_ep, cluster, PROFILE_HA, OUR_EP, buf, n, false);
			break;
		}
		}
		if (d->interviewing && d->step_tsn == h.tsn && d->step < d->nsteps &&
		    (h.cmd == ZCL_READ_RSP || h.cmd == ZCL_WRITE_RSP || h.cmd == ZCL_CONFIG_REPORT_RSP ||
		     h.cmd == ZCL_DEFAULT_RSP))
			dev_step_done(d);
		return;
	}

	/* cluster-specific */
	if (cluster == CL_IAS_ZONE && (h.fc & ZCL_TO_CLIENT)) {
		if (h.cmd == 0x00 && pll >= 2) {	/* zone status change */
			dev_set_val(d, src_ep, CL_IAS_ZONE, 0x0002, 0x19, pl, 2);
			ev_report(d, src_ep, CL_IAS_ZONE, 0x0002, 0x19, pl, 2);
		} else if (h.cmd == 0x01) {		/* enroll request */
			uint8_t r[2] = { 0x00, 0x01 };	/* success, zone 1 */

			zcl_send(d, src_ep, CL_IAS_ZONE, ZCL_SPECIFIC | ZCL_NO_DEFAULT_RSP, 0, 0x00, r, 2, -1);
		}
		if (!(h.fc & ZCL_NO_DEFAULT_RSP))
			zcl_default_rsp(d, src_ep, cluster, &h, 0);
		return;
	}
	if (cluster == CL_OTA && !(h.fc & ZCL_TO_CLIENT) && h.cmd == 0x01) {
		uint8_t r[1] = { 0x98 };	/* no image available */

		{
			uint8_t buf[8];
			int n = zcl_build_hdr(buf, ZCL_SPECIFIC | ZCL_TO_CLIENT | ZCL_NO_DEFAULT_RSP, 0, h.tsn, 0x02);

			buf[n++] = r[0];
			aps_data(d->nwk, src_ep, cluster, PROFILE_HA, OUR_EP, buf, n, false);
		}
		return;
	}
	/* a command to us: a remote's button, a switch bound to us */
	if (api_wants(EV_COMMAND)) {
		struct jbuf b;
		char s[24];
		const char *cn = zcl_cluster_name(cluster);

		jb_init(&b);
		jb_str(&b, "device", dev_label(d, s));
		ext_str(d->ext, s);
		jb_str(&b, "ieee", s);
		jb_int(&b, "ep", src_ep);
		jb_int(&b, "cluster", cluster);
		if (cn)
			jb_str(&b, "cluster_name", cn);
		jb_int(&b, "command", h.cmd);
		jb_str(&b, "name", zcl_cmd_name(cluster, &h));
		jb_hex(&b, "payload", pl, pll);
		api_event(EV_COMMAND, "command", &b);
		jb_free(&b);
	}
	if (!(h.fc & ZCL_NO_DEFAULT_RSP))
		zcl_default_rsp(d, src_ep, cluster, &h, 0);
}

/* ---- APS ---------------------------------------------------------------------- */

static void on_aps(const struct mac_frame *m, const struct nwk_frame *n, uint8_t *p, int len)
{
	struct aps_frame a;
	struct dev *d = dev_by_nwk(n->src);

	if (aps_parse(p, len, &a))
		return;
	if (a.security) {
		const uint8_t *sender = d ? d->ext : n->sec_src;
		struct dev *ks = a.sec_has_src ? dev_by_ext(a.sec_src) : d;

		if (aps_decrypt(p, len, &a, dev_link_key(ks ? ks : d), sender)) {
			/* a device that got its own key may still use the default one */
			if (ks && ks->unique_key) {
				aps_parse(p, len, &a);
				if (!aps_decrypt(p, len, &a, zb_default_tc_link_key, sender))
					goto ok;
			}
			logv("0x%04x: APS frame not decrypted", n->src);
			return;
		}
	}
ok:
	if (a.type == APS_ACK) {
		for (int i = 0; i < MAX_APSQ; i++)
			if (apsq[i].used && apsq[i].dst == n->src && apsq[i].counter == a.counter)
				apsq[i].used = false;
		return;
	}
	if (a.ack_req && n->dst == 0x0000)
		aps_ack(n->src, &a);
	if (d) {
		if (n->dst < 0xfff8 && a.counter == (uint8_t)d->aps_in && d->aps_in & 0x100)
			return;		/* the same frame again (our ack was lost) */
		d->aps_in = 0x100 | a.counter;
	}
	if (a.type == APS_CMD) {
		if (a.payload_len < 1)
			return;
		switch (a.payload[0]) {
		case APS_REQUEST_KEY:
			if (d)
				on_request_key(d, a.payload, a.payload_len);
			break;
		case APS_VERIFY_KEY:
			if (d)
				on_verify_key(d, a.payload, a.payload_len);
			break;
		case APS_UPDATE_DEVICE:
			on_update_device(n->src, a.payload, a.payload_len);
			break;
		}
		return;
	}
	if (a.type != APS_DATA)
		return;
	if (a.profile == PROFILE_ZDO && a.dst_ep == 0) {
		on_zdo(m, d, n->src, a.cluster, a.payload, a.payload_len);
		return;
	}
	if (d)
		on_zcl(d, a.src_ep, a.cluster, a.payload, a.payload_len);
}

/* ---- receiving ---------------------------------------------------------------- */

static bool bcast_seen(uint16_t src, uint8_t seq)
{
	int64_t now = now_ms();

	for (int i = 0; i < 32; i++)
		if (bcasts[i].when && now - bcasts[i].when < 10000 && bcasts[i].src == src && bcasts[i].seq == seq)
			return true;
	bcasts[bcast_next].src = src;
	bcasts[bcast_next].seq = seq;
	bcasts[bcast_next].when = now;
	bcast_next = (bcast_next + 1) % 32;
	return false;
}

void net_rx_frame(const uint8_t *f, int len, int8_t rssi, uint8_t lqi)
{
	struct mac_frame m;
	struct nwk_frame n;
	uint8_t buf[ZB_FRAME_MAX];
	struct dev *d;

	traffic_add(DIR_RX, f, len, rssi, lqi, -1);
	if (sniff_mode()) {
		sniff_rx(f, len, rssi, lqi);
		return;		/* the radio is not the network's now */
	}
	if (state != S_UP || mac_parse(f, len, &m))
		return;
	if (m.type == MAC_CMD && m.payload_len >= 1) {
		if (m.payload[0] == MAC_BEACON_REQ) {
			send_beacon();
		} else if (m.payload[0] == MAC_ASSOC_REQ && m.dst_pan == net.pan) {
			on_assoc_req(&m);
		} else if (m.payload[0] == MAC_DATA_REQ && m.src_mode == ADDR_SHORT && (d = dev_by_nwk(m.src_short))) {
			d->last_seen = now_ms();
			d->last_seen_wall = time(NULL);
		}
		return;
	}
	if (m.type != MAC_DATA || m.dst_pan != net.pan)
		return;
	if (m.dst_mode == ADDR_SHORT && m.dst_short != 0x0000 && m.dst_short != 0xffff)
		return;
	if (m.src_mode == ADDR_SHORT) {
		struct nbr *b = nbr_get(m.src_short, true);

		b->rssi = rssi;
		b->lqi = lqi;
		b->last = now_ms();
	}
	memcpy(buf, m.payload, m.payload_len);
	if (nwk_parse(buf, m.payload_len, &n))
		return;
	if (n.src == 0x0000)
		return;		/* our own, relayed back */
	if (n.security) {
		if (nwk_decrypt(buf, m.payload_len, &n, net.key)) {
			logv("0x%04x: NWK frame not decrypted", n.src);
			return;
		}
	} else if (!(n.type == NWK_CMD && n.payload_len >= 1 && n.payload[0] == NWK_REJOIN_REQ)) {
		return;		/* only an unsecured rejoin may come without the network key */
	}
	if (n.dst >= 0xfff8 && bcast_seen(n.src, n.seq))
		return;
	if (n.dst != 0x0000 && n.dst < 0xfff8)
		return;		/* for someone else: we do not relay */
	/* NWK security is hop by hop: the counter is the last hop's, the one
	 * named in the auxiliary header */
	if (n.security) {
		struct dev *hop = dev_by_ext(n.sec_src);

		if (hop) {
			if (n.counter <= hop->nwk_in && hop->nwk_in && hop->nwk_in - n.counter < 0x80000000u &&
			    n.dst < 0xfff8) {
				logv("0x%04x: old frame counter %u", n.src, n.counter);
				return;
			}
			hop->nwk_in = n.counter;
		}
	}
	d = dev_by_nwk(n.src);
	if (!d && n.security && m.src_mode == ADDR_SHORT && m.src_short == n.src)
		d = dev_by_ext(n.sec_src);
	if (d) {
		if (d->nwk != n.src && n.src < 0xfff8) {
			d->nwk = n.src;	/* it moved */
			dev_dirty();
		}
		d->last_seen = now_ms();
		d->last_seen_wall = time(NULL);
		if (m.src_mode == ADDR_SHORT && m.src_short == n.src) {
			d->rssi = rssi;
			d->lqi = lqi;
		}
		if (d->left && n.security) {
			d->left = false;
			d->joined = true;
		}
	}
	if (n.type == NWK_CMD)
		on_nwk_cmd(&m, &n, n.payload, n.payload_len);
	else
		on_aps(&m, &n, n.payload, n.payload_len);
}

/* ---- the network -------------------------------------------------------------- */

int net_form(int channel)
{
	uint16_t pan;

	do
		random_bytes(&pan, 2);
	while (pan == 0 || pan >= 0xfff0);
	net.channel = channel;
	net.pan = pan;
	memcpy(net.ext, net.c6_ext, 8);
	memcpy(net.ext_pan, net.ext, 8);
	random_bytes(net.key, 16);
	net.key_seq = 0;
	net.nwk_counter = net.aps_counter = 0;
	net.formed = true;
	net_save();
	logf_("formed a network: channel %d, PAN 0x%04x", net.channel, net.pan);
	return 0;
}

void net_ed_done(const struct zb_ed_done *e)
{
	static const int candidates[] = { 15, 20, 25, 11 };
	int best = 0, best_dbm = 127;

	if (state != S_SCAN)
		return;
	for (unsigned i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
		int ch = candidates[i], v = e->dbm[ch - 11];

		if ((e->channels & (1u << ch)) && v != ZB_ED_NONE && v < best_dbm) {
			best_dbm = v;
			best = ch;
		}
	}
	net_form(best ? best : 15);
	radio_configure();
	state = S_UP;
	next_link_status = now_ms() + 1000;
	next_mtorr = now_ms() + 3000;
}

bool net_up(void)
{
	return state == S_UP;
}

void net_start(void)
{
	state = S_STATUS;
}

void net_permit(int seconds)
{
	uint8_t p[3];

	if (seconds < 0)
		seconds = 0;
	if (seconds > 254)
		seconds = 254;
	net.permit_until = seconds ? now_ms() + seconds * 1000LL : 0;
	/* routers open (or close) too */
	p[0] = net.zdo_tsn++;
	p[1] = seconds;
	p[2] = 1;
	aps_data(NWK_BCAST_ROUTERS, 0, 0x0036, PROFILE_ZDO, 0, p, 3, false);
	permit_was_open = seconds > 0;
	permit_announced = now_ms();
	ev_network();
	logf_("permit join: %d s", seconds);
}

void net_tick(void)
{
	int64_t now = now_ms();

	switch (state) {
	case S_STATUS:
		if (!net.c6_known)
			return;
		if (net.formed) {
			radio_configure();
			state = S_UP;
			next_link_status = now + 1000;
			next_mtorr = now + 3000;
			/* finish what a restart broke off; sleeping devices wait for their next frame */
			for (int i = 0; i < MAX_DEVICES; i++)
				if (devs[i].used && devs[i].joined && !devs[i].left && !devs[i].interviewed &&
				    !dev_sleepy(&devs[i]))
					dev_interview(&devs[i]);
		} else if (form_channel || net.channel) {
			net_form(net.channel ? net.channel : form_channel);
			radio_configure();
			state = S_UP;
			next_link_status = now + 1000;
			next_mtorr = now + 3000;
		} else {
			/* an energy scan picks the channel */
			struct zb_config c = { .channel = 15, .tx_power_dbm = net.power, .pan_id = 0xffff,
					       .short_addr = 0xfffe };
			struct zb_ed_scan s = { .channels = 1u << 11 | 1u << 15 | 1u << 20 | 1u << 25,
						.duration_ms = 300 };

			memcpy(c.ext_addr, net.c6_ext, 8);
			radio_cmd(ZB_CMD_CONFIG, &c, sizeof(c));
			radio_cmd(ZB_CMD_ENABLE, NULL, 0);
			radio_cmd(ZB_CMD_ED_SCAN, &s, sizeof(s));
			state = S_SCAN;
		}
		return;
	case S_SCAN:
		return;
	case S_UP:
		break;
	}
	if (sniff_mode())
		return;		/* paused while the radio is elsewhere */

	if (permit_was_open && !permit_open()) {
		permit_was_open = false;
		ev_network();
		logf_("permit join: closed");
	}
	if (now >= next_link_status) {
		send_link_status();
		next_link_status = now + 15000;
	}
	if (now >= next_mtorr || (mtorr_soon && now >= mtorr_soon))
		net_mtorr();
	for (int i = 0; i < MAX_APSQ; i++) {
		struct apsq *q = &apsq[i];

		if (!q->used || now < q->next)
			continue;
		if (q->tries >= APS_RETRIES) {
			logv("0x%04x: no APS ack for %u", q->dst, q->counter);
			q->used = false;
			continue;
		}
		q->tries++;
		q->next = now + (q->sleepy ? 9000 : 1600);
		nwk_send(q->dst, NWK_DATA, q->buf, q->len, q->nflags);
	}
	interview_tick();
	if (net.nwk_counter + 16 >= net.nwk_saved || net.aps_counter + 16 >= net.aps_saved)
		net_save();
	(void)permit_announced;
}
