/* SPDX-License-Identifier: GPL-2.0-only OR MIT */
/*
 * esp_zb_proto.h — the IEEE 802.15.4 radio protocol between the ESP32-C6
 * and Linux.
 *
 * The C6 drives its own 802.15.4 radio and carries frames to the P4 over
 * esp-hosted-ng as ESP_ZB_IF packets; the kernel hands them to userspace
 * through /dev/zb0, one message per read() or write(). The radio knows no
 * Zigbee: it sends and receives MAC frames, acks the frames addressed to it,
 * keeps frames for sleeping devices until they poll, and measures energy.
 * zigbeed, the Zigbee stack, runs on the P4. See docs/ZIGBEE.md.
 *
 * This file is the one copy. The kernel patch and c6-slave patch 0012 carry
 * a copy of it; userspace includes it from here. All fields are
 * little-endian, addresses in frame order (least significant byte first);
 * every message starts with struct zb_hdr. Frames are the MAC header and
 * payload, without the length byte and without the FCS.
 */
#ifndef ESP_ZB_PROTO_H
#define ESP_ZB_PROTO_H

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/stddef.h>
#else
#include <stddef.h>
#include <stdint.h>
#endif

/* Bumped on any incompatible change. The C6 announces it in its boot-up
 * event (ESP_BOOTUP_ZB_PROTO); the kernel only offers /dev/zb0 when it
 * matches. */
#define ZB_PROTO_VERSION	1

#define ZB_MAX_FRAME		125	/* aMaxPHYPacketSize 127, less the FCS */
#define ZB_MAX_MSG		(sizeof(struct zb_hdr) + sizeof(struct zb_tx) + ZB_MAX_FRAME)

/* Host to C6 */
#define ZB_CMD_CONFIG		0x01	/* struct zb_config; the radio stays on or off */
#define ZB_CMD_ENABLE		0x02	/* radio on, receiving; needs a CONFIG first */
#define ZB_CMD_DISABLE		0x03	/* radio off; queued and indirect frames dropped */
#define ZB_CMD_TX		0x04	/* struct zb_tx + frame; answered by TX_DONE */
#define ZB_CMD_ED_SCAN		0x05	/* struct zb_ed_scan; answered by ED_DONE */
#define ZB_CMD_STATUS		0x06	/* answered by STATUS; also the host's heartbeat */

/* C6 to host */
#define ZB_EVT_RX		0x81	/* struct zb_rx + frame */
#define ZB_EVT_TX_DONE		0x82	/* struct zb_tx_done */
#define ZB_EVT_ED_DONE		0x83	/* struct zb_ed_done */
#define ZB_EVT_STATUS		0x84	/* struct zb_status */
#define ZB_EVT_ERROR		0x85	/* struct zb_error */
#define ZB_EVT_RESET		0x86	/* from the kernel, not the C6: the C6 restarted, the radio is off */

/* The C6 switches the radio off when an enabled radio hears nothing from the
 * host for this long, so a crashed daemon cannot leave it on. */
#define ZB_HEARTBEAT_MS		30000

/* How long the C6 keeps an indirect frame for a device that does not poll:
 * macTransactionPersistenceTime, 0x01f4 units of aBaseSuperframeDuration
 * (960 symbols of 16 us). */
#define ZB_INDIRECT_MS		7680

#define ZB_TX_QUEUE		8	/* direct frames waiting their turn */
#define ZB_INDIRECT_SLOTS	8	/* frames waiting for a poll */

struct zb_hdr {
	uint8_t type;
	uint8_t seq;		/* chosen by the host; answers and TX_DONE echo it */
	uint8_t reserved[2];
} __attribute__((packed));

#define ZB_CFG_COORD		(1 << 0)	/* accept frames without a destination (to the coordinator) */
#define ZB_CFG_PROMISC		(1 << 1)	/* no address filter: every frame on the channel, and no acks */
#define ZB_CFG_ALL		0x03

#define ZB_CHANNEL_MIN		11
#define ZB_CHANNEL_MAX		26
#define ZB_POWER_MIN		-24	/* dBm, the C6's range */
#define ZB_POWER_MAX		20

struct zb_config {
	uint8_t channel;	/* 11..26 */
	int8_t tx_power_dbm;	/* ZB_POWER_MIN..ZB_POWER_MAX */
	uint16_t pan_id;
	uint16_t short_addr;	/* 0x0000 for a coordinator; 0xfffe: none */
	uint8_t flags;		/* ZB_CFG_* */
	uint8_t reserved;
	uint8_t ext_addr[8];	/* this radio's long address; zero: the C6's own (STATUS has it) */
} __attribute__((packed));

#define ZB_TX_CCA		(1 << 0)	/* CSMA-CA before sending */
#define ZB_TX_INDIRECT		(1 << 1)	/* keep it until dst polls (MAC Data Request) */
#define ZB_TX_ALL		0x03

#define ZB_ADDR_SHORT		2	/* IEEE 802.15.4 addressing modes */
#define ZB_ADDR_LONG		3

struct zb_tx {
	uint8_t flags;		/* ZB_TX_* */
	uint8_t dst_mode;	/* with ZB_TX_INDIRECT: ZB_ADDR_SHORT or ZB_ADDR_LONG */
	uint8_t reserved[2];
	uint8_t dst[8];		/* with ZB_TX_INDIRECT; a short address in dst[0..1] */
	/* frame follows: 3..ZB_MAX_FRAME bytes */
} __attribute__((packed));

#define ZB_RX_ACK_PENDING	(1 << 0)	/* the C6 acked it with frame pending set */

struct zb_rx {
	int8_t rssi_dbm;
	uint8_t lqi;
	uint8_t channel;
	uint8_t flags;		/* ZB_RX_* */
	uint32_t timestamp_us;	/* C6 clock at the SFD; for spacing, not wall time */
	/* frame follows */
} __attribute__((packed));

#define ZB_TX_OK		0	/* sent; acked if the frame asked for an ack */
#define ZB_TX_NO_ACK		1
#define ZB_TX_CCA_BUSY		2	/* channel busy */
#define ZB_TX_ABORTED		3	/* aborted, or refused by the coexistence arbiter */
#define ZB_TX_EXPIRED		4	/* an indirect frame that was not polled for in ZB_INDIRECT_MS */
#define ZB_TX_QUEUE_FULL	5
#define ZB_TX_FAILED		6	/* anything else; detail in the C6 log */

#define ZB_TXD_ACK_PENDING	(1 << 0)	/* the ack had frame pending set */
#define ZB_TXD_INDIRECT		(1 << 1)	/* this was an indirect frame */

struct zb_tx_done {
	uint8_t status;		/* ZB_TX_* */
	uint8_t flags;		/* ZB_TXD_* */
	uint8_t reserved[2];
	uint32_t timestamp_us;
} __attribute__((packed));

struct zb_ed_scan {
	uint32_t channels;	/* bit n = channel n, 11..26 */
	uint16_t duration_ms;	/* per channel, 1..1000 */
	uint16_t reserved;
} __attribute__((packed));

#define ZB_ED_NONE		(-128)	/* channel not scanned */

struct zb_ed_done {
	uint32_t channels;	/* the ones scanned */
	int8_t dbm[16];		/* index 0 = channel 11; the highest level seen */
} __attribute__((packed));

#define ZB_STATE_OFF		0
#define ZB_STATE_ON		1
#define ZB_STATE_SCAN		2

struct zb_status {
	uint8_t proto_version;
	uint8_t state;		/* ZB_STATE_* */
	uint8_t configured;	/* a valid CONFIG has been received */
	uint8_t channel;
	uint8_t ext_addr[8];	/* the C6's own long address (efuse) */
	uint32_t rx_frames;
	uint32_t rx_dropped;	/* the host queue was full */
	uint32_t tx_frames;
	uint32_t tx_failed;
	uint8_t tx_queued;
	uint8_t indirect_queued;
	uint8_t reserved[2];
} __attribute__((packed));

#define ZB_ERR_BAD_MSG		1	/* unknown type or wrong length */
#define ZB_ERR_BAD_CONFIG	2	/* out of range: nothing was applied */
#define ZB_ERR_NOT_CONFIGURED	3	/* ENABLE, TX or ED_SCAN before a valid CONFIG */
#define ZB_ERR_OFF		4	/* TX or ED_SCAN with the radio off */
#define ZB_ERR_RADIO		5	/* the driver refused; detail = its esp_err_t */

struct zb_error {
	uint8_t cmd_type;
	uint8_t code;		/* ZB_ERR_* */
	int16_t detail;
} __attribute__((packed));

/* Shared checks, used by the C6, the kernel and the tests. */
static inline int zb_config_valid(const struct zb_config *c)
{
	return c->channel >= ZB_CHANNEL_MIN && c->channel <= ZB_CHANNEL_MAX &&
	       c->tx_power_dbm >= ZB_POWER_MIN && c->tx_power_dbm <= ZB_POWER_MAX &&
	       !(c->flags & ~ZB_CFG_ALL);
}

/* A host-to-C6 message: 0 when its type and length fit, else ZB_ERR_*. */
static inline int zb_cmd_check(const uint8_t *buf, size_t len)
{
	const struct zb_hdr *h = (const struct zb_hdr *)buf;
	size_t body;

	if (len < sizeof(*h) || len > ZB_MAX_MSG)
		return ZB_ERR_BAD_MSG;
	body = len - sizeof(*h);
	switch (h->type) {
	case ZB_CMD_CONFIG:
		if (body != sizeof(struct zb_config))
			return ZB_ERR_BAD_MSG;
		return zb_config_valid((const struct zb_config *)(h + 1)) ? 0 : ZB_ERR_BAD_CONFIG;
	case ZB_CMD_ENABLE:
	case ZB_CMD_DISABLE:
	case ZB_CMD_STATUS:
		return body == 0 ? 0 : ZB_ERR_BAD_MSG;
	case ZB_CMD_TX: {
		const struct zb_tx *t = (const struct zb_tx *)(h + 1);

		if (body < sizeof(*t) + 3 || body > sizeof(*t) + ZB_MAX_FRAME)
			return ZB_ERR_BAD_MSG;
		if (t->flags & ~ZB_TX_ALL)
			return ZB_ERR_BAD_MSG;
		if ((t->flags & ZB_TX_INDIRECT) &&
		    t->dst_mode != ZB_ADDR_SHORT && t->dst_mode != ZB_ADDR_LONG)
			return ZB_ERR_BAD_MSG;
		return 0;
	}
	case ZB_CMD_ED_SCAN: {
		const struct zb_ed_scan *s = (const struct zb_ed_scan *)(h + 1);

		if (body != sizeof(*s))
			return ZB_ERR_BAD_MSG;
		if (!s->channels || (s->channels & ~0x07fff800u) ||
		    s->duration_ms < 1 || s->duration_ms > 1000)
			return ZB_ERR_BAD_CONFIG;
		return 0;
	}
	}
	return ZB_ERR_BAD_MSG;
}

/* A C6-to-host message: nonzero when its type and length fit. */
static inline int zb_evt_valid(const uint8_t *buf, size_t len)
{
	const struct zb_hdr *h = (const struct zb_hdr *)buf;
	size_t body;

	if (len < sizeof(*h) || len > sizeof(*h) + sizeof(struct zb_rx) + ZB_MAX_FRAME)
		return 0;
	body = len - sizeof(*h);
	switch (h->type) {
	case ZB_EVT_RX:
		return body >= sizeof(struct zb_rx) + 3;
	case ZB_EVT_TX_DONE:
		return body == sizeof(struct zb_tx_done);
	case ZB_EVT_ED_DONE:
		return body == sizeof(struct zb_ed_done);
	case ZB_EVT_STATUS:
		return body == sizeof(struct zb_status);
	case ZB_EVT_ERROR:
		return body == sizeof(struct zb_error);
	}
	return 0;
}

#endif
