#include "td_proto.h"
#include "td_crypto.h"
#include "td_json.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

struct td_proto {
    char device_id[64];
    char device_name[64];

    char my_nonce_hex[33];
    char peer_nonce_hex[33];
    char peer_fp_hex[65];
    char token[65];
    char peer_id[64];
    char peer_name[64];
    char peer_ip[64];
    int  peer_port;
    char sas[7];
    char last_error_code[32];

    int  state;
    int  pending_pong_ts;
    int  has_pending_pong;
    long last_ping_local_ms;
    int  rtt_ms;

    int  disco_fd;    /* 临时端口，收 probe 的单播应答 */
    int  passive_fd;  /* 尽力绑 47801，收 2s 一次的广播 beacon；绑不上就算了 */

    td_proto_cb cb;
    void *ud;
};

static long td_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) src = "";
    snprintf(dst, cap, "%s", src);
}

static char *finish(td_json *o) {
    char *s = td_json_obj_to_string(o);
    td_json_free(o);
    return s;
}

td_proto *td_proto_new(const char *device_id, const char *device_name) {
    td_proto *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    copy_str(p->device_id, sizeof p->device_id, device_id);
    copy_str(p->device_name, sizeof p->device_name, device_name);
    p->state = TD_ST_IDLE;
    p->peer_port = TD_PROTO_PORT;
    p->disco_fd = -1;
    p->passive_fd = -1;
    return p;
}

void td_proto_free(td_proto *p) {
    if (!p) return;
    td_proto_discover_stop(p);
    free(p);
}

void td_proto_set_cb(td_proto *p, td_proto_cb cb, void *ud) {
    if (!p) return;
    p->cb = cb;
    p->ud = ud;
}

/* ---------------- SAS / 配对准备 ---------------- */

void td_proto_sas_code(const char *fp_hex, const char *nw_hex, const char *nm_hex, char out[7]) {
    uint8_t fp[32], nw[16], nm[16], buf[79];
    out[0] = '\0';
    if (!fp_hex || !nw_hex || !nm_hex) return;
    if (strlen(fp_hex) != 64 || strlen(nw_hex) != 32 || strlen(nm_hex) != 32) return;
    if (td_hex_decode(fp_hex, fp, sizeof fp, NULL) != 0) return;
    if (td_hex_decode(nw_hex, nw, sizeof nw, NULL) != 0) return;
    if (td_hex_decode(nm_hex, nm, sizeof nm, NULL) != 0) return;

    /* "macshare-sas-v1" 是 15 字节：偏移 0 / 15 / 47 / 63，共 79 字节。
     * 写成 16 会多拷一个 '\0'，码永远对不上且不报错。 */
    memcpy(buf, "macshare-sas-v1", 15);
    memcpy(buf + 15, fp, 32);
    memcpy(buf + 47, nw, 16);
    memcpy(buf + 63, nm, 16);

    uint8_t h[32];
    td_sha256(buf, sizeof buf, h);
    uint32_t v = ((uint32_t)h[0] << 24) | ((uint32_t)h[1] << 16) |
                 ((uint32_t)h[2] << 8) | (uint32_t)h[3];
    snprintf(out, 7, "%06u", (unsigned)(v % 1000000u));
}

void td_proto_begin_pair(td_proto *p, const char *peer_fp_hex) {
    if (!p) return;
    uint8_t nw[16];
    td_random(nw, sizeof nw);
    td_hex_encode(nw, sizeof nw, p->my_nonce_hex);
    copy_str(p->peer_fp_hex, sizeof p->peer_fp_hex, peer_fp_hex);
    p->sas[0] = '\0';
    p->peer_nonce_hex[0] = '\0';
    p->state = TD_ST_PAIRING;
}

const char *td_proto_my_nonce(const td_proto *p) { return p ? p->my_nonce_hex : ""; }
const char *td_proto_peer_fp(const td_proto *p) { return p ? p->peer_fp_hex : ""; }

void td_proto_make_commit(const td_proto *p, char out[65]) {
    if (!p || !out) return;
    out[0] = '\0';
    uint8_t nw[16];
    if (td_hex_decode(p->my_nonce_hex, nw, sizeof nw, NULL) != 0) return;
    td_sha256_hex(nw, sizeof nw, out);
}

void td_proto_set_test_nonce(td_proto *p, const char *nw_hex, const char *fp_hex) {
    if (!p) return;
    copy_str(p->my_nonce_hex, sizeof p->my_nonce_hex, nw_hex);
    copy_str(p->peer_fp_hex, sizeof p->peer_fp_hex, fp_hex);
}

/* ---------------- 状态访问 ---------------- */

const char *td_proto_token(const td_proto *p) { return p ? p->token : ""; }
const char *td_proto_peer_id(const td_proto *p) { return p ? p->peer_id : ""; }
const char *td_proto_peer_name(const td_proto *p) { return p ? p->peer_name : ""; }
const char *td_proto_peer_ip(const td_proto *p) { return p ? p->peer_ip : ""; }
int td_proto_peer_port(const td_proto *p) { return p ? p->peer_port : TD_PROTO_PORT; }
const char *td_proto_sas(const td_proto *p) { return p ? p->sas : ""; }
int td_proto_state(const td_proto *p) { return p ? p->state : TD_ST_IDLE; }
int td_proto_rtt_ms(const td_proto *p) { return p ? p->rtt_ms : 0; }
const char *td_proto_last_error_code(const td_proto *p) { return p ? p->last_error_code : ""; }

void td_proto_restore(td_proto *p, const char *peer_ip, int peer_port,
                      const char *peer_fp_hex, const char *token,
                      const char *peer_id, const char *peer_name) {
    if (!p) return;
    copy_str(p->peer_ip, sizeof p->peer_ip, peer_ip);
    p->peer_port = peer_port > 0 && peer_port < 65536 ? peer_port : TD_PROTO_PORT;
    copy_str(p->peer_fp_hex, sizeof p->peer_fp_hex, peer_fp_hex);
    copy_str(p->token, sizeof p->token, token);
    copy_str(p->peer_id, sizeof p->peer_id, peer_id);
    copy_str(p->peer_name, sizeof p->peer_name, peer_name);
    if (p->token[0]) p->state = TD_ST_PAIRED;
}

int td_proto_take_pong(td_proto *p, int *ts) {
    if (!p || !p->has_pending_pong) return 0;
    if (ts) *ts = p->pending_pong_ts;
    p->has_pending_pong = 0;
    return 1;
}

void td_proto_note_ping_sent(td_proto *p) {
    if (p) p->last_ping_local_ms = td_now_ms();
}

/* ---------------- 消息构造 ---------------- */

char *td_proto_msg_move(int dx, int dy) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", "remote.mm");
    td_json_obj_set_int(o, "dx", dx);
    td_json_obj_set_int(o, "dy", dy);
    return finish(o);
}

char *td_proto_msg_key(const char *code, int down) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", down ? "remote.kd" : "remote.ku");
    td_json_obj_set_str(o, "code", code);
    return finish(o);
}

char *td_proto_msg_button(int button, int down) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", down ? "remote.md" : "remote.mu");
    td_json_obj_set_int(o, "b", button);
    return finish(o);
}

char *td_proto_msg_wheel(int dx, int dy) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", "remote.wh");
    td_json_obj_set_int(o, "dx", dx);
    td_json_obj_set_int(o, "dy", dy);
    return finish(o);
}

char *td_proto_msg_release(void) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", "remote.release");
    return finish(o);
}

char *td_proto_msg_hello_remote(void) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", "remote.hello");
    return finish(o);
}

char *td_proto_msg_ping(int ts) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", "ping");
    td_json_obj_set_int(o, "ts", ts);
    return finish(o);
}

char *td_proto_msg_pong(int ts) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", "pong");
    td_json_obj_set_int(o, "ts", ts);
    return finish(o);
}

char *td_proto_msg_pair_start(const char *id, const char *name, const char *commit_hex) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", "pair.start");
    td_json_obj_set_int(o, "v", TD_PROTO_VERSION);
    td_json_obj_set_str(o, "id", id);
    td_json_obj_set_str(o, "name", name);
    /* phone-remote.js 只给手机 OS 放行遥控消息，掌机必须自称 android。 */
    td_json_obj_set_str(o, "os", "android");
    td_json_obj_set_str(o, "commit", commit_hex);
    return finish(o);
}

char *td_proto_msg_pair_reveal(const char *nonce_hex) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", "pair.reveal");
    td_json_obj_set_str(o, "nonce", nonce_hex);
    return finish(o);
}

char *td_proto_msg_pair_sync_remote(int on) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", "pair.sync");
    td_json_obj_set_str(o, "feature", "remote");
    td_json_obj_set_str(o, "dir", "out");
    td_json_obj_set_int(o, "on", on ? 1 : 0);
    return finish(o);
}

char *td_proto_msg_pair_confirm(void) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", "pair.confirm");
    return finish(o);
}

char *td_proto_msg_hello(const char *id, const char *name, const char *token) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", "hello");
    td_json_obj_set_int(o, "v", TD_PROTO_VERSION);
    td_json_obj_set_str(o, "id", id);
    td_json_obj_set_str(o, "name", name);
    td_json_obj_set_str(o, "os", "android");
    td_json_obj_set_str(o, "token", token);
    return finish(o);
}

/* ---------------- 消息处理 ---------------- */

int td_proto_handle(td_proto *p, const char *json_text, char *sas_out, size_t sas_cap) {
    if (!p || !json_text) return 0;
    if (sas_out && sas_cap) sas_out[0] = '\0';

    td_json *m = td_json_parse(json_text, strlen(json_text));
    if (!m) return 0;

    const char *t = td_json_get_str(m, "t", "");
    int got_sas = 0;

    if (strcmp(t, "pair.nonce") == 0) {
        copy_str(p->peer_nonce_hex, sizeof p->peer_nonce_hex, td_json_get_str(m, "nonce", ""));
        td_proto_sas_code(p->peer_fp_hex, p->my_nonce_hex, p->peer_nonce_hex, p->sas);
        p->state = TD_ST_NEED_CODE;
        if (p->sas[0]) {
            got_sas = 1;
            if (sas_out && sas_cap) copy_str(sas_out, sas_cap, p->sas);
        }
        if (p->cb) p->cb(p->ud, "code", p->sas);
    } else if (strcmp(t, "pair.ok") == 0) {
        copy_str(p->token, sizeof p->token, td_json_get_str(m, "token", ""));
        copy_str(p->peer_id, sizeof p->peer_id, td_json_get_str(m, "macId", ""));
        copy_str(p->peer_name, sizeof p->peer_name, td_json_get_str(m, "macName", ""));
        p->state = TD_ST_PAIRED;
        if (p->cb) p->cb(p->ud, "paired", "");
    } else if (strcmp(t, "welcome") == 0) {
        copy_str(p->peer_name, sizeof p->peer_name, td_json_get_str(m, "macName", ""));
        copy_str(p->peer_id, sizeof p->peer_id, td_json_get_str(m, "macId", ""));
        p->state = TD_ST_READY;
        if (p->cb) p->cb(p->ud, "welcome", json_text);
    } else if (strcmp(t, "remote.state") == 0) {
        if (p->cb) p->cb(p->ud, "remote_state", json_text);
    } else if (strcmp(t, "error") == 0) {
        p->state = TD_ST_ERROR;
        copy_str(p->last_error_code, sizeof p->last_error_code, td_json_get_str(m, "code", ""));
        if (p->cb) p->cb(p->ud, "error", td_json_get_str(m, "message", "unknown error"));
    } else if (strcmp(t, "ping") == 0) {
        /* 必须原样回 pong，否则 8 秒后 Mac 端按超时断开。 */
        p->pending_pong_ts = td_json_get_int(m, "ts", 0);
        p->has_pending_pong = 1;
        if (p->cb) p->cb(p->ud, "need_pong", "");
    } else if (strcmp(t, "pong") == 0) {
        if (p->last_ping_local_ms) {
            p->rtt_ms = (int)(td_now_ms() - p->last_ping_local_ms);
            p->last_ping_local_ms = 0;
            if (p->cb) p->cb(p->ud, "rtt", "");
        }
    } else if (strcmp(t, "pair.sync") == 0) {
        /* 电脑端把遥控开关打开了（它的 pairsync.check() 回报）。 */
        if (strcmp(td_json_get_str(m, "feature", ""), "remote") == 0 &&
            td_json_get_bool(m, "on", 0))
            if (p->cb) p->cb(p->ud, "remote_enabled", "");
    }
    /* "idle" 及其它未知消息直接忽略（协议规定旧端忽略新字段/新消息）。 */

    td_json_free(m);
    return got_sas;
}

/* ---------------- UDP 发现 ---------------- */

static int disco_socket(void) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
    return fd;
}

void td_proto_discover_start(td_proto *p) {
    if (!p || p->disco_fd >= 0) return;

    p->disco_fd = disco_socket();
    if (p->disco_fd < 0) return;
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = 0;  /* 临时端口；probe 应答单播回源端口 */
    if (bind(p->disco_fd, (struct sockaddr *)&a, sizeof a) < 0) {
        close(p->disco_fd);
        p->disco_fd = -1;
        return;
    }

    /* 双保险：能绑 47801 就顺便收 2s 一次的广播 beacon；绑不上不影响 probe。 */
    p->passive_fd = disco_socket();
    if (p->passive_fd >= 0) {
        a.sin_port = htons(TD_PROTO_DISCOVERY_PORT);
        if (bind(p->passive_fd, (struct sockaddr *)&a, sizeof a) < 0) {
            close(p->passive_fd);
            p->passive_fd = -1;
        }
    }

    if (p->state == TD_ST_IDLE) p->state = TD_ST_DISCOVERING;
    td_proto_discover_probe(p);
}

void td_proto_discover_stop(td_proto *p) {
    if (!p) return;
    if (p->disco_fd >= 0) close(p->disco_fd);
    if (p->passive_fd >= 0) close(p->passive_fd);
    p->disco_fd = -1;
    p->passive_fd = -1;
}

void td_proto_discover_probe(td_proto *p) {
    if (!p || p->disco_fd < 0) return;
    char msg[256];
    int n = snprintf(msg, sizeof msg, "{\"t\":\"probe\",\"v\":%d,\"id\":\"%s\"}",
                     TD_PROTO_VERSION, p->device_id);
    if (n <= 0 || (size_t)n >= sizeof msg) return;

    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    a.sin_port = htons(TD_PROTO_DISCOVERY_PORT);
    sendto(p->disco_fd, msg, (size_t)n, 0, (struct sockaddr *)&a, sizeof a);

    /* 本机联调（Mac 与掌机同机模拟时）也走一次回环。 */
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sendto(p->disco_fd, msg, (size_t)n, 0, (struct sockaddr *)&a, sizeof a);
}

static const char *take_beacon(td_proto *p, int fd, char *out, size_t out_cap) {
    char buf[1024];
    struct sockaddr_in from;
    socklen_t fl = sizeof from;
    ssize_t n = recvfrom(fd, buf, sizeof buf - 1, MSG_DONTWAIT,
                         (struct sockaddr *)&from, &fl);
    if (n <= 0) return NULL;
    buf[n] = '\0';

    td_json *m = td_json_parse(buf, (size_t)n);
    if (!m) return NULL;
    const char *t = td_json_get_str(m, "t", "");
    const char *role = td_json_get_str(m, "role", "");
    const char *id = td_json_get_str(m, "id", "");
    int v = td_json_get_int(m, "v", 0);
    int ok = v == TD_PROTO_VERSION && strcmp(t, "beacon") == 0 &&
             strcmp(role, "host") == 0 && id[0] && strcmp(id, p->device_id) != 0;

    if (ok) {
        const char *fp = td_json_get_str(m, "fp", "");
        if (strlen(fp) == 64) {
            uint8_t raw[32];
            if (td_hex_decode(fp, raw, sizeof raw, NULL) == 0)
                copy_str(p->peer_fp_hex, sizeof p->peer_fp_hex, fp);
        }
        int port = td_json_get_int(m, "port", TD_PROTO_PORT);
        p->peer_port = port > 0 && port < 65536 ? port : TD_PROTO_PORT;
        const char *name = td_json_get_str(m, "name", "");
        if (name[0]) copy_str(p->peer_name, sizeof p->peer_name, name);
        copy_str(p->peer_ip, sizeof p->peer_ip, inet_ntoa(from.sin_addr));
        copy_str(out, out_cap, buf);
        if (p->cb) p->cb(p->ud, "beacon", out);
    }
    td_json_free(m);
    return ok ? out : NULL;
}

const char *td_proto_discover_next(td_proto *p, char *out, size_t out_cap) {
    if (!p || !out || out_cap == 0) return NULL;
    out[0] = '\0';
    if (p->disco_fd >= 0) {
        const char *r = take_beacon(p, p->disco_fd, out, out_cap);
        if (r) return r;
    }
    if (p->passive_fd >= 0) {
        const char *r = take_beacon(p, p->passive_fd, out, out_cap);
        if (r) return r;
    }
    return NULL;
}
