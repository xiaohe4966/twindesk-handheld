#ifndef TD_JSON_H
#define TD_JSON_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    TD_JSON_NULL,
    TD_JSON_BOOL,
    TD_JSON_NUM,
    TD_JSON_STR,
    TD_JSON_ARR,
    TD_JSON_OBJ,
    /* 原样嵌入的 JSON 文本（td_json_obj_set_raw 用），序列化时逐字输出。 */
    TD_JSON_RAW
} td_json_type;

typedef struct td_json td_json;

td_json *td_json_parse(const char *text, size_t len);
void td_json_free(td_json *v);

td_json *td_json_get(const td_json *obj, const char *key);
const char *td_json_get_str(const td_json *obj, const char *key, const char *fallback);
int td_json_get_int(const td_json *obj, const char *key, int fallback);
int td_json_get_bool(const td_json *obj, const char *key, int fallback);

/* 构造（只做对象，够用） */
td_json *td_json_obj_new(void);
void td_json_obj_set_str(td_json *obj, const char *key, const char *val);
void td_json_obj_set_int(td_json *obj, const char *key, int val);
void td_json_obj_set_bool(td_json *obj, const char *key, int val);
void td_json_obj_set_raw(td_json *obj, const char *key, const char *raw_json);
char *td_json_obj_to_string(const td_json *obj);   /* 调用者 free() */
void td_json_free_string(char *s);

#endif
