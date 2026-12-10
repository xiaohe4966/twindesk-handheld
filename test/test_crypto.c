#include "../src/td_crypto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } else { printf("ok: %s\n", msg); } } while (0)

static void read_file(const char *path, char *out, size_t cap) {
    FILE *f = fopen(path, "rb");
    if (!f) { printf("cannot open %s\n", path); exit(2); }
    size_t n = fread(out, 1, cap - 1, f);
    out[n] = '\0';
    fclose(f);
}

/* 从 vectors.json 里抠出 "key": "value" 的值（值是纯 hex 字符串，无嵌套）。 */
static int grab(const char *json, const char *key, char *out, size_t cap) {
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\":", key);
    const char *p = strstr(json, pat);
    if (!p) { if (cap) out[0] = '\0'; return -1; }
    p += strlen(pat);
    while (*p == ' ') p++;
    if (*p != '"') { if (cap) out[0] = '\0'; return -1; }
    p++;
    size_t i = 0;
    while (*p && *p != '"' && i < cap - 1) out[i++] = *p++;
    out[i] = '\0';
    return 0;
}

/* 向量缺失属于环境问题，不是断言失败，直接退出。 */
static void grab_or_die(const char *json, const char *key, char *out, size_t cap) {
    if (grab(json, key, out, cap) != 0) {
        printf("cannot find key \"%s\" in test/vectors.json\n", key);
        exit(2);
    }
}

/* 取 "key": [ "a", "b", ... ] 里的第 index 个字符串。 */
static int grab_array_item(const char *json, const char *key, int index, char *out, size_t cap) {
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\": [", key);
    const char *p = strstr(json, pat);
    if (!p) return -1;
    p += strlen(pat);
    for (int i = 0;; i++) {
        while (*p && *p != '"') {
            if (*p == ']') return -1;
            p++;
        }
        if (!*p) return -1;
        p++;
        size_t n = 0;
        while (*p && *p != '"' && n < cap - 1) out[n++] = *p++;
        out[n] = '\0';
        if (*p != '"') return -1;
        if (i == index) return 0;
        p++;
    }
}

int main(void) {
    char json[16384];
    read_file("test/vectors.json", json, sizeof json);

    char want[128], got[128];

    grab_or_die(json, "empty", want, sizeof want);
    td_sha256_hex((const uint8_t *)"", 0, got);
    CHECK(strcmp(want, got) == 0, "sha256 of empty string");

    grab_or_die(json, "abc", want, sizeof want);
    td_sha256_hex((const uint8_t *)"abc", 3, got);
    CHECK(strcmp(want, got) == 0, "sha256 of abc");

    char big[1001];
    memset(big, 'a', 1000);
    grab_or_die(json, "long", want, sizeof want);
    td_sha256_hex((const uint8_t *)big, 1000, got);
    CHECK(strcmp(want, got) == 0, "sha256 of 1000 a's (multi-block)");

    /* SHA-1 只服务 WebSocket 握手的 Sec-WebSocket-Accept 校验（RFC 6455）。 */
    {
        uint8_t md[20];
        char hex[41];
        td_sha1((const uint8_t *)"abc", 3, md);
        td_hex_encode(md, 20, hex);
        CHECK(strcmp(hex, "a9993e364706816aba3e25717850c26c9cd0d89d") == 0, "sha1 of abc");
    }

    /* commit = sha256(nw bytes) hex；nw 与 gen_vectors.js 里的常量一致。 */
    grab_or_die(json, "commit", want, sizeof want);
    {
        uint8_t nw[16];
        const char *nwhex = "00112233445566778899aabbccddeeff";
        td_hex_decode(nwhex, nw, sizeof nw, NULL);
        td_sha256_hex(nw, 16, got);
        CHECK(strcmp(want, got) == 0, "commit == sha256(nw) hex");
    }

    /* SAS 码：sha256("macshare-sas-v1"(15 字节) || fp32 || nw16 || nm16) = 79 字节 */
    {
        const char *fphex = "c116ba42140197704cbb563d3282ff218751c1a2ad3ebd3a9785c6ef7df89271";
        const char *nwhex = "00112233445566778899aabbccddeeff";
        const char *nmhex = "ffeeddccbbaa99887766554433221100";
        uint8_t fp[32], nw[16], nm[16], buf[79];
        td_hex_decode(fphex, fp, sizeof fp, NULL);
        td_hex_decode(nwhex, nw, sizeof nw, NULL);
        td_hex_decode(nmhex, nm, sizeof nm, NULL);
        memcpy(buf, "macshare-sas-v1", 15);
        memcpy(buf + 15, fp, 32);
        memcpy(buf + 47, nw, 16);
        memcpy(buf + 63, nm, 16);
        uint8_t h[32];
        td_sha256(buf, 79, h);
        uint32_t v = ((uint32_t)h[0] << 24) | ((uint32_t)h[1] << 16) | ((uint32_t)h[2] << 8) | h[3];
        snprintf(got, sizeof got, "%06u", (unsigned)(v % 1000000u));
        grab_or_die(json, "sas", want, sizeof want);
        CHECK(strcmp(want, got) == 0, "SAS code matches official implementation");
    }

    /* hex 编解码往返 */
    {
        uint8_t raw[4] = {0xde, 0xad, 0xbe, 0xef};
        char hex[16];
        td_hex_encode(raw, 4, hex);
        CHECK(strcmp(hex, "deadbeef") == 0, "hex encode");
        uint8_t back[4];
        size_t n = 0;
        CHECK(td_hex_decode("deadbeef", back, sizeof back, &n) == 0 && n == 4 && memcmp(raw, back, 4) == 0, "hex decode roundtrip");
        CHECK(td_hex_decode("deadbee", back, sizeof back, &n) != 0, "hex decode rejects odd length");
        CHECK(td_hex_decode("deadbeeg", back, sizeof back, &n) != 0, "hex decode rejects non-hex");
    }

    /* 额外的 SAS 组合：来自官方的 sas_more 向量
     * sas_more[0] = sasCode('00'*32, 'aa'*16, 'bb'*16)
     * sas_more[1] = sasCode('ff'*32, '01'*16, 'fe'*16) */
    {
        const uint8_t fill_fp[2] = { 0x00, 0xff };
        const uint8_t fill_nw[2] = { 0xaa, 0x01 };
        const uint8_t fill_nm[2] = { 0xbb, 0xfe };
        for (int i = 0; i < 2; i++) {
            uint8_t fp[32], nw[16], nm[16], buf[79];
            memset(fp, fill_fp[i], sizeof fp);
            memset(nw, fill_nw[i], sizeof nw);
            memset(nm, fill_nm[i], sizeof nm);
            memcpy(buf, "macshare-sas-v1", 15);
            memcpy(buf + 15, fp, 32);
            memcpy(buf + 47, nw, 16);
            memcpy(buf + 63, nm, 16);
            uint8_t h[32];
            td_sha256(buf, 79, h);
            uint32_t v = ((uint32_t)h[0] << 24) | ((uint32_t)h[1] << 16) | ((uint32_t)h[2] << 8) | h[3];
            snprintf(got, sizeof got, "%06u", (unsigned)(v % 1000000u));
            if (grab_array_item(json, "sas_more", i, want, sizeof want) != 0) {
                printf("cannot find sas_more[%d] in test/vectors.json\n", i);
                exit(2);
            }
            char msg[64];
            snprintf(msg, sizeof msg, "SAS code matches official implementation (variant %d)", i + 1);
            CHECK(strcmp(want, got) == 0, msg);
        }
    }

    /* base64（RFC 4648 向量） */
    {
        char b64[64];
        CHECK(td_base64_encode((const uint8_t *)"", 0, b64, sizeof b64) == 0, "base64 of empty string returns 0");
        CHECK(strcmp(b64, "") == 0, "base64 of empty string");
        CHECK(td_base64_encode((const uint8_t *)"hello", 5, b64, sizeof b64) == 0, "base64 of hello returns 0");
        CHECK(strcmp(b64, "aGVsbG8=") == 0, "base64 of hello");
        CHECK(td_base64_encode((const uint8_t *)"hi!", 3, b64, sizeof b64) == 0, "base64 of hi! returns 0");
        CHECK(strcmp(b64, "aGkh") == 0, "base64 of hi!");
    }

    /* base64 容量不足：必须返回失败，而且不得写出 out_cap 之外。
     * buf 后面跟一段哨兵区（guard），被 EVP_EncodeBlock 越界写就会破坏它。 */
    {
        struct { char buf[8]; unsigned char guard[64]; } s;
        memset(s.buf, 0x55, sizeof s.buf);
        memset(s.guard, 0xAA, sizeof s.guard);
        uint8_t in20[20];
        memset(in20, 0xAB, sizeof in20);
        /* 20 字节 -> 28 个 base64 字符 + NUL = 29 字节，8 字节的缓冲远远不够 */
        CHECK(td_base64_encode(in20, sizeof in20, s.buf, sizeof s.buf) != 0,
              "base64 encode fails when out_cap is too small");
        int guard_ok = 1;
        for (size_t i = 0; i < sizeof s.guard; i++) {
            if (s.guard[i] != 0xAA) { guard_ok = 0; break; }
        }
        CHECK(guard_ok, "base64 encode does not write past out_cap");
    }

    /* 精确容量：16 字节 -> 24 个 base64 字符 + NUL = 25 字节 */
    {
        uint8_t key[16];
        memset(key, 0x11, sizeof key);
        char exact[25];
        CHECK(td_base64_encode(key, sizeof key, exact, sizeof exact) == 0,
              "base64 encode succeeds with exact capacity");
        CHECK(strlen(exact) == 24, "base64 output length is 24 chars");

        struct { char buf[24]; unsigned char guard[64]; } s;
        memset(s.buf, 0x55, sizeof s.buf);
        memset(s.guard, 0xAA, sizeof s.guard);
        CHECK(td_base64_encode(key, sizeof key, s.buf, sizeof s.buf) != 0,
              "base64 encode fails when out_cap is one byte short");
        int guard_ok = 1;
        for (size_t i = 0; i < sizeof s.guard; i++) {
            if (s.guard[i] != 0xAA) { guard_ok = 0; break; }
        }
        CHECK(guard_ok, "base64 encode does not write past out_cap (one byte short)");
    }

    /* 随机数：两次取值不应相同 */
    {
        uint8_t r1[16], r2[16];
        td_random(r1, sizeof r1);
        td_random(r2, sizeof r2);
        CHECK(memcmp(r1, r2, sizeof r1) != 0, "td_random returns different bytes on two calls");
    }

    printf(failures ? "\n%d FAILURES\n" : "\nALL PASS\n", failures);
    return failures ? 1 : 0;
}
