// 掌机端主程序：evdev -> remote.* 遥控，配对/登录状态机，断线退避重连。
// 环境变量（联调/上机校准用）：
//   TDH_CONFIG     配置文件路径，默认 /roms/ports/tdh/config.json
//   TDH_INPUT      evdev 设备，默认 /dev/input/event0
//   TDH_BACKLIGHT  背光 brightness 路径，默认 /sys/class/backlight/backlight/brightness
//   TDH_DEBUG=1    打印收到的 evdev 事件（实机键码校准）
//   TDH_TICKS=N    跑 N 个 16ms 帧后退出（无头冒烟测试）
//   TDH_HTTP_PORT  状态/日志 HTTP 端口，默认 8081（电脑侧 http://掌机IP:端口/log）
#include "td_axis.h"
#include "td_crypto.h"
#include "td_http.h"
#include "td_input.h"
#include "td_json.h"
#include "td_keys.h"
#include "td_log.h"
#include "td_proto.h"
#include "td_ui.h"
#include "td_ws.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_CONFIG    "/roms/ports/tdh/config.json"
#define DEFAULT_INPUT     "/dev/input/event0"
#define DEFAULT_BACKLIGHT "/sys/class/backlight/backlight/brightness"

#define TICK_MS        16
#define PING_MS        1000
#define PROBE_MS       2000
#define BACKOFF_MIN_MS 1000
#define BACKOFF_MAX_MS 10000
#define DEADZONE_FRAC  0.15    /* 绝对位置轴的中心死区（占半量程比例） */
#define POINTER_SPEED  30.0    /* 绝对位置轴：满偏时每帧移动的像素 */
#define POINTER_REL_GAIN 1.2   /* 相对位移轴：每个位移单位折算的像素 */
#define POINTER_MIN_HALF 8.0   /* 绝对位置轴的最小半量程，避免过于敏感 */
#define DPAD_STEP      12
#define BRIGHT_MIN_STEP 4
#define BRIGHT_MAX_STEP 30
#define BRIGHT_ACCEL_MS 350
#define QUIT_HOLD_MS   2000
#define REMOTE_RETRY_MS 1000
#define REMOTE_RETRY_MAX 10
#define RX_TIMEOUT_MS  12000   /* 电脑超过这么久没消息就重连（电脑端 8 秒就断） */
#define HTTP_PORT      8081
#define MAX_PICKS      8       /* 最多记住/列出几台电脑 */

/* 长按手势：按下后按住 HOLD_MS 触发动作。 */
#define HOLD_NONE 0
#define HOLD_EXIT 1   /* START 长按：退出程序回 ES 菜单 */
#define HOLD_PICK 2   /* SELECT 长按：切换目标电脑 */
#define HOLD_MODE 3   /* MODE 长按：退出程序回 ES 菜单 */

typedef struct {
    char device_id[33];
    char device_name[64];
    char peer_ip[64];
    int  peer_port;
    char peer_fp[65];
    char token[65];
    char peer_id[65];
    char peer_name[64];
} config;

/* 一台电脑（发现到的 beacon，或已配对过的记录）。 */
typedef struct {
    char name[64];
    char ip[64];
    int  port;
    char fp[65];
    char token[65];
    char peer_id[65];
    int  paired;    /* 已经配对过（有 token），可以免配对直接登录 */
    int  online;    /* 刚才收到过它的 beacon */
} app_target;

typedef struct {
    config cfg;
    char cfg_path[256];
    char peers_path[256];
    char input_path[128];
    char bl_path[128];

    td_proto *proto;
    td_ws *ws;
    td_ui *ui;
    td_input *in;

    int ready;             /* 已收到 welcome */
    int remote_allowed;
    int hello_sent;
    int remote_hello_sent;
    int reveal_sent;
    int confirm_sent;
    int persisted;
    int drop_token;        /* error code == bad_token，tick 末尾清 token 重新配对 */
    int disco_on;
    char remote_why[128];
    int remote_enable_sent; /* 本会话已请求电脑打开遥控开关 */
    int remote_retry;        /* remote.hello 重试次数 */
    long next_remote_retry_ms;
    int hold_kind;          /* 当前按住的长按手势 */
    long hold_start_ms;
    int hold_fired;         /* 长按已触发，松开时不要再做短按动作 */
    int quit_requested;

    /* 目标电脑列表：known = 已配对过的（存在 peers.txt），picks = 当前选单 */
    app_target known[MAX_PICKS];
    int nknown;
    app_target picks[MAX_PICKS];
    int npicks;
    int pick_mode;
    int pick_index;

    double acc_x, acc_y;
    long next_ping_ms, next_probe_ms, next_connect_ms;
    long backoff_ms;
    long last_rx_ms;          /* 最后一次收到电脑消息的时间 */
    int bright_step, bright_dir;
    long bright_ms;

    int held[32];
    int nheld;
} app;

static volatile sig_atomic_t stop_flag;

static void on_signal(int sig) { (void)sig; stop_flag = 1; }

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* memmove：dst 和 src 可能是同一块内存（connect_peer 把 a->cfg.peer_ip
 * 传进来又写回 a->cfg.peer_ip），snprintf 重叠读写会把内容搅成空串。 */
static void copy_str(char *dst, size_t cap, const char *src) {
    if (!src) src = "";
    if (!dst || cap == 0) return;
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memmove(dst, src, n);
    dst[n] = '\0';
}

/* ---------------- 状态快照（给 HTTP 线程看） ---------------- */

typedef struct {
    int  ready;
    int  remote_allowed;
    int  disco_on;
    int  proto_state;
    int  rtt_ms;
    char peer_name[64];
    char peer_ip[64];
    char why[128];
    char axes[768];
} app_snapshot;

static app_snapshot g_snap;
static pthread_mutex_t g_snap_lock = PTHREAD_MUTEX_INITIALIZER;

/* 一根参与指针计算的轴：归一化后的值 + 归一化用的中心/半量程。 */
typedef struct {
    td_axis_info ax;
    double v;       /* -1..1（增量轴是像素） */
    double center;  /* 归一化中心 */
    double half;    /* 归一化半量程 */
    int is_rel;
} stick_axis;

#define MAX_STICK_AXES 8

/* 摇杆选源与归一化。主循环和 /state 输出共用同一份计算，
   保证状态里看到的方向和实际发给电脑的移动一致。
   consume=0 时不取走增量累计量（状态输出用，避免把主循环的数据吃掉）。 */
static int stick_axes(app *a, stick_axis *out, int max, int consume) {
    td_axis_info axes[64];
    int n = td_input_axes(a->in, axes, 64);
    int nu = 0;
    for (int i = 0; i < n && nu < max; i++) {
        int is_x = axes[i].code == ABS_X || axes[i].code == ABS_RX;
        int is_y = axes[i].code == ABS_Y || axes[i].code == ABS_RY;
        if (!is_x && !is_y) continue;
        /* 同一个 (设备, code) 同时有 EV_ABS 与 EV_REL 两路数据时，
           只保留事件多的那一路。 */
        int best = i;
        for (int j = 0; j < n; j++)
            if (axes[j].dev == axes[i].dev && axes[j].code == axes[i].code &&
                axes[j].events > axes[best].events)
                best = j;
        int dup = 0;
        for (int k = 0; k < nu; k++)
            if (out[k].ax.dev == axes[best].dev && out[k].ax.code == axes[best].code) dup = 1;
        if (dup) continue;
        out[nu].ax = axes[best];
        out[nu].v = 0;
        out[nu].center = 0;
        out[nu].half = 0;
        out[nu].is_rel = 0;
        nu++;
    }

    int have_abs = 0;
    for (int i = 0; i < nu; i++)
        if (out[i].ax.mode == TD_AXIS_ABS && out[i].ax.seen) have_abs = 1;

    for (int i = 0; i < nu; i++) {
        td_axis_info *ax = &out[i].ax;
        if (ax->mode == TD_AXIS_ABS) {
            if (!ax->seen) continue;          /* 没收到过事件的轴不动指针 */
            double center = 0, half = 0;
            int has_cap = ax->has_abs_cap ? 1 : (ax->cap_max > ax->cap_min ? 1 : 0);
            int cmin = ax->has_abs_cap ? ax->abs_min : ax->cap_min;
            int cmax = ax->has_abs_cap ? ax->abs_max : ax->cap_max;
            td_axis_center(cmin, cmax, ax->obs_min, ax->obs_max, has_cap, &center, &half);
            if (half < POINTER_MIN_HALF) half = POINTER_MIN_HALF;
            out[i].center = center;
            out[i].half = half;
            out[i].v = td_axis_norm((double)ax->value, center, half, DEADZONE_FRAC);
        } else if (ax->mode == TD_AXIS_REL) {
            long long d = ax->delta;
            if (consume) d = td_input_take_delta(a->in, ax->dev, ax->code, ax->rel);
            out[i].is_rel = 1;
            if (have_abs || !d) continue;      /* 绝对位置优先；用不上也把累计量取走 */
            out[i].v = (double)d * POINTER_REL_GAIN;
        }
    }
    return nu;
}

static void snapshot_update(app *a) {
    pthread_mutex_lock(&g_snap_lock);
    g_snap.ready = a->ready;
    g_snap.remote_allowed = a->remote_allowed;
    g_snap.disco_on = a->disco_on;
    g_snap.proto_state = td_proto_state(a->proto);
    g_snap.rtt_ms = td_proto_rtt_ms(a->proto);
    copy_str(g_snap.peer_name, sizeof g_snap.peer_name, a->cfg.peer_name);
    copy_str(g_snap.peer_ip, sizeof g_snap.peer_ip, a->cfg.peer_ip);
    copy_str(g_snap.why, sizeof g_snap.why, a->remote_why);

    /* 摇杆轴的实时状态：只列参与指针计算的那几根轴，带上归一化后的值，
       这样"推向右时 v 是正还是负"一眼就能看出来。 */
    if (a->in) {
        stick_axis st[MAX_STICK_AXES];
        int ns = stick_axes(a, st, MAX_STICK_AXES, 0);
        size_t used = 0;
        g_snap.axes[0] = '\0';
        for (int i = 0; i < ns; i++) {
            const char *m = st[i].ax.mode == TD_AXIS_ABS ? "ABS" :
                            st[i].ax.mode == TD_AXIS_REL ? "REL" : "--";
            int w = snprintf(g_snap.axes + used, sizeof g_snap.axes - used,
                             "%s%s:%s0x%02x %s v=%.2f c=%.1f h=%.1f raw=%d n=%ld 观测 %d..%d 声明 %d..%d",
                             used ? " | " : "", td_input_dev_name(a->in, st[i].ax.dev),
                             st[i].ax.rel ? "REL:" : "ABS:", st[i].ax.code, m, st[i].v,
                             st[i].center, st[i].half, st[i].ax.value, st[i].ax.events,
                             st[i].ax.obs_min, st[i].ax.obs_max,
                             st[i].ax.cap_min, st[i].ax.cap_max);
            if (w < 0 || (size_t)w >= sizeof g_snap.axes - used) break;
            used += (size_t)w;
        }
    }
    pthread_mutex_unlock(&g_snap_lock);
}

static void state_json(char *buf, size_t cap) {
    pthread_mutex_lock(&g_snap_lock);
    snprintf(buf, cap,
             "{\"ready\":%d,\"remote_allowed\":%d,\"disco\":%d,\"proto_state\":%d,"
             "\"rtt_ms\":%d,\"peer_name\":\"%s\",\"peer_ip\":\"%s\",\"why\":\"%s\",\"axes\":\"%s\"}",
             g_snap.ready, g_snap.remote_allowed, g_snap.disco_on, g_snap.proto_state,
             g_snap.rtt_ms, g_snap.peer_name, g_snap.peer_ip, g_snap.why, g_snap.axes);
    pthread_mutex_unlock(&g_snap_lock);
}

/* ---------------- 配置持久化 ---------------- */

static void mkdir_parents(const char *path) {
    char tmp[256];
    snprintf(tmp, sizeof tmp, "%s", path);
    char *slash = strrchr(tmp, '/');
    if (!slash) return;
    *slash = '\0';
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = '\0';
        mkdir(tmp, 0755);
        *p = '/';
    }
    mkdir(tmp, 0755);
}

static void cfg_defaults(config *c) {
    memset(c, 0, sizeof *c);
    uint8_t r[16];
    td_random(r, sizeof r);
    td_hex_encode(r, sizeof r, c->device_id);
    snprintf(c->device_name, sizeof c->device_name, "R36MAX2-%s", c->device_id + 24);
    c->peer_port = TD_PROTO_PORT;
}

static void load_config(app *a) {
    cfg_defaults(&a->cfg);
    FILE *f = fopen(a->cfg_path, "rb");
    if (!f) return;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return; }
    long n = ftell(f);
    if (n <= 0 || n > 65536) { fclose(f); return; }
    rewind(f);
    char *buf = malloc((size_t)n);
    if (!buf) { fclose(f); return; }
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    td_json *j = td_json_parse(buf, got);
    free(buf);
    if (!j) return;
    copy_str(a->cfg.device_id, sizeof a->cfg.device_id, td_json_get_str(j, "device_id", a->cfg.device_id));
    copy_str(a->cfg.device_name, sizeof a->cfg.device_name, td_json_get_str(j, "device_name", a->cfg.device_name));
    copy_str(a->cfg.peer_ip, sizeof a->cfg.peer_ip, td_json_get_str(j, "peer_ip", ""));
    a->cfg.peer_port = td_json_get_int(j, "peer_port", TD_PROTO_PORT);
    copy_str(a->cfg.peer_fp, sizeof a->cfg.peer_fp, td_json_get_str(j, "peer_fp", ""));
    copy_str(a->cfg.token, sizeof a->cfg.token, td_json_get_str(j, "token", ""));
    copy_str(a->cfg.peer_id, sizeof a->cfg.peer_id, td_json_get_str(j, "peer_id", ""));
    copy_str(a->cfg.peer_name, sizeof a->cfg.peer_name, td_json_get_str(j, "peer_name", ""));
    td_json_free(j);
}

static void save_config(app *a) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "device_id", a->cfg.device_id);
    td_json_obj_set_str(o, "device_name", a->cfg.device_name);
    td_json_obj_set_str(o, "peer_ip", a->cfg.peer_ip);
    td_json_obj_set_int(o, "peer_port", a->cfg.peer_port);
    td_json_obj_set_str(o, "peer_fp", a->cfg.peer_fp);
    td_json_obj_set_str(o, "token", a->cfg.token);
    td_json_obj_set_str(o, "peer_id", a->cfg.peer_id);
    td_json_obj_set_str(o, "peer_name", a->cfg.peer_name);
    char *text = td_json_obj_to_string(o);
    td_json_free(o);
    if (!text) return;
    mkdir_parents(a->cfg_path);
    FILE *f = fopen(a->cfg_path, "w");
    if (f) {
        fputs(text, f);
        fclose(f);
        chmod(a->cfg_path, 0600);   /* 存 token，仅本人可读 */
    }
    free(text);
}

/* ---------------- 已配对电脑清单（peers.txt） ----------------
 * config.json 只记"上次连的那台"，多台电脑要来回切就得再存一份清单：
 * 一行一台  ip|port|fp|token|peer_id|name 。 */

static void peers_path_of(const app *a, char *out, size_t cap) {
    char tmp[200];
    copy_str(tmp, sizeof tmp, a->cfg_path);
    char *slash = strrchr(tmp, '/');
    if (slash) *slash = '\0';
    else copy_str(tmp, sizeof tmp, ".");
    snprintf(out, cap, "%s/peers.txt", tmp);
}

static void known_upsert(app *a, const char *ip, int port, const char *fp,
                         const char *token, const char *peer_id, const char *name) {
    if (!ip || !ip[0] || !token || !token[0]) return;
    for (int i = 0; i < a->nknown; i++) {
        if (strcmp(a->known[i].ip, ip) != 0) continue;
        a->known[i].port = port;
        copy_str(a->known[i].fp, sizeof a->known[i].fp, fp);
        copy_str(a->known[i].token, sizeof a->known[i].token, token);
        copy_str(a->known[i].peer_id, sizeof a->known[i].peer_id, peer_id);
        if (name && name[0]) copy_str(a->known[i].name, sizeof a->known[i].name, name);
        a->known[i].paired = 1;
        return;
    }
    if (a->nknown >= MAX_PICKS) return;
    app_target *t = &a->known[a->nknown++];
    memset(t, 0, sizeof *t);
    copy_str(t->ip, sizeof t->ip, ip);
    t->port = port;
    copy_str(t->fp, sizeof t->fp, fp);
    copy_str(t->token, sizeof t->token, token);
    copy_str(t->peer_id, sizeof t->peer_id, peer_id);
    copy_str(t->name, sizeof t->name, name && name[0] ? name : "电脑");
    t->paired = 1;
}

static void peers_load(app *a) {
    a->nknown = 0;
    FILE *f = fopen(a->peers_path, "rb");
    if (!f) return;
    char line[512];
    while (a->nknown < MAX_PICKS && fgets(line, sizeof line, f)) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        if (!line[0] || line[0] == '#') continue;
        char *fields[6] = { 0 };
        int nf = 0;
        char *p = line;
        while (nf < 6) {
            fields[nf++] = p;
            char *bar = strchr(p, '|');
            if (!bar) break;
            *bar = '\0';
            p = bar + 1;
        }
        if (nf < 5 || !fields[0][0] || !fields[3][0]) continue;
        app_target *t = &a->known[a->nknown];
        memset(t, 0, sizeof *t);
        copy_str(t->ip, sizeof t->ip, fields[0]);
        t->port = atoi(fields[1]);
        copy_str(t->fp, sizeof t->fp, fields[2]);
        copy_str(t->token, sizeof t->token, fields[3]);
        copy_str(t->peer_id, sizeof t->peer_id, fields[4]);
        if (nf >= 6) copy_str(t->name, sizeof t->name, fields[5]);
        t->paired = 1;
        a->nknown++;
    }
    fclose(f);
}

static void peers_save(app *a) {
    known_upsert(a, a->cfg.peer_ip, a->cfg.peer_port, a->cfg.peer_fp,
                 a->cfg.token, a->cfg.peer_id, a->cfg.peer_name);
    char tmp[320];
    snprintf(tmp, sizeof tmp, "%s.tmp", a->peers_path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    for (int i = 0; i < a->nknown; i++) {
        app_target *t = &a->known[i];
        if (!t->token[0]) continue;      /* token 作废的机器不算"已配对" */
        char name[64];
        copy_str(name, sizeof name, t->name);
        for (char *q = name; *q; q++) if (*q == '|') *q = ' ';
        fprintf(f, "%s|%d|%s|%s|%s|%s\n", t->ip, t->port, t->fp, t->token,
                t->peer_id, name);
    }
    fclose(f);
    chmod(tmp, 0600);        /* 存 token，仅本人可读 */
    rename(tmp, a->peers_path);
}

/* 电脑说 token 失效：把这台机器的 token 从清单里划掉，下次重新配对。 */
static void known_forget_token(app *a, const char *ip) {
    if (!ip || !ip[0]) return;
    for (int i = 0; i < a->nknown; i++)
        if (strcmp(a->known[i].ip, ip) == 0) a->known[i].token[0] = '\0';
}

/* ---------------- 发送与断线 ---------------- */

static void schedule_reconnect(app *a) {
    long wait = a->backoff_ms ? a->backoff_ms : BACKOFF_MIN_MS;
    a->next_connect_ms = now_ms() + wait;
    a->backoff_ms = wait * 2 > BACKOFF_MAX_MS ? BACKOFF_MAX_MS : wait * 2;
}

static void drop_ws(app *a, const char *why) {
    if (a->ws) { td_ws_close(a->ws); a->ws = NULL; }
    a->ready = 0;
    a->remote_allowed = 0;
    a->hello_sent = a->remote_hello_sent = a->reveal_sent = a->confirm_sent = a->persisted = 0;
    a->remote_enable_sent = a->remote_retry = 0;
    a->nheld = 0;
    td_log_printf("[net] 断开：%s", why ? why : "");
    if (why && why[0]) td_ui_set_state(a->ui, TD_UI_DISCONNECTED, why);
    schedule_reconnect(a);
}

static int g_debug = 0;

static void send_json(app *a, char *json) {
    if (!json) return;
    if (g_debug) fprintf(stderr, "[tx] %s\n", json);
    if (a->ws && td_ws_send_text(a->ws, json) != 0) {
        free(json);
        drop_ws(a, "CONNECTION LOST");
        return;
    }
    free(json);
}

static void send_key(app *a, const char *code, int down) {
    if (!a->ready || !a->remote_allowed) return;
    send_json(a, td_proto_msg_key(code, down));
}

/* ---------------- 协议事件 ---------------- */

/* 官方错误码 → 中文（协议 P.E）。没有对应翻译时返回 NULL。 */
static const char *error_zh(const char *code) {
    if (!code || !code[0]) return NULL;
    if (!strcmp(code, "version_mismatch")) return "协议版本不匹配";
    if (!strcmp(code, "bad_token")) return "配对已失效，请重新配对";
    if (!strcmp(code, "pair_refused")) return "电脑拒绝配对";
    if (!strcmp(code, "pair_timeout")) return "配对超时";
    if (!strcmp(code, "busy")) return "电脑正与其他设备连接";
    if (!strcmp(code, "replaced")) return "已被其他设备取代";
    if (!strcmp(code, "released")) return "电脑已断开连接";
    if (!strcmp(code, "asleep")) return "电脑已休眠";
    if (!strcmp(code, "bad_message")) return "消息格式有误";
    return NULL;
}

/* 电脑端 why 文案 → 中文。认不出来就原样显示（UI 会转成大写 ASCII）。 */
static const char *why_zh(const char *why) {
    if (!why || !why[0]) return "";
    if (strstr(why, "Remote is off")) return "电脑未开启遥控开关";
    if (strstr(why, "mouse is on another device")) return "电脑鼠标在另一台设备上，请先切回本机";
    return why;
}

/* 请求电脑打开遥控开关（官方 Android 客户端同款 pair.sync）。 */
static void request_remote_enable(app *a) {
    if (!a->ready || a->remote_enable_sent) return;
    a->remote_enable_sent = 1;
    send_json(a, td_proto_msg_pair_sync_remote(1));
    td_ui_set_state(a->ui, TD_UI_PAIRING, "正在请求电脑开启遥控");
}

static void on_proto(void *ud, const char *type, const char *text) {
    app *a = ud;
    if (strcmp(type, "code") == 0) {
        td_ui_set_state(a->ui, TD_UI_NEED_CODE, "");
        td_ui_set_code(a->ui, text);
        td_ui_set_hint(a->ui, "请核对数字，按 START 确认");
    } else if (strcmp(type, "paired") == 0) {
        copy_str(a->cfg.token, sizeof a->cfg.token, td_proto_token(a->proto));
        copy_str(a->cfg.peer_id, sizeof a->cfg.peer_id, td_proto_peer_id(a->proto));
        copy_str(a->cfg.peer_name, sizeof a->cfg.peer_name, td_proto_peer_name(a->proto));
        save_config(a);
        peers_save(a);          /* 记进已配对清单，之后可以随时切回来 */
        a->persisted = 1;
        a->disco_on = 0;
        td_proto_discover_stop(a->proto);
        td_ui_set_peer(a->ui, td_proto_peer_name(a->proto), a->cfg.peer_fp);
        td_ui_set_state(a->ui, TD_UI_PAIRING, "配对成功，正在登录");
    } else if (strcmp(type, "welcome") == 0) {
        a->ready = 1;
        a->backoff_ms = 0;
        td_log_printf("[net] 已登录：%s", a->cfg.peer_name[0] ? a->cfg.peer_name : "电脑");
        td_ui_set_state(a->ui, TD_UI_CONNECTED, NULL);
        td_ui_set_peer(a->ui, td_proto_peer_name(a->proto), a->cfg.peer_fp);
        save_config(a);   /* peer_ip/port/fp 都在连上时更新过 */
    } else if (strcmp(type, "remote_enabled") == 0) {
        /* 电脑把遥控开关打开了：重新握手一次拿最新的 remote.state。 */
        a->remote_hello_sent = 0;
        a->next_remote_retry_ms = 0;
        td_ui_set_state(a->ui, TD_UI_PAIRING, "电脑已开启遥控，正在连接");
    } else if (strcmp(type, "remote_state") == 0) {
        td_json *j = td_json_parse(text, strlen(text));
        int allowed = j ? td_json_get_bool(j, "allowed", 0) : 0;
        int text_ok = j ? td_json_get_bool(j, "text", 1) : 1;
        int off = j ? td_json_get_bool(j, "off", 0) : 0;
        const char *why = j ? td_json_get_str(j, "why", "") : "";
        /* why 指向 json 树，free 之后就不能用了，先拷出来。 */
        char why_buf[128];
        copy_str(why_buf, sizeof why_buf, why);
        copy_str(a->remote_why, sizeof a->remote_why, why_buf);
        td_json_free(j);
        a->remote_allowed = allowed;
        td_log_printf("[remote] allowed=%d off=%d text=%d why=%s", allowed, off, text_ok, why_buf);
        if (!allowed) {
            td_ui_set_state(a->ui, TD_UI_REFUSED, off ? "电脑未开启遥控开关" : why_zh(why_buf));
            if (off) request_remote_enable(a);   /* 电脑没开遥控，掌机替它打开 */
        } else {
            a->remote_retry = 0;
            td_ui_set_state(a->ui, TD_UI_CONNECTED, NULL);
            td_ui_set_hint(a->ui, text_ok ? "" : "打字需电脑开启辅助功能权限");
        }
    } else if (strcmp(type, "error") == 0) {
        td_json *j = td_json_parse(text, strlen(text));
        const char *code = j ? td_json_get_str(j, "code", "") : "";
        const char *msg = j ? td_json_get_str(j, "message", "") : "";
        const char *zh = error_zh(code);
        char line[256];
        if (zh) snprintf(line, sizeof line, "%s", zh);
        else snprintf(line, sizeof line, "%s%s%s", code, (code[0] && msg[0]) ? ": " : "", msg);
        td_json_free(j);
        td_ui_set_state(a->ui, TD_UI_REFUSED, line);
        if (strcmp(td_proto_last_error_code(a->proto), "bad_token") == 0) a->drop_token = 1;
    }
}

/* ---------------- 输入映射 ---------------- */

static int is_held(app *a, int code) {
    for (int i = 0; i < a->nheld; i++) if (a->held[i] == code) return 1;
    return 0;
}

static void set_held(app *a, int code, int on) {
    if (on) {
        if (a->nheld < 32) a->held[a->nheld++] = code;
    } else {
        for (int i = 0; i < a->nheld; i++)
            if (a->held[i] == code) { a->held[i] = a->held[--a->nheld]; break; }
    }
}

static int shift_down(app *a) { return is_held(a, 0x138); }
static int ctrl_down(app *a)  { return is_held(a, 0x139); }

/* 确认配对码：只有在等码状态、且还没确认过时才发 pair.confirm。 */
static void confirm_pair(app *a) {
    if (a->confirm_sent || td_proto_state(a->proto) != TD_ST_NEED_CODE) return;
    a->confirm_sent = 1;
    send_json(a, td_proto_msg_pair_confirm());
    td_ui_set_state(a->ui, TD_UI_PAIRING, "等待电脑确认");
}

static void backlight_apply(app *a, int dir) {
    long t = now_ms();
    if (a->bright_dir == dir && t - a->bright_ms < BRIGHT_ACCEL_MS) {
        a->bright_step += 4;
        if (a->bright_step > BRIGHT_MAX_STEP) a->bright_step = BRIGHT_MAX_STEP;
    } else {
        a->bright_step = BRIGHT_MIN_STEP;
    }
    a->bright_ms = t;
    a->bright_dir = dir;

    int fd = open(a->bl_path, O_RDWR);
    if (fd < 0) return;
    char buf[16] = { 0 };
    ssize_t n = read(fd, buf, sizeof buf - 1);
    if (n <= 0) { close(fd); return; }
    int cur = atoi(buf) + dir * a->bright_step;
    if (cur < 0) cur = 0;
    if (cur > 255) cur = 255;
    int len = snprintf(buf, sizeof buf, "%d\n", cur);
    lseek(fd, 0, SEEK_SET);
    if (write(fd, buf, (size_t)len) < 0) { /* 只读背光就算了 */ }
    close(fd);
}

static void do_reconnect(app *a) {
    td_ui_set_state(a->ui, TD_UI_SEARCHING, "正在重连");
    if (a->ws) { td_ws_close(a->ws); a->ws = NULL; }
    a->ready = 0;
    a->remote_allowed = 0;
    a->backoff_ms = 0;
    a->next_connect_ms = 0;
}

/* 选择目标电脑（定义在"连接与发现"一节）。 */
static void pick_refresh(app *a);
static void pick_add(app *a, const char *ip, int port, const char *fp, const char *name);
static void enter_pick_mode(app *a);
static void pick_confirm(app *a);
static void cancel_pick(app *a);

static void key_action(app *a, const td_key_binding *b, int down) {
    if (g_debug)
        td_log_printf("[act] 0x%03x -> %s%s", b->evdev_code,
                      b->code ? b->code : "动作", down ? "（按下）" : "（松开）");
    switch (b->action) {
    case TD_ACT_KEY: {
        int mod = strcmp(b->code, "ShiftLeft") == 0 || strcmp(b->code, "ControlLeft") == 0;
        if (down) {
            if (is_held(a, b->evdev_code)) return;
            if (!mod) {
                /* 组合键：先把按住的修饰键重发一遍，再发普通键。 */
                if (shift_down(a)) send_key(a, "ShiftLeft", 1);
                if (ctrl_down(a)) send_key(a, "ControlLeft", 1);
            }
            set_held(a, b->evdev_code, 1);
            send_key(a, b->code, 1);
            td_ui_set_hint(a->ui, b->code);
        } else {
            if (!is_held(a, b->evdev_code)) return;
            set_held(a, b->evdev_code, 0);
            send_key(a, b->code, 0);
        }
        break;
    }
    case TD_ACT_MOUSE_LEFT:
    case TD_ACT_MOUSE_RIGHT:
    case TD_ACT_MOUSE_MIDDLE: {
        int btn = b->action == TD_ACT_MOUSE_LEFT ? 0 : b->action == TD_ACT_MOUSE_RIGHT ? 1 : 2;
        if (down) {
            if (is_held(a, b->evdev_code)) return;
            set_held(a, b->evdev_code, 1);
            if (a->ready && a->remote_allowed) send_json(a, td_proto_msg_button(btn, 1));
        } else {
            if (!is_held(a, b->evdev_code)) return;
            set_held(a, b->evdev_code, 0);
            if (a->ready && a->remote_allowed) send_json(a, td_proto_msg_button(btn, 0));
        }
        break;
    }
    case TD_ACT_POINTER_UP:
    case TD_ACT_POINTER_DOWN:
    case TD_ACT_POINTER_LEFT:
    case TD_ACT_POINTER_RIGHT: {
        if (!down) { set_held(a, b->evdev_code, 0); return; }
        if (a->pick_mode) {
            /* 选择目标电脑：上下键切换候选。 */
            if (b->action == TD_ACT_POINTER_UP) a->pick_index--;
            else if (b->action == TD_ACT_POINTER_DOWN) a->pick_index++;
            if (a->npicks > 0) {
                if (a->pick_index < 0) a->pick_index = a->npicks - 1;
                if (a->pick_index >= a->npicks) a->pick_index = 0;
            }
            if (a->pick_index < 0) a->pick_index = 0;
            pick_refresh(a);
            return;
        }
        if (a->ready && a->remote_allowed) {
            int dx = b->action == TD_ACT_POINTER_LEFT ? -DPAD_STEP : b->action == TD_ACT_POINTER_RIGHT ? DPAD_STEP : 0;
            int dy = b->action == TD_ACT_POINTER_UP ? -DPAD_STEP : b->action == TD_ACT_POINTER_DOWN ? DPAD_STEP : 0;
            send_json(a, td_proto_msg_move(dx, dy));
        }
        set_held(a, b->evdev_code, 1);
        break;
    }
    case TD_ACT_BRIGHT_UP:
        if (down) backlight_apply(a, 1);
        break;
    case TD_ACT_BRIGHT_DOWN:
        if (down) backlight_apply(a, -1);
        break;
    case TD_ACT_START:
        /* START：短按确认配对/重试开遥控，长按 2 秒退出程序。 */
        if (down) {
            if (a->pick_mode) { pick_confirm(a); break; }
            a->hold_kind = HOLD_EXIT;
            a->hold_start_ms = now_ms();
            a->hold_fired = 0;
            td_ui_set_hint(a->ui, "长按 2 秒退出程序");
        } else {
            if (a->hold_kind != HOLD_EXIT) break;   /* 没按过（按键被别的分支吃掉了） */
            a->hold_kind = HOLD_NONE;
            if (a->hold_fired) break;              /* 长按已经退出程序了 */
            if (a->ready && !a->remote_allowed) {
                /* 被拒绝时按 START 再请求一次电脑打开遥控开关。 */
                a->remote_enable_sent = 0;
                request_remote_enable(a);
            }
        }
        break;
    case TD_ACT_SELECT:
        /* SELECT：短按发 Tab，长按 2 秒切换目标电脑。 */
        if (down) {
            if (a->pick_mode) break;              /* 选择模式下 SELECT 什么都不做 */
            a->hold_kind = HOLD_PICK;
            a->hold_start_ms = now_ms();
            a->hold_fired = 0;
            td_ui_set_hint(a->ui, "长按 2 秒切换电脑");
        } else {
            if (a->hold_kind != HOLD_PICK) break;
            a->hold_kind = HOLD_NONE;
            if (a->hold_fired) break;             /* 长按已经进选单了 */
            if (a->pick_mode) break;              /* 选择模式下不发 Tab */
            /* 短按：抬起时才发 Tab，避免长按切换电脑时顺手按出一个 Tab */
            send_key(a, b->code, 1);
            send_key(a, b->code, 0);
            td_ui_set_hint(a->ui, b->code);
        }
        break;
    case TD_ACT_RECONNECT:
        if (!down) return;
        do_reconnect(a);
        break;
    case TD_ACT_QUIT:
        /* MODE：短按重连（选单里是取消），按住 2 秒退出程序回 ES 菜单。 */
        if (down) {
            a->hold_kind = HOLD_MODE;
            a->hold_start_ms = now_ms();
            a->hold_fired = 0;
            td_ui_set_hint(a->ui, "按住 2 秒退出程序");
        } else {
            if (a->hold_kind != HOLD_MODE) break;
            a->hold_kind = HOLD_NONE;
            if (a->hold_fired) break;             /* 长按已经退出程序了 */
            if (a->pick_mode) { cancel_pick(a); break; }
            do_reconnect(a);
        }
        break;
    case TD_ACT_NONE:
    default:
        break;
    }
}

static void on_input(void *ud, const td_ev *ev) {
    app *a = ud;
    if (g_debug)
        fprintf(stderr, "[ev] kind=%d code=0x%x value=%d\n", ev->kind, ev->code, ev->value);
    if (ev->kind == TD_EV_BUTTON) {
        /* 按键事件进日志环：实机键码校准全靠它。长按的重复事件（value==2）不进环，
         * 否则按住一个键就能把 400 行的日志刷满。 */
        if (ev->value != 2)
            td_log_printf("[key] dev=%s code=0x%03x %s", td_input_dev_name(a->in, ev->dev),
                          ev->code, ev->value ? "按下" : "松开");
    } else if (ev->kind == TD_EV_AXIS) {
        /* 轴事件只写文件：摇杆校准要看原始数值流，进环形缓冲会把它冲掉。 */
        td_log_file_printf("[ax] dev=%s %s code=0x%02x value=%d",
                           td_input_dev_name(a->in, ev->dev), ev->rel ? "REL" : "ABS",
                           ev->code, ev->value);
        static int seen[32];
        static int nseen;
        int known = 0;
        for (int i = 0; i < nseen; i++) if (seen[i] == ev->code) known = 1;
        if (!known && nseen < 32) {
            seen[nseen++] = ev->code;
            td_log_printf("[axis] dev=%s %s code=0x%03x 首个值 %d",
                          td_input_dev_name(a->in, ev->dev), ev->rel ? "REL" : "ABS",
                          ev->code, ev->value);
        }
    }
    if (ev->kind != TD_EV_BUTTON) return;

    /* 等配对码时，START / SELECT 都当作「确认」，免得不同手柄键码不一样。 */
    if (td_proto_state(a->proto) == TD_ST_NEED_CODE && ev->value != 0 &&
        (ev->code == 0x13a || ev->code == 0x13b)) {
        confirm_pair(a);
        return;
    }

    const td_key_binding *b = td_keys_lookup(ev->code);
    if (!b) {
        td_log_printf("[key] code=0x%03x 还没映射", ev->code);
        if (g_debug) fprintf(stderr, "[ev] unmapped button code=0x%x\n", ev->code);
        return;
    }
    if (g_debug) fprintf(stderr, "[key] code=0x%x action=%d down=%d\n", ev->code, b->action, ev->value != 0);
    if (ev->value == 2) {
        /* 长按重复：只有指针步进和背光需要连发。 */
        if (b->action == TD_ACT_POINTER_UP || b->action == TD_ACT_POINTER_DOWN ||
            b->action == TD_ACT_POINTER_LEFT || b->action == TD_ACT_POINTER_RIGHT ||
            b->action == TD_ACT_BRIGHT_UP || b->action == TD_ACT_BRIGHT_DOWN)
            key_action(a, b, 1);
        return;
    }
    key_action(a, b, ev->value != 0);
}

/* ---------------- 连接与发现 ---------------- */

static void new_proto(app *a) {
    if (a->proto) td_proto_free(a->proto);
    a->proto = td_proto_new(a->cfg.device_id, a->cfg.device_name);
    td_proto_set_cb(a->proto, on_proto, a);
}

static void start_discovery(app *a) {
    if (a->disco_on || !a->proto) return;
    td_proto_discover_start(a->proto);
    a->disco_on = 1;
    a->next_probe_ms = 0;
}

static void connect_peer(app *a, const char *ip, int port, const char *fp) {
    char err[256] = { 0 };
    td_ws *ws = td_ws_connect(ip, port, (fp && fp[0]) ? fp : NULL, err, sizeof err);
    if (!ws) {
        if (strstr(err, "certificate changed")) {
            /* Mac 重装/换证书：清掉旧指纹和 token，重新配对同一个目标 IP。 */
            a->cfg.peer_fp[0] = a->cfg.token[0] = '\0';
            save_config(a);
            td_ui_set_state(a->ui, TD_UI_REFUSED, "证书已变更，请重新配对");
        } else {
            td_ui_set_state(a->ui, TD_UI_DISCONNECTED, err);
        }
        schedule_reconnect(a);
        return;
    }

    if (a->disco_on) { td_proto_discover_stop(a->proto); a->disco_on = 0; }
    a->ws = ws;
    new_proto(a);
    a->ready = 0;
    a->remote_allowed = 0;
    a->hello_sent = a->remote_hello_sent = a->reveal_sent = a->confirm_sent = 0;
    a->remote_enable_sent = a->remote_retry = 0;
    a->nheld = 0;
    a->last_rx_ms = now_ms();
    td_log_printf("[net] 已连接 %s:%d", ip, port);

    const char *wfp = td_ws_peer_fp(ws);
    if (wfp && wfp[0]) copy_str(a->cfg.peer_fp, sizeof a->cfg.peer_fp, wfp);
    copy_str(a->cfg.peer_ip, sizeof a->cfg.peer_ip, ip);
    a->cfg.peer_port = port;
    /* 固定目标也要显示对端名字，否则底部提示（退出/核对数字）没地方显示。 */
    td_ui_set_peer(a->ui, a->cfg.peer_name[0] ? a->cfg.peer_name : "电脑", a->cfg.peer_fp);

    if (a->cfg.token[0]) {
        td_proto_restore(a->proto, a->cfg.peer_ip, a->cfg.peer_port, a->cfg.peer_fp,
                         a->cfg.token, a->cfg.peer_id, a->cfg.peer_name);
        send_json(a, td_proto_msg_hello(a->cfg.device_id, a->cfg.device_name, a->cfg.token));
        a->hello_sent = 1;
        td_ui_set_state(a->ui, TD_UI_PAIRING, "正在登录");
    } else {
        td_proto_begin_pair(a->proto, a->cfg.peer_fp);
        char commit[65];
        td_proto_make_commit(a->proto, commit);
        send_json(a, td_proto_msg_pair_start(a->cfg.device_id, a->cfg.device_name, commit));
        td_ui_set_state(a->ui, TD_UI_PAIRING, "等待配对");
    }
}

/* ---------------- 选择目标电脑 ---------------- */

/* 把选单画到屏幕上：已配对过的电脑即使现在没广播也留着（标"未上线"）。 */
static void pick_refresh(app *a) {
    if (!a->pick_mode) return;
    const char *items[MAX_PICKS];
    char line[MAX_PICKS][96];
    for (int i = 0; i < a->npicks; i++) {
        app_target *t = &a->picks[i];
        char nm[20];
        copy_str(nm, sizeof nm, t->name[0] ? t->name : "电脑");
        snprintf(line[i], sizeof line[i], "%s  %s%s", nm, t->ip,
                 t->online ? "" : "  未上线");
        items[i] = line[i];
    }
    td_ui_set_list(a->ui, items, a->npicks, a->pick_index);
    td_ui_set_state(a->ui, TD_UI_PICK, a->npicks ? "上下选择，START 确认" : "正在搜索电脑");
    td_ui_set_hint(a->ui, "MODE 取消");
}

/* 收到一台电脑的 beacon：已经在单子里就更新，不在就加进去。 */
static void pick_add(app *a, const char *ip, int port, const char *fp, const char *name) {
    if (!ip || !ip[0]) return;
    for (int i = 0; i < a->npicks; i++) {
        if (strcmp(a->picks[i].ip, ip) != 0) continue;
        if (name && name[0]) copy_str(a->picks[i].name, sizeof a->picks[i].name, name);
        if (fp && fp[0]) copy_str(a->picks[i].fp, sizeof a->picks[i].fp, fp);
        a->picks[i].port = port;
        a->picks[i].online = 1;
        pick_refresh(a);
        return;
    }
    if (a->npicks >= MAX_PICKS) return;
    app_target *t = &a->picks[a->npicks++];
    memset(t, 0, sizeof *t);
    copy_str(t->ip, sizeof t->ip, ip);
    t->port = port;
    copy_str(t->fp, sizeof t->fp, fp);
    copy_str(t->name, sizeof t->name, name && name[0] ? name : "电脑");
    t->online = 1;
    for (int i = 0; i < a->nknown; i++) {
        if (strcmp(a->known[i].ip, ip) != 0) continue;
        copy_str(t->token, sizeof t->token, a->known[i].token);
        copy_str(t->peer_id, sizeof t->peer_id, a->known[i].peer_id);
        if (!t->name[0] || !strcmp(t->name, "电脑"))
            copy_str(t->name, sizeof t->name, a->known[i].name);
        t->paired = 1;
        break;
    }
    pick_refresh(a);
}

/* 长按 SELECT：进入选单模式，先断开当前连接。 */
static void enter_pick_mode(app *a) {
    if (a->pick_mode) return;
    if (a->ws) { td_ws_close(a->ws); a->ws = NULL; }
    a->ready = 0;
    a->remote_allowed = 0;
    a->hello_sent = a->remote_hello_sent = a->reveal_sent = a->confirm_sent = 0;
    a->remote_enable_sent = a->remote_retry = 0;
    a->nheld = 0;
    a->backoff_ms = 0;
    a->next_connect_ms = 0;
    a->pick_mode = 1;
    a->npicks = 0;
    a->pick_index = 0;
    for (int i = 0; i < a->nknown && a->npicks < MAX_PICKS; i++) {
        a->picks[a->npicks] = a->known[i];
        a->picks[a->npicks].online = 0;
        a->npicks++;
    }
    td_log_printf("[pick] 进入选择目标电脑，已知 %d 台", a->npicks);
    start_discovery(a);
    pick_refresh(a);
}

/* 选单里选中一台：切过去（已配对过的直接登录，新的走配对）。 */
static void pick_confirm(app *a) {
    if (!a->pick_mode) return;
    if (a->npicks <= 0) {
        td_ui_set_hint(a->ui, "没有找到电脑");
        return;
    }
    app_target *t = &a->picks[a->pick_index];
    if (!t->ip[0]) return;
    copy_str(a->cfg.peer_ip, sizeof a->cfg.peer_ip, t->ip);
    a->cfg.peer_port = t->port > 0 ? t->port : TD_PROTO_PORT;
    copy_str(a->cfg.peer_fp, sizeof a->cfg.peer_fp, t->fp);
    copy_str(a->cfg.token, sizeof a->cfg.token, t->token);
    copy_str(a->cfg.peer_id, sizeof a->cfg.peer_id, t->peer_id);
    if (t->name[0]) copy_str(a->cfg.peer_name, sizeof a->cfg.peer_name, t->name);
    a->pick_mode = 0;
    a->npicks = 0;
    td_log_printf("[pick] 切换目标电脑 %s %s:%d", a->cfg.peer_name,
                  a->cfg.peer_ip, a->cfg.peer_port);
    connect_peer(a, a->cfg.peer_ip, a->cfg.peer_port, a->cfg.peer_fp);
}

/* 取消选择：回到原来那台电脑。 */
static void cancel_pick(app *a) {
    if (!a->pick_mode) return;
    a->pick_mode = 0;
    a->npicks = 0;
    td_log_printf("[pick] 取消切换");
    if (a->cfg.peer_ip[0]) {
        a->backoff_ms = 0;
        a->next_connect_ms = 0;
        do_reconnect(a);
    } else {
        td_ui_set_state(a->ui, TD_UI_SEARCHING, "正在搜索电脑");
    }
}

static void discovery_tick(app *a, long now) {
    if (a->ws) return;
    /* 配了固定目标就不再广播发现；但选单模式下要继续搜，才能列出别的电脑。 */
    if (!a->pick_mode && a->cfg.peer_ip[0]) return;
    if (!a->disco_on) start_discovery(a);
    if (now >= a->next_probe_ms) {
        td_proto_discover_probe(a->proto);
        a->next_probe_ms = now + PROBE_MS;
    }
    char buf[2048];
    while (td_proto_discover_next(a->proto, buf, sizeof buf)) {
        td_json *j = td_json_parse(buf, strlen(buf));
        const char *name = j ? td_json_get_str(j, "name", "") : "";
        char peer[64];
        copy_str(peer, sizeof peer, name);
        td_json_free(j);
        if (a->pick_mode) {
            pick_add(a, td_proto_peer_ip(a->proto), td_proto_peer_port(a->proto),
                     td_proto_peer_fp(a->proto), peer);
            continue;
        }
        td_ui_set_peer(a->ui, peer[0] ? peer : "MAC", td_proto_peer_fp(a->proto));
        td_ui_set_state(a->ui, TD_UI_PAIRING, "已找到电脑");
        connect_peer(a, td_proto_peer_ip(a->proto), td_proto_peer_port(a->proto),
                     td_proto_peer_fp(a->proto));
        return;
    }
}

/* ---------------- 每帧 ---------------- */

static void session_tick(app *a, long now) {
    char buf[16384];
    int n;
    while ((n = td_ws_recv_text(a->ws, buf, sizeof buf, 0)) > 0) {
        char sas[7];
        if (g_debug) fprintf(stderr, "[rx] %s\n", buf);
        a->last_rx_ms = now;
        td_proto_handle(a->proto, buf, sas, sizeof sas);
        if (sas[0]) {
            td_ui_set_state(a->ui, TD_UI_NEED_CODE, NULL);
            td_ui_set_code(a->ui, sas);
            td_ui_set_hint(a->ui, "请核对数字，按 START 确认");
        }
    }
    if (n < 0) {
        td_log_printf("[net] 连接断开，准备重连");
        drop_ws(a, "CONNECTION LOST");
        return;
    }

    int pong_ts = 0;
    if (td_proto_take_pong(a->proto, &pong_ts)) send_json(a, td_proto_msg_pong(pong_ts));

    int st = td_proto_state(a->proto);
    if (st == TD_ST_NEED_CODE && !a->reveal_sent) {
        a->reveal_sent = 1;
        send_json(a, td_proto_msg_pair_reveal(td_proto_my_nonce(a->proto)));
    }
    if (st == TD_ST_PAIRED && !a->hello_sent) {
        a->hello_sent = 1;
        send_json(a, td_proto_msg_hello(a->cfg.device_id, a->cfg.device_name, a->cfg.token));
    }
    if (a->ready && !a->remote_hello_sent) {
        a->remote_hello_sent = 1;
        a->next_remote_retry_ms = now + REMOTE_RETRY_MS;
        send_json(a, td_proto_msg_hello_remote());
    } else if (a->ready && !a->remote_allowed && a->remote_retry < REMOTE_RETRY_MAX &&
               now >= a->next_remote_retry_ms) {
        /* 还没被接管：再问一次电脑现在能不能遥控（电脑刚开开关时会回 allowed）。 */
        a->remote_retry++;
        a->next_remote_retry_ms = now + REMOTE_RETRY_MS;
        send_json(a, td_proto_msg_hello_remote());
    }
    if (a->ws && !a->drop_token && now >= a->next_ping_ms) {
        /* 心跳不看 ready：电脑端 8 秒没听到动静就掐掉会话，
         * 哪怕还在握手阶段也得让电脑知道这边活着。 */
        a->next_ping_ms = now + PING_MS;
        send_json(a, td_proto_msg_ping((int)(now & 0x7fffffff)));
        td_proto_note_ping_sent(a->proto);
    }

    if (a->ready && now - a->last_rx_ms > RX_TIMEOUT_MS) {
        /* 电脑端每 1 秒会发一次 ping；这么久都没消息，说明链路已经废了，
         * 主动断开重连，别抱着死连接干等。 */
        td_log_printf("[net] %ld ms 没收到电脑消息，主动重连", now - a->last_rx_ms);
        drop_ws(a, "电脑无响应");
        return;
    }

    if (a->ready && a->remote_allowed) {
        /* 摇杆：绝对位置轴优先，没有才退回增量轴。
           X/RX 管左右，Y/RY 管上下。掌机上报的 ABS_Y 与鼠标 Y 同向
           （往上推数值变小），电脑端 dy>0 是光标往下，所以直接用原值：
           往上推 → dy 为负 → 光标往上。 */
        double nx = 0, ny = 0;   /* 绝对位置：-1..1 */
        double rx = 0, ry = 0;   /* 增量：像素 */
        stick_axis st[MAX_STICK_AXES];
        int ns = stick_axes(a, st, MAX_STICK_AXES, 1);
        for (int i = 0; i < ns; i++) {
            double v = st[i].v;
            if (v > 8) v = 8;
            if (v < -8) v = -8;
            int is_x = st[i].ax.code == ABS_X || st[i].ax.code == ABS_RX;
            if (is_x) {
                if (st[i].is_rel) rx += v; else nx += v;
            } else {
                if (st[i].is_rel) ry += v; else ny += v;
            }
        }
        a->acc_x += nx * POINTER_SPEED + rx;
        a->acc_y += ny * POINTER_SPEED + ry;
        int dx = (int)a->acc_x, dy = (int)a->acc_y;
        if (dx || dy) {
            a->acc_x -= dx;
            a->acc_y -= dy;
            send_json(a, td_proto_msg_move(dx, dy));
            td_log_file_printf("[mm] dx=%d dy=%d", dx, dy);
        }
    }
}

int main(void) {
    app a;
    memset(&a, 0, sizeof a);
    g_debug = getenv("TDH_DEBUG") ? 1 : 0;

    const char *cfg = getenv("TDH_CONFIG");
    copy_str(a.cfg_path, sizeof a.cfg_path, cfg ? cfg : DEFAULT_CONFIG);
    const char *inp = getenv("TDH_INPUT");
    copy_str(a.input_path, sizeof a.input_path, inp ? inp : DEFAULT_INPUT);
    const char *bl = getenv("TDH_BACKLIGHT");
    copy_str(a.bl_path, sizeof a.bl_path, bl ? bl : DEFAULT_BACKLIGHT);

    load_config(&a);
    peers_path_of(&a, a.peers_path, sizeof a.peers_path);
    peers_load(&a);
    /* 上次连的那台也进清单，切换时才知道有它可选。 */
    if (a.cfg.token[0])
        known_upsert(&a, a.cfg.peer_ip, a.cfg.peer_port, a.cfg.peer_fp,
                     a.cfg.token, a.cfg.peer_id, a.cfg.peer_name);
    peers_save(&a);

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    td_log_init();
    td_log_printf("[boot] tdh 启动 pid=%d", (int)getpid());

    a.ui = td_ui_new();
    if (!a.ui) {
        fprintf(stderr, "tdh: cannot create UI window\n");
        return 1;
    }
    td_ui_set_state(a.ui, TD_UI_SEARCHING, "正在搜索电脑");

    new_proto(&a);
    /* 手柄不一定是 event0：先把 /dev/input 下所有 eventN 都收上，再退回指定设备。 */
    a.in = td_input_open_dir("/dev/input");
    if (a.in) td_input_set_cb(a.in, on_input, &a);
    else {
        a.in = td_input_open(a.input_path);
        if (a.in) td_input_set_cb(a.in, on_input, &a);
        else td_log_printf("[input] 找不到输入设备 %s", a.input_path);
    }

    {
        int port = HTTP_PORT;
        const char *p = getenv("TDH_HTTP_PORT");
        if (p && *p) port = atoi(p);
        if (td_http_start(port, state_json) != 0)
            td_log_printf("[http] 状态端口 %d 启动失败", port);
    }

    if (a.cfg.peer_ip[0]) {
        td_ui_set_state(a.ui, TD_UI_PAIRING, a.cfg.token[0] ? "正在登录" : "正在连接");
        connect_peer(&a, a.cfg.peer_ip, a.cfg.peer_port, a.cfg.peer_fp);
    } else {
        start_discovery(&a);
    }

    long max_ticks = 0;
    const char *ticks_env = getenv("TDH_TICKS");
    if (ticks_env) max_ticks = atol(ticks_env);
    long tick = 0;

    while (!stop_flag) {
        long now = now_ms();

        if (td_http_quit_requested()) {
            td_log_printf("[boot] 收到退出请求，退出程序");
            break;
        }
        if (a.in) td_input_poll(a.in);
        discovery_tick(&a, now);
        if (!a.ws && !a.pick_mode && now >= a.next_connect_ms && a.cfg.peer_ip[0])
            connect_peer(&a, a.cfg.peer_ip, a.cfg.peer_port, a.cfg.peer_fp);
        if (a.ws) session_tick(&a, now);

        if (a.drop_token) {
            a.drop_token = 0;
            a.cfg.token[0] = a.cfg.peer_id[0] = '\0';
            save_config(&a);
            known_forget_token(&a, a.cfg.peer_ip);
            peers_save(&a);
            drop_ws(&a, "PAIRING EXPIRED - RE-PAIR");
            td_ui_set_state(a.ui, TD_UI_SEARCHING, "正在搜索电脑");
        }

        if (a.hold_kind != HOLD_NONE && !a.hold_fired) {
            long left = QUIT_HOLD_MS - (now - a.hold_start_ms);
            if (left <= 0) {
                a.hold_fired = 1;
                if (a.hold_kind == HOLD_PICK) enter_pick_mode(&a);
                else a.quit_requested = 1;
            } else {
                char hint[64];
                snprintf(hint, sizeof hint, "长按%s %d",
                         a.hold_kind == HOLD_PICK ? "换电脑" : "退出",
                         (int)((left + 999) / 1000));
                td_ui_set_hint(a.ui, hint);
            }
        }
        if (a.quit_requested) break;

        td_ui_render(a.ui);
        snapshot_update(&a);

        tick++;
        if (max_ticks && tick >= max_ticks) break;
        struct timespec nap = { 0, TICK_MS * 1000000L };
        nanosleep(&nap, NULL);
    }

    if (a.ws) td_ws_close(a.ws);
    td_log_printf("[boot] 退出");
    if (a.in) td_input_close(a.in);
    if (a.proto) {
        td_proto_discover_stop(a.proto);
        td_proto_free(a.proto);
    }
    td_ui_free(a.ui);
    return 0;
}
