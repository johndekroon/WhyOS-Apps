/* SPDX-License-Identifier: MIT */
/*
 * Packets to look at (pkt.c): the live ring of what went over HCI since BLEak
 * started, and a recording's pcapng read back from the card. Both hand out
 * one H4 packet at a time by number.
 */
#pragma once

#include <stdint.h>

#define PKT_MAX		1100	/* bytes of a packet kept: an HCI event is 257 at most, an ACL frame 1028 */

struct pkt {
	long long us;		/* wall time */
	uint8_t in;		/* from the controller */
	uint16_t len;
	uint8_t h4[PKT_MAX];
};

/* the live ring: the newest PKT_LIVE packets or 256 kB of them; numbers go on counting */
#define PKT_LIVE	8192
void pkt_live_add(int in, const uint8_t *h4, int len, long long us);
void pkt_live_size(uint32_t bytes);	/* before the first packet: another size than 256 kB */
/* on: drop nothing from number from on; a new packet that finds no room is missed. Off: the oldest go */
void pkt_live_keep(int on, uint32_t from);
uint32_t pkt_live_missed(void);		/* since keeping began */
uint32_t pkt_live_first(void);		/* the oldest number still there */
uint32_t pkt_live_end(void);		/* one past the newest */
int pkt_live_get(uint32_t seq, struct pkt *p);	/* -1 gone */
void pkt_live_clear(void);

/* a recording's pcapng (link type 201, BLUETOOTH_HCI_H4_WITH_PHDR) */
#define PKT_FILE_MAX	131072
int pkt_file_open(const char *path);	/* -1 when it cannot be read */
int pkt_file_index(int budget);		/* reads on through up to budget blocks; 1 at the end */
int pkt_file_count(void);
int pkt_file_get(int i, struct pkt *p);	/* -1 when it cannot be read */
void pkt_file_close(void);
