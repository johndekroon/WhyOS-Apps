// SPDX-License-Identifier: MIT
/* SDRunk's side of the radio: see engine.h. */
#define _GNU_SOURCE	/* memmem */
#include "engine.h"
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

/* what the reply in flight is */
enum { EX_NONE, EX_HELLO, EX_LINE, EX_SPEC_HEAD, EX_SPEC, EX_DATA_HEAD, EX_DATA, EX_SYNC };
#define REPLY_MS	4000	/* a reply that does not come by then: the radio went */
#define START_MS	20000	/* sdrd says ready or failed by then */
#define LOST_MS		2500	/* this quiet in a reply: it was lost (a new tuning calibrates first) */
#define SYNC_MS		1000	/* a SYNC unanswered this long is sent again: a run may have taken it as its stop */
#define SYNC_TRIES	4
#define IQ_TRIES	3	/* a lost or damaged I/Q burst: asked this often in all */
#define SPC_HEAD	28

static void say(struct engine *e, const char *a, const char *b)
{
	char line[96];
	size_t n = 0;

	for (const char *s = a; s && *s && n < sizeof(line) - 1; s++)
		line[n++] = *s;
	for (const char *s = b; s && *s && n < sizeof(line) - 1; s++)
		line[n++] = *s;
	line[n] = 0;
	if (e->log)
		e->log(e->ctx, line);
}

static void set_state(struct engine *e, int s)
{
	if (e->state == s)
		return;
	e->state = s;
	if (e->changed)
		e->changed(e->ctx);
}

static void fail(struct engine *e, const char *why)
{
	size_t n = strlen(why);

	if (n >= sizeof(e->why))
		n = sizeof(e->why) - 1;
	memcpy(e->why, why, n);
	e->why[n] = 0;
	say(e, "Radio: ", why);
	if (e->fd >= 0)
		close(e->fd);
	e->fd = -1;
	e->expect = EX_NONE;
	set_state(e, ENG_FAILED);
}

uint32_t eng_crc32(uint32_t crc, const uint8_t *p, int n)
{
	static uint32_t t[256];

	if (!t[1])
		for (uint32_t i = 0; i < 256; i++) {
			uint32_t c = i;

			for (int k = 0; k < 8; k++)
				c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
			t[i] = c;
		}
	crc = ~crc;
	while (n--)
		crc = t[(crc ^ *p++) & 255] ^ (crc >> 8);
	return ~crc;
}

int eng_rate_hz(int code)
{
	return code == 0 ? 80000000 : code == 1 ? 40000000 : code == 6 ? 16000000 : 0;
}

void eng_init(struct engine *e)
{
	memset(e, 0, sizeof(*e));
	e->fd = -1;
	e->gain_sent = -2;
	e->dc_sent = -1;
	e->fixed_gain = -1;
	e->bl[0] = e->bl[1] = e->bl_sent[0] = e->bl_sent[1] = -1;
	e->gain_max = 60;
	e->cfg.mhz[0] = 2442;
	e->cfg.n_tunings = 1;
	e->cfg.rate_code = 1;
	e->cfg.bins = 1024;
	e->cfg.gain = -1;
	e->cfg.dc = 1;
	e->cfg.run_ms = 300;
}

static void send_str(struct engine *e, const char *s)
{
	size_t n = strlen(s), done = 0;

	while (done < n && e->fd >= 0) {
		ssize_t w = write(e->fd, s + done, n - done);

		if (w > 0)
			done += w;
		else if (w < 0 && (errno == EAGAIN || errno == EINTR))
			continue;	/* commands are short: the socket has room */
		else
			fail(e, "sdrd went away");
	}
}

static char *add_int(char *p, int v)
{
	char d[12], *q = d + sizeof(d);

	*--q = 0;
	if (v < 0) {
		*p++ = '-';
		v = -v;
	}
	do
		*--q = '0' + v % 10;
	while (v /= 10);
	while (*q)
		*p++ = *q++;
	*p = 0;
	return p;
}

static void ask(struct engine *e, const char *cmd, int expect, uint32_t now_ms)
{
	char line[64], *p = line;

	while (*cmd)
		*p++ = *cmd++;
	*p++ = '\n';
	*p = 0;
	memcpy(e->last_cmd, line, p - line - 1 < (int)sizeof(e->last_cmd) - 1 ? p - line - 1 : sizeof(e->last_cmd) - 1);
	e->last_cmd[p - line - 1 < (int)sizeof(e->last_cmd) - 1 ? p - line - 1 : sizeof(e->last_cmd) - 1] = 0;
	send_str(e, line);
	e->expect = expect;
	e->asked_ms = now_ms;
}

int eng_start(struct engine *e, const char *path, uint32_t now_ms)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };

	if (e->fd >= 0)
		close(e->fd);
	e->in_n = 0;
	e->why[0] = 0;
	e->have_sent = 0;
	e->specms_sent = 0;
	e->lost = 0;
	e->sync_tries = 0;
	e->synced = 0;
	e->freq_mhz = 0;
	e->gain_sent = -2;
	e->dc_sent = -1;
	e->fixed_gain = -1;
	e->probing = 0;
	e->next = 0;
	e->bl_sent[0] = e->bl_sent[1] = -1;
	e->want_iq = 0;
	e->fd = socket(AF_UNIX, SOCK_STREAM, 0);
	strncpy(a.sun_path, path, sizeof(a.sun_path) - 1);
	if (e->fd < 0 || connect(e->fd, (struct sockaddr *)&a, sizeof(a))) {
		fail(e, "The radio service is not running.");
		return -1;
	}
	fcntl(e->fd, F_SETFL, fcntl(e->fd, F_GETFL) | O_NONBLOCK);
	e->expect = EX_HELLO;
	e->started_ms = e->asked_ms = e->last_rx_ms = now_ms;
	set_state(e, ENG_STARTING);
	return 0;
}

void eng_stop(struct engine *e)
{
	if (e->fd >= 0)
		close(e->fd);
	e->fd = -1;
	e->expect = EX_NONE;
	set_state(e, ENG_OFF);
}

void eng_configure(struct engine *e, const struct eng_cfg *cfg)
{
	int band_changed = cfg->fix_gain != e->cfg.fix_gain || cfg->n_tunings != e->cfg.n_tunings ||
			   memcmp(cfg->mhz, e->cfg.mhz, sizeof(cfg->mhz));

	e->cfg = *cfg;
	if (band_changed || cfg->gain >= 0) {
		e->fixed_gain = -1;	/* found again for the new tunings */
		e->probing = 0;
	}
	if (e->next >= cfg->n_tunings)
		e->next = 0;
}

void eng_ask_iq(struct engine *e)
{
	e->want_iq = 1;
	e->iq_tries = 0;
}

/* A burst lost on the line or damaged: asked again, twice; then the app
 * hears it came damaged. 32 KB over the UART is where an overrun hits. */
static void iq_again(struct engine *e)
{
	if (++e->iq_tries < IQ_TRIES) {
		e->want_iq = 1;
		return;
	}
	say(e, "The I/Q burst did not come whole three times", 0);
	if (e->iq_done)
		e->iq_done(e->ctx, 0, 0, 0, 0, 0);
}

void eng_backlight(struct engine *e, int display, int keyboard)
{
	e->bl[0] = display;
	e->bl[1] = keyboard;
}

/* ---- what comes back ------------------------------------------------------ */

static int starts(const uint8_t *p, int n, const char *s)
{
	int l = strlen(s);

	return n >= l && !memcmp(p, s, l);
}

/* p's n bytes are the start of s (or all of it) */
static int prefix(const uint8_t *p, int n, const char *s)
{
	int l = strlen(s);

	return n > 0 && !memcmp(p, s, n < l ? n : l);
}

static int to_int(const char *s, const char **end)
{
	int v = 0, neg = 0;

	while (*s == ' ')
		s++;
	if (*s == '-') {
		neg = 1;
		s++;
	}
	while (*s >= '0' && *s <= '9')
		v = v * 10 + *s++ - '0';
	if (end)
		*end = s;
	return neg ? -v : v;
}

static unsigned hex(const char *s)
{
	unsigned v = 0;

	while (*s == ' ')
		s++;
	for (;; s++) {
		int d = *s >= '0' && *s <= '9' ? *s - '0' : *s >= 'a' && *s <= 'f' ? *s - 'a' + 10 :
			*s >= 'A' && *s <= 'F' ? *s - 'A' + 10 : -1;

		if (d < 0)
			return v;
		v = v << 4 | d;
	}
}

static void consume(struct engine *e, int n)
{
	memmove(e->in, e->in + n, e->in_n - n);
	e->in_n -= n;
}

/* A line, without its newline, or 0 (none complete yet). */
static int take_line(struct engine *e, char *line, int size)
{
	uint8_t *nl = memchr(e->in, '\n', e->in_n);
	int n;

	if (!nl) {
		if (e->in_n == (int)sizeof(e->in))	/* no newline in 16 KB: noise */
			e->in_n = 0;
		return 0;
	}
	n = nl - e->in;
	if (n >= size)
		n = size - 1;
	memcpy(line, e->in, n);
	line[n] = 0;
	if (n && line[n - 1] == '\r')
		line[n - 1] = 0;
	consume(e, nl - e->in + 1);
	return 1;
}

static void on_line(struct engine *e, const char *line)
{
	const char *p;

	switch (e->expect) {
	case EX_HELLO:
		if (!strncmp(line, "STATE ready", 11)) {
			say(e, "Radio ready", 0);
			e->expect = EX_NONE;
			set_state(e, ENG_RUNNING);
		} else if (!strncmp(line, "STATE failed ", 13)) {
			char why[80] = "The radio did not answer.";

			/* sdrd's reasons, in the app's words */
			if (strstr(line, "busy"))
				strcpy(why, "Another app is using the radio.");
			else if (strstr(line, "no SDR firmware"))
				strcpy(why, "The radio chip has no SDR firmware.");
			say(e, "sdrd: ", line + 13);
			fail(e, why);
		}
		/* "SDRD 1", "STATE starting": wait on */
		return;
	case EX_SYNC:	/* everything before our own echo is left over */
		if (!strcmp(line, e->sync_want)) {
			e->expect = EX_NONE;
			e->synced = 1;
			e->sync_tries = 0;
		}
		return;
	case EX_LINE:
		/* a reply is OK, ERR..., or the answer asked for; anything else
		 * (a late echo) is not this command's */
		if (strcmp(line, "OK") && strncmp(line, "ERR", 3) && strncmp(line, "LIMITS ", 7) &&
		    strncmp(line, "GAIN ", 5) && strncmp(line, "BADGE ", 6)) {
			say(e, "Skipped: ", line);
			return;
		}
		if (!strncmp(line, "LIMITS ", 7) && (p = strstr(line, "\"gain\":[")) != 0) {
			to_int(p + 8, &p);
			if (*p == ',')
				e->gain_max = to_int(p + 1, 0);
		} else if (!strncmp(line, "ERR", 3)) {
			say(e, "The radio said: ", line);
		}
		e->expect = EX_NONE;
		return;
	case EX_SPEC_HEAD:
		if (!strncmp(line, "SPEC ", 5)) {
			e->expect = EX_SPEC;
		} else if (strncmp(line, "ERR", 3)) {
			say(e, "Skipped: ", line);
		} else {
			say(e, "The radio said: ", line);
			e->expect = EX_NONE;
		}
		return;
	case EX_SPEC:
		if (!strncmp(line, "SPECEND", 7)) {
			e->expect = EX_NONE;
			e->runs++;
			e->lost = 0;
			if (e->cfg.catch_iq && !e->want_iq) {
				e->want_iq = 1;
				e->iq_tries = 0;
			}
			if (to_int(line + 7, 0))	/* the status */
				say(e, "A run ended early: ", line);
		}
		/* anything else in a run: noise, skipped */
		return;
	case EX_DATA_HEAD:
		if (strncmp(line, "DATA ", 5) && strncmp(line, "ERR", 3)) {
			say(e, "Skipped: ", line);
		} else if (!strncmp(line, "DATA ", 5)) {
			int n = to_int(line + 5, &p);

			e->data_crc = hex(p);
			e->iq_n = n > ENG_IQ_SAMPLES ? ENG_IQ_SAMPLES : n;
			e->data_left = n * 2;
			e->expect = EX_DATA;
		} else {
			say(e, "The radio said: ", line);
			e->expect = EX_NONE;
		}
		return;
	}
}

/* Where the next "SPC1" or "SPECEND" starts, or -1 (and in[] cut to its
 * last bytes, which may be the start of one). */
static int resync(struct engine *e)
{
	uint8_t *a, *b, *at;

	if (e->in_n < 2)
		return -1;
	a = memmem(e->in + 1, e->in_n - 1, "SPC1", 4);
	b = memmem(e->in + 1, e->in_n - 1, "SPECEND", 7);
	at = a && b ? (a < b ? a : b) : a ? a : b;

	if (at)
		return at - e->in;
	if (e->in_n > 6)
		consume(e, e->in_n - 6);
	return -1;
}

/* A whole SPC1 frame at the front of in[]: 1 used, 0 wait for more, -1 not one. */
static int take_frame(struct engine *e)
{
	int n, total;
	uint32_t crc;

	if (e->in_n < SPC_HEAD)
		return 0;
	if (e->in[26] < 8 || e->in[26] > 11)	/* 256 .. 2048 bins */
		return -1;
	n = 1 << e->in[26];
	total = SPC_HEAD + n + 4;
	if (e->in_n < total)
		return 0;
	crc = e->in[SPC_HEAD + n] | e->in[SPC_HEAD + n + 1] << 8 | e->in[SPC_HEAD + n + 2] << 16 |
	      (uint32_t)e->in[SPC_HEAD + n + 3] << 24;
	if (eng_crc32(0, e->in, SPC_HEAD + n) != crc) {
		e->bad_frames++;
		return -1;
	}
	e->frames++;
	e->gain_seen = e->in[23];
	if (e->probing && e->in[23] < e->probe_min)
		e->probe_min = e->in[23];
	if (e->frame)
		e->frame(e->ctx, e->run_mhz, e->run_rate, n, e->in + SPC_HEAD, e->in[23]);
	consume(e, total);
	return 1;
}

void eng_feed(struct engine *e, const uint8_t *p, int n, uint32_t now_ms)
{
	char line[256];

	while (n > 0) {
		int room = sizeof(e->in) - e->in_n, k = n < room ? n : room;

		memcpy(e->in + e->in_n, p, k);
		e->in_n += k;
		p += k;
		n -= k;
		e->last_rx_ms = now_ms;
		for (;;) {
			if (e->expect == EX_DATA) {
				int take = e->data_left < e->in_n ? e->data_left : e->in_n;
				int at = e->iq_n * 2 - e->data_left;

				if (!take)
					break;
				if (at >= 0 && at + take <= (int)sizeof(e->iq))
					memcpy(e->iq + at, e->in, take);
				consume(e, take);
				e->data_left -= take;
				if (!e->data_left) {
					e->expect = EX_NONE;
					if (eng_crc32(0, e->iq, e->iq_n * 2) == e->data_crc) {
						if (e->iq_done)
							e->iq_done(e->ctx, e->iq, e->iq_n, e->freq_mhz,
								   e->iq_rate, e->gain_seen);
					} else {
						say(e, "An I/Q burst came damaged", 0);
						iq_again(e);
					}
				}
				continue;
			}
			if (e->expect == EX_SPEC && starts(e->in, e->in_n, "SPC1")) {
				int r = take_frame(e);

				if (r > 0)
					continue;
				if (!r)
					break;
				consume(e, 1);	/* a damaged frame: find the next one */
				continue;
			}
			if (e->expect == EX_SPEC && (prefix(e->in, e->in_n, "SPC1") || prefix(e->in, e->in_n, "SPECEND")) &&
			    e->in_n < 7)
				break;	/* the start of one: wait for the rest */
			if (e->expect == EX_SPEC && !starts(e->in, e->in_n, "SPEC")) {
				/* out of step (a damaged frame): on to the next frame or the end */
				int at = resync(e);

				if (at < 0)
					break;
				consume(e, at);
				continue;
			}
			if (!take_line(e, line, sizeof(line)))
				break;
			on_line(e, line);
		}
	}
}

/* ---- what to send next ---------------------------------------------------- */

static void next_command(struct engine *e, uint32_t now_ms)
{
	struct eng_cfg *c = &e->cfg;
	char cmd[64], *p;
	int mhz, gain;

	if (e->bl[0] >= 0 && (e->bl[0] != e->bl_sent[0] || e->bl[1] != e->bl_sent[1])) {
		p = cmd;
		memcpy(p, "BL ", 3);
		p = add_int(p + 3, e->bl[0]);
		*p++ = ' ';
		add_int(p, e->bl[1]);
		e->bl_sent[0] = e->bl[0];
		e->bl_sent[1] = e->bl[1];
		ask(e, cmd, EX_LINE, now_ms);
		return;
	}
	if (!e->synced) {	/* a clean start: whatever came before our SYNC is dropped */
		char *q = e->sync_want;

		memcpy(q, "SYNC ", 5);
		add_int(q + 5, (int)(now_ms & 0x7fffffff));
		ask(e, e->sync_want, EX_SYNC, now_ms);
		return;
	}
	if (!e->have_sent) {
		e->have_sent = 1;
		ask(e, "LIMITS?", EX_LINE, now_ms);
		return;
	}
	if (!e->specms_sent) {	/* about 30 spectra a second: the rest are combined on the C6 */
		e->specms_sent = 1;
		ask(e, "SPECMS 33", EX_LINE, now_ms);
		return;
	}
	if (e->dc_sent != c->dc) {
		e->dc_sent = c->dc;
		ask(e, c->dc ? "DC 1" : "DC 0", EX_LINE, now_ms);
		return;
	}
	mhz = c->mhz[e->next < c->n_tunings ? e->next : 0];
	if (mhz != e->freq_mhz) {
		e->freq_mhz = mhz;
		add_int(cmd + 5, mhz);
		memcpy(cmd, "FREQ ", 5);
		ask(e, cmd, EX_LINE, now_ms);
		return;
	}
	if (e->want_iq) {
		e->want_iq = 0;
		memcpy(cmd, "CAP16 ", 6);
		p = add_int(cmd + 6, ENG_IQ_SAMPLES);
		*p++ = ' ';
		add_int(p, c->rate_code);
		e->iq_rate = eng_rate_hz(c->rate_code);
		ask(e, cmd, EX_DATA_HEAD, now_ms);
		return;
	}
	/* the gain: the user's step, or automatic; the band fixes the lowest
	 * automatic one of its tunings once it has seen each (D10) */
	gain = c->gain;
	if (gain < 0 && c->fix_gain && e->fixed_gain >= 0)
		gain = e->fixed_gain;
	if (gain != e->gain_sent) {
		e->gain_sent = gain;
		if (gain < 0) {
			ask(e, "GAIN HARDWARE", EX_LINE, now_ms);
		} else {
			memcpy(cmd, "GAIN MANUAL ", 12);
			add_int(cmd + 12, gain > e->gain_max ? e->gain_max : gain);
			ask(e, cmd, EX_LINE, now_ms);
		}
		return;
	}
	if (gain < 0 && c->fix_gain && !e->probing && e->next == 0) {
		e->probing = 1;
		e->probe_min = 255;
	}
	/* SPEC <ms> <stride> <units> <detector max> <rate> <bins> */
	p = cmd;
	memcpy(p, "SPEC ", 5);
	p = add_int(p + 5, c->run_ms);
	memcpy(p, " 1 1 1 ", 7);
	p = add_int(p + 7, c->rate_code);
	*p++ = ' ';
	add_int(p, c->bins);
	e->run_mhz = mhz;
	e->run_rate = eng_rate_hz(c->rate_code);
	e->run_bins = c->bins;
	ask(e, cmd, EX_SPEC_HEAD, now_ms);
	if (++e->next >= c->n_tunings) {
		e->next = 0;
		if (e->probing && e->probe_min < 255) {
			e->fixed_gain = e->probe_min;
			e->probing = 0;
			say(e, "The band's gain is fixed at its lowest automatic step", 0);
		}
	}
}

void eng_poll(struct engine *e, uint32_t now_ms)
{
	uint8_t buf[4096];

	if (e->fd < 0)
		return;
	for (;;) {
		ssize_t n = read(e->fd, buf, sizeof(buf));

		if (n > 0) {
			eng_feed(e, buf, n, now_ms);
			if (e->fd < 0)
				return;
			continue;
		}
		if (n == 0) {
			fail(e, e->state == ENG_STARTING ? "The radio did not answer." : "The radio service went away.");
			return;
		}
		if (errno == EINTR)
			continue;
		break;
	}
	if (e->state == ENG_STARTING) {
		if (now_ms - e->started_ms > START_MS)
			fail(e, "The radio did not answer.");
		return;
	}
	if (e->state != ENG_RUNNING)
		return;
	if (e->expect != EX_NONE) {
		/* A run lasts run_ms; its end, or a reply, may be lost on the line
		 * (an overrun while the kernel kept interrupts off): after a short
		 * silence the engine takes it as over and starts clean with a
		 * SYNC. Only a radio silent for REPLY_MS, or lost replies again
		 * and again, is a failure. */
		uint32_t quiet = now_ms - e->last_rx_ms, asked = now_ms - e->asked_ms;
		uint32_t lost = LOST_MS + (e->expect == EX_SPEC || e->expect == EX_SPEC_HEAD ? e->cfg.run_ms : 0);

		if (e->expect == EX_SYNC && asked > SYNC_MS && e->sync_tries < SYNC_TRIES) {
			/* a run still going reads any line as its stop: again */
			e->sync_tries++;
			e->expect = EX_NONE;
			return;
		}
		if (e->expect == EX_SYNC ? asked > SYNC_MS : quiet > lost && asked > lost) {
			if (e->expect == EX_SYNC || ++e->lost > 5) {
				say(e, "No answer to: ", e->last_cmd);
				fail(e, "The radio stopped answering.");
			} else {
				say(e, "Lost on the line, going on after: ", e->last_cmd);
				if (e->expect == EX_DATA_HEAD || e->expect == EX_DATA)
					iq_again(e);
				e->expect = EX_NONE;
				e->synced = 0;
			}
		}
		return;
	}
	next_command(e, now_ms);
}
