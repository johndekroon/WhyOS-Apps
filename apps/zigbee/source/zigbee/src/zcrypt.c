/* SPDX-License-Identifier: MIT */
/*
 * zcrypt.c — AES-128 (encryption only, which is all CCM* and MMO use),
 * CCM* with a 4-byte MIC, the MMO hash and HMAC-MMO. Written from FIPS 197,
 * NIST SP 800-38C, RFC 3610 and annexes A and B of the Zigbee
 * specification; checked against Python's cryptography package and
 * Wireshark (test/test_crypto.py, test/test_zigbeed.py).
 */
#include <string.h>

#include "zcrypt.h"

const uint8_t zb_default_tc_link_key[16] = {
	'Z', 'i', 'g', 'B', 'e', 'e', 'A', 'l', 'l', 'i', 'a', 'n', 'c', 'e', '0', '9',
};

/* ---- AES-128 ----------------------------------------------------------------- */

static const uint8_t sbox[256] = {
	0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
	0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
	0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
	0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
	0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
	0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
	0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
	0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
	0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
	0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
	0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
	0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
	0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
	0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
	0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
	0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
};

static uint8_t xtime(uint8_t x)
{
	return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0));
}

void aes128_encrypt(const uint8_t key[16], const uint8_t in[16], uint8_t out[16])
{
	uint8_t rk[16], s[16], t[16], rcon = 1;

	memcpy(rk, key, 16);
	for (int i = 0; i < 16; i++)
		s[i] = in[i] ^ rk[i];
	for (int round = 1; round <= 10; round++) {
		/* next round key */
		uint8_t k0 = sbox[rk[13]] ^ rcon, k1 = sbox[rk[14]], k2 = sbox[rk[15]], k3 = sbox[rk[12]];

		rk[0] ^= k0; rk[1] ^= k1; rk[2] ^= k2; rk[3] ^= k3;
		for (int i = 4; i < 16; i++)
			rk[i] ^= rk[i - 4];
		rcon = xtime(rcon);

		/* SubBytes and ShiftRows: the state is column-major, s[r + 4c] */
		for (int c = 0; c < 4; c++)
			for (int r = 0; r < 4; r++)
				t[r + 4 * c] = sbox[s[r + 4 * ((c + r) % 4)]];
		/* MixColumns, but not in the last round */
		if (round < 10) {
			for (int c = 0; c < 4; c++) {
				uint8_t *col = t + 4 * c, a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
				uint8_t all = a0 ^ a1 ^ a2 ^ a3;

				col[0] ^= all ^ xtime(a0 ^ a1);
				col[1] ^= all ^ xtime(a1 ^ a2);
				col[2] ^= all ^ xtime(a2 ^ a3);
				col[3] ^= all ^ xtime(a3 ^ a0);
			}
		}
		for (int i = 0; i < 16; i++)
			s[i] = t[i] ^ rk[i];
	}
	memcpy(out, s, 16);
}

/* ---- CCM* -------------------------------------------------------------------- */

void zb_nonce(uint8_t nonce[ZB_NONCE_LEN], const uint8_t src_ext[8], uint32_t counter, uint8_t control)
{
	memcpy(nonce, src_ext, 8);
	nonce[8] = counter;
	nonce[9] = counter >> 8;
	nonce[10] = counter >> 16;
	nonce[11] = counter >> 24;
	nonce[12] = control;
}

static void xor_block(uint8_t *x, const uint8_t *b, size_t n)
{
	for (size_t i = 0; i < n; i++)
		x[i] ^= b[i];
}

/* CBC-MAC over B0, the length-prefixed a and m (RFC 3610 2.2), L = 2. */
static void ccm_mac(const uint8_t key[16], const uint8_t nonce[13], const uint8_t *a, size_t alen,
		    const uint8_t *m, size_t mlen, uint8_t tag[16])
{
	uint8_t x[16], blk[16];
	size_t i, n;

	x[0] = (alen ? 0x40 : 0) | (((ZB_MIC_LEN - 2) / 2) << 3) | (2 - 1);
	memcpy(x + 1, nonce, 13);
	x[14] = mlen >> 8;
	x[15] = mlen;
	aes128_encrypt(key, x, x);

	if (alen) {
		memset(blk, 0, 16);
		blk[0] = alen >> 8;
		blk[1] = alen;
		n = alen < 14 ? alen : 14;
		memcpy(blk + 2, a, n);
		xor_block(x, blk, 16);
		aes128_encrypt(key, x, x);
		for (i = n; i < alen; i += 16) {
			memset(blk, 0, 16);
			memcpy(blk, a + i, alen - i < 16 ? alen - i : 16);
			xor_block(x, blk, 16);
			aes128_encrypt(key, x, x);
		}
	}
	for (i = 0; i < mlen; i += 16) {
		memset(blk, 0, 16);
		memcpy(blk, m + i, mlen - i < 16 ? mlen - i : 16);
		xor_block(x, blk, 16);
		aes128_encrypt(key, x, x);
	}
	memcpy(tag, x, 16);
}

/* Counter mode: block i of the key stream is E(flags || nonce || i). */
static void ccm_ctr(const uint8_t key[16], const uint8_t nonce[13], uint16_t i, uint8_t s[16])
{
	uint8_t a[16];

	a[0] = 2 - 1;
	memcpy(a + 1, nonce, 13);
	a[14] = i >> 8;
	a[15] = i;
	aes128_encrypt(key, a, s);
}

static void ccm_crypt(const uint8_t key[16], const uint8_t nonce[13], uint8_t *m, size_t mlen)
{
	uint8_t s[16];

	for (size_t i = 0; i < mlen; i += 16) {
		ccm_ctr(key, nonce, (uint16_t)(i / 16 + 1), s);
		xor_block(m + i, s, mlen - i < 16 ? mlen - i : 16);
	}
}

void zb_ccm_encrypt(const uint8_t key[16], const uint8_t nonce[ZB_NONCE_LEN],
		    const uint8_t *a, size_t alen, uint8_t *m, size_t mlen, uint8_t mic[ZB_MIC_LEN])
{
	uint8_t tag[16], s0[16];

	ccm_mac(key, nonce, a, alen, m, mlen, tag);
	ccm_ctr(key, nonce, 0, s0);
	for (int i = 0; i < ZB_MIC_LEN; i++)
		mic[i] = tag[i] ^ s0[i];
	ccm_crypt(key, nonce, m, mlen);
}

int zb_ccm_decrypt(const uint8_t key[16], const uint8_t nonce[ZB_NONCE_LEN],
		   const uint8_t *a, size_t alen, uint8_t *c, size_t clen, const uint8_t mic[ZB_MIC_LEN])
{
	uint8_t tag[16], s0[16], diff = 0;

	ccm_crypt(key, nonce, c, clen);
	ccm_mac(key, nonce, a, alen, c, clen, tag);
	ccm_ctr(key, nonce, 0, s0);
	for (int i = 0; i < ZB_MIC_LEN; i++)
		diff |= (uint8_t)(mic[i] ^ tag[i] ^ s0[i]);
	return diff ? -1 : 0;
}

/* ---- MMO hash and HMAC ------------------------------------------------------- */

void zb_mmo_hash(const uint8_t *data, size_t len, uint8_t out[16])
{
	uint8_t h[16] = { 0 }, blk[16], e[16];
	size_t total, i;

	/* data, a 1 bit, zeros, and the length in bits in the last two bytes */
	total = ((len + 1 + 2 + 15) / 16) * 16;
	for (i = 0; i < total; i += 16) {
		for (size_t j = 0; j < 16; j++) {
			size_t k = i + j;

			if (k < len)
				blk[j] = data[k];
			else if (k == len)
				blk[j] = 0x80;
			else if (k == total - 2)
				blk[j] = (uint8_t)((len * 8) >> 8);
			else if (k == total - 1)
				blk[j] = (uint8_t)(len * 8);
			else
				blk[j] = 0;
		}
		aes128_encrypt(h, blk, e);
		for (int j = 0; j < 16; j++)
			h[j] = e[j] ^ blk[j];
	}
	memcpy(out, h, 16);
}

void zb_hmac_mmo(const uint8_t key[16], const uint8_t *data, size_t len, uint8_t out[16])
{
	uint8_t buf[16 + 64], inner[16];

	/* the callers hash one byte; longer inputs are not needed */
	if (len > 64)
		len = 64;
	for (int i = 0; i < 16; i++)
		buf[i] = key[i] ^ 0x36;
	memcpy(buf + 16, data, len);
	zb_mmo_hash(buf, 16 + len, inner);
	for (int i = 0; i < 16; i++)
		buf[i] = key[i] ^ 0x5c;
	memcpy(buf + 16, inner, 16);
	zb_mmo_hash(buf, 32, out);
}

void zb_key_transport_key(const uint8_t link_key[16], uint8_t out[16])
{
	uint8_t in = 0x00;

	zb_hmac_mmo(link_key, &in, 1, out);
}

void zb_key_load_key(const uint8_t link_key[16], uint8_t out[16])
{
	uint8_t in = 0x02;

	zb_hmac_mmo(link_key, &in, 1, out);
}

void zb_verify_key_hash(const uint8_t link_key[16], uint8_t out[16])
{
	uint8_t in = 0x03;

	zb_hmac_mmo(link_key, &in, 1, out);
}
