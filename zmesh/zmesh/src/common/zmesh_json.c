/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * zmesh_json.c — Zero-malloc depth-aware RFC 8259 JSON parser & bounds-safe
 *                truncation-resilient streaming JSON writer (FG-AC-08 / FG-AC-09).
 *
 * Strictly POSIX C11, zero external libraries, zero floating-point types,
 * non-recursive state machine keeping AArch64 stack frames <= 384 B.
 */
#include "zmesh_json.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

static inline bool is_json_ws(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static const char *skip_ws(const char *p, const char *end)
{
	while (p < end && is_json_ws(*p))
		p++;
	return p;
}

static int hex_nibble(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return 10 + (c - 'a');
	if (c >= 'A' && c <= 'F')
		return 10 + (c - 'A');
	return -1;
}

/*
 * Validate and advance past a JSON string starting at opening '"'.
 * Returns pointer one past closing '"', or NULL on malformed escape/control/EOF.
 */
static const char *scan_json_string(const char *p, const char *end)
{
	if (p >= end || *p != '"')
		return NULL;
	p++;
	while (p < end) {
		unsigned char c = (unsigned char)*p;
		if (c < 0x20U)
			return NULL; /* RFC 8259 §7: unescaped control chars forbidden */
		if (c == '"')
			return p + 1;
		if (c == '\\') {
			p++;
			if (p >= end)
				return NULL;
			switch (*p) {
			case '"':
			case '\\':
			case '/':
			case 'b':
			case 'f':
			case 'n':
			case 'r':
			case 't':
				p++;
				break;
			case 'u':
				if (p + 4 >= end ||
				    hex_nibble(p[1]) < 0 || hex_nibble(p[2]) < 0 ||
				    hex_nibble(p[3]) < 0 || hex_nibble(p[4]) < 0)
					return NULL;
				p += 5;
				break;
			default:
				return NULL;
			}
			continue;
		}
		p++;
	}
	return NULL;
}

/*
 * Validate and advance past an RFC 8259 JSON number using pure integer/char rules
 * (strictly ZERO float/double!).
 */
static const char *scan_json_number(const char *p, const char *end)
{
	if (p >= end)
		return NULL;
	if (*p == '-') {
		p++;
		if (p >= end)
			return NULL;
	}
	if (*p == '0') {
		p++;
		if (p < end && (*p >= '0' && *p <= '9'))
			return NULL; /* Leading zero forbidden */
	} else if (*p >= '1' && *p <= '9') {
		while (p < end && (*p >= '0' && *p <= '9'))
			p++;
	} else {
		return NULL;
	}

	if (p < end && *p == '.') {
		p++;
		if (p >= end || *p < '0' || *p > '9')
			return NULL;
		while (p < end && (*p >= '0' && *p <= '9'))
			p++;
	}
	if (p < end && (*p == 'e' || *p == 'E')) {
		p++;
		if (p < end && (*p == '+' || *p == '-'))
			p++;
		if (p >= end || *p < '0' || *p > '9')
			return NULL;
		while (p < end && (*p >= '0' && *p <= '9'))
			p++;
	}
	return p;
}

static size_t encode_utf8_cp(uint32_t cp, char out[4])
{
	if (cp <= 0x7FU) {
		out[0] = (char)cp;
		return 1U;
	}
	if (cp <= 0x7FFU) {
		out[0] = (char)(0xC0U | ((cp >> 6) & 0x1FU));
		out[1] = (char)(0x80U | (cp & 0x3FU));
		return 2U;
	}
	out[0] = (char)(0xE0U | ((cp >> 12) & 0x0FU));
	out[1] = (char)(0x80U | ((cp >> 6) & 0x3FU));
	out[2] = (char)(0x80U | (cp & 0x3FU));
	return 3U;
}

/* Decode raw JSON string content [s_start, s_end) (excluding outer quotes) */
static bool unescape_json_str(const char *s_start, const char *s_end,
			      char *out, size_t cap)
{
	const char *p = s_start;
	size_t w = 0U;

	if (!out || cap == 0U)
		return false;

	while (p < s_end) {
		char ch = *p;
		if (ch == '\\') {
			char u8[4];
			size_t ulen = 1U;

			p++;
			if (p >= s_end)
				return false;
			switch (*p) {
			case '"':  u8[0] = '"';  break;
			case '\\': u8[0] = '\\'; break;
			case '/':  u8[0] = '/';  break;
			case 'b':  u8[0] = '\b'; break;
			case 'f':  u8[0] = '\f'; break;
			case 'n':  u8[0] = '\n'; break;
			case 'r':  u8[0] = '\r'; break;
			case 't':  u8[0] = '\t'; break;
			case 'u': {
				int n0, n1, n2, n3;
				uint32_t cp;
				if (p + 4 >= s_end)
					return false;
				n0 = hex_nibble(p[1]);
				n1 = hex_nibble(p[2]);
				n2 = hex_nibble(p[3]);
				n3 = hex_nibble(p[4]);
				if (n0 < 0 || n1 < 0 || n2 < 0 || n3 < 0)
					return false;
				cp = ((uint32_t)n0 << 12) | ((uint32_t)n1 << 8) |
				     ((uint32_t)n2 << 4)  | (uint32_t)n3;
				if (cp == 0U)
					cp = 0xFFFD; /* Reject embedded NUL truncation */
				ulen = encode_utf8_cp(cp, u8);
				p += 4;
				break;
			}
			default:
				return false;
			}
			if (w + ulen >= cap) {
				out[w] = '\0';
				return false;
			}
			memcpy(out + w, u8, ulen);
			w += ulen;
			p++;
			continue;
		}
		if (w + 1U >= cap) {
			out[w] = '\0';
			return false;
		}
		out[w++] = ch;
		p++;
	}
	out[w] = '\0';
	return true;
}

static bool json_key_matches(const char *s_start, const char *s_end, const char *key)
{
	size_t raw_len = (size_t)(s_end - s_start);
	size_t klen = strlen(key);
	char decoded[96];

	if (!memchr(s_start, '\\', raw_len))
		return raw_len == klen && memcmp(s_start, key, klen) == 0;
	if (klen >= sizeof(decoded))
		return false;
	return unescape_json_str(s_start, s_end, decoded, sizeof(decoded)) &&
	       strcmp(decoded, key) == 0;
}

struct zmesh_jspan zmesh_json_from_cstr(const char *s)
{
	struct zmesh_jspan sp = { NULL, 0U };

	if (s) {
		sp.ptr = s;
		sp.len = strlen(s);
	}
	return sp;
}

/*
 * Non-recursive RFC 8259 value capturer & syntax validator.
 * Uses a tiny 24-byte container stack so arbitrary input never blows the stack.
 */
enum jval_state {
	JST_EXPECT_VAL = 0,
	JST_AFTER_VAL  = 1,
	JST_EXPECT_KEY = 2
};

static const char *scan_one_value(const char *start, const char *end)
{
	char stack[ZMESH_JSON_MAX_DEPTH];
	uint8_t depth = 0U;
	enum jval_state st = JST_EXPECT_VAL;
	const char *p = skip_ws(start, end);

	if (p >= end)
		return NULL;

	for (;;) {
		p = skip_ws(p, end);
		if (p >= end)
			return NULL;

		if (st == JST_EXPECT_KEY) {
			const char *ke;
			if (*p != '"')
				return NULL;
			ke = scan_json_string(p, end);
			if (!ke)
				return NULL;
			p = skip_ws(ke, end);
			if (p >= end || *p != ':')
				return NULL;
			p++;
			st = JST_EXPECT_VAL;
			continue;
		}

		if (st == JST_EXPECT_VAL) {
			char c = *p;
			if (c == '{') {
				if (depth >= ZMESH_JSON_MAX_DEPTH)
					return NULL;
				stack[depth++] = '{';
				p = skip_ws(p + 1, end);
				if (p >= end)
					return NULL;
				if (*p == '}') {
					depth--;
					p++;
					if (depth == 0U)
						return p;
					st = JST_AFTER_VAL;
				} else {
					st = JST_EXPECT_KEY;
				}
				continue;
			}
			if (c == '[') {
				if (depth >= ZMESH_JSON_MAX_DEPTH)
					return NULL;
				stack[depth++] = '[';
				p = skip_ws(p + 1, end);
				if (p >= end)
					return NULL;
				if (*p == ']') {
					depth--;
					p++;
					if (depth == 0U)
						return p;
					st = JST_AFTER_VAL;
				} else {
					st = JST_EXPECT_VAL;
				}
				continue;
			}
			if (c == '"') {
				p = scan_json_string(p, end);
			} else if (c == '-' || (c >= '0' && c <= '9')) {
				p = scan_json_number(p, end);
			} else if ((size_t)(end - p) >= 4U && memcmp(p, "true", 4U) == 0) {
				p += 4;
			} else if ((size_t)(end - p) >= 5U && memcmp(p, "false", 5U) == 0) {
				p += 5;
			} else if ((size_t)(end - p) >= 4U && memcmp(p, "null", 4U) == 0) {
				p += 4;
			} else {
				return NULL;
			}
			if (!p)
				return NULL;
			if (depth == 0U)
				return p;
			st = JST_AFTER_VAL;
			continue;
		}

		/* JST_AFTER_VAL inside an open '{' or '[' */
		if (*p == ',') {
			p++;
			st = (stack[depth - 1U] == '{') ? JST_EXPECT_KEY : JST_EXPECT_VAL;
			continue;
		}
		if ((*p == '}' && stack[depth - 1U] == '{') ||
		    (*p == ']' && stack[depth - 1U] == '[')) {
			depth--;
			p++;
			if (depth == 0U)
				return p;
			st = JST_AFTER_VAL;
			continue;
		}
		return NULL;
	}
}

bool zmesh_json_capture_value(const char *p, const char *end,
			      struct zmesh_jspan *val_out)
{
	const char *vstart, *vend;

	if (!p || !end || p >= end)
		return false;
	vstart = skip_ws(p, end);
	if (vstart >= end)
		return false;
	vend = scan_one_value(vstart, end);
	if (!vend)
		return false;
	if (val_out) {
		val_out->ptr = vstart;
		val_out->len = (size_t)(vend - vstart);
	}
	return true;
}

bool zmesh_json_validate(struct zmesh_jspan sp)
{
	const char *end, *vend;

	if (!sp.ptr || sp.len == 0U)
		return false;
	end = sp.ptr + sp.len;
	vend = scan_one_value(sp.ptr, end);
	if (!vend)
		return false;
	vend = skip_ws(vend, end);
	return vend == end;
}

bool zmesh_json_obj_find(struct zmesh_jspan obj, const char *key,
			 struct zmesh_jspan *val_out)
{
	const char *p, *end;

	if (!obj.ptr || obj.len < 2U || !key)
		return false;

	end = obj.ptr + obj.len;
	p = skip_ws(obj.ptr, end);
	if (p >= end || *p != '{')
		return false;
	p = skip_ws(p + 1, end);
	if (p >= end || *p == '}')
		return false;

	for (;;) {
		const char *k_start, *k_end;
		struct zmesh_jspan vspan;

		if (*p != '"')
			return false;
		k_start = p + 1;
		k_end = scan_json_string(p, end);
		if (!k_end)
			return false;

		p = skip_ws(k_end, end);
		if (p >= end || *p != ':')
			return false;
		p = skip_ws(p + 1, end);
		if (!zmesh_json_capture_value(p, end, &vspan))
			return false;

		if (json_key_matches(k_start, k_end - 1, key)) {
			if (val_out)
				*val_out = vspan;
			return true;
		}

		p = skip_ws(vspan.ptr + vspan.len, end);
		if (p >= end)
			return false;
		if (*p == ',') {
			p = skip_ws(p + 1, end);
			if (p >= end || *p == '}')
				return false; /* trailing comma invalid */
			continue;
		}
		if (*p == '}')
			return false;
		return false;
	}
}

bool zmesh_json_arr_init(struct zmesh_jspan arr, struct zmesh_jarr_iter *it)
{
	const char *p, *end;

	if (!it)
		return false;
	memset(it, 0, sizeof(*it));
	if (!arr.ptr || arr.len < 2U)
		return false;

	end = arr.ptr + arr.len;
	p = skip_ws(arr.ptr, end);
	if (p >= end || *p != '[')
		return false;
	/* Validate entire array span up front so iteration cannot encounter mid-stream corruption */
	if (!zmesh_json_validate(arr))
		return false;

	p = skip_ws(p + 1, end);
	it->cur = p;
	it->end = end;
	it->valid = true;
	return true;
}

bool zmesh_json_arr_next(struct zmesh_jarr_iter *it, struct zmesh_jspan *elem_out)
{
	struct zmesh_jspan vspan;
	const char *p;

	if (!it || !it->valid || !it->cur || it->cur >= it->end)
		return false;

	p = skip_ws(it->cur, it->end);
	if (p >= it->end || *p == ']') {
		it->cur = it->end;
		return false;
	}
	if (!zmesh_json_capture_value(p, it->end, &vspan)) {
		it->valid = false;
		return false;
	}
	p = skip_ws(vspan.ptr + vspan.len, it->end);
	if (p < it->end && *p == ',')
		p = skip_ws(p + 1, it->end);
	it->cur = p;
	if (elem_out)
		*elem_out = vspan;
	return true;
}

bool zmesh_json_span_is_null(struct zmesh_jspan val)
{
	const char *p, *end;

	if (!val.ptr || val.len < 4U)
		return false;
	end = val.ptr + val.len;
	p = skip_ws(val.ptr, end);
	if ((size_t)(end - p) < 4U || memcmp(p, "null", 4U) != 0)
		return false;
	return skip_ws(p + 4, end) == end;
}

bool zmesh_json_span_str(struct zmesh_jspan val, char *out, size_t cap)
{
	const char *p, *end, *se;

	if (!val.ptr || !out || cap == 0U)
		return false;
	out[0] = '\0';
	end = val.ptr + val.len;
	p = skip_ws(val.ptr, end);
	if (p >= end || *p != '"')
		return false;
	se = scan_json_string(p, end);
	if (!se || skip_ws(se, end) != end)
		return false;
	return unescape_json_str(p + 1, se - 1, out, cap);
}

bool zmesh_json_span_bool(struct zmesh_jspan val, bool *out)
{
	const char *p, *end;
	char sbuf[16];

	if (!val.ptr || !out)
		return false;
	end = val.ptr + val.len;
	p = skip_ws(val.ptr, end);
	if ((size_t)(end - p) >= 4U && memcmp(p, "true", 4U) == 0 &&
	    skip_ws(p + 4, end) == end) {
		*out = true;
		return true;
	}
	if ((size_t)(end - p) >= 5U && memcmp(p, "false", 5U) == 0 &&
	    skip_ws(p + 5, end) == end) {
		*out = false;
		return true;
	}
	if (p < end && (*p == '1' || *p == '0') && skip_ws(p + 1, end) == end) {
		*out = (*p == '1');
		return true;
	}
	if (zmesh_json_span_str(val, sbuf, sizeof(sbuf))) {
		if (strcmp(sbuf, "1") == 0 || strcmp(sbuf, "true") == 0 ||
		    strcmp(sbuf, "on") == 0 || strcmp(sbuf, "yes") == 0) {
			*out = true;
			return true;
		}
		if (strcmp(sbuf, "0") == 0 || strcmp(sbuf, "false") == 0 ||
		    strcmp(sbuf, "off") == 0 || strcmp(sbuf, "no") == 0) {
			*out = false;
			return true;
		}
	}
	return false;
}

static bool parse_strict_i64(const char *s, size_t len, int64_t *out)
{
	size_t i = 0U;
	bool neg = false;
	uint64_t acc = 0ULL;
	uint64_t lim;

	if (!s || len == 0U || !out)
		return false;
	if (s[0] == '-') {
		neg = true;
		i++;
	} else if (s[0] == '+') {
		i++;
	}
	if (i >= len)
		return false;
	lim = neg ? ((uint64_t)INT64_MAX + 1ULL) : (uint64_t)INT64_MAX;
	for (; i < len; ++i) {
		uint64_t d;
		if (s[i] < '0' || s[i] > '9')
			return false;
		d = (uint64_t)(s[i] - '0');
		if (acc > (lim - d) / 10ULL)
			return false;
		acc = acc * 10ULL + d;
	}
	if (neg) {
		if (acc == (uint64_t)INT64_MAX + 1ULL)
			*out = INT64_MIN;
		else
			*out = -(int64_t)acc;
	} else {
		*out = (int64_t)acc;
	}
	return true;
}

bool zmesh_json_span_i64(struct zmesh_jspan val, int64_t *out)
{
	const char *p, *end, *q;
	char sbuf[32];

	if (!val.ptr || !out)
		return false;
	end = val.ptr + val.len;
	p = skip_ws(val.ptr, end);
	if (p >= end)
		return false;
	if (*p == '"') {
		if (!zmesh_json_span_str(val, sbuf, sizeof(sbuf)))
			return false;
		return parse_strict_i64(sbuf, strlen(sbuf), out);
	}
	q = scan_json_number(p, end);
	if (!q || skip_ws(q, end) != end)
		return false;
	return parse_strict_i64(p, (size_t)(q - p), out);
}

bool zmesh_json_span_u32(struct zmesh_jspan val, uint32_t *out)
{
	int64_t v = 0;

	if (!out || !zmesh_json_span_i64(val, &v) || v < 0 || v > (int64_t)UINT32_MAX)
		return false;
	*out = (uint32_t)v;
	return true;
}

bool zmesh_json_span_i32(struct zmesh_jspan val, int32_t *out)
{
	int64_t v = 0;

	if (!out || !zmesh_json_span_i64(val, &v) || v < INT32_MIN || v > INT32_MAX)
		return false;
	*out = (int32_t)v;
	return true;
}

bool zmesh_json_get_str(struct zmesh_jspan obj, const char *key,
			char *out, size_t cap)
{
	struct zmesh_jspan v;

	return zmesh_json_obj_find(obj, key, &v) && zmesh_json_span_str(v, out, cap);
}

bool zmesh_json_get_bool(struct zmesh_jspan obj, const char *key, bool *out)
{
	struct zmesh_jspan v;

	return zmesh_json_obj_find(obj, key, &v) && zmesh_json_span_bool(v, out);
}

bool zmesh_json_get_u32(struct zmesh_jspan obj, const char *key, uint32_t *out)
{
	struct zmesh_jspan v;

	return zmesh_json_obj_find(obj, key, &v) && zmesh_json_span_u32(v, out);
}

bool zmesh_json_get_i32(struct zmesh_jspan obj, const char *key, int32_t *out)
{
	struct zmesh_jspan v;

	return zmesh_json_obj_find(obj, key, &v) && zmesh_json_span_i32(v, out);
}

/* ---------------- Streaming Bounds-Safe & Truncation-Safe Writer ---------------- */

void zmesh_jbuf_init(struct zmesh_jbuf *jb, char *buf, size_t cap)
{
	if (!jb)
		return;
	memset(jb, 0, sizeof(*jb));
	jb->buf = buf;
	jb->cap = cap;
	if (buf && cap > 0U)
		buf[0] = '\0';
	else
		jb->truncated = true;
}

static size_t json_escaped_len(const char *s)
{
	size_t n = 0U;

	if (!s)
		return 0U;
	for (; *s; ++s) {
		unsigned char c = (unsigned char)*s;
		if (c == '"' || c == '\\' || c == '\b' || c == '\f' ||
		    c == '\n' || c == '\r' || c == '\t')
			n += 2U;
		else if (c < 0x20U)
			n += 6U;
		else
			n += 1U;
	}
	return n;
}

static void append_escaped_unchecked(struct zmesh_jbuf *jb, const char *s)
{
	static const char hex[] = "0123456789abcdef";

	if (!s)
		return;
	for (; *s; ++s) {
		unsigned char c = (unsigned char)*s;
		switch (c) {
		case '"':  jb->buf[jb->len++] = '\\'; jb->buf[jb->len++] = '"';  break;
		case '\\': jb->buf[jb->len++] = '\\'; jb->buf[jb->len++] = '\\'; break;
		case '\b': jb->buf[jb->len++] = '\\'; jb->buf[jb->len++] = 'b';  break;
		case '\f': jb->buf[jb->len++] = '\\'; jb->buf[jb->len++] = 'f';  break;
		case '\n': jb->buf[jb->len++] = '\\'; jb->buf[jb->len++] = 'n';  break;
		case '\r': jb->buf[jb->len++] = '\\'; jb->buf[jb->len++] = 'r';  break;
		case '\t': jb->buf[jb->len++] = '\\'; jb->buf[jb->len++] = 't';  break;
		default:
			if (c < 0x20U) {
				jb->buf[jb->len++] = '\\';
				jb->buf[jb->len++] = 'u';
				jb->buf[jb->len++] = '0';
				jb->buf[jb->len++] = '0';
				jb->buf[jb->len++] = hex[(c >> 4) & 0x0FU];
				jb->buf[jb->len++] = hex[c & 0x0FU];
			} else {
				jb->buf[jb->len++] = (char)c;
			}
			break;
		}
	}
}

/*
 * Reserve space for @need payload bytes PLUS closing brackets for all open
 * containers (`jb->depth + extra_close`) + NUL byte.
 * If inside an array-element object (`[..., { ... }`), rolls back the partial
 * array element cleanly on overflow so the output array contains only 100%
 * complete elements and remains strictly valid JSON!
 */
static bool jbuf_reserve_or_abort(struct zmesh_jbuf *jb, size_t need, size_t extra_close)
{
	size_t tail;

	if (!jb || !jb->buf || jb->skip_depth > 0U)
		return false;
	tail = (size_t)jb->depth + extra_close + 1U;
	if (jb->len + need + tail <= jb->cap)
		return true;

	jb->truncated = true;
	/* If currently populating an object/array that is an element of a parent array, roll it back! */
	if (jb->depth >= 2U && jb->stack[jb->depth - 2U] == '[') {
		uint8_t top = (uint8_t)(jb->depth - 1U);
		jb->len = jb->ckpt_len[top];
		jb->has_item_mask = jb->ckpt_mask[top];
		jb->buf[jb->len] = '\0';
		jb->depth--;
		jb->skip_depth = 1U;
	}
	return false;
}

static size_t comma_cost(const struct zmesh_jbuf *jb)
{
	if (jb->depth == 0U)
		return 0U;
	return ((jb->has_item_mask >> (jb->depth - 1U)) & 1U) ? 1U : 0U;
}

static void emit_comma_and_mark(struct zmesh_jbuf *jb)
{
	if (jb->depth == 0U)
		return;
	if ((jb->has_item_mask >> (jb->depth - 1U)) & 1U)
		jb->buf[jb->len++] = ',';
	else
		jb->has_item_mask |= (1U << (jb->depth - 1U));
}

static bool jbuf_open_container(struct zmesh_jbuf *jb, const char *key, char open_ch)
{
	size_t kcost = 0U, ccost, save_len;
	uint32_t save_mask;

	if (!jb || !jb->buf)
		return false;
	if (jb->skip_depth > 0U) {
		jb->skip_depth++;
		return false;
	}
	if (jb->truncated && jb->depth >= 1U && jb->stack[jb->depth - 1U] == '[') {
		jb->skip_depth = 1U;
		return false;
	}
	if (jb->depth >= ZMESH_JSON_MAX_DEPTH) {
		jb->truncated = true;
		jb->skip_depth = 1U;
		return false;
	}

	ccost = comma_cost(jb);
	if (key)
		kcost = 2U + json_escaped_len(key) + 1U; /* "key": */

	if (!jbuf_reserve_or_abort(jb, ccost + kcost + 1U, 1U)) {
		if (jb->skip_depth == 0U)
			jb->skip_depth = 1U;
		else
			jb->skip_depth++; /* already rolled back parent, also absorb this child */
		return false;
	}

	save_len = jb->len;
	save_mask = jb->has_item_mask;

	emit_comma_and_mark(jb);
	if (key) {
		jb->buf[jb->len++] = '"';
		append_escaped_unchecked(jb, key);
		jb->buf[jb->len++] = '"';
		jb->buf[jb->len++] = ':';
	}
	jb->buf[jb->len++] = open_ch;
	jb->buf[jb->len] = '\0';

	jb->ckpt_len[jb->depth] = save_len;
	jb->ckpt_mask[jb->depth] = save_mask;
	jb->stack[jb->depth] = open_ch;
	jb->has_item_mask &= ~(1U << jb->depth);
	jb->depth++;
	return true;
}

static void jbuf_close_container(struct zmesh_jbuf *jb, char close_ch)
{
	if (!jb || !jb->buf)
		return;
	if (jb->skip_depth > 0U) {
		jb->skip_depth--;
		return;
	}
	if (jb->depth == 0U)
		return;
	jb->depth--;
	if (jb->len + 1U < jb->cap) {
		jb->buf[jb->len++] = close_ch;
		jb->buf[jb->len] = '\0';
	}
}

bool zmesh_jbuf_obj_open(struct zmesh_jbuf *jb)
{
	return jbuf_open_container(jb, NULL, '{');
}

bool zmesh_jbuf_key_obj_open(struct zmesh_jbuf *jb, const char *key)
{
	return jbuf_open_container(jb, key ? key : "", '{');
}

void zmesh_jbuf_obj_close(struct zmesh_jbuf *jb)
{
	jbuf_close_container(jb, '}');
}

bool zmesh_jbuf_arr_open(struct zmesh_jbuf *jb)
{
	return jbuf_open_container(jb, NULL, '[');
}

bool zmesh_jbuf_key_arr_open(struct zmesh_jbuf *jb, const char *key)
{
	return jbuf_open_container(jb, key ? key : "", '[');
}

void zmesh_jbuf_arr_close(struct zmesh_jbuf *jb)
{
	jbuf_close_container(jb, ']');
}

static bool jbuf_write_raw_token(struct zmesh_jbuf *jb, const char *key,
				 const char *tok, size_t tok_len)
{
	size_t ccost, kcost = 0U;

	if (!jb || !jb->buf || jb->skip_depth > 0U)
		return false;
	ccost = comma_cost(jb);
	if (key)
		kcost = 2U + json_escaped_len(key) + 1U;
	if (!jbuf_reserve_or_abort(jb, ccost + kcost + tok_len, 0U))
		return false;

	emit_comma_and_mark(jb);
	if (key) {
		jb->buf[jb->len++] = '"';
		append_escaped_unchecked(jb, key);
		jb->buf[jb->len++] = '"';
		jb->buf[jb->len++] = ':';
	}
	memcpy(jb->buf + jb->len, tok, tok_len);
	jb->len += tok_len;
	jb->buf[jb->len] = '\0';
	return true;
}

static bool jbuf_write_str_item(struct zmesh_jbuf *jb, const char *key, const char *val)
{
	const char *v = val ? val : "";
	size_t ccost, kcost = 0U, vcost;

	if (!jb || !jb->buf || jb->skip_depth > 0U)
		return false;
	ccost = comma_cost(jb);
	if (key)
		kcost = 2U + json_escaped_len(key) + 1U;
	vcost = 2U + json_escaped_len(v);
	if (!jbuf_reserve_or_abort(jb, ccost + kcost + vcost, 0U))
		return false;

	emit_comma_and_mark(jb);
	if (key) {
		jb->buf[jb->len++] = '"';
		append_escaped_unchecked(jb, key);
		jb->buf[jb->len++] = '"';
		jb->buf[jb->len++] = ':';
	}
	jb->buf[jb->len++] = '"';
	append_escaped_unchecked(jb, v);
	jb->buf[jb->len++] = '"';
	jb->buf[jb->len] = '\0';
	return true;
}

bool zmesh_jbuf_kv_str(struct zmesh_jbuf *jb, const char *key, const char *val)
{
	return jbuf_write_str_item(jb, key ? key : "", val);
}

bool zmesh_jbuf_kv_u32(struct zmesh_jbuf *jb, const char *key, uint32_t val)
{
	char num[16];
	int n = snprintf(num, sizeof(num), "%u", (unsigned)val);

	return n > 0 && jbuf_write_raw_token(jb, key ? key : "", num, (size_t)n);
}

bool zmesh_jbuf_kv_u64(struct zmesh_jbuf *jb, const char *key, uint64_t val)
{
	char num[24];
	int n = snprintf(num, sizeof(num), "%llu", (unsigned long long)val);

	return n > 0 && jbuf_write_raw_token(jb, key ? key : "", num, (size_t)n);
}

bool zmesh_jbuf_kv_i32(struct zmesh_jbuf *jb, const char *key, int32_t val)
{
	char num[16];
	int n = snprintf(num, sizeof(num), "%d", (int)val);

	return n > 0 && jbuf_write_raw_token(jb, key ? key : "", num, (size_t)n);
}

bool zmesh_jbuf_kv_bool(struct zmesh_jbuf *jb, const char *key, bool val)
{
	return jbuf_write_raw_token(jb, key ? key : "",
				    val ? "true" : "false", val ? 4U : 5U);
}

bool zmesh_jbuf_kv_null(struct zmesh_jbuf *jb, const char *key)
{
	return jbuf_write_raw_token(jb, key ? key : "", "null", 4U);
}

bool zmesh_jbuf_str(struct zmesh_jbuf *jb, const char *val)
{
	return jbuf_write_str_item(jb, NULL, val);
}

bool zmesh_jbuf_u32(struct zmesh_jbuf *jb, uint32_t val)
{
	char num[16];
	int n = snprintf(num, sizeof(num), "%u", (unsigned)val);

	return n > 0 && jbuf_write_raw_token(jb, NULL, num, (size_t)n);
}

bool zmesh_jbuf_i32(struct zmesh_jbuf *jb, int32_t val)
{
	char num[16];
	int n = snprintf(num, sizeof(num), "%d", (int)val);

	return n > 0 && jbuf_write_raw_token(jb, NULL, num, (size_t)n);
}

bool zmesh_jbuf_bool(struct zmesh_jbuf *jb, bool val)
{
	return jbuf_write_raw_token(jb, NULL, val ? "true" : "false", val ? 4U : 5U);
}

bool zmesh_jbuf_finish(struct zmesh_jbuf *jb)
{
	if (!jb || !jb->buf || jb->cap == 0U)
		return false;
	jb->skip_depth = 0U;
	while (jb->depth > 0U) {
		char close_ch = (jb->stack[jb->depth - 1U] == '{') ? '}' : ']';
		jbuf_close_container(jb, close_ch);
	}
	return jb->len > 0U;
}
