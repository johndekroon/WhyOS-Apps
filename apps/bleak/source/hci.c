// SPDX-License-Identifier: MIT
/*
 * BLEak's controller (ble.h): the HCI user channel on hci0, set up as
 * ble_scan does it (overlay-src/ble_scan.c), scanning, one connection and
 * a small ATT client over L2CAP channel 4 in ACL packets. No BlueZ: the
 * badge has none, and a user channel keeps the kernel out of the way.
 *
 * Commands go out one at a time; each has a function for its answer. The
 * whole thing moves on in ble_poll(), from the app's tick.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "ble.h"
#include "smp.h"

#ifndef AF_BLUETOOTH
#define AF_BLUETOOTH	31
#endif
#define BTPROTO_HCI	1
#define HCI_CHANNEL_USER 1
#define BT_ENABLE	"/sys/module/esp32_spi/parameters/bt_enable"

#define CMD_TIMEOUT	2000
#define CONN_TIMEOUT	5000
#define ATT_TIMEOUT	10000
#define BIND_TRIES	8	/* EBUSY: then it is someone else's (sysui's broadcast lets go within a second) */
#define NODEV_TRIES	40	/* ENODEV: hci0 still being registered (kernel patch 0035) */

struct ble_state ble;
struct ble_cfg ble_cfg = { 1, 0, 0 };
struct gatt gatt;

void (*ble_log)(const char *line);
void (*ble_packet)(int in, const uint8_t *h4, int len);
void (*ble_advert)(struct dev *d, int evtype, const uint8_t *data, int len, int rssi, int phy);
void (*ble_changed)(void);

static int fd = -1;
static const char *spec_path;
static uint32_t now, next_try;
static uint8_t in[1100];
static int in_len;

#define logf_ hci_log

void hci_log(const char *fmt, ...)
{
	char line[120];
	__builtin_va_list ap;

	if (!ble_log)
		return;
	__builtin_va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	__builtin_va_end(ap);
	ble_log(line);
}

static void set_state(int s)
{
	if (ble.state == s)
		return;
	ble.state = s;
	if (ble_changed)
		ble_changed();
}

static uint16_t le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

static int hexval_(int c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
	       c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static void put16(uint8_t *p, unsigned v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

/* ---- the socket ------------------------------------------------------------------- */

int ble_fd(void)
{
	return fd;
}

static void send_h4(const uint8_t *p, int n)
{
	if (fd < 0)
		return;
	if (ble_packet)
		ble_packet(0, p, n);
	if (write(fd, p, (size_t)n) != n)
		logf_("write to the controller: %s", strerror(errno));
}

/* hci0 as a user channel, or a Unix socket that speaks H4 (BLEAK_HCI=unix:/path) */
static int try_open(void)
{
	int s;

	if (spec_path) {
		struct sockaddr_un a = { .sun_family = AF_UNIX };

		s = socket(AF_UNIX, SOCK_STREAM, 0);
		if (s < 0)
			return -errno;
		strncpy(a.sun_path, spec_path, sizeof(a.sun_path) - 1);
		if (connect(s, (struct sockaddr *)&a, sizeof(a)) < 0) {
			int e = errno == ECONNREFUSED ? EBUSY : errno;

			close(s);
			return -e;
		}
	} else {
		struct { uint16_t family, dev, channel; } a = { AF_BLUETOOTH, 0, HCI_CHANNEL_USER };

		s = socket(AF_BLUETOOTH, SOCK_RAW, BTPROTO_HCI);
		if (s < 0)
			return -errno;
		if (bind(s, (struct sockaddr *)&a, sizeof(a)) < 0) {
			int e = errno;

			close(s);
			return -e;
		}
	}
	fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
	fcntl(s, F_SETFD, FD_CLOEXEC);
	return s;
}

/* ---- commands ---------------------------------------------------------------------- */

#define QUEUE	16
static struct cmd {
	uint16_t op;
	uint8_t len;
	uint8_t p[64];
	done_fn done;
} queue[QUEUE];
static int q_head, q_n;
static int waiting;		/* a command is out */
static uint32_t sent_at;

static const char *op_name(uint16_t op)
{
	switch (op) {
	case 0x0C03: return "Reset";
	case 0x0C01: return "Set Event Mask";
	case 0x1009: return "Read BD_ADDR";
	case 0x2001: return "LE Set Event Mask";
	case 0x2002: return "LE Read Buffer Size";
	case 0x2003: return "LE Read Local Supported Features";
	case 0x200B: return "LE Set Scan Parameters";
	case 0x200C: return "LE Set Scan Enable";
	case 0x200D: return "LE Create Connection";
	case 0x200E: return "LE Create Connection Cancel";
	case 0x0406: return "Disconnect";
	case 0x2041: return "LE Set Extended Scan Parameters";
	case 0x2042: return "LE Set Extended Scan Enable";
	case 0x2044: return "LE Periodic Advertising Create Sync";
	case 0x2045: return "LE Periodic Advertising Create Sync Cancel";
	case 0x2046: return "LE Periodic Advertising Terminate Sync";
	case 0x2043: return "LE Extended Create Connection";
	case 0x2019: return "LE Enable Encryption";
	case 0x2025: return "LE Read Local P-256 Public Key";
	case 0x2026: return "LE Generate DHKey";
	}
	return "command";
}

static void cmd(uint16_t op, const uint8_t *p, int len, done_fn done)
{
	struct cmd *c;

	if (q_n == QUEUE)
		return;
	c = &queue[(q_head + q_n++) % QUEUE];
	c->op = op;
	c->len = (uint8_t)len;
	if (len)
		memcpy(c->p, p, (size_t)len);
	c->done = done;
}

static void cmd_next(void)
{
	struct cmd *c;
	uint8_t pkt[4 + 64];

	if (waiting || !q_n || fd < 0)
		return;
	c = &queue[q_head];
	pkt[0] = 1;
	put16(pkt + 1, c->op);
	pkt[3] = c->len;
	memcpy(pkt + 4, c->p, c->len);
	send_h4(pkt, 4 + c->len);
	logf_("→ %s", op_name(c->op));
	waiting = 1;
	sent_at = now;
}

void hci_cmd(uint16_t op, const uint8_t *p, int len, done_fn done)
{
	cmd(op, p, len, done);
	cmd_next();
}

uint32_t hci_now(void)
{
	return now;
}

static void cmd_next(void);

static void cmd_done(uint16_t op, int status, const uint8_t *ret, int n)
{
	struct cmd *c = &queue[q_head];

	if (!waiting || c->op != op)
		return;
	waiting = 0;
	q_head = (q_head + 1) % QUEUE;
	q_n--;
	logf_("← %s · 0x%02X", op_name(op), status);
	if (c->done)
		c->done(status, ret, n);
	cmd_next();		/* the next one at once, not a tick later */
}

static void fail(const char *why, int status)
{
	ble.why = why;
	ble.err = status;
	ble.bind_err = 0;
	logf_("failed: %s", why);
	q_n = 0;
	waiting = 0;
	if (fd >= 0)
		close(fd);
	fd = -1;
	set_state(BLE_FAILED);
}

/* ---- setting up and scanning --------------------------------------------------------- */

static int acl_len = 27, acl_free = 1, acl_max = 1;

static void must(int status, const char *what)
{
	if (status)
		fail(what, status);
}

static void done_reset(int st, const uint8_t *r, int n)
{
	(void)r, (void)n;
	must(st, "HCI Reset");
}

static void done_any(int st, const uint8_t *r, int n)
{
	(void)r, (void)n;
	if (st)
		logf_("status 0x%02X: %s", st, ble_hci_error(st));
}

static void done_bdaddr(int st, const uint8_t *r, int n)
{
	char a[18];

	if (!st && n >= 6) {
		memcpy(ble.own, r, 6);
		logf_("controller address %s", ble_addr_str(ble.own, a));
	}
}

static void done_buffer(int st, const uint8_t *r, int n)
{
	if (!st && n >= 3 && le16(r)) {
		acl_len = le16(r);
		acl_free = acl_max = r[2] ? r[2] : 1;
	}
}

static void done_features(int st, const uint8_t *r, int n)
{
	if (!st && n >= 2)
		ble.extended = !!(r[1] & 0x10);	/* bit 12: LE Extended Advertising */
	if (ble.state == BLE_SETUP)
		set_state(BLE_IDLE);	/* set up: ble_poll starts the scan when it is wanted */
}

static int scanning_wanted;

static void done_scan_on(int st, const uint8_t *r, int n)
{
	(void)r, (void)n;
	if (st) {
		fail("starting the scan", st);
		return;
	}
	ble.scan_since = now;
	set_state(BLE_SCANNING);
}

static void done_scan_off(int st, const uint8_t *r, int n)
{
	(void)r, (void)n;
	(void)st;
	if (ble.state == BLE_SCANNING)
		set_state(BLE_IDLE);
}

static void done_setup(int st, const uint8_t *r, int n)
{
	(void)r, (void)n;
	if (st)
		fail("setting the scan up", st);
}

/* extended scanning whenever the controller has it: only it reports extended adverts (LE Audio
 * broadcasts, periodic advertising); Coded needs it too */
static int use_ext(void)
{
	return ble.extended;
}

static void scan_params(void)
{
	uint8_t p[13];
	int interval = 160, window = ble_cfg.continuous ? 160 : 80;	/* 100 ms, 100 or 50 ms */

	if (ble_cfg.coded && !ble.extended)
		logf_("the controller has no extended scanning: 1M only");

	if (use_ext()) {
		p[0] = 0;		/* own address public */
		p[1] = 0;		/* no filter */
		p[2] = ble_cfg.coded ? 0x05 : 0x01;	/* 1M, and Coded */
		for (int i = 0; i < 2; i++) {
			p[3 + 5 * i] = (uint8_t)ble_cfg.active;
			put16(p + 4 + 5 * i, interval);
			put16(p + 6 + 5 * i, window);
		}
		cmd(0x2041, p, ble_cfg.coded ? 13 : 8, done_setup);
	} else {
		p[0] = (uint8_t)ble_cfg.active;
		put16(p + 1, interval);
		put16(p + 3, window);
		p[5] = 0;
		p[6] = 0;
		cmd(0x200B, p, 7, done_setup);
	}
}

static void scan_enable(int on)
{
	if (use_ext()) {
		uint8_t p[6] = { (uint8_t)on, 0, 0, 0, 0, 0 };	/* duplicates not filtered: new RSSI values */

		cmd(0x2042, p, 6, on ? done_scan_on : done_scan_off);
	} else {
		uint8_t p[2] = { (uint8_t)on, 0 };

		cmd(0x200C, p, 2, on ? done_scan_on : done_scan_off);
	}
}

static void setup(void)
{
	static const uint8_t mask[8] = { 0xFF, 0xFF, 0xFB, 0xFF, 0x07, 0xF8, 0xBF, 0x3D };	/* LE meta in */
	static const uint8_t le_mask[8] = { 0xFF, 0xFF, 0x0F, 0, 0x02, 0, 0, 0 };	/* every LE event to 0x14, BIGInfo */

	set_state(BLE_SETUP);
	cmd(0x0C03, 0, 0, done_reset);
	cmd(0x0C01, mask, 8, done_any);
	cmd(0x2001, le_mask, 8, done_any);
	cmd(0x1009, 0, 0, done_bdaddr);
	cmd(0x2002, 0, 0, done_buffer);
	cmd(0x2003, 0, 0, done_features);
}

void ble_scan(int on)
{
	scanning_wanted = on;
	if (ble.state == BLE_IDLE && on) {
		scan_params();
		scan_enable(1);
	} else if (ble.state == BLE_SCANNING && !on) {
		scan_enable(0);
	}
}

void ble_rescan(void)
{
	if (ble.state == BLE_SCANNING)
		scan_enable(0);		/* ble_poll starts it again with the new parameters */
}

void ble_start(const char *spec, uint32_t t)
{
	now = t;
	spec_path = spec && !strncmp(spec, "unix:", 5) ? spec + 5 : 0;
	if (!spec_path) {		/* hci0 is registered on request (kernel patch 0035) */
		int k = open(BT_ENABLE, O_WRONLY | O_CLOEXEC);

		if (k >= 0) {
			if (write(k, "1", 1) != 1)
				logf_("bt_enable: %s", strerror(errno));
			close(k);
		}
	}
	{
		int st = ble.state;

		memset(&ble, 0, sizeof(ble));
		ble.state = st;
	}
	ble.started_ms = t;
	memset(&ble_pa, 0, sizeof(ble_pa));
	q_n = 0;
	waiting = 0;
	in_len = 0;
	next_try = t;
	set_state(BLE_OPENING);
	logf_("open HCI user channel %s", spec_path ? spec_path : "hci0");
}

void ble_close(void)
{
	if (fd >= 0) {
		static const uint8_t off[] = { 1, 0x0C, 0x20, 2, 0, 0 };
		static const uint8_t ext_off[] = { 1, 0x42, 0x20, 6, 0, 0, 0, 0, 0, 0 };

		if (gatt.up && (ble.state == BLE_CONNECTED || ble.state == BLE_CONNECTING)) {
			uint8_t d[] = { 1, 0x06, 0x04, 3, (uint8_t)gatt.handle, (uint8_t)(gatt.handle >> 8), 0x13 };

			send_h4(d, sizeof(d));
		}
		if (ble.state == BLE_SCANNING) {
			if (use_ext())
				send_h4(ext_off, sizeof(ext_off));
			else
				send_h4(off, sizeof(off));
		}
		usleep(20000);
		close(fd);
		logf_("closed the HCI channel");
	}
	fd = -1;
	q_n = 0;
	waiting = 0;
	gatt.up = 0;
	set_state(BLE_OFF);
}

/* ---- ATT ---------------------------------------------------------------------------- */

#define ATT_CID	4
#define SMP_CID	6

static uint8_t acl_in[600];
static int acl_in_len, acl_in_want;
static uint32_t att_sent;
static uint8_t att_op;		/* the request out, 0 none */
static int att_ch;		/* the characteristic it is about */
static int att_with_resp;
static int att_cccd;		/* the write out is to a CCCD */
static uint16_t att_from;	/* where a discovery goes on from */
static int disc_svc;		/* the service whose characteristics are being found */
static int disc_ch;		/* the characteristic whose descriptors are being found */
static int read_at;		/* the next characteristic to read */
static uint8_t blob[GATT_VAL];

static void l2cap_send(uint16_t cid, const uint8_t *pdu, int n)
{
	uint8_t pkt[5 + 4 + 260];
	int off = 0, total = n + 4;
	uint8_t frame[4 + 260];

	if (!gatt.up || n > 256)
		return;
	put16(frame, (unsigned)n);
	put16(frame + 2, cid);
	memcpy(frame + 4, pdu, (size_t)n);
	while (off < total) {		/* in pieces of the controller's size */
		int k = total - off < acl_len ? total - off : acl_len;

		pkt[0] = 2;
		put16(pkt + 1, (unsigned)(gatt.handle | (off ? 0x1000 : 0x0000)));
		put16(pkt + 3, (unsigned)k);
		memcpy(pkt + 5, frame + off, (size_t)k);
		send_h4(pkt, 5 + k);
		if (acl_free > 0)
			acl_free--;
		off += k;
	}
}

void hci_l2cap(uint16_t cid, const uint8_t *pdu, int n)
{
	l2cap_send(cid, pdu, n);
}

static void att_req(uint8_t op, const uint8_t *p, int n)
{
	uint8_t pdu[260];

	pdu[0] = op;
	memcpy(pdu + 1, p, (size_t)n);
	l2cap_send(ATT_CID, pdu, 1 + n);
	att_op = op;
	att_sent = now;
	gatt.busy = 1;
}

static void att_idle(void)
{
	att_op = 0;
	att_cccd = 0;
	gatt.busy = 0;
}

static void find_services(uint16_t from)
{
	uint8_t p[6];

	put16(p, from);
	put16(p + 2, 0xFFFF);
	put16(p + 4, 0x2800);
	att_from = from;
	att_req(0x10, p, 6);
}

static void find_chars(void);
static void find_descs(void);
static void read_next_name(void);

static void step(int s)
{
	if (s > gatt.step) {
		gatt.step_ms[gatt.step] = now - gatt.step_ms[gatt.step];
		gatt.step = s;
		if (s < STEP_DONE)
			gatt.step_ms[s] = now;
	}
	if (ble_changed)
		ble_changed();
}

static void find_chars(void)
{
	uint8_t p[6];

	while (disc_svc < gatt.n_svc && att_from > gatt.svc[disc_svc].end) {
		disc_svc++;
		if (disc_svc < gatt.n_svc)
			att_from = gatt.svc[disc_svc].start;
	}
	if (disc_svc >= gatt.n_svc) {
		disc_ch = 0;
		find_descs();
		return;
	}
	put16(p, att_from);
	put16(p + 2, gatt.svc[disc_svc].end);
	put16(p + 4, 0x2803);
	att_req(0x08, p, 6);
}

/* the CCCD of each characteristic that notifies or indicates */
static void find_descs(void)
{
	uint8_t p[4];

	while (disc_ch < gatt.n_char &&
	       (!(gatt.ch[disc_ch].props & (P_NOTIFY | P_INDICATE)) || gatt.ch[disc_ch].value >= gatt.ch[disc_ch].end))
		disc_ch++;
	if (disc_ch >= gatt.n_char) {
		step(STEP_NAMES);
		read_at = 0;
		read_next_name();
		return;
	}
	put16(p, gatt.ch[disc_ch].value + 1);
	put16(p + 2, gatt.ch[disc_ch].end);
	att_req(0x04, p, 4);
}

static int uuid16_of(const struct gchar *c)
{
	return c->uuid_len == 2 ? le16(c->uuid) : -1;
}

/* what the connecting screen reads by itself: the GAP name and appearance,
 * Device Information, the battery */
static int is_name(const struct gchar *c)
{
	int u = uuid16_of(c);

	return (c->props & P_READ) && (u == 0x2A00 || u == 0x2A01 || u == 0x2A19 || (u >= 0x2A23 && u <= 0x2A29));
}

static void read_char(int i)
{
	uint8_t p[2];

	att_ch = i;
	put16(p, gatt.ch[i].value);
	gatt.ch[i].val_len = 0;
	att_req(0x0A, p, 2);
}

static void read_next_name(void)
{
	while (read_at < gatt.n_char && !(gatt.reading_all ? gatt.ch[read_at].props & P_READ : is_name(&gatt.ch[read_at])))
		read_at++;
	if (read_at >= gatt.n_char) {
		gatt.reading_all = 0;
		att_idle();
		if (gatt.step < STEP_DONE) {
			step(STEP_DONE);
			logf_("ATT MTU %d · %d services · %d characteristics", gatt.mtu, gatt.n_svc, gatt.n_char);
		}
		if (ble_changed)
			ble_changed();
		return;
	}
	read_char(read_at++);
}

static void outcome(struct gchar *c, int err, int write)
{
	c->tested_ms = now;
	c->sec_write = (uint8_t)write;
	c->err = (uint8_t)err;
	c->sec = !err ? SEC_OPEN : (err == 0x05 || err == 0x08 || err == 0x0F || err == 0x0C) ? SEC_AUTH : SEC_ERROR;
}

static void take_uuid(uint8_t *u, uint8_t *ul, const uint8_t *p, int n)
{
	*ul = (uint8_t)(n == 16 ? 16 : 2);
	memcpy(u, p, *ul);
}

static void att_error(const uint8_t *p, int n)
{
	int op = n >= 1 ? p[0] : 0, code = n >= 4 ? p[3] : 0;

	if ((op == 0x10 || op == 0x08 || op == 0x04) && code != 0x0A)	/* discovery that met more than the end */
		logf_("ATT 0x%02X at 0x%04X: %s (0x%02X)", op, n >= 3 ? p[1] | p[2] << 8 : 0, ble_att_error(code), code);

	switch (op) {
	case 0x10:			/* no more services */
		disc_svc = 0;
		att_from = gatt.n_svc ? gatt.svc[0].start : 0;
		find_chars();
		return;
	case 0x08:			/* no more characteristics in this service */
		disc_svc++;
		att_from = disc_svc < gatt.n_svc ? gatt.svc[disc_svc].start : 0xFFFF;
		find_chars();
		return;
	case 0x04:
		disc_ch++;
		find_descs();
		return;
	case 0x0A:
	case 0x0C:
		outcome(&gatt.ch[att_ch], code, 0);
		logf_("ATT Read 0x%04X: %s (0x%02X)", gatt.ch[att_ch].value, ble_att_error(code), code);
		if (gatt.step < STEP_DONE || gatt.reading_all) {
			read_next_name();
			return;
		}
		break;
	case 0x12:
		if (att_cccd) {
			gatt.ch[att_ch].notify_on = 0;
			logf_("ATT notify on 0x%04X: %s (0x%02X)", gatt.ch[att_ch].value, ble_att_error(code), code);
			break;
		}
		outcome(&gatt.ch[att_ch], code, 1);
		logf_("ATT Write 0x%04X: %s (0x%02X)", gatt.ch[att_ch].value, ble_att_error(code), code);
		break;
	default:
		logf_("ATT error 0x%02X for 0x%02X", code, op);
	}
	att_idle();
	if (ble_changed)
		ble_changed();
}

static void att_in(const uint8_t *p, int n)
{
	uint8_t op = p[0];
	struct gchar *c;

	switch (op) {
	case 0x01:
		att_error(p + 1, n - 1);
		return;
	case 0x02: {			/* the peer asks our MTU */
		uint8_t r[3] = { 0x03 };

		put16(r + 1, 247);
		l2cap_send(ATT_CID, r, 3);
		return;
	}
	case 0x03:
		if (n >= 3) {
			int m = le16(p + 1);

			gatt.mtu = m < 23 ? 23 : m > 247 ? 247 : m;
		}
		step(STEP_SERVICES);
		find_services(1);
		return;
	case 0x11: {			/* services */
		int len = n >= 2 ? p[1] : 0;
		uint16_t last = 0;

		for (int i = 2; len >= 6 && i + len <= n; i += len) {
			struct gsvc *s;

			last = le16(p + i + 2);
			if (gatt.n_svc == GATT_SVCS)
				continue;
			s = &gatt.svc[gatt.n_svc++];
			s->start = le16(p + i);
			s->end = last;
			take_uuid(s->uuid, &s->uuid_len, p + i + 4, len - 4);
		}
		if (!len || last == 0xFFFF) {
			uint8_t e[] = { 0x10, 0, 0, 0x0A };

			att_error(e, 4);
		} else {
			find_services((uint16_t)(last + 1));
		}
		return;
	}
	case 0x09: {			/* characteristics */
		int len = n >= 2 ? p[1] : 0;

		for (int i = 2; len >= 7 && i + len <= n; i += len) {
			if (gatt.n_char) {	/* the one before ends before this declaration */
				c = &gatt.ch[gatt.n_char - 1];
				if (c->svc == disc_svc)
					c->end = (uint16_t)(le16(p + i) - 1);
			}
			att_from = (uint16_t)(le16(p + i) + 1);
			if (gatt.n_char == GATT_CHARS)
				continue;
			c = &gatt.ch[gatt.n_char++];
			memset(c, 0, sizeof(*c));
			c->svc = disc_svc;
			c->decl = le16(p + i);
			c->props = p[i + 2];
			c->value = le16(p + i + 3);
			c->end = gatt.svc[disc_svc].end;
			take_uuid(c->uuid, &c->uuid_len, p + i + 5, len - 5);
		}
		if (!len || att_from > gatt.svc[disc_svc].end || att_from == 0) {
			disc_svc++;
			att_from = disc_svc < gatt.n_svc ? gatt.svc[disc_svc].start : 0xFFFF;
		}
		find_chars();
		return;
	}
	case 0x05: {			/* descriptors */
		int fmt = n >= 2 ? p[1] : 0, len = fmt == 1 ? 4 : 18;
		uint16_t last = 0;

		for (int i = 2; i + len <= n; i += len) {
			last = le16(p + i);
			if (fmt == 1 && le16(p + i + 2) == 0x2902)
				gatt.ch[disc_ch].cccd = last;
		}
		if (gatt.ch[disc_ch].cccd || !last || last >= gatt.ch[disc_ch].end) {
			disc_ch++;
			find_descs();
		} else {
			uint8_t q[4];

			put16(q, (unsigned)last + 1);
			put16(q + 2, gatt.ch[disc_ch].end);
			att_req(0x04, q, 4);
		}
		return;
	}
	case 0x0B:
	case 0x0D:			/* a value, or more of it */
		c = &gatt.ch[att_ch];
		{
			int k = n - 1, room = GATT_VAL - c->val_len;

			if (k > room)
				k = room;
			memcpy(c->val + c->val_len, p + 1, (size_t)k);
			c->val_len = (uint8_t)(c->val_len + k);
			c->has_val = 1;
			outcome(c, 0, 0);
			/* a full answer means there may be more: read on, up to what we keep */
			if (n - 1 == gatt.mtu - 1 && c->val_len < GATT_VAL) {
				uint8_t q[4];

				put16(q, c->value);
				put16(q + 2, c->val_len);
				att_req(0x0C, q, 4);
				return;
			}
			c->val_cut = n - 1 == gatt.mtu - 1;
			(void)blob;
		}
		if (gatt.step < STEP_DONE || gatt.reading_all) {
			read_next_name();
			return;
		}
		att_idle();
		if (ble_changed)
			ble_changed();
		return;
	case 0x13:			/* written */
		if (att_cccd)
			logf_("ATT notify %s on 0x%04X", gatt.ch[att_ch].notify_on ? "on" : "off", gatt.ch[att_ch].value);
		else {
			outcome(&gatt.ch[att_ch], 0, 1);
			logf_("ATT Write 0x%04X · accepted", gatt.ch[att_ch].value);
		}
		att_idle();
		if (ble_changed)
			ble_changed();
		return;
	case 0x1B:
	case 0x1D: {			/* a notification or an indication */
		uint16_t h;

		if (n < 3)
			return;
		h = le16(p + 1);

		for (int i = 0; i < gatt.n_char; i++)
			if (gatt.ch[i].value == h) {
				struct gnote *e = &gatt.notes[gatt.n_notes++ % GATT_NOTES];
				int k = n - 3 < 20 ? n - 3 : 20;

				e->ms = now;
				e->ch = i;
				e->ind = op == 0x1D;
				e->len = (uint8_t)k;
				memcpy(e->data, p + 3, (size_t)k);
				memcpy(gatt.ch[i].val, p + 3, (size_t)(n - 3 < GATT_VAL ? n - 3 : GATT_VAL));
				gatt.ch[i].val_len = (uint8_t)(n - 3 < GATT_VAL ? n - 3 : GATT_VAL);
				gatt.ch[i].has_val = 1;
			}
		if (op == 0x1D) {
			uint8_t r = 0x1E;

			l2cap_send(ATT_CID, &r, 1);
		}
		if (ble_changed)
			ble_changed();
		return;
	}
	default:
		if (!(op & 0x01) && op != 0x52 && op != 0xD2 && op != 0x1E) {
			uint8_t r[5] = { 0x01, op, 0, 0, 0x06 };	/* a request we do not serve */

			l2cap_send(ATT_CID, r, 5);
		}
	}
}

static void l2cap_in(const uint8_t *p, int n)
{
	uint16_t len, cid;

	if (n < 4)
		return;
	len = le16(p);
	cid = le16(p + 2);
	if (len > n - 4)
		return;
	if (cid == ATT_CID && len)
		att_in(p + 4, len);
	else if (cid == SMP_CID && len)
		smp_in(p + 4, len);
}

static void acl(const uint8_t *p, int n)
{
	uint16_t h, len;
	int pb;

	if (n < 4)
		return;
	h = le16(p) & 0x0FFF;
	pb = (le16(p) >> 12) & 3;
	len = le16(p + 2);
	if (!gatt.up || h != gatt.handle || len > n - 4)
		return;
	if (pb == 1) {			/* a continuation */
		if (acl_in_len + len > (int)sizeof(acl_in))
			return;
		memcpy(acl_in + acl_in_len, p + 4, len);
		acl_in_len += len;
	} else {
		if (len > sizeof(acl_in))
			return;
		memcpy(acl_in, p + 4, len);
		acl_in_len = len;
		acl_in_want = len >= 2 ? le16(p + 4) + 4 : 0;
	}
	if (acl_in_want && acl_in_len >= acl_in_want) {
		l2cap_in(acl_in, acl_in_want);
		acl_in_want = 0;
	}
}

/* ---- connecting ---------------------------------------------------------------------- */

static uint32_t conn_at;
static int cancelling, ending;

static void done_conn(int st, const uint8_t *r, int n)
{
	(void)r, (void)n;
	if (st) {
		gatt.failed = st;
		set_state(BLE_IDLE);
		if (scanning_wanted)
			ble_scan(1);
	}
}

static void done_cancel(int st, const uint8_t *r, int n)
{
	(void)st, (void)r, (void)n;
}

int ble_ready(void)
{
	return (ble.state == BLE_SCANNING || ble.state == BLE_IDLE) && !q_n && !waiting;
}

int ble_connect(const struct dev *d, uint32_t t)
{
	uint8_t p[25];
	char a[18];

	if (!ble_ready())	/* not while the scan is being turned on or off */
		return -1;
	if (ble.state == BLE_SCANNING)
		scan_enable(0);
	memset(&gatt, 0, sizeof(gatt));
	memcpy(gatt.addr, d->addr, 6);
	gatt.raw_type = d->raw_type;
	gatt.mtu = 23;
	gatt.step_ms[0] = t;
	gatt.failed = 0;
	conn_at = t;
	cancelling = 0;
	ending = 0;
	att_idle();
	if (use_ext()) {		/* a controller that scans extended rejects the legacy Create Connection */
		uint8_t e[26];

		e[0] = 0;		/* no filter list */
		e[1] = 0;		/* own address public */
		e[2] = (uint8_t)(d->raw_type & 1);
		memcpy(e + 3, d->addr, 6);
		e[9] = 0x01;		/* initiate on 1M only */
		put16(e + 10, 96);	/* scan 60 ms in 60 ms */
		put16(e + 12, 96);
		put16(e + 14, 24);	/* interval 30 to 50 ms */
		put16(e + 16, 40);
		put16(e + 18, 0);	/* latency */
		put16(e + 20, 400);	/* supervision 4 s */
		put16(e + 22, 0);
		put16(e + 24, 0);
		cmd(0x2043, e, 26, done_conn);
	} else {
		put16(p, 96);			/* scan 60 ms in 60 ms */
		put16(p + 2, 96);
		p[4] = 0;			/* no filter list */
		p[5] = (uint8_t)(d->raw_type & 1);
		memcpy(p + 6, d->addr, 6);
		p[12] = 0;			/* own address public */
		put16(p + 13, 24);		/* interval 30 to 50 ms */
		put16(p + 15, 40);
		put16(p + 17, 0);		/* latency */
		put16(p + 19, 400);		/* supervision 4 s */
		put16(p + 21, 0);
		put16(p + 23, 0);
		cmd(0x200D, p, 25, done_conn);
	}
	set_state(BLE_CONNECTING);
	logf_("connecting to %s", ble_addr_str(d->addr, a));
	return 0;
}

void ble_disconnect(void)
{
	uint8_t p[3];

	if (ble.state == BLE_CONNECTING && !gatt.up) {
		if (!cancelling)
			cmd(0x200E, 0, 0, done_cancel);
		cancelling = 1;
		return;
	}
	if (!gatt.up || ending)
		return;
	ending = 1;
	put16(p, gatt.handle);
	p[2] = 0x13;			/* remote user terminated */
	cmd(0x0406, p, 3, done_any);
}

static void connected(int st, uint16_t handle)
{
	if (ble.state != BLE_CONNECTING)
		return;
	if (st) {
		gatt.failed = cancelling && st == 0x02 ? -1 : st;
		if (!cancelling || st != 0x02)
			logf_("connect failed: %s (0x%02X)", ble_hci_error(st), st);
		set_state(BLE_IDLE);
		if (scanning_wanted)
			ble_scan(1);
		return;
	}
	gatt.handle = handle;
	gatt.up = 1;
	ending = 0;
	logf_("connected · handle 0x%04X", handle);
	set_state(BLE_CONNECTED);
	if (!smp_connected())		/* bonded: encrypted first, then the rest */
		hci_go_on();
}

void hci_go_on(void)
{
	uint8_t p[2];

	if (!gatt.up || gatt.step >= STEP_MTU)
		return;
	step(STEP_MTU);
	put16(p, 247);
	att_req(0x02, p, 2);
}

static void disconnected(uint16_t h, int reason)
{
	if (!gatt.up || h != gatt.handle)
		return;
	logf_("disconnected: %s (0x%02X)", ble_hci_error(reason), reason);
	if (reason != 0x16)
		gatt.lost = reason;
	gatt.up = 0;
	gatt.encrypted = gatt.authenticated = 0;
	smp_gone();
	ending = 0;
	att_idle();
	acl_free = acl_max;
	set_state(BLE_IDLE);
	if (scanning_wanted)
		ble_scan(1);
}

void gatt_read(int i)
{
	if (i < 0 || i >= gatt.n_char || att_op || !gatt.up)
		return;
	read_char(i);
}

void gatt_read_all(void)
{
	if (att_op || !gatt.up)
		return;
	gatt.reading_all = 1;
	read_at = 0;
	read_next_name();
}

int gatt_write(int i, const uint8_t *v, int len, int with_response)
{
	uint8_t p[2 + 244];

	if (i < 0 || i >= gatt.n_char || !gatt.up || len > gatt.mtu - 3 || (with_response && att_op))
		return -1;
	put16(p, gatt.ch[i].value);
	memcpy(p + 2, v, (size_t)len);
	att_ch = i;
	att_with_resp = with_response;
	if (with_response) {
		att_req(0x12, p, 2 + len);
	} else {
		uint8_t pdu[3 + 244] = { 0x52 };

		memcpy(pdu + 1, p, (size_t)(2 + len));
		l2cap_send(ATT_CID, pdu, 3 + len);
		gatt.ch[i].tested_ms = now;
		logf_("ATT Write Command 0x%04X · %d bytes", gatt.ch[i].value, len);
	}
	return 0;
}

void gatt_notify(int i, int on)
{
	uint8_t p[4];
	struct gchar *c;

	if (i < 0 || i >= gatt.n_char || att_op || !gatt.up)
		return;
	c = &gatt.ch[i];
	if (!c->cccd)
		return;
	put16(p, c->cccd);
	put16(p + 2, on ? (c->props & P_NOTIFY ? 1 : 2) : 0);
	att_ch = i;
	att_cccd = 1;			/* not the characteristic's own write: no outcome */
	c->notify_on = (uint8_t)on;
	att_req(0x12, p, 4);
}

/* ---- events -------------------------------------------------------------------------- */

static int map_ext_type(int t)
{
	if (t & 0x10) {			/* legacy */
		switch (t & 0x0F) {
		case 0x03: return ADV_IND;
		case 0x05: return ADV_DIRECT_IND;
		case 0x02: return ADV_SCAN_IND;
		case 0x0B: case 0x0A: return SCAN_RSP;
		}
		return ADV_NONCONN_IND;
	}
	return t & 0x08 ? SCAN_RSP : ADV_EXT;
}

static void report(const uint8_t *addr, int at, int evtype, const uint8_t *data, int len, int rssi, int phy,
		   int conn)
{
	struct dev *d = ble_find(addr, at, 1, now);

	if (!d)
		return;
	if (phy)
		d->phy = (uint8_t)phy;
	ble_take_adv(d, evtype, data, len, rssi, now);
	if (conn)
		d->tags |= TAG_CONN;
	ble.adverts++;
	if (ble_advert)
		ble_advert(d, evtype, data, len, rssi, phy);
}

/* ---- periodic advertising ------------------------------------------------------------------- */

struct ble_pa ble_pa;

static void changed(void)
{
	if (ble_changed)
		ble_changed();
}

static void done_pa(int st, const uint8_t *r, int n)
{
	(void)r, (void)n;
	if (st && ble_pa.state == PA_SYNCING) {
		ble_pa.state = PA_FAILED;
		ble_pa.status = st;
		logf_("periodic advertising: %s", ble_hci_error(st));
		changed();
	}
}

int ble_pa_follow(const struct dev *d)
{
	uint8_t p[14];
	int timeout;

	if (!d->pa_interval || ble.state != BLE_SCANNING)
		return 0;
	ble_pa_stop();
	memset(&ble_pa, 0, sizeof(ble_pa));
	memcpy(ble_pa.addr, d->addr, 6);
	ble_pa.addr_type = d->raw_type & 1;
	ble_pa.sid = d->sid;
	ble_pa.interval = d->pa_interval;
	ble_pa.state = PA_SYNCING;
	ble_pa.since_ms = now;
	timeout = d->pa_interval * 6 * 125 / 1000;	/* six events missed, in 10 ms; at least a second */
	if (timeout < 100)
		timeout = 100;
	if (timeout > 0x4000)
		timeout = 0x4000;
	p[0] = 0;			/* this device, reports on */
	p[1] = d->sid;
	p[2] = ble_pa.addr_type;
	memcpy(p + 3, d->addr, 6);
	put16(p + 9, 0);		/* skip none */
	put16(p + 11, timeout);
	p[13] = 0;			/* with or without CTE */
	cmd(0x2044, p, 14, done_pa);
	return 1;
}

void ble_pa_stop(void)
{
	if (ble_pa.state == PA_SYNCING && fd >= 0) {
		cmd(0x2045, 0, 0, done_any);
	} else if (ble_pa.state == PA_SYNCED && fd >= 0) {
		uint8_t p[2];

		put16(p, ble_pa.handle);
		cmd(0x2046, p, 2, done_any);
	}
	ble_pa.state = PA_OFF;
}

static void pa_established(const uint8_t *p, int n)
{
	if (n < 16 || ble_pa.state != PA_SYNCING || (!p[1] && memcmp(p + 6, ble_pa.addr, 6)))
		return;			/* a failure need not name the address */
	if (p[1]) {
		ble_pa.state = PA_FAILED;
		ble_pa.status = p[1];
		logf_("periodic advertising: %s", ble_hci_error(p[1]));
	} else {
		ble_pa.state = PA_SYNCED;
		ble_pa.handle = le16(p + 2);
		ble_pa.phy = p[12];
		ble_pa.interval = le16(p + 13);
		ble_pa.since_ms = now;
		logf_("periodic advertising followed, every %d.%02d ms", ble_pa.interval * 125 / 100,
		      ble_pa.interval * 125 % 100);
	}
	changed();
}

static void pa_report(const uint8_t *p, int n)
{
	int len = n >= 8 ? p[7] : 0;

	if (n < 8 + len || ble_pa.state != PA_SYNCED || le16(p + 1) != ble_pa.handle)
		return;
	ble_pa.reports++;
	ble_pa.last_ms = now;
	ble_pa.tx = (int8_t)p[3];
	if ((int8_t)p[4] != 127)
		ble_pa.rssi = (int8_t)p[4];
	if (ble_pa.part_len + len > BLE_PA_MAX)
		len = BLE_PA_MAX - ble_pa.part_len;
	memcpy(ble_pa.part + ble_pa.part_len, p + 8, len);
	ble_pa.part_len += len;
	if (p[6] == 1)			/* more to come */
		return;
	if (ble_pa.part_len != ble_pa.len || memcmp(ble_pa.part, ble_pa.data, ble_pa.len)) {
		if (ble_pa.reports > 1)
			ble_pa.changes++;
		memcpy(ble_pa.data, ble_pa.part, ble_pa.part_len);
		ble_pa.len = ble_pa.part_len;
	}
	ble_pa.cut = p[6] == 2;
	ble_pa.part_len = 0;
	changed();
}

static void le_meta(const uint8_t *p, int n)
{
	switch (p[0]) {
	case 0x02: {			/* LE Advertising Report */
		int num = n >= 2 ? p[1] : 0, at = 2;

		for (int i = 0; i < num && at + 9 <= n; i++) {
			int len = p[at + 8];

			if (at + 9 + len + 1 > n)
				return;
			report(p + at + 2, p[at + 1], p[at] <= 4 ? p[at] : ADV_NONCONN_IND, p + at + 9, len,
			       (int8_t)p[at + 9 + len], 1, 0);
			at += 9 + len + 1;
		}
		return;
	}
	case 0x0D: {			/* LE Extended Advertising Report */
		int num = n >= 2 ? p[1] : 0, at = 2;

		for (int i = 0; i < num && at + 24 <= n; i++) {
			int t = le16(p + at), len = p[at + 23];

			if (at + 24 + len > n)
				return;
			report(p + at + 3, p[at + 2], map_ext_type(t), p + at + 24, len, (int8_t)p[at + 13],
			       p[at + 9], t & 1);
			if (!(t & 0x10)) {
				struct dev *d = ble_find(p + at + 3, p[at + 2], 0, now);

				if (d) {
					d->ext = 1;
					d->sid = p[at + 11];
					if (le16(p + at + 14))
						d->pa_interval = le16(p + at + 14);
				}
			}
			at += 24 + len;
		}
		return;
	}
	case 0x0E:			/* LE Periodic Advertising Sync Established */
		pa_established(p, n);
		return;
	case 0x0F:			/* LE Periodic Advertising Report */
		pa_report(p, n);
		return;
	case 0x10:			/* LE Periodic Advertising Sync Lost */
		if (n >= 3 && ble_pa.state == PA_SYNCED && le16(p + 1) == ble_pa.handle) {
			ble_pa.state = PA_LOST;
			logf_("periodic advertising lost");
			changed();
		}
		return;
	case 0x22:			/* LE BIGInfo Advertising Report */
		if (n >= 20 && ble_pa.state == PA_SYNCED && le16(p + 1) == ble_pa.handle) {
			memcpy(ble_pa.big, p + 3, 17);
			ble_pa.has_big = 1;
			ble_pa.big_ms = now;
		}
		return;
	case 0x08:			/* LE Read Local P-256 Public Key Complete */
	case 0x09:			/* LE Generate DHKey Complete */
		smp_meta(p, n);
		return;
	case 0x01:			/* LE Connection Complete */
	case 0x0A:			/* the enhanced one */
		if (n >= 4)
			connected(p[1], le16(p + 2) & 0x0FFF);
		return;
	}
}

static void event(const uint8_t *p, int n)
{
	if (n < 2)
		return;
	switch (p[0]) {
	case 0x0E:			/* Command Complete */
		if (n >= 6)
			cmd_done(le16(p + 3), n >= 6 ? p[5] : 0xFF, p + 6, n - 6);
		break;
	case 0x0F:			/* Command Status */
		if (n >= 6)
			cmd_done(le16(p + 4), p[2], 0, 0);
		break;
	case 0x3E:
		le_meta(p + 2, n - 2);
		break;
	case 0x05:			/* Disconnection Complete */
		if (n >= 6 && !p[2])
			disconnected(le16(p + 3) & 0x0FFF, p[5]);
		break;
	case 0x08:			/* Encryption Change */
		if (n >= 6 && gatt.up && (le16(p + 3) & 0x0FFF) == gatt.handle)
			smp_encrypted(p[2], p[5]);
		break;
	case 0x30:			/* Encryption Key Refresh Complete */
		if (n >= 5 && gatt.up && (le16(p + 3) & 0x0FFF) == gatt.handle)
			smp_encrypted(p[2], 1);
		break;
	case 0x13:			/* Number of Completed Packets */
		for (int i = 0; i < (n >= 3 ? p[2] : 0) && 3 + 4 * i + 4 <= n; i++)
			acl_free += le16(p + 3 + 4 * i + 2);
		if (acl_free > acl_max)
			acl_free = acl_max;
		break;
	}
}

/* H4 packets out of what came in: one per read from a user channel, any
 * number from a stream */
static void take_in(void)
{
	int at = 0;

	while (at < in_len) {
		int t = in[at], need;

		if (t == 4)
			need = at + 3 <= in_len ? 3 + in[at + 2] : 0;
		else if (t == 2)
			need = at + 5 <= in_len ? 5 + le16(in + at + 3) : 0;
		else if (t == 5)	/* ISO: not ours */
			need = at + 5 <= in_len ? 5 + (le16(in + at + 3) & 0x3FFF) : 0;
		else {			/* not a packet we know: drop what is there */
			at = in_len;
			break;
		}
		if (!need || at + need > in_len)
			break;
		if (ble_packet && t != 5)
			ble_packet(1, in + at, need);
		if (t == 4)
			event(in + at + 1, need - 1);
		else if (t == 2)
			acl(in + at + 1, need - 1);
		at += need;
	}
	memmove(in, in + at, (size_t)(in_len - at));
	in_len -= at;
}

void ble_poll(uint32_t t)
{
	now = t;
	if (ble.state == BLE_OPENING) {
		int s, max;

		if ((int32_t)(now - next_try) < 0)
			return;
		s = try_open();
		ble.tries++;
		if (s >= 0) {
			fd = s;
			logf_("bound the HCI user channel");
			setup();
		} else {
			ble.err = -s;
			max = -s == ENODEV || -s == ENOENT ? NODEV_TRIES : BIND_TRIES;
			logf_("bind: %s, try %d", strerror(-s), ble.tries);
			if (-s == EACCES || -s == EPERM) {	/* the sandbox: Bluetooth is off in Settings */
				fail("Bluetooth is off", 0);
				ble.err = -s;
				ble.bind_err = 1;
				return;
			}
			if (-s != EBUSY && -s != ENODEV && -s != ENOENT) {
				fail("no Bluetooth controller", 0);
				ble.err = -s;
				ble.bind_err = 1;
				return;
			}
			if (ble.tries >= max) {
				ble.why = -s == EBUSY ? "in use" : "no Bluetooth controller";
				ble.bind_err = 1;
				set_state(-s == EBUSY ? BLE_BUSY : BLE_FAILED);
				return;
			}
			next_try = now + 500;
		}
		if (ble_changed)
			ble_changed();
		return;
	}
	if (fd < 0)
		return;
	for (;;) {
		ssize_t r = read(fd, in + in_len, sizeof(in) - (size_t)in_len);

		if (r > 0) {
			in_len += (int)r;
			take_in();
			if (fd < 0)
				return;
			continue;
		}
		if (r == 0 || (errno != EAGAIN && errno != EINTR)) {
			fail(r == 0 ? "the controller went away" : "reading the controller", 0);
			return;
		}
		break;
	}
	if (waiting && now - sent_at > CMD_TIMEOUT) {
		fail("the controller does not answer", 0);
		return;
	}
	if (ble.state == BLE_IDLE && !q_n && !waiting && scanning_wanted)
		ble_scan(1);
	if (ble.state == BLE_CONNECTING && !gatt.up && !cancelling && now - conn_at > CONN_TIMEOUT) {
		logf_("no answer in %d s", CONN_TIMEOUT / 1000);
		ble_disconnect();
	}
	if (att_op && now - att_sent > ATT_TIMEOUT) {
		logf_("ATT: no answer to 0x%02X", att_op);
		att_idle();
		ble_disconnect();
	}
	cmd_next();
}

/* ---- names ---------------------------------------------------------------------------- */

const char *ble_hci_error(int s)
{
	switch (s) {
	case 0x00: return "Success";
	case 0x02: return "Unknown Connection Identifier";
	case 0x05: return "Authentication Failure";
	case 0x07: return "Memory Capacity Exceeded";
	case 0x08: return "Connection Timeout";
	case 0x0C: return "Command Disallowed";
	case 0x0D: return "Limited Resources";
	case 0x12: return "Invalid HCI Command Parameters";
	case 0x13: return "Remote User Terminated Connection";
	case 0x14: return "Remote Device Terminated: Low Resources";
	case 0x15: return "Remote Device Terminated: Power Off";
	case 0x16: return "Connection Terminated by Local Host";
	case 0x1A: return "Unsupported Remote Feature";
	case 0x1F: return "Unspecified Error";
	case 0x22: return "LL Response Timeout";
	case 0x28: return "Instant Passed";
	case 0x3B: return "Unacceptable Connection Parameters";
	case 0x3D: return "Connection Terminated: MIC Failure";
	case 0x3E: return "Connection Failed to be Established";
	}
	return "HCI error";
}

const char *ble_att_error(int c)
{
	switch (c) {
	case 0x01: return "Invalid Handle";
	case 0x02: return "Read Not Permitted";
	case 0x03: return "Write Not Permitted";
	case 0x04: return "Invalid PDU";
	case 0x05: return "Insufficient Authentication";
	case 0x06: return "Request Not Supported";
	case 0x07: return "Invalid Offset";
	case 0x08: return "Insufficient Authorization";
	case 0x0A: return "Attribute Not Found";
	case 0x0B: return "Attribute Not Long";
	case 0x0C: return "Insufficient Encryption Key Size";
	case 0x0D: return "Invalid Attribute Value Length";
	case 0x0E: return "Unlikely Error";
	case 0x0F: return "Insufficient Encryption";
	case 0x11: return "Insufficient Resources";
	}
	return c >= 0x80 ? "Application Error" : "ATT error";
}

const char *ble_uuid_str(const uint8_t *u, int len, char *buf)
{
	if (len == 2) {
		sprintf(buf, "0x%04X", le16(u));
		return buf;
	}
	sprintf(buf, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", u[15], u[14], u[13], u[12],
		u[11], u[10], u[9], u[8], u[7], u[6], u[5], u[4], u[3], u[2], u[1], u[0]);
	return buf;
}

/* vendors' own services and characteristics: Philips Hue's and OKIN's, after what others read from
 * their devices (neither maker publishes a specification); the ones nobody has worked out stay unnamed */
enum { HUE_ON = 1, HUE_LEVEL, HUE_MIRED, HUE_ZIGBEE, OKIN_KEYS };
static const struct { const char *uuid, *name; int kind; } vendor_uuids[] = {
	{ "932c32bd-0000-47a2-835a-a8d455b859dd", "Hue light control", 0 },
	{ "932c32bd-0002-47a2-835a-a8d455b859dd", "Hue on/off", HUE_ON },
	{ "932c32bd-0003-47a2-835a-a8d455b859dd", "Hue brightness", HUE_LEVEL },
	{ "932c32bd-0004-47a2-835a-a8d455b859dd", "Hue colour temperature", HUE_MIRED },
	{ "932c32bd-0005-47a2-835a-a8d455b859dd", "Hue colour", 0 },
	{ "932c32bd-0006-47a2-835a-a8d455b859dd", "Hue identify", 0 },
	{ "932c32bd-0007-47a2-835a-a8d455b859dd", "Hue combined control", 0 },
	{ "97fe6561-0001-4f62-86e9-b71ee2da3d22", "Hue Zigbee address", HUE_ZIGBEE },
	{ "97fe6561-0003-4f62-86e9-b71ee2da3d22", "Hue device name", 0 },
	{ "62741523-52f9-8864-b1ab-3b3a8d65950b", "OKIN bed control", 0 },
	{ "62741525-52f9-8864-b1ab-3b3a8d65950b", "OKIN bed command", OKIN_KEYS },
	{ "62741625-52f9-8864-b1ab-3b3a8d65950b", "OKIN bed status", 0 },
};

static int vendor_uuid(const uint8_t *u, int len)
{
	char s[40];

	if (len != 16)
		return -1;
	ble_uuid_str(u, len, s);
	for (int i = 0; i < (int)(sizeof(vendor_uuids) / sizeof(vendor_uuids[0])); i++)
		if (!strcmp(s, vendor_uuids[i].uuid))
			return i;
	return -1;
}

const char *ble_uuid_name(const uint8_t *u, int len)
{
	static const uint8_t base[12] = { 0xFB, 0x34, 0x9B, 0x5F, 0x80, 0x00, 0x00, 0x80, 0x00, 0x10, 0x00, 0x00 };
	int i;

	if (len == 2)
		return ids_uuid16(le16(u));
	if (len == 16 && !memcmp(u, base, 12) && !u[14] && !u[15])	/* a 16-bit one written long */
		return ids_uuid16(le16(u + 12));
	if ((i = vendor_uuid(u, len)) >= 0)
		return vendor_uuids[i].name;
	return 0;
}

const char *ble_vendor_value(const uint8_t *u, int len, const uint8_t *v, int n, char *out, int size)
{
	int i = vendor_uuid(u, len), m;

	switch (i < 0 ? 0 : vendor_uuids[i].kind) {
	case HUE_ON:
		if (n != 1 || v[0] > 1)
			return 0;
		snprintf(out, size, "%s", v[0] ? "on" : "off");
		return out;
	case HUE_LEVEL:			/* 1 to 254 */
		if (n != 1)
			return 0;
		snprintf(out, size, "%d %% · %d of 254", (v[0] * 100 + 127) / 254, v[0]);
		return out;
	case HUE_MIRED:			/* 1,000,000 / kelvin, least significant byte first */
		if (n != 2 || !(m = v[0] | v[1] << 8))
			return 0;
		snprintf(out, size, "%d K · %d mired", (1000000 + m / 2) / m, m);
		return out;
	case HUE_ZIGBEE:		/* its IEEE address, least significant byte first */
		if (n != 8)
			return 0;
		snprintf(out, size, "%02X:%02X:%02X:%02X:%02X:%02X:%02X:%02X", v[7], v[6], v[5], v[4], v[3], v[2], v[1],
			 v[0]);
		return out;
	case OKIN_KEYS: {		/* 04 02 and the keys held, a bit each, most significant byte first */
		static const struct { uint32_t bit; const char *name; } keys[] = {
			{ 0x1, "head up" }, { 0x2, "head down" }, { 0x4, "feet up" }, { 0x8, "feet down" },
			{ 0x20000, "light" },
		};
		uint32_t k;
		int o = 0;

		if (n != 6 || v[0] != 4 || v[1] != 2)
			return 0;
		k = (uint32_t)v[2] << 24 | v[3] << 16 | v[4] << 8 | v[5];
		if (!k) {
			snprintf(out, size, "stop");
			return out;
		}
		out[0] = 0;
		for (int j = 0; j < (int)(sizeof(keys) / sizeof(keys[0])); j++)
			if (k & keys[j].bit) {
				o += snprintf(out + o, size - o, "%s%s", o ? " + " : "", keys[j].name);
				k &= ~keys[j].bit;
			}
		if (k)			/* presets, massage, flat: their bits differ between the makers' remotes */
			snprintf(out + o, size - o, "%skeys 0x%08X", o ? " + " : "", (unsigned)k);
		return out;
	}
	}
	return 0;
}

const char *ble_props_str(int p, char *buf, int size)
{
	int k = 0;

	buf[0] = 0;
	if (p & P_READ)
		k += snprintf(buf + k, size - k, "R ");
	if (p & P_WRITE)
		k += snprintf(buf + k, size - k, "W ");
	if (p & P_WNR)
		k += snprintf(buf + k, size - k, "WnR ");
	if (p & P_NOTIFY)
		k += snprintf(buf + k, size - k, "N ");
	if (p & P_INDICATE)
		k += snprintf(buf + k, size - k, "I ");
	if (p & P_BROADCAST)
		k += snprintf(buf + k, size - k, "B ");
	if (p & P_SIGNED)
		k += snprintf(buf + k, size - k, "S ");
	if (k)
		buf[k - 1] = 0;
	return buf;
}

int ble_parse_value(const char *s, uint8_t *out, int max)
{
	int n = 0;

	while (*s == ' ')
		s++;
	if (*s == '"') {
		const char *e = strrchr(s + 1, '"');

		if (!e || e[1])
			return -1;
		for (s++; s < e; s++) {
			if (n == max)
				return -1;
			out[n++] = (uint8_t)*s;
		}
		return n;
	}
	while (*s) {
		int h, l;

		if (*s == ' ' || *s == ':' || *s == ',') {
			s++;
			continue;
		}
		if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
			s += 2;
		h = hexval_(s[0]);
		l = h < 0 ? -1 : hexval_(s[1]);
		if (h < 0 || l < 0 || n == max)
			return -1;
		out[n++] = (uint8_t)(h << 4 | l);
		s += 2;
	}
	return n;
}
