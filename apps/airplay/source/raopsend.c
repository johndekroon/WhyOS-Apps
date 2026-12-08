// SPDX-License-Identifier: MIT
/*
 * raopsend — sound from the badge to an AirPlay speaker (AirPlay 1, RAOP).
 *
 *   raopsend -b [SECONDS]                                    list the AirPlay speakers nearby
 *   raopsend [-p PORT] [-e|-2] [-v VOLUME] [-l MS] HOST FILE  play FILE there
 *   raopsend -L [-p PORT] [-e|-2] [-v VOLUME] [-l MS] HOST    play what apps play on the loopback
 *   raopsend -c [-p PORT] [-2] [-K] [-n NAME] HOST            what the speaker needs (for sysui)
 *   raopsend -P -n NAME [-p PORT] HOST                        pair with the code it shows
 *
 * FILE is a WAV file of 16-bit stereo at 44.1 kHz, or - for that as raw
 * little-endian samples on standard input. VOLUME is AirPlay's: 0 (loudest)
 * to -30, or -144 for mute; the speaker keeps its own volume as well. -e
 * encrypts the sound as iTunes does (AES, its key sent RSA-encrypted to
 * the receiver), which some receivers want; the speaker's "et" in the -b
 * list says which it takes (0 none, 1 this). -2 speaks AirPlay 2 instead,
 * for speakers whose "ft" in the list has bit 38 or 48 (a Sonos): HAP's
 * transient pairing (an open speaker's PIN 3939, nothing to type), then
 * encrypted RTSP and the sound sealed with ChaCha20-Poly1305; a speaker that
 * refuses AirPlay 1 with 403 gets AirPlay 2 as well. A speaker that wants a
 * code it shows on its screen (an Apple TV) is paired once with -P: the
 * keys that pairing leaves are kept under NAME, and -n NAME uses them, so
 * later connections need no code. -l is how long after it is sent
 * the sound plays, 100 to 4000 ms (AirPlay 1's own is 2000; an AirPlay 1
 * receiver adds 250 ms itself, so no less there); a receiver may keep a
 * delay of its own instead.
 *
 * -L is the badge's AirPlay output: apps play on the loopback card (card 1,
 * device 0), and this reads its other end (device 1), turns it into 44.1 kHz
 * stereo and sends it on while an app plays, paced: a packet at a time,
 * which the badge's Wi-Fi takes better than bursts. A pause is sent as silence;
 * 10 s after the last app stopped the session ends, and the next app starts
 * a new one. What plays while it connects waits in memory, so the start of a
 * sound is late rather than lost. /run/airplay.state says idle, connecting, connected,
 * unreachable (then it tries again every 5 s while sound comes) or refused
 * (the speaker wants a password or pairing it cannot do: no more tries); the
 * volume can change while it plays: a number in /run/airplay.volume.
 *
 * The sound goes as ALAC frames that are not compressed (ALAC's escape),
 * 352 frames a packet. The receiver asks for the time over UDP, also while
 * the connection is set up: older ones answer RECORD only once they have it.
 * An AirPlay 2 speaker that asks nothing (timingPort 0 in its SETUP's reply,
 * a HomePod) follows a PTP clock instead: raopsend is then its PTP master on
 * UDP 319 and 320, which only one raopsend at a time can be.
 * Receivers that ask for a code or a password (a PIN on the screen, the Mac's
 * "current user" only, "pw=true") are not supported.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sound/asound.h>
#include <tinyalsa/pcm.h>

/* -e needs mbedtls: built with RAOP_CRYPTO */
#ifdef RAOP_CRYPTO
#include <mbedtls/aes.h>
#include <mbedtls/base64.h>
#include <mbedtls/bignum.h>
#include <mbedtls/chachapoly.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/dhm.h>
#include <mbedtls/entropy.h>
#include <mbedtls/hkdf.h>
#include <mbedtls/md.h>
#include <mbedtls/rsa.h>
#include <mbedtls/sha512.h>
#include "monocypher.h"
#include "monocypher-ed25519.h"
#endif

#define RATE		44100
#define FRAMES		352		/* a packet */
#define KEEPALIVE_NS	3000000000LL	/* AirPlay 1: an OPTIONS this often says the session lives */
#define LATENCY_MS	1500		/* the default for -l: Wi-Fi stalls of 1 s happen */
#define FIXED_LATENCY	11025		/* what a receiver adds to the sync's latency (flag 7) */
#define LEAD_NS		250000000LL	/* send this far ahead of the clock */
#define HISTORY		128		/* packets kept for resending: 1 s */
#define PKT_MAX		(12 + 8 + FRAMES * 4 + 1 + 16 + 8)	/* RTP, ALAC's frame, AirPlay 2's tag and nonce */
#define NTP_EPOCH	0x83aa7e80u	/* 1900 to 1970 */

#ifdef RAOP_CRYPTO
/* The AirPort Express's public key, as every RAOP receiver has its private half */
static const char airport_n[] =
	"E7D744F2A2E2788B6C1F55A08EB70544A8FA7945AA8BE6C62CE5F51CBDD4DC68"
	"42FE3D1083DD2EDEC1BFD4252DC02E6F398BDF0E6148EA84855E2E442DA6D626"
	"64F674A1F304929ADE4F6893EF2DF6E711A8C77A0D91C9D980822E50D12922AF"
	"EA40EA9F0E14C0F76938C5F3882FC0323DD9FE55155F51BB5921C201629FD733"
	"52D5E2EFAABF9BA048D7B813A2B6767F6C3CCF1EB4CE673D037B0D2EA30C5FFF"
	"EB06F8D08ADDE409571A9C689FEF10728855DD8CFB9A8BEF5C8943EF3B5FAA15"
	"DDE698BEDDF3599603EB3E6F61372BB628F6559F599A78BF500687AA7F4976C0"
	"562D412956F8989E18A6355BD81597825E0FC875343EC782117625CDBF98447B";
#endif

static volatile sig_atomic_t stop;
static const char *speaker_name;	/* -n: whose keys a pairing with a code left */
static uint32_t latency = 44100;	/* frames from sending to playing, FIXED_LATENCY included */

static void on_signal(int sig)
{
	(void)sig;
	stop = 1;
}

static int64_t now_ns(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

/* NTP format: seconds since 1900 and a 32-bit fraction; the receiver only
 * needs it to be one clock, which the timing replies tie to its own. */
static void put_ntp(unsigned char *p, int64_t ns)
{
	uint32_t s = (uint32_t)(ns / 1000000000) + NTP_EPOCH;
	uint32_t f = (uint32_t)(((uint64_t)(ns % 1000000000) << 32) / 1000000000);

	p[0] = s >> 24; p[1] = s >> 16; p[2] = s >> 8; p[3] = s;
	p[4] = f >> 24; p[5] = f >> 16; p[6] = f >> 8; p[7] = f;
}

static void put32(unsigned char *p, uint32_t v)
{
	p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v;
}

static uint16_t get16(const unsigned char *p)
{
	return p[0] << 8 | p[1];
}

/* --- ALAC, not compressed --- */

struct bits {
	unsigned char *p;
	unsigned int n;		/* bits written */
};

static void put_bits(struct bits *b, unsigned int count, uint32_t v)
{
	while (count--) {
		if (v >> count & 1)
			b->p[b->n >> 3] |= 0x80 >> (b->n & 7);
		b->n++;
	}
}

/* frames of interleaved little-endian 16-bit stereo -> one ALAC frame; its length */
static int alac_frame(unsigned char *out, const int16_t *pcm, unsigned int frames)
{
	struct bits b = { out, 0 };
	int partial = frames != FRAMES;

	memset(out, 0, 8 + frames * 4 + 1);
	put_bits(&b, 3, 1);		/* a channel pair */
	put_bits(&b, 4, 0);
	put_bits(&b, 12, 0);
	put_bits(&b, 1, partial);	/* the number of frames follows */
	put_bits(&b, 2, 0);
	put_bits(&b, 1, 1);		/* not compressed */
	if (partial)
		put_bits(&b, 32, frames);
	for (unsigned int i = 0; i < frames * 2; i++)
		put_bits(&b, 16, (uint16_t)pcm[i]);
	put_bits(&b, 3, 7);		/* the end */
	return (b.n + 7) / 8;
}

/* --- HAP's encryption of a TCP connection (AirPlay 2) --- */

/*
 * After pairing, both ends of the RTSP connection (and of the event channel)
 * frame what they send: blocks of at most 1024 bytes, each a 2-byte
 * little-endian length, the block in ChaCha20-Poly1305 with that length as
 * its additional data, and the 16-byte tag; the nonce is a 64-bit count of
 * the blocks each way. Off (on = 0), the bytes go as they are.
 */
struct hap {
	int on;
#ifdef RAOP_CRYPTO
	mbedtls_chachapoly_context w, r;
#endif
	uint64_t wn, rn;
	unsigned char raw[2 + 1024 + 16];	/* a block coming in */
	size_t nraw;
	unsigned char plain[1024];		/* its plain text, not taken yet */
	size_t nplain, taken;
};

static int write_all(int fd, const void *buf, size_t n)
{
	const unsigned char *p = buf;

	while (n) {
		ssize_t k = write(fd, p, n);

		if (k <= 0)
			return -1;
		p += k;
		n -= k;
	}
	return 0;
}

#ifdef RAOP_CRYPTO
static void hap_nonce(unsigned char nonce[12], uint64_t n)
{
	memset(nonce, 0, 12);
	for (int i = 0; i < 8; i++)
		nonce[4 + i] = n >> (8 * i);
}

/* A 32-byte key from a secret, as HKDF-SHA512 with these names */
static int hkdf32(unsigned char out[32], const unsigned char *k, size_t kn, const char *salt, const char *info)
{
	return mbedtls_hkdf(mbedtls_md_info_from_type(MBEDTLS_MD_SHA512), (const unsigned char *)salt,
			    strlen(salt), k, kn, (const unsigned char *)info, strlen(info), out, 32);
}

/* The two keys from the pairing's shared secret K (kn bytes) */
static int hap_keys(struct hap *h, const unsigned char *K, size_t kn, const char *salt, const char *winfo,
		    const char *rinfo)
{
	unsigned char kw[32], kr[32];

	if (hkdf32(kw, K, kn, salt, winfo) || hkdf32(kr, K, kn, salt, rinfo))
		return -1;
	memset(h, 0, sizeof(*h));
	mbedtls_chachapoly_init(&h->w);
	mbedtls_chachapoly_init(&h->r);
	mbedtls_chachapoly_setkey(&h->w, kw);
	mbedtls_chachapoly_setkey(&h->r, kr);
	h->on = 1;
	return 0;
}

static void hap_free(struct hap *h)
{
	if (h->on) {
		mbedtls_chachapoly_free(&h->w);
		mbedtls_chachapoly_free(&h->r);
	}
	h->on = 0;
}
#endif

static int hap_write(int fd, struct hap *h, const void *buf, size_t n)
{
#ifdef RAOP_CRYPTO
	const unsigned char *p = buf;
	unsigned char f[2 + 1024 + 16], nonce[12];

	if (!h->on)
		return write_all(fd, buf, n);
	while (n) {
		size_t k = n < 1024 ? n : 1024;

		f[0] = k;
		f[1] = k >> 8;
		hap_nonce(nonce, h->wn++);
		if (mbedtls_chachapoly_encrypt_and_tag(&h->w, k, nonce, f, 2, p, f + 2, f + 2 + k) ||
		    write_all(fd, f, 2 + k + 16))
			return -1;
		p += k;
		n -= k;
	}
	return 0;
#else
	(void)h;
	return write_all(fd, buf, n);
#endif
}

/* What there is to read: >0 bytes, 0 when only part of a block came (poll
 * again), -1 at the end or on a block that does not decrypt. */
static int hap_read(int fd, struct hap *h, void *buf, size_t n)
{
#ifdef RAOP_CRYPTO
	unsigned char nonce[12];
	size_t len, want;
	ssize_t k;

	if (!h->on) {
		k = read(fd, buf, n);
		return k > 0 ? (int)k : -1;
	}
	if (h->taken == h->nplain) {
		len = h->nraw >= 2 ? (size_t)(h->raw[0] | h->raw[1] << 8) : 0;
		if (len > 1024)
			return -1;
		want = h->nraw < 2 ? 2 : 2 + len + 16;
		k = read(fd, h->raw + h->nraw, want - h->nraw);
		if (k <= 0)
			return -1;
		h->nraw += k;
		if (h->nraw < 2 || h->nraw < 2 + (size_t)(h->raw[0] | h->raw[1] << 8) + 16)
			return 0;
		len = h->raw[0] | h->raw[1] << 8;
		hap_nonce(nonce, h->rn++);
		if (mbedtls_chachapoly_auth_decrypt(&h->r, len, nonce, h->raw, 2, h->raw + 2 + len, h->raw + 2,
						    h->plain))
			return -1;
		h->nraw = 0;
		h->nplain = len;
		h->taken = 0;
	}
	len = h->nplain - h->taken < n ? h->nplain - h->taken : n;
	memcpy(buf, h->plain + h->taken, len);
	h->taken += len;
	return (int)len;
#else
	ssize_t k = read(fd, buf, n);

	(void)h;
	return k > 0 ? (int)k : -1;
#endif
}

/* --- the receiver's clock questions --- */

/* Answer what waits on the timing port: the receiver ties its clock to ours. */
static void answer_timing(int fd)
{
	unsigned char m[128], r[32];
	struct sockaddr_in from;
	socklen_t fl = sizeof(from);

	while (recvfrom(fd, m, sizeof(m), MSG_DONTWAIT, (struct sockaddr *)&from, &fl) >= 32) {
		int64_t t = now_ns();

		fl = sizeof(from);
		if ((m[1] & 0x7f) != 0x52)
			continue;
		memset(r, 0, sizeof(r));
		r[0] = 0x80;
		r[1] = 0xd3;
		r[3] = 7;
		memcpy(r + 8, m + 24, 8);	/* their send time, back as the origin */
		put_ntp(r + 16, t);
		put_ntp(r + 24, now_ns());
		sendto(fd, r, sizeof(r), 0, (struct sockaddr *)&from, sizeof(from));
	}
}

/* --- PTP: the clock for a speaker that takes no NTP --- */

/*
 * A HomePod (HomePod OS 27) answers the first SETUP with timingPort 0: it asks
 * no clock questions, but follows a PTP master (IEEE 1588 v2 over UDP 319 and
 * 320, unicast) and sends nothing on those ports itself. raopsend is then that
 * master, on the badge's monotonic clock, and sends what a Mac sends a HomePod:
 * Announce and Signaling every 250 ms, Sync and Follow_Up (two-step) every
 * 125 ms, with the Mac's TLVs (IEEE 802.1AS's and Apple's, 00-0D-93) and our
 * clock identity. The sync on the control port is then 0xd7, with PTP's time.
 */
static const unsigned char ptp_clock[8] = { 0x8e, 0x9a, 0x1c, 0xff, 0xfe, 0x0d, 0x5b, 0x3f };

static const unsigned char ptp_announce[76] = {
	0x1b, 0x02, 0x00, 0x4c, 0x00, 0x00, 0x04, 0x08, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x8e, 0x9a, 0x1c, 0xff,
	0xfe, 0x0d, 0x5b, 0x3f, 0x80, 0x08, 0x00, 0x00, 0x05, 0xfe, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x25, 0x00, 0xfa,
	0xf8, 0x21, 0x43, 0x6a, 0xef, 0x8e, 0x9a, 0x1c, 0xff, 0xfe, 0x0d, 0x5b,
	0x3f, 0x00, 0x00, 0xa0, 0x00, 0x08, 0x00, 0x08, 0x8e, 0x9a, 0x1c, 0xff,
	0xfe, 0x0d, 0x5b, 0x3f,
};
static const unsigned char ptp_signaling[106] = {
	0x1c, 0x02, 0x00, 0x6a, 0x00, 0x00, 0x04, 0x08, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x8e, 0x9a, 0x1c, 0xff,
	0xfe, 0x0d, 0x5b, 0x3f, 0x80, 0x08, 0x00, 0x00, 0x05, 0x80, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x16,
	0x00, 0x0d, 0x93, 0x00, 0x00, 0x01, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00,
	0x27, 0x10, 0x00, 0x00, 0x27, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03,
	0x00, 0x20, 0x00, 0x0d, 0x93, 0x00, 0x00, 0x05, 0x00, 0x0f, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x27, 0x10, 0x00, 0x00, 0x27, 0x10, 0x00, 0x00,
	0x27, 0x10, 0x00, 0x00, 0x27, 0x10, 0x00, 0x00, 0x00, 0x00,
};
static const unsigned char ptp_sync[44] = {
	0x10, 0x02, 0x00, 0x2c, 0x00, 0x00, 0x06, 0x08, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x8e, 0x9a, 0x1c, 0xff,
	0xfe, 0x0d, 0x5b, 0x3f, 0x80, 0x08, 0x00, 0x00, 0x00, 0xfd, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
static const unsigned char ptp_follow_up[96] = {
	0x18, 0x02, 0x00, 0x60, 0x00, 0x00, 0x04, 0x08, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x8e, 0x9a, 0x1c, 0xff,
	0xfe, 0x0d, 0x5b, 0x3f, 0x80, 0x08, 0x00, 0x00, 0x02, 0xfd, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x1c,
	0x00, 0x80, 0xc2, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x10, 0x00, 0x0d, 0x93, 0x00,
	0x00, 0x04, 0x8e, 0x9a, 0x1c, 0xff, 0xfe, 0x0d, 0x5b, 0x3f, 0x00, 0x00,
};

static struct {
	int fd[2];			/* the event (319) and general (320) port */
	struct sockaddr_in to;		/* the speaker; no address: no PTP */
	int64_t next_announce, next_sync;
	uint16_t seq_announce, seq_signal, seq_sync;
} ptp = { { -1, -1 } };

static void ptp_stop(void)
{
	for (int i = 0; i < 2; i++) {
		if (ptp.fd[i] >= 0)
			close(ptp.fd[i]);
		ptp.fd[i] = -1;
	}
	memset(&ptp.to, 0, sizeof(ptp.to));
}

/* Master for the speaker at that address: 0, or -1 when the ports are taken */
static int ptp_start(const struct sockaddr_in *speaker)
{
	for (int i = 0; i < 2; i++) {
		struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(319 + i) };

		ptp.fd[i] = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
		if (ptp.fd[i] < 0 || bind(ptp.fd[i], (struct sockaddr *)&a, sizeof(a))) {
			fprintf(stderr, "raopsend: PTP port %d: %s\n", 319 + i, strerror(errno));
			ptp_stop();
			return -1;
		}
	}
	ptp.to = *speaker;
	ptp.next_announce = ptp.next_sync = 0;
	return 0;
}

/* One message: its sequence number, and a time (Follow_Up's) unless ns is negative */
static void ptp_send(int general, const unsigned char *msg, int n, uint16_t seq, int64_t ns)
{
	struct sockaddr_in to = ptp.to;
	unsigned char m[128];

	memcpy(m, msg, n);
	m[30] = seq >> 8;
	m[31] = seq;
	if (ns >= 0) {
		uint64_t s = ns / 1000000000;

		for (int i = 0; i < 6; i++)
			m[34 + i] = s >> (40 - 8 * i);
		put32(m + 40, ns % 1000000000);
	}
	to.sin_port = htons(319 + general);
	sendto(ptp.fd[general], m, n, 0, (struct sockaddr *)&to, sizeof(to));
}

/* What is due: called often while a PTP session lasts, and harmless without one */
static void ptp_tick(void)
{
	int64_t t = now_ns();

	if (!ptp.to.sin_addr.s_addr)
		return;
	if (t >= ptp.next_announce) {
		ptp.next_announce = t + 250000000LL;
		ptp_send(1, ptp_announce, sizeof(ptp_announce), ptp.seq_announce++, -1);
		ptp_send(1, ptp_signaling, sizeof(ptp_signaling), ptp.seq_signal++, -1);
	}
	if (t >= ptp.next_sync) {
		ptp.next_sync = t + 125000000LL;
		t = now_ns();
		ptp_send(0, ptp_sync, sizeof(ptp_sync), ptp.seq_sync, -1);
		ptp_send(1, ptp_follow_up, sizeof(ptp_follow_up), ptp.seq_sync++, t);
	}
}

/* --- RTSP --- */

struct rtsp {
	int fd, cseq;
	int timing;			/* answered while a request waits: -1 before SETUP */
	void (*waiting)(void);		/* called while a request waits, every 20 ms at most */
	const char *agent;		/* User-Agent */
	char url[96], session[64], local[INET_ADDRSTRLEN], remote[INET_ADDRSTRLEN];
	struct hap hap;
	char reply[4096];
	int reply_len;
};

static const char *header(const char *reply, const char *name)
{
	size_t n = strlen(name);

	for (const char *l = strstr(reply, "\r\n"); l && l[2] != '\r'; l = strstr(l + 2, "\r\n"))
		if (!strncasecmp(l + 2, name, n) && l[2 + n] == ':')
			return l + 3 + n + strspn(l + 3 + n, " ");
	return NULL;
}

/* The reply's body and its length */
static const unsigned char *reply_body(struct rtsp *r, int *len)
{
	const char *e = strstr(r->reply, "\r\n\r\n");

	*len = e ? r->reply_len - (int)(e + 4 - r->reply) : 0;
	return e ? (const unsigned char *)e + 4 : NULL;
}

/* One request with a body of len bytes to uri (NULL: the session's URL, * for
 * OPTIONS); the status code of the reply, or -1. */
static int request_to(struct rtsp *r, const char *method, const char *uri, const char *extra,
		      const char *type, const void *body, int len)
{
	char req[1024];
	int n, got = 0;

	n = snprintf(req, sizeof(req),
		     "%s %s RTSP/1.0\r\nCSeq: %d\r\nUser-Agent: %s\r\n"
		     "Client-Instance: 8E9A1C0D5B3F2A47\r\nDACP-ID: 8E9A1C0D5B3F2A47\r\n"
		     "Active-Remote: 1986535575\r\n%s%s%s%s",
		     method, uri ? uri : method[0] == 'O' ? "*" : r->url, ++r->cseq,
		     r->agent ? r->agent : "iTunes/7.6.2 (Windows; N;)",
		     r->session[0] ? "Session: " : "", r->session, r->session[0] ? "\r\n" : "",
		     extra ? extra : "");
	if (body)
		n += snprintf(req + n, sizeof(req) - n, "Content-Type: %s\r\nContent-Length: %d\r\n",
			      type ? type : "application/octet-stream", len);
	else if (method[0] == 'P')	/* POST */
		n += snprintf(req + n, sizeof(req) - n, "Content-Length: 0\r\n");
	n += snprintf(req + n, sizeof(req) - n, "\r\n");
	if (n >= (int)sizeof(req) || hap_write(r->fd, &r->hap, req, n) ||
	    (len && hap_write(r->fd, &r->hap, body, len)))
		return -1;
	/* the headers, then any body they announce */
	for (;;) {
		struct pollfd p[2] = { { r->fd, POLLIN, 0 }, { r->timing, POLLIN, 0 } };
		int64_t until = now_ns() + 5000000000LL;
		char *end;
		int k;

		/* the reply, answering the receiver's clock questions meanwhile */
		while (r->hap.taken == r->hap.nplain) {
			int ms = (int)((until - now_ns()) / 1000000);

			if (ms <= 0)
				return -1;
			if (r->waiting && ms > 20)
				ms = 20;
			if (ptp.to.sin_addr.s_addr && ms > 100)
				ms = 100;
			if (poll(p, r->timing >= 0 ? 2 : 1, ms) < 0 && errno != EINTR)
				return -1;
			if (r->timing >= 0 && p[1].revents & POLLIN)
				answer_timing(r->timing);
			if (r->waiting)
				r->waiting();
			ptp_tick();
			if (p[0].revents & (POLLIN | POLLHUP | POLLERR))
				break;
			if (stop)
				return -1;
		}
		k = hap_read(r->fd, &r->hap, r->reply + got, sizeof(r->reply) - 1 - got);
		if (k < 0)
			return -1;
		got += k;
		r->reply[got] = 0;
		r->reply_len = got;
		end = strstr(r->reply, "\r\n\r\n");
		if (end) {
			const char *cl = header(r->reply, "Content-Length");

			if (!cl || got >= end + 4 - r->reply + atoi(cl))
				break;
		}
		if (got == (int)sizeof(r->reply) - 1)
			return -1;
	}
	if (strncmp(r->reply, "RTSP/1.0 ", 9))
		return -1;
	return atoi(r->reply + 9);
}

static int request(struct rtsp *r, const char *method, const char *extra, const char *type,
		   const char *body)
{
	return request_to(r, method, NULL, extra, type, body, body ? (int)strlen(body) : 0);
}

#ifdef RAOP_CRYPTO
/* --- AirPlay 2: transient pairing --- */

/*
 * An AirPlay 2 speaker that is open to everyone on the network takes HAP's
 * transient pair-setup with the fixed PIN 3939: SRP-6a in the 3072-bit group
 * of RFC 5054 with SHA-512, and of HAP's four steps only the first two
 * exchanges (M1 to M4). Its shared secret K keys the encryption that follows.
 * The numbers are hashed as their shortest big-endian bytes, but for u and k,
 * which pad to the group's 384 bytes; that is how the senders that work with
 * Apple's and Sonos's speakers compute them.
 */

#define SRP_LEN		384

static const unsigned char srp_n[] = MBEDTLS_DHM_RFC3526_MODP_3072_P_BIN;

/* TLV8: type, length up to 255, value; a longer value is split into items of one type */
static unsigned char *tlv_put(unsigned char *p, int type, const unsigned char *v, size_t n)
{
	do {
		size_t k = n < 255 ? n : 255;

		*p++ = type;
		*p++ = k;
		memcpy(p, v, k);
		p += k;
		v += k;
		n -= k;
	} while (n);
	return p;
}

/* The value of type in a TLV8, its items joined: its length, or -1 */
static int tlv_get(const unsigned char *p, int n, int type, unsigned char *out, int max)
{
	int len = -1, last = -1;

	for (int i = 0; i + 2 <= n && i + 2 + p[i + 1] <= n; i += 2 + p[i + 1]) {
		if (p[i] == type) {
			if (last != type)
				len = 0;
			if (len + p[i + 1] > max)
				return -1;
			memcpy(out + len, p + i + 2, p[i + 1]);
			len += p[i + 1];
		}
		last = p[i];
	}
	return len;
}

/* SHA-512 over up to 6 parts */
static void sha512_of(unsigned char out[64], const void *a, size_t an, const void *b, size_t bn,
		      const void *c, size_t cn, const void *d, size_t dn, const void *e, size_t en,
		      const void *f, size_t fn)
{
	mbedtls_sha512_context h;

	mbedtls_sha512_init(&h);
	mbedtls_sha512_starts(&h, 0);
	mbedtls_sha512_update(&h, a, an);
	mbedtls_sha512_update(&h, b, bn);
	mbedtls_sha512_update(&h, c, cn);
	mbedtls_sha512_update(&h, d, dn);
	mbedtls_sha512_update(&h, e, en);
	mbedtls_sha512_update(&h, f, fn);
	mbedtls_sha512_finish(&h, out);
	mbedtls_sha512_free(&h);
}

/* X as its shortest bytes (one 0 byte for 0); their number */
static size_t mpi_bytes(const mbedtls_mpi *X, unsigned char *out)
{
	size_t n = mbedtls_mpi_size(X);

	if (!n)
		n = 1;
	mbedtls_mpi_write_binary(X, out, n);
	return n;
}

/* Bytes without their leading zeros, as a number has them */
static const unsigned char *trim(const unsigned char *p, int *n)
{
	while (*n > 1 && !*p) {
		p++;
		(*n)--;
	}
	return p;
}

static int urandom(void *buf, size_t n)
{
	int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC), ok;

	ok = fd >= 0 && read(fd, buf, n) == (ssize_t)n;
	if (fd >= 0)
		close(fd);
	return ok ? 0 : -1;
}

/* The sums of the client's side, from the speaker's salt and public key B */
struct srp {
	const char *pin;			/* "3939": transient pairing */
	const unsigned char *salt, *B;
	int nsalt, nB;
	unsigned char K[64], M1[64], A[SRP_LEN];
	int nA, rc;
	volatile int done;
};

static void *srp_sums(void *arg)
{
	static unsigned char Sb[SRP_LEN], pad[2][SRP_LEN];
	struct srp *j = arg;
	unsigned char k_[64], x_[64], u_[64], hng[64], hn[64], hu[64], a_[32];
	char up[32];
	mbedtls_mpi N, g, a, A, B, k, x, u, v, t, e, S;
	const unsigned char g5 = 5, *hp;
	int hl = 64;

	j->rc = -1;
	mbedtls_mpi_init(&N); mbedtls_mpi_init(&g); mbedtls_mpi_init(&a); mbedtls_mpi_init(&A);
	mbedtls_mpi_init(&B); mbedtls_mpi_init(&k); mbedtls_mpi_init(&x); mbedtls_mpi_init(&u);
	mbedtls_mpi_init(&v); mbedtls_mpi_init(&t); mbedtls_mpi_init(&e); mbedtls_mpi_init(&S);
	memset(pad[0], 0, SRP_LEN);
	pad[0][SRP_LEN - 1] = 5;
	/* k = H(N | PAD(g)), x = H(s | H("Pair-Setup:" PIN)) */
	sha512_of(k_, srp_n, SRP_LEN, pad[0], SRP_LEN, 0, 0, 0, 0, 0, 0, 0, 0);
	snprintf(up, sizeof(up), "Pair-Setup:%s", j->pin);
	sha512_of(hu, up, strlen(up), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
	sha512_of(x_, j->salt, j->nsalt, hu, 64, 0, 0, 0, 0, 0, 0, 0, 0);
	if (urandom(a_, sizeof(a_)) ||
	    mbedtls_mpi_read_binary(&N, srp_n, SRP_LEN) || mbedtls_mpi_lset(&g, 5) ||
	    mbedtls_mpi_read_binary(&a, a_, sizeof(a_)) || mbedtls_mpi_read_binary(&B, j->B, j->nB) ||
	    mbedtls_mpi_read_binary(&k, k_, 64) || mbedtls_mpi_read_binary(&x, x_, 64) ||
	    mbedtls_mpi_cmp_int(&B, 0) <= 0 || mbedtls_mpi_cmp_mpi(&B, &N) >= 0 ||
	    /* A = g^a */
	    mbedtls_mpi_exp_mod(&A, &g, &a, &N, NULL) ||
	    mbedtls_mpi_write_binary(&A, pad[0], SRP_LEN) || mbedtls_mpi_write_binary(&B, pad[1], SRP_LEN))
		goto out;
	/* u = H(PAD(A) | PAD(B)); S = (B - k g^x)^(a + u x) */
	sha512_of(u_, pad[0], SRP_LEN, pad[1], SRP_LEN, 0, 0, 0, 0, 0, 0, 0, 0);
	if (mbedtls_mpi_read_binary(&u, u_, 64) || mbedtls_mpi_exp_mod(&v, &g, &x, &N, NULL) ||
	    mbedtls_mpi_mul_mpi(&t, &k, &v) ||
	    mbedtls_mpi_sub_mpi(&t, &B, &t) || mbedtls_mpi_mod_mpi(&t, &t, &N) ||
	    mbedtls_mpi_mul_mpi(&e, &u, &x) || mbedtls_mpi_add_mpi(&e, &e, &a) ||
	    mbedtls_mpi_exp_mod(&S, &t, &e, &N, NULL))
		goto out;
	/* K = H(S); M1 = H(H(N) xor H(g) | H(user) | s | A | B | K) */
	sha512_of(j->K, Sb, mpi_bytes(&S, Sb), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
	sha512_of(hn, srp_n, SRP_LEN, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
	sha512_of(hng, &g5, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
	for (int i = 0; i < 64; i++)
		hng[i] ^= hn[i];
	hp = trim(hng, &hl);
	sha512_of(hu, "Pair-Setup", 10, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
	j->nA = (int)mpi_bytes(&A, j->A);
	sha512_of(j->M1, hp, hl, hu, 64, j->salt, j->nsalt, j->A, j->nA, j->B, j->nB, j->K, 64);
	j->rc = 0;
out:
	mbedtls_mpi_free(&N); mbedtls_mpi_free(&g); mbedtls_mpi_free(&a); mbedtls_mpi_free(&A);
	mbedtls_mpi_free(&B); mbedtls_mpi_free(&k); mbedtls_mpi_free(&x); mbedtls_mpi_free(&u);
	mbedtls_mpi_free(&v); mbedtls_mpi_free(&t); mbedtls_mpi_free(&e); mbedtls_mpi_free(&S);
	j->done = 1;
	return NULL;
}

/* M1 and M2 of pair-setup: the speaker's salt and public key into j.
 * 0, -2 when it refuses, -1 when the connection fails. */
static int setup_m1(struct rtsp *r, const char *hkp, int transient, struct srp *j)
{
	static const unsigned char m1t[] = { 0x06, 1, 1, 0x00, 1, 0, 0x13, 1, 0x10 }, m1[] = { 0x06, 1, 1, 0x00, 1, 0 };
	static unsigned char salt[64], Bb[SRP_LEN];
	unsigned char got[4];
	const unsigned char *body;
	int code, len, sn, bn;

	code = request_to(r, "POST", "/pair-setup", hkp, "application/octet-stream", transient ? m1t : m1,
			  transient ? sizeof(m1t) : sizeof(m1));
	body = reply_body(r, &len);
	if (code < 0)
		return -1;
	if (code != 200 || !body || tlv_get(body, len, 0x07, got, 1) >= 0 ||
	    (sn = tlv_get(body, len, 0x02, salt, sizeof(salt))) <= 0 ||
	    (bn = tlv_get(body, len, 0x03, Bb, sizeof(Bb))) <= 0) {
		fprintf(stderr, "raopsend: %s: pair-setup: %d\n", r->remote, code);
		return -2;
	}
	memset(j, 0, sizeof(*j));
	j->salt = trim(salt, &sn);
	j->nsalt = sn;
	j->B = trim(Bb, &bn);
	j->nB = bn;
	return 0;
}

/* M3 and M4 with pin: 0 and the shared secret in j->K, -3 when the speaker
 * says the code was wrong, -2 when it refuses otherwise, -1 when the
 * connection fails. With r->waiting the sums run in a thread of their own. */
static int setup_m3(struct rtsp *r, const char *hkp, struct srp *j, const char *pin)
{
	static unsigned char m3[2 * SRP_LEN];
	unsigned char M2[64], got[64], *q;
	const unsigned char *body;
	int code, len;
	pthread_t th;
	pthread_attr_t at;

	j->pin = pin;
	pthread_attr_init(&at);
	pthread_attr_setstacksize(&at, 32768);
	if (!r->waiting || pthread_create(&th, &at, srp_sums, j)) {
		srp_sums(j);
	} else {
		while (!j->done) {
			r->waiting();
			usleep(10000);
		}
		pthread_join(th, NULL);
	}
	pthread_attr_destroy(&at);
	if (j->rc)
		return -1;
	q = tlv_put(m3, 0x06, (const unsigned char *)"\x03", 1);
	q = tlv_put(q, 0x03, j->A, j->nA);
	q = tlv_put(q, 0x04, j->M1, 64);
	code = request_to(r, "POST", "/pair-setup", hkp, "application/octet-stream", m3, (int)(q - m3));
	body = reply_body(r, &len);
	if (code < 0)
		return -1;
	/* a wrong code: kTLVError_Authentication (2) */
	if (code == 200 && body && tlv_get(body, len, 0x07, got, 1) == 1)
		return got[0] == 2 ? -3 : -2;
	if (code != 200 || !body || tlv_get(body, len, 0x04, got, sizeof(got)) != 64) {
		fprintf(stderr, "raopsend: %s: pair-setup M3: %d\n", r->remote, code);
		return -2;
	}
	/* the speaker's proof: H(A | M1 | K) */
	sha512_of(M2, j->A, j->nA, j->M1, 64, j->K, 64, 0, 0, 0, 0, 0, 0);
	if (memcmp(M2, got, 64)) {
		fprintf(stderr, "raopsend: %s: pair-setup: the speaker's proof is wrong\n", r->remote);
		return -2;
	}
	return 0;
}

/*
 * Transient pair-setup on the RTSP connection: 0 and the shared secret in K,
 * -2 when the speaker refuses, -1 when the connection fails. The sums take
 * the badge 1.7 s (three powers modulo N); with r->waiting they run in a
 * thread of their own, as the sound an app plays meanwhile must be read
 * every few tenths of a second, which r->waiting does.
 */
static int pair_transient(struct rtsp *r, unsigned char K[64])
{
	static struct srp j;
	int64_t t0 = now_ns();
	int rc;

	if (request_to(r, "POST", "/pair-pin-start", "X-Apple-HKP: 4\r\n", NULL, NULL, 0) < 0)
		return -1;
	if ((rc = setup_m1(r, "X-Apple-HKP: 4\r\n", 1, &j)) || (rc = setup_m3(r, "X-Apple-HKP: 4\r\n", &j, "3939")))
		return rc == -3 ? -2 : rc;
	memcpy(K, j.K, 64);
	fprintf(stderr, "raopsend: %s: paired in %d ms\n", r->remote, (int)((now_ns() - t0) / 1000000));
	return 0;
}

/* --- pairing with a code, and the keys it leaves --- */

/*
 * A speaker that wants a code (an Apple TV) shows one after
 * POST /pair-pin-start; pair-setup with that PIN then goes on to M5 and M6,
 * where the badge and the speaker swap their long-term Ed25519 keys. Later
 * connections prove them to each other with pair-verify (X25519 for the
 * session, Ed25519 signatures), with no code. The badge's own key pair is
 * KEYS_DIR/badge, each speaker's identifier and key KEYS_DIR/<name in hex>,
 * both only root's. Ed25519 and X25519 are Monocypher's.
 */
#define KEYS_DIR	"/etc/badge/airplay"
#define HKP3		"X-Apple-HKP: 3\r\n"

struct identity {
	char id[40];
	unsigned char sk[64], pk[32];
};

static int hex_in(unsigned char *out, int n, const char *s)
{
	for (int i = 0; i < n; i++) {
		unsigned int v;

		if (sscanf(s + 2 * i, "%2x", &v) != 1)
			return -1;
		out[i] = v;
	}
	return 0;
}

static void hex_out(char *out, const unsigned char *p, int n)
{
	for (int i = 0; i < n; i++)
		sprintf(out + 2 * i, "%02x", p[i]);
}

/* A file only root reads, written whole */
static int put_secret(const char *path, const char *text)
{
	char tmp[256];
	int fd, ok;

	mkdir(KEYS_DIR, 0700);
	snprintf(tmp, sizeof(tmp), "%s.new", path);
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0)
		return -1;
	ok = write_all(fd, text, strlen(text)) == 0 && fsync(fd) == 0;
	close(fd);
	return ok && rename(tmp, path) == 0 ? 0 : -1;
}

/* key=value lines of a file into buf: the value of key, or NULL */
static const char *file_value(const char *buf, const char *key)
{
	size_t n = strlen(key);

	for (const char *l = buf; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL)
		if (!strncmp(l, key, n) && l[n] == '=')
			return l + n + 1;
	return NULL;
}

static int slurp_file(const char *path, char *buf, size_t n)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC), k;

	if (fd < 0)
		return -1;
	k = read(fd, buf, n - 1);
	close(fd);
	if (k < 0)
		return -1;
	buf[k] = 0;
	return k;
}

/* The badge's long-term key pair and identifier, made the first time */
static int identity(struct identity *me)
{
	char buf[256];
	const char *id, *seed;
	unsigned char s[32], u[16];

	if (slurp_file(KEYS_DIR "/badge", buf, sizeof(buf)) > 0 && (id = file_value(buf, "id")) &&
	    (seed = file_value(buf, "seed")) && !hex_in(s, 32, seed)) {
		snprintf(me->id, sizeof(me->id), "%.*s", (int)strcspn(id, "\n"), id);
	} else {
		if (urandom(s, 32) || urandom(u, 16))
			return -1;
		snprintf(me->id, sizeof(me->id), "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
			 u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7], u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]);
		snprintf(buf, sizeof(buf), "id=%s\nseed=", me->id);
		hex_out(buf + strlen(buf), s, 32);
		strcat(buf, "\n");
		if (put_secret(KEYS_DIR "/badge", buf))
			return -1;
	}
	crypto_ed25519_key_pair(me->sk, me->pk, s);
	return 0;
}

static void peer_path(char *path, size_t n, const char *name)
{
	int k = snprintf(path, n, KEYS_DIR "/");

	for (const char *c = name; *c && k + 3 < (int)n; c++)
		k += snprintf(path + k, n - k, "%02x", (unsigned char)*c);
}

/* The speaker's identifier and key, from its pairing; -1 if it has none */
static int peer_load(const char *name, char *id, int idn, unsigned char ltpk[32])
{
	char path[200], buf[512];
	const char *i, *k;

	if (!name)
		return -1;
	peer_path(path, sizeof(path), name);
	if (slurp_file(path, buf, sizeof(buf)) <= 0 || !(i = file_value(buf, "id")) ||
	    !(k = file_value(buf, "ltpk")) || hex_in(ltpk, 32, k))
		return -1;
	snprintf(id, idn, "%.*s", (int)strcspn(i, "\n"), i);
	return 0;
}

static int peer_save(const char *name, const unsigned char *id, int idn, const unsigned char ltpk[32])
{
	char path[200], buf[512];
	int k;

	peer_path(path, sizeof(path), name);
	k = snprintf(buf, sizeof(buf), "id=%.*s\nltpk=", idn, (const char *)id);
	hex_out(buf + k, ltpk, 32);
	strcat(buf, "\n");
	return put_secret(path, buf);
}

static void peer_forget(const char *name)
{
	char path[200];

	peer_path(path, sizeof(path), name);
	unlink(path);
}

/* ChaCha20-Poly1305 with the nonce 4 zero bytes and an 8-byte label ("PS-Msg05") */
static int seal_label(const unsigned char key[32], const char *label, const unsigned char *in, size_t n,
		      unsigned char *out, int open_)
{
	mbedtls_chachapoly_context c;
	unsigned char nonce[12] = { 0 };
	int bad;

	memcpy(nonce + 4, label, 8);
	mbedtls_chachapoly_init(&c);
	mbedtls_chachapoly_setkey(&c, key);
	bad = open_ ? n < 16 || mbedtls_chachapoly_auth_decrypt(&c, n - 16, nonce, NULL, 0, in + n - 16, in, out)
		    : mbedtls_chachapoly_encrypt_and_tag(&c, n, nonce, NULL, 0, in, out, out + n);
	mbedtls_chachapoly_free(&c);
	return bad ? -1 : 0;
}

/* Pair-setup with a code: POST /pair-pin-start (the speaker shows a code), M1, M2.
 * -4 when it refuses to show one (403: only its owner's devices, a Mac on
 * "Current User"), else as setup_m1 */
static int pin_start(struct rtsp *r, struct srp *j)
{
	int code = request_to(r, "POST", "/pair-pin-start", HKP3, NULL, NULL, 0);

	if (code < 0)
		return -1;
	if (code == 403)
		return -4;
	return setup_m1(r, HKP3, 0, j);
}

/* ... and with the code: M3 to M6, the speaker's key kept under name.
 * 0, -3 a wrong code, -2 refused, -1 the connection failed. */
static int pin_finish(struct rtsp *r, struct srp *j, const char *pin, const char *name)
{
	static unsigned char plain[512], sealed[512 + 16], tlv[600];
	struct identity me;
	unsigned char ek[32], x[32], sig[64], acc_ltpk[32], acc_id[128], *q;
	const unsigned char *body;
	int rc, code, len, n, idn;

	if ((rc = setup_m3(r, HKP3, j, pin)))
		return rc;
	if (identity(&me) || hkdf32(ek, j->K, 64, "Pair-Setup-Encrypt-Salt", "Pair-Setup-Encrypt-Info") ||
	    hkdf32(x, j->K, 64, "Pair-Setup-Controller-Sign-Salt", "Pair-Setup-Controller-Sign-Info"))
		return -1;
	/* M5: our identifier and key, signed over X | identifier | key */
	memcpy(plain, x, 32);
	memcpy(plain + 32, me.id, strlen(me.id));
	memcpy(plain + 32 + strlen(me.id), me.pk, 32);
	crypto_ed25519_sign(sig, me.sk, plain, 32 + strlen(me.id) + 32);
	q = tlv_put(plain, 0x01, (const unsigned char *)me.id, strlen(me.id));
	q = tlv_put(q, 0x03, me.pk, 32);
	q = tlv_put(q, 0x0a, sig, 64);
	n = (int)(q - plain);
	if (seal_label(ek, "PS-Msg05", plain, n, sealed, 0))
		return -1;
	q = tlv_put(tlv, 0x06, (const unsigned char *)"\x05", 1);
	q = tlv_put(q, 0x05, sealed, n + 16);
	code = request_to(r, "POST", "/pair-setup", HKP3, "application/octet-stream", tlv, (int)(q - tlv));
	body = reply_body(r, &len);
	if (code < 0)
		return -1;
	/* M6: the speaker's, signed the same way with its own X */
	if (code != 200 || !body || (n = tlv_get(body, len, 0x05, sealed, sizeof(sealed))) < 16 ||
	    seal_label(ek, "PS-Msg06", sealed, n, plain, 1) ||
	    (idn = tlv_get(plain, n - 16, 0x01, acc_id, sizeof(acc_id))) <= 0 ||
	    tlv_get(plain, n - 16, 0x03, acc_ltpk, 32) != 32 || tlv_get(plain, n - 16, 0x0a, sig, 64) != 64 ||
	    hkdf32(x, j->K, 64, "Pair-Setup-Accessory-Sign-Salt", "Pair-Setup-Accessory-Sign-Info")) {
		fprintf(stderr, "raopsend: %s: pair-setup M6: %d\n", r->remote, code);
		return -2;
	}
	memcpy(tlv, x, 32);
	memcpy(tlv + 32, acc_id, idn);
	memcpy(tlv + 32 + idn, acc_ltpk, 32);
	if (crypto_ed25519_check(sig, acc_ltpk, tlv, 32 + idn + 32)) {
		fprintf(stderr, "raopsend: %s: pair-setup: the speaker's signature is wrong\n", r->remote);
		return -2;
	}
	return peer_save(name, acc_id, idn, acc_ltpk) ? -1 : 0;
}

/* Pair-verify with the keys of an earlier pairing: 0 and the session's
 * secret in shared, -3 when the speaker no longer takes them (a code is
 * wanted again), -1 when the connection fails. */
static int pair_verify(struct rtsp *r, const char *name, unsigned char shared[32])
{
	static unsigned char plain[256], sealed[256 + 16], tlv[400];
	struct identity me;
	char id[128];
	unsigned char ltpk[32], eph[32], mine[32], theirs[32], key[32], sig[64], their_id[128], *q;
	const unsigned char *body;
	int code, len, n, idn;

	if (peer_load(name, id, sizeof(id), ltpk) || identity(&me) || urandom(eph, 32))
		return -3;
	crypto_x25519_public_key(mine, eph);
	q = tlv_put(tlv, 0x06, (const unsigned char *)"\x01", 1);
	q = tlv_put(q, 0x03, mine, 32);
	code = request_to(r, "POST", "/pair-verify", HKP3, "application/octet-stream", tlv, (int)(q - tlv));
	body = reply_body(r, &len);
	if (code < 0)
		return -1;
	if (code != 200 || !body || tlv_get(body, len, 0x03, theirs, 32) != 32 ||
	    (n = tlv_get(body, len, 0x05, sealed, sizeof(sealed))) < 16)
		return -3;
	crypto_x25519(shared, eph, theirs);
	/* M2: the speaker signed its key, its identifier and ours */
	if (hkdf32(key, shared, 32, "Pair-Verify-Encrypt-Salt", "Pair-Verify-Encrypt-Info") ||
	    seal_label(key, "PV-Msg02", sealed, n, plain, 1) ||
	    (idn = tlv_get(plain, n - 16, 0x01, their_id, sizeof(their_id))) <= 0 ||
	    tlv_get(plain, n - 16, 0x0a, sig, 64) != 64 || idn != (int)strlen(id) || memcmp(their_id, id, idn))
		return -3;
	memcpy(tlv, theirs, 32);
	memcpy(tlv + 32, their_id, idn);
	memcpy(tlv + 32 + idn, mine, 32);
	if (crypto_ed25519_check(sig, ltpk, tlv, 32 + idn + 32)) {
		fprintf(stderr, "raopsend: %s: pair-verify: the speaker's signature is wrong\n", r->remote);
		return -3;
	}
	/* M3: ours, over our key, our identifier and its key */
	memcpy(tlv, mine, 32);
	memcpy(tlv + 32, me.id, strlen(me.id));
	memcpy(tlv + 32 + strlen(me.id), theirs, 32);
	crypto_ed25519_sign(sig, me.sk, tlv, 32 + strlen(me.id) + 32);
	q = tlv_put(plain, 0x01, (const unsigned char *)me.id, strlen(me.id));
	q = tlv_put(q, 0x0a, sig, 64);
	n = (int)(q - plain);
	if (seal_label(key, "PV-Msg03", plain, n, sealed, 0))
		return -1;
	q = tlv_put(tlv, 0x06, (const unsigned char *)"\x03", 1);
	q = tlv_put(q, 0x05, sealed, n + 16);
	code = request_to(r, "POST", "/pair-verify", HKP3, "application/octet-stream", tlv, (int)(q - tlv));
	body = reply_body(r, &len);
	if (code < 0)
		return -1;
	if (code != 200 || (body && tlv_get(body, len, 0x07, sig, 1) >= 0))
		return -3;
	return 0;
}

/* --- binary property lists, as AirPlay 2's SETUP has them --- */

/* Writing: objects one after another, then the table of where each is */
struct bplist {
	unsigned char b[1024];
	int n, nobj, bad;
	uint16_t off[48];
};

static void bp_start(struct bplist *p)
{
	memset(p, 0, sizeof(*p));
	memcpy(p->b, "bplist00", 8);
	p->n = 8;
}

static int bp_obj(struct bplist *p, int marker, const void *d, int len)
{
	if (p->nobj >= 48 || p->n + 3 + len > (int)sizeof(p->b) - 32 - 2 * 48) {
		p->bad = 1;
		return 0;
	}
	p->off[p->nobj] = p->n;
	if ((marker & 0xf0) == 0x40 || (marker & 0xf0) == 0x50 || (marker & 0xf0) == 0xa0 ||
	    (marker & 0xf0) == 0xd0) {
		int count = (marker & 0xf0) == 0xd0 ? len / 2 : len;

		if (count < 15) {
			p->b[p->n++] = (marker & 0xf0) | count;
		} else {
			p->b[p->n++] = (marker & 0xf0) | 0x0f;
			p->b[p->n++] = 0x10;		/* a 1-byte int: the count */
			p->b[p->n++] = count;
		}
	} else {
		p->b[p->n++] = marker;
	}
	memcpy(p->b + p->n, d, len);
	p->n += len;
	return p->nobj++;
}

static int bp_str(struct bplist *p, const char *s)
{
	return bp_obj(p, 0x50, s, strlen(s));
}

static int bp_int(struct bplist *p, uint64_t v)
{
	unsigned char b[8];

	for (int i = 0; i < 8; i++)
		b[i] = v >> (56 - 8 * i);
	return bp_obj(p, 0x13, b, 8);
}

static int bp_bool(struct bplist *p, int v)
{
	return bp_obj(p, v ? 0x09 : 0x08, NULL, 0);
}

/* A dictionary of n keys and n values (object numbers, under 256) */
static int bp_dict(struct bplist *p, const int *keys, const int *vals, int n)
{
	unsigned char r[64];

	for (int i = 0; i < n; i++) {
		r[i] = keys[i];
		r[n + i] = vals[i];
	}
	return bp_obj(p, 0xd0, r, 2 * n);
}

/* The whole list, with top as its root: its length, or -1 */
static int bp_end(struct bplist *p, int top)
{
	int table = p->n;

	if (p->bad)
		return -1;
	for (int i = 0; i < p->nobj; i++) {
		p->b[p->n++] = p->off[i] >> 8;
		p->b[p->n++] = p->off[i];
	}
	memset(p->b + p->n, 0, 32);
	p->b[p->n + 6] = 2;			/* offsets of 2 bytes */
	p->b[p->n + 7] = 1;			/* object numbers of 1 */
	p->b[p->n + 15] = p->nobj;
	p->b[p->n + 23] = top;
	p->b[p->n + 30] = table >> 8;
	p->b[p->n + 31] = table;
	p->n += 32;
	return p->n;
}

/* Reading the speaker's replies: a number found by keys, with "[0]" for an array's first */
struct bpread {
	const unsigned char *b;
	int n, osz, rsz;
	uint64_t nobj, top, table;
};

static uint64_t be_n(const unsigned char *p, int n)
{
	uint64_t v = 0;

	while (n--)
		v = v << 8 | *p++;
	return v;
}

/* Where object o starts, or -1 */
static int bpr_at(const struct bpread *r, uint64_t o)
{
	uint64_t at;

	if (o >= r->nobj || r->table + (o + 1) * r->osz > (uint64_t)r->n - 32)
		return -1;
	at = be_n(r->b + r->table + o * r->osz, r->osz);
	return at < (uint64_t)r->n - 32 ? (int)at : -1;
}

/* An object's count (strings, arrays, dictionaries); *at moves past it, or -1 */
static int bpr_count(const struct bpread *r, int *at)
{
	int c = r->b[*at] & 0x0f;

	(*at)++;
	if (c == 0x0f) {
		int sz;

		if (*at >= r->n - 32 || (r->b[*at] & 0xf0) != 0x10)
			return -1;
		sz = 1 << (r->b[*at] & 0x0f);
		if (sz > 4 || *at + 1 + sz > r->n - 32)
			return -1;
		c = (int)be_n(r->b + *at + 1, sz);
		*at += 1 + sz;
	}
	return c;
}

static int bpr_init(struct bpread *r, const unsigned char *b, int n)
{
	const unsigned char *t = b + n - 32;

	if (n < 40 || memcmp(b, "bplist00", 8))
		return -1;
	r->b = b;
	r->n = n;
	r->osz = t[6];
	r->rsz = t[7];
	r->nobj = be_n(t + 8, 8);
	r->top = be_n(t + 16, 8);
	r->table = be_n(t + 24, 8);
	return r->osz >= 1 && r->osz <= 4 && r->rsz >= 1 && r->rsz <= 2 && r->table < (uint64_t)n ? 0 : -1;
}

/* Object o, a dictionary: the object under key, or -1 */
static int64_t bpr_key(const struct bpread *r, uint64_t o, const char *key)
{
	int at = bpr_at(r, o), c;

	if (at < 0 || (r->b[at] & 0xf0) != 0xd0 || (c = bpr_count(r, &at)) < 0 || at + 2 * c * r->rsz > r->n - 32)
		return -1;
	for (int i = 0; i < c; i++) {
		int k = bpr_at(r, be_n(r->b + at + i * r->rsz, r->rsz)), len;

		if (k < 0 || (r->b[k] & 0xf0) != 0x50 || (len = bpr_count(r, &k)) < 0 || k + len > r->n - 32)
			continue;
		if (len == (int)strlen(key) && !memcmp(r->b + k, key, len))
			return (int64_t)be_n(r->b + at + (c + i) * r->rsz, r->rsz);
	}
	return -1;
}

/* Object o, an array: its first object, or -1 */
static int64_t bpr_first(const struct bpread *r, uint64_t o)
{
	int at = bpr_at(r, o), c;

	if (at < 0 || (r->b[at] & 0xf0) != 0xa0 || (c = bpr_count(r, &at)) < 1 || at + r->rsz > r->n - 32)
		return -1;
	return (int64_t)be_n(r->b + at, r->rsz);
}

/* Object o, an integer: its value, or -1 */
static int64_t bpr_int(const struct bpread *r, int64_t o)
{
	int at = o < 0 ? -1 : bpr_at(r, (uint64_t)o), sz;

	if (at < 0 || (r->b[at] & 0xf0) != 0x10)
		return -1;
	sz = 1 << (r->b[at] & 0x0f);
	if (sz > 8 || at + 1 + sz > r->n - 32)
		return -1;
	return (int64_t)be_n(r->b + at + 1, sz);
}
#endif

/* --- mDNS: listing the speakers --- */

/* A name at p in the message m of length n into out ("a.b.c"); the end of it at p, or NULL. */
static const unsigned char *dns_name(const unsigned char *m, int n, const unsigned char *p,
				     char *out, int outn)
{
	const unsigned char *end = NULL;
	int o = 0, jumps = 0;

	for (;;) {
		if (p >= m + n)
			return NULL;
		if ((*p & 0xc0) == 0xc0) {
			if (p + 1 >= m + n || ++jumps > 16)
				return NULL;
			if (!end)
				end = p + 2;
			p = m + ((p[0] & 0x3f) << 8 | p[1]);
			continue;
		}
		if (!*p)
			break;
		if (p + 1 + *p > m + n || o + *p + 2 > outn)
			return NULL;
		if (o)
			out[o++] = '.';
		memcpy(out + o, p + 1, *p);
		o += *p;
		p += 1 + *p;
	}
	out[o] = 0;
	return end ? end : p + 1;
}

struct speaker {
	char name[128], host[128], txt[256];
	struct in_addr addr;
	int port;
};

#define MAX_SPEAKERS 32

struct host {
	char name[128];
	struct in_addr a;
};

static struct speaker *speaker_for(struct speaker *s, int *n, const char *name)
{
	for (int i = 0; i < *n; i++)
		if (!strcmp(s[i].name, name))
			return &s[i];
	if (*n == MAX_SPEAKERS)
		return NULL;
	memset(&s[*n], 0, sizeof(s[0]));
	snprintf(s[*n].name, sizeof(s[0].name), "%s", name);
	return &s[(*n)++];
}

static void dns_answers(const unsigned char *m, int n, struct speaker *s, int *ns,
			struct host *hosts, int *nh)
{
	int count;
	const unsigned char *p = m + 12;
	char name[256];

	if (n < 12)
		return;
	for (int q = get16(m + 4); q > 0; q--) {	/* questions */
		p = dns_name(m, n, p, name, sizeof(name));
		if (!p || (p += 4) > m + n)
			return;
	}
	count = get16(m + 6) + get16(m + 8) + get16(m + 10);
	while (count-- > 0) {
		int type, len;
		const unsigned char *d;
		struct speaker *sp;
		char v[256];

		p = dns_name(m, n, p, name, sizeof(name));
		if (!p || p + 10 > m + n)
			return;
		type = get16(p);
		len = get16(p + 8);
		d = p + 10;
		p = d + len;
		if (p > m + n)
			return;
		if (type == 12 && strstr(name, "_raop._tcp.local")) {		/* PTR */
			if (dns_name(m, n, d, v, sizeof(v)))
				speaker_for(s, ns, v);
		} else if (type == 33 && len > 6 && (sp = speaker_for(s, ns, name))) {	/* SRV */
			sp->port = get16(d + 4);
			dns_name(m, n, d + 6, sp->host, sizeof(sp->host));
		} else if (type == 16 && (sp = speaker_for(s, ns, name))) {	/* TXT */
			int o = 0;

			for (const unsigned char *t = d; t < d + len && t + 1 + *t <= d + len; t += 1 + *t)
				if (o + *t + 2 < (int)sizeof(sp->txt)) {
					memcpy(sp->txt + o, t + 1, *t);
					o += *t;
					sp->txt[o++] = ' ';
					sp->txt[o] = 0;
				}
		} else if (type == 1 && len == 4 && *nh < MAX_SPEAKERS) {	/* A */
			snprintf(hosts[*nh].name, sizeof(hosts[0].name), "%s", name);
			memcpy(&hosts[*nh].a, d, 4);
			(*nh)++;
		}
	}
}

static int browse(int seconds)
{
	static const unsigned char query[] = {
		0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0,
		5, '_', 'r', 'a', 'o', 'p', 4, '_', 't', 'c', 'p', 5, 'l', 'o', 'c', 'a', 'l', 0,
		0, 12, 0, 1,
	};
	struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(5353) };
	struct speaker s[MAX_SPEAKERS];
	struct host hosts[MAX_SPEAKERS];
	int fd = socket(AF_INET, SOCK_DGRAM, 0), ns = 0, nh = 0;
	int64_t end = now_ns() + (int64_t)seconds * 1000000000, next = 0;

	if (fd < 0)
		return perror("socket"), 1;
	inet_pton(AF_INET, "224.0.0.251", &to.sin_addr);
	/* from a port of our own: a "legacy unicast" query, answered to us directly */
	while (now_ns() < end) {
		struct pollfd p = { fd, POLLIN, 0 };
		unsigned char m[1500];

		if (now_ns() >= next) {
			sendto(fd, query, sizeof(query), 0, (struct sockaddr *)&to, sizeof(to));
			next = now_ns() + 1000000000;
		}
		if (poll(&p, 1, 200) == 1) {
			int k = recv(fd, m, sizeof(m), 0);

			if (k > 0)
				dns_answers(m, k, s, &ns, hosts, &nh);
		}
	}
	close(fd);
	for (int i = 0; i < ns; i++) {
		const char *at = strchr(s[i].name, '@'), *dot = strstr(s[i].name, "._raop");
		char addr[INET_ADDRSTRLEN] = "?";

		for (int h = 0; h < nh; h++)
			if (!strcasecmp(hosts[h].name, s[i].host))
				inet_ntop(AF_INET, &hosts[h].a, addr, sizeof(addr));
		/* name (after the MAC address and @), address, port, TXT */
		printf("%.*s\t%s\t%d\t%s\n", (int)(dot ? dot - (at ? at + 1 : s[i].name) : 64),
		       at ? at + 1 : s[i].name, addr, s[i].port, s[i].txt);
	}
	return 0;
}

/* --- streaming --- */

struct stream {
	int audio, control, timing;		/* UDP sockets */
	struct sockaddr_in to_audio, to_control;
	uint16_t seq;
	uint32_t ts, ssrc;
	int encrypt;
	unsigned char key[16], iv[16];
	int ap2;				/* AirPlay 2: sealed with shk */
	int ptp;				/* the clock is PTP's (0xd7 syncs), not NTP's */
#ifdef RAOP_CRYPTO
	mbedtls_aes_context aes;
	mbedtls_chachapoly_context shk;
	uint64_t nonce;
#endif
	unsigned char hist[HISTORY][PKT_MAX];
	int hist_len[HISTORY];
	uint16_t hist_seq[HISTORY];
};

/* A session with one receiver: the stream, its clock and what waits for a full packet. */
struct session {
	struct rtsp r;
	struct stream s;
	int ev;				/* AirPlay 2: the speaker's event channel, -1 if none */
	struct hap ev_hap;
	char ev_buf[512];
	int ev_len;
	int64_t next_feedback;		/* AirPlay 2: POST /feedback; 1: OPTIONS (KEEPALIVE_NS) */
	int lost;			/* the speaker no longer answered it: the session is gone */
	int64_t t0, next_sync;
	uint32_t ts0;
	int first;
	int16_t pend[FRAMES * 2];
	unsigned int npend;
};

static int udp_socket(int *port)
{
	struct sockaddr_in a = { .sin_family = AF_INET };
	socklen_t n = sizeof(a);
	int fd = socket(AF_INET, SOCK_DGRAM, 0);

	if (fd < 0)
		return -1;
	if (bind(fd, (struct sockaddr *)&a, sizeof(a)) || getsockname(fd, (struct sockaddr *)&a, &n)) {
		close(fd);
		return -1;
	}
	*port = ntohs(a.sin_port);
	return fd;
}

static int transport_port(const char *t, const char *name)
{
	const char *p = t ? strstr(t, name) : NULL;

	return p ? atoi(p + strlen(name)) : 0;
}

static void send_packet(struct stream *s, const int16_t *pcm, unsigned int frames, int first)
{
	unsigned char *p = s->hist[s->seq % HISTORY];
	int n;

	p[0] = 0x80;
	p[1] = first ? 0xe0 : 0x60;
	p[2] = s->seq >> 8;
	p[3] = s->seq;
	put32(p + 4, s->ts);
	put32(p + 8, s->ssrc);
	n = alac_frame(p + 12, pcm, frames);
#ifdef RAOP_CRYPTO
	if (s->ap2) {
		/* sealed with the timestamp and SSRC as additional data, and the
		 * nonce's 8 bytes after the tag */
		unsigned char nonce[12];

		hap_nonce(nonce, s->nonce++);
		mbedtls_chachapoly_encrypt_and_tag(&s->shk, n, nonce, p + 4, 8, p + 12, p + 12, p + 12 + n);
		memcpy(p + 12 + n + 16, nonce + 4, 8);
		n += 16 + 8;
	}
	if (s->encrypt && !s->ap2) {
		unsigned char iv[16];

		/* each packet on its own, from the same IV; a last part under 16 bytes stays as it is */
		memcpy(iv, s->iv, 16);
		mbedtls_aes_crypt_cbc(&s->aes, MBEDTLS_AES_ENCRYPT, n & ~15, iv, p + 12, p + 12);
	}
#endif
	s->hist_len[s->seq % HISTORY] = 12 + n;
	s->hist_seq[s->seq % HISTORY] = s->seq;
	sendto(s->audio, p, 12 + n, 0, (struct sockaddr *)&s->to_audio, sizeof(s->to_audio));
	s->seq++;
	s->ts += frames;
}

/* The frame the sender's clock is at now plays latency frames later: the sync
 * says latency - FIXED_LATENCY, and flag 7 has the receiver add FIXED_LATENCY
 * (below that, the whole latency without the flag). */
static void send_sync(struct stream *s, uint32_t head, int first)
{
	/* AirPlay 1: the receiver adds FIXED_LATENCY itself, so no less than that;
	 * AirPlay 2 was told the delay in its SETUP (latencyMin, latencyMax) */
	uint32_t lat = s->ap2 || latency >= FIXED_LATENCY ? latency : FIXED_LATENCY;
	unsigned char p[28];

	if (s->ptp) {
		/* PTP's: the frame playing now, the PTP time in ns, the frame sent now, our clock */
		int64_t t = now_ns();

		p[0] = first ? 0x90 : 0x80;
		p[1] = 0xd7;
		p[2] = 0;
		p[3] = 6;
		put32(p + 4, head - latency);
		put32(p + 8, (uint64_t)t >> 32);
		put32(p + 12, t);
		put32(p + 16, head);
		memcpy(p + 20, ptp_clock, 8);
		sendto(s->control, p, 28, 0, (struct sockaddr *)&s->to_control, sizeof(s->to_control));
		return;
	}
	p[0] = first ? 0x90 : 0x80;
	p[1] = 0xd4;
	p[2] = 0;
	/* 7: the receiver adds FIXED_LATENCY; under that (AirPlay 2 only) the
	 * whole delay, without it, so the difference never goes below 0 */
	p[3] = lat >= FIXED_LATENCY ? 7 : 0;
	put32(p + 4, head - (lat >= FIXED_LATENCY ? lat - FIXED_LATENCY : lat));
	put_ntp(p + 8, now_ns());
	put32(p + 16, head);
	sendto(s->control, p, 20, 0, (struct sockaddr *)&s->to_control, sizeof(s->to_control));
}

/* What arrives on the timing and control ports: clock questions, resend requests. */
static void serve(struct stream *s)
{
	unsigned char m[128], r[32 + PKT_MAX];
	struct sockaddr_in from;
	socklen_t fl = sizeof(from);
	int k;

	answer_timing(s->timing);
	while ((k = recvfrom(s->control, m, sizeof(m), MSG_DONTWAIT, (struct sockaddr *)&from, &fl)) >= 8) {
		uint16_t first = get16(m + 4), count = get16(m + 6);

		fl = sizeof(from);
		if (m[1] != 0xd5)
			continue;
		for (uint16_t i = 0; i < count && i < HISTORY; i++) {
			uint16_t seq = first + i;
			int h = seq % HISTORY;

			if (s->hist_seq[h] != seq || !s->hist_len[h])
				continue;
			r[0] = 0x80;
			r[1] = 0xd6;
			r[2] = 0;
			r[3] = 1;
			memcpy(r + 4, s->hist[h], s->hist_len[h]);
			sendto(s->control, r, 4 + s->hist_len[h], 0, (struct sockaddr *)&s->to_control,
			       sizeof(s->to_control));
		}
	}
}

#ifdef RAOP_CRYPTO
/* The AES key, encrypted for the receiver, and the IV: the SDP lines that announce them. */
static int crypto_lines(struct stream *s, char *out, size_t outn)
{
	mbedtls_entropy_context ent;
	mbedtls_ctr_drbg_context drbg;
	mbedtls_rsa_context rsa;
	mbedtls_mpi n, e;
	unsigned char enc[256], b64key[400], b64iv[40];
	size_t lk, li;
	int bad;

	mbedtls_entropy_init(&ent);
	mbedtls_ctr_drbg_init(&drbg);
	mbedtls_rsa_init(&rsa);
	mbedtls_mpi_init(&n);
	mbedtls_mpi_init(&e);
	mbedtls_rsa_set_padding(&rsa, MBEDTLS_RSA_PKCS_V21, MBEDTLS_MD_SHA1);
	bad = mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &ent, (const unsigned char *)"raop", 4) ||
	      mbedtls_ctr_drbg_random(&drbg, s->key, 16) || mbedtls_ctr_drbg_random(&drbg, s->iv, 16) ||
	      mbedtls_mpi_read_string(&n, 16, airport_n) || mbedtls_mpi_read_string(&e, 16, "10001") ||
	      mbedtls_rsa_import(&rsa, &n, NULL, NULL, NULL, &e) || mbedtls_rsa_complete(&rsa) ||
	      mbedtls_rsa_rsaes_oaep_encrypt(&rsa, mbedtls_ctr_drbg_random, &drbg, NULL, 0, 16, s->key, enc) ||
	      mbedtls_base64_encode(b64key, sizeof(b64key), &lk, enc, 256) ||
	      mbedtls_base64_encode(b64iv, sizeof(b64iv), &li, s->iv, 16);
	mbedtls_rsa_free(&rsa);
	mbedtls_mpi_free(&n);
	mbedtls_mpi_free(&e);
	mbedtls_ctr_drbg_free(&drbg);
	mbedtls_entropy_free(&ent);
	if (bad)
		return -1;
	/* RAOP wants base64 without its padding */
	while (lk && b64key[lk - 1] == '=')
		b64key[--lk] = 0;
	while (li && b64iv[li - 1] == '=')
		b64iv[--li] = 0;
	mbedtls_aes_init(&s->aes);
	mbedtls_aes_setkey_enc(&s->aes, s->key, 128);
	snprintf(out, outn, "a=rsaaeskey:%s\r\na=aesiv:%s\r\n", b64key, b64iv);
	return 0;
}
#endif

static void raop_close(struct session *x)
{
	if (x->r.fd >= 0) {
		request(&x->r, "TEARDOWN", NULL, NULL, NULL);
		close(x->r.fd);
	}
	if (x->ev >= 0)
		close(x->ev);
	x->ev = -1;
#ifdef RAOP_CRYPTO
	hap_free(&x->r.hap);
	hap_free(&x->ev_hap);
	if (x->s.ap2)
		mbedtls_chachapoly_free(&x->s.shk);
	x->s.ap2 = 0;
#endif
	if (x->s.ptp)
		ptp_stop();
	x->s.ptp = 0;
	if (x->s.audio >= 0)
		close(x->s.audio);
	if (x->s.control >= 0)
		close(x->s.control);
	if (x->s.timing >= 0)
		close(x->s.timing);
	x->r.fd = x->r.timing = x->s.audio = x->s.control = x->s.timing = -1;
}

static int raop_volume(struct session *x, double volume)
{
	char v[32];

	snprintf(v, sizeof(v), "volume: %.6f\r\n", volume);
	return request(&x->r, "SET_PARAMETER", NULL, "text/parameters", v) == 200 ? 0 : -1;
}

#ifdef RAOP_CRYPTO
/* The event channel: what the speaker asks on it gets a 200, as it wants an answer */
static void events(struct session *x)
{
	while (x->ev >= 0) {
		struct pollfd p = { x->ev, POLLIN, 0 };
		char *end;
		int k;

		if (x->ev_hap.taken == x->ev_hap.nplain && (poll(&p, 1, 0) != 1 || !p.revents))
			return;
		k = hap_read(x->ev, &x->ev_hap, x->ev_buf + x->ev_len, sizeof(x->ev_buf) - 1 - x->ev_len);
		if (k < 0) {
			close(x->ev);
			x->ev = -1;
			return;
		}
		x->ev_len += k;
		x->ev_buf[x->ev_len] = 0;
		while ((end = strstr(x->ev_buf, "\r\n\r\n"))) {
			const char *cs = header(x->ev_buf, "CSeq"), *cl = header(x->ev_buf, "Content-Length");
			int whole = (int)(end + 4 - x->ev_buf) + (cl ? atoi(cl) : 0), n;
			char a[128];

			if (whole > x->ev_len)
				break;
			n = snprintf(a, sizeof(a), "RTSP/1.0 200 OK\r\nContent-Length: 0\r\nAudio-Latency: 0\r\n"
				     "CSeq: %d\r\n\r\n", cs ? atoi(cs) : 0);
			hap_write(x->ev, &x->ev_hap, a, n);
			memmove(x->ev_buf, x->ev_buf + whole, x->ev_len - whole + 1);
			x->ev_len -= whole;
		}
		if (x->ev_len == (int)sizeof(x->ev_buf) - 1)
			x->ev_len = 0;		/* more than a request can be: dropped */
		if (!k)
			return;
	}
}

/* The two SETUPs of AirPlay 2 after pairing (pair-verify with the keys of
 * a pairing with a code, else transient): the session (its clock, the
 * event channel), then a realtime stream of PCM sealed with a key of ours.
 * 0, -3 when the speaker wants a code, -2 when it refuses, -1 when the
 * connection fails. */
static int ap2_setup(struct session *x, int tport, int cport)
{
	static struct bplist b;
	struct bpread rd;
	unsigned char K[64], key[32], u[128];
	char uuid[40];
	int keys[16], vals[16], n = 0, code, len, rc, stream, arr, prio, kn = 64;
	const unsigned char *body;
	int64_t ep, dp, cp;

	x->r.agent = "AirPlay/550.10";
	if (!peer_load(speaker_name, (char *)u, sizeof(u), key)) {
		/* paired with a code before: its keys, no code */
		kn = 32;
		if ((rc = pair_verify(&x->r, speaker_name, K)))
			return rc;
	} else {
		/* the pairing's sums ahead of a game's calls on core 0, which would
		 * double their time and lose more of the sound's start */
		prio = getpriority(PRIO_PROCESS, 0);
		setpriority(PRIO_PROCESS, 0, -10);
		rc = pair_transient(&x->r, K);
		setpriority(PRIO_PROCESS, 0, prio);
		if (rc)
			return rc;
	}
	if (hap_keys(&x->r.hap, K, kn, "Control-Salt", "Control-Write-Encryption-Key", "Control-Read-Encryption-Key") ||
	    urandom(u, sizeof(u)) || urandom(key, sizeof(key)))
		return -1;
	snprintf(uuid, sizeof(uuid), "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X",
		 u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7], u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]);
	/* as an iPhone says it: what receivers are known to take */
	bp_start(&b);
#define KV(k, v) (keys[n] = bp_str(&b, k), vals[n] = (v), n++)
	KV("deviceID", bp_str(&b, "8E:9A:1C:0D:5B:3F"));
	KV("sessionUUID", bp_str(&b, uuid));
	KV("timingPort", bp_int(&b, tport));
	KV("timingProtocol", bp_str(&b, "NTP"));
	KV("isMultiSelectAirPlay", bp_bool(&b, 1));
	KV("groupContainsGroupLeader", bp_bool(&b, 0));
	KV("macAddress", bp_str(&b, "8E:9A:1C:0D:5B:3F"));
	KV("model", bp_str(&b, "iPhone14,3"));
	KV("name", bp_str(&b, "WhyOS badge"));
	KV("osBuildVersion", bp_str(&b, "20F66"));
	KV("osName", bp_str(&b, "iPhone OS"));
	KV("osVersion", bp_str(&b, "16.5"));
	KV("senderSupportsRelay", bp_bool(&b, 0));
	KV("sourceVersion", bp_str(&b, "690.7.1"));
	KV("statsCollectionEnabled", bp_bool(&b, 0));
	len = bp_end(&b, bp_dict(&b, keys, vals, n));
	code = len < 0 ? -1 : request_to(&x->r, "SETUP", NULL, NULL, "application/x-apple-binary-plist", b.b, len);
	if (code != 200) {
		fprintf(stderr, "raopsend: %s: SETUP: %d\n", x->r.remote, code);
		return code < 0 ? -1 : -2;
	}
	body = reply_body(&x->r, &len);
	/* timingPort 0: it asks no NTP clock questions, but follows a PTP master (a HomePod) */
	if (body && !bpr_init(&rd, body, len) && !bpr_int(&rd, bpr_key(&rd, rd.top, "timingPort"))) {
		if (ptp_start(&x->s.to_audio))
			return -1;
		x->s.ptp = 1;
	}
	if (body && !bpr_init(&rd, body, len) && (ep = bpr_int(&rd, bpr_key(&rd, rd.top, "eventPort"))) > 0 &&
	    ep < 65536) {
		struct sockaddr_in a = x->s.to_audio;

		a.sin_port = htons((uint16_t)ep);
		x->ev = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
		if (x->ev < 0 || connect(x->ev, (struct sockaddr *)&a, sizeof(a)) ||
		    hap_keys(&x->ev_hap, K, kn, "Events-Salt", "Events-Read-Encryption-Key", "Events-Write-Encryption-Key")) {
			fprintf(stderr, "raopsend: %s: no event channel\n", x->r.remote);
			if (x->ev >= 0)
				close(x->ev);
			x->ev = -1;
		}
	}
	/* the stream: 44.1 kHz 16-bit stereo ALAC (audioFormat 0x40000), a packet
	 * of FRAMES; a Sonos takes PCM (0x800, ct 1) but plays nothing */
	n = 0;
	bp_start(&b);
	KV("audioFormat", bp_int(&b, 0x40000));
	KV("audioMode", bp_str(&b, "default"));
	KV("controlPort", bp_int(&b, cport));
	KV("ct", bp_int(&b, 2));
	KV("isMedia", bp_bool(&b, 1));
	/* the delay asked for (-l), as both ends of the range: with a range up
	 * to 2 s, an Apple TV takes its top and plays 2 s behind */
	KV("latencyMax", bp_int(&b, latency));
	KV("latencyMin", bp_int(&b, latency));
	KV("shk", bp_obj(&b, 0x40, key, sizeof(key)));
	KV("spf", bp_int(&b, FRAMES));
	KV("sr", bp_int(&b, RATE));
	KV("type", bp_int(&b, 0x60));
	KV("supportsDynamicStreamID", bp_bool(&b, 0));
	KV("streamConnectionID", bp_int(&b, x->s.ssrc));
	stream = bp_dict(&b, keys, vals, n);
	{
		unsigned char ref = stream;

		arr = bp_obj(&b, 0xa0, &ref, 1);
	}
	n = 0;
	KV("streams", arr);
#undef KV
	len = bp_end(&b, bp_dict(&b, keys, vals, n));
	code = len < 0 ? -1 : request_to(&x->r, "SETUP", NULL, NULL, "application/x-apple-binary-plist", b.b, len);
	body = reply_body(&x->r, &len);
	if (code != 200 || !body || bpr_init(&rd, body, len) ||
	    (dp = bpr_int(&rd, bpr_key(&rd, bpr_first(&rd, bpr_key(&rd, rd.top, "streams")), "dataPort"))) <= 0 ||
	    (cp = bpr_int(&rd, bpr_key(&rd, bpr_first(&rd, bpr_key(&rd, rd.top, "streams")), "controlPort"))) <= 0 ||
	    dp > 65535 || cp > 65535) {
		fprintf(stderr, "raopsend: %s: SETUP of the stream: %d\n", x->r.remote, code);
		return code < 0 ? -1 : -2;
	}
	x->s.to_audio.sin_port = htons((uint16_t)dp);
	x->s.to_control.sin_port = htons((uint16_t)cp);
	mbedtls_chachapoly_init(&x->s.shk);
	mbedtls_chachapoly_setkey(&x->s.shk, key);
	x->s.nonce = 0;
	x->s.ap2 = 1;
	x->next_feedback = now_ns() + 2000000000LL;
	return 0;
}
#endif

/* The RTSP connection to HOST, the session cleared: 0, or -1 */
static int rtsp_connect(struct session *x, const char *host, int port, void (*waiting)(void))
{
	struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *ai;
	struct sockaddr_in local;
	socklen_t ln = sizeof(local);
	char portstr[8];

	memset(x, 0, sizeof(*x));
	x->r.fd = x->r.timing = x->s.audio = x->s.control = x->s.timing = x->ev = -1;
	x->r.waiting = waiting;
	snprintf(portstr, sizeof(portstr), "%d", port);
	if (getaddrinfo(host, portstr, &hints, &ai)) {
		fprintf(stderr, "raopsend: %s: unknown host\n", host);
		return -1;
	}
	x->r.fd = socket(AF_INET, SOCK_STREAM, 0);
	if (x->r.fd < 0 || connect(x->r.fd, ai->ai_addr, ai->ai_addrlen)) {
		fprintf(stderr, "raopsend: %s port %d: %s\n", host, port, strerror(errno));
		freeaddrinfo(ai);
		raop_close(x);
		return -1;
	}
	x->s.to_audio = x->s.to_control = *(struct sockaddr_in *)ai->ai_addr;
	freeaddrinfo(ai);
	getsockname(x->r.fd, (struct sockaddr *)&local, &ln);
	inet_ntop(AF_INET, &local.sin_addr, x->r.local, sizeof(x->r.local));
	inet_ntop(AF_INET, &x->s.to_audio.sin_addr, x->r.remote, sizeof(x->r.remote));
	x->s.ssrc = rand();
	x->s.seq = rand();
	x->s.ts = x->ts0 = rand();
	snprintf(x->r.url, sizeof(x->r.url), "rtsp://%s/%u", x->r.local, (unsigned)rand());
	return 0;
}

/* RTSP to HOST until it records: 0, or with the reason on standard error
 * -2 when the speaker refuses (a password, pairing it wants), else -1.
 * ap2: AirPlay 2 with transient pairing, as speakers want that announce
 * its features (a Sonos); else AirPlay 1. waiting, if not NULL, is called
 * while a reply is awaited. */
static int raop_open(struct session *x, const char *host, int port, int encrypt, double volume,
		     void (*waiting)(void), int ap2)
{
	char sdp[1536], crypto[600] = "", extra[256];
	const char *sess, *t;
	int cport, tport, aport, code, rc = -1;

	if (rtsp_connect(x, host, port, waiting))
		return -1;
	x->s.encrypt = encrypt;
#ifdef RAOP_CRYPTO
	if (encrypt && crypto_lines(&x->s, crypto, sizeof(crypto))) {
		fprintf(stderr, "raopsend: no encryption key\n");
		raop_close(x);
		return -1;
	}
#endif
	if ((x->s.control = udp_socket(&cport)) < 0 || (x->s.timing = udp_socket(&tport)) < 0 ||
	    (x->s.audio = udp_socket(&aport)) < 0) {
		perror("raopsend: socket");
		raop_close(x);
		return -1;
	}
	x->r.timing = x->s.timing;
#ifdef RAOP_CRYPTO
	if (ap2) {
		if ((rc = ap2_setup(x, tport, cport)))
			goto fail;
		goto record;
	}
#else
	(void)ap2;
#endif
	if ((code = request(&x->r, "OPTIONS", NULL, NULL, NULL)) != 200) {
		fprintf(stderr, "raopsend: %s: OPTIONS: %d\n", host, code);
		if (code == 401 || code == 403)
			rc = -2;
		goto fail;
	}
	snprintf(sdp, sizeof(sdp),
		 "v=0\r\no=iTunes %u 0 IN IP4 %s\r\ns=iTunes\r\nc=IN IP4 %s\r\nt=0 0\r\n"
		 "m=audio 0 RTP/AVP 96\r\na=rtpmap:96 AppleLossless\r\n"
		 "a=fmtp:96 %d 0 16 40 10 14 2 255 0 0 %d\r\n%s",
		 (unsigned)rand(), x->r.local, x->r.remote, FRAMES, RATE, crypto);
	if ((code = request(&x->r, "ANNOUNCE", NULL, "application/sdp", sdp)) != 200) {
		fprintf(stderr, "raopsend: %s: ANNOUNCE: %d%s\n", host, code,
			code == 401 ? " (it wants a password)" : code == 403 ? " (it wants pairing)" : "");
		if (code == 401 || code == 403)
			rc = -2;
		goto fail;
	}
	snprintf(extra, sizeof(extra),
		 "Transport: RTP/AVP/UDP;unicast;interleaved=0-1;mode=record;control_port=%d;timing_port=%d\r\n",
		 cport, tport);
	code = request(&x->r, "SETUP", extra, NULL, NULL);
	sess = header(x->r.reply, "Session");
	t = header(x->r.reply, "Transport");
	if (code != 200 || !sess || !transport_port(t, "server_port=")) {
		fprintf(stderr, "raopsend: %s: SETUP: %d\n", host, code);
		goto fail;
	}
	snprintf(x->r.session, sizeof(x->r.session), "%.*s", (int)strcspn(sess, ";\r\n"), sess);
	x->s.to_audio.sin_port = htons(transport_port(t, "server_port="));
	x->s.to_control.sin_port = htons(transport_port(t, "control_port="));
record:
	snprintf(extra, sizeof(extra), "Range: npt=0-\r\nRTP-Info: seq=%u;rtptime=%u\r\n", x->s.seq, x->s.ts);
	if ((code = request(&x->r, "RECORD", extra, NULL, NULL)) != 200) {
		fprintf(stderr, "raopsend: %s: RECORD: %d\n", host, code);
		rc = code == 401 || code == 403 ? -2 : -1;
		goto fail;
	}
	raop_volume(x, volume);
	x->first = 1;
	x->lost = 0;
	x->t0 = x->next_sync = now_ns();
	if (!x->s.ap2)
		x->next_feedback = x->t0 + KEEPALIVE_NS;
	return 0;
fail:
	raop_close(x);
	return rc;
}

/* AirPlay 2 when ap2 (the speaker's features say so), else 1, and 2 after
 * all when a speaker refuses 1: 0, -2 refused, -1 out of reach */
static int raop_connect(struct session *x, const char *host, int port, int encrypt, double volume,
			void (*waiting)(void), int ap2)
{
	int rc = raop_open(x, host, port, encrypt, volume, waiting, ap2);

#ifdef RAOP_CRYPTO
	if (rc == -2 && !ap2 && !stop)
		rc = raop_open(x, host, port, encrypt, volume, waiting, 1);
#endif
	return rc;
}

/*
 * Sync once a second, and answer the receiver. A request every so often
 * says whether the speaker still has the session: AirPlay 2 speakers end
 * one that says nothing for a while (POST /feedback, 2 s), and either kind
 * drops it when the network was gone for longer than its delay (a Wi-Fi
 * roam of the badge's takes about 11 s). No answer in 5 s, or a refusal:
 * x->lost, and the caller connects again, a new session.
 */
static void raop_tick(struct session *x)
{
	int code;

	if (x->lost)
		return;
	if (now_ns() >= x->next_sync) {
		send_sync(&x->s, x->ts0 + (uint32_t)((now_ns() - x->t0) * RATE / 1000000000), x->first);
		x->next_sync += 1000000000;
	}
	serve(&x->s);
#ifdef RAOP_CRYPTO
	if (x->s.ap2)
		events(x);
#endif
	ptp_tick();
	if (now_ns() < x->next_feedback)
		return;
#ifdef RAOP_CRYPTO
	if (x->s.ap2) {
		x->next_feedback = now_ns() + 2000000000LL;
		code = request_to(&x->r, "POST", "/feedback", NULL, NULL, NULL, 0);
	} else
#endif
	{
		x->next_feedback = now_ns() + KEEPALIVE_NS;
		code = request(&x->r, "OPTIONS", NULL, NULL, NULL);
	}
	if (code < 0 || code >= 400) {
		fprintf(stderr, "raopsend: %s: the session is gone (%d)\n", x->r.remote, code);
		x->lost = 1;
	}
}

/* 44.1 kHz stereo frames: sent a packet at a time, the rest kept for the next call. */
static void raop_frames(struct session *x, const int16_t *pcm, unsigned int frames)
{
	while (frames) {
		unsigned int n = FRAMES - x->npend < frames ? FRAMES - x->npend : frames;

		memcpy(x->pend + x->npend * 2, pcm, n * 4);
		x->npend += n;
		pcm += n * 2;
		frames -= n;
		if (x->npend == FRAMES) {
			raop_tick(x);
			if (x->lost) {		/* the caller connects again */
				x->npend = 0;
				return;
			}
			send_packet(&x->s, x->pend, FRAMES, x->first);
			x->first = 0;
			x->npend = 0;
		}
	}
}

/* Until the receiver has played what was sent: the latency and a little. */
static void raop_drain(struct session *x)
{
	if (x->npend) {
		send_packet(&x->s, x->pend, x->npend, x->first);
		x->npend = 0;
	}
	for (int64_t end = now_ns() + (int64_t)latency * 1000000000 / RATE + 300000000LL;
	     now_ns() < end && !stop;) {
		struct pollfd p[2] = { { x->s.timing, POLLIN, 0 }, { x->s.control, POLLIN, 0 } };

		poll(p, 2, 100);
		raop_tick(x);
	}
}

/* WAV: to the start of 16-bit stereo 44.1 kHz data; its length, or -1 */
static long wav_open(FILE *f)
{
	unsigned char h[12], c[8], fmt[16];
	int have_fmt = 0;

	if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4))
		return -1;
	while (fread(c, 1, 8, f) == 8) {
		long len = c[4] | c[5] << 8 | c[6] << 16 | (long)c[7] << 24;

		if (!memcmp(c, "fmt ", 4) && len >= 16) {
			if (fread(fmt, 1, 16, f) != 16 || fseek(f, len - 16 + (len & 1), SEEK_CUR))
				return -1;
			have_fmt = 1;
			if ((fmt[0] | fmt[1] << 8) != 1 || (fmt[2] | fmt[3] << 8) != 2 ||
			    (fmt[4] | fmt[5] << 8 | fmt[6] << 16) != RATE || (fmt[14] | fmt[15] << 8) != 16) {
				fprintf(stderr, "raopsend: only 16-bit stereo PCM at 44.1 kHz\n");
				return -1;
			}
		} else if (!memcmp(c, "data", 4)) {
			return have_fmt ? len : -1;
		} else if (fseek(f, len + (len & 1), SEEK_CUR)) {
			return -1;
		}
	}
	return -1;
}

/* The one session, a file's or the loopback's: its packets kept for resending take 180 KB */
static struct session sess;

static int play(const char *host, int port, int encrypt, double volume, const char *file, int ap2)
{
	long left = -1;
	FILE *in = strcmp(file, "-") ? fopen(file, "rb") : stdin;
	int16_t pcm[FRAMES * 2];

	if (!in)
		return perror(file), 1;
	if (in != stdin && (left = wav_open(in)) < 0) {
		fprintf(stderr, "raopsend: %s: not a WAV file raopsend can play\n", file);
		return 1;
	}
	if (raop_connect(&sess, host, port, encrypt, volume, NULL, ap2))
		return 1;
	while (!stop) {
		/* send a packet when its time comes, LEAD_NS early */
		int64_t due = sess.t0 + (int64_t)(uint32_t)(sess.s.ts - sess.ts0) * 1000000000 / RATE - LEAD_NS;
		size_t want = FRAMES * 4, got;

		raop_tick(&sess);
		if (now_ns() < due) {
			struct pollfd p[2] = { { sess.s.timing, POLLIN, 0 }, { sess.s.control, POLLIN, 0 } };
			int64_t wait = (due - now_ns()) / 1000000;

			poll(p, 2, wait > 0 ? (wait < 1000 ? (int)wait : 1000) : 0);
			continue;
		}
		if (left >= 0 && (long)want > left)
			want = left & ~3L;
		got = want ? fread(pcm, 1, want, in) : 0;
		if (got < 4)
			break;
		if (left >= 0)
			left -= got;
		raop_frames(&sess, pcm, got / 4);
	}
	raop_drain(&sess);
	raop_close(&sess);
	return 0;
}

/* --- for sysui: what a speaker needs, and pairing with a code --- */

/* path gets one line, written whole */
static void state_file(const char *path, const char *s)
{
	char tmp[64], line[32];
	int fd, n = snprintf(line, sizeof(line), "%s\n", s);

	snprintf(tmp, sizeof(tmp), "%s.new", path);
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0)
		return;
	if (write(fd, line, n) == n)
		rename(tmp, path);
	close(fd);
}

/*
 * -c: whether the speaker takes the badge, without playing anything. One
 * line on standard output: ready, needs_code, refused owner (403: only its
 * owner's devices, a Mac on "Current User"), refused password (401),
 * refused (anything else it says no with) or unreachable. AirPlay 1 asks
 * OPTIONS. AirPlay 2 (-2) pairs first, as Apple's senders do (an Apple TV
 * answers OPTIONS with 403 to a sender that has not paired): pair-verify
 * with the keys of an earlier pairing with a code, else transient pairing,
 * except for a speaker that says it wants a code (-K): that one is not
 * asked anything that would put a code on its screen; whether it refuses
 * the badge altogether shows when raopsend -P asks it for a code.
 */
static int probe(const char *host, int port, int ap2, int wants_code)
{
	const char *word = "unreachable";
	int code;

	if (rtsp_connect(&sess, host, port, NULL))
		goto out;
	if (!ap2) {
		code = request(&sess.r, "OPTIONS", NULL, NULL, NULL);
		word = code < 0 ? "unreachable" : code == 403 ? "refused owner" :
		       code == 401 ? "refused password" : code != 200 ? "refused" : "ready";
		goto out;
	}
	sess.r.agent = "AirPlay/550.10";
	(void)code;
#ifdef RAOP_CRYPTO
	unsigned char K[64], ltpk[32];
	char id[128];
	int rc;

	if (!peer_load(speaker_name, id, sizeof(id), ltpk)) {
		rc = pair_verify(&sess.r, speaker_name, K);
		word = !rc ? "ready" : rc == -3 ? "needs_code" : "unreachable";
		if (rc == -3)
			peer_forget(speaker_name);	/* it no longer knows the badge */
	} else if (wants_code) {
		word = "needs_code";
	} else {
		rc = pair_transient(&sess.r, K);
		word = !rc ? "ready" : rc == -2 ? "refused" : "unreachable";
	}
#endif
out:
	if (sess.r.fd >= 0)
		close(sess.r.fd);
	printf("%s\n", word);
	return strcmp(word, "ready") ? 1 : 0;
}

#ifdef RAOP_CRYPTO
#define PAIR_STATE	"/run/airplay.pair"
#define PAIR_CODE	"/run/airplay.code"
#define CODE_WAIT_S	300

/*
 * -P: pairing with a code, for sysui. Each round connects, has the speaker
 * show a code (POST /pair-pin-start) and waits for it on the FIFO
 * PAIR_CODE: a line of digits, or "cancel". PAIR_STATE says wait (a code
 * is showing), checking, wrong (it was wrong: the speaker shows a new one,
 * and the next round waits for that), paired (the keys are kept under -n's
 * name), refused ("refused owner": it shows no code at all), failed or
 * cancelled; the last four end it.
 */
static int pair_code(const char *host, int port)
{
	static struct srp j;
	char line[32];
	int fd, len = 0, rc = -1, wrong = 0;

	unlink(PAIR_CODE);
	if (mkfifo(PAIR_CODE, 0600) || (fd = open(PAIR_CODE, O_RDWR | O_NONBLOCK | O_CLOEXEC)) < 0) {
		state_file(PAIR_STATE, "failed");
		return 1;
	}
	for (;;) {
		int64_t until = now_ns() + (int64_t)CODE_WAIT_S * 1000000000;
		char *nl = NULL;

		if (rtsp_connect(&sess, host, port, NULL)) {
			state_file(PAIR_STATE, "failed");
			break;
		}
		sess.r.agent = "AirPlay/550.10";
		if ((rc = pin_start(&sess.r, &j))) {
			state_file(PAIR_STATE, rc == -4 ? "refused owner" : rc == -2 ? "refused" : "failed");
			break;
		}
		state_file(PAIR_STATE, wrong ? "wrong" : "wait");
		/* the code, while the speaker shows it */
		while (!stop && now_ns() < until && !nl) {
			struct pollfd p = { fd, POLLIN, 0 };
			int k;

			if (poll(&p, 1, 500) == 1 && (k = read(fd, line + len, sizeof(line) - 1 - len)) > 0) {
				len += k;
				line[len] = 0;
				nl = strchr(line, '\n');
				if (!nl && len == (int)sizeof(line) - 1)
					len = 0;
			}
		}
		if (!nl) {
			state_file(PAIR_STATE, stop ? "cancelled" : "failed");
			break;
		}
		*nl = 0;
		len = 0;
		if (!strcmp(line, "cancel")) {
			state_file(PAIR_STATE, "cancelled");
			break;
		}
		if (strspn(line, "0123456789") != strlen(line) || strlen(line) < 4 || strlen(line) > 8) {
			wrong = 1;
			close(sess.r.fd);
			sess.r.fd = -1;
			continue;
		}
		state_file(PAIR_STATE, "checking");
		rc = pin_finish(&sess.r, &j, line, speaker_name);
		close(sess.r.fd);
		sess.r.fd = -1;
		if (!rc) {
			state_file(PAIR_STATE, "paired");
			break;
		}
		if (rc != -3) {
			state_file(PAIR_STATE, rc == -2 ? "refused" : "failed");
			break;
		}
		wrong = 1;
	}
	if (sess.r.fd >= 0)
		close(sess.r.fd);
	close(fd);
	unlink(PAIR_CODE);
	return rc ? 1 : 0;
}
#endif

/* --- the loopback: what apps play --- */

#define LOOP_CARD	1
#define IDLE_NS		10000000000LL	/* no app this long: the session ends */
#define RETRY_NS	5000000000LL
#define CAPTURE_FRAMES	FRAMES		/* a period of the capture: a packet's worth at 44.1 kHz */
#define CAPTURE_PERIODS	46		/* 0.37 s, longer than a slow connect: 63 KB, in the kernel's 64 */
#define FIFO_FRAMES	RATE		/* waiting to be sent, at most: 1 s; a connect can take most of it */
#define CATCH_UP_NS	50000000LL	/* behind the clock by more: silence fills it */

/* A control of the loopback's capture end, about the app playing into it; -1 if unreadable. */
static long loop_control(int ctl, const char *name)
{
	struct snd_ctl_elem_value v;

	memset(&v, 0, sizeof(v));
	v.id.iface = SNDRV_CTL_ELEM_IFACE_PCM;
	v.id.device = 1;
	v.id.subdevice = 0;
	snprintf((char *)v.id.name, sizeof(v.id.name), "%s", name);
	if (ioctl(ctl, SNDRV_CTL_IOCTL_ELEM_READ, &v))
		return -1;
	return v.value.integer.value[0];
}

static void state(const char *s)
{
	static char last[16];
	char line[20];
	int fd, n;

	if (!strcmp(last, s))
		return;
	snprintf(last, sizeof(last), "%s", s);
	n = snprintf(line, sizeof(line), "%s\n", s);
	fd = open("/run/airplay.state.new", O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return;
	if (write(fd, line, n) == n)
		rename("/run/airplay.state.new", "/run/airplay.state");
	close(fd);
}

/* /run/airplay.volume when it changed since *when, else the volume as it was */
static double volume_file(double v, time_t *when)
{
	struct stat st;
	char b[32] = "";
	FILE *f;

	if (stat("/run/airplay.volume", &st) || st.st_mtime == *when)
		return v;
	*when = st.st_mtime;
	f = fopen("/run/airplay.volume", "r");
	if (f) {
		if (fgets(b, sizeof(b), f) && (atof(b) <= 0 && (atof(b) >= -30 || atof(b) == -144)))
			v = atof(b);
		fclose(f);
	}
	return v;
}

/* In: frames at rate, channels 1 or 2. Out: 44.1 kHz stereo, by straight lines between samples. */
struct resampler {
	unsigned int rate;
	uint64_t pos;			/* where the next output frame is, in 1/2^32 input frames */
	int16_t last[2];
};

static unsigned int resample(struct resampler *rs, const int16_t *in, unsigned int frames, int channels,
			     int16_t *out, unsigned int max)
{
	uint64_t step = ((uint64_t)rs->rate << 32) / RATE;
	unsigned int n = 0;

	if (rs->rate == RATE && channels == 2) {
		n = frames < max ? frames : max;
		memcpy(out, in, n * 4);
		if (n)
			memcpy(rs->last, in + (n - 1) * 2, 4);
		return n;
	}
	/* frame -1 is the last of the previous call */
	while (n < max) {
		uint64_t i = rs->pos >> 32;
		uint32_t f = (uint32_t)rs->pos;

		if (i >= frames)
			break;
		for (int c = 0; c < 2; c++) {
			int a = i ? in[(i - 1) * channels + (channels == 2 ? c : 0)] : rs->last[c];
			int b = in[i * channels + (channels == 2 ? c : 0)];

			out[n * 2 + c] = a + (int)(((int64_t)(b - a) * f) >> 32);
		}
		n++;
		rs->pos += step;
	}
	rs->pos -= (uint64_t)frames << 32;
	for (int c = 0; c < 2; c++)
		rs->last[c] = in[(frames - 1) * channels + (channels == 2 ? c : 0)];
	return n;
}

/*
 * The loopback's capture end opens when an app starts to play (the card
 * says so on its control device) in that app's format, and closes when it
 * stops: an open capture would hold the next app to its format. What the
 * app plays meanwhile is lost, about 10 ms.
 */
static struct pcm *pcm;
static struct resampler rs;
static int channels = 2;
static long cap_rate;
static int16_t in[CAPTURE_FRAMES * 2], out[CAPTURE_FRAMES * 6 * 2 + 16];

/* What waits to be sent, as 44.1 kHz stereo: what played while connecting, then the rest */
static int16_t fifo[FIFO_FRAMES * 2];
static unsigned int fifo_head, fifo_count;
static int filling;			/* while connected or connecting: else what is read goes */

static void fifo_put(const int16_t *pcm16, unsigned int frames)
{
	/* full: the oldest go, so a connect that takes long loses the start of
	 * the sound, not a piece of its middle */
	if (frames > FIFO_FRAMES) {
		pcm16 += (frames - FIFO_FRAMES) * 2;
		frames = FIFO_FRAMES;
	}
	if (fifo_count + frames > FIFO_FRAMES) {
		unsigned int drop = fifo_count + frames - FIFO_FRAMES;

		fifo_head = (fifo_head + drop) % FIFO_FRAMES;
		fifo_count -= drop;
	}
	while (frames && fifo_count < FIFO_FRAMES) {
		unsigned int at = (fifo_head + fifo_count) % FIFO_FRAMES;
		unsigned int n = FIFO_FRAMES - at < frames ? FIFO_FRAMES - at : frames;

		if (n > FIFO_FRAMES - fifo_count)
			n = FIFO_FRAMES - fifo_count;
		memcpy(fifo + at * 2, pcm16, n * 4);
		fifo_count += n;
		pcm16 += n * 2;
		frames -= n;
	}
}

static void fifo_send(struct session *x, unsigned int frames)
{
	if (frames > fifo_count)
		frames = fifo_count;
	while (frames) {
		unsigned int n = FIFO_FRAMES - fifo_head < frames ? FIFO_FRAMES - fifo_head : frames;

		raop_frames(x, fifo + fifo_head * 2, n);
		fifo_head = (fifo_head + n) % FIFO_FRAMES;
		fifo_count -= n;
		frames -= n;
	}
}

/* Whether the app's format is one raopsend sends: 16-bit, one or two channels, 8 to 48 kHz */
static int sendable(int ctl)
{
	long rate = loop_control(ctl, "PCM Slave Rate"), ch = loop_control(ctl, "PCM Slave Channels");

	return loop_control(ctl, "PCM Slave Format") == SNDRV_PCM_FORMAT_S16_LE && (ch == 1 || ch == 2) &&
	       rate >= 8000 && rate <= 48000;
}

/* The capture, in the format of the app that plays; NULL if it will not open. */
static struct pcm *capture_open(int ctl)
{
	long rate = loop_control(ctl, "PCM Slave Rate"), ch = loop_control(ctl, "PCM Slave Channels");
	struct pcm_config c = { .format = PCM_FORMAT_S16_LE, .period_size = CAPTURE_FRAMES,
				.period_count = CAPTURE_PERIODS };
	struct pcm *p;

	if (!sendable(ctl))	/* not ours to send: until that app is done */
		return NULL;
	c.rate = rate;
	c.channels = ch;
	p = pcm_open(LOOP_CARD, 1, PCM_IN, &c);
	if (!pcm_is_ready(p)) {
		pcm_close(p);
		return NULL;
	}
	pcm_start(p);
	cap_rate = rate;
	channels = ch;
	rs.rate = rate;
	rs.pos = 0;
	memset(rs.last, 0, sizeof(rs.last));
	return p;
}

/* What the capture has: into the queue while there is a session. Frames read, or -1. */
static int capture_read(int ms)
{
	int r, k;

	if (pcm_wait(pcm, ms) <= 0)
		return 0;
	r = pcm_readi(pcm, in, CAPTURE_FRAMES);
	if (r <= 0)
		return r < 0 ? -1 : 0;
	k = resample(&rs, in, r, channels, out, sizeof(out) / 4);
	if (filling)
		fifo_put(out, k);
	return r;
}

/* While a request waits for the receiver: keep reading, into the queue */
static void keep_reading(void)
{
	while (pcm && capture_read(0) > 0)
		;
}

static int loopback(const char *host, int port, int encrypt, double volume, int ap2)
{
	static const int16_t silence[FRAMES * 2];
	char path[32];
	int ctl;
	int64_t last_sound = 0, retry = 0;
	time_t vol_time = 0;

	sess.r.fd = sess.r.timing = sess.s.audio = sess.s.control = sess.s.timing = sess.ev = -1;
	snprintf(path, sizeof(path), "/dev/snd/controlC%d", LOOP_CARD);
	ctl = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (ctl < 0)
		return perror(path), 1;
	{
		int on = 1;

		ioctl(ctl, SNDRV_CTL_IOCTL_SUBSCRIBE_EVENTS, &on);
	}
	state("idle");
	volume = volume_file(volume, &vol_time);
	while (!stop) {
		long active = loop_control(ctl, "PCM Slave Active");
		double v;
		int r;

		if (!pcm && active == 1 && !(pcm = capture_open(ctl))) {
			usleep(200000);
			continue;
		}
		if (pcm && active != 1) {
			/* the app is done: what it played last is still in the buffer */
			while (capture_read(0) > 0)
				;
			pcm_close(pcm);
			pcm = NULL;
		}
		if (pcm) {
			r = capture_read(sess.r.fd >= 0 ? 20 : 100);
		} else {
			/* the card says when an app starts */
			struct pollfd p = { ctl, POLLIN, 0 };
			struct snd_ctl_event ev;

			r = 0;
			if (poll(&p, 1, sess.r.fd >= 0 ? 5 : 100) == 1)
				while (read(ctl, &ev, sizeof(ev)) > 0)
					;
		}
		if (r < 0) {
			pcm_close(pcm);
			pcm = NULL;
			continue;
		}
		if (active == 1)
			last_sound = now_ns();
		if (active == 1 && sess.r.fd < 0 && now_ns() >= retry) {
			int rc;

			/* what plays while connecting waits in the queue: this session is that much later */
			state("connecting");
			fifo_head = fifo_count = 0;
			filling = 1;
			rc = raop_connect(&sess, host, port, encrypt, volume, keep_reading, ap2);
			if (rc == -2 || rc == -3) {
				/* it says no (a password, pairing it wants) or wants a code: asking
				 * again changes nothing */
				state(rc == -3 ? "needs_code" : "refused");
				retry = INT64_MAX;
				filling = 0;
			} else if (rc) {
				state("unreachable");
				retry = now_ns() + RETRY_NS;
				filling = 0;
			} else {
				state("connected");
				last_sound = now_ns();
				/*
				 * What waited while connecting (pairing takes up to 2 s) would
				 * stay that much behind for the whole session. Under a second's
				 * delay (a game) only its last two packets go on; from a
				 * second on (music) all of it, so nothing of the start is lost.
				 */
				if (latency < RATE && fifo_count > 2 * FRAMES) {
					unsigned int drop = fifo_count - 2 * FRAMES;

					fifo_head = (fifo_head + drop) % FIFO_FRAMES;
					fifo_count -= drop;
				}
			}
		}
		if (sess.r.fd < 0) {
			/* out of reach while no app plays: whether it is back shows at the
			 * next sound, so idle again, not out of reach for good */
			if (active != 1 && retry != INT64_MAX && now_ns() >= retry)
				state("idle");
			continue;
		}
		if ((v = volume_file(volume, &vol_time)) != volume) {
			volume = v;
			raop_volume(&sess, volume);
		}
		if (now_ns() - last_sound > IDLE_NS) {
			raop_close(&sess);
			filling = 0;
			state("idle");
			continue;
		}
		/* behind the clock (the capture opened again): silence, so the timeline goes on */
		if (!fifo_count) {
			int64_t due = sess.t0 + (int64_t)(uint32_t)(sess.s.ts - sess.ts0) * 1000000000 / RATE;

			while (now_ns() - due > CATCH_UP_NS) {
				raop_frames(&sess, silence, FRAMES);
				due += (int64_t)FRAMES * 1000000000 / RATE;
			}
		}
		/* what came, and one packet more of what waits: the queue empties without a burst */
		raop_tick(&sess);
		if (!sess.lost)
			fifo_send(&sess, (r > 0 ? (unsigned int)r * RATE / cap_rate : 0) + FRAMES);
		if (sess.lost) {
			/* gone (the network, or the speaker): a new session as soon as it answers */
			raop_close(&sess);
			filling = 0;
			state("unreachable");
			retry = now_ns() + 1000000000LL;
		}
	}
	if (pcm)
		pcm_close(pcm);
	if (sess.r.fd >= 0)
		raop_close(&sess);
	state("idle");
	return 0;
}

static void usage(void)
{
	fprintf(stderr, "usage: raopsend -b [SECONDS]\n"
			"       raopsend [-p PORT] [-e|-2] [-n NAME] [-v VOLUME] [-l MS] HOST FILE|-\n"
			"       raopsend -L [-p PORT] [-e|-2] [-n NAME] [-v VOLUME] [-l MS] HOST\n"
			"       raopsend -c [-p PORT] [-2] [-K] [-n NAME] HOST\n"
			"       raopsend -P -n NAME [-p PORT] HOST\n");
	exit(2);
}

int main(int argc, char **argv)
{
	int port = 5000, encrypt = 0, loop = 0, ms = LATENCY_MS, ap2 = 0, check = 0, pair = 0, wants_code = 0, c;
	double volume = -15;

	if (argc > 1 && !strcmp(argv[1], "-b"))
		return browse(argc > 2 ? atoi(argv[2]) : 3);
	while ((c = getopt(argc, argv, "p:ev:l:L2cPKn:")) != -1) {
		switch (c) {
		case '2': ap2 = 1; break;
		case 'c': check = 1; break;
		case 'P': pair = 1; break;
		case 'K': wants_code = 1; break;
		case 'n': speaker_name = optarg; break;
		case 'p': port = atoi(optarg); break;
		case 'e': encrypt = 1; break;
		case 'v': volume = atof(optarg); break;
		case 'l': ms = atoi(optarg); break;
		case 'L': loop = 1; break;
		default: usage();
		}
	}
	if (argc - optind != (loop || check || pair ? 1 : 2) || (pair && !speaker_name))
		usage();
#ifndef RAOP_CRYPTO
	if (encrypt || ap2 || pair) {
		fprintf(stderr, "raopsend: built without encryption (-e, -2, -P)\n");
		return 2;
	}
#endif
	if (volume > 0 || (volume < -30 && volume != -144)) {
		fprintf(stderr, "raopsend: volume is 0 to -30, or -144\n");
		return 2;
	}
	if (ms < 100 || ms > 4000) {
		fprintf(stderr, "raopsend: -l is 100 to 4000 ms\n");
		return 2;
	}
	latency = (uint32_t)ms * RATE / 1000;
	srand(now_ns() ^ getpid());
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGPIPE, SIG_IGN);
	if (check)
		return probe(argv[optind], port, ap2, wants_code);
#ifdef RAOP_CRYPTO
	if (pair)
		return pair_code(argv[optind], port);
#endif
	if (loop)
		return loopback(argv[optind], port, encrypt, volume, ap2);
	return play(argv[optind], port, encrypt, volume, argv[optind + 1], ap2);
}
