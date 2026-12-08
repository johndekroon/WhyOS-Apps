/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"

/* ---- parser ------------------------------------------------------------------ */

struct parser {
	struct jdoc *d;
	char *p, *end;
};

static void ws(struct parser *ps)
{
	while (ps->p < ps->end && (*ps->p == ' ' || *ps->p == '\t' || *ps->p == '\n' || *ps->p == '\r'))
		ps->p++;
}

static struct jnode *node(struct parser *ps, enum jtype t)
{
	struct jnode *n;

	if (ps->d->used >= JSON_NODES)
		return NULL;
	n = &ps->d->nodes[ps->d->used++];
	memset(n, 0, sizeof(*n));
	n->type = t;
	return n;
}

static int hexval(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

/* Unescapes the string at ps->p (after the quote) in place; returns it. */
static char *string(struct parser *ps)
{
	char *out = ps->p, *start = ps->p;

	while (ps->p < ps->end && *ps->p != '"') {
		char c = *ps->p++;

		if (c != '\\') {
			*out++ = c;
			continue;
		}
		if (ps->p >= ps->end)
			return NULL;
		c = *ps->p++;
		switch (c) {
		case 'n': *out++ = '\n'; break;
		case 't': *out++ = '\t'; break;
		case 'r': *out++ = '\r'; break;
		case 'b': *out++ = '\b'; break;
		case 'f': *out++ = '\f'; break;
		case 'u': {
			unsigned v = 0;

			if (ps->end - ps->p < 4)
				return NULL;
			for (int i = 0; i < 4; i++) {
				int h = hexval(*ps->p++);

				if (h < 0)
					return NULL;
				v = v << 4 | h;
			}
			/* UTF-8; surrogate pairs are kept as two sequences */
			if (v < 0x80) {
				*out++ = v;
			} else if (v < 0x800) {
				*out++ = 0xc0 | v >> 6;
				*out++ = 0x80 | (v & 0x3f);
			} else {
				*out++ = 0xe0 | v >> 12;
				*out++ = 0x80 | ((v >> 6) & 0x3f);
				*out++ = 0x80 | (v & 0x3f);
			}
			break;
		}
		default: *out++ = c;
		}
	}
	if (ps->p >= ps->end)
		return NULL;
	ps->p++;	/* the closing quote */
	*out = 0;
	return start;
}

static struct jnode *value(struct parser *ps, int depth)
{
	struct jnode *n, *last = NULL;

	if (depth > 20)
		return NULL;
	ws(ps);
	if (ps->p >= ps->end)
		return NULL;
	switch (*ps->p) {
	case '{':
	case '[': {
		bool obj = *ps->p == '{';

		ps->p++;
		n = node(ps, obj ? J_OBJ : J_ARR);
		if (!n)
			return NULL;
		ws(ps);
		if (ps->p < ps->end && *ps->p == (obj ? '}' : ']')) {
			ps->p++;
			return n;
		}
		for (;;) {
			const char *key = NULL;
			struct jnode *c;

			ws(ps);
			if (obj) {
				if (ps->p >= ps->end || *ps->p != '"')
					return NULL;
				ps->p++;
				if (!(key = string(ps)))
					return NULL;
				ws(ps);
				if (ps->p >= ps->end || *ps->p != ':')
					return NULL;
				ps->p++;
			}
			if (!(c = value(ps, depth + 1)))
				return NULL;
			c->key = key;
			if (last)
				last->next = c;
			else
				n->child = c;
			last = c;
			ws(ps);
			if (ps->p < ps->end && *ps->p == ',') {
				ps->p++;
				continue;
			}
			if (ps->p < ps->end && *ps->p == (obj ? '}' : ']')) {
				ps->p++;
				return n;
			}
			return NULL;
		}
	}
	case '"':
		ps->p++;
		n = node(ps, J_STR);
		if (!n || !(n->str = string(ps)))
			return NULL;
		return n;
	case 't':
	case 'f':
	case 'n': {
		static const char *words[] = { "true", "false", "null" };

		for (int i = 0; i < 3; i++) {
			size_t l = strlen(words[i]);

			if ((size_t)(ps->end - ps->p) >= l && !strncmp(ps->p, words[i], l)) {
				ps->p += l;
				n = node(ps, i == 2 ? J_NULL : J_BOOL);
				if (n)
					n->num = i == 0;
				return n;
			}
		}
		return NULL;
	}
	default: {
		char *e;
		double v = strtod(ps->p, &e);

		if (e == ps->p || e > ps->end)
			return NULL;
		ps->p = e;
		n = node(ps, J_NUM);
		if (n)
			n->num = v;
		return n;
	}
	}
}

struct jnode *json_parse(struct jdoc *d, const char *text, size_t len)
{
	struct parser ps;

	memset(d, 0, sizeof(*d));
	d->text = malloc(len + 1);
	if (!d->text)
		return NULL;
	memcpy(d->text, text, len);
	d->text[len] = 0;
	ps.d = d;
	ps.p = d->text;
	ps.end = d->text + len;
	d->root = value(&ps, 0);
	ws(&ps);
	if (ps.p != ps.end)
		d->root = NULL;
	return d->root;
}

void json_free(struct jdoc *d)
{
	free(d->text);
	d->text = NULL;
	d->root = NULL;
}

struct jnode *json_get(const struct jnode *obj, const char *key)
{
	if (!obj || obj->type != J_OBJ)
		return NULL;
	for (struct jnode *c = obj->child; c; c = c->next)
		if (c->key && !strcmp(c->key, key))
			return c;
	return NULL;
}

const char *json_str(const struct jnode *obj, const char *key, const char *def)
{
	struct jnode *n = json_get(obj, key);

	return n && n->type == J_STR ? n->str : def;
}

double json_num(const struct jnode *obj, const char *key, double def)
{
	struct jnode *n = json_get(obj, key);

	return n && (n->type == J_NUM || n->type == J_BOOL) ? n->num : def;
}

bool json_bool(const struct jnode *obj, const char *key, bool def)
{
	struct jnode *n = json_get(obj, key);

	return n && (n->type == J_BOOL || n->type == J_NUM) ? n->num != 0 : def;
}

int json_len(const struct jnode *arr)
{
	int n = 0;

	if (!arr || (arr->type != J_ARR && arr->type != J_OBJ))
		return 0;
	for (struct jnode *c = arr->child; c; c = c->next)
		n++;
	return n;
}

/* ---- writer ------------------------------------------------------------------ */

void jb_init(struct jbuf *b)
{
	memset(b, 0, sizeof(*b));
	b->first[0] = true;
}

void jb_free(struct jbuf *b)
{
	free(b->buf);
	memset(b, 0, sizeof(*b));
}

static void put(struct jbuf *b, const char *s, size_t n)
{
	if (b->len + n + 1 > b->cap) {
		size_t cap = b->cap ? b->cap * 2 : 256;
		char *nb;

		while (cap < b->len + n + 1)
			cap *= 2;
		nb = realloc(b->buf, cap);
		if (!nb) {
			b->oom = true;
			return;
		}
		b->buf = nb;
		b->cap = cap;
	}
	memcpy(b->buf + b->len, s, n);
	b->len += n;
	b->buf[b->len] = 0;
}

static void puts_(struct jbuf *b, const char *s)
{
	put(b, s, strlen(s));
}

static void quoted(struct jbuf *b, const char *s, size_t n)
{
	put(b, "\"", 1);
	for (size_t i = 0; i < n; i++) {
		unsigned char c = s[i];
		char esc[8];

		if (c == '"' || c == '\\') {
			esc[0] = '\\';
			esc[1] = c;
			put(b, esc, 2);
		} else if (c < 0x20) {
			snprintf(esc, sizeof(esc), "\\u%04x", c);
			puts_(b, esc);
		} else {
			put(b, (const char *)&c, 1);
		}
	}
	put(b, "\"", 1);
}

static void member(struct jbuf *b, const char *key)
{
	if (!b->first[b->depth])
		put(b, ",", 1);
	b->first[b->depth] = false;
	if (key) {
		quoted(b, key, strlen(key));
		put(b, ":", 1);
	}
}

void jb_obj(struct jbuf *b, const char *key)
{
	member(b, key);
	put(b, "{", 1);
	if (b->depth < 31)
		b->depth++;
	b->first[b->depth] = true;
}

void jb_end_obj(struct jbuf *b)
{
	put(b, "}", 1);
	if (b->depth)
		b->depth--;
}

void jb_arr(struct jbuf *b, const char *key)
{
	member(b, key);
	put(b, "[", 1);
	if (b->depth < 31)
		b->depth++;
	b->first[b->depth] = true;
}

void jb_end_arr(struct jbuf *b)
{
	put(b, "]", 1);
	if (b->depth)
		b->depth--;
}

void jb_str(struct jbuf *b, const char *key, const char *s)
{
	member(b, key);
	quoted(b, s ? s : "", s ? strlen(s) : 0);
}

void jb_strn(struct jbuf *b, const char *key, const char *s, size_t n)
{
	member(b, key);
	quoted(b, s, n);
}

void jb_int(struct jbuf *b, const char *key, long long v)
{
	char s[32];

	member(b, key);
	snprintf(s, sizeof(s), "%lld", v);
	puts_(b, s);
}

void jb_num(struct jbuf *b, const char *key, double v)
{
	char s[32];

	member(b, key);
	snprintf(s, sizeof(s), "%.10g", v);
	puts_(b, s);
}

void jb_bool(struct jbuf *b, const char *key, bool v)
{
	member(b, key);
	puts_(b, v ? "true" : "false");
}

void jb_null(struct jbuf *b, const char *key)
{
	member(b, key);
	puts_(b, "null");
}

void jb_hex(struct jbuf *b, const char *key, const uint8_t *data, size_t n)
{
	static const char digits[] = "0123456789abcdef";

	member(b, key);
	put(b, "\"", 1);
	for (size_t i = 0; i < n; i++) {
		char h[2] = { digits[data[i] >> 4], digits[data[i] & 15] };

		put(b, h, 2);
	}
	put(b, "\"", 1);
}

void jb_raw(struct jbuf *b, const char *key, const char *json)
{
	member(b, key);
	puts_(b, json);
}
