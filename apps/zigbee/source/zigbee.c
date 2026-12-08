// SPDX-License-Identifier: MIT
/*
 * Zigbee — the app of the Zigbee service (docs/ZIGBEE.md): the devices,
 * adding, editing, removing and controlling them, and the traffic.
 *
 * Everything goes through zigbeed's socket (JSON lines); the app keeps no
 * network state of its own. It reads the socket on the SDK's tick and
 * refreshes the devices when zigbeed says something changed.
 *
 * Screens: Devices (■ options, ▲ add, ✕ traffic), a device (switch, dim,
 * colour temperature, its readings), Edit (name, room, interview, remove),
 * Add device (joining open, the devices that come in), Traffic (live,
 * paused, following one device), a frame in full, Discover (the networks
 * around and their devices, without knowing them first; listening to a
 * channel shows every network's frames in Traffic).
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "whyos.h"
#include "json.h"

#define SOCK_PATH	"/var/run/zigbeed.sock"
#define MAX_DEV		64
#define RING		300
#define MAX_LINES	64

/* ---- the devices as zigbeed gives them --------------------------------------- */

struct zdev {
	char ieee[24], nwk[8], name[32], room[24], kind[12], type[20], model[34], manuf[34], power[10];
	int joined, interviewed, lqi, rssi;
	long seen;			/* seconds ago, -1 never */
	int has_on, on, level, ctemp;	/* level %, K; -1: none */
	int has_temp, has_hum, has_alarm, has_power, battery;
	double temp, hum, watt;
	int alarm;
	char value[40];			/* the list's value */
};

static struct zdev devs[MAX_DEV];
static int ndev;
static int cur;			/* the device of the device screens */
static struct {
	int channel, permit, devices, formed;
	char pan[8];
} netw;

/* ---- the socket --------------------------------------------------------------- */

typedef void (*reply_fn)(const struct jnode *result, int ok, const char *error);

static int fd = -1;
static char inbuf[64 * 1024];
static int inlen;
static long next_id = 1;
static struct { long id; reply_fn fn; } waiting[16];
static struct jdoc doc;
static int connected, refresh_devs, refresh_net;
static long last_try;
static long now_ms;

static void on_event(const struct jnode *ev);

static void sock_close(void)
{
	if (fd >= 0)
		close(fd);
	fd = -1;
	connected = 0;
	inlen = 0;
	for (int i = 0; i < 16; i++)
		waiting[i].id = 0;
}

/* Sends {"id": N, <members>}; fn gets the reply. */
static void req(const char *members, reply_fn fn)
{
	char line[600];
	long id = next_id++;
	int n;

	if (fd < 0)
		return;
	n = snprintf(line, sizeof(line), "{\"id\":%ld%s%s}\n", id, members[0] ? "," : "", members);
	if (n >= (int)sizeof(line) || write(fd, line, n) != n) {
		sock_close();
		return;
	}
	for (int i = 0; i < 16; i++) {
		if (!waiting[i].id) {
			waiting[i].id = id;
			waiting[i].fn = fn;
			return;
		}
	}
}

/* A string as JSON, quoted, into out. */
static const char *jq(const char *s, char *out, int size)
{
	int k = 0;

	out[k++] = '"';
	for (; *s && k < size - 3; s++) {
		if (*s == '"' || *s == '\\')
			out[k++] = '\\';
		if ((unsigned char)*s >= 0x20)
			out[k++] = *s;
	}
	out[k++] = '"';
	out[k] = 0;
	return out;
}

static void dev_cmd(const char *cmd, const char *extra, reply_fn fn)
{
	char m[400], q[80];

	snprintf(m, sizeof(m), "\"cmd\":\"%s\",\"device\":%s%s%s", cmd, jq(devs[cur].ieee, q, sizeof(q)),
		 extra && extra[0] ? "," : "", extra ? extra : "");
	req(m, fn);
}

static void line_in(char *line, int len)
{
	const struct jnode *r = json_parse(&doc, line, len);

	if (!r || r->type != J_OBJ) {
		json_free(&doc);
		return;
	}
	if (json_get(r, "event")) {
		on_event(r);
	} else {
		long id = (long)json_num(r, "id", 0);

		for (int i = 0; i < 16; i++) {
			if (waiting[i].id == id) {
				reply_fn fn = waiting[i].fn;

				waiting[i].id = 0;
				if (fn)
					fn(json_get(r, "result"), json_bool(r, "ok", 0), json_str(r, "error", ""));
				break;
			}
		}
	}
	json_free(&doc);
}

static void sock_poll(void)
{
	for (;;) {
		ssize_t n = read(fd, inbuf + inlen, sizeof(inbuf) - 1 - inlen);
		char *nl;

		if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
			sock_close();
			wos_log("zigbeed went away");
			return;
		}
		if (n < 0)
			return;
		inlen += n;
		while (fd >= 0 && (nl = memchr(inbuf, '\n', inlen))) {
			int len = nl - inbuf;

			line_in(inbuf, len);
			if (fd < 0)
				return;
			memmove(inbuf, nl + 1, inlen - len - 1);
			inlen -= len + 1;
		}
		if (inlen >= (int)sizeof(inbuf) - 1)
			inlen = 0;	/* a line longer than that: dropped */
	}
}

static void sock_open(void)
{
	struct sockaddr_un sa = { .sun_family = AF_UNIX };

	snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", getenv("ZIGBEED_SOCK") ? getenv("ZIGBEED_SOCK") : SOCK_PATH);
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0 || connect(fd, (struct sockaddr *)&sa, sizeof(sa))) {
		sock_close();
		return;
	}
	fcntl(fd, F_SETFL, O_NONBLOCK);
	connected = 1;
	req("\"cmd\":\"subscribe\",\"events\":[\"device\",\"report\",\"network\",\"frame\",\"command\"]", 0);
	refresh_devs = refresh_net = 1;
}

/* ---- what zigbeed says --------------------------------------------------------- */

static void kind_word(const struct zdev *d, char *out, int size)
{
	const char *k = d->kind;

	snprintf(out, size, "%c%s", k[0] ? k[0] - 32 : 'D', k[0] ? k + 1 : "evice");
}

static void make_value(struct zdev *d)
{
	char *v = d->value;
	int n = sizeof(d->value);

	v[0] = 0;
	if (!d->joined) {
		snprintf(v, n, "Offline");
	} else if (d->has_on) {
		if (d->on && d->level >= 0)
			snprintf(v, n, "On · %d %%", d->level);
		else
			snprintf(v, n, "%s", d->on ? "On" : "Off");
		if (d->has_power)
			snprintf(v + strlen(v), n - strlen(v), " · %.1f W", d->watt);
	} else if (d->has_temp) {
		snprintf(v, n, "%.1f °C", d->temp);
		if (d->has_hum)
			snprintf(v + strlen(v), n - strlen(v), " · %.0f %%", d->hum);
	} else if (d->has_alarm) {
		snprintf(v, n, "%s", d->alarm ? (strcmp(d->kind, "motion") ? "Open" : "Motion") :
					     (strcmp(d->kind, "motion") ? "Closed" : "Still"));
	} else if (!d->interviewed) {
		snprintf(v, n, "Asking…");
	}
	if (d->battery >= 0 && d->battery < 15 && strlen(v) < 20)
		snprintf(v + strlen(v), n - strlen(v), "%sBattery %d %%", v[0] ? " · " : "", d->battery);
}

static void take_state(struct zdev *d, const struct jnode *st)
{
	const struct jnode *x;

	if ((x = json_get(st, "on"))) {
		d->has_on = 1;
		d->on = x->num != 0;
	}
	if ((x = json_get(st, "level")))
		d->level = (int)x->num;
	if ((x = json_get(st, "color_temp")))
		d->ctemp = (int)x->num;
	if ((x = json_get(st, "temperature"))) {
		d->has_temp = 1;
		d->temp = x->num;
	}
	if ((x = json_get(st, "humidity"))) {
		d->has_hum = 1;
		d->hum = x->num;
	}
	if ((x = json_get(st, "alarm"))) {
		d->has_alarm = 1;
		d->alarm = x->num != 0;
	}
	if ((x = json_get(st, "battery")))
		d->battery = (int)x->num;
	if ((x = json_get(st, "power"))) {
		d->has_power = 1;
		d->watt = x->num;
	}
	make_value(d);
}

static void take_dev(struct zdev *d, const struct jnode *o)
{
	memset(d, 0, sizeof(*d));
	snprintf(d->ieee, sizeof(d->ieee), "%s", json_str(o, "ieee", ""));
	snprintf(d->nwk, sizeof(d->nwk), "%s", json_str(o, "nwk", ""));
	snprintf(d->name, sizeof(d->name), "%s", json_str(o, "name", ""));
	snprintf(d->room, sizeof(d->room), "%s", json_str(o, "room", ""));
	snprintf(d->kind, sizeof(d->kind), "%s", json_str(o, "kind", ""));
	snprintf(d->type, sizeof(d->type), "%s", json_str(o, "type", ""));
	snprintf(d->model, sizeof(d->model), "%s", json_str(o, "model", ""));
	snprintf(d->manuf, sizeof(d->manuf), "%s", json_str(o, "manufacturer", ""));
	snprintf(d->power, sizeof(d->power), "%s", json_str(o, "power", ""));
	d->joined = json_bool(o, "joined", 0);
	d->interviewed = json_bool(o, "interviewed", 0);
	d->lqi = (int)json_num(o, "lqi", 0);
	d->rssi = (int)json_num(o, "rssi", 0);
	d->seen = (long)json_num(o, "seen_ago", -1);
	d->level = d->ctemp = d->battery = -1;
	take_state(d, json_get(o, "state"));
}

static const char *label(const struct zdev *d)
{
	return d->name[0] ? d->name : d->model[0] ? d->model : d->nwk;
}

static void got_devices(const struct jnode *r, int ok, const char *err)
{
	char keep[24];

	if (!ok || !r || r->type != J_ARR)
		return;
	snprintf(keep, sizeof(keep), "%s", ndev ? devs[cur].ieee : "");
	ndev = 0;
	for (const struct jnode *o = r->child; o && ndev < MAX_DEV; o = o->next)
		take_dev(&devs[ndev++], o);
	/* the device screens follow their device, wherever it went in the list */
	for (int i = 0; i < ndev; i++)
		if (!strcmp(devs[i].ieee, keep))
			cur = i;
	if (cur >= ndev)
		cur = ndev ? ndev - 1 : 0;
}

static void got_network(const struct jnode *r, int ok, const char *err)
{
	if (!ok || !r)
		return;
	netw.channel = (int)json_num(r, "channel", 0);
	netw.permit = (int)json_num(r, "permit_join", 0);
	netw.devices = (int)json_num(r, "devices", 0);
	netw.formed = json_bool(r, "formed", 0);
	snprintf(netw.pan, sizeof(netw.pan), "%s", json_str(r, "pan", ""));
}

/* the reply to a command: say what went wrong */
static void done(const struct jnode *r, int ok, const char *err)
{
	char line[96];

	if (ok)
		return;
	snprintf(line, sizeof(line), "%s", err && err[0] ? err : "Failed");
	if (line[0] >= 'a' && line[0] <= 'z')
		line[0] -= 32;
	wos_message(line);
	wos_log(line);
	refresh_devs = 1;
}

/* ---- the add screen's devices -------------------------------------------------- */

static struct { char ieee[24], model[34], status[24]; } joins[8];
static int njoins;
static long permit_until;	/* ms */

static void join_seen(const struct jnode *dv, const char *what)
{
	const char *ieee = json_str(dv, "ieee", "");
	int i;

	for (i = 0; i < njoins; i++)
		if (!strcmp(joins[i].ieee, ieee))
			break;
	if (i == njoins) {
		if (njoins == 8 || strcmp(what, "joining"))
			return;	/* only those that join while the screen is open */
		njoins++;
		snprintf(joins[i].ieee, sizeof(joins[i].ieee), "%s", ieee);
	}
	snprintf(joins[i].model, sizeof(joins[i].model), "%s", json_str(dv, "model", ""));
	snprintf(joins[i].status, sizeof(joins[i].status), "%s",
		 !strcmp(what, "interviewed") ? "Ready" : !strcmp(what, "interview failed") ? "No reply" :
		 !strcmp(what, "joining") ? "Joining" : "Asking what it is");
}

/* ---- the traffic ---------------------------------------------------------------- */

struct frame {
	long id;
	char time[13], from[24], to[24], layer[5], what[64], error[24];
	int rssi, tx, foreign;	/* foreign: another network's */
};

static struct frame ring[RING];
static int rhead, rlen;		/* oldest at rhead */
static int listen_ch;		/* listening there (Discover): every network's frames */
static int paused, focus = -1;	/* focus: index from the oldest, while paused */
static char follow[32];		/* a device's label: only its frames */
static int fresh_after_pause;

static struct frame *rget(int i)
{
	return &ring[(rhead + i) % RING];
}

static void take_frame(const struct jnode *f)
{
	long id = (long)json_num(f, "id", 0);
	struct frame *e = NULL;

	/* a sent frame comes again when it failed: update it */
	for (int i = rlen - 1; i >= 0 && i >= rlen - 40; i--)
		if (rget(i)->id == id)
			e = rget(i);
	if (!e) {
		if (rlen == RING) {
			rhead = (rhead + 1) % RING;
			rlen--;
			if (paused && focus > 0)
				focus--;
		}
		e = rget(rlen++);
		if (paused)
			fresh_after_pause++;
	}
	e->id = id;
	snprintf(e->time, sizeof(e->time), "%s", json_str(f, "time", "") + 3);	/* mm:ss.mmm */
	snprintf(e->from, sizeof(e->from), "%s", json_str(f, "from", ""));
	snprintf(e->to, sizeof(e->to), "%s", json_str(f, "to", ""));
	snprintf(e->layer, sizeof(e->layer), "%s", json_str(f, "layer", ""));
	e->foreign = json_bool(f, "foreign", 0);
	if (e->foreign && json_str(f, "pan", NULL))
		snprintf(e->what, sizeof(e->what), "PAN %s · %s", json_str(f, "pan", "") + 2, json_str(f, "what", ""));
	else
		snprintf(e->what, sizeof(e->what), "%s", json_str(f, "what", ""));
	snprintf(e->error, sizeof(e->error), "%s", json_str(f, "error", ""));
	e->tx = !strcmp(json_str(f, "dir", ""), "tx");
	e->rssi = (int)json_num(f, "rssi", 0);
}

static void got_frames(const struct jnode *r, int ok, const char *err)
{
	if (!ok || !r)
		return;
	for (const struct jnode *f = r->child; f; f = f->next)
		take_frame(f);
}

static int shown(const struct frame *e)
{
	return !follow[0] || !strcmp(e->from, follow) || !strcmp(e->to, follow);
}

static void on_event(const struct jnode *ev)
{
	const char *name = json_str(ev, "event", "");

	if (!strcmp(name, "frame")) {
		take_frame(ev);
	} else if (!strcmp(name, "device")) {
		const char *what = json_str(ev, "what", "");
		const struct jnode *dv = json_get(ev, "device");
		char line[96];

		join_seen(dv, what);
		if (!strcmp(what, "interviewed") || !strcmp(what, "left") || !strcmp(what, "removed")) {
			snprintf(line, sizeof(line), "%s: %s", json_str(dv, "model", json_str(dv, "nwk", "")), what);
			wos_log(line);
		}
		refresh_devs = refresh_net = 1;
	} else if (!strcmp(name, "report")) {
		const char *ieee = json_str(ev, "ieee", "");

		for (int i = 0; i < ndev; i++)
			if (!strcmp(devs[i].ieee, ieee))
				take_state(&devs[i], json_get(ev, "state"));
	} else if (!strcmp(name, "network")) {
		netw.permit = (int)json_num(ev, "permit_join", 0);
		permit_until = now_ms + netw.permit * 1000L;
	} else if (!strcmp(name, "command")) {
		char line[96];

		snprintf(line, sizeof(line), "%s: %s", json_str(ev, "device", ""), json_str(ev, "name", ""));
		wos_log(line);
	}
}

/* ---- screens -------------------------------------------------------------------- */

static wos_screen list_s, control_s, edit_s, pair_s, traffic_s, frame_s;

static const struct wb_icon *icon_for(const struct zdev *d)
{
	if (!strcmp(d->kind, "light"))
		return &r_sun;
	if (!strcmp(d->kind, "plug") || !strcmp(d->kind, "switch"))
		return &r_bolt;
	if (!strcmp(d->kind, "remote"))
		return &r_keyboard;
	if (!strcmp(d->kind, "device"))
		return &r_chip;
	return &r_sensors;
}

/* Devices */

static void list_row(int i, wos_row *r)
{
	static char sub[MAX_DEV][48];
	struct zdev *d = &devs[i];
	char k[16];

	if (!connected) {
		r->label = "Zigbee is off";
		r->sub = "Settings > Connection > Zigbee turns it on";
		r->kind = WOS_ROW_INFO;
		return;
	}
	if (!ndev) {
		r->label = "No devices yet";
		r->sub = "Triangle adds one";
		r->kind = WOS_ROW_INFO;
		return;
	}
	kind_word(d, k, sizeof(k));
	snprintf(sub[i], sizeof(sub[i]), "%s%s%s", k, d->room[0] ? " · " : "", d->room);
	r->label = label(d);
	r->sub = sub[i];
	r->value = d->value;
	r->icon = icon_for(d);
	r->kind = WOS_ROW_OPEN;
}

static void list_update(wos_screen *s)
{
	static char right[32];

	s->n = connected && ndev ? ndev : 1;
	if (connected && netw.formed)
		snprintf(right, sizeof(right), "%d · ch %d", ndev, netw.channel);
	else
		right[0] = 0;
	s->title_right = right;
	/* back from Add device: the network closes again */
	if (permit_until && wos_top() == s) {
		req("\"cmd\":\"permit_join\",\"seconds\":0", got_network);
		permit_until = 0;
	}
}

static void open_control(int i)
{
	if (!connected || !ndev)
		return;
	cur = i;
	control_s.focus = control_s.scroll = 0;
	wos_push(&control_s);
}

static void open_edit(int i)
{
	if (!connected || !ndev)
		return;
	cur = i;
	edit_s.focus = edit_s.scroll = 0;
	wos_push(&edit_s);
}

static void identify(int i)
{
	if (!connected || !ndev)
		return;
	cur = i;
	dev_cmd("identify", "\"seconds\":10", done);
	wos_message("It blinks for 10 s");
}

static void open_traffic(int arg)
{
	(void)arg;
	if (!rlen)
		req("\"cmd\":\"frames\",\"count\":150", got_frames);
	wos_push(&traffic_s);
}

static void follow_dev(int i)
{
	if (!connected || !ndev)
		return;
	snprintf(follow, sizeof(follow), "%s", label(&devs[i]));
	paused = 0;
	open_traffic(0);
}

static void removed(const struct jnode *r, int ok, const char *err)
{
	if (ok) {
		wos_message("Removed");
		refresh_devs = 1;
	} else {
		done(r, ok, err);
	}
}

static void remove_answer(int choice)
{
	if (choice != 1)
		return;
	dev_cmd("remove", devs[cur].joined ? "" : "\"force\":true", removed);
	if (wos_top() == &edit_s)
		wos_pop();
}

static void ask_remove(int i)
{
	char t[64];

	if (!connected || !ndev)
		return;
	cur = i;
	snprintf(t, sizeof(t), "Remove %s?", label(&devs[cur]));
	wos_ask(t, devs[cur].joined ?
		"The badge asks it to leave the network and forgets its name and room. To add it again, reset it and add it." :
		"It is not on the network: the badge only forgets it.",
		"Cancel|Remove", 0, 1, remove_answer);
}

static void open_pair(int arg)
{
	(void)arg;
	if (!connected)
		return;
	njoins = 0;
	req("\"cmd\":\"permit_join\",\"seconds\":180", got_network);
	permit_until = now_ms + 180000;
	pair_s.focus = 1;
	wos_push(&pair_s);
}

static void open_discover(int arg);

static const wos_action list_keys[] = {
	{ WOS_KEY_ENTER, "control", "Open the device" },
	{ WOS_KEY_OPTIONS, "options", "What to do with the device" },
	{ WOS_KEY_MAIN, "add", "Add a device: lets new devices join for 3 minutes", open_pair },
	{ WOS_KEY_SECOND, "traffic", "Watch the frames on the network", open_traffic },
	{ 0 }
};

static const wos_action list_menu[] = {
	{ WOS_KEY_ENTER, "Control", 0, open_control },
	{ WOS_KEY_ENTER, "Edit…", 0, open_edit },
	{ WOS_KEY_ENTER, "Identify", 0, identify },
	{ WOS_KEY_ENTER, "Follow in traffic", 0, follow_dev },
	{ WOS_KEY_ENTER, "Discover networks", 0, open_discover },
	{ WOS_KEY_ENTER, "Remove device…", 0, ask_remove },
	{ 0 }
};

/* A device: control it */

enum { C_POWER, C_LEVEL, C_CTEMP, C_IDENTIFY, C_TEMP, C_HUM, C_ALARM, C_BATTERY, C_WATT, C_SEEN };
static int crow[12], ncrow;

static void control_update(wos_screen *s)
{
	struct zdev *d = &devs[cur];

	ncrow = 0;
	if (d->has_on || !strcmp(d->kind, "light") || !strcmp(d->kind, "plug") || !strcmp(d->kind, "switch"))
		crow[ncrow++] = C_POWER;
	if (!strcmp(d->kind, "light"))
		crow[ncrow++] = C_LEVEL;
	if (d->ctemp >= 0)
		crow[ncrow++] = C_CTEMP;
	if (d->has_temp)
		crow[ncrow++] = C_TEMP;
	if (d->has_hum)
		crow[ncrow++] = C_HUM;
	if (d->has_alarm)
		crow[ncrow++] = C_ALARM;
	if (d->has_power)
		crow[ncrow++] = C_WATT;
	if (d->battery >= 0)
		crow[ncrow++] = C_BATTERY;
	crow[ncrow++] = C_IDENTIFY;
	crow[ncrow++] = C_SEEN;
	s->n = ncrow;
	s->title = label(d);
	s->title_right = d->room;
}

static void control_row(int i, wos_row *r)
{
	static char v[12][40];
	struct zdev *d = &devs[cur];

	r->kind = WOS_ROW_INFO;
	switch (crow[i]) {
	case C_POWER:
		r->label = "Power";
		r->kind = WOS_ROW_SWITCH;
		r->on = d->on;
		r->icon = &r_power;
		break;
	case C_LEVEL:
		r->label = "Brightness";
		snprintf(v[i], 40, d->level >= 0 ? "%d %%" : "-", d->level);
		r->value = v[i];
		r->kind = WOS_ROW_PLAIN;
		r->sub = "Left and right change it";
		r->icon = &r_sun;
		break;
	case C_CTEMP:
		r->label = "Colour temperature";
		snprintf(v[i], 40, "%d K", d->ctemp);
		r->value = v[i];
		r->kind = WOS_ROW_PLAIN;
		r->sub = "Left warmer, right cooler";
		r->icon = &r_palette;
		break;
	case C_IDENTIFY:
		r->label = "Identify";
		r->sub = "It blinks or beeps for 10 s";
		r->kind = WOS_ROW_PLAIN;
		r->icon = &r_info;
		break;
	case C_TEMP:
		r->label = "Temperature";
		snprintf(v[i], 40, "%.2f °C", d->temp);
		r->value = v[i];
		break;
	case C_HUM:
		r->label = "Humidity";
		snprintf(v[i], 40, "%.1f %%", d->hum);
		r->value = v[i];
		break;
	case C_ALARM:
		r->label = strcmp(d->kind, "motion") ? "Contact" : "Motion";
		r->value = d->alarm ? (strcmp(d->kind, "motion") ? "Open" : "Seen") : (strcmp(d->kind, "motion") ? "Closed" : "None");
		break;
	case C_WATT:
		r->label = "Power use";
		snprintf(v[i], 40, "%.1f W", d->watt);
		r->value = v[i];
		break;
	case C_BATTERY:
		r->label = "Battery";
		snprintf(v[i], 40, "%d %%", d->battery);
		r->value = v[i];
		break;
	case C_SEEN:
		r->label = "Last heard";
		if (d->seen < 0)
			snprintf(v[i], 40, "never");
		else
			snprintf(v[i], 40, "%lds ago · LQI %d", d->seen, d->lqi);
		r->value = v[i];
		break;
	}
}

static void power(int arg)
{
	struct zdev *d = &devs[cur];

	(void)arg;
	d->on = !d->on;		/* shown at once; its report confirms it */
	d->has_on = 1;
	make_value(d);
	dev_cmd(d->on ? "on" : "off", "", done);
}

static void control_choose(int i)
{
	if (crow[i] == C_POWER)
		power(0);
	else if (crow[i] == C_IDENTIFY)
		identify(cur);
}

static int control_adjust(int i, int step)
{
	struct zdev *d = &devs[cur];
	char m[64];

	if (crow[i] == C_LEVEL) {
		int l = (d->level < 0 ? 50 : d->level) + step * 10;

		l = l < 0 ? 0 : l > 100 ? 100 : l;
		d->level = l;
		d->on = l > 0;
		make_value(d);
		snprintf(m, sizeof(m), "\"level\":%d,\"time\":0.3", l);
		dev_cmd("level", m, done);
		return 1;
	}
	if (crow[i] == C_CTEMP) {
		int k = d->ctemp + step * 250;

		k = k < 2200 ? 2200 : k > 6500 ? 6500 : k;
		d->ctemp = k;
		snprintf(m, sizeof(m), "\"kelvin\":%d,\"time\":0.3", k);
		dev_cmd("color_temp", m, done);
		return 1;
	}
	return 0;
}

static void control_options(int arg)
{
	(void)arg;
	open_edit(cur);
}

static const wos_action control_keys[] = {
	{ WOS_KEY_LEFTRIGHT, "adjust", "Change brightness or colour temperature" },
	{ WOS_KEY_ENTER, "switch", "Switch the row's setting" },
	{ WOS_KEY_OPTIONS, "edit", "Name, room, remove", control_options },
	{ WOS_KEY_MAIN, "on / off", "Switch it on or off", power },
	{ 0 }
};

/* Edit */

enum { E_NAME, E_ROOM, E_INTERVIEW, E_REMOVE, E_MODEL, E_IEEE, E_NWK, E_TYPE };

static void edit_update(wos_screen *s)
{
	s->n = 8;
	s->title = "Edit";
}

static void edit_row(int i, wos_row *r)
{
	static char v[64];
	struct zdev *d = &devs[cur];

	r->kind = WOS_ROW_INFO;
	switch (i) {
	case E_NAME:
		r->label = "Name";
		r->value = d->name[0] ? d->name : "-";
		r->kind = WOS_ROW_OPEN;
		r->icon = &r_text;
		break;
	case E_ROOM:
		r->label = "Room";
		r->value = d->room[0] ? d->room : "-";
		r->kind = WOS_ROW_OPEN;
		r->icon = &r_user;
		break;
	case E_INTERVIEW:
		r->label = "Ask it again what it is";
		r->sub = d->interviewed ? "Endpoints, clusters, reports" : "Its interview did not finish";
		r->kind = WOS_ROW_PLAIN;
		r->icon = &r_refresh;
		break;
	case E_REMOVE:
		r->label = "Remove device…";
		r->kind = WOS_ROW_PLAIN;
		r->icon = &r_trash;
		break;
	case E_MODEL:
		r->label = "Model";
		snprintf(v, sizeof(v), "%s %s", d->manuf, d->model);
		r->value = v;
		break;
	case E_IEEE:
		r->label = "IEEE";
		r->value = d->ieee;
		break;
	case E_NWK:
		r->label = "Address";
		r->value = d->nwk;
		break;
	case E_TYPE:
		r->label = "Type";
		r->value = d->type;
		break;
	}
}

static const char *set_name(const char *t)
{
	char m[128], q[80];

	if (strlen(t) > 31)
		return "Up to 31 characters";
	if (strchr(t, ':'))
		return "No colons in a name";
	snprintf(devs[cur].name, sizeof(devs[cur].name), "%s", t);
	snprintf(m, sizeof(m), "\"name\":%s", jq(t, q, sizeof(q)));
	dev_cmd("set", m, done);
	return 0;
}

static const char *set_room(const char *t)
{
	char m[128], q[80];

	if (strlen(t) > 23)
		return "Up to 23 characters";
	snprintf(devs[cur].room, sizeof(devs[cur].room), "%s", t);
	snprintf(m, sizeof(m), "\"room\":%s", jq(t, q, sizeof(q)));
	dev_cmd("set", m, done);
	return 0;
}

static void edit_choose(int i)
{
	if (i == E_NAME)
		wos_ask_text("Name", "What the badge and your scripts call it.", devs[cur].name, set_name);
	else if (i == E_ROOM)
		wos_ask_text("Room", "Where it is.", devs[cur].room, set_room);
	else if (i == E_INTERVIEW) {
		dev_cmd("interview", "", done);
		wos_message("Asking it again");
	} else if (i == E_REMOVE)
		ask_remove(cur);
}

static const wos_action edit_keys[] = {
	{ WOS_KEY_ENTER, "change", "Change the row" },
	{ 0 }
};

/* Add device */

static void pair_update(wos_screen *s)
{
	static char right[16];
	long left = permit_until ? (permit_until - now_ms) / 1000 : 0;

	if (left < 0)
		left = 0;
	snprintf(right, sizeof(right), "%ld:%02ld", left / 60, left % 60);
	s->title_right = left ? right : "closed";
	s->n = 1 + njoins;
}

static void pair_row(int i, wos_row *r)
{
	static char sub[8][40];

	if (i == 0) {
		r->label = permit_until > now_ms ? "Open for new devices" : "Closed";
		r->sub = "Reset the device, or hold its pairing button";
		r->kind = WOS_ROW_INFO;
		r->icon = &r_wifi;
		return;
	}
	i--;
	r->label = joins[i].model[0] ? joins[i].model : "New device";
	snprintf(sub[i], sizeof(sub[i]), "%s", joins[i].ieee);
	r->sub = sub[i];
	r->value = joins[i].status;
	r->kind = strcmp(joins[i].status, "Ready") ? WOS_ROW_PLAIN : WOS_ROW_OPEN;
	r->icon = &r_chip;
}

static void pair_choose(int i)
{
	if (i < 1 || strcmp(joins[i - 1].status, "Ready"))
		return;
	for (int k = 0; k < ndev; k++)
		if (!strcmp(devs[k].ieee, joins[i - 1].ieee))
			cur = k;
	wos_ask_text("Name", "What the badge and your scripts call it.", "", set_name);
}

static void pair_more(int arg)
{
	(void)arg;
	req("\"cmd\":\"permit_join\",\"seconds\":180", got_network);
	permit_until = now_ms + 180000;
}

static const wos_action pair_keys[] = {
	{ WOS_KEY_ENTER, "name it", "Give a new device its name" },
	{ WOS_KEY_MAIN, "3 min more", "Keep the network open 3 minutes more", pair_more },
	{ 0 }
};

/* Traffic */

#define T_ROW	30
#define T_TOP	34

static int visible_rows(int h)
{
	return (h - T_TOP - 8) / (T_ROW + 1);
}

/* The indexes of the frames shown, oldest first. */
static int filtered(int *idx, int max)
{
	int n = 0;

	for (int i = 0; i < rlen && n < max; i++)
		if (shown(rget(i)))
			idx[n++] = i;
	return n;
}

static void traffic_paint(int x, int y, int w, int h)
{
	static int idx[RING];
	int n = filtered(idx, RING), rows = visible_rows(h), first, fpos = -1;
	char line[80];
	int cx = 48, cw = w - 96;

	/* the state: live or paused, following */
	if (follow[0]) {
		box(cx, y - 6, cw, 30, 4, WB_COLOR_PINK, 26, WB_COLOR_PINK, 1, 0);
		text(&f_mono14, cx + 12, y + 1, "FOLLOWING", WB_COLOR_PINK, 0);
		text(&f_ui18, cx + 120, y - 1, follow, WB_COLOR_TEXT_HI, 0);
	} else {
		snprintf(line, sizeof(line), "%d frames", n);
		text(&f_mono14, cx + 4, y + 1, line, WB_COLOR_TEXT_LOW, 0);
	}
	text(&f_mono14, cx + cw - (paused ? 100 : 60), y + 1, paused ? "|| PAUSED" : "• LIVE",
	     paused ? WB_COLOR_YELLOW : WB_COLOR_PINK, 0);
	for (int i = 0; i < n; i++)
		if (idx[i] == focus)
			fpos = i;
	if (!paused || fpos < 0)
		first = n > rows ? n - rows : 0;
	else
		first = fpos < rows / 2 ? 0 : fpos - rows / 2;
	if (first + rows > n)
		first = n > rows ? n - rows : 0;
	fill(cx, y + T_TOP - 6, cw, 1, WB_COLOR_LINE);
	for (int r = 0; r < rows && first + r < n; r++) {
		const struct frame *e = rget(idx[first + r]);
		int ry = y + T_TOP + r * (T_ROW + 1);
		uint32_t c = e->error[0] ? WB_COLOR_ERROR : e->foreign ? WB_COLOR_YELLOW :
			     !strcmp(e->layer, "MAC") ? WB_COLOR_TEXT_LOW :
			     !strcmp(e->layer, "ZCL") ? WB_COLOR_TEXT_HI : WB_COLOR_TEXT_MID;
		char buf[64], route[56];

		if (paused && idx[first + r] == focus)
			box(cx, ry - 2, cw, T_ROW, 4, WB_COLOR_CYAN, 30, WB_COLOR_CYAN, 2, 0);
		text(&f_mono14, cx + 8, ry + 6, e->time, WB_COLOR_TEXT_LOW, 0);
		snprintf(route, sizeof(route), "%s → %s", e->from, e->to);
		text(&f_mono14, cx + 104, ry + 6, wb_fit(&f_mono14, route, 210, buf, sizeof(buf)), c, 0);
		text(&f_mono14, cx + 322, ry + 6, e->layer, !strcmp(e->layer, "ZCL") ? WB_COLOR_CYAN : c, 0);
		snprintf(route, sizeof(route), "%s", e->error[0] ? e->error : e->what);
		if (e->error[0] && strcmp(e->error, e->what))
			snprintf(route, sizeof(route), "%s · %s", e->what, e->error);
		text(&f_mono14, cx + 364, ry + 6, wb_fit(&f_mono14, route, cw - 364 - 56, buf, sizeof(buf)), c, 0);
		if (!e->tx) {
			snprintf(buf, sizeof(buf), "%d", e->rssi);
			text(&f_mono14, cx + cw - 8 - text_w(&f_mono14, buf, 0), ry + 6, buf, WB_COLOR_TEXT_LOW, 0);
		} else {
			text(&f_mono14, cx + cw - 8 - text_w(&f_mono14, "tx", 0), ry + 6, "tx", WB_COLOR_TEXT_LOW, 0);
		}
	}
	if (paused && fresh_after_pause) {
		snprintf(line, sizeof(line), "%d new below", fresh_after_pause);
		box(cx + cw - 170, y + h - 34, 170, 28, 4, WB_COLOR_SURFACE2, 255, WB_COLOR_YELLOW, 1, 0);
		text(&f_mono14, cx + cw - 158, y + h - 28, line, WB_COLOR_YELLOW, 0);
	}
}

static void pause_toggle(int arg)
{
	(void)arg;
	paused = !paused;
	fresh_after_pause = 0;
	if (paused) {
		static int idx[RING];
		int n = filtered(idx, RING);

		focus = n ? idx[n - 1] : -1;
	}
}

static int traffic_key(int code, int ch)
{
	static int idx[RING];
	int n, pos = -1;

	(void)ch;
	if (code != WOS_KEY_UP && code != WOS_KEY_DOWN)
		return 0;
	n = filtered(idx, RING);
	if (!n)
		return 1;
	if (!paused)
		pause_toggle(0);	/* moving through the frames stops the stream */
	for (int i = 0; i < n; i++)
		if (idx[i] == focus)
			pos = i;
	pos = pos < 0 ? n - 1 : pos + (code == WOS_KEY_UP ? -1 : 1);
	pos = pos < 0 ? 0 : pos >= n ? n - 1 : pos;
	focus = idx[pos];
	return 1;
}

static void follow_toggle(int arg)
{
	(void)arg;
	if (follow[0]) {
		follow[0] = 0;
		return;
	}
	if (paused && focus >= 0 && focus < rlen) {
		const struct frame *e = rget(focus);

		snprintf(follow, sizeof(follow), "%s", strcmp(e->from, "Badge") ? e->from : e->to);
	} else {
		wos_message("Pause and pick a frame first");
	}
}

/* a frame in full */
static char flines[MAX_LINES][96];
static uint32_t fcolor[MAX_LINES];
static int nflines;
static long frame_id;

static void fadd(uint32_t c, const char *s)
{
	if (nflines < MAX_LINES) {
		snprintf(flines[nflines], sizeof(flines[0]), "%s", s);
		fcolor[nflines++] = c;
	}
}

static void got_frame(const struct jnode *r, int ok, const char *err)
{
	char line[128];
	const char *raw;
	int len;

	nflines = 0;
	if (!ok || !r) {
		fadd(WB_COLOR_ERROR, "This frame is gone from the ring.");
		return;
	}
	snprintf(line, sizeof(line), "%s → %s: %s", json_str(r, "from", ""), json_str(r, "to", ""), json_str(r, "what", ""));
	fadd(WB_COLOR_TEXT_HI, line);
	if (json_str(r, "error", NULL)) {
		snprintf(line, sizeof(line), "%s", json_str(r, "error", ""));
		fadd(WB_COLOR_ERROR, line);
	}
	for (const struct jnode *l = json_get(r, "layers") ? json_get(r, "layers")->child : NULL; l; l = l->next) {
		snprintf(line, sizeof(line), "%-4s %s", json_str(l, "name", ""), json_str(l, "summary", ""));
		fadd(!strcmp(json_str(l, "name", ""), "ZCL") ? WB_COLOR_CYAN : WB_COLOR_TEXT_MID, line);
		for (const struct jnode *f = json_get(l, "fields") ? json_get(l, "fields")->child : NULL; f; f = f->next)
			if (f->child && f->child->next) {
				snprintf(line, sizeof(line), "     %-17s %s", f->child->str, f->child->next->str);
				fadd(WB_COLOR_TEXT_LOW, line);
			}
	}
	raw = json_str(r, "raw", "");
	len = strlen(raw) / 2;
	fadd(WB_COLOR_TEXT_LOW, "");
	for (int i = 0; i < len; i += 16) {
		int k = snprintf(line, sizeof(line), "%04x ", i);

		for (int j = i; j < len && j < i + 16; j++)
			k += snprintf(line + k, sizeof(line) - k, " %.2s", raw + 2 * j);
		fadd(WB_COLOR_TEXT_MID, line);
	}
}

static void load_frame(void)
{
	char m[64];

	nflines = 0;
	fadd(WB_COLOR_TEXT_LOW, "Reading…");
	snprintf(m, sizeof(m), "\"cmd\":\"frame\",\"frame\":%ld", frame_id);
	req(m, got_frame);
}

static void open_frame(int arg)
{
	(void)arg;
	if (!paused || focus < 0 || focus >= rlen) {
		wos_message("Pause and pick a frame first");
		return;
	}
	frame_id = rget(focus)->id;
	load_frame();
	frame_s.scroll = 0;
	wos_push(&frame_s);
}

static void frame_paint(int x, int y, int w, int h)
{
	int rows = (h - 8) / 22;

	for (int i = 0; i < rows && frame_s.scroll + i < nflines; i++) {
		int k = frame_s.scroll + i;

		text(k == 0 ? &f_ui18 : &f_mono14, 48, y + i * 22, flines[k], fcolor[k], 0);
	}
	if (nflines > rows)
		scrollbar(w - 30, y, h - 8, nflines, rows, frame_s.scroll);
}

static int frame_key(int code, int ch)
{
	(void)ch;
	if (code == WOS_KEY_UP || code == WOS_KEY_DOWN) {
		frame_s.scroll += code == WOS_KEY_UP ? -3 : 3;
		frame_s.scroll = frame_s.scroll < 0 ? 0 : frame_s.scroll > nflines - 1 ? nflines - 1 : frame_s.scroll;
		return 1;
	}
	if (code == WOS_KEY_LEFT || code == WOS_KEY_RIGHT) {
		static int idx[RING];
		int n = filtered(idx, RING), pos = -1;

		for (int i = 0; i < n; i++)
			if (idx[i] == focus)
				pos = i;
		pos += code == WOS_KEY_LEFT ? -1 : 1;
		if (pos >= 0 && pos < n) {
			focus = idx[pos];
			frame_id = rget(focus)->id;
			frame_s.scroll = 0;
			load_frame();
		}
		return 1;
	}
	return 0;
}

static void frame_update(wos_screen *s)
{
	static char t[24];

	snprintf(t, sizeof(t), "Frame %ld", frame_id);
	s->title = t;
}

static void capture_answer(int choice)
{
	char m[128];

	if (choice == 0) {
		snprintf(m, sizeof(m), "\"cmd\":\"capture\",\"path\":\"/mnt/sd/zigbee-%ld.pcap\"", (long)time(NULL));
		req(m, done);
		wos_message("Capturing to the SD card");
	} else if (choice == 1) {
		req("\"cmd\":\"capture\"", done);
		wos_message("Capture stopped");
	} else if (choice == 2) {
		rlen = rhead = 0;
		focus = -1;
	} else if (choice == 3) {
		open_discover(0);
	}
}

static void traffic_options(int arg)
{
	(void)arg;
	wos_ask("Traffic", "A capture opens in Wireshark, with the network key from the service's network.json.",
		"Capture to the SD card|Stop the capture|Clear the view|Discover networks", 0, -1, capture_answer);
}

static void traffic_update(wos_screen *s)
{
	static char right[32];

	if (listen_ch)
		snprintf(right, sizeof(right), "listening · ch %d", listen_ch);
	else
		snprintf(right, sizeof(right), "ch %d", netw.channel);
	s->title_right = right;
}

static const wos_action traffic_keys[] = {
	{ WOS_KEY_ENTER, "details", "The frame in full", open_frame },
	{ WOS_KEY_OPTIONS, "options", "Capture, clear, discover networks", traffic_options },
	{ WOS_KEY_MAIN, "pause", "Pause or go on (up and down pause it too)", pause_toggle },
	{ WOS_KEY_SECOND, "follow", "Only the frames of the picked frame's device, or all again", follow_toggle },
	{ 0 }
};

static const wos_action frame_keys[] = {
	{ WOS_KEY_LEFTRIGHT, "frame", "The frame before or after" },
	{ 0 }
};

/* Discover: the Zigbee networks around, and their devices */

#define MAX_DNET	12
#define MAX_DDEV	48

struct dnet {
	int channel, ours, beacon, open, frames, enc, rssi, ndev;
	char pan[8], vendor[24];
};

struct ddev {
	int net, rssi, frames, seen;
	char nwk[8], ieee[24], vendor[24], role[12];
};

static struct dnet dnets[MAX_DNET];
static struct ddev ddevs[MAX_DDEV];
static int ndnet, nddev, dcur;		/* dcur: the network of the network screen */
static int sniffing;			/* zigbeed discovers or listens */
static char sniff_mode[10];
static int disc_step, disc_steps;
static long listen_renew;		/* when to ask zigbeed to listen on */

static void got_networks(const struct jnode *r, int ok, const char *err)
{
	const struct jnode *nets;
	char keep[16];

	if (!ok || !r)
		return;
	snprintf(sniff_mode, sizeof(sniff_mode), "%s", json_str(r, "mode", "off"));
	sniffing = strcmp(sniff_mode, "off") != 0;
	disc_step = (int)json_num(r, "step", 0);
	disc_steps = (int)json_num(r, "steps", 0);
	snprintf(keep, sizeof(keep), "%d %s", ndnet ? dnets[dcur].channel : 0, ndnet ? dnets[dcur].pan : "");
	ndnet = nddev = 0;
	nets = json_get(r, "networks");
	for (const struct jnode *n = nets ? nets->child : NULL; n && ndnet < MAX_DNET; n = n->next) {
		struct dnet *d = &dnets[ndnet];
		const struct jnode *ds = json_get(n, "devices");
		char k[16];

		memset(d, 0, sizeof(*d));
		d->channel = (int)json_num(n, "channel", 0);
		snprintf(d->pan, sizeof(d->pan), "%s", json_str(n, "pan", ""));
		d->ours = json_bool(n, "ours", 0);
		d->beacon = json_bool(n, "beacon", 0);
		d->open = json_bool(n, "open", 0);
		d->frames = (int)json_num(n, "frames", 0);
		d->enc = (int)json_num(n, "encrypted", 0);
		d->rssi = (int)json_num(n, "rssi", 0);
		for (const struct jnode *v = ds ? ds->child : NULL; v; v = v->next) {
			const char *vendor = json_str(v, "vendor", NULL);

			d->ndev++;
			/* the network's maker: its coordinator's, else the first one known */
			if (vendor && (!d->vendor[0] || !strcmp(json_str(v, "role", ""), "coordinator")))
				snprintf(d->vendor, sizeof(d->vendor), "%s", vendor);
			if (nddev < MAX_DDEV) {
				struct ddev *e = &ddevs[nddev++];

				e->net = ndnet;
				snprintf(e->nwk, sizeof(e->nwk), "%s", json_str(v, "nwk", "?"));
				snprintf(e->ieee, sizeof(e->ieee), "%s", json_str(v, "ieee", ""));
				snprintf(e->vendor, sizeof(e->vendor), "%s", vendor ? vendor : "");
				snprintf(e->role, sizeof(e->role), "%s", json_str(v, "role", ""));
				e->rssi = (int)json_num(v, "rssi", 0);
				e->frames = (int)json_num(v, "frames", 0);
				e->seen = (int)json_num(v, "seen", 0);
			}
		}
		/* the network screen keeps its network as the list moves */
		snprintf(k, sizeof(k), "%d %s", d->channel, d->pan);
		if (!strcmp(k, keep))
			dcur = ndnet;
		ndnet++;
	}
	if (dcur >= ndnet)
		dcur = 0;
}

static void discover_now(int arg);
static wos_screen disc_s, dnet_s;

static void discover_started(const struct jnode *r, int ok, const char *err)
{
	if (!ok) {
		disc_s.busy = 0;
		done(r, ok, err);
	}
}

static void discover_now(int arg)
{
	(void)arg;
	disc_s.busy = "Looking for networks";
	disc_s.progress = 0;
	sniffing = 1;
	snprintf(sniff_mode, sizeof(sniff_mode), "discover");
	req("\"cmd\":\"discover\",\"dwell_ms\":1500", discover_started);
}

static void discover_abort(void)
{
	req("\"cmd\":\"stop\"", done);
	disc_s.busy = 0;
}

static void open_discover(int arg)
{
	(void)arg;
	if (!connected)
		return;
	wos_push(&disc_s);
	discover_now(0);
}

static void listen_stop(void)
{
	if (listen_ch) {
		listen_ch = 0;
		req("\"cmd\":\"stop\"", done);
	}
}

static void disc_update(wos_screen *s)
{
	static char right[24];

	if (s->busy && strcmp(sniff_mode, "discover")) {
		s->busy = 0;	/* done */
		s->focus = 0;
	} else if (s->busy) {
		s->progress = disc_steps ? disc_step * 1000 / disc_steps : 0;
	}
	if (wos_top() == s)
		listen_stop();	/* back from a network's traffic */
	s->n = ndnet ? ndnet : 1;
	snprintf(right, sizeof(right), "%d found", ndnet);
	s->title_right = s->busy ? NULL : right;
}

static void disc_row(int i, wos_row *r)
{
	static char label[48], sub[96], value[16];
	const struct dnet *d = &dnets[i];

	if (!ndnet) {
		r->label = disc_s.busy ? "Listening on each channel…" : "No Zigbee network heard";
		r->sub = disc_s.busy ? NULL : "Networks without traffic answer only to their routers' beacons: try again";
		r->kind = WOS_ROW_INFO;
		return;
	}
	snprintf(label, sizeof(label), "Channel %d · PAN %s%s", d->channel, d->pan, d->ours ? " · this badge" : "");
	snprintf(sub, sizeof(sub), "%s%s%d device%s · %d frames%s", d->vendor[0] ? d->vendor : "",
		 d->vendor[0] ? " · " : "", d->ndev, d->ndev == 1 ? "" : "s", d->frames,
		 !d->beacon ? "" : d->open ? " · open for joining" : " · closed");
	snprintf(value, sizeof(value), "%d dBm", d->rssi);
	r->label = label;
	r->sub = sub;
	r->value = d->rssi ? value : NULL;
	r->icon = d->ours ? &r_chip : &r_sig3;
	r->kind = WOS_ROW_OPEN;
}

static void open_dnet(int i)
{
	if (!ndnet || i >= ndnet)
		return;
	dcur = i;
	dnet_s.focus = 0;
	wos_push(&dnet_s);
}

/* the devices of the network screen: indexes into ddevs */
static int dlist[MAX_DDEV], ndlist;

static void dnet_update(wos_screen *s)
{
	static char title[24], right[24];

	ndlist = 0;
	for (int i = 0; i < nddev; i++)
		if (ddevs[i].net == dcur)
			dlist[ndlist++] = i;
	if (wos_top() == s)
		listen_stop();	/* back from its traffic */
	s->n = 1 + ndlist;
	snprintf(title, sizeof(title), "PAN %s", ndnet ? dnets[dcur].pan : "?");
	snprintf(right, sizeof(right), "ch %d", ndnet ? dnets[dcur].channel : 0);
	s->title = title;
	s->title_right = right;
}

static void dnet_row(int i, wos_row *r)
{
	static char label[48], sub[96], value[16];
	const struct dnet *n = &dnets[dcur];
	const struct ddev *d;

	if (i == 0) {
		snprintf(label, sizeof(label), "Listen on channel %d", n->channel);
		r->label = label;
		r->sub = n->enc ? "Every frame there; its contents stay encrypted" : "Every frame there, of every network";
		r->icon = &r_spk;
		r->kind = WOS_ROW_OPEN;
		return;
	}
	d = &ddevs[dlist[i - 1]];
	snprintf(label, sizeof(label), "%s%s%s", d->nwk, d->role[0] ? " · " : "", d->role);
	snprintf(sub, sizeof(sub), "%s%s%s%s%d frames · %d s ago", d->ieee[0] ? d->ieee : "IEEE not heard",
		 d->vendor[0] ? " · " : "", d->vendor, " · ", d->frames, d->seen);
	snprintf(value, sizeof(value), "%d dBm", d->rssi);
	r->label = label;
	r->sub = sub;
	r->value = d->rssi ? value : NULL;
	r->kind = WOS_ROW_PLAIN;
}

static void listen_here(int arg)
{
	char m[64];

	(void)arg;
	if (!ndnet)
		return;
	listen_ch = dnets[dcur].channel;
	listen_renew = now_ms + 60000;
	snprintf(m, sizeof(m), "\"cmd\":\"listen\",\"channel\":%d,\"seconds\":120", listen_ch);
	req(m, done);
	follow[0] = 0;
	paused = 0;
	focus = -1;
	wos_push(&traffic_s);
}

static void dnet_choose(int i)
{
	if (i == 0)
		listen_here(0);
}

static const wos_action disc_keys[] = {
	{ WOS_KEY_ENTER, "open", "The network's devices, and listening to its channel", 0 },
	{ WOS_KEY_MAIN, "again", "Look again; the badge's own network pauses meanwhile", discover_now },
	{ 0 }
};

static const wos_action dnet_keys[] = {
	{ WOS_KEY_MAIN, "listen", "Every frame on this channel; the badge's own network pauses meanwhile", listen_here },
	{ 0 }
};

/* ---- the app ---------------------------------------------------------------------- */

static void zb_tick(void)
{
	now_ms += 100;
	if (fd < 0) {
		if (now_ms - last_try > 2000 || !last_try) {
			last_try = now_ms ? now_ms : 1;
			sock_open();
		}
		return;
	}
	sock_poll();
	if (fd < 0)
		return;
	if (refresh_devs) {
		refresh_devs = 0;
		req("\"cmd\":\"devices\"", got_devices);
	}
	if (refresh_net || now_ms % 10000 == 0) {
		refresh_net = 0;
		req("\"cmd\":\"network\"", got_network);
	}
	/* "seen" moves on by itself */
	if (now_ms % 5000 == 0)
		refresh_devs = 1;
	/* what discovering and listening find, while one of those screens is up */
	if ((wos_top() == &disc_s || wos_top() == &dnet_s || listen_ch || sniffing) && now_ms % 500 == 0)
		req("\"cmd\":\"networks\"", got_networks);
	/* zigbeed ends listening by itself after a while: not while it is watched */
	if (listen_ch && now_ms >= listen_renew) {
		char m[64];

		listen_renew = now_ms + 60000;
		snprintf(m, sizeof(m), "\"cmd\":\"listen\",\"channel\":%d,\"seconds\":120", listen_ch);
		req(m, done);
	}
}

int main(void)
{
	static const wos_app app = {
		.name = "Zigbee",
		.about = "The devices on the badge's Zigbee network: add them, name them, switch and dim them, and watch the network's frames.",
		.tick = zb_tick,
		.tick_ms = 100,
	};

	list_s = (wos_screen){ .kind = WOS_LIST, .eyebrow = "ZIGBEE", .title = "Devices", .row = list_row,
			       .choose = open_control, .menu = list_menu, .actions = list_keys,
			       .update = list_update, .about = "The devices on the network, with what they say now." };
	control_s = (wos_screen){ .kind = WOS_LIST, .eyebrow = "DEVICES ›", .row = control_row,
				  .choose = control_choose, .adjust = control_adjust, .actions = control_keys,
				  .update = control_update, .about = "Switch and dim it, and what it measures." };
	edit_s = (wos_screen){ .kind = WOS_LIST, .eyebrow = "DEVICES ›", .row = edit_row, .choose = edit_choose,
			       .actions = edit_keys, .update = edit_update, .about = "Its name and room, and removing it." };
	pair_s = (wos_screen){ .kind = WOS_LIST, .eyebrow = "DEVICES ›", .title = "Add device", .row = pair_row,
			       .choose = pair_choose, .actions = pair_keys, .update = pair_update,
			       .about = "The network lets new devices in while this screen is open. Leaving it closes the network again." };
	traffic_s = (wos_screen){ .kind = WOS_CANVAS, .eyebrow = "ZIGBEE ›", .title = "Traffic", .paint = traffic_paint,
				  .key = traffic_key, .actions = traffic_keys, .update = traffic_update,
				  .about = "Every frame the badge hears or sends, decrypted. Up and down pause it and pick a frame." };
	frame_s = (wos_screen){ .kind = WOS_CANVAS, .eyebrow = "TRAFFIC ›", .paint = frame_paint, .key = frame_key,
				.actions = frame_keys, .update = frame_update,
				.about = "A frame's layers and their fields, and its bytes." };
	disc_s = (wos_screen){ .kind = WOS_LIST, .eyebrow = "ZIGBEE ›", .title = "Discover", .row = disc_row,
			       .choose = open_dnet, .actions = disc_keys, .update = disc_update, .abort = discover_abort,
			       .about = "The Zigbee networks around: on each channel the badge asks routers for a beacon and listens for 1.5 s. Its own network pauses meanwhile." };
	dnet_s = (wos_screen){ .kind = WOS_LIST, .eyebrow = "DISCOVER ›", .row = dnet_row, .choose = dnet_choose,
			       .actions = dnet_keys, .update = dnet_update,
			       .about = "The devices heard in this network: their short address, the IEEE address and maker where a frame showed it, and a guess at their role from what they send." };
	zb_tick();
	return wos_run(&app, &list_s);
}
