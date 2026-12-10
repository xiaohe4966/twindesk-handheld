#ifndef TD_WS_H
#define TD_WS_H

#include <stddef.h>

typedef struct td_ws td_ws;

/* 连接 TwinDesk 的 WSS。expect_fp 非空时校验对端证书指纹（小写 hex，64 字符）；
 * 传 NULL 跳过校验（首次配对时用，之后由调用者把指纹存下来）。
 * 成功返回句柄，失败返回 NULL 并把原因写进 err。 */
td_ws *td_ws_connect(const char *host, int port, const char *expect_fp,
                     char *err, size_t err_cap);
/* 对端证书的 SHA-256 指纹（小写 hex，64 字符 + NUL）。连接成功后才有效。 */
const char *td_ws_peer_fp(const td_ws *w);
/* 发送一条文本消息（自动加掩码）。返回 0 成功，-1 失败。 */
int td_ws_send_text(td_ws *w, const char *text);
/* 取一条完整文本消息。返回>0 为其长度（写入 buf，且以 NUL 结尾）；
 * 0 表示 timeout_ms 内没有完整消息（ping/pong 已在内部处理）；
 * -1 表示连接断开或出错。 */
int td_ws_recv_text(td_ws *w, char *buf, size_t cap, int timeout_ms);
/* 连接是否仍可用（未收到 close、未出错）。 */
int td_ws_alive(const td_ws *w);
void td_ws_close(td_ws *w);

#endif
