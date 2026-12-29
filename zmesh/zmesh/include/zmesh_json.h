/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * zmesh_json.h — Zero-malloc depth-aware RFC 8259 JSON parser & bounds-safe
 *                truncation-resilient streaming JSON writer (FG-AC-08 / FG-AC-09).
 *
 * Strictly POSIX C11, zero external libraries, zero floating-point types.
 */
#ifndef ZMESH_JSON_H
#define ZMESH_JSON_H

#include "zmesh_common.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ZMESH_JSON_MAX_DEPTH 24U

struct zmesh_jspan {
	const char *ptr;
	size_t      len;
};

struct zmesh_jarr_iter {
	const char *cur;
	const char *end;
	bool        valid;
};

struct zmesh_jbuf {
	char     *buf;
	size_t    cap;
	size_t    len;
	uint8_t   depth;
	uint8_t   skip_depth;
	bool      truncated;
	uint32_t  has_item_mask;
	char      stack[ZMESH_JSON_MAX_DEPTH];
	size_t    ckpt_len[ZMESH_JSON_MAX_DEPTH];
	uint32_t  ckpt_mask[ZMESH_JSON_MAX_DEPTH];
};

/* Construct a span from a NUL-terminated C string */
struct zmesh_jspan zmesh_json_from_cstr(const char *s);

/* Full non-recursive RFC 8259 syntax & nesting validator (zero malloc, zero float) */
bool zmesh_json_validate(struct zmesh_jspan sp);

/* Capture one complete JSON value starting at @p up to @end */
bool zmesh_json_capture_value(const char *p, const char *end,
			      struct zmesh_jspan *val_out);

/*
 * Lookup ONLY direct child key (depth == 1) inside an object span `{ ... }`.
 * Mathematically immune to nested child-object key collisions (GAP-AC-02).
 */
bool zmesh_json_obj_find(struct zmesh_jspan obj, const char *key,
			 struct zmesh_jspan *val_out);

/* Array direct-child iterator (`[ elem0, elem1, ... ]`) */
bool zmesh_json_arr_init(struct zmesh_jspan arr, struct zmesh_jarr_iter *it);
bool zmesh_json_arr_next(struct zmesh_jarr_iter *it, struct zmesh_jspan *elem_out);

/* Typed value decoders on a captured value span */
bool zmesh_json_span_is_null(struct zmesh_jspan val);
bool zmesh_json_span_str(struct zmesh_jspan val, char *out, size_t cap);
bool zmesh_json_span_bool(struct zmesh_jspan val, bool *out);
bool zmesh_json_span_i64(struct zmesh_jspan val, int64_t *out);
bool zmesh_json_span_u32(struct zmesh_jspan val, uint32_t *out);
bool zmesh_json_span_i32(struct zmesh_jspan val, int32_t *out);

/* Convenience direct object field extractors */
bool zmesh_json_get_str(struct zmesh_jspan obj, const char *key,
			char *out, size_t cap);
bool zmesh_json_get_bool(struct zmesh_jspan obj, const char *key, bool *out);
bool zmesh_json_get_u32(struct zmesh_jspan obj, const char *key, uint32_t *out);
bool zmesh_json_get_i32(struct zmesh_jspan obj, const char *key, int32_t *out);

/* Bounds-safe, atomic-container truncation-safe streaming JSON writer */
void zmesh_jbuf_init(struct zmesh_jbuf *jb, char *buf, size_t cap);
bool zmesh_jbuf_obj_open(struct zmesh_jbuf *jb);
bool zmesh_jbuf_key_obj_open(struct zmesh_jbuf *jb, const char *key);
void zmesh_jbuf_obj_close(struct zmesh_jbuf *jb);
bool zmesh_jbuf_arr_open(struct zmesh_jbuf *jb);
bool zmesh_jbuf_key_arr_open(struct zmesh_jbuf *jb, const char *key);
void zmesh_jbuf_arr_close(struct zmesh_jbuf *jb);

bool zmesh_jbuf_kv_str(struct zmesh_jbuf *jb, const char *key, const char *val);
bool zmesh_jbuf_kv_u32(struct zmesh_jbuf *jb, const char *key, uint32_t val);
bool zmesh_jbuf_kv_u64(struct zmesh_jbuf *jb, const char *key, uint64_t val);
bool zmesh_jbuf_kv_i32(struct zmesh_jbuf *jb, const char *key, int32_t val);
bool zmesh_jbuf_kv_bool(struct zmesh_jbuf *jb, const char *key, bool val);
bool zmesh_jbuf_kv_null(struct zmesh_jbuf *jb, const char *key);

bool zmesh_jbuf_str(struct zmesh_jbuf *jb, const char *val);
bool zmesh_jbuf_u32(struct zmesh_jbuf *jb, uint32_t val);
bool zmesh_jbuf_i32(struct zmesh_jbuf *jb, int32_t val);
bool zmesh_jbuf_bool(struct zmesh_jbuf *jb, bool val);
bool zmesh_jbuf_finish(struct zmesh_jbuf *jb);

#ifdef __cplusplus
}
#endif

#endif /* ZMESH_JSON_H */
