/* SPDX-License-Identifier: MIT */
/*
 * zbctl — zigbeed from a shell.
 *
 *   zbctl [-s SOCKET] CMD [key=value ...]   one request; prints its result
 *   zbctl [-s SOCKET] -e [KIND,...]          events, one per line, until killed
 *
 * Values that look like numbers (also 0x...) go as numbers, true and false
 * as booleans, [1,2,3] as a list; anything else as a string. Examples:
 *
 *   zbctl network
 *   zbctl permit_join seconds=120
 *   zbctl on device="Desk lamp"
 *   zbctl read device=0x4f2a cluster=0x0402 attrs=[0]
 *   zbctl -e report,device
 *
 * Exit status 1 when zigbeed answers with an error (printed on stderr).
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static char out[8192];
static size_t olen;

static void add(const char *s)
{
	size_t n = strlen(s);

	if (olen + n + 1 >= sizeof(out)) {
		fprintf(stderr, "zbctl: request too long\n");
		exit(2);
	}
	memcpy(out + olen, s, n);
	olen += n;
	out[olen] = 0;
}

static void add_str(const char *s)
{
	char c[8];

	add("\"");
	for (; *s; s++) {
		if (*s == '"' || *s == '\\') {
			c[0] = '\\';
			c[1] = *s;
			c[2] = 0;
		} else if ((unsigned char)*s < 0x20) {
			snprintf(c, sizeof(c), "\\u%04x", *s);
		} else {
			c[0] = *s;
			c[1] = 0;
		}
		add(c);
	}
	add("\"");
}

static int is_number(const char *v)
{
	char *e;

	if (!*v)
		return 0;
	if (v[0] == '0' && (v[1] == 'x' || v[1] == 'X')) {
		strtol(v, &e, 16);
		return !*e;
	}
	strtod(v, &e);
	return !*e;
}

static void add_number(const char *v)
{
	char b[32];

	if (v[0] == '0' && (v[1] == 'x' || v[1] == 'X')) {
		snprintf(b, sizeof(b), "%ld", strtol(v, NULL, 16));
		add(b);
	} else {
		add(v);
	}
}

static void add_value(const char *v)
{
	if (!strcmp(v, "true") || !strcmp(v, "false")) {
		add(v);
	} else if (is_number(v)) {
		add_number(v);
	} else if (v[0] == '[' && v[strlen(v) - 1] == ']') {
		char *copy = strdup(v + 1), *tok, *save = NULL;
		int first = 1;

		copy[strlen(copy) - 1] = 0;
		add("[");
		for (tok = strtok_r(copy, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
			if (!first)
				add(",");
			first = 0;
			if (is_number(tok))
				add_number(tok);
			else
				add_str(tok);
		}
		add("]");
		free(copy);
	} else {
		add_str(v);
	}
}

/* Prints the line's "result" (or the whole line) and returns its "ok". */
static int show_reply(const char *line)
{
	const char *r = strstr(line, "\"result\":");
	int ok = strstr(line, "\"ok\":true") != NULL;

	if (!ok) {
		const char *e = strstr(line, "\"error\":");

		fprintf(stderr, "zbctl: %s\n", e ? e + 8 : line);
		return 0;
	}
	if (r) {
		/* the result runs to the closing brace of the reply */
		size_t n = strlen(r + 9);

		printf("%.*s\n", (int)(n ? n - 1 : 0), r + 9);
	}
	return 1;
}

int main(int argc, char **argv)
{
	const char *path = "/var/run/zigbeed.sock";
	struct sockaddr_un sa = { .sun_family = AF_UNIX };
	int fd, events = 0, a = 1;
	/* on the heap, growing: the stack is 16 KB on the badge, and a reply
	 * (frames, networks) can be many times that */
	size_t have = 0, cap = 16384;
	char *buf = malloc(cap);

	if (a + 1 < argc && !strcmp(argv[a], "-s")) {
		path = argv[a + 1];
		a += 2;
	}
	if (a < argc && !strcmp(argv[a], "-e")) {
		events = 1;
		a++;
	}
	if (!events && a >= argc) {
		fprintf(stderr, "usage: zbctl [-s SOCKET] CMD [key=value ...]\n"
				"       zbctl [-s SOCKET] -e [report,device,command,network,frame]\n");
		return 2;
	}
	snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", path);
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0 || connect(fd, (struct sockaddr *)&sa, sizeof(sa))) {
		fprintf(stderr, "zbctl: %s: %s (does zigbeed run?)\n", path, strerror(errno));
		return 2;
	}
	add("{\"id\":1,\"cmd\":");
	if (events) {
		add("\"subscribe\",\"events\":");
		char kinds[256];

		add_value(a < argc ? (snprintf(kinds, sizeof(kinds), "[%s]", argv[a]), kinds)
				   : "[report,device,command,network]");
	} else {
		add_str(argv[a++]);
		for (; a < argc; a++) {
			char *eq = strchr(argv[a], '=');

			if (!eq) {
				fprintf(stderr, "zbctl: %s: not key=value\n", argv[a]);
				return 2;
			}
			*eq = 0;
			add(",");
			add_str(argv[a]);
			add(":");
			add_value(eq + 1);
		}
	}
	add("}\n");
	if (write(fd, out, olen) != (ssize_t)olen)
		return 2;
	for (;;) {
		ssize_t n;
		char *nl;

		if (!buf)
			return 2;
		if (have + 4096 > cap) {
			char *more = cap < (4u << 20) ? realloc(buf, cap * 2) : NULL;

			if (!more) {
				fprintf(stderr, "zbctl: the reply is too long\n");
				return 2;
			}
			buf = more;
			cap *= 2;
		}
		n = read(fd, buf + have, cap - 1 - have);
		if (n <= 0)
			return 2;
		have += n;
		buf[have] = 0;
		while ((nl = strchr(buf, '\n'))) {
			*nl = 0;
			if (!strncmp(buf, "{\"event\"", 8)) {
				if (events) {
					printf("%s\n", buf);
					fflush(stdout);
				}
			} else if (!events) {
				return show_reply(buf) ? 0 : 1;
			} else if (!show_reply(buf)) {
				return 1;
			}
			have -= nl + 1 - buf;
			memmove(buf, nl + 1, have + 1);
		}
	}
}
