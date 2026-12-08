/* SPDX-License-Identifier: MIT */
/*
 * BLEak's Bluetooth LE side, without drawing (bleak.c draws): the HCI
 * user channel, scanning, what the adverts say, the devices seen, and a
 * small GATT client over ATT. Everything runs from ble_poll(), which the
 * app calls on its tick; nothing blocks.
 */
#pragma once

#include <stdint.h>

/* ---- what an advert says ---------------------------------------------------- */

#define BLE_ADV_MAX	62	/* an advert's data kept per device (legacy is 31) */
#define BLE_RSP_MAX	31
#define BLE_GAPS	32	/* times between adverts for the interval */
#define BLE_HIST	60	/* seconds of signal */
#define BLE_SMOOTH_MS	4000	/* the list sorts on the signal smoothed over this long */

/* the kind of address, from the report's type and the top two bits */
enum { AT_PUBLIC, AT_STATIC, AT_RPA, AT_NRPA, AT_RANDOM };

/* tags on a device */
enum {
	TAG_CONN = 1,		/* connectable */
	TAG_TRACKER = 2,
	TAG_BEACON = 4,
	TAG_SENSOR = 8,
	TAG_PHONE = 16,		/* Apple Continuity, Microsoft Swift Pair: a phone or a computer */
};

/* notes: facts from the adverts that Overview lists */
enum {
	NOTE_FASTPAIR = 1, NOTE_SWIFTPAIR = 2, NOTE_AURACAST = 4, NOTE_MATTER = 8,
	NOTE_IBEACON = 16, NOTE_EDDYSTONE = 32, NOTE_FINDMY = 64, NOTE_BTHOME = 128, NOTE_ENOCEAN = 256,
};

struct dev {
	uint8_t addr[6];	/* as in the report: addr[5] is the first byte written */
	uint8_t raw_type;	/* the report's address type (0 public, 1 random, 2/3 resolved) */
	uint8_t kind;		/* AT_* */
	char name[32];
	uint8_t name_short;	/* 0x08: shortened */
	uint8_t has_company;
	uint16_t company;
	int8_t rssi, rssi_max, tx;
	uint8_t has_tx;
	uint8_t tags;
	uint16_t notes;
	uint8_t ext;		/* seen in an extended report */
	uint8_t sid;		/* its advertising set, when pa_interval */
	uint16_t pa_interval;	/* it sends periodic advertising, this often (1.25 ms); 0 none seen */
	uint8_t phy;		/* 1 1M, 3 Coded */
	uint8_t adv_type;	/* ADV_* of the last advert (not a scan response) */
	uint32_t first_ms, last_ms, adv_ms, rsp_ms;
	uint32_t n_adv;
	uint8_t adv[BLE_ADV_MAX], adv_len, rsp[BLE_RSP_MAX], rsp_len;
	int8_t rssi_adv, rssi_rsp;
	uint16_t gaps[BLE_GAPS];	/* ms between adverts, a ring */
	uint8_t n_gaps, gap_at;
	int8_t hist[BLE_HIST];		/* the strongest each second, a ring by second; -128 none */
	uint32_t hist_sec;		/* the second hist was last written for */
	uint32_t changed_ms;		/* when its advert data last changed */
	uint32_t changes;
	int16_t rssi16;			/* the signal smoothed over about BLE_SMOOTH_MS, in 1/16 dBm: the list's order */
	uint32_t rssi16_ms;		/* when rssi16 last took a value; 0: none yet */
	uint16_t appearance;		/* AD 0x19, when has_appearance */
	uint8_t has_appearance;
	int8_t watch;			/* its index in the watch list, -1 none */
	int8_t known;			/* its index in ble_known, -1 none */
	int8_t bond;			/* its index in ble_bonds (also when its RPA resolves with an IRK), -1 none */
	uint8_t prev[6];		/* has_prev: the address it had before (ble_follow's guess) */
	uint8_t next[6];		/* has_next: the address it went on to */
	uint8_t has_prev, has_next;	/* it came from, or went on to, another address */
	uint8_t followed;		/* ble_follow has judged it */
	uint32_t prev_last_ms;		/* the earlier address's last advert */
	uint16_t rank;			/* its place in the list as last sorted; 0xFFFF new */
};

/* legacy event types as BLEak names them (the extended ones map onto these) */
enum { ADV_IND, ADV_DIRECT_IND, ADV_SCAN_IND, ADV_NONCONN_IND, SCAN_RSP, ADV_EXT };

const char *ble_addr_str(const uint8_t *a, char *buf);	/* "B8:F6:53:2C:91:4E" */
int ble_parse_addr(const char *s, uint8_t *a);		/* 1 when s is an address */
const char *ble_kind_name(int kind);			/* "Public", "Static", "RPA", "NRPA" */
int ble_addr_kind(int raw_type, const uint8_t *a);

/* Takes an advert (or scan response) into d: name, company, TX power, tags,
 * notes. data is its AD structures. */
void ble_take_adv(struct dev *d, int evtype, const uint8_t *data, int len, int rssi, uint32_t now_ms);

/* The name to show: the device's own, else what it said over GATT, else one derived
 * ("Find My accessory"). */
const char *ble_show_name(const struct dev *d, char *buf, int size, int *derived);
uint32_t ble_interval(const struct dev *d);	/* median ms between adverts, 0 unknown */
int ble_bars(int rssi);				/* 1..4 */
const char *ble_seen(uint32_t ago_ms, char *buf);	/* "now", "9s", "4m", "2h" */

/* One AD structure of data[]: its type, its bytes after the type; 0 past the end. */
int ble_ad_next(const uint8_t *data, int len, int *at, int *type, const uint8_t **v, int *vlen);
/* What an AD structure means, in a line ("0x06 · LE General Discoverable · no BR/EDR") */
const char *ble_ad_name(int type);
void ble_ad_decode(int type, const uint8_t *v, int vlen, char *out, int size);
/* the address of the device whose AD structures ble_ad_decode reads, when the caller knows it; 0 not */
extern const uint8_t *ble_ad_addr;
extern const char *ble_ad_devname;	/* and its name, 0 none */

/* ---- names of numbers (ids.c): companies, UUIDs ----------------------------------- */

int ids_load(const char *path);
const char *ids_company(uint16_t id);		/* 0 unknown */
const char *ids_uuid16(uint16_t uuid);		/* a service, characteristic, descriptor or member */
const char *ids_short_company(uint16_t id, char *buf, int size);	/* "Harman" */

/* ---- what devices said about themselves over GATT, kept by address -------------- */

#define BLE_KNOWN	64

struct known {
	uint8_t addr[6], raw_type;
	char name[32];		/* Device Name (0x2A00) */
	char model[32];		/* Model Number String (0x2A24), "Mac17,15" */
	char maker[32];		/* Manufacturer Name String (0x2A29) */
	long long at_us;	/* when it was read, wall time */
	uint8_t guess;		/* carried over from an earlier address (ble_follow): not saved */
};
extern struct known ble_known[BLE_KNOWN];	/* rec.c loads and saves them */
extern int ble_n_known;

int ble_known_of(const uint8_t *addr, int raw_type);	/* its index, -1 none */
/* What the device at addr said: the fields that are not empty replace those kept (the
 * oldest entry goes when the table is full), and its devices name themselves by it.
 * 1 when something changed. */
int ble_know(const uint8_t *addr, int raw_type, const char *name, const char *model, const char *maker,
	     long long at_us);

/* An address that changes (RPA) every quarter of an hour or so: when one falls silent and a new one
 * starts in its place, alike in every way the adverts show (their fields and lengths, the vendor,
 * the advert type, the rhythm, the signal) and with no other address that changed then and could
 * be either, the new one is taken as the same device: it gets the old one's name from GATT, and
 * prev says where it came from. Heard again, the old address undoes the guess. Only within one
 * scan that ran all along: a gap in the scan hides what changed in it. Run on the app's tick. */
void ble_follow(uint32_t now_ms);
extern int ble_follow_on;	/* 0: no guessing */

/* ---- the devices --------------------------------------------------------------- */

#define BLE_MAX_DEV	512

extern struct dev ble_devs[BLE_MAX_DEV];
extern int ble_n_devs;
extern int ble_forgot;		/* dropped because the list was full */

struct dev *ble_find(const uint8_t *addr, int raw_type, int make, uint32_t now_ms);
void ble_forget_old(uint32_t now_ms, uint32_t after_ms);
void ble_clear(void);

/* the open device's last 16 different payloads */
#define BLE_PAYLOADS	16
struct payload {
	uint32_t ms;
	uint8_t rsp, len;
	uint8_t data[BLE_ADV_MAX];
};
extern struct payload ble_payloads[BLE_PAYLOADS];
extern int ble_n_payloads;
extern struct dev *ble_watching_payloads;

/* ---- the controller -------------------------------------------------------------- */

enum {
	BLE_OFF,		/* not opened */
	BLE_OPENING,		/* binding hci0, again after EBUSY/ENODEV */
	BLE_BUSY,		/* another program has it */
	BLE_FAILED,		/* no controller, or it does not answer */
	BLE_SETUP,		/* reset and the masks */
	BLE_SCANNING,
	BLE_IDLE,		/* set up, not scanning (paused, or between) */
	BLE_CONNECTING,
	BLE_CONNECTED,
};

struct ble_cfg {
	int active;		/* active scanning */
	int coded;		/* 1M + Coded (extended scanning) */
	int continuous;		/* 100/100 ms rather than 100/50 */
};

struct ble_state {
	int state;
	int tries;		/* bind attempts so far */
	int err;		/* errno of the last bind, the HCI status of a failure */
	int bind_err;		/* the failure is the bind's: err is an errno */
	const char *why;	/* what failed, for the screen */
	int extended;		/* the controller does extended scanning */
	uint8_t own[6];		/* the badge's address */
	uint32_t adverts;	/* reports taken */
	uint32_t started_ms;
	uint32_t scan_since;	/* when the scan last went on */
};
extern struct ble_state ble;
extern struct ble_cfg ble_cfg;

/* hooks the app sets */
extern void (*ble_log)(const char *line);			/* a line for the log */
extern void (*ble_packet)(int in, const uint8_t *h4, int len);	/* every HCI packet (recording) */
extern void (*ble_advert)(struct dev *d, int evtype, const uint8_t *data, int len, int rssi, int phy);
extern void (*ble_changed)(void);	/* the state changed */

void ble_start(const char *spec, uint32_t now_ms);	/* spec: 0 hci0, "unix:/path" a socket */
void ble_poll(uint32_t now_ms);
void ble_scan(int on);			/* while set up */
void ble_rescan(void);			/* again with ble_cfg as it is now */
void ble_close(void);			/* scan off, disconnect, close */
int ble_fd(void);

/* ---- periodic advertising: one device's train followed ---------------------------- */

#define BLE_PA_MAX	256	/* the train's data kept: a BASE takes about 40 bytes per BIS */

enum { PA_OFF, PA_SYNCING, PA_SYNCED, PA_LOST, PA_FAILED };

struct ble_pa {
	int state;		/* PA_* */
	uint8_t addr[6], addr_type, sid;
	uint16_t handle;
	uint16_t interval;	/* 1.25 ms */
	int phy;
	int status;		/* PA_FAILED: the HCI error */
	uint32_t since_ms;	/* asked, or synced */
	uint32_t reports, changes, last_ms;
	int8_t rssi, tx;
	uint8_t data[BLE_PA_MAX];	/* the last complete data */
	int len, cut;		/* cut: a part was missed */
	uint8_t part[BLE_PA_MAX];	/* the parts of the data coming in */
	int part_len;
	int has_big;		/* a BIGInfo report came */
	uint8_t big[17];	/* its parameters after the sync handle */
	uint32_t big_ms;
};
extern struct ble_pa ble_pa;

int ble_pa_follow(const struct dev *d);	/* 0: it sends none, or the scan is not on */
void ble_pa_stop(void);

/* ---- a connection and its GATT table -------------------------------------------- */

#define GATT_SVCS	32
#define GATT_CHARS	128
#define GATT_VAL	64
#define GATT_NOTES	64

enum { SEC_UNTESTED, SEC_OPEN, SEC_AUTH, SEC_ERROR };
enum { P_BROADCAST = 1, P_READ = 2, P_WNR = 4, P_WRITE = 8, P_NOTIFY = 16, P_INDICATE = 32, P_SIGNED = 64, P_EXT = 128 };

struct gsvc {
	uint16_t start, end;
	uint8_t uuid[16], uuid_len;
};

struct gchar {
	int svc;
	uint16_t decl, value, end, cccd;
	uint8_t props;
	uint8_t uuid[16], uuid_len;
	uint8_t val[GATT_VAL], val_len, has_val, val_cut;
	uint8_t sec, err;		/* SEC_*, the ATT error */
	uint8_t sec_write;		/* the outcome came from a write */
	uint8_t notify_on;
	uint32_t tested_ms;
};

struct gnote {
	uint32_t ms;
	int ch;
	uint8_t len, ind;
	uint8_t data[20];
};

/* the steps of connecting, for the screen */
enum { STEP_CONNECT, STEP_MTU, STEP_SERVICES, STEP_NAMES, STEP_DONE };

struct gatt {
	uint8_t addr[6], raw_type;
	uint16_t handle;		/* the controller's; 0 is a valid one */
	int up;				/* connected */
	int step;			/* STEP_* reached */
	uint32_t step_ms[STEP_DONE];	/* how long each took */
	int mtu;
	int n_svc, n_char;
	struct gsvc svc[GATT_SVCS];
	struct gchar ch[GATT_CHARS];
	struct gnote notes[GATT_NOTES];
	int n_notes;			/* all ever: the ring holds the last GATT_NOTES */
	int failed;			/* HCI status of a failed connect, -1 timeout */
	int lost;			/* HCI reason of a disconnect we did not ask for */
	int busy;			/* a request is out */
	int reading_all;
	int encrypted, authenticated;	/* the link: encrypted, with keys from pairing with MITM protection */
	int asks_pair;			/* the device sent a Security Request */
};
extern struct gatt gatt;

int ble_ready(void);		/* set up, and no command out: ble_connect can start */
int ble_connect(const struct dev *d, uint32_t now_ms);
void ble_disconnect(void);
void gatt_read(int ch);
void gatt_read_all(void);
int gatt_write(int ch, const uint8_t *v, int len, int with_response);
void gatt_notify(int ch, int on);

const char *ble_uuid_str(const uint8_t *u, int len, char *buf);	/* "0x2A00" or the 128-bit form */
const char *ble_uuid_name(const uint8_t *u, int len);			/* 0 unknown */
/* a vendor characteristic's value in words (Philips Hue's on/off, brightness, colour temperature,
 * Zigbee address); 0 when BLEak does not know it */
const char *ble_vendor_value(const uint8_t *u, int len, const uint8_t *v, int n, char *out, int size);
const char *ble_props_str(int props, char *buf, int size);		/* "R W WnR N" */
const char *ble_hci_error(int status);
const char *ble_att_error(int code);
int ble_parse_value(const char *s, uint8_t *out, int max);	/* hex bytes or "text"; -1 bad */

/* ---- pairing and bonds (smp.c) --------------------------------------------------- */

enum { PAIR_NONE, PAIR_RUNNING, PAIR_PASSKEY_IN, PAIR_PASSKEY_SHOW, PAIR_COMPARE, PAIR_KEYS, PAIR_DONE,
       PAIR_FAILED };
enum { PM_JUST_WORKS, PM_PASSKEY_IN, PM_PASSKEY_SHOW, PM_COMPARE };
#define PAIR_ERR_TIMEOUT	0x100	/* no answer within 30 s */
#define PAIR_ERR_HCI		0x200	/* + the HCI status of a command or of the encryption */

struct pairing {
	int state;
	int method;		/* PM_*: how the keys were checked */
	int sc;			/* LE Secure Connections (else legacy pairing) */
	uint32_t number;	/* PAIR_PASSKEY_SHOW, PAIR_COMPARE: the six digits */
	int reason;		/* PAIR_FAILED: the SMP reason (1..15) or PAIR_ERR_* */
	int by_us;		/* we ended it (the reason went out in Pairing Failed) */
	int bonded;		/* PAIR_DONE: its keys are kept */
	int key_size;
};
extern struct pairing pair;

#define BLE_BONDS	16

struct bond {
	uint8_t addr[6], raw_type;	/* the address it was paired at */
	uint8_t ltk[16], rand[8];	/* as on air */
	uint16_t ediv;
	uint8_t irk[16], has_irk;	/* its Identity Resolving Key: its RPAs resolve */
	uint8_t id_addr[6], id_type, has_id;
	uint8_t sc, authenticated, key_size;
	long long at_us;
};
extern struct bond ble_bonds[BLE_BONDS];
extern int ble_n_bonds;
extern void (*ble_bonds_changed)(void);	/* the app keeps them (rec.c) */

/* the connected device: encrypt with its bond, else pair (Just Works, passkey or
 * numeric comparison, as the two sides' I/O allows); 0 started, -1 not now */
int ble_pair(void);
void ble_pair_passkey(long passkey);	/* PAIR_PASSKEY_IN: the six digits; -1 gives up */
void ble_pair_compare(int same);	/* PAIR_COMPARE: the device shows the same number, or not */
void ble_pair_cancel(void);
int ble_bond_of(const uint8_t *addr, int raw_type);	/* by address, identity address or IRK; -1 none */
void ble_bond_forget(int i);
const char *ble_pair_error(int reason);
const char *ble_pair_method(int method);	/* "Just Works", "passkey", "numeric comparison" */
