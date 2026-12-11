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

typedef struct {
    config cfg;
    char cfg_path[256];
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
    int quit_hold;           /* MODE 正按住 */
    long quit_hold_ms;
    int quit_requested;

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

    /* 摇杆轴的实时状态：哪个设备、哪个轴、当前值、工作方式。 */
    if (a->in) {
        td_axis_info axes[64];
        int n = td_input_axes(a->in, axes, 64);
        size_t used = 0;
        g_snap.axes[0] = '\0';
        for (int i = 0; i < n; i++) {
            const char *m = axes[i].mode == TD_AXIS_ABS ? "ABS" :
                            axes[i].mode == TD_AXIS_REL ? "REL" : "--";
            int w = snprintf(g_snap.axes + used, sizeof g_snap.axes - used,
                             "%s%s:%s0x%02x %s v=%d rest=%d n=%ld 观测 %d..%d 声明 %d..%d",
                             used ? " | " : "", td_input_dev_name(a->in, axes[i].dev),
                             axes[i].rel ? "REL:" : "ABS:", axes[i].code, m, axes[i].value,
                             axes[i].rest, axes[i].events, axes[i].obs_min, axes[i].obs_max,
                             axes[i].cap_min, axes[i].cap_max);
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
    case TD_ACT_CONFIRM:
        if (!down) return;
        if (td_proto_state(a->proto) == TD_ST_NEED_CODE) confirm_pair(a);
        else if (a->ready && !a->remote_allowed) {
            /* 被拒绝时按 START 再请求一次电脑打开遥控开关。 */
            a->remote_enable_sent = 0;
            request_remote_enable(a);
        }
        break;
    case TD_ACT_RECONNECT:
        if (!down) return;
        do_reconnect(a);
        break;
    case TD_ACT_QUIT:
        /* MODE：短按重连，按住 2 秒退出程序回 ES 菜单。 */
        if (down) {
            a->quit_hold = 1;
            a->quit_hold_ms = now_ms();
            td_ui_set_hint(a->ui, "按住 2 秒退出程序");
        } else {
            a->quit_hold = 0;
            if (!a->quit_requested) do_reconnect(a);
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

static void discovery_tick(app *a, long now) {
    if (a->ws || a->cfg.peer_ip[0]) return;   /* 配了固定目标就不再广播发现 */
    if (!a->disco_on) start_discovery(a);
    if (now >= a->next_probe_ms) {
        td_proto_discover_probe(a->proto);
        a->next_probe_ms = now + PROBE_MS;
    }
    char buf[2048];
    while (td_proto_discover_next(a->proto, buf, sizeof buf)) {
        td_json *j = td_json_parse(buf, strlen(buf));
        const char *name = j ? td_json_get_str(j, "name", "MAC") : "MAC";
        char peer[64];
        copy_str(peer, sizeof peer, name);
        td_json_free(j);
        td_ui_set_peer(a->ui, peer, td_proto_peer_fp(a->proto));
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
        /* 摇杆选源：
           - 同一个 (设备, code) 可能同时有 EV_ABS 与 EV_REL 两路数据（两套码值
             都是 0x00/0x01 这套数字），只保留事件多的那一路；
           - 有能用的绝对位置轴就用绝对位置（按中心/半量程归一化），
             否则退回增量轴（每次上报的就是位移量）。 */
        td_axis_info axes[64];
        int n = td_input_axes(a->in, axes, 64);
        td_axis_info use[64];
        int nu = 0;
        for (int i = 0; i < n; i++) {
            int best = i;
            for (int j = 0; j < n; j++)
                if (axes[j].dev == axes[i].dev && axes[j].code == axes[i].code &&
                    axes[j].events > axes[best].events)
                    best = j;
            int dup = 0;
            for (int k = 0; k < nu; k++)
                if (use[k].dev == axes[best].dev && use[k].code == axes[best].code) { dup = 1; break; }
            if (dup) continue;
            use[nu++] = axes[best];
        }

        int have_abs = 0;
        for (int i = 0; i < nu; i++)
            if (use[i].mode == TD_AXIS_ABS && use[i].seen) have_abs = 1;

        double nx = 0, ny = 0;   /* 绝对位置：-1..1 */
        double rx = 0, ry = 0;   /* 增量：像素 */
        for (int i = 0; i < nu; i++) {
            td_axis_info *ax = &use[i];
            int is_x = ax->code == ABS_X || ax->code == ABS_RX;
            int is_y = ax->code == ABS_Y || ax->code == ABS_RY;
            if (!is_x && !is_y) continue;
            double v = 0;
            int is_rel = 0;
            if (ax->mode == TD_AXIS_ABS) {
                if (!ax->seen) continue;      /* 没收到过事件的轴不动指针 */
                double center = 0, half = 0;
                int has_cap = ax->has_abs_cap ? 1 : (ax->cap_max > ax->cap_min ? 1 : 0);
                int cmin = ax->has_abs_cap ? ax->abs_min : ax->cap_min;
                int cmax = ax->has_abs_cap ? ax->abs_max : ax->cap_max;
                td_axis_center(cmin, cmax, ax->obs_min, ax->obs_max, has_cap, &center, &half);
                if (half < POINTER_MIN_HALF) half = POINTER_MIN_HALF;
                v = td_axis_norm((double)ax->value, center, half, DEADZONE_FRAC);
            } else if (ax->mode == TD_AXIS_REL) {
                /* 先取走累计位移：用不上也取走，免得它一直涨。 */
                long long d = td_input_take_delta(a->in, ax->dev, ax->code, ax->rel);
                if (have_abs) continue;       /* 同一根杆子有两路数据，只用绝对位置那路 */
                if (!d) continue;
                v = (double)d * POINTER_REL_GAIN;
                is_rel = 1;
            } else {
                continue;
            }
            if (v > 8) v = 8;
            if (v < -8) v = -8;
            if (is_x) {
                if (is_rel) rx += v; else nx += v;
            } else {
                /* 绝对位置轴按摇杆惯例（向上为正）取反；
                   增量轴按鼠标惯例（向下为正）原样用。 */
                if (is_rel) ry += v; else ny -= v;
            }
        }
        a->acc_x += nx * POINTER_SPEED + rx;
        a->acc_y += ny * POINTER_SPEED + ry;
        int dx = (int)a->acc_x, dy = (int)a->acc_y;
        if (dx || dy) {
            a->acc_x -= dx;
            a->acc_y -= dy;
            send_json(a, td_proto_msg_move(dx, dy));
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
        if (!a.ws && now >= a.next_connect_ms && a.cfg.peer_ip[0])
            connect_peer(&a, a.cfg.peer_ip, a.cfg.peer_port, a.cfg.peer_fp);
        if (a.ws) session_tick(&a, now);

        if (a.drop_token) {
            a.drop_token = 0;
            a.cfg.token[0] = a.cfg.peer_id[0] = '\0';
            save_config(&a);
            drop_ws(&a, "PAIRING EXPIRED - RE-PAIR");
            td_ui_set_state(a.ui, TD_UI_SEARCHING, "正在搜索电脑");
        }

        if (a.quit_hold && !a.quit_requested) {
            long left = QUIT_HOLD_MS - (now - a.quit_hold_ms);
            if (left <= 0) {
                a.quit_requested = 1;
            } else {
                char hint[64];
                snprintf(hint, sizeof hint, "长按退出 %d", (int)((left + 999) / 1000));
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
