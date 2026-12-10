#include "td_crypto.h"

#include <limits.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <stdio.h>
#include <string.h>

void td_sha256(const uint8_t *data, size_t len, uint8_t out[32]) {
    unsigned int n = 0;
    EVP_Digest(data, len, out, &n, EVP_sha256(), NULL);
}

void td_sha256_hex(const uint8_t *data, size_t len, char out[65]) {
    uint8_t d[32];
    td_sha256(data, len, d);
    td_hex_encode(d, 32, out);
}

void td_sha1(const uint8_t *data, size_t len, uint8_t out[20]) {
    unsigned int n = 0;
    EVP_Digest(data, len, out, &n, EVP_sha1(), NULL);
}

void td_hex_encode(const uint8_t *in, size_t len, char *out) {
    static const char *hex = "0123456789abcdef";
    for (size_t i = 0; i < len; i++) {
        out[i * 2] = hex[in[i] >> 4];
        out[i * 2 + 1] = hex[in[i] & 0x0f];
    }
    out[len * 2] = '\0';
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int td_hex_decode(const char *hex, uint8_t *out, size_t out_cap, size_t *out_len) {
    size_t n = strlen(hex);
    if (n % 2) return -1;
    if (n / 2 > out_cap) return -1;
    for (size_t i = 0; i < n; i += 2) {
        int hi = hex_nibble(hex[i]), lo = hex_nibble(hex[i + 1]);
        if (hi < 0 || lo < 0) return -1;
        out[i / 2] = (uint8_t)((hi << 4) | lo);
    }
    if (out_len) *out_len = n / 2;
    return 0;
}

void td_random(uint8_t *out, size_t len) {
    RAND_bytes(out, (int)len);
}

/* base64 编码。返回 0 成功；容量不足或参数非法返回 -1（不写超出 out_cap 的任何字节）。
 * 成功时 out 需要至少 4*((len+2)/3)+1 字节（含结尾 NUL）。
 * 失败时若 out_cap > 0 则把 out[0] 置 '\0'，方便调用者识别。 */
int td_base64_encode(const uint8_t *in, size_t len, char *out, size_t out_cap) {
    if (!out) return -1;
    if (len > 0 && !in) return -1;
    if (len > (size_t)INT_MAX) return -1; /* EVP_EncodeBlock 的长度参数是 int */

    /* EVP_EncodeBlock 没有容量参数，容量检查必须发生在调用之前。 */
    size_t need = 4 * ((len + 2) / 3) + 1;
    if (out_cap < need) {
        if (out_cap > 0) out[0] = '\0';
        return -1;
    }

    int n = EVP_EncodeBlock((unsigned char *)out, in, (int)len);
    if (n < 0 || (size_t)n + 1 > out_cap) {
        if (out_cap > 0) out[0] = '\0';
        return -1;
    }
    out[n] = '\0';
    return 0;
}
