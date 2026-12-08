/* SPDX-License-Identifier: MIT */
/*
 * api.c — the socket zigbeed's clients use: JSON lines over a Unix stream
 * socket, several clients at once. A request is {"id": N, "cmd": "...", ...};
 * the reply {"id": N, "ok": true, "result": ...} or {"id": N, "ok": false,
 * "error": "..."}. Events, for the clients that subscribed, are
 * {"event": "...", ...}. The commands are listed in docs/ZIGBEE.md.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "../esp_zb_proto.h"
#include "zcl.h"
#include "zigbeed.h"

#define IN_MAX		4096
#define OUT_SOFT	(128 * 1024)	/* past this, frame events are skipped for the client */
#define OUT_HARD	(512 * 1024)	/* past this, the client is dropped */

struct client {
	int fd;
	char in[IN_MAX];
	int inlen;
	char *out;
	size_t outlen, outcap;
	uint32_t subs;
};

int listen_fd = -1;
static struct client clients[MAX_CLIENTS];
static struct jdoc req_doc;
static struct { bool used; int client; long long id; } scan_wait;

void ev_network(void);

int api_listen(const char *path)
{
	struct sockaddr_un sa = { .sun_family = AF_UNIX };

	for (int i = 0; i < MAX_CLIENTS; i++)
		clients[i].fd = -1;
	snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", path);
	unlink(path);
	listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (listen_fd < 0 || bind(listen_fd, (struct sockaddr *)&sa, sizeof(sa)) || listen(listen_fd, 4)) {
		logf_("socket %s: %s", path, strerror(errno));
		return -1;
	}
	chmod(path, 0666);
	fcntl(listen_fd, F_SETFL, O_NONBLOCK);
	return 0;
}

static void client_close(int i)
{
	struct client *c = &clients[i];

	if (c->fd >= 0)
		close(c->fd);
	free(c->out);
	memset(c, 0, sizeof(*c));
	c->fd = -1;
	for (int t = 0; t < MAX_TXNS; t++)
		if (txns[t].used && txns[t].client == i)
			txns[t].client = -1;
	if (scan_wait.used && scan_wait.client == i)
		scan_wait.used = false;
}

void api_accept(void)
{
	int fd = accept(listen_fd, NULL, NULL);

	if (fd < 0)
		return;
	for (int i = 0; i < MAX_CLIENTS; i++) {
		if (clients[i].fd < 0) {
			memset(&clients[i], 0, sizeof(clients[i]));
			clients[i].fd = fd;
			fcntl(fd, F_SETFL, O_NONBLOCK);
			return;
		}
	}
	close(fd);	/* full */
}

int api_fds(int *fds, short *events, int *idx, int max)
{
	int n = 0;

	for (int i = 0; i < MAX_CLIENTS && n < max; i++) {
		if (clients[i].fd < 0)
			continue;
		fds[n] = clients[i].fd;
		events[n] = POLLIN | (clients[i].outlen ? POLLOUT : 0);
		idx[n] = i;
		n++;
	}
	return n;
}

static void send_text(int i, const char *s, size_t n)
{
	struct client *c = &clients[i];

	if (c->fd < 0)
		return;
	if (c->outlen + n + 1 > OUT_HARD) {
		logf_("client %d does not read: dropped", i);
		client_close(i);
		return;
	}
	if (c->outlen + n + 1 > c->outcap) {
		size_t cap = c->outcap ? c->outcap : 4096;
		char *nb;

		while (cap < c->outlen + n + 1)
			cap *= 2;
		if (!(nb = realloc(c->out, cap)))
			return;
		c->out = nb;
		c->outcap = cap;
	}
	memcpy(c->out + c->outlen, s, n);
	c->outlen += n;
	c->out[c->outlen++] = '\n';
}

static void flush(int i)
{
	struct client *c = &clients[i];
	ssize_t w;

	if (c->fd < 0 || !c->outlen)
		return;
	w = write(c->fd, c->out, c->outlen);
	if (w < 0) {
		if (errno != EAGAIN && errno != EINTR)
			client_close(i);
		return;
	}
	memmove(c->out, c->out + w, c->outlen - w);
	c->outlen -= w;
}

void api_reply(int client, long long id, bool ok, const char *error, const char *result_json)
{
	struct jbuf b;

	if (client < 0 || client >= MAX_CLIENTS || clients[client].fd < 0)
		return;
	jb_init(&b);
	jb_obj(&b, NULL);
	jb_int(&b, "id", id);
	jb_bool(&b, "ok", ok);
	if (!ok)
		jb_str(&b, "error", error ? error : "failed");
	if (result_json)
		jb_raw(&b, "result", result_json);
	jb_end_obj(&b);
	if (!b.oom)
		send_text(client, b.buf, b.len);
	jb_free(&b);
	flush(client);
}

bool api_wants(uint32_t mask)
{
	for (int i = 0; i < MAX_CLIENTS; i++)
		if (clients[i].fd >= 0 && (clients[i].subs & mask))
			return true;
	return false;
}

void api_event(uint32_t mask, const char *name, struct jbuf *members)
{
	struct jbuf b;

	jb_init(&b);
	jb_obj(&b, NULL);
	jb_str(&b, "event", name);
	if (members && members->len)
		jb_raw(&b, NULL, members->buf);	/* members come with their own commas */
	jb_end_obj(&b);
	if (!b.oom) {
		for (int i = 0; i < MAX_CLIENTS; i++) {
			struct client *c = &clients[i];

			if (c->fd < 0 || !(c->subs & mask))
				continue;
			if (mask == EV_FRAME && c->outlen > OUT_SOFT)
				continue;
			send_text(i, b.buf, b.len);
			flush(i);
		}
	}
	jb_free(&b);
}

/* ---- requests ----------------------------------------------------------------- */

static void ok_json(int client, long long id, struct jbuf *b)
{
	api_reply(client, id, !b->oom, b->oom ? "out of memory" : NULL, b->len ? b->buf : "null");
}

static struct dev *need_dev(int client, long long id, const struct jnode *r)
{
	const char *s = json_str(r, "device", NULL);
	struct dev *d = dev_find(s);

	if (!d)
		api_reply(client, id, false, s ? "no such device" : "no device given", NULL);
	return d;
}

static uint8_t pick_ep(const struct dev *d, const struct jnode *r, uint16_t cluster)
{
	int ep = json_num(r, "ep", 0);

	if (ep > 0 && ep < 241)
		return ep;
	if ((ep = dev_ep_for(d, cluster)))
		return ep;
	return d->nep ? d->eps[0].id : 1;
}

static int unhex(const char *s, uint8_t *out, int max)
{
	int n = 0;

	while (s && s[0] && s[1] && n < max) {
		unsigned v;

		if (sscanf(s, "%2x", &v) != 1)
			return -1;
		out[n++] = v;
		s += 2;
	}
	return s && s[0] ? -1 : n;
}

/* A ZCL command that waits for the device's answer. */
static void zcl_request(int client, long long id, struct dev *d, uint8_t ep, uint16_t cluster, uint8_t fc,
			uint16_t manuf, uint8_t cmd, const uint8_t *p, int len)
{
	int t = txn_new(client, id, TX_ZCL, dev_sleepy(d) ? 20000 : 6000);

	if (t < 0) {
		api_reply(client, id, false, "busy", NULL);
		return;
	}
	if (zcl_send(d, ep, cluster, fc, manuf, cmd, p, len, t) < 0) {
		txns[t].used = false;
		api_reply(client, id, false, "cannot send", NULL);
	}
}

static void network_json(struct jbuf *b)
{
	char s[24];
	int n = 0;

	for (int i = 0; i < MAX_DEVICES; i++)
		n += devs[i].used;
	jb_obj(b, NULL);
	jb_bool(b, "formed", net.formed);
	jb_bool(b, "radio", net.radio_on);
	/* network; or discover or listen: the radio is elsewhere, the network waits */
	jb_str(b, "radio_mode", sniff_mode() == SNIFF_DISCOVER ? "discover" : sniff_mode() ? "listen" : "network");
	jb_int(b, "radio_channel", radio_channel());
	jb_int(b, "channel", net.channel);
	snprintf(s, sizeof(s), "0x%04x", net.pan);
	jb_str(b, "pan", s);
	ext_str(net.ext_pan, s);
	jb_str(b, "ext_pan", s);
	ext_str(net.ext, s);
	jb_str(b, "ieee", s);
	jb_int(b, "power", net.power);
	jb_int(b, "permit_join", net.permit_until > now_ms() ? (net.permit_until - now_ms() + 999) / 1000 : 0);
	jb_int(b, "devices", n);
	jb_end_obj(b);
}

void api_scan_done(const struct zb_ed_done *d)
{
	struct jbuf b;

	if (!scan_wait.used)
		return;
	scan_wait.used = false;
	jb_init(&b);
	jb_obj(&b, NULL);
	jb_obj(&b, "energy");
	for (int i = 0; i < 16; i++) {
		char k[4];

		if (!(d->channels & (1u << (11 + i))))
			continue;
		snprintf(k, sizeof(k), "%d", 11 + i);
		jb_int(&b, k, d->dbm[i]);
	}
	jb_end_obj(&b);
	jb_end_obj(&b);
	ok_json(scan_wait.client, scan_wait.id, &b);
	jb_free(&b);
	/* the scan left our channel: back on it */
	radio_configure();
}

/* Whether word is one of the words in list (separated by spaces). */
static bool is_one_of(const char *word, const char *list)
{
	size_t n = strlen(word);

	for (const char *p = list; *p; ) {
		const char *e = strchr(p, ' ');
		size_t k = e ? (size_t)(e - p) : strlen(p);

		if (k == n && !strncmp(p, word, n))
			return true;
		p += k + (e ? 1 : 0);
	}
	return false;
}

static void handle(int client, const struct jnode *r)
{
	long long id = json_num(r, "id", 0);
	const char *cmd = json_str(r, "cmd", "");
	struct jbuf b;
	struct dev *d;

	jb_init(&b);
	/* while the radio listens elsewhere, nothing that needs the network */
	if (sniff_mode() && !is_one_of(cmd, "network devices device set rename subscribe frames frame capture "
					     "discover listen networks stop")) {
		api_reply(client, id, false, sniff_mode() == SNIFF_DISCOVER ?
			  "discovering: the network is paused until it is done (or stop)" :
			  "listening: the network is paused until listening stops (stop)", NULL);
		jb_free(&b);
		return;
	}
	if (!strcmp(cmd, "network")) {
		network_json(&b);
		ok_json(client, id, &b);
	} else if (!strcmp(cmd, "permit_join")) {
		net_permit(json_num(r, "seconds", 180));
		network_json(&b);
		ok_json(client, id, &b);
	} else if (!strcmp(cmd, "devices")) {
		jb_arr(&b, NULL);
		for (int i = 0; i < MAX_DEVICES; i++)
			if (devs[i].used)
				dev_json(&b, NULL, &devs[i], json_bool(r, "full", false));
		jb_end_arr(&b);
		ok_json(client, id, &b);
	} else if (!strcmp(cmd, "device")) {
		if ((d = need_dev(client, id, r))) {
			dev_json(&b, NULL, d, true);
			ok_json(client, id, &b);
		}
	} else if (!strcmp(cmd, "set") || !strcmp(cmd, "rename")) {
		if ((d = need_dev(client, id, r))) {
			const char *name = json_str(r, "name", NULL), *room = json_str(r, "room", NULL);
			struct dev *o = name ? dev_find(name) : NULL;

			if (name && o && o != d) {
				api_reply(client, id, false, "that name is taken", NULL);
			} else if (name && (strlen(name) >= sizeof(d->name) || strchr(name, ':'))) {
				api_reply(client, id, false, "names are up to 31 bytes, without ':'", NULL);
			} else {
				if (name)
					snprintf(d->name, sizeof(d->name), "%s", name);
				if (room)
					snprintf(d->room, sizeof(d->room), "%s", room);
				dev_dirty();
				dev_json(&b, NULL, d, false);
				ok_json(client, id, &b);
			}
		}
	} else if (!strcmp(cmd, "remove")) {
		if ((d = need_dev(client, id, r))) {
			if (json_bool(r, "force", false) || d->left || !d->joined) {
				dev_remove(d);
				api_reply(client, id, true, NULL, NULL);
			} else {
				int t = txn_new(client, id, TX_LEAVE, dev_sleepy(d) ? 20000 : 8000);

				if (t < 0)
					api_reply(client, id, false, "busy", NULL);
				else
					dev_leave(d, t);
			}
		}
	} else if (!strcmp(cmd, "on") || !strcmp(cmd, "off") || !strcmp(cmd, "toggle")) {
		if ((d = need_dev(client, id, r))) {
			uint8_t c = !strcmp(cmd, "off") ? 0x00 : !strcmp(cmd, "on") ? 0x01 : 0x02;

			zcl_request(client, id, d, pick_ep(d, r, CL_ONOFF), CL_ONOFF, ZCL_SPECIFIC, 0, c, NULL, 0);
		}
	} else if (!strcmp(cmd, "level")) {
		if ((d = need_dev(client, id, r))) {
			double pct = json_num(r, "level", -1), tm = json_num(r, "time", 0.4);
			uint8_t p[3];

			if (pct < 0 || pct > 100 || tm < 0 || tm > 6000) {
				api_reply(client, id, false, "level is 0..100, time in seconds", NULL);
			} else {
				p[0] = (uint8_t)(pct * 254 / 100 + 0.5);
				put16(p + 1, (uint16_t)(tm * 10 + 0.5));
				zcl_request(client, id, d, pick_ep(d, r, CL_LEVEL), CL_LEVEL, ZCL_SPECIFIC, 0, 0x04, p, 3);
			}
		}
	} else if (!strcmp(cmd, "color_temp")) {
		if ((d = need_dev(client, id, r))) {
			double k = json_num(r, "kelvin", 0), tm = json_num(r, "time", 0.4);
			uint8_t p[4];

			if (k < 1000 || k > 10000) {
				api_reply(client, id, false, "kelvin is 1000..10000", NULL);
			} else {
				put16(p, (uint16_t)(1000000 / k + 0.5));
				put16(p + 2, (uint16_t)(tm * 10 + 0.5));
				zcl_request(client, id, d, pick_ep(d, r, CL_COLOR), CL_COLOR, ZCL_SPECIFIC, 0, 0x0a, p, 4);
			}
		}
	} else if (!strcmp(cmd, "identify")) {
		if ((d = need_dev(client, id, r))) {
			uint8_t p[2];

			put16(p, (uint16_t)json_num(r, "seconds", 10));
			zcl_request(client, id, d, pick_ep(d, r, CL_IDENTIFY), CL_IDENTIFY, ZCL_SPECIFIC, 0, 0x00, p, 2);
		}
	} else if (!strcmp(cmd, "read")) {
		if ((d = need_dev(client, id, r))) {
			uint16_t cl = json_num(r, "cluster", 0);
			const struct jnode *a = json_get(r, "attrs");
			uint8_t p[64];
			int n = 0;

			for (const struct jnode *c = a ? a->child : NULL; c && n + 2 <= (int)sizeof(p); c = c->next, n += 2)
				put16(p + n, (uint16_t)c->num);
			uint16_t manuf = json_num(r, "manufacturer", 0);

			if (!n)
				api_reply(client, id, false, "no attrs given", NULL);
			else
				zcl_request(client, id, d, pick_ep(d, r, cl), cl, manuf ? ZCL_MANUF : 0, manuf,
					    ZCL_READ, p, n);
		}
	} else if (!strcmp(cmd, "write")) {
		if ((d = need_dev(client, id, r))) {
			uint16_t cl = json_num(r, "cluster", 0), manuf = json_num(r, "manufacturer", 0);
			int type = zcl_type_parse(json_str(r, "type", ""));
			uint8_t p[80];
			int n;

			put16(p, (uint16_t)json_num(r, "attr", 0));
			p[2] = type;
			if (type < 0 || (n = zcl_value_encode(type, json_get(r, "value"), p + 3, sizeof(p) - 3)) < 0)
				api_reply(client, id, false, "type and value do not fit", NULL);
			else
				zcl_request(client, id, d, pick_ep(d, r, cl), cl, manuf ? ZCL_MANUF : 0, manuf, ZCL_WRITE, p, n + 3);
		}
	} else if (!strcmp(cmd, "command")) {
		if ((d = need_dev(client, id, r))) {
			uint16_t cl = json_num(r, "cluster", 0), manuf = json_num(r, "manufacturer", 0);
			uint8_t p[80], fc = 0;
			int n = unhex(json_str(r, "payload", ""), p, sizeof(p));

			if (json_bool(r, "specific", true))
				fc |= ZCL_SPECIFIC;
			if (manuf)
				fc |= ZCL_MANUF;
			if (json_bool(r, "to_client", false))
				fc |= ZCL_TO_CLIENT;
			if (n < 0)
				api_reply(client, id, false, "payload is hex", NULL);
			else
				zcl_request(client, id, d, pick_ep(d, r, cl), cl, fc, manuf, json_num(r, "command", 0), p, n);
		}
	} else if (!strcmp(cmd, "report")) {
		if ((d = need_dev(client, id, r))) {
			uint16_t cl = json_num(r, "cluster", 0);
			int type = zcl_type_parse(json_str(r, "type", ""));
			uint8_t p[16];
			int n = 0;

			if (type < 0) {
				api_reply(client, id, false, "no type", NULL);
			} else {
				p[n++] = 0;
				put16(p + n, (uint16_t)json_num(r, "attr", 0));
				n += 2;
				p[n++] = type;
				put16(p + n, (uint16_t)json_num(r, "min", 1));
				n += 2;
				put16(p + n, (uint16_t)json_num(r, "max", 300));
				n += 2;
				if (zcl_type_analog(type)) {
					long long ch = json_num(r, "change", 1);
					int sz = zcl_value_size(type, NULL, 8);

					for (int i = 0; i < sz; i++)
						p[n++] = (uint8_t)(ch >> (8 * i));
				}
				zcl_request(client, id, d, pick_ep(d, r, cl), cl, 0, 0, ZCL_CONFIG_REPORT, p, n);
			}
		}
	} else if (!strcmp(cmd, "bind") || !strcmp(cmd, "zdo")) {
		if ((d = need_dev(client, id, r))) {
			uint8_t p[80];
			uint16_t cl;
			int n, t;

			if (!strcmp(cmd, "bind")) {
				cl = 0x0021;
				memcpy(p, d->ext, 8);
				p[8] = pick_ep(d, r, json_num(r, "cluster", 0));
				put16(p + 9, (uint16_t)json_num(r, "cluster", 0));
				p[11] = 0x03;
				memcpy(p + 12, net.ext, 8);
				p[20] = OUR_EP;
				n = 21;
			} else {
				cl = json_num(r, "cluster", 0);
				n = unhex(json_str(r, "payload", ""), p, sizeof(p));
			}
			if (n < 0 || cl & 0x8000) {
				api_reply(client, id, false, "cluster is a request, payload hex without the TSN", NULL);
			} else if ((t = txn_new(client, id, TX_ZDO, dev_sleepy(d) ? 20000 : 6000)) < 0) {
				api_reply(client, id, false, "busy", NULL);
			} else {
				zdo_send(d, cl, p, n, t);
			}
		}
	} else if (!strcmp(cmd, "interview")) {
		if ((d = need_dev(client, id, r))) {
			dev_interview(d);
			api_reply(client, id, true, NULL, NULL);
		}
	} else if (!strcmp(cmd, "subscribe")) {
		const struct jnode *ev = json_get(r, "events");

		clients[client].subs = 0;
		for (const struct jnode *c = ev ? ev->child : NULL; c; c = c->next) {
			if (c->type != J_STR)
				continue;
			if (!strcmp(c->str, "device")) clients[client].subs |= EV_DEVICE;
			else if (!strcmp(c->str, "report")) clients[client].subs |= EV_REPORT;
			else if (!strcmp(c->str, "frame")) clients[client].subs |= EV_FRAME;
			else if (!strcmp(c->str, "network")) clients[client].subs |= EV_NETWORK;
			else if (!strcmp(c->str, "command")) clients[client].subs |= EV_COMMAND;
		}
		api_reply(client, id, true, NULL, NULL);
	} else if (!strcmp(cmd, "frames")) {
		traffic_json_list(&b, json_num(r, "count", 50), json_num(r, "since", 0));
		ok_json(client, id, &b);
	} else if (!strcmp(cmd, "frame")) {
		if (traffic_json_frame(&b, json_num(r, "frame", 0)))
			api_reply(client, id, false, "no such frame (gone from the ring?)", NULL);
		else
			ok_json(client, id, &b);
	} else if (!strcmp(cmd, "capture")) {
		const char *path = json_str(r, "path", NULL);

		if (traffic_capture(path))
			api_reply(client, id, false, strerror(errno), NULL);
		else
			api_reply(client, id, true, NULL, NULL);
	} else if (!strcmp(cmd, "discover")) {
		int ms = json_num(r, "dwell_ms", 1000);
		const struct jnode *ch = json_get(r, "channels");
		uint32_t mask = 0;

		for (const struct jnode *c = ch ? ch->child : NULL; c; c = c->next)
			if (c->type == J_NUM && c->num >= 11 && c->num <= 26)
				mask |= 1u << (int)c->num;
		if (!ch)
			mask = 0x07fff800u;
		if (ms < 100 || ms > 10000)
			api_reply(client, id, false, "dwell_ms is 100..10000", NULL);
		else if (!mask)
			api_reply(client, id, false, "channels: 11..26", NULL);
		else if (sniff_discover(ms, mask))
			api_reply(client, id, false, "the network is not up yet", NULL);
		else
			api_reply(client, id, true, NULL, NULL);
	} else if (!strcmp(cmd, "listen")) {
		int ch = json_num(r, "channel", 0), secs = json_num(r, "seconds", 600);

		if (ch < 11 || ch > 26)
			api_reply(client, id, false, "channel: 11..26", NULL);
		else if (secs < 1 || secs > 3600)
			api_reply(client, id, false, "seconds is 1..3600", NULL);
		else if (sniff_listen(ch, secs))
			api_reply(client, id, false, "the network is not up yet", NULL);
		else
			api_reply(client, id, true, NULL, NULL);
	} else if (!strcmp(cmd, "stop")) {
		sniff_stop();
		api_reply(client, id, true, NULL, NULL);
	} else if (!strcmp(cmd, "networks")) {
		sniff_json(&b);
		ok_json(client, id, &b);
	} else if (!strcmp(cmd, "scan")) {
		int ms = json_num(r, "duration_ms", 100);
		struct zb_ed_scan s = { .channels = 0x07fff800u, .duration_ms = ms };

		if (scan_wait.used) {
			api_reply(client, id, false, "a scan is running", NULL);
		} else if (ms < 1 || ms > 1000) {
			api_reply(client, id, false, "duration_ms is 1..1000", NULL);
		} else {
			scan_wait.used = true;
			scan_wait.client = client;
			scan_wait.id = id;
			radio_cmd(ZB_CMD_ED_SCAN, &s, sizeof(s));
		}
	} else {
		api_reply(client, id, false, "unknown command", NULL);
	}
	jb_free(&b);
}

void api_client_io(int i, bool readable, bool writable)
{
	struct client *c = &clients[i];

	if (i < 0 || i >= MAX_CLIENTS || c->fd < 0)
		return;
	if (writable)
		flush(i);
	if (!readable)
		return;
	for (;;) {
		ssize_t n = read(c->fd, c->in + c->inlen, IN_MAX - c->inlen);
		char *nl;

		if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
			client_close(i);
			return;
		}
		if (n < 0)
			return;
		c->inlen += n;
		while (c->fd >= 0 && (nl = memchr(c->in, '\n', c->inlen))) {
			int len = nl - c->in;
			struct jnode *root = json_parse(&req_doc, c->in, len);

			if (root && root->type == J_OBJ)
				handle(i, root);
			else if (len)
				api_reply(i, 0, false, "not a JSON object", NULL);
			json_free(&req_doc);
			if (c->fd < 0)
				return;
			memmove(c->in, nl + 1, c->inlen - len - 1);
			c->inlen -= len + 1;
		}
		if (c->inlen == IN_MAX) {
			api_reply(i, 0, false, "line too long", NULL);
			c->inlen = 0;
		}
	}
}
