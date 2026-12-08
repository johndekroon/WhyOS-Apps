/* SPDX-License-Identifier: MIT */
/*
 * json.h — just enough JSON for zigbeed: a parser into a tree of nodes from
 * a fixed pool, and a writer into a growing buffer.
 */
#ifndef ZB_JSON_H
#define ZB_JSON_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

enum jtype { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ };

struct jnode {
	enum jtype type;
	const char *key;	/* in an object */
	const char *str;	/* J_STR */
	double num;		/* J_NUM, J_BOOL */
	struct jnode *child, *next;
};

#ifndef JSON_NODES
#define JSON_NODES 512
#endif

struct jdoc {
	struct jnode nodes[JSON_NODES];
	int used;
	char *text;		/* a copy, unescaped in place */
	struct jnode *root;
};

/* Parses len bytes of text; returns the root or NULL. Free with json_free. */
struct jnode *json_parse(struct jdoc *d, const char *text, size_t len);
void json_free(struct jdoc *d);

struct jnode *json_get(const struct jnode *obj, const char *key);
const char *json_str(const struct jnode *obj, const char *key, const char *def);
double json_num(const struct jnode *obj, const char *key, double def);
bool json_bool(const struct jnode *obj, const char *key, bool def);
int json_len(const struct jnode *arr);

/* A writer. Commas are added between members as they come. */
struct jbuf {
	char *buf;
	size_t len, cap;
	int depth;
	bool first[32];
	bool oom;
};

void jb_init(struct jbuf *b);
void jb_free(struct jbuf *b);
void jb_obj(struct jbuf *b, const char *key);	/* key NULL: in an array, or the top */
void jb_end_obj(struct jbuf *b);
void jb_arr(struct jbuf *b, const char *key);
void jb_end_arr(struct jbuf *b);
void jb_str(struct jbuf *b, const char *key, const char *s);
void jb_strn(struct jbuf *b, const char *key, const char *s, size_t n);
void jb_int(struct jbuf *b, const char *key, long long v);
void jb_num(struct jbuf *b, const char *key, double v);
void jb_bool(struct jbuf *b, const char *key, bool v);
void jb_null(struct jbuf *b, const char *key);
void jb_hex(struct jbuf *b, const char *key, const uint8_t *data, size_t n);
void jb_raw(struct jbuf *b, const char *key, const char *json);	/* already JSON */

#endif
