/* SPDX-License-Identifier: MIT */
/*
 * zbcrypt — zcrypt.c on the command line, for test_crypto.py. Arguments and
 * results in hex:
 *   zbcrypt aes KEY BLOCK
 *   zbcrypt ccm-enc KEY NONCE A M        prints C MIC
 *   zbcrypt ccm-dec KEY NONCE A C MIC    prints M, or "fail"
 *   zbcrypt mmo DATA
 *   zbcrypt hmac KEY DATA
 *   zbcrypt keys LINKKEY                 prints key-transport, key-load, verify hash
 * An empty hex argument is "-".
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/zcrypt.h"

static size_t unhex(const char *s, uint8_t *out, size_t max)
{
	size_t n = 0;

	if (!strcmp(s, "-"))
		return 0;
	while (s[0] && s[1] && n < max) {
		unsigned v;

		if (sscanf(s, "%2x", &v) != 1)
			exit(2);
		out[n++] = v;
		s += 2;
	}
	return n;
}

static void hex(const uint8_t *b, size_t n)
{
	for (size_t i = 0; i < n; i++)
		printf("%02x", b[i]);
	if (!n)
		printf("-");
}

int main(int argc, char **argv)
{
	uint8_t key[16], blk[16], nonce[13], a[256], m[256], mic[4], out[16];
	size_t alen, mlen;

	if (argc < 3)
		return 2;
	unhex(argv[2], key, 16);
	if (!strcmp(argv[1], "aes") && argc == 4) {
		unhex(argv[3], blk, 16);
		aes128_encrypt(key, blk, out);
		hex(out, 16);
	} else if (!strcmp(argv[1], "ccm-enc") && argc == 6) {
		unhex(argv[3], nonce, 13);
		alen = unhex(argv[4], a, sizeof(a));
		mlen = unhex(argv[5], m, sizeof(m));
		zb_ccm_encrypt(key, nonce, a, alen, m, mlen, mic);
		hex(m, mlen);
		printf(" ");
		hex(mic, 4);
	} else if (!strcmp(argv[1], "ccm-dec") && argc == 7) {
		unhex(argv[3], nonce, 13);
		alen = unhex(argv[4], a, sizeof(a));
		mlen = unhex(argv[5], m, sizeof(m));
		unhex(argv[6], mic, 4);
		if (zb_ccm_decrypt(key, nonce, a, alen, m, mlen, mic))
			printf("fail");
		else
			hex(m, mlen);
	} else if (!strcmp(argv[1], "mmo")) {
		mlen = unhex(argv[2], m, sizeof(m));
		zb_mmo_hash(m, mlen, out);
		hex(out, 16);
	} else if (!strcmp(argv[1], "hmac") && argc == 4) {
		mlen = unhex(argv[3], m, 64);
		zb_hmac_mmo(key, m, mlen, out);
		hex(out, 16);
	} else if (!strcmp(argv[1], "keys")) {
		zb_key_transport_key(key, out);
		hex(out, 16);
		printf(" ");
		zb_key_load_key(key, out);
		hex(out, 16);
		printf(" ");
		zb_verify_key_hash(key, out);
		hex(out, 16);
	} else {
		return 2;
	}
	printf("\n");
	return 0;
}
