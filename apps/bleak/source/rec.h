/* SPDX-License-Identifier: MIT */
/*
 * BLEak's files (rec.c): a recording (pcapng with every HCI packet, JSON
 * lines with every advert decoded, CSV with a row per device at the
 * stop), the adverts of one device, and the watch list.
 */
#pragma once

#include <stdint.h>

#include "ble.h"

enum { REC_PCAP = 1, REC_JSON = 2, REC_CSV = 4 };

struct rec {
	int on;
	int formats;
	char dir[160], name[64];
	uint32_t start_ms;
	long packets, adverts;
	long bytes;
	const char *error;	/* why it stopped by itself */
};
extern struct rec rec;

/* wall time of the app's millisecond clock, set once at the start */
void rec_clock(uint32_t now_ms);
long long rec_wall_us(uint32_t ms);
const char *rec_time(uint32_t ms, char *buf, int with_ms);	/* "14:36:21" or "14:36:21.408" */

int rec_start(const char *dir, const char *name, int formats, uint32_t now_ms);
void rec_packet(int in, const uint8_t *h4, int len, uint32_t now_ms);
void rec_advert(const struct dev *d, int evtype, const uint8_t *data, int len, int rssi, int phy, uint32_t now_ms);
void rec_comment(const char *text);		/* goes with the next packet in the pcapng */
void rec_flush(void);				/* to the card, synced */
void rec_stop(uint32_t now_ms);			/* the CSV, then everything closed and synced */
void rec_default_name(char *buf, int size);	/* bleak-20261118-1436 */

/* n packets, each from get(i) (-1 to leave it out), as a pcapng of their own (Save these packets…);
 * -1 when it could not be written, and then it is not there */
int rec_save_packets(const char *path, int n, int (*get)(int i, int *in, const uint8_t **h4, int *len,
							    long long *us));
/* one device's adverts as JSON lines (Save adverts…) */
int rec_save_device(const char *path, const struct dev *d);
/* one device as a JSON object into the log (Copy as JSON) */
int rec_device_json(const struct dev *d, char *out, int size);
/* the GATT table as JSON */
int rec_save_gatt(const char *path);

/* ---- recordings on the card, to look at again --------------------------------------- */

#define REC_LIST_MAX	64

struct rec_entry {
	char name[64];
	int formats;		/* REC_* of the files there */
	long long bytes;	/* all its files */
	long long mtime;	/* the newest file's, seconds */
};

struct rec_dev {		/* a row of a recording's CSV */
	char addr[18], type[8], name[40], vendor[48], tags[40], watch[32], guess[40];
	int adverts, rssi_last, rssi_max;
};

/* the recordings in dir (NAME.pcapng, .csv, .jsonl), the newest first */
int rec_find(const char *dir, struct rec_entry *out, int max);
/* a recording's CSV, the strongest first; -1 when it cannot be read */
int rec_load_csv(const char *path, struct rec_dev *out, int max);
/* a recording's files gone; how many */
int rec_delete(const char *dir, const char *name);

/* ---- what devices said over GATT (ble_known), one line each ----------------------------- */

int known_load(const char *path);
int known_save(const char *path);

/* ---- bonds (ble_bonds), one line each: they hold keys, so APP_CONFIG, not the card ------- */

int bonds_load(const char *path);
int bonds_save(const char *path);

/* ---- the watch list ---------------------------------------------------------------- */

#define WATCH_MAX	32

struct watch {
	uint8_t addr[6], raw_type;
	char name[32];
	long long seen_us, before_first_us, before_last_us;	/* wall times, 0 never */
	uint32_t last_ms;		/* this run, 0 not yet */
	uint32_t run_first_ms;
	uint32_t quiet_until;		/* no alert before this */
};
extern struct watch watches[WATCH_MAX];
extern int n_watches;

int watch_load(const char *path);
int watch_save(const char *path);
int watch_add(const struct dev *d, const char *name);
void watch_remove(int i);
int watch_of(const uint8_t *addr, int raw_type);	/* its index, -1 none */
/* a watched device's advert: 1 when it is an alert (back after 5 min away, or first seen) */
int watch_seen(int i, uint32_t now_ms);
