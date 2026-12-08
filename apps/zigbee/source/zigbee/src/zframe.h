/* SPDX-License-Identifier: MIT */
/*
 * zframe.h — IEEE 802.15.4 MAC, Zigbee NWK and APS frames: parse and build,
 * with NWK and APS security (CCM*, level 5). Addresses are kept in frame
 * order (least significant byte first) as uint8_t[8], short ones as uint16_t.
 */
#ifndef ZFRAME_H
#define ZFRAME_H

#include <stdbool.h>
#include <stdint.h>

#define ZB_FRAME_MAX	125	/* MAC header and payload, without the FCS */

/* ---- MAC --------------------------------------------------------------------- */

enum { MAC_BEACON = 0, MAC_DATA = 1, MAC_ACK = 2, MAC_CMD = 3 };
enum { ADDR_NONE = 0, ADDR_SHORT = 2, ADDR_LONG = 3 };

/* MAC commands */
#define MAC_ASSOC_REQ		0x01
#define MAC_ASSOC_RSP		0x02
#define MAC_DISASSOC		0x03
#define MAC_DATA_REQ		0x04
#define MAC_ORPHAN		0x06
#define MAC_BEACON_REQ		0x07

/* association capability bits */
#define CAP_FFD			0x02
#define CAP_MAINS		0x04
#define CAP_RX_ON		0x08
#define CAP_SECURITY		0x40
#define CAP_ALLOC		0x80

struct mac_frame {
	uint8_t type;
	bool security, pending, ack_req, panid_comp;
	uint8_t dst_mode, src_mode, version;
	uint8_t seq;
	uint16_t dst_pan, src_pan;
	uint16_t dst_short, src_short;
	uint8_t dst_ext[8], src_ext[8];
	const uint8_t *payload;
	int payload_len;
	int hdr_len;
};

int mac_parse(const uint8_t *f, int len, struct mac_frame *m);
/* Builds the header from m (type, flags, modes, addresses) and appends the
 * payload; returns the length or -1. src_pan is used only without PAN ID
 * compression. */
int mac_build(uint8_t *out, const struct mac_frame *m, const uint8_t *payload, int plen);

/* ---- NWK --------------------------------------------------------------------- */

enum { NWK_DATA = 0, NWK_CMD = 1 };

/* NWK commands */
#define NWK_ROUTE_REQ		0x01
#define NWK_ROUTE_REPLY		0x02
#define NWK_STATUS		0x03
#define NWK_LEAVE		0x04
#define NWK_ROUTE_RECORD	0x05
#define NWK_REJOIN_REQ		0x06
#define NWK_REJOIN_RSP		0x07
#define NWK_LINK_STATUS		0x08
#define NWK_REPORT		0x09
#define NWK_UPDATE		0x0a
#define NWK_ED_TIMEOUT_REQ	0x0b
#define NWK_ED_TIMEOUT_RSP	0x0c
#define NWK_LINK_POWER_DELTA	0x0d

#define NWK_BCAST_ALL		0xffff
#define NWK_BCAST_RX_ON		0xfffd
#define NWK_BCAST_ROUTERS	0xfffc

#define NWK_MAX_RELAYS		16

struct nwk_frame {
	uint8_t type, version, discover;
	bool multicast, security, source_route, has_dst_ext, has_src_ext, ed_initiator;
	uint16_t dst, src;
	uint8_t radius, seq;
	uint8_t dst_ext[8], src_ext[8];
	uint8_t relay_count, relay_index;
	uint16_t relays[NWK_MAX_RELAYS];
	int hdr_len;		/* up to the auxiliary header */
	/* security */
	uint8_t sec_control;	/* as sent (level 0) */
	uint32_t counter;
	uint8_t sec_src[8];
	uint8_t key_seq;
	int aux_len;
	/* the payload: plain, or after nwk_decrypt */
	uint8_t *payload;
	int payload_len;
};

int nwk_parse(uint8_t *f, int len, struct nwk_frame *n);
/* Decrypts in place with the network key; 0 or -1 (bad MIC). */
int nwk_decrypt(uint8_t *f, int len, struct nwk_frame *n, const uint8_t key[16]);
/* Builds a NWK frame from n's header fields. With n->security, encrypts with
 * key (sec_src, counter, key_seq from n). Returns the length or -1. */
int nwk_build(uint8_t *out, int max, const struct nwk_frame *n, const uint8_t *payload, int plen,
	      const uint8_t key[16]);

/* ---- APS --------------------------------------------------------------------- */

enum { APS_DATA = 0, APS_CMD = 1, APS_ACK = 2 };
enum { APS_UNICAST = 0, APS_BROADCAST = 2, APS_GROUP = 3 };

/* APS commands */
#define APS_TRANSPORT_KEY	0x05
#define APS_UPDATE_DEVICE	0x06
#define APS_REMOVE_DEVICE	0x07
#define APS_REQUEST_KEY		0x08
#define APS_SWITCH_KEY		0x09
#define APS_TUNNEL		0x0e
#define APS_VERIFY_KEY		0x0f
#define APS_CONFIRM_KEY		0x10

/* key identifiers in the security control byte */
#define KEY_DATA		0	/* a link key */
#define KEY_NETWORK		1
#define KEY_TRANSPORT		2	/* key-transport key, from a link key */
#define KEY_LOAD		3	/* key-load key, from a link key */

/* transport key types */
#define TK_TC_LINK		0x04
#define TK_NETWORK		0x01

struct aps_frame {
	uint8_t type, delivery;
	bool ack_format, security, ack_req, ext_hdr;
	uint8_t dst_ep, src_ep;
	uint16_t group, cluster, profile;
	uint8_t counter;
	int hdr_len;
	uint8_t sec_control;
	uint32_t sec_counter;
	bool sec_has_src;
	uint8_t sec_src[8];
	uint8_t key_id;
	int aux_len;
	uint8_t *payload;
	int payload_len;
};

int aps_parse(uint8_t *f, int len, struct aps_frame *a);
/* key: the key itself for KEY_DATA, else the link key the key is derived
 * from (KEY_TRANSPORT, KEY_LOAD). sender_ext: when the frame has no source
 * address in its auxiliary header. */
int aps_decrypt(uint8_t *f, int len, struct aps_frame *a, const uint8_t key[16], const uint8_t sender_ext[8]);
/* With a->security: key_id, sec_counter, sec_src from a; key as for
 * aps_decrypt. The source address is always included. */
int aps_build(uint8_t *out, int max, const struct aps_frame *a, const uint8_t *payload, int plen,
	      const uint8_t key[16]);

/* little-endian helpers */
static inline uint16_t get16(const uint8_t *p) { return p[0] | p[1] << 8; }
static inline uint32_t get32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static inline void put16(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }
static inline void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

#endif
