#ifndef TD_CRYPTO_H
#define TD_CRYPTO_H

#include <stddef.h>
#include <stdint.h>

void td_sha256(const uint8_t *data, size_t len, uint8_t out[32]);
void td_sha256_hex(const uint8_t *data, size_t len, char out[65]);
/* 仅用于 WebSocket 握手校验（RFC 6455 规定），不用于任何安全用途。 */
void td_sha1(const uint8_t *data, size_t len, uint8_t out[20]);
void td_hex_encode(const uint8_t *in, size_t len, char *out);
int  td_hex_decode(const char *hex, uint8_t *out, size_t out_cap, size_t *out_len);
void td_random(uint8_t *out, size_t len);
/* 返回 0 成功，-1 失败（容量不足时不会写超出 out_cap 的字节）。 */
int  td_base64_encode(const uint8_t *in, size_t len, char *out, size_t out_cap);

#endif
