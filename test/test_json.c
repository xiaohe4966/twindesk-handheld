#include "../src/td_json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } else { printf("ok: %s\n", msg); } } while (0)

int main(void) {
    const char *src = "{\"t\":\"hello\",\"v\":1,\"os\":\"android\",\"ok\":true,\"n\":null,\"a\":[1,2,{\"x\":\"y\"}],\"s\":\"a\\\"b\\\\c\\nd\"}";
    td_json *v = td_json_parse(src, strlen(src));
    CHECK(v != NULL, "parse object");
    CHECK(td_json_get_str(v, "t", "") && strcmp(td_json_get_str(v, "t", ""), "hello") == 0, "get string t");
    CHECK(td_json_get_int(v, "v", -1) == 1, "get int v");
    CHECK(strcmp(td_json_get_str(v, "os", ""), "android") == 0, "get string os");
    CHECK(td_json_get_bool(v, "ok", 0) == 1, "get bool ok");
    CHECK(td_json_get_str(v, "missing", "d") && strcmp(td_json_get_str(v, "missing", "d"), "d") == 0, "missing key falls back");
    CHECK(td_json_get_int(v, "missing", 42) == 42, "missing int falls back");
    const char *s = td_json_get_str(v, "s", "");
    CHECK(strcmp(s, "a\"b\\c\nd") == 0, "string escapes decoded");
    td_json_free(v);

    td_json *bad = td_json_parse("{\"a\":}", 5);
    CHECK(bad == NULL, "reject malformed json");

    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", "remote.mm");
    td_json_obj_set_int(o, "dx", -5);
    td_json_obj_set_int(o, "dy", 12);
    char *s2 = td_json_obj_to_string(o);
    CHECK(s2 && strstr(s2, "\"t\":\"remote.mm\"") != NULL, "built json has t");
    CHECK(s2 && strstr(s2, "\"dx\":-5") != NULL, "built json has negative int");
    td_json_free_string(s2);
    td_json_free(o);

    /* 补充：\\uXXXX 转 UTF-8、嵌套取值、往返序列化。 */
    {
        const char *u = "{\"k\":\"\\u4f60\\u597d\",\"n\":{\"deep\":\"v\"}}";
        td_json *uv = td_json_parse(u, strlen(u));
        CHECK(uv != NULL && strcmp(td_json_get_str(uv, "k", ""), "\xe4\xbd\xa0\xe5\xa5\xbd") == 0, "unicode escape to utf-8");
        td_json *nested = td_json_get(uv, "n");
        CHECK(nested != NULL && strcmp(td_json_get_str(nested, "deep", ""), "v") == 0, "nested object lookup");
        td_json_free(uv);
    }
    {
        td_json *o2 = td_json_obj_new();
        td_json_obj_set_str(o2, "q", "say \"hi\"\n");
        td_json_obj_set_bool(o2, "b", 1);
        td_json_obj_set_raw(o2, "r", "{\"x\":1}");
        char *s3 = td_json_obj_to_string(o2);
        CHECK(s3 && strstr(s3, "\\\"hi\\\"") != NULL && strstr(s3, "\\n") != NULL, "string escaping on output");
        td_json *rt = s3 ? td_json_parse(s3, strlen(s3)) : NULL;
        CHECK(rt != NULL && strcmp(td_json_get_str(rt, "q", ""), "say \"hi\"\n") == 0, "roundtrip parse of built json");
        td_json_free(rt);
        td_json_free_string(s3);
        td_json_free(o2);
    }

    /* 超出 int 范围的数字必须回落到 fallback（否则 double->int 是 UB）。 */
    {
        const char *big = "{\"a\":1e300,\"b\":-1e300,\"c\":99999999999999999999}";
        td_json *bv = td_json_parse(big, strlen(big));
        CHECK(bv != NULL, "parse out-of-range numbers");
        CHECK(td_json_get_int(bv, "a", 42) == 42, "huge number falls back instead of UB");
        CHECK(td_json_get_int(bv, "b", 42) == 42, "huge negative number falls back instead of UB");
        CHECK(td_json_get_int(bv, "c", 42) == 42, "huge integer literal falls back instead of UB");
        td_json_free(bv);
    }

    printf(failures ? "\n%d FAILURES\n" : "\nALL PASS\n", failures);
    return failures ? 1 : 0;
}
