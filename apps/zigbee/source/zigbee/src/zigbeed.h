/* SPDX-License-Identifier: MIT */
/*
 * zigbeed.h — the state of zigbeed, a Zigbee coordinator and trust centre
 * on top of a plain 802.15.4 radio (esp_zb_proto.h). See docs/ZIGBEE.md.
 */
#ifndef ZIGBEED_H
#define ZIGBEED_H

#include <stdbool.h>
#include <stdint.h>

#include "json.h"
#include "zframe.h"

#define MAX_DEVICES	64
#define MAX_EPS		8
#define MAX_CLUSTERS	24
#define MAX_VALS	24
#define MAX_STEPS	32
#define MAX_NBRS	32
#define MAX_APSQ	24
#define MAX_TXNS	32
#define MAX_CLIENTS	8
#define MAX_RTX		64

#define OUR_EP		1

extern int verbose;
#define logv(...) do { if (verbose) logf_(__VA_ARGS__); } while (0)
void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

int64_t now_ms(void);
void random_bytes(void *p, int n);
void ext_str(const uint8_t ext[8], char out[24]);	/* aa:bb:..., most significant first */
int ext_parse(const char *s, uint8_t ext[8]);

/* ---- the network ------------------------------------------------------------- */

struct net {
	bool formed;
	uint8_t channel;
	int8_t power;
	uint16_t pan;
	uint8_t ext_pan[8];
	uint8_t key[16];
	uint8_t key_seq;
	uint32_t nwk_counter, aps_counter;
	uint32_t nwk_saved, aps_saved;	/* the counters are saved ahead of these */
	uint8_t ext[8];			/* ours */
	uint8_t mac_seq, nwk_seq, aps_seq, zdo_tsn, zcl_tsn, route_req_id;
	int64_t permit_until;
	bool radio_on;
	uint8_t c6_ext[8];
	bool c6_known;
	int8_t ed[16];			/* the last energy scan, -128: none */
	int64_t ed_time;
	char data_dir[200];
};
extern struct net net;

/* ---- devices ----------------------------------------------------------------- */

struct zep {
	uint8_t id;
	uint16_t profile, device_id;
	uint8_t nin, nout;
	uint16_t in[MAX_CLUSTERS], out[MAX_CLUSTERS];
};

struct aval {
	uint8_t ep;
	uint16_t cluster, attr;
	uint8_t type, size;
	uint8_t data[8];
	int64_t when;
};

enum step_kind { ST_NODE, ST_ACTIVE_EP, ST_SIMPLE, ST_BASIC, ST_BIND, ST_REPORT, ST_CIE, ST_READ };

struct step {
	uint8_t kind, ep;
	uint16_t cluster;
};

struct dev {
	bool used;
	uint8_t ext[8];
	uint16_t nwk;
	char name[32], room[24];
	uint8_t cap;			/* MAC capability: CAP_* */
	uint16_t parent;		/* 0x0000: our child; 0xffff: not known */
	bool joined;			/* has the network key */
	bool left;
	uint8_t link_key[16];
	bool unique_key;		/* link_key is the device's own; else the global default */
	uint8_t pending_key[16];	/* sent, not yet verified */
	bool key_pending;
	uint32_t nwk_in, aps_in;	/* the last frame counters heard */
	/* interview */
	char manuf[33], model[33];
	int power_source;		/* Basic 0x0007, -1 not known */
	uint16_t manuf_code;
	uint8_t logical_type;		/* 0 coordinator, 1 router, 2 end device; from the node descriptor */
	uint8_t nep;
	struct zep eps[MAX_EPS];
	struct step steps[MAX_STEPS];
	uint8_t nsteps, step, tries;
	uint8_t step_tsn;
	bool interviewing, interviewed;
	int64_t step_deadline;
	/* routing */
	uint8_t nrelay;
	uint16_t relays[NWK_MAX_RELAYS];
	/* link */
	int8_t rssi;
	uint8_t lqi;
	int64_t last_seen;		/* ms, monotonic */
	int64_t last_seen_wall;		/* seconds, wall clock */
	/* last values */
	struct aval vals[MAX_VALS];
};

extern struct dev devs[MAX_DEVICES];

struct dev *dev_by_ext(const uint8_t ext[8]);
struct dev *dev_by_nwk(uint16_t nwk);
struct dev *dev_find(const char *s);		/* name, IEEE address or 0xNNNN */
struct dev *dev_new(const uint8_t ext[8]);
void dev_remove(struct dev *d);
bool dev_sleepy(const struct dev *d);
const char *dev_label(const struct dev *d, char buf[24]);
const uint8_t *dev_link_key(const struct dev *d);
void dev_set_val(struct dev *d, uint8_t ep, uint16_t cluster, uint16_t attr, uint8_t type,
		 const uint8_t *p, int size);
/* The first endpoint with cluster as a server (in), or 0. */
uint8_t dev_ep_for(const struct dev *d, uint16_t cluster);
void dev_json(struct jbuf *b, const char *key, const struct dev *d, bool full);
void dev_dirty(void);
void devs_save_if_dirty(void);
void devs_save_now(void);
int devs_load(void);
int net_load(void);
void net_save(void);

/* ---- radio ------------------------------------------------------------------- */

int radio_open(const char *path);
extern int radio_fd;
/* Sends one MAC frame; returns the radio seq used, or -1. */
int radio_tx(const uint8_t *frame, int len, bool cca, bool indirect, uint8_t dst_mode, const uint8_t *dst);
int radio_cmd(uint8_t type, const void *body, int len);
void radio_configure(void);
void radio_read(void);

/* ---- the stack (net.c) ------------------------------------------------------- */

struct zb_ed_done;
void net_ed_done(const struct zb_ed_done *d);
void net_rx_frame(const uint8_t *f, int len, int8_t rssi, uint8_t lqi);
void net_tx_done(uint8_t seq, uint8_t status, uint8_t flags);
void net_tick(void);
void net_start(void);
void net_permit(int seconds);
int net_form(int channel);
bool net_up(void);			/* formed and on the air */
void ev_network(void);

/* Sends a ZCL frame to a device; returns the TSN used, or -1. */
int zcl_send(struct dev *d, uint8_t ep, uint16_t cluster, uint8_t fc, uint16_t manuf, uint8_t cmd,
	     const uint8_t *payload, int len, int txn);
int zdo_send(struct dev *d, uint16_t cluster, const uint8_t *payload, int len, int txn);
void dev_interview(struct dev *d);
void dev_leave(struct dev *d, int txn);
void net_mtorr(void);

/* ---- transactions: a client request waiting for an answer from a device ------ */

enum txn_kind { TX_ZCL = 1, TX_ZDO, TX_LEAVE };

struct txn {
	bool used;
	int client;		/* index, or -1 for internal ones */
	long long id;
	uint8_t kind;
	uint16_t nwk;
	uint8_t tsn;
	uint16_t cluster;
	uint8_t cmd;		/* the command sent */
	int64_t deadline;
};
extern struct txn txns[MAX_TXNS];
int txn_new(int client, long long id, uint8_t kind, int timeout_ms);
void txn_finish(int t, bool ok, const char *error, void (*result)(struct jbuf *b, void *arg), void *arg);
void txn_tick(void);

/* ---- the client socket (api.c) ----------------------------------------------- */

#define EV_DEVICE	(1 << 0)
#define EV_REPORT	(1 << 1)
#define EV_FRAME	(1 << 2)
#define EV_NETWORK	(1 << 3)
#define EV_COMMAND	(1 << 4)

int api_listen(const char *path);
void api_accept(void);
void api_client_io(int i, bool readable, bool writable);
int api_fds(int *fds, short *events, int *idx, int max);
void api_reply(int client, long long id, bool ok, const char *error, const char *result_json);
/* Sends {"event": name, ...b} to every client that subscribed to mask. b
 * holds the members without braces. */
void api_event(uint32_t mask, const char *name, struct jbuf *members);
bool api_wants(uint32_t mask);
extern int listen_fd;

/* ---- finding networks, listening (sniff.c) ----------------------------------- */

enum { SNIFF_OFF, SNIFF_DISCOVER, SNIFF_LISTEN };
int sniff_mode(void);
int radio_channel(void);		/* the channel the radio is on now */
bool sniff_may_send(void);		/* false: the own network's frames wait */
void sniff_rx(const uint8_t *f, int len, int8_t rssi, uint8_t lqi);
void sniff_radio(void);			/* the radio again as the sniffer wants it */
int sniff_discover(int dwell_ms, uint32_t channels);
int sniff_listen(int channel, int seconds);
void sniff_stop(void);
void sniff_tick(void);
void sniff_json(struct jbuf *b);

/* ---- traffic (traffic.c) ----------------------------------------------------- */

enum { DIR_RX, DIR_TX };
void traffic_add(int dir, const uint8_t *f, int len, int8_t rssi, uint8_t lqi, int status);
void traffic_tx_status(uint8_t seq, uint8_t status);
void traffic_json_list(struct jbuf *b, int count, uint32_t since);
int traffic_json_frame(struct jbuf *b, uint32_t id);
int traffic_capture(const char *path);	/* NULL: stop */

#endif
