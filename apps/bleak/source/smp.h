/* SPDX-License-Identifier: MIT */
/*
 * Between hci.c and smp.c (the Security Manager): what each gives the other.
 * The app sees neither; it uses ble.h.
 */
#pragma once

#include <stdint.h>

typedef void (*done_fn)(int status, const uint8_t *ret, int n);

/* hci.c, for smp.c */
void hci_cmd(uint16_t op, const uint8_t *p, int len, done_fn done);
void hci_l2cap(uint16_t cid, const uint8_t *pdu, int n);
void hci_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
uint32_t hci_now(void);
void hci_go_on(void);		/* the connection's MTU exchange and discovery, after the encryption at its start */

/* smp.c, for hci.c */
void smp_in(const uint8_t *p, int n);			/* an SMP PDU */
void smp_meta(const uint8_t *p, int n);			/* LE meta 0x08 (P-256 key), 0x09 (DHKey) */
void smp_encrypted(int status, int on);			/* Encryption Change, Key Refresh */
int smp_connected(void);				/* 1: encryption with a bond started, discovery waits */
void smp_gone(void);					/* the connection ended */
void smp_poll(void);					/* the timeout */
