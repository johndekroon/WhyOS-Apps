// SPDX-License-Identifier: MIT
/*
 * Names of Bluetooth numbers (ble.h): the company IDs of manufacturer data
 * and the 16-bit UUIDs of services, characteristics, descriptors and
 * members, from the Bluetooth SIG's Assigned Numbers. They come from a file
 * in the app's folder (ids.txt, made by mkids.py), not from the program:
 * one line per number, "C004C Apple, Inc." or "U2A00 Device Name", sorted.
 */
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ble.h"

static char *text;
static uint32_t *line;		/* where each line starts */
static int n_lines;

int ids_load(const char *path)
{
	struct stat st;
	int f = open(path, O_RDONLY | O_CLOEXEC), n = 0;

	if (f < 0)
		return -1;
	if (fstat(f, &st) < 0 || st.st_size > 512 * 1024 || !(text = malloc((size_t)st.st_size + 1))) {
		close(f);
		return -1;
	}
	while (n < st.st_size) {
		ssize_t r = read(f, text + n, (size_t)(st.st_size - n));

		if (r <= 0)
			break;
		n += (int)r;
	}
	close(f);
	text[n] = 0;
	for (int i = 0; i < n; i++)
		n_lines += text[i] == '\n';
	if (!(line = malloc(sizeof(*line) * (size_t)(n_lines + 1)))) {
		free(text);
		text = 0;
		return -1;
	}
	n_lines = 0;
	for (int i = 0, start = 0; i < n; i++)
		if (text[i] == '\n') {
			text[i] = 0;
			if (i - start > 5)
				line[n_lines++] = (uint32_t)start;
			start = i + 1;
		}
	return n_lines;
}

static long key_of(const char *l)
{
	return (long)l[0] << 16 | strtol((char[5]){ l[1], l[2], l[3], l[4], 0 }, 0, 16);
}

static const char *lookup(int kind, unsigned id)
{
	long want = (long)kind << 16 | id;
	int lo = 0, hi = n_lines - 1;

	while (lo <= hi) {
		int mid = (lo + hi) / 2;
		long k = key_of(text + line[mid]);

		if (k == want)
			return text + line[mid] + 6;
		if (k < want)
			lo = mid + 1;
		else
			hi = mid - 1;
	}
	return 0;
}

const char *ids_company(uint16_t id)
{
	return text ? lookup('C', id) : 0;
}

const char *ids_uuid16(uint16_t uuid)
{
	return text ? lookup('U', uuid) : 0;
}

/* the first word of the name: "Harman International Industries, Inc." is Harman */
const char *ids_short_company(uint16_t id, char *buf, int size)
{
	const char *n = ids_company(id);
	int k = 0;

	if (!n)
		return 0;
	if (!strncmp(n, "The ", 4))
		n += 4;
	while (n[k] && n[k] != ' ' && n[k] != ',' && n[k] != '(' && k < size - 1)
		k++;
	memcpy(buf, n, (size_t)k);
	buf[k] = 0;
	return buf;
}
