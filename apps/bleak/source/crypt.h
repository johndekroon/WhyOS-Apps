/* SPDX-License-Identifier: MIT */
/*
 * AES-128, AES-CMAC and the Security Manager's functions (crypt.c). Every
 * value here is most significant byte first, as the specification writes it.
 */
#pragma once

#include <stdint.h>

void aes128(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);
void aes_cmac(const uint8_t key[16], const uint8_t *m, int len, uint8_t out[16]);

/* legacy pairing: the confirm value and the short-term key */
void smp_c1(const uint8_t k[16], const uint8_t r[16], const uint8_t preq[7], const uint8_t pres[7], int iat,
	    int rat, const uint8_t ia[6], const uint8_t ra[6], uint8_t out[16]);
void smp_s1(const uint8_t k[16], const uint8_t r1[16], const uint8_t r2[16], uint8_t out[16]);
/* LE Secure Connections: confirm values, MacKey and LTK, the DHKey checks, the number to compare */
void smp_f4(const uint8_t u[32], const uint8_t v[32], const uint8_t x[16], uint8_t z, uint8_t out[16]);
void smp_f5(const uint8_t w[32], const uint8_t n1[16], const uint8_t n2[16], const uint8_t a1[7],
	    const uint8_t a2[7], uint8_t mackey[16], uint8_t ltk[16]);
void smp_f6(const uint8_t w[16], const uint8_t n1[16], const uint8_t n2[16], const uint8_t r[16],
	    const uint8_t io[3], const uint8_t a1[7], const uint8_t a2[7], uint8_t out[16]);
uint32_t smp_g2(const uint8_t u[32], const uint8_t v[32], const uint8_t x[16], const uint8_t y[16]);
/* a resolvable private address's hash from its prand */
uint32_t smp_ah(const uint8_t irk[16], const uint8_t prand[3]);
