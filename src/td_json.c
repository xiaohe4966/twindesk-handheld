#include "td_json.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* 结构体                                                              */
/* ------------------------------------------------------------------ */

struct td_json {
    td_json_type type;
    double num;      /* NUM: 数值 */
    int bval;        /* BOOL */
    char *str;       /* STR: 解码后的字符串；RAW: 原始 JSON 文本 */
    char *numtext;   /* NUM: 原始字面量（保证往返输出不变形） */
    /* 对象 */
    char **keys;
    td_json **vals;
    size_t count, cap;
    /* 数组 */
    td_json **items;
    size_t nitems, capitems;
};

#define TD_JSON_MAX_DEPTH 200

/* ------------------------------------------------------------------ */
/* 小工具：可增长字符串缓冲                                              */
/* ------------------------------------------------------------------ */

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} sbuf;

static int sb_reserve(sbuf *b, size_t extra) {
    if (b->len + extra + 1 <= b->cap) return 0;
    size_t ncap = b->cap ? b->cap : 64;
    while (ncap < b->len + extra + 1) ncap *= 2;
    char *nb = (char *)realloc(b->buf, ncap);
    if (!nb) return -1;
    b->buf = nb;
    b->cap = ncap;
    return 0;
}

static int sb_push(sbuf *b, char c) {
    if (sb_reserve(b, 1) != 0) return -1;
    b->buf[b->len++] = c;
    b->buf[b->len] = '\0';
    return 0;
}

static int sb_append(sbuf *b, const char *s, size_t n) {
    if (sb_reserve(b, n) != 0) return -1;
    memcpy(b->buf + b->len, s, n);
    b->len += n;
    b->buf[b->len] = '\0';
    return 0;
}

static void sb_free(sbuf *b) {
    free(b->buf);
    b->buf = NULL;
    b->len = b->cap = 0;
}

/* ------------------------------------------------------------------ */
/* 节点构造 / 释放                                                      */
/* ------------------------------------------------------------------ */

static td_json *node_new(td_json_type t) {
    td_json *v = (td_json *)calloc(1, sizeof(td_json));
    if (v) v->type = t;
    return v;
}

void td_json_free(td_json *v) {
    if (!v) return;
    free(v->str);
    free(v->numtext);
    for (size_t i = 0; i < v->count; i++) {
        free(v->keys[i]);
        td_json_free(v->vals[i]);
    }
    free(v->keys);
    free(v->vals);
    for (size_t i = 0; i < v->nitems; i++) td_json_free(v->items[i]);
    free(v->items);
    free(v);
}

/* obj_put 接管 key 与 val 的所有权；失败时自行释放。 */
static int obj_put(td_json *obj, char *key, td_json *val) {
    /* 已存在的 key 覆盖 */
    for (size_t i = 0; i < obj->count; i++) {
        if (strcmp(obj->keys[i], key) == 0) {
            free(key);
            td_json_free(obj->vals[i]);
            obj->vals[i] = val;
            return 0;
        }
    }
    if (obj->count == obj->cap) {
        size_t ncap = obj->cap ? obj->cap * 2 : 8;
        char **nk = (char **)realloc(obj->keys, ncap * sizeof(char *));
        if (!nk) { free(key); td_json_free(val); return -1; }
        obj->keys = nk;
        td_json **nv = (td_json **)realloc(obj->vals, ncap * sizeof(td_json *));
        if (!nv) { free(key); td_json_free(val); return -1; }
        obj->vals = nv;
        obj->cap = ncap;
    }
    obj->keys[obj->count] = key;
    obj->vals[obj->count] = val;
    obj->count++;
    return 0;
}

static int arr_put(td_json *arr, td_json *val) {
    if (arr->nitems == arr->capitems) {
        size_t ncap = arr->capitems ? arr->capitems * 2 : 8;
        td_json **ni = (td_json **)realloc(arr->items, ncap * sizeof(td_json *));
        if (!ni) return -1;
        arr->items = ni;
        arr->capitems = ncap;
    }
    arr->items[arr->nitems++] = val;
    return 0;
}

static char *dup_n(const char *s, size_t n) {
    char *p = (char *)malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

/* ------------------------------------------------------------------ */
/* 解析器                                                              */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *p;
    const char *end;
    int depth;
} jparse;

static void skip_ws(jparse *j) {
    while (j->p < j->end) {
        char c = *j->p;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') j->p++;
        else break;
    }
}

static td_json *parse_value(jparse *j);

static int hex4(const char *p, unsigned *out) {
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        char c = p[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        else return -1;
    }
    *out = v;
    return 0;
}

static int utf8_append(sbuf *b, unsigned cp) {
    char tmp[4];
    size_t n;
    if (cp < 0x80) { tmp[0] = (char)cp; n = 1; }
    else if (cp < 0x800) {
        tmp[0] = (char)(0xC0 | (cp >> 6));
        tmp[1] = (char)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp < 0x10000) {
        tmp[0] = (char)(0xE0 | (cp >> 12));
        tmp[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[2] = (char)(0x80 | (cp & 0x3F));
        n = 3;
    } else {
        tmp[0] = (char)(0xF0 | (cp >> 18));
        tmp[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        tmp[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[3] = (char)(0x80 | (cp & 0x3F));
        n = 4;
    }
    return sb_append(b, tmp, n);
}

/* 解析一个 JSON 字符串字面量（"..."），结果放进 out（不含结尾 NUL 由调用方保证）。 */
static int parse_string_raw(jparse *j, char **out) {
    if (j->p >= j->end || *j->p != '"') return -1;
    j->p++;
    sbuf b = {0};
    while (j->p < j->end) {
        unsigned char c = (unsigned char)*j->p;
        if (c == '"') {
            j->p++;
            if (!b.buf) { b.buf = (char *)calloc(1, 1); if (!b.buf) return -1; }
            *out = b.buf;
            return 0;
        }
        if (c == '\\') {
            j->p++;
            if (j->p >= j->end) break;
            char e = *j->p++;
            switch (e) {
                case '"':  sb_push(&b, '"');  break;
                case '\\': sb_push(&b, '\\'); break;
                case '/':  sb_push(&b, '/');  break;
                case 'b':  sb_push(&b, '\b'); break;
                case 'f':  sb_push(&b, '\f'); break;
                case 'n':  sb_push(&b, '\n'); break;
                case 'r':  sb_push(&b, '\r'); break;
                case 't':  sb_push(&b, '\t'); break;
                case 'u': {
                    unsigned cp;
                    if (j->end - j->p < 4 || hex4(j->p, &cp) != 0) goto fail;
                    j->p += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        /* 高代理：尝试接低代理 */
                        if (j->end - j->p >= 6 && j->p[0] == '\\' && j->p[1] == 'u') {
                            unsigned lo;
                            if (hex4(j->p + 2, &lo) == 0 && lo >= 0xDC00 && lo <= 0xDFFF) {
                                j->p += 6;
                                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            }
                        }
                    }
                    utf8_append(&b, cp);
                    break;
                }
                default:
                    goto fail;
            }
        } else if (c < 0x20) {
            goto fail; /* 裸控制字符非法 */
        } else {
            sb_push(&b, (char)c);
            j->p++;
        }
    }
fail:
    sb_free(&b);
    return -1;
}

static td_json *parse_number(jparse *j) {
    const char *start = j->p;
    if (j->p < j->end && (*j->p == '-' || *j->p == '+')) j->p++;
    while (j->p < j->end && ((*j->p >= '0' && *j->p <= '9') || *j->p == '.' ||
                             *j->p == 'e' || *j->p == 'E' ||
                             ((*j->p == '-' || *j->p == '+') &&
                              (j->p[-1] == 'e' || j->p[-1] == 'E')))) {
        j->p++;
    }
    size_t n = (size_t)(j->p - start);
    if (n == 0) return NULL;
    char *text = dup_n(start, n);
    if (!text) return NULL;
    td_json *v = node_new(TD_JSON_NUM);
    if (!v) { free(text); return NULL; }
    v->numtext = text;
    v->num = strtod(text, NULL);
    return v;
}

static td_json *parse_array(jparse *j) {
    td_json *arr = node_new(TD_JSON_ARR);
    if (!arr) return NULL;
    j->p++; /* '[' */
    skip_ws(j);
    if (j->p < j->end && *j->p == ']') { j->p++; return arr; }
    for (;;) {
        td_json *item = parse_value(j);
        if (!item) goto fail;
        if (arr_put(arr, item) != 0) { td_json_free(item); goto fail; }
        skip_ws(j);
        if (j->p < j->end && *j->p == ',') { j->p++; skip_ws(j); continue; }
        if (j->p < j->end && *j->p == ']') { j->p++; return arr; }
        goto fail;
    }
fail:
    td_json_free(arr);
    return NULL;
}

static td_json *parse_object(jparse *j) {
    td_json *obj = node_new(TD_JSON_OBJ);
    if (!obj) return NULL;
    j->p++; /* '{' */
    skip_ws(j);
    if (j->p < j->end && *j->p == '}') { j->p++; return obj; }
    for (;;) {
        skip_ws(j);
        char *key = NULL;
        if (parse_string_raw(j, &key) != 0) goto fail;
        skip_ws(j);
        if (j->p >= j->end || *j->p != ':') { free(key); goto fail; }
        j->p++;
        td_json *val = parse_value(j);
        if (!val) { free(key); goto fail; }
        if (obj_put(obj, key, val) != 0) goto fail;
        skip_ws(j);
        if (j->p < j->end && *j->p == ',') { j->p++; continue; }
        if (j->p < j->end && *j->p == '}') { j->p++; return obj; }
        goto fail;
    }
fail:
    td_json_free(obj);
    return NULL;
}

static td_json *parse_value(jparse *j) {
    if (++j->depth > TD_JSON_MAX_DEPTH) { j->depth--; return NULL; }
    td_json *v = NULL;
    skip_ws(j);
    if (j->p >= j->end) { j->depth--; return NULL; }
    char c = *j->p;
    if (c == '{') {
        v = parse_object(j);
    } else if (c == '[') {
        v = parse_array(j);
    } else if (c == '"') {
        char *s = NULL;
        if (parse_string_raw(j, &s) == 0) {
            v = node_new(TD_JSON_STR);
            if (v) v->str = s;
            else free(s);
        }
    } else if (c == 't') {
        if ((size_t)(j->end - j->p) >= 4 && memcmp(j->p, "true", 4) == 0) {
            j->p += 4;
            v = node_new(TD_JSON_BOOL);
            if (v) v->bval = 1;
        }
    } else if (c == 'f') {
        if ((size_t)(j->end - j->p) >= 5 && memcmp(j->p, "false", 5) == 0) {
            j->p += 5;
            v = node_new(TD_JSON_BOOL);
            if (v) v->bval = 0;
        }
    } else if (c == 'n') {
        if ((size_t)(j->end - j->p) >= 4 && memcmp(j->p, "null", 4) == 0) {
            j->p += 4;
            v = node_new(TD_JSON_NULL);
        }
    } else if (c == '-' || c == '+' || (c >= '0' && c <= '9')) {
        v = parse_number(j);
    }
    j->depth--;
    return v;
}

td_json *td_json_parse(const char *text, size_t len) {
    if (!text) return NULL;
    jparse j;
    j.p = text;
    j.end = text + len;
    j.depth = 0;
    td_json *v = parse_value(&j);
    if (!v) return NULL;
    skip_ws(&j);
    if (j.p != j.end) { /* 尾部有垃圾 */
        td_json_free(v);
        return NULL;
    }
    return v;
}

/* ------------------------------------------------------------------ */
/* 取值                                                                */
/* ------------------------------------------------------------------ */

td_json *td_json_get(const td_json *obj, const char *key) {
    if (!obj || obj->type != TD_JSON_OBJ || !key) return NULL;
    for (size_t i = 0; i < obj->count; i++) {
        if (strcmp(obj->keys[i], key) == 0) return obj->vals[i];
    }
    return NULL;
}

const char *td_json_get_str(const td_json *obj, const char *key, const char *fallback) {
    td_json *v = td_json_get(obj, key);
    if (v && v->type == TD_JSON_STR) return v->str;
    return fallback;
}

int td_json_get_int(const td_json *obj, const char *key, int fallback) {
    td_json *v = td_json_get(obj, key);
    if (!v) return fallback;
    if (v->type == TD_JSON_NUM) {
        /* 超出 int 可表示范围（或 NaN）时返回 fallback，避免越界转换的未定义行为。 */
        double d = v->num;
        if (!(d >= (double)INT_MIN && d <= (double)INT_MAX)) return fallback;
        return (int)d;
    }
    /* 兼容把数字写成字符串的服务器字段 */
    if (v->type == TD_JSON_STR && v->str && *v->str) {
        char *endp = NULL;
        errno = 0;
        long n = strtol(v->str, &endp, 10);
        if (errno == ERANGE) return fallback;
        if (endp && *endp == '\0') {
            if (n < (long)INT_MIN || n > (long)INT_MAX) return fallback;
            return (int)n;
        }
    }
    return fallback;
}

int td_json_get_bool(const td_json *obj, const char *key, int fallback) {
    td_json *v = td_json_get(obj, key);
    if (!v) return fallback;
    if (v->type == TD_JSON_BOOL) return v->bval;
    if (v->type == TD_JSON_NUM) return v->num != 0;
    return fallback;
}

/* ------------------------------------------------------------------ */
/* 构造                                                                */
/* ------------------------------------------------------------------ */

td_json *td_json_obj_new(void) {
    return node_new(TD_JSON_OBJ);
}

void td_json_obj_set_str(td_json *obj, const char *key, const char *val) {
    if (!obj || obj->type != TD_JSON_OBJ || !key) return;
    td_json *v = node_new(TD_JSON_STR);
    if (!v) return;
    v->str = dup_n(val ? val : "", val ? strlen(val) : 0);
    if (!v->str) { td_json_free(v); return; }
    char *k = dup_n(key, strlen(key));
    if (!k) { td_json_free(v); return; }
    obj_put(obj, k, v);
}

void td_json_obj_set_int(td_json *obj, const char *key, int val) {
    if (!obj || obj->type != TD_JSON_OBJ || !key) return;
    td_json *v = node_new(TD_JSON_NUM);
    if (!v) return;
    v->num = (double)val;
    char tmp[32];
    snprintf(tmp, sizeof tmp, "%d", val);
    v->numtext = dup_n(tmp, strlen(tmp));
    if (!v->numtext) { td_json_free(v); return; }
    char *k = dup_n(key, strlen(key));
    if (!k) { td_json_free(v); return; }
    obj_put(obj, k, v);
}

void td_json_obj_set_bool(td_json *obj, const char *key, int val) {
    if (!obj || obj->type != TD_JSON_OBJ || !key) return;
    td_json *v = node_new(TD_JSON_BOOL);
    if (!v) return;
    v->bval = val ? 1 : 0;
    char *k = dup_n(key, strlen(key));
    if (!k) { td_json_free(v); return; }
    obj_put(obj, k, v);
}

void td_json_obj_set_raw(td_json *obj, const char *key, const char *raw_json) {
    if (!obj || obj->type != TD_JSON_OBJ || !key) return;
    td_json *v = node_new(TD_JSON_RAW);
    if (!v) return;
    v->str = dup_n(raw_json ? raw_json : "", raw_json ? strlen(raw_json) : 0);
    if (!v->str) { td_json_free(v); return; }
    char *k = dup_n(key, strlen(key));
    if (!k) { td_json_free(v); return; }
    obj_put(obj, k, v);
}

/* ------------------------------------------------------------------ */
/* 序列化                                                              */
/* ------------------------------------------------------------------ */

static int json_escape_into(sbuf *b, const char *s) {
    if (sb_push(b, '"') != 0) return -1;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        switch (c) {
            case '"':  sb_append(b, "\\\"", 2); break;
            case '\\': sb_append(b, "\\\\", 2); break;
            case '\b': sb_append(b, "\\b", 2); break;
            case '\f': sb_append(b, "\\f", 2); break;
            case '\n': sb_append(b, "\\n", 2); break;
            case '\r': sb_append(b, "\\r", 2); break;
            case '\t': sb_append(b, "\\t", 2); break;
            default:
                if (c < 0x20) {
                    char tmp[7];
                    snprintf(tmp, sizeof tmp, "\\u%04x", c);
                    sb_append(b, tmp, 6);
                } else {
                    sb_push(b, (char)c);
                }
        }
    }
    return sb_push(b, '"');
}

static int json_write(sbuf *b, const td_json *v) {
    if (!v) return sb_append(b, "null", 4);
    switch (v->type) {
        case TD_JSON_NULL:
            return sb_append(b, "null", 4);
        case TD_JSON_BOOL:
            if (v->bval) return sb_append(b, "true", 4);
            return sb_append(b, "false", 5);
        case TD_JSON_NUM:
            if (v->numtext) return sb_append(b, v->numtext, strlen(v->numtext));
            {
                char tmp[64];
                snprintf(tmp, sizeof tmp, "%.17g", v->num);
                return sb_append(b, tmp, strlen(tmp));
            }
        case TD_JSON_STR:
            return json_escape_into(b, v->str ? v->str : "");
        case TD_JSON_RAW:
            return sb_append(b, v->str ? v->str : "", v->str ? strlen(v->str) : 0);
        case TD_JSON_ARR: {
            if (sb_push(b, '[') != 0) return -1;
            for (size_t i = 0; i < v->nitems; i++) {
                if (i && sb_push(b, ',') != 0) return -1;
                if (json_write(b, v->items[i]) != 0) return -1;
            }
            return sb_push(b, ']');
        }
        case TD_JSON_OBJ: {
            if (sb_push(b, '{') != 0) return -1;
            for (size_t i = 0; i < v->count; i++) {
                if (i && sb_push(b, ',') != 0) return -1;
                if (json_escape_into(b, v->keys[i]) != 0) return -1;
                if (sb_push(b, ':') != 0) return -1;
                if (json_write(b, v->vals[i]) != 0) return -1;
            }
            return sb_push(b, '}');
        }
    }
    return -1;
}

char *td_json_obj_to_string(const td_json *obj) {
    if (!obj) return NULL;
    sbuf b = {0};
    if (json_write(&b, obj) != 0) {
        sb_free(&b);
        return NULL;
    }
    if (!b.buf) {
        b.buf = (char *)calloc(1, 1);
        if (!b.buf) return NULL;
    }
    return b.buf;
}

void td_json_free_string(char *s) {
    free(s);
}
