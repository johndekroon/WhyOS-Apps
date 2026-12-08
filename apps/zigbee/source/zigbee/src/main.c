/* SPDX-License-Identifier: MIT */
/*
 * zigbeed — a Zigbee coordinator and trust centre for the WHY2025 badge.
 *
 *   zigbeed [-r /dev/zb0] [-s /var/run/zigbeed.sock] [-d /data/zigbee]
 *           [-c CHANNEL] [-p DBM] [-P PIDFILE] [-v]
 *
 * The radio is the C6's 802.15.4 radio through /dev/zb0 (esp_zb_proto.h),
 * or, for tests, a SOCK_SEQPACKET Unix socket that speaks the same messages
 * (test/sim.py). Clients talk JSON lines over the socket (docs/ZIGBEE.md).
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "../esp_zb_proto.h"
#include "zigbeed.h"

int verbose;
struct net net;
int radio_fd = -1;
struct txn txns[MAX_TXNS];
static volatile sig_atomic_t stop;
static uint8_t radio_seq;
static int64_t last_status, radio_conf_time;

void logf_(const char *fmt, ...)
{
	va_list ap;
	struct timespec ts;

	clock_gettime(CLOCK_REALTIME, &ts);
	fprintf(stderr, "%02ld:%02ld:%02ld.%03ld ", (long)(ts.tv_sec / 3600 % 24), (long)(ts.tv_sec / 60 % 60),
		(long)(ts.tv_sec % 60), ts.tv_nsec / 1000000);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

int64_t now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void random_bytes(void *p, int n)
{
	int fd = open("/dev/urandom", O_RDONLY);

	if (fd < 0 || read(fd, p, n) != n) {
		logf_("no /dev/urandom");
		exit(1);
	}
	close(fd);
}

void ext_str(const uint8_t ext[8], char out[24])
{
	snprintf(out, 24, "%02x:%02x:%02x:%02x:%02x:%02x:%02x:%02x",
		 ext[7], ext[6], ext[5], ext[4], ext[3], ext[2], ext[1], ext[0]);
}

int ext_parse(const char *s, uint8_t ext[8])
{
	unsigned x[8];
	char tail;

	if (strlen(s) == 16) {
		for (int i = 0; i < 8; i++) {
			if (sscanf(s + 2 * i, "%2x", &x[i]) != 1)
				return -1;
			ext[7 - i] = x[i];
		}
		return 0;
	}
	if (sscanf(s, "%x:%x:%x:%x:%x:%x:%x:%x%c", &x[0], &x[1], &x[2], &x[3], &x[4], &x[5], &x[6], &x[7],
		   &tail) != 8)
		return -1;
	for (int i = 0; i < 8; i++) {
		if (x[i] > 255)
			return -1;
		ext[7 - i] = x[i];
	}
	return 0;
}

/* ---- the radio --------------------------------------------------------------- */

int radio_open(const char *path)
{
	struct stat st;

	if (stat(path, &st) == 0 && S_ISSOCK(st.st_mode)) {
		struct sockaddr_un sa = { .sun_family = AF_UNIX };
		int fd = socket(AF_UNIX, SOCK_SEQPACKET, 0);

		snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", path);
		if (fd < 0 || connect(fd, (struct sockaddr *)&sa, sizeof(sa))) {
			logf_("radio %s: %s", path, strerror(errno));
			return -1;
		}
		return fd;
	}
	return open(path, O_RDWR);
}

int radio_cmd(uint8_t type, const void *body, int len)
{
	uint8_t buf[ZB_MAX_MSG];
	struct zb_hdr *h = (struct zb_hdr *)buf;

	if (radio_fd < 0 || len + (int)sizeof(*h) > (int)sizeof(buf))
		return -1;
	memset(h, 0, sizeof(*h));
	h->type = type;
	h->seq = ++radio_seq ? radio_seq : ++radio_seq;
	if (len)
		memcpy(buf + sizeof(*h), body, len);
	if (write(radio_fd, buf, sizeof(*h) + len) < 0) {
		logf_("radio write: %s", strerror(errno));
		return -1;
	}
	return h->seq;
}

int radio_tx(const uint8_t *frame, int len, bool cca, bool indirect, uint8_t dst_mode, const uint8_t *dst)
{
	uint8_t body[sizeof(struct zb_tx) + ZB_MAX_FRAME];
	struct zb_tx *t = (struct zb_tx *)body;
	int seq;

	if (len < 3 || len > ZB_MAX_FRAME || !sniff_may_send())
		return -1;
	memset(t, 0, sizeof(*t));
	t->flags = (cca ? ZB_TX_CCA : 0) | (indirect ? ZB_TX_INDIRECT : 0);
	if (indirect) {
		t->dst_mode = dst_mode;
		memcpy(t->dst, dst, dst_mode == ZB_ADDR_SHORT ? 2 : 8);
	}
	memcpy(body + sizeof(*t), frame, len);
	seq = radio_cmd(ZB_CMD_TX, body, sizeof(*t) + len);
	traffic_add(DIR_TX, frame, len, 0, 0, seq);
	return seq;
}

void radio_configure(void)
{
	struct zb_config c = { 0 };

	if (sniff_mode()) {
		sniff_radio();
		return;
	}
	c.channel = net.channel;
	c.tx_power_dbm = net.power;
	c.pan_id = net.pan;
	c.short_addr = 0x0000;
	c.flags = ZB_CFG_COORD;
	memcpy(c.ext_addr, net.ext, 8);
	radio_cmd(ZB_CMD_CONFIG, &c, sizeof(c));
	radio_cmd(ZB_CMD_ENABLE, NULL, 0);
	net.radio_on = true;
	radio_conf_time = now_ms();
}

void api_scan_done(const struct zb_ed_done *d);

void radio_read(void)
{
	uint8_t buf[512];
	struct zb_hdr *h = (struct zb_hdr *)buf;
	ssize_t n = read(radio_fd, buf, sizeof(buf));
	uint8_t *body = buf + sizeof(*h);
	int blen = n - sizeof(*h);

	if (n <= 0) {
		if (n == 0 || (errno != EAGAIN && errno != EINTR)) {
			logf_("radio closed");
			stop = 1;
		}
		return;
	}
	if (n < (ssize_t)sizeof(*h))
		return;
	switch (h->type) {
	case ZB_EVT_RX: {
		const struct zb_rx *r = (const struct zb_rx *)body;

		if (blen < (int)sizeof(*r) + 3)
			return;
		net_rx_frame(body + sizeof(*r), blen - sizeof(*r), r->rssi_dbm, r->lqi);
		break;
	}
	case ZB_EVT_TX_DONE: {
		const struct zb_tx_done *d = (const struct zb_tx_done *)body;

		if (blen < (int)sizeof(*d))
			return;
		traffic_tx_status(h->seq, d->status);
		net_tx_done(h->seq, d->status, d->flags);
		break;
	}
	case ZB_EVT_ED_DONE:
		if (blen >= (int)sizeof(struct zb_ed_done)) {
			const struct zb_ed_done *d = (const struct zb_ed_done *)body;

			memcpy(net.ed, d->dbm, 16);
			net.ed_time = now_ms();
			net_ed_done(d);
			api_scan_done(d);
		}
		break;
	case ZB_EVT_STATUS:
		if (blen >= (int)sizeof(struct zb_status)) {
			const struct zb_status *s = (const struct zb_status *)body;

			memcpy(net.c6_ext, s->ext_addr, 8);
			net.c6_known = true;
			/* an answer from before the last configuration says nothing */
			if (net.radio_on && s->state == ZB_STATE_OFF && net.formed &&
			    now_ms() - radio_conf_time > 2000) {
				logf_("the radio is off: configuring it again");
				radio_configure();
			}
		}
		break;
	case ZB_EVT_ERROR:
		if (blen >= (int)sizeof(struct zb_error)) {
			const struct zb_error *e = (const struct zb_error *)body;

			logf_("radio: command 0x%02x refused: %u (%d)", e->cmd_type, e->code, e->detail);
		}
		break;
	case ZB_EVT_RESET:
		logf_("the C6 restarted");
		net.radio_on = false;
		if (net.formed)
			radio_configure();
		break;
	}
}

/* ---- transactions ------------------------------------------------------------ */

int txn_new(int client, long long id, uint8_t kind, int timeout_ms)
{
	for (int i = 0; i < MAX_TXNS; i++) {
		if (!txns[i].used) {
			memset(&txns[i], 0, sizeof(txns[i]));
			txns[i].used = true;
			txns[i].client = client;
			txns[i].id = id;
			txns[i].kind = kind;
			txns[i].deadline = now_ms() + timeout_ms;
			return i;
		}
	}
	return -1;
}

void txn_finish(int t, bool ok, const char *error, void (*result)(struct jbuf *b, void *arg), void *arg)
{
	struct jbuf b;

	if (t < 0 || t >= MAX_TXNS || !txns[t].used)
		return;
	txns[t].used = false;
	if (txns[t].client < 0)
		return;
	jb_init(&b);
	if (result)
		result(&b, arg);
	api_reply(txns[t].client, txns[t].id, ok, error, b.len ? b.buf : NULL);
	jb_free(&b);
}

void txn_tick(void)
{
	int64_t now = now_ms();

	for (int i = 0; i < MAX_TXNS; i++)
		if (txns[i].used && now > txns[i].deadline)
			txn_finish(i, false, "no answer from the device", NULL, NULL);
}

/* ---- main -------------------------------------------------------------------- */

static void on_signal(int sig)
{
	(void)sig;
	stop = 1;
}

static void usage(void)
{
	fprintf(stderr, "usage: zigbeed [-r RADIO] [-s SOCKET] [-d DATADIR] [-c CHANNEL] [-p DBM] [-P PIDFILE] [-v]\n");
	exit(2);
}

int main(int argc, char **argv)
{
	const char *radio = "/dev/zb0", *sock = "/var/run/zigbeed.sock", *pidfile = NULL;
	int channel = 0, opt;

	/* as a service (docs/APPS.md), its data is APP_DATA */
	snprintf(net.data_dir, sizeof(net.data_dir), "%s", getenv("APP_DATA") ? getenv("APP_DATA") : "/data/zigbee");
	net.power = 10;
	while ((opt = getopt(argc, argv, "r:s:d:c:p:P:v")) != -1) {
		switch (opt) {
		case 'r': radio = optarg; break;
		case 's': sock = optarg; break;
		case 'd': snprintf(net.data_dir, sizeof(net.data_dir), "%s", optarg); break;
		case 'c': channel = atoi(optarg); break;
		case 'p': net.power = atoi(optarg); break;
		case 'P': pidfile = optarg; break;
		case 'v': verbose = 1; break;
		default: usage();
		}
	}
	if (channel && (channel < 11 || channel > 26))
		usage();
	if (net.power < ZB_POWER_MIN || net.power > ZB_POWER_MAX)
		usage();
	mkdir(net.data_dir, 0700);
	signal(SIGTERM, on_signal);
	signal(SIGINT, on_signal);
	signal(SIGPIPE, SIG_IGN);

	radio_fd = radio_open(radio);
	if (radio_fd < 0) {
		logf_("cannot open the radio %s: %s", radio, strerror(errno));
		return 1;
	}
	if (api_listen(sock) < 0)
		return 1;
	if (pidfile) {
		FILE *f = fopen(pidfile, "w");

		if (f) {
			fprintf(f, "%d\n", (int)getpid());
			fclose(f);
		}
	}
	if (net_load() == 0)
		logf_("network: channel %d, PAN 0x%04x, %d devices", net.channel, net.pan, devs_load());
	if (channel)
		net.channel = channel;
	radio_cmd(ZB_CMD_STATUS, NULL, 0);
	last_status = now_ms();
	net_start();

	while (!stop) {
		struct pollfd pfd[2 + MAX_CLIENTS];
		int idx[2 + MAX_CLIENTS], n = 0;

		pfd[n].fd = radio_fd;
		pfd[n].events = POLLIN;
		idx[n++] = -2;
		pfd[n].fd = listen_fd;
		pfd[n].events = POLLIN;
		idx[n++] = -1;
		{
			int fds[MAX_CLIENTS], ci[MAX_CLIENTS];
			short ev[MAX_CLIENTS];
			int k = api_fds(fds, ev, ci, MAX_CLIENTS);

			for (int i = 0; i < k; i++) {
				pfd[n].fd = fds[i];
				pfd[n].events = ev[i];
				idx[n++] = ci[i];
			}
		}
		if (poll(pfd, n, 50) < 0 && errno != EINTR)
			break;
		if (pfd[0].revents & (POLLIN | POLLHUP | POLLERR))
			radio_read();
		if (pfd[1].revents & POLLIN)
			api_accept();
		for (int i = 2; i < n; i++)
			if (pfd[i].revents)
				api_client_io(idx[i], pfd[i].revents & (POLLIN | POLLHUP | POLLERR),
					      pfd[i].revents & POLLOUT);
		if (now_ms() - last_status > 10000) {
			/* the heartbeat the C6 needs, and its counters */
			radio_cmd(ZB_CMD_STATUS, NULL, 0);
			last_status = now_ms();
		}
		net_tick();
		sniff_tick();
		txn_tick();
		devs_save_if_dirty();
	}
	logf_("stopping");
	radio_cmd(ZB_CMD_DISABLE, NULL, 0);
	net_save();
	devs_save_now();
	unlink(sock);
	if (pidfile)
		unlink(pidfile);
	return 0;
}
