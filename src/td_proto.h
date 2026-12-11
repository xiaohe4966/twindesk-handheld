#ifndef TD_PROTO_H
#define TD_PROTO_H

#include <stddef.h>

#define TD_PROTO_VERSION 1
#define TD_PROTO_PORT 47800
#define TD_PROTO_DISCOVERY_PORT 47801

/* 配对/登录状态。 */
enum {
    TD_ST_IDLE = 0,
    TD_ST_DISCOVERING,
    TD_ST_PAIRING,    /* 已发 pair.start，等 pair.nonce */
    TD_ST_NEED_CODE,  /* 已算出 6 位码，等用户核对 */
    TD_ST_PAIRED,     /* 已有 token，等 welcome */
    TD_ST_READY,      /* 已 welcome，可以发 remote.hello */
    TD_ST_ERROR
};

/* 事件回调。type:
 *   "beacon"       text = beacon JSON
 *   "code"         text = 6 位 SAS 码
 *   "paired"       text = ""
 *   "welcome"      text = welcome JSON
 *   "remote_state" text = remote.state JSON
 *   "error"        text = message
 *   "need_pong"    text = ""
 *   "rtt"          text = ""
 *   "remote_enabled" text = ""   电脑已打开遥控开关
 */
typedef void (*td_proto_cb)(void *ud, const char *type, const char *text);

typedef struct td_proto td_proto;

td_proto *td_proto_new(const char *device_id, const char *device_name);
void td_proto_free(td_proto *p);
void td_proto_set_cb(td_proto *p, td_proto_cb cb, void *ud);

/* 配对准备：生成我方 nonce，并记下从 TLS 对端证书算出的指纹
 * （td_ws_peer_fp() 的返回值，64 个小写 hex）。状态转为 TD_ST_PAIRING。 */
void td_proto_begin_pair(td_proto *p, const char *peer_fp_hex);
const char *td_proto_my_nonce(const td_proto *p);
const char *td_proto_peer_fp(const td_proto *p);
/* commit = sha256(我方 nonce 字节) 的 hex，发 pair.start 时用。 */
void td_proto_make_commit(const td_proto *p, char out[65]);

/* 已配对信息（登录与持久化用）。 */
const char *td_proto_token(const td_proto *p);
const char *td_proto_peer_id(const td_proto *p);
const char *td_proto_peer_name(const td_proto *p);
const char *td_proto_peer_ip(const td_proto *p);
int td_proto_peer_port(const td_proto *p);
/* 从保存的配置恢复，免配对直连。peer_id / peer_name 可为 NULL。 */
void td_proto_restore(td_proto *p, const char *peer_ip, int peer_port,
                      const char *peer_fp_hex, const char *token,
                      const char *peer_id, const char *peer_name);

const char *td_proto_sas(const td_proto *p); /* 未算出时为空串 */
int td_proto_state(const td_proto *p);
int td_proto_rtt_ms(const td_proto *p);
/* 最近一条 error 消息的 code（如 "bad_token"），没有则为空串。 */
const char *td_proto_last_error_code(const td_proto *p);

/* 收到的 ping 是否待回 pong：有待回返回 1 并写出 ts，否则 0。 */
int td_proto_take_pong(td_proto *p, int *ts);
/* 发出 ping 后调用，记录本地时间用于 RTT（pong 的 ts 是墙上时钟，不能拿它减）。 */
void td_proto_note_ping_sent(td_proto *p);

/* SAS 码。fp=对端证书指纹 64hex，nw=我方 nonce 32hex，nm=对端 nonce 32hex。
 * 任一侧 hex 非法时输出空串。 */
void td_proto_sas_code(const char *fp_hex, const char *nw_hex, const char *nm_hex, char out[7]);

/* 消息构造，返回 malloc 的 JSON 字符串（调用者 free）。
 * code 为 DOM KeyboardEvent.code；button 为 P.BUTTON 枚举（0=左键）。 */
char *td_proto_msg_move(int dx, int dy);
char *td_proto_msg_key(const char *code, int down);
char *td_proto_msg_button(int button, int down);
char *td_proto_msg_wheel(int dx, int dy);
char *td_proto_msg_release(void);
char *td_proto_msg_hello_remote(void);
char *td_proto_msg_ping(int ts);
char *td_proto_msg_pong(int ts);

char *td_proto_msg_pair_start(const char *id, const char *name, const char *commit_hex);
char *td_proto_msg_pair_reveal(const char *nonce_hex);
char *td_proto_msg_pair_confirm(void);
char *td_proto_msg_hello(const char *id, const char *name, const char *token);

/* 请求电脑打开（或关闭）遥控开关。官方 Android 客户端同款：pair.sync
 * feature=remote dir=out on=1；电脑端 pairsync.js 会把 settings.remote.allow
 * 打开并加载 PhoneRemote。 */
char *td_proto_msg_pair_sync_remote(int on);

/* 处理一条对端消息。返回 1 表示本次算出了 SAS 码（已写入 sas_out），否则 0。 */
int td_proto_handle(td_proto *p, const char *json_text, char *sas_out, size_t sas_cap);

/* UDP 发现：start 建 socket 并发一次 probe；调用者可周期再 probe。
 * probe 的应答是单播回本 socket 的源端口，所以不依赖绑定 47801。 */
void td_proto_discover_start(td_proto *p);
void td_proto_discover_stop(td_proto *p);
void td_proto_discover_probe(td_proto *p);
/* 非阻塞取一条 beacon；返回 out 或 NULL。同时记录 peer_ip / peer_port / peer_fp。 */
const char *td_proto_discover_next(td_proto *p, char *out, size_t out_cap);

/* 仅供测试：注入固定 nonce 与指纹。 */
void td_proto_set_test_nonce(td_proto *p, const char *nw_hex, const char *fp_hex);

#endif
