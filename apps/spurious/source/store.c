// SPDX-License-Identifier: MIT
/* What SDRunk keeps on the card: see store.h. */
#include "store.h"
#include "view.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

int rename(const char *from, const char *to);	/* stdio.h's, without stdio */

/* ---- text ----------------------------------------------------------------- */

char *s_add(char *p, char *end, const char *s)
{
	while (s && *s && p < end - 1)
		*p++ = *s++;
	if (p < end)
		*p = 0;
	return p;
}

char *s_int(char *p, char *end, long v)
{
	char d[24], *q = d + sizeof(d);
	unsigned long u = v < 0 ? -(unsigned long)v : (unsigned long)v;

	*--q = 0;
	do
		*--q = '0' + u % 10;
	while (u /= 10);
	if (v < 0)
		*--q = '-';
	return s_add(p, end, q);
}

char *s_tenths(char *p, char *end, int t)
{
	if (t < 0) {
		p = s_add(p, end, "-");
		t = -t;
	}
	p = s_int(p, end, t / 10);
	p = s_add(p, end, ".");
	return s_int(p, end, t % 10);
}

static char *s_two(char *p, char *end, int v)
{
	char d[3] = { '0' + v / 10 % 10, '0' + v % 10, 0 };

	return s_add(p, end, d);
}

int write_all_fd(int fd, const void *buf, long n)
{
	const char *p = buf;

	while (n > 0) {
		ssize_t w = write(fd, p, n);

		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0)
			return -1;
		p += w;
		n -= w;
	}
	return 0;
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = v;
	p[1] = v >> 8;
	p[2] = v >> 16;
	p[3] = v >> 24;
}

static uint32_t get32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static const char *const months[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
				      "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

char *rec_when(uint32_t t, char *buf, int size)
{
	time_t tt = t;
	struct tm tm;
	char *p = buf, *end = buf + size;

	localtime_r(&tt, &tm);
	p = s_int(p, end, tm.tm_mday);
	p = s_add(p, end, " ");
	p = s_add(p, end, months[tm.tm_mon % 12]);
	p = s_add(p, end, ", ");
	p = s_two(p, end, tm.tm_hour);
	p = s_add(p, end, ":");
	s_two(p, end, tm.tm_min);
	return buf;
}

char *rec_duration(uint32_t ms, char *buf, int size)
{
	uint32_t s = (ms + 500) / 1000;
	char *p = buf, *end = buf + size;

	*p = 0;
	if (s >= 60) {
		p = s_int(p, end, s / 60);
		p = s_add(p, end, " min ");
	}
	p = s_int(p, end, s % 60);
	s_add(p, end, " s");
	return buf;
}

char *rec_stamp(uint32_t t, char *buf, int size)
{
	time_t tt = t;
	struct tm tm;
	char *p = buf, *end = buf + size;

	localtime_r(&tt, &tm);
	p = s_int(p, end, tm.tm_year + 1900);
	p = s_two(p, end, tm.tm_mon + 1);
	p = s_two(p, end, tm.tm_mday);
	p = s_add(p, end, "-");
	p = s_two(p, end, tm.tm_hour);
	p = s_two(p, end, tm.tm_min);
	s_two(p, end, tm.tm_sec);
	return buf;
}

/* ---- recordings ----------------------------------------------------------- */

static void head_bytes(uint8_t *h, uint32_t start, uint32_t rows, uint32_t ms, int lo, int hi)
{
	memset(h, 0, REC_HEAD);
	memcpy(h, "SPUR1\n\0\0", 8);
	put32(h + 8, REC_COLS);
	put32(h + 12, start);
	put32(h + 16, rows);
	put32(h + 20, ms);
	put32(h + 24, lo);
	put32(h + 28, hi);
}

int rec_open(struct rec *r, const char *dir, uint32_t unix_now)
{
	char stamp[24], *p = r->path, *end = r->path + sizeof(r->path);
	uint8_t h[REC_HEAD];

	mkdir(dir, 0755);
	p = s_add(p, end, dir);
	p = s_add(p, end, "/");
	p = s_add(p, end, rec_stamp(unix_now, stamp, sizeof(stamp)));
	s_add(p, end, ".spur");
	r->fd = open(r->path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (r->fd < 0)
		return -1;
	r->start = unix_now;
	r->rows = 0;
	r->last_ms = 0;
	r->lo = r->hi = 0;
	head_bytes(h, unix_now, 0, 0, 0, 0);
	return write_all_fd(r->fd, h, REC_HEAD);
}

int rec_row(struct rec *r, uint32_t ms, int lo, int hi, int gain, const uint8_t *cols)
{
	uint8_t row[REC_ROW];

	if (r->fd < 0)
		return -1;
	if (!r->rows) {
		r->lo = lo;
		r->hi = hi;
	}
	put32(row, ms);
	put32(row + 4, lo);
	put32(row + 8, hi);
	row[12] = gain < 0 || gain > 254 ? 255 : gain;
	row[13] = row[14] = row[15] = 0;
	memcpy(row + REC_ROW_HEAD, cols, REC_COLS);
	if (write_all_fd(r->fd, row, REC_ROW))
		return -1;
	r->rows++;
	r->last_ms = ms;
	return 0;
}

int rec_close(struct rec *r)
{
	uint8_t h[REC_HEAD];
	int ret;

	if (r->fd < 0)
		return -1;
	head_bytes(h, r->start, r->rows, r->last_ms, r->lo, r->hi);
	ret = lseek(r->fd, 0, SEEK_SET) == 0 && !write_all_fd(r->fd, h, REC_HEAD) ? 0 : -1;
	fsync(r->fd);	/* f2fs on the card: without it a reset loses the file */
	close(r->fd);
	r->fd = -1;
	return ret;
}

int rec_info_of(const char *path, struct rec_info *i)
{
	uint8_t h[REC_HEAD];
	struct stat st;
	const char *base = strrchr(path, '/');
	int fd = open(path, O_RDONLY), n;
	char *dot;

	if (fd < 0)
		return -1;
	n = read(fd, h, REC_HEAD);
	fstat(fd, &st);
	close(fd);
	if (n != REC_HEAD || memcmp(h, "SPUR1\n", 6) || get32(h + 8) != REC_COLS)
		return -1;
	memset(i, 0, sizeof(*i));
	s_add(i->path, i->path + sizeof(i->path), path);
	s_add(i->name, i->name + sizeof(i->name), base ? base + 1 : path);
	dot = strrchr(i->name, '.');
	if (dot)
		*dot = 0;
	i->start = get32(h + 12);
	i->rows = get32(h + 16);
	i->ms = get32(h + 20);
	i->lo = (int)get32(h + 24);
	i->hi = (int)get32(h + 28);
	i->bytes = st.st_size;
	/* one that was not closed (the badge reset): count what is there */
	if (!i->rows && st.st_size > REC_HEAD)
		i->rows = (st.st_size - REC_HEAD) / REC_ROW;
	return 0;
}

int rec_list(const char *dir, struct rec_info *out, int max)
{
	DIR *d = opendir(dir);
	struct dirent *de;
	int n = 0;

	if (!d)
		return 0;
	while ((de = readdir(d)) && n < max) {
		char path[200], *p = path, *end = path + sizeof(path);
		size_t l = strlen(de->d_name);

		if (l < 6 || strcmp(de->d_name + l - 5, ".spur"))
			continue;
		p = s_add(p, end, dir);
		p = s_add(p, end, "/");
		s_add(p, end, de->d_name);
		if (!rec_info_of(path, &out[n]))
			n++;
	}
	closedir(d);
	/* newest first */
	for (int a = 1; a < n; a++)
		for (int b = a; b > 0 && out[b].start > out[b - 1].start; b--) {
			struct rec_info t = out[b];

			out[b] = out[b - 1];
			out[b - 1] = t;
		}
	return n;
}

int rec_read_row(int fd, uint32_t i, struct rec_row *row)
{
	uint8_t b[REC_ROW];

	if (pread(fd, b, REC_ROW, REC_HEAD + (off_t)i * REC_ROW) != REC_ROW)
		return -1;
	row->ms = get32(b);
	row->lo = (int)get32(b + 4);
	row->hi = (int)get32(b + 8);
	row->gain = b[12] == 255 ? -1 : b[12];
	memcpy(row->cols, b + REC_ROW_HEAD, REC_COLS);
	return 0;
}

int rec_export_csv(const struct rec_info *i, char *out, int size)
{
	char *dot;
	int in, fd, ret = 0;
	struct rec_row row;
	static char line[REC_COLS * 8 + 32];

	s_add(out, out + size, i->path);
	dot = strrchr(out, '.');
	if (!dot)
		return -1;
	s_add(dot, out + size, ".csv");
	in = open(i->path, O_RDONLY);
	if (in < 0)
		return -1;
	fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) {
		close(in);
		return -1;
	}
	for (uint32_t r = 0; !ret && !rec_read_row(in, r, &row); r++) {
		char *p = line, *end = line + sizeof(line);

		if (!r) {	/* the frequency of each column, in MHz */
			p = s_add(p, end, "seconds");
			for (int c = 0; c < REC_COLS; c++) {
				long khz = row.lo + ((long long)c * 2 + 1) * (row.hi - row.lo) / (2 * REC_COLS);

				p = s_add(p, end, ",");
				p = s_int(p, end, khz / 1000);
				p = s_add(p, end, ".");
				p = s_int(p, end, khz % 1000 / 100);
			}
			p = s_add(p, end, "\n");
			ret = write_all_fd(fd, line, p - line);
			p = line;
		}
		p = s_int(p, end, row.ms / 1000);
		p = s_add(p, end, ".");
		p = s_two(p, end, row.ms % 1000 / 10);
		for (int c = 0; c < REC_COLS; c++) {
			p = s_add(p, end, ",");
			p = s_tenths(p, end, view_code_tenths(row.cols[c]));
		}
		p = s_add(p, end, "\n");
		ret = ret || write_all_fd(fd, line, p - line);
	}
	fsync(fd);
	close(fd);
	close(in);
	return ret;
}

const char *rec_rename(struct rec_info *i, const char *name)
{
	char to[200], *p, *slash;
	int n = strlen(name);

	if (!n)
		return "Type a name.";
	if (n > 40)
		return "At most 40 characters.";
	for (int k = 0; k < n; k++) {
		char c = name[k];

		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
		      c == '_' || c == ' '))
			return "Letters, digits, spaces, - and _ only.";
	}
	s_add(to, to + sizeof(to), i->path);
	slash = strrchr(to, '/');
	p = slash ? slash + 1 : to;
	p = s_add(p, to + sizeof(to), name);
	s_add(p, to + sizeof(to), ".spur");
	if (!access(to, F_OK))
		return "A recording has that name.";
	if (rename(i->path, to))
		return "The card did not take it.";
	s_add(i->path, i->path + sizeof(i->path), to);
	s_add(i->name, i->name + sizeof(i->name), name);
	return 0;
}

/* ---- a PNG, uncompressed ---------------------------------------------------- */

static uint32_t crc_upd(uint32_t crc, const uint8_t *p, long n)
{
	static uint32_t t[256];

	if (!t[1])
		for (uint32_t i = 0; i < 256; i++) {
			uint32_t c = i;

			for (int k = 0; k < 8; k++)
				c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
			t[i] = c;
		}
	while (n--)
		crc = t[(crc ^ *p++) & 255] ^ (crc >> 8);
	return crc;
}

static void put32be(uint8_t *p, uint32_t v)
{
	p[0] = v >> 24;
	p[1] = v >> 16;
	p[2] = v >> 8;
	p[3] = v;
}

/* Bytes of the IDAT chunk: into the file, the CRC and the Adler-32. */
struct idat {
	int fd, err;
	uint32_t crc, a, b;
	long block_left;	/* of the stored block being written */
	long left;		/* raw bytes still to come */
};

static void idat_out(struct idat *d, const uint8_t *p, long n)
{
	d->crc = crc_upd(d->crc, p, n);
	if (!d->err && write_all_fd(d->fd, p, n))
		d->err = 1;
}

static void idat_raw(struct idat *d, const uint8_t *p, long n)
{
	while (n > 0) {
		long k;

		if (!d->block_left) {	/* a stored block's header: final?, LEN, NLEN */
			long len = d->left < 65535 ? d->left : 65535;
			uint8_t h[5] = { d->left <= 65535, len & 255, len >> 8, ~len & 255, (~len >> 8) & 255 };

			idat_out(d, h, 5);
			d->block_left = len;
		}
		k = n < d->block_left ? n : d->block_left;
		for (long i = 0; i < k; i++) {
			d->a = (d->a + p[i]) % 65521;
			d->b = (d->b + d->a) % 65521;
		}
		idat_out(d, p, k);
		d->block_left -= k;
		d->left -= k;
		p += k;
		n -= k;
	}
}

int png_write(const char *path, const uint16_t *pix, int w, int h, int stride)
{
	static const uint8_t sig[8] = { 137, 'P', 'N', 'G', 13, 10, 26, 10 };
	uint8_t ihdr[25] = { 0, 0, 0, 13, 'I', 'H', 'D', 'R' }, head[8], tail[12];
	long raw = (long)h * (1 + w * 3), blocks = (raw + 65534) / 65535;
	struct idat d = { .crc = 0xffffffffu, .a = 1, .left = raw };
	static uint8_t line[1 + 720 * 3];
	static const uint8_t iend[12] = { 0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xae, 0x42, 0x60, 0x82 };

	if (w > 720)
		return -1;
	d.fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (d.fd < 0)
		return -1;
	put32be(ihdr + 8, w);
	put32be(ihdr + 12, h);
	ihdr[16] = 8;	/* 8 bits, RGB */
	ihdr[17] = 2;
	put32be(ihdr + 21, ~crc_upd(0xffffffffu, ihdr + 4, 17));
	write_all_fd(d.fd, sig, 8);
	write_all_fd(d.fd, ihdr, 25);
	put32be(head, 2 + raw + 5 * blocks + 4);
	memcpy(head + 4, "IDAT", 4);
	write_all_fd(d.fd, head, 4);
	idat_out(&d, head + 4, 4);
	idat_out(&d, (const uint8_t[]){ 0x78, 0x01 }, 2);
	for (int y = 0; y < h; y++) {
		const uint16_t *s = pix + (long)y * stride;

		line[0] = 0;	/* no filter */
		for (int x = 0; x < w; x++) {
			uint16_t c = s[x];

			line[1 + 3 * x] = (c >> 11 & 31) * 255 / 31;
			line[2 + 3 * x] = (c >> 5 & 63) * 255 / 63;
			line[3 + 3 * x] = (c & 31) * 255 / 31;
		}
		idat_raw(&d, line, 1 + 3 * w);
	}
	put32be(tail, d.b << 16 | d.a);
	idat_out(&d, tail, 4);
	put32be(tail, ~d.crc);
	write_all_fd(d.fd, tail, 4);
	write_all_fd(d.fd, iend, 12);
	fsync(d.fd);
	close(d.fd);
	return d.err ? -1 : 0;
}

/* ---- an I/Q burst ----------------------------------------------------------- */

int iq_write(const char *base, const uint8_t *iq, int samples, int rate_hz, int mhz, int gain, uint32_t t,
	     int mark_start, int mark_len)
{
	char path[220], *p, *end = path + sizeof(path), json[900];
	static uint8_t out[16380 * 2];
	time_t tt = t;
	struct tm tm;
	int fd, ret;

	if (samples > 16380)
		samples = 16380;
	for (int i = 0; i < samples; i++) {
		out[2 * i] = iq[2 * i];
		out[2 * i + 1] = (uint8_t)(-(int8_t)iq[2 * i + 1]);	/* the C6 sends -Q */
	}
	p = s_add(path, end, base);
	s_add(p, end, ".cs8");
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return -1;
	ret = write_all_fd(fd, out, samples * 2);
	fsync(fd);
	close(fd);

	gmtime_r(&tt, &tm);
	p = json;
	end = json + sizeof(json);
	p = s_add(p, end, "{\n  \"global\": {\n    \"core:datatype\": \"ci8\",\n    \"core:sample_rate\": ");
	p = s_int(p, end, rate_hz);
	/* the samples are in the .cs8 beside it, not a .sigmf-data: SigMF's "non-conforming dataset" */
	p = s_add(p, end, ",\n    \"core:dataset\": \"");
	p = s_add(p, end, strrchr(base, '/') ? strrchr(base, '/') + 1 : base);
	p = s_add(p, end, ".cs8\"");
	p = s_add(p, end, ",\n    \"core:version\": \"1.0.0\",\n    \"core:hw\": \"ESP32-C6 on the WHY2025 badge, ESP-SDR\",\n"
			  "    \"core:recorder\": \"SDRunk\",\n    \"core:description\": \"One burst; the gain is the radio's step ");
	p = s_int(p, end, gain);
	p = s_add(p, end, ", not dB\"\n  },\n  \"captures\": [\n    {\n      \"core:sample_start\": 0,\n"
			  "      \"core:frequency\": ");
	p = s_int(p, end, mhz);
	p = s_add(p, end, "000000,\n      \"core:datetime\": \"");
	p = s_int(p, end, tm.tm_year + 1900);
	p = s_add(p, end, "-");
	p = s_two(p, end, tm.tm_mon + 1);
	p = s_add(p, end, "-");
	p = s_two(p, end, tm.tm_mday);
	p = s_add(p, end, "T");
	p = s_two(p, end, tm.tm_hour);
	p = s_add(p, end, ":");
	p = s_two(p, end, tm.tm_min);
	p = s_add(p, end, ":");
	p = s_two(p, end, tm.tm_sec);
	p = s_add(p, end, "Z\"\n    }\n  ],\n  \"annotations\": [");
	if (mark_len > 0) {
		p = s_add(p, end, "\n    {\n      \"core:sample_start\": ");
		p = s_int(p, end, mark_start);
		p = s_add(p, end, ",\n      \"core:sample_count\": ");
		p = s_int(p, end, mark_len);
		p = s_add(p, end, ",\n      \"core:label\": \"burst\",\n"
				  "      \"core:comment\": \"Where SDRunk found the signal over the noise\"\n    }\n  ");
	}
	p = s_add(p, end, "]\n}\n");
	s_add(path + strlen(base), path + sizeof(path), ".sigmf-meta");
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return -1;
	ret |= write_all_fd(fd, json, p - json);
	fsync(fd);
	close(fd);
	return ret;
}

/* the number after "key": in a SigMF description, or -1 */
static long long meta_num(const char *json, const char *key)
{
	const char *p = strstr(json, key);
	long long v = 0;

	if (!p)
		return -1;
	p += strlen(key);
	while (*p == '"' || *p == ':' || *p == ' ')
		p++;
	if (*p < '0' || *p > '9')
		return -1;
	while (*p >= '0' && *p <= '9')
		v = v * 10 + (*p++ - '0');
	return v;
}

int iq_info_of(const char *cs8, struct iq_info *i)
{
	char meta[220], json[2048], *dot;
	const char *base = strrchr(cs8, '/'), *ann;
	struct stat st;
	long long v;
	int fd, n;

	if (stat(cs8, &st) || !S_ISREG(st.st_mode))
		return -1;
	memset(i, 0, sizeof(*i));
	s_add(i->path, i->path + sizeof(i->path), cs8);
	s_add(i->name, i->name + sizeof(i->name), base ? base + 1 : cs8);
	dot = strrchr(i->name, '.');
	if (dot)
		*dot = 0;
	i->start = (uint32_t)st.st_mtime;
	i->samples = (int)(st.st_size / 2);
	i->bytes = st.st_size;
	i->rate_hz = 40000000;	/* without a description: the radio's usual rate */
	s_add(meta, meta + sizeof(meta), cs8);
	dot = strrchr(meta, '.');
	if (!dot)
		return 0;
	s_add(dot, meta + sizeof(meta), ".sigmf-meta");
	fd = open(meta, O_RDONLY);
	if (fd < 0)
		return 0;
	n = read(fd, json, sizeof(json) - 1);
	fstat(fd, &st);
	close(fd);
	if (n <= 0)
		return 0;
	json[n] = 0;
	i->bytes += st.st_size;
	if ((v = meta_num(json, "\"core:sample_rate\"")) > 0)
		i->rate_hz = (int)v;
	if ((v = meta_num(json, "\"core:frequency\"")) > 0)
		i->mhz = (int)(v / 1000000);
	ann = strstr(json, "\"annotations\"");
	if (ann && (v = meta_num(ann, "\"core:sample_count\"")) > 0) {
		i->mark_len = (int)v;
		v = meta_num(ann, "\"core:sample_start\"");
		i->mark_start = v > 0 ? (int)v : 0;
	}
	return 0;
}

int iq_list(const char *dir, struct iq_info *out, int max)
{
	DIR *d = opendir(dir);
	struct dirent *de;
	int n = 0;

	if (!d)
		return 0;
	while ((de = readdir(d)) && n < max) {
		char path[200], *p = path, *end = path + sizeof(path);
		size_t l = strlen(de->d_name);

		if (l < 5 || strcmp(de->d_name + l - 4, ".cs8"))
			continue;
		p = s_add(p, end, dir);
		p = s_add(p, end, "/");
		s_add(p, end, de->d_name);
		if (!iq_info_of(path, &out[n]))
			n++;
	}
	closedir(d);
	/* newest first; the same second by name */
	for (int a = 1; a < n; a++)
		for (int b = a; b > 0 && (out[b].start > out[b - 1].start ||
					  (out[b].start == out[b - 1].start && strcmp(out[b].name, out[b - 1].name) > 0));
		     b--) {
			struct iq_info t = out[b];

			out[b] = out[b - 1];
			out[b - 1] = t;
		}
	return n;
}

int iq_read(const struct iq_info *i, int8_t *buf, int max)
{
	int fd = open(i->path, O_RDONLY);
	long want = (long)max * 2, got = 0;

	if (fd < 0)
		return -1;
	while (got < want) {
		ssize_t r = read(fd, (char *)buf + got, want - got);

		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			break;
		got += r;
	}
	close(fd);
	return (int)(got / 2);
}

int iq_delete(const struct iq_info *i)
{
	char meta[220], *dot;

	s_add(meta, meta + sizeof(meta), i->path);
	dot = strrchr(meta, '.');
	if (dot) {
		s_add(dot, meta + sizeof(meta), ".sigmf-meta");
		unlink(meta);
	}
	return unlink(i->path);
}
