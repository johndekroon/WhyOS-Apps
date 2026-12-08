/* SPDX-License-Identifier: MIT */
/*
 * The packets BLEak shows (pkt.h). The live ring keeps records of a small
 * header and the packet's bytes in one circular buffer, the oldest dropped to
 * make room, unless they are to be kept: then a new packet that finds no
 * room is missed instead. A slot per number says where each starts. A pcapng is indexed
 * block by block, a little on each tick, and read back one block at a time.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pkt.h"

/* ---- the live ring ------------------------------------------------------------------------ */

static uint32_t arena_size = 256 * 1024;	/* the ring's bytes */
#define HEAD	12		/* us (8), len (2), in (1), 1 spare */

static uint8_t *arena;
static uint32_t slot[PKT_LIVE];		/* where record seq % PKT_LIVE starts */
static uint32_t first, end;		/* the numbers kept: [first, end) */
static uint32_t tail, used;		/* where the next record goes; bytes in use */
static int keeping;			/* nothing from keep_from on is dropped */
static uint32_t keep_from, missed;

static void put(uint32_t at, const void *p, uint32_t n)
{
	uint32_t k = arena_size - at % arena_size;

	at %= arena_size;
	if (k > n)
		k = n;
	memcpy(arena + at, p, k);
	memcpy(arena, (const uint8_t *)p + k, n - k);
}

static void get(uint32_t at, void *p, uint32_t n)
{
	uint32_t k = arena_size - at % arena_size;

	at %= arena_size;
	if (k > n)
		k = n;
	memcpy(p, arena + at, k);
	memcpy((uint8_t *)p + k, arena, n - k);
}

static uint32_t rec_size(uint32_t seq)
{
	uint8_t h[HEAD];

	get(slot[seq % PKT_LIVE], h, HEAD);
	return HEAD + (uint32_t)(h[8] | h[9] << 8);
}

void pkt_live_add(int in, const uint8_t *h4, int len, long long us)
{
	uint8_t h[HEAD];
	uint32_t need;

	if (!arena && !(arena = malloc(arena_size)))
		return;
	if (len > PKT_MAX)
		len = PKT_MAX;
	need = HEAD + (uint32_t)len;
	while (first < end && (arena_size - used < need || end - first == PKT_LIVE)) {
		if (keeping && first - keep_from < 0x80000000u) {	/* first >= keep_from */
			missed++;
			return;
		}
		used -= rec_size(first);
		first++;
	}
	memcpy(h, &us, 8);
	h[8] = (uint8_t)len;
	h[9] = (uint8_t)(len >> 8);
	h[10] = (uint8_t)!!in;
	h[11] = 0;
	slot[end % PKT_LIVE] = tail;
	put(tail, h, HEAD);
	put(tail + HEAD, h4, (uint32_t)len);
	tail = (tail + need) % arena_size;
	used += need;
	end++;
}

void pkt_live_keep(int on, uint32_t from)
{
	keeping = on;
	keep_from = from;
	if (!on)
		missed = 0;
}

uint32_t pkt_live_missed(void)
{
	return missed;
}

void pkt_live_size(uint32_t bytes)
{
	if (!arena && bytes >= 2 * (HEAD + PKT_MAX))
		arena_size = bytes;
}

uint32_t pkt_live_first(void)
{
	return first;
}

uint32_t pkt_live_end(void)
{
	return end;
}

int pkt_live_get(uint32_t seq, struct pkt *p)
{
	uint8_t h[HEAD];

	if (!arena || seq - first >= end - first)
		return -1;
	get(slot[seq % PKT_LIVE], h, HEAD);
	memcpy(&p->us, h, 8);
	p->len = (uint16_t)(h[8] | h[9] << 8);
	p->in = h[10];
	get(slot[seq % PKT_LIVE] + HEAD, p->h4, p->len);
	return 0;
}

void pkt_live_clear(void)
{
	first = end;
	used = 0;
	keeping = 0;
	missed = 0;
}

/* ---- a pcapng --------------------------------------------------------------------------------- */

static FILE *f;
static uint32_t *offs;
static int n_offs, cap_offs, swapped, at_end;
static long pos;

static uint32_t r32(const uint8_t *p)
{
	uint32_t v;

	memcpy(&v, p, 4);
	return swapped ? __builtin_bswap32(v) : v;
}

int pkt_file_open(const char *path)
{
	uint8_t shb[12];

	pkt_file_close();
	if (!(f = fopen(path, "rb")))
		return -1;
	if (fread(shb, 1, 12, f) != 12 || memcmp(shb, "\x0a\x0d\x0d\x0a", 4)) {
		pkt_file_close();
		return -1;
	}
	swapped = !memcmp(shb + 8, "\x1a\x2b\x3c\x4d", 4);	/* written big-endian */
	pos = (long)r32(shb + 4);
	return 0;
}

int pkt_file_index(int budget)
{
	uint8_t h[8];

	if (!f || at_end)
		return 1;
	if (fseek(f, pos, SEEK_SET)) {
		at_end = 1;
		return 1;
	}
	while (budget-- > 0) {
		uint32_t type, len;

		if (fread(h, 1, 8, f) != 8) {
			at_end = 1;	/* the end, or a block still being written */
			return 1;
		}
		type = r32(h);
		len = r32(h + 4);
		if (len < 12 || len % 4 || len > 1 << 20) {
			at_end = 1;
			return 1;
		}
		if (type == 6 && n_offs < PKT_FILE_MAX) {
			if (n_offs == cap_offs) {
				int c = cap_offs ? cap_offs * 2 : 4096;
				uint32_t *o = realloc(offs, (size_t)c * sizeof(*o));

				if (!o) {
					at_end = 1;
					return 1;
				}
				offs = o;
				cap_offs = c;
			}
			offs[n_offs++] = (uint32_t)pos;
		}
		pos += (long)len;
		if (fseek(f, pos, SEEK_SET)) {
			at_end = 1;
			return 1;
		}
	}
	return n_offs == PKT_FILE_MAX;
}

int pkt_file_count(void)
{
	return n_offs;
}

int pkt_file_get(int i, struct pkt *p)
{
	uint8_t h[32];
	uint32_t cap;

	if (!f || i < 0 || i >= n_offs || fseek(f, (long)offs[i], SEEK_SET) || fread(h, 1, 32, f) != 32)
		return -1;
	cap = r32(h + 20);
	p->us = (long long)((unsigned long long)r32(h + 12) << 32 | r32(h + 16));
	p->in = h[31] & 1;		/* the direction header, big-endian: 1 received */
	if (cap < 4)
		return -1;
	cap -= 4;
	if (cap > PKT_MAX)
		cap = PKT_MAX;
	p->len = (uint16_t)cap;
	return fread(p->h4, 1, cap, f) == cap ? 0 : -1;
}

void pkt_file_close(void)
{
	if (f)
		fclose(f);
	f = 0;
	free(offs);
	offs = 0;
	n_offs = cap_offs = at_end = 0;
	pos = 0;
}
