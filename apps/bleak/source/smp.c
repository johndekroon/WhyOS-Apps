/* SPDX-License-Identifier: MIT */
/*
 * BLEak's Security Manager (Core 5.4, Vol 3, Part H): pairing as the central,
 * legacy and LE Secure Connections, by Just Works, passkey entry (either side
 * types) and numeric comparison, then the keys the device hands out, kept as
 * a bond; a bonded device is encrypted at once when connected again, and its
 * IRK resolves its private addresses. BLEak's I/O is KeyboardDisplay: it shows
 * a number and takes one typed. The P-256 key pair and the DHKey come from
 * the controller (LE Read Local P-256 Public Key, LE Generate DHKey); AES from
 * crypt.c. The PDUs carry their values least significant byte first, the
 * functions of crypt.c most significant first: be() turns them round.
 */
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "ble.h"
#include "crypt.h"
#include "smp.h"

#define SMP_CID		6
#define SMP_TIMEOUT	30000
#define IO_KBDISP	0x04
#define AUTH_BOND	0x01
#define AUTH_MITM	0x04
#define AUTH_SC		0x08
#define KEY_ENC		0x01
#define KEY_ID		0x02

struct pairing pair;
struct bond ble_bonds[BLE_BONDS];
int ble_n_bonds;
void (*ble_bonds_changed)(void);

static struct {
	uint8_t preq[7], pres[7];		/* as on air */
	uint8_t tk[16];				/* legacy: MSB first */
	uint8_t mrand[16], srand[16], sconfirm[16];	/* legacy, as on air */
	uint8_t pk[64], peer_pk[64], dhkey[32];	/* as on air: X then Y */
	int have_pk, have_peer_pk, have_dhkey;
	uint8_t na[16], nb[16], cb[16];		/* LE Secure Connections, as on air */
	int have_cb, sent_na;
	int nonces_ok;				/* the confirm values checked (and the numbers compared) */
	int got_enc;				/* legacy: the device's LTK came */
	uint8_t ltk[16];			/* as on air */
	uint8_t eb[16];
	int have_eb;
	uint32_t passkey;
	int have_passkey;
	int round;				/* passkey with LE Secure Connections: 0..19 */
	int keys_wanted;			/* KEY_* still to come from the device */
	struct bond b;				/* what is being collected */
	uint32_t since;
	int encrypting;				/* LE Enable Encryption is out */
	int resuming;				/* encrypting with a bond */
	int at_start;				/* ... at the start of the connection: discovery waits */
} s;

/* pairing goes on: also while BLEak shows the passkey the device is typing */
static int running(void)
{
	return pair.state == PAIR_RUNNING || pair.state == PAIR_PASSKEY_SHOW;
}

/* ---- small things ---------------------------------------------------------------------- */

static void be(uint8_t *out, const uint8_t *in, int n)
{
	for (int i = 0; i < n; i++)
		out[i] = in[n - 1 - i];
}

static void random_bytes(uint8_t *p, int n)
{
	static int fd = -1;
	int got = 0;

	if (fd < 0)
		fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
	if (fd >= 0)
		got = (int)read(fd, p, (size_t)n);
	for (int i = got > 0 ? got : 0; i < n; i++)	/* no urandom: the clock, which is weak */
		p[i] = (uint8_t)(hci_now() * 2654435761u >> (i % 4 * 8));
}

static uint32_t random_passkey(void)
{
	uint8_t r[4];

	random_bytes(r, 4);
	return ((uint32_t)r[0] | (uint32_t)r[1] << 8 | (uint32_t)r[2] << 16 | (uint32_t)r[3] << 24) % 1000000;
}

static const char *pdu_name(int code)
{
	static const char *const n[] = {
		"?", "Pairing Request", "Pairing Response", "Pairing Confirm", "Pairing Random", "Pairing Failed",
		"Encryption Information", "Central Identification", "Identity Information",
		"Identity Address Information", "Signing Information", "Security Request", "Pairing Public Key",
		"Pairing DHKey Check", "Keypress Notification",
	};

	return code > 0 && code < (int)(sizeof(n) / sizeof(n[0])) ? n[code] : "?";
}

static void send_pdu(uint8_t code, const uint8_t *p, int n)
{
	uint8_t pdu[65];

	pdu[0] = code;
	memcpy(pdu + 1, p, (size_t)n);
	hci_log("SMP → %s", pdu_name(code));
	hci_l2cap(SMP_CID, pdu, n + 1);
}

static void changed(void)
{
	if (ble_changed)
		ble_changed();
}

static void fail(int reason, int ours)
{
	if (pair.state == PAIR_NONE || pair.state == PAIR_DONE || pair.state == PAIR_FAILED)
		return;
	if (ours && reason < 0x100) {
		uint8_t r = (uint8_t)reason;

		send_pdu(0x05, &r, 1);
	}
	pair.state = PAIR_FAILED;
	pair.reason = reason;
	pair.by_us = ours;
	hci_log("pairing failed: %s%s", ble_pair_error(reason), ours ? "" : " (the device said)");
	changed();
}

const char *ble_pair_error(int reason)
{
	static const char *const r[] = {
		"", "passkey entry failed", "no OOB data", "authentication requirements not met",
		"the confirm value did not match", "pairing not supported", "encryption key too short",
		"command not supported", "unspecified reason", "too many attempts", "invalid parameters",
		"the DHKey check failed", "the numbers did not match", "BR/EDR pairing in progress",
		"cross-transport key derivation not allowed", "key rejected",
	};
	static char b[48];

	if (reason > 0 && reason < (int)(sizeof(r) / sizeof(r[0])))
		return r[reason];
	if (reason == PAIR_ERR_TIMEOUT)
		return "no answer within 30 s";
	if (reason >= PAIR_ERR_HCI) {
		snprintf(b, sizeof(b), "HCI: %s", ble_hci_error(reason - PAIR_ERR_HCI));
		return b;
	}
	return "unknown reason";
}

const char *ble_pair_method(int method)
{
	switch (method) {
	case PM_PASSKEY_IN: case PM_PASSKEY_SHOW: return "passkey";
	case PM_COMPARE: return "numeric comparison";
	}
	return "Just Works";
}

/* our address and the device's as f5 and f6 take them: type, then the address */
static void addr7(uint8_t out[7], int ours)
{
	out[0] = ours ? 0 : (uint8_t)(gatt.raw_type & 1);
	be(out + 1, ours ? ble.own : gatt.addr, 6);
}

static void mask_key(uint8_t *k)
{
	for (int i = pair.key_size; i < 16; i++)
		k[i] = 0;
}

static void start_encrypt(const uint8_t ltk[16], uint16_t ediv, const uint8_t rand[8]);

/* ---- bonds -------------------------------------------------------------------------------- */

static int rpa_of(const struct bond *b, const uint8_t *addr)
{
	uint8_t prand[3], hash[3], irk[16];

	if (!b->has_irk || (addr[5] & 0xC0) != 0x40)
		return 0;
	be(prand, addr + 3, 3);
	be(hash, addr, 3);
	be(irk, b->irk, 16);
	return smp_ah(irk, prand) == ((uint32_t)hash[0] << 16 | (uint32_t)hash[1] << 8 | hash[2]);
}

int ble_bond_of(const uint8_t *addr, int raw_type)
{
	for (int i = 0; i < ble_n_bonds; i++) {
		const struct bond *b = &ble_bonds[i];

		if ((!memcmp(b->addr, addr, 6) && (b->raw_type & 1) == (raw_type & 1)) ||
		    (b->has_id && !memcmp(b->id_addr, addr, 6) && (b->id_type & 1) == (raw_type & 1)) ||
		    ((raw_type & 1) && rpa_of(b, addr)))
			return i;
	}
	return -1;
}

static void bonds_changed(void)
{
	for (int i = 0; i < ble_n_devs; i++)
		ble_devs[i].bond = (int8_t)ble_bond_of(ble_devs[i].addr, ble_devs[i].raw_type);
	if (ble_bonds_changed)
		ble_bonds_changed();
}

void ble_bond_forget(int i)
{
	if (i < 0 || i >= ble_n_bonds)
		return;
	ble_bonds[i] = ble_bonds[--ble_n_bonds];
	bonds_changed();
}

static void keep_bond(void)
{
	int i = ble_bond_of(gatt.addr, gatt.raw_type);

	if (i < 0) {
		if (ble_n_bonds == BLE_BONDS) {		/* full: the oldest goes */
			i = 0;
			for (int j = 1; j < ble_n_bonds; j++)
				if (ble_bonds[j].at_us < ble_bonds[i].at_us)
					i = j;
		} else {
			i = ble_n_bonds++;
		}
	}
	ble_bonds[i] = s.b;
	pair.bonded = 1;
	bonds_changed();
}

/* ---- the steps ---------------------------------------------------------------------------- */

static int theirs(int bit)
{
	return s.pres[3] & bit;
}

/* Part H 2.3.5.1: with MITM asked for by either side, by the responder's I/O; we are KeyboardDisplay */
static int choose_method(void)
{
	int io = s.pres[1];

	if (!((s.preq[3] | s.pres[3]) & AUTH_MITM) || io == 0x03)
		return PM_JUST_WORKS;
	switch (io) {
	case 0x00: return PM_PASSKEY_IN;			/* DisplayOnly: it shows, we type */
	case 0x01: return pair.sc ? PM_COMPARE : PM_PASSKEY_IN;	/* DisplayYesNo */
	case 0x02: return PM_PASSKEY_SHOW;			/* KeyboardOnly: we show, it types */
	case 0x04: return pair.sc ? PM_COMPARE : PM_PASSKEY_SHOW;	/* KeyboardDisplay */
	}
	return PM_JUST_WORKS;
}

static void legacy_confirm(void)
{
	uint8_t r[16], preq[7], pres[7], ia[6], ra[6], c[16];

	random_bytes(s.mrand, 16);
	be(r, s.mrand, 16);
	be(preq, s.preq, 7);
	be(pres, s.pres, 7);
	be(ia, ble.own, 6);
	be(ra, gatt.addr, 6);
	smp_c1(s.tk, r, preq, pres, 0, gatt.raw_type & 1, ia, ra, c);
	be(r, c, 16);
	send_pdu(0x03, r, 16);
}

static void set_tk(uint32_t passkey)
{
	memset(s.tk, 0, 16);
	s.tk[12] = (uint8_t)(passkey >> 24);
	s.tk[13] = (uint8_t)(passkey >> 16);
	s.tk[14] = (uint8_t)(passkey >> 8);
	s.tk[15] = (uint8_t)passkey;
}

/* LE Secure Connections, passkey: round i's confirm, by bit i of the passkey */
static void sc_passkey_confirm(void)
{
	uint8_t pka[32], pkb[32], n[16], c[16];

	random_bytes(s.na, 16);
	be(pka, s.pk, 32);
	be(pkb, s.peer_pk, 32);
	be(n, s.na, 16);
	smp_f4(pka, pkb, n, (uint8_t)(0x80 | (s.passkey >> s.round & 1)), c);
	be(n, c, 16);
	send_pdu(0x03, n, 16);
	s.sent_na = 0;
}

static void sc_dhkey_check(void);

/* the passkey is known (typed, or ours to show): the confirm values can start */
static void passkey_known(void)
{
	if (pair.sc) {
		if (s.have_peer_pk)
			sc_passkey_confirm();
	} else {
		set_tk(s.passkey);
		legacy_confirm();
	}
}

void ble_pair_passkey(long passkey)
{
	if (pair.state != PAIR_PASSKEY_IN)
		return;
	if (passkey < 0 || passkey > 999999) {
		fail(0x01, 1);
		return;
	}
	s.passkey = (uint32_t)passkey;
	s.have_passkey = 1;
	pair.state = PAIR_RUNNING;
	changed();
	passkey_known();
}

void ble_pair_compare(int same)
{
	if (pair.state != PAIR_COMPARE)
		return;
	if (!same) {
		fail(0x0C, 1);
		return;
	}
	pair.state = PAIR_RUNNING;
	s.nonces_ok = 1;
	changed();
	sc_dhkey_check();
}

void ble_pair_cancel(void)
{
	fail(pair.state == PAIR_COMPARE ? 0x0C : pair.state == PAIR_PASSKEY_IN || pair.state == PAIR_PASSKEY_SHOW ?
	     0x01 : 0x08, 1);
}

static void on_public_key(int st, const uint8_t *r, int n)
{
	(void)r, (void)n;
	if (st)
		fail(PAIR_ERR_HCI + st, 1);
}

static void response(const uint8_t *p, int n)
{
	if (n < 7 || pair.state != PAIR_RUNNING || s.pres[0])
		return;
	memcpy(s.pres, p, 7);
	pair.sc = (s.preq[3] & AUTH_SC) && theirs(AUTH_SC);
	pair.key_size = s.preq[4] < s.pres[4] ? s.preq[4] : s.pres[4];
	if (pair.key_size < 7) {
		fail(0x06, 1);
		return;
	}
	pair.method = choose_method();
	s.keys_wanted = s.pres[6] & s.preq[6] & (pair.sc ? KEY_ID : KEY_ENC | KEY_ID);
	hci_log("pairing: %s, %s", pair.sc ? "LE Secure Connections" : "legacy", ble_pair_method(pair.method));
	if (pair.method == PM_PASSKEY_SHOW) {
		s.passkey = random_passkey();
		s.have_passkey = 1;
		pair.number = s.passkey;
		pair.state = PAIR_PASSKEY_SHOW;
		changed();
	} else if (pair.method == PM_PASSKEY_IN) {
		pair.state = PAIR_PASSKEY_IN;
		changed();
	}
	if (pair.sc) {			/* our public key first, whatever the method */
		if (s.have_pk) {
			send_pdu(0x0C, s.pk, 64);
		} else {
			hci_cmd(0x2025, 0, 0, on_public_key);
		}
		return;
	}
	if (pair.method == PM_JUST_WORKS) {
		set_tk(0);
		legacy_confirm();
	} else if (s.have_passkey) {
		passkey_known();
	}
}

static void on_dhkey(int st, const uint8_t *r, int n)
{
	(void)r, (void)n;
	if (st)
		fail(0x0B, 1);
}

static void peer_public_key(const uint8_t *p, int n)
{
	if (n < 64 || !pair.sc || pair.state == PAIR_FAILED || pair.state == PAIR_NONE)
		return;
	memcpy(s.peer_pk, p, 64);
	s.have_peer_pk = 1;
	if (!memcmp(s.peer_pk, s.pk, 64)) {	/* our own key sent back: refused (CVE-2020-26558) */
		fail(0x0A, 1);
		return;
	}
	hci_cmd(0x2026, s.peer_pk, 64, on_dhkey);
	if ((pair.method == PM_PASSKEY_IN || pair.method == PM_PASSKEY_SHOW) && s.have_passkey)
		sc_passkey_confirm();
	/* Just Works and numeric comparison: the device sends its confirm value first */
}

static void start_encryption_with(const uint8_t *ltk_le)
{
	static const uint8_t zero[8];

	memmove(s.ltk, ltk_le, 16);
	mask_key(s.ltk);
	start_encrypt(s.ltk, 0, zero);
}

static void passkey_be(uint8_t r[16])
{
	memset(r, 0, 16);
	if (pair.method == PM_PASSKEY_IN || pair.method == PM_PASSKEY_SHOW) {
		r[12] = (uint8_t)(s.passkey >> 24);
		r[13] = (uint8_t)(s.passkey >> 16);
		r[14] = (uint8_t)(s.passkey >> 8);
		r[15] = (uint8_t)s.passkey;
	}
}

static void sc_dhkey_check(void)
{
	uint8_t dh[32], na[16], nb[16], a[7], b[7], mac[16], ltk[16], r[16], io[3], e[16];

	if (!s.have_dhkey || !s.nonces_ok || !running() || s.have_eb)
		return;
	be(dh, s.dhkey, 32);
	be(na, s.na, 16);
	be(nb, s.nb, 16);
	addr7(a, 1);
	addr7(b, 0);
	smp_f5(dh, na, nb, a, b, mac, ltk);
	passkey_be(r);		/* rb for ours, ra for the device's: the same passkey */
	io[0] = s.preq[3];
	io[1] = s.preq[2];
	io[2] = s.preq[1];
	smp_f6(mac, na, nb, r, io, a, b, e);
	{
		uint8_t out[16];

		be(out, e, 16);
		send_pdu(0x0D, out, 16);
	}
	io[0] = s.pres[3];	/* the device's check, to compare when it comes */
	io[1] = s.pres[2];
	io[2] = s.pres[1];
	smp_f6(mac, nb, na, r, io, b, a, e);
	be(s.eb, e, 16);
	be(s.ltk, ltk, 16);
	s.have_eb = 1;
}

static void sc_random(const uint8_t *p)
{
	uint8_t pka[32], pkb[32], n[16], c[16], cb[16];

	memcpy(s.nb, p, 16);
	be(pka, s.pk, 32);
	be(pkb, s.peer_pk, 32);
	be(n, s.nb, 16);
	if (pair.method == PM_PASSKEY_IN || pair.method == PM_PASSKEY_SHOW) {
		smp_f4(pkb, pka, n, (uint8_t)(0x80 | (s.passkey >> s.round & 1)), c);
		be(cb, s.cb, 16);
		if (memcmp(c, cb, 16)) {
			fail(0x04, 1);
			return;
		}
		if (++s.round < 20) {
			sc_passkey_confirm();
			return;
		}
		s.nonces_ok = 1;
		sc_dhkey_check();
		return;
	}
	smp_f4(pkb, pka, n, 0, c);
	be(cb, s.cb, 16);
	if (memcmp(c, cb, 16)) {
		fail(0x04, 1);
		return;
	}
	if (pair.method == PM_COMPARE) {
		uint8_t na[16];

		be(na, s.na, 16);
		pair.number = smp_g2(pka, pkb, na, n);
		pair.state = PAIR_COMPARE;
		changed();
		return;
	}
	s.nonces_ok = 1;
	sc_dhkey_check();
}

static void legacy_random(const uint8_t *p)
{
	uint8_t r[16], preq[7], pres[7], ia[6], ra[6], c[16], sc[16], stk[16], m[16];

	memcpy(s.srand, p, 16);
	be(r, s.srand, 16);
	be(preq, s.preq, 7);
	be(pres, s.pres, 7);
	be(ia, ble.own, 6);
	be(ra, gatt.addr, 6);
	smp_c1(s.tk, r, preq, pres, 0, gatt.raw_type & 1, ia, ra, c);
	be(sc, s.sconfirm, 16);
	if (memcmp(c, sc, 16)) {
		fail(0x04, 1);
		return;
	}
	be(m, s.mrand, 16);
	smp_s1(s.tk, r, m, stk);
	be(r, stk, 16);
	start_encryption_with(r);
}

static void confirm(const uint8_t *p)
{
	if (pair.sc) {
		memcpy(s.cb, p, 16);
		s.have_cb = 1;
		if (pair.method == PM_JUST_WORKS || pair.method == PM_COMPARE)
			random_bytes(s.na, 16);
		send_pdu(0x04, s.na, 16);
		s.sent_na = 1;
		return;
	}
	memcpy(s.sconfirm, p, 16);
	send_pdu(0x04, s.mrand, 16);
}

static void dhkey_check(const uint8_t *p)
{
	if (!s.have_eb || memcmp(p, s.eb, 16)) {
		fail(0x0B, 1);
		return;
	}
	start_encryption_with(s.ltk);
}

static void key_arrived(int which)
{
	s.keys_wanted &= ~which;
	if (pair.state == PAIR_KEYS && !s.keys_wanted) {
		if ((s.preq[3] & AUTH_BOND) && theirs(AUTH_BOND) && (pair.sc || s.got_enc))
			keep_bond();
		pair.state = PAIR_DONE;
		hci_log("paired%s", pair.bonded ? " and bonded" : "");
		changed();
	}
}

void smp_in(const uint8_t *p, int n)
{
	if (n < 1)
		return;
	s.since = hci_now();
	hci_log("SMP ← %s", pdu_name(p[0]));
	switch (p[0]) {
	case 0x02:
		response(p, n);
		break;
	case 0x03:
		if (n >= 17)
			confirm(p + 1);
		break;
	case 0x04:
		if (n < 17)
			break;
		if (pair.sc)
			sc_random(p + 1);
		else
			legacy_random(p + 1);
		break;
	case 0x05:
		if (n >= 2)
			fail(p[1], 0);
		break;
	case 0x06:			/* Encryption Information: the LTK */
		if (n >= 17) {
			memcpy(s.b.ltk, p + 1, 16);
			mask_key(s.b.ltk);
			s.got_enc = 1;
		}
		break;
	case 0x07:			/* Central Identification: EDIV and Rand */
		if (n >= 11) {
			s.b.ediv = (uint16_t)(p[1] | p[2] << 8);
			memcpy(s.b.rand, p + 3, 8);
			key_arrived(KEY_ENC);
		}
		break;
	case 0x08:			/* Identity Information: the IRK */
		if (n >= 17) {
			memcpy(s.b.irk, p + 1, 16);
			s.b.has_irk = 1;
		}
		break;
	case 0x09:			/* Identity Address Information */
		if (n >= 8) {
			s.b.id_type = p[1];
			memcpy(s.b.id_addr, p + 2, 6);
			s.b.has_id = 1;
			key_arrived(KEY_ID);
		}
		break;
	case 0x0A:			/* Signing Information: not asked for */
		break;
	case 0x0B:			/* Security Request */
		gatt.asks_pair = 1;
		if (ble_bond_of(gatt.addr, gatt.raw_type) >= 0 && !gatt.encrypted && !s.encrypting)
			ble_pair();
		else
			hci_log("the device asks to be paired");
		changed();
		break;
	case 0x0C:
		if (n >= 65)
			peer_public_key(p + 1, 64);
		break;
	case 0x0D:
		if (n >= 17)
			dhkey_check(p + 1);
		break;
	case 0x01:			/* a Pairing Request to us: we are the central */
		if (pair.state == PAIR_NONE || pair.state == PAIR_DONE || pair.state == PAIR_FAILED) {
			uint8_t r = 0x07;

			send_pdu(0x05, &r, 1);
		}
		break;
	}
}

void smp_meta(const uint8_t *p, int n)
{
	if (p[0] == 0x08 && n >= 66) {		/* LE Read Local P-256 Public Key Complete */
		if (p[1]) {
			fail(PAIR_ERR_HCI + p[1], 1);
			return;
		}
		memcpy(s.pk, p + 2, 64);
		s.have_pk = 1;
		if (pair.sc && (running() || pair.state == PAIR_PASSKEY_IN))
			send_pdu(0x0C, s.pk, 64);
	} else if (p[0] == 0x09 && n >= 34) {	/* LE Generate DHKey Complete */
		if (p[1]) {
			fail(0x0B, 1);
			return;
		}
		memcpy(s.dhkey, p + 2, 32);
		s.have_dhkey = 1;
		sc_dhkey_check();
	}
}

/* ---- encryption ---------------------------------------------------------------------------- */

static void on_encrypt(int st, const uint8_t *r, int n)
{
	(void)r, (void)n;
	if (!st)
		return;
	s.encrypting = 0;
	if (s.resuming) {
		s.resuming = 0;
		hci_log("encrypting with the bond failed: %s", ble_hci_error(st));
		if (s.at_start)
			hci_go_on();
		s.at_start = 0;
		changed();
	} else {
		fail(PAIR_ERR_HCI + st, 1);
	}
}

static void start_encrypt(const uint8_t ltk[16], uint16_t ediv, const uint8_t rand[8])
{
	uint8_t p[28];

	p[0] = (uint8_t)gatt.handle;
	p[1] = (uint8_t)(gatt.handle >> 8);
	memcpy(p + 2, rand, 8);
	p[10] = (uint8_t)ediv;
	p[11] = (uint8_t)(ediv >> 8);
	memcpy(p + 12, ltk, 16);
	s.encrypting = 1;
	hci_cmd(0x2019, p, 28, on_encrypt);
}

void smp_encrypted(int status, int on)
{
	int resumed = s.resuming, at_start = s.at_start;

	s.encrypting = 0;
	s.resuming = 0;
	s.at_start = 0;
	if (status || !on) {
		hci_log("not encrypted: %s (0x%02X)%s", ble_hci_error(status), status,
			status == 0x06 ? ": the device no longer has the keys" : "");
		if (at_start)
			hci_go_on();
		if (!resumed)
			fail(PAIR_ERR_HCI + (status ? status : 0x06), 0);
		changed();
		return;
	}
	gatt.encrypted = 1;
	if (resumed) {
		int b = ble_bond_of(gatt.addr, gatt.raw_type);

		gatt.authenticated = b >= 0 && ble_bonds[b].authenticated;
		hci_log("encrypted with the bond%s", gatt.authenticated ? " (authenticated)" : "");
		changed();
		if (at_start)
			hci_go_on();
		return;
	}
	gatt.authenticated = pair.method != PM_JUST_WORKS;
	hci_log("encrypted%s", gatt.authenticated ? " (authenticated)" : "");
	if (!running())
		return;
	memcpy(s.b.addr, gatt.addr, 6);	/* keys that came before this event stay */
	s.b.raw_type = gatt.raw_type;
	s.b.sc = (uint8_t)pair.sc;
	s.b.authenticated = (uint8_t)gatt.authenticated;
	s.b.key_size = (uint8_t)pair.key_size;
	s.b.at_us = (long long)time(0) * 1000000;
	if (pair.sc)
		memcpy(s.b.ltk, s.ltk, 16);	/* EDIV and Rand 0 */
	pair.state = PAIR_KEYS;
	key_arrived(0);
	changed();
}

/* ---- the connection ---------------------------------------------------------------------- */

int ble_pair(void)
{
	int b;

	if (ble.state != BLE_CONNECTED || !gatt.up || s.encrypting ||
	    pair.state == PAIR_RUNNING || pair.state == PAIR_PASSKEY_IN || pair.state == PAIR_PASSKEY_SHOW ||
	    pair.state == PAIR_COMPARE || pair.state == PAIR_KEYS)
		return -1;
	if (!gatt.encrypted && (b = ble_bond_of(gatt.addr, gatt.raw_type)) >= 0) {
		hci_log("encrypting with the bond");
		pair.key_size = ble_bonds[b].key_size ? ble_bonds[b].key_size : 16;
		start_encrypt(ble_bonds[b].ltk, ble_bonds[b].ediv, ble_bonds[b].rand);
		s.resuming = 1;
		return 0;
	}
	memset(&s, 0, sizeof(s));	/* a new key pair from the controller for each pairing */
	memset(&pair, 0, sizeof(pair));
	s.preq[0] = 0x01;
	s.preq[1] = IO_KBDISP;
	s.preq[2] = 0;			/* no OOB data */
	s.preq[3] = AUTH_BOND | AUTH_MITM | AUTH_SC;
	s.preq[4] = 16;
	s.preq[5] = 0;			/* we hand out no keys */
	s.preq[6] = KEY_ENC | KEY_ID;
	pair.state = PAIR_RUNNING;
	s.since = hci_now();
	hci_log("SMP → %s", pdu_name(0x01));
	hci_l2cap(SMP_CID, s.preq, 7);
	hci_log("pairing: request sent");
	changed();
	return 0;
}

int smp_connected(void)
{
	int b = ble_bond_of(gatt.addr, gatt.raw_type);

	memset(&pair, 0, sizeof(pair));
	s.encrypting = 0;
	s.resuming = 0;
	s.at_start = 0;
	if (b < 0)
		return 0;
	hci_log("bonded: encrypting first");
	pair.key_size = ble_bonds[b].key_size ? ble_bonds[b].key_size : 16;
	start_encrypt(ble_bonds[b].ltk, ble_bonds[b].ediv, ble_bonds[b].rand);
	s.resuming = 1;
	s.at_start = 1;
	return 1;
}

void smp_gone(void)
{
	if (pair.state != PAIR_NONE && pair.state != PAIR_DONE && pair.state != PAIR_FAILED) {
		pair.state = PAIR_FAILED;
		pair.reason = PAIR_ERR_HCI + 0x08;	/* connection timeout: the link went */
		pair.by_us = 0;
		changed();
	}
	s.encrypting = 0;
	s.resuming = 0;
}

void smp_poll(void)
{
	if ((running() || pair.state == PAIR_KEYS) && hci_now() - s.since > SMP_TIMEOUT)
		fail(PAIR_ERR_TIMEOUT, 0);
}
