/* SPDX-License-Identifier: MIT */
/*
 * zcrypt.h — the cryptography Zigbee needs: AES-128, CCM* with a 4-byte MIC
 * (security level 5), the Matyas-Meyer-Oseas hash and its HMAC, and the key
 * derivations of the Zigbee specification (section 4.5).
 */
#ifndef ZCRYPT_H
#define ZCRYPT_H

#include <stddef.h>
#include <stdint.h>

#define ZB_KEY_LEN	16
#define ZB_MIC_LEN	4
#define ZB_NONCE_LEN	13

void aes128_encrypt(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);

/* The CCM* nonce: source long address (frame order), frame counter, the
 * security control byte with the level filled in. */
void zb_nonce(uint8_t nonce[ZB_NONCE_LEN], const uint8_t src_ext[8], uint32_t counter, uint8_t control);

/* CCM* with M = 4: encrypts m in place and writes the MIC. a is the
 * authenticated header. */
void zb_ccm_encrypt(const uint8_t key[16], const uint8_t nonce[ZB_NONCE_LEN],
		    const uint8_t *a, size_t alen, uint8_t *m, size_t mlen, uint8_t mic[ZB_MIC_LEN]);

/* Decrypts c in place; returns 0 when the MIC matches, -1 otherwise (c is then
 * garbage). */
int zb_ccm_decrypt(const uint8_t key[16], const uint8_t nonce[ZB_NONCE_LEN],
		   const uint8_t *a, size_t alen, uint8_t *c, size_t clen, const uint8_t mic[ZB_MIC_LEN]);

/* Matyas-Meyer-Oseas hash over AES-128 (Zigbee annex B.6). */
void zb_mmo_hash(const uint8_t *data, size_t len, uint8_t out[16]);

/* HMAC with the MMO hash (FIPS 198 with a 16-byte block). */
void zb_hmac_mmo(const uint8_t key[16], const uint8_t *data, size_t len, uint8_t out[16]);

/* The keys derived from a link key: key-transport (input 0x00), key-load
 * (0x02), and the verify-key hash (0x03). */
void zb_key_transport_key(const uint8_t link_key[16], uint8_t out[16]);
void zb_key_load_key(const uint8_t link_key[16], uint8_t out[16]);
void zb_verify_key_hash(const uint8_t link_key[16], uint8_t out[16]);

/* "ZigBeeAlliance09", the default global trust centre link key. */
extern const uint8_t zb_default_tc_link_key[16];

#endif
