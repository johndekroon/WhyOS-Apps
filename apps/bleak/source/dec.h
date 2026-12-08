/* SPDX-License-Identifier: MIT */
/*
 * One HCI packet (H4: its type byte first) decoded, as a packet viewer shows
 * it (dec.c): a line that says what it is, and its fields layer by layer,
 * each with the bytes it came from, so that a field can be marked in the hex.
 */
#pragma once

#include <stdint.h>

/* layers, for the colour and the filter */
enum { DL_ADV, DL_CMD, DL_EVT, DL_ACL, DL_L2CAP, DL_ATT, DL_SMP, DL_N };

#define DEC_FIELDS	72

struct dfield {
	uint8_t depth;		/* 0 the HCI packet, 1 inside it, 2 deeper */
	uint16_t off, len;	/* its bytes in the packet */
	char label[28];
	char value[84];
};

struct dec {
	int layer;		/* DL_* */
	int bad;		/* a status that is an error, an ATT Error Response, Pairing Failed */
	const char *tag;	/* "ADV", "CMD", "EVT", "ACL", "L2CAP", "ATT", "SMP" */
	char summary[120];
	uint8_t addr[6];	/* the device it is about, when the packet says (adverts, connecting) */
	int has_addr, addr_type;
	int handle;		/* the connection it belongs to, -1 none */
	int conn_done;		/* an LE Connection Complete: handle and addr go together from now on */
	int n;
	struct dfield f[DEC_FIELDS];
};

void dec_packet(const uint8_t *h4, int len, struct dec *d);
/* the name of an attribute handle on a connection, when the app knows it (its GATT table) */
extern const char *(*dec_handle_name)(int conn, int handle);
const char *dec_layer_name(int layer);		/* "Adverts", "HCI commands", ... */
