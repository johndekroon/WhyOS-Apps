/* SPDX-License-Identifier: MIT */
/*
 * zframe.c — see zframe.h. Formats from IEEE 802.15.4-2006 section 7.2 and
 * the Zigbee specification (R22) sections 2.2.5 (APS), 3.3 (NWK) and 4.5
 * (security).
 */
#include <string.h>

#include "zframe.h"
#include "zcrypt.h"

#define SEC_LEVEL	5	/* ENC-MIC-32, what Zigbee uses */

/* ---- MAC --------------------------------------------------------------------- */

int mac_parse(const uint8_t *f, int len, struct mac_frame *m)
{
	uint16_t fc;
	int pos = 3;

	memset(m, 0, sizeof(*m));
	if (len < 3)
		return -1;
	fc = get16(f);
	m->type = fc & 7;
	m->security = fc & (1 << 3);
	m->pending = fc & (1 << 4);
	m->ack_req = fc & (1 << 5);
	m->panid_comp = fc & (1 << 6);
	m->dst_mode = (fc >> 10) & 3;
	m->version = (fc >> 12) & 3;
	m->src_mode = (fc >> 14) & 3;
	m->seq = f[2];
	if (m->dst_mode == 1 || m->src_mode == 1)
		return -1;
	if (m->dst_mode) {
		if (pos + 2 > len)
			return -1;
		m->dst_pan = get16(f + pos);
		pos += 2;
		if (m->dst_mode == ADDR_SHORT) {
			if (pos + 2 > len)
				return -1;
			m->dst_short = get16(f + pos);
			pos += 2;
		} else {
			if (pos + 8 > len)
				return -1;
			memcpy(m->dst_ext, f + pos, 8);
			pos += 8;
		}
	}
	if (m->src_mode) {
		if (!m->panid_comp || !m->dst_mode) {
			if (pos + 2 > len)
				return -1;
			m->src_pan = get16(f + pos);
			pos += 2;
		} else {
			m->src_pan = m->dst_pan;
		}
		if (m->src_mode == ADDR_SHORT) {
			if (pos + 2 > len)
				return -1;
			m->src_short = get16(f + pos);
			pos += 2;
		} else {
			if (pos + 8 > len)
				return -1;
			memcpy(m->src_ext, f + pos, 8);
			pos += 8;
		}
	}
	if (m->security)
		return -1;	/* Zigbee does not use MAC security */
	m->hdr_len = pos;
	m->payload = f + pos;
	m->payload_len = len - pos;
	return 0;
}

int mac_build(uint8_t *out, const struct mac_frame *m, const uint8_t *payload, int plen)
{
	uint16_t fc = m->type | m->pending << 4 | m->ack_req << 5 | m->panid_comp << 6 |
		      m->dst_mode << 10 | m->version << 12 | m->src_mode << 14;
	int pos = 3;

	put16(out, fc);
	out[2] = m->seq;
	if (m->dst_mode) {
		put16(out + pos, m->dst_pan);
		pos += 2;
		if (m->dst_mode == ADDR_SHORT) {
			put16(out + pos, m->dst_short);
			pos += 2;
		} else {
			memcpy(out + pos, m->dst_ext, 8);
			pos += 8;
		}
	}
	if (m->src_mode) {
		if (!m->panid_comp || !m->dst_mode) {
			put16(out + pos, m->src_pan);
			pos += 2;
		}
		if (m->src_mode == ADDR_SHORT) {
			put16(out + pos, m->src_short);
			pos += 2;
		} else {
			memcpy(out + pos, m->src_ext, 8);
			pos += 8;
		}
	}
	if (pos + plen > ZB_FRAME_MAX)
		return -1;
	memcpy(out + pos, payload, plen);
	return pos + plen;
}

/* ---- the auxiliary security header ------------------------------------------- */

/* Parses it at f; returns its length or -1. */
static int aux_parse(const uint8_t *f, int len, uint8_t *control, uint32_t *counter,
		     bool *has_src, uint8_t src[8], uint8_t *key_seq)
{
	int pos = 5;

	if (len < 5)
		return -1;
	*control = f[0];
	*counter = get32(f + 1);
	*has_src = f[0] & 0x20;
	if (*has_src) {
		if (len < pos + 8)
			return -1;
		memcpy(src, f + pos, 8);
		pos += 8;
	}
	if (((f[0] >> 3) & 3) == KEY_NETWORK) {
		if (len < pos + 1)
			return -1;
		*key_seq = f[pos++];
	}
	return pos;
}

/* Decrypts f[start + aux .. len - 4] in place: a is f[0 .. start + aux]. The
 * level in the security control byte is set to 5, as the receiver must. */
static int sec_decrypt(uint8_t *f, int len, int sec_off, int aux_len, const uint8_t key[16],
		       const uint8_t src[8], uint32_t counter)
{
	uint8_t nonce[ZB_NONCE_LEN];
	int start = sec_off + aux_len;

	if (len - start < ZB_MIC_LEN)
		return -1;
	f[sec_off] = (f[sec_off] & ~7) | SEC_LEVEL;
	zb_nonce(nonce, src, counter, f[sec_off]);
	return zb_ccm_decrypt(key, nonce, f, start, f + start, len - start - ZB_MIC_LEN,
			      f + len - ZB_MIC_LEN);
}

/* Encrypts out[start .. start + plen] in place and appends the MIC; a is
 * out[0 .. start]. The level goes out as 0, as Zigbee sends it. */
static void sec_encrypt(uint8_t *out, int sec_off, int start, int plen, const uint8_t key[16],
			const uint8_t src[8], uint32_t counter)
{
	uint8_t nonce[ZB_NONCE_LEN];

	out[sec_off] = (out[sec_off] & ~7) | SEC_LEVEL;
	zb_nonce(nonce, src, counter, out[sec_off]);
	zb_ccm_encrypt(key, nonce, out, start, out + start, plen, out + start + plen);
	out[sec_off] &= ~7;
}

/* ---- NWK --------------------------------------------------------------------- */

int nwk_parse(uint8_t *f, int len, struct nwk_frame *n)
{
	uint16_t fc;
	int pos = 8;

	memset(n, 0, sizeof(*n));
	if (len < 8)
		return -1;
	fc = get16(f);
	n->type = fc & 3;
	n->version = (fc >> 2) & 15;
	n->discover = (fc >> 6) & 3;
	n->multicast = fc & (1 << 8);
	n->security = fc & (1 << 9);
	n->source_route = fc & (1 << 10);
	n->has_dst_ext = fc & (1 << 11);
	n->has_src_ext = fc & (1 << 12);
	n->ed_initiator = fc & (1 << 13);
	n->dst = get16(f + 2);
	n->src = get16(f + 4);
	n->radius = f[6];
	n->seq = f[7];
	if (n->type > NWK_CMD)
		return -1;
	if (n->has_dst_ext) {
		if (pos + 8 > len)
			return -1;
		memcpy(n->dst_ext, f + pos, 8);
		pos += 8;
	}
	if (n->has_src_ext) {
		if (pos + 8 > len)
			return -1;
		memcpy(n->src_ext, f + pos, 8);
		pos += 8;
	}
	if (n->multicast)
		pos++;
	if (n->source_route) {
		if (pos + 2 > len)
			return -1;
		n->relay_count = f[pos];
		n->relay_index = f[pos + 1];
		pos += 2;
		if (n->relay_count > NWK_MAX_RELAYS || pos + 2 * n->relay_count > len)
			return -1;
		for (int i = 0; i < n->relay_count; i++)
			n->relays[i] = get16(f + pos + 2 * i);
		pos += 2 * n->relay_count;
	}
	if (pos > len)
		return -1;
	n->hdr_len = pos;
	if (n->security) {
		bool has_src;
		int a = aux_parse(f + pos, len - pos, &n->sec_control, &n->counter, &has_src,
				  n->sec_src, &n->key_seq);

		if (a < 0 || !has_src || len - pos - a < ZB_MIC_LEN)
			return -1;
		n->aux_len = a;
		n->payload = f + pos + a;
		n->payload_len = len - pos - a - ZB_MIC_LEN;
	} else {
		n->payload = f + pos;
		n->payload_len = len - pos;
	}
	return 0;
}

int nwk_decrypt(uint8_t *f, int len, struct nwk_frame *n, const uint8_t key[16])
{
	if (!n->security)
		return 0;
	return sec_decrypt(f, len, n->hdr_len, n->aux_len, key, n->sec_src, n->counter);
}

int nwk_build(uint8_t *out, int max, const struct nwk_frame *n, const uint8_t *payload, int plen,
	      const uint8_t key[16])
{
	uint16_t fc = n->type | n->version << 2 | n->discover << 6 | n->security << 9 |
		      n->source_route << 10 | n->has_dst_ext << 11 | n->has_src_ext << 12 |
		      n->ed_initiator << 13;
	int pos = 8, sec_off;

	put16(out, fc);
	put16(out + 2, n->dst);
	put16(out + 4, n->src);
	out[6] = n->radius;
	out[7] = n->seq;
	if (n->has_dst_ext) {
		memcpy(out + pos, n->dst_ext, 8);
		pos += 8;
	}
	if (n->has_src_ext) {
		memcpy(out + pos, n->src_ext, 8);
		pos += 8;
	}
	if (n->source_route) {
		out[pos++] = n->relay_count;
		out[pos++] = n->relay_index;
		for (int i = 0; i < n->relay_count; i++, pos += 2)
			put16(out + pos, n->relays[i]);
	}
	sec_off = pos;
	if (n->security) {
		if (pos + 14 + plen + ZB_MIC_LEN > max)
			return -1;
		out[pos++] = KEY_NETWORK << 3 | 0x20;	/* network key, extended nonce */
		put32(out + pos, n->counter);
		pos += 4;
		memcpy(out + pos, n->sec_src, 8);
		pos += 8;
		out[pos++] = n->key_seq;
	} else if (pos + plen > max) {
		return -1;
	}
	memcpy(out + pos, payload, plen);
	if (n->security) {
		sec_encrypt(out, sec_off, pos, plen, key, n->sec_src, n->counter);
		return pos + plen + ZB_MIC_LEN;
	}
	return pos + plen;
}

/* ---- APS --------------------------------------------------------------------- */

int aps_parse(uint8_t *f, int len, struct aps_frame *a)
{
	int pos = 1;

	memset(a, 0, sizeof(*a));
	if (len < 2)
		return -1;
	a->type = f[0] & 3;
	a->delivery = (f[0] >> 2) & 3;
	a->ack_format = f[0] & 0x10;
	a->security = f[0] & 0x20;
	a->ack_req = f[0] & 0x40;
	a->ext_hdr = f[0] & 0x80;
	if (a->type == APS_DATA || (a->type == APS_ACK && !a->ack_format)) {
		if (a->delivery != APS_GROUP) {
			if (pos + 1 > len)
				return -1;
			a->dst_ep = f[pos++];
		} else {
			if (pos + 2 > len)
				return -1;
			a->group = get16(f + pos);
			pos += 2;
		}
		if (pos + 5 > len)
			return -1;
		a->cluster = get16(f + pos);
		a->profile = get16(f + pos + 2);
		a->src_ep = f[pos + 4];
		pos += 5;
	}
	if (pos + 1 > len)
		return -1;
	a->counter = f[pos++];
	if (a->ext_hdr) {
		/* extended header: fragmentation; not supported */
		return -1;
	}
	a->hdr_len = pos;
	if (a->security) {
		uint8_t ks;
		int x = aux_parse(f + pos, len - pos, &a->sec_control, &a->sec_counter, &a->sec_has_src,
				  a->sec_src, &ks);

		if (x < 0 || len - pos - x < ZB_MIC_LEN)
			return -1;
		a->key_id = (a->sec_control >> 3) & 3;
		a->aux_len = x;
		a->payload = f + pos + x;
		a->payload_len = len - pos - x - ZB_MIC_LEN;
	} else {
		a->payload = f + pos;
		a->payload_len = len - pos;
	}
	return 0;
}

static void aps_key(uint8_t key_id, const uint8_t link[16], uint8_t out[16])
{
	if (key_id == KEY_TRANSPORT)
		zb_key_transport_key(link, out);
	else if (key_id == KEY_LOAD)
		zb_key_load_key(link, out);
	else
		memcpy(out, link, 16);
}

int aps_decrypt(uint8_t *f, int len, struct aps_frame *a, const uint8_t key[16], const uint8_t sender_ext[8])
{
	uint8_t k[16];

	if (!a->security)
		return 0;
	aps_key(a->key_id, key, k);
	return sec_decrypt(f, len, a->hdr_len, a->aux_len, k, a->sec_has_src ? a->sec_src : sender_ext,
			   a->sec_counter);
}

int aps_build(uint8_t *out, int max, const struct aps_frame *a, const uint8_t *payload, int plen,
	      const uint8_t key[16])
{
	int pos = 1, sec_off;
	uint8_t k[16];

	out[0] = a->type | a->delivery << 2 | a->ack_format << 4 | a->security << 5 | a->ack_req << 6;
	if (a->type == APS_DATA || (a->type == APS_ACK && !a->ack_format)) {
		if (a->delivery != APS_GROUP) {
			out[pos++] = a->dst_ep;
		} else {
			put16(out + pos, a->group);
			pos += 2;
		}
		put16(out + pos, a->cluster);
		put16(out + pos + 2, a->profile);
		out[pos + 4] = a->src_ep;
		pos += 5;
	}
	out[pos++] = a->counter;
	sec_off = pos;
	if (a->security) {
		if (pos + 13 + plen + ZB_MIC_LEN > max)
			return -1;
		out[pos++] = a->key_id << 3 | 0x20;
		put32(out + pos, a->sec_counter);
		pos += 4;
		memcpy(out + pos, a->sec_src, 8);
		pos += 8;
	} else if (pos + plen > max) {
		return -1;
	}
	memcpy(out + pos, payload, plen);
	if (a->security) {
		aps_key(a->key_id, key, k);
		sec_encrypt(out, sec_off, pos, plen, k, a->sec_src, a->sec_counter);
		return pos + plen + ZB_MIC_LEN;
	}
	return pos + plen;
}
