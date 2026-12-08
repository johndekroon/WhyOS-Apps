/* SPDX-License-Identifier: MIT */
/*
 * EnOcean's Bluetooth LE telegrams (enocean.c): manufacturer data 0x03DA
 * from the PTM 215B and PTM 216B pushbuttons and the STM 550B sensors
 * (EnOcean's user manuals). A telegram carries a sequence counter and a
 * 32-bit signature, AES-128 CCM over the telegram with the device's own key;
 * the device sends that key in a commissioning telegram when it is put in
 * learn mode, or it is printed on the device's label. BLEak keeps the keys
 * it learns and checks every telegram it has a key for.
 */
#pragma once

#include <stdint.h>

/* what a telegram is */
enum {
	ENO_NONE,		/* not EnOcean's, or too short */
	ENO_OTHER,		/* EnOcean's, a layout BLEak does not know */
	ENO_SWITCH,		/* a pushbutton's data telegram */
	ENO_SWITCH_LEARN,	/* a pushbutton's commissioning telegram: its key */
	ENO_SENSOR,		/* a sensor's data telegram */
	ENO_SENSOR_LEARN,	/* a sensor's commissioning telegram: its key */
};

#define ENO_FIELDS	12

struct eno {
	int kind;
	uint32_t seq;
	const uint8_t *auth;	/* the signed bytes: from the AD structure's length byte up to the signature */
	int auth_len;
	const uint8_t *sig;	/* the 4-byte signature (data telegrams) */
	const uint8_t *data;	/* a switch: its status and optional data; a sensor: its fields */
	int data_len;
	const uint8_t *key;	/* commissioning: the key, and the address least significant byte first */
	const uint8_t *addr;
	int n;			/* a sensor's fields: type, and where its value is in data */
	struct { uint8_t type, off, len; } f[ENO_FIELDS];
};

/* Manufacturer data (v after the AD type, its company id first; v[-2] must be the AD structure's
 * length byte) from the device at addr (as in the report, least significant byte first; 0 when not
 * known: the layout decides). The kind. */
int eno_parse(const uint8_t *addr, const uint8_t *v, int n, struct eno *e);

/* the device kind its address says: "PTM 215B/216B pushbutton", "STM 550B sensor"; 0 none */
const char *eno_device(const uint8_t *addr);
/* A switch status in words ("B1 pressed", "A0 + B0 released") */
const char *eno_switch(int status, char *buf, int size);
/* A sensor field's name, its value in words; 0 an unknown type */
const char *eno_field_name(int type);
void eno_field_value(int type, const uint8_t *v, int n, char *buf, int size);
/* the telegram in a line: "B1 pressed · #361", "23.70 °C · 43.5 % · 397 lx", "commissioning: its key" */
void eno_describe(const struct eno *e, const uint8_t *plain, char *buf, int size);

/* Checks e's signature with key (addr least significant byte first). 1 valid, 0 not. plain gets the
 * switch status and optional data: decrypted when the PTM 216B encrypts them (*encrypted 1). */
int eno_check(const uint8_t key[16], const uint8_t *addr, const struct eno *e, uint8_t *plain, int *encrypted);

/* AES-128 CCM (RFC 3610) with a 2-byte length: msg (mlen bytes, may be 0) encrypted in place when
 * enc, else decrypted; tag gets the m-byte tag of the plain text (EnOcean: 4). */
void eno_ccm(const uint8_t key[16], const uint8_t nonce[13], const uint8_t *aad, int alen, uint8_t *msg, int mlen,
	     int enc, uint8_t *tag, int m);

/* ---- the keys BLEak has, by address --------------------------------------------- */

#define ENO_KEYS	32

struct eno_key {
	uint8_t addr[6];	/* least significant byte first, as in the report */
	uint8_t key[16];
	uint32_t seq;		/* the highest counter with a valid signature */
	long long at_us;	/* when it was learned or typed, wall time */
	uint8_t learned;	/* 1 from a commissioning telegram, 0 typed */
};
extern struct eno_key eno_keys[ENO_KEYS];
extern int eno_n_keys;
extern int eno_keys_dirty;	/* changed since the last save */

int eno_key_of(const uint8_t *addr);	/* its index, -1 none */
/* key for addr (the oldest goes when the table is full); 1 when it is new or another */
int eno_key_set(const uint8_t *addr, const uint8_t key[16], int learned, long long at_us);
void eno_key_forget(int i);
/* "3DDA…ABB" or a label's code "30SE215000019B8+Z3DDA…ABB+30PS…": the key, and the address when the
 * code has one (*has_addr). 0 when it is neither. */
int eno_parse_key(const char *s, uint8_t key[16], uint8_t addr[6], int *has_addr);
int eno_keys_load(const char *path);
int eno_keys_save(const char *path);

/* ---- the telegrams heard ------------------------------------------------------- */

/* what the signature says */
enum { ENO_NOKEY, ENO_VALID, ENO_BAD, ENO_REPLAY };

#define ENO_LOG		64
#define ENO_DATA	24

struct eno_seen {
	uint8_t addr[6];
	uint32_t ms;		/* when, app time */
	uint32_t seq;
	uint8_t kind, auth, encrypted;
	uint8_t len, data[ENO_DATA];	/* a switch: status and optional data, decrypted; a sensor: its fields */
	uint8_t repeats;	/* the same telegram heard again (each is sent several times) */
};
extern struct eno_seen eno_log[ENO_LOG];
extern int eno_n_log;	/* all ever: the ring holds the last ENO_LOG */

enum { ENO_TOOK = 1, ENO_LEARNED = 2 };

/* An advert's data from addr: a telegram heard (once per sequence counter) goes in the log, checked
 * when there is a key; a commissioning telegram's key is kept. ENO_* flags of what happened. */
int eno_take(const uint8_t *addr, const uint8_t *data, int len, uint32_t now_ms, long long wall_us);
void eno_clear_log(void);
/* a telegram heard: its fields (a sensor's), and in a line as eno_describe */
void eno_seen_parse(const struct eno_seen *s, struct eno *e);
void eno_seen_describe(const struct eno_seen *s, char *buf, int size);
