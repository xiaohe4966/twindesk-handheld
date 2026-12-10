#include "td_crypto.h"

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

void td_base64_encode(const uint8_t *in, size_t len, char *out, size_t out_cap) {
    int n = EVP_EncodeBlock((unsigned char *)out, in, (int)len);
    if (n < 0 || (size_t)n >= out_cap) { if (out_cap) out[0] = '\0'; return; }
    out[n] = '\0';
}
