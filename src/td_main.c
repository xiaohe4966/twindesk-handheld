// 掌机端主程序：evdev -> remote.* 遥控，配对/登录状态机，断线退避重连。
// 环境变量（联调/上机校准用）：
//   TDH_CONFIG     配置文件路径，默认 /ports/tdh/config.json
//   TDH_INPUT      evdev 设备，默认 /dev/input/event0
//   TDH_BACKLIGHT  背光 brightness 路径，默认 /sys/class/backlight/backlight/brightness
//   TDH_DEBUG=1    打印收到的 evdev 事件（实机键码校准）
//   TDH_TICKS=N    跑 N 个 16ms 帧后退出（无头冒烟测试）
#include "td_crypto.h"
#include "td_input.h"
#include "td_json.h"
#include "td_keys.h"
#include "td_proto.h"
#include "td_ui.h"
#include "td_ws.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_CONFIG    "/ports/tdh/config.json"
#define DEFAULT_INPUT     "/dev/input/event0"
#define DEFAULT_BACKLIGHT "/sys/class/backlight/backlight/brightness"

#define TICK_MS        16
#define PING_MS        1000
#define PROBE_MS       2000
#define BACKOFF_MIN_MS 1000
#define BACKOFF_MAX_MS 10000
#define DEADZONE       8000
#define POINTER_SPEED  30.0
#define DPAD_STEP      12
#define BRIGHT_MIN_STEP 4
#define BRIGHT_MAX_STEP 30
#define BRIGHT_ACCEL_MS 350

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

    double acc_x, acc_y;
    long next_ping_ms, next_probe_ms, next_connect_ms;
    long backoff_ms;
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

static void copy_str(char *dst, size_t cap, const char *src) {
    if (!src) src = "";
    snprintf(dst, cap, "%s", src);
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
    a->nheld = 0;
    if (why && why[0]) td_ui_set_state(a->ui, TD_UI_DISCONNECTED, why);
    schedule_reconnect(a);
}

static void send_json(app *a, char *json) {
    if (!json) return;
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

static void on_proto(void *ud, const char *type, const char *text) {
    app *a = ud;
    if (strcmp(type, "code") == 0) {
        td_ui_set_state(a->ui, TD_UI_NEED_CODE, "");
        td_ui_set_code(a->ui, text);
        td_ui_set_hint(a->ui, "PRESS START TO CONFIRM");
    } else if (strcmp(type, "paired") == 0) {
        copy_str(a->cfg.token, sizeof a->cfg.token, td_proto_token(a->proto));
        copy_str(a->cfg.peer_id, sizeof a->cfg.peer_id, td_proto_peer_id(a->proto));
        copy_str(a->cfg.peer_name, sizeof a->cfg.peer_name, td_proto_peer_name(a->proto));
        save_config(a);
        a->persisted = 1;
        a->disco_on = 0;
        td_proto_discover_stop(a->proto);
        td_ui_set_state(a->ui, TD_UI_PAIRING, "PAIRED, LOGGING IN");
    } else if (strcmp(type, "welcome") == 0) {
        a->ready = 1;
        a->backoff_ms = 0;
        td_ui_set_state(a->ui, TD_UI_CONNECTED, NULL);
        save_config(a);   /* peer_ip/port/fp 都在连上时更新过 */
    } else if (strcmp(type, "remote_state") == 0) {
        td_json *j = td_json_parse(text, strlen(text));
        int allowed = j ? td_json_get_bool(j, "allowed", 0) : 0;
        int text_ok = j ? td_json_get_bool(j, "text", 1) : 1;
        const char *why = j ? td_json_get_str(j, "why", "") : "";
        copy_str(a->remote_why, sizeof a->remote_why, why);
        td_json_free(j);
        a->remote_allowed = allowed;
        if (!allowed) {
            td_ui_set_state(a->ui, TD_UI_REFUSED, a->remote_why);
        } else {
            td_ui_set_state(a->ui, TD_UI_CONNECTED, NULL);
            td_ui_set_hint(a->ui, text_ok ? "" : "MAC MAY NEED ACCESSIBILITY PERMISSION");
        }
    } else if (strcmp(type, "error") == 0) {
        td_ui_set_state(a->ui, TD_UI_REFUSED, text);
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

static void key_action(app *a, const td_key_binding *b, int down) {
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
        if (!a->confirm_sent && td_proto_state(a->proto) == TD_ST_NEED_CODE) {
            a->confirm_sent = 1;
            send_json(a, td_proto_msg_pair_confirm());
            td_ui_set_state(a->ui, TD_UI_PAIRING, "WAITING FOR MAC");
        }
        break;
    case TD_ACT_RECONNECT:
        if (!down) return;
        td_ui_set_state(a->ui, TD_UI_SEARCHING, "RECONNECTING");
        if (a->ws) { td_ws_close(a->ws); a->ws = NULL; }
        a->ready = 0;
        a->remote_allowed = 0;
        a->backoff_ms = 0;
        a->next_connect_ms = 0;
        break;
    case TD_ACT_NONE:
    case TD_ACT_QUIT:
    default:
        break;
    }
}

static void on_input(void *ud, const td_ev *ev) {
    app *a = ud;
    if (getenv("TDH_DEBUG"))
        fprintf(stderr, "[ev] kind=%d code=0x%x value=%d\n", ev->kind, ev->code, ev->value);
    if (ev->kind != TD_EV_BUTTON) return;
    const td_key_binding *b = td_keys_lookup(ev->code);
    if (!b) return;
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
            /* Mac 重装/换证书：旧配对信息全部作废，重新配对。 */
            a->cfg.peer_fp[0] = a->cfg.token[0] = a->cfg.peer_ip[0] = '\0';
            save_config(a);
            td_ui_set_state(a->ui, TD_UI_REFUSED, "CERT CHANGED - RE-PAIR");
            start_discovery(a);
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
    a->nheld = 0;

    const char *wfp = td_ws_peer_fp(ws);
    if (wfp && wfp[0]) copy_str(a->cfg.peer_fp, sizeof a->cfg.peer_fp, wfp);
    copy_str(a->cfg.peer_ip, sizeof a->cfg.peer_ip, ip);
    a->cfg.peer_port = port;

    if (a->cfg.token[0]) {
        td_proto_restore(a->proto, a->cfg.peer_ip, a->cfg.peer_port, a->cfg.peer_fp,
                         a->cfg.token, a->cfg.peer_id, a->cfg.peer_name);
        send_json(a, td_proto_msg_hello(a->cfg.device_id, a->cfg.device_name, a->cfg.token));
        a->hello_sent = 1;
        td_ui_set_state(a->ui, TD_UI_PAIRING, "LOGGING IN");
    } else {
        td_proto_begin_pair(a->proto, a->cfg.peer_fp);
        char commit[65];
        td_proto_make_commit(a->proto, commit);
        send_json(a, td_proto_msg_pair_start(a->cfg.device_id, a->cfg.device_name, commit));
        td_ui_set_state(a->ui, TD_UI_PAIRING, "PAIRING");
    }
}

static void discovery_tick(app *a, long now) {
    if (a->ws || a->cfg.token[0]) return;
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
        td_ui_set_state(a->ui, TD_UI_PAIRING, "FOUND");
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
        td_proto_handle(a->proto, buf, sas, sizeof sas);
        if (sas[0]) {
            td_ui_set_state(a->ui, TD_UI_NEED_CODE, NULL);
            td_ui_set_code(a->ui, sas);
            td_ui_set_hint(a->ui, "PRESS START TO CONFIRM");
        }
    }
    if (n < 0) { drop_ws(a, "CONNECTION LOST"); return; }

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
        send_json(a, td_proto_msg_hello_remote());
    }
    if (a->ready && !a->drop_token && now >= a->next_ping_ms) {
        a->next_ping_ms = now + PING_MS;
        send_json(a, td_proto_msg_ping((int)(now & 0x7fffffff)));
        td_proto_note_ping_sent(a->proto);
    }

    if (a->ready && a->remote_allowed) {
        double nx = 0, ny = 0;
        int vx = td_input_axis(a->in, ABS_X);
        int vy = td_input_axis(a->in, ABS_Y);
        if (vx > DEADZONE) nx = (vx - DEADZONE) / (32768.0 - DEADZONE);
        else if (vx < -DEADZONE) nx = (vx + DEADZONE) / (32768.0 - DEADZONE);
        if (vy > DEADZONE) ny = -(vy - DEADZONE) / (32768.0 - DEADZONE);
        else if (vy < -DEADZONE) ny = -(vy + DEADZONE) / (32768.0 - DEADZONE);
        a->acc_x += nx * POINTER_SPEED;
        a->acc_y += ny * POINTER_SPEED;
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

    const char *cfg = getenv("TDH_CONFIG");
    copy_str(a.cfg_path, sizeof a.cfg_path, cfg ? cfg : DEFAULT_CONFIG);
    const char *inp = getenv("TDH_INPUT");
    copy_str(a.input_path, sizeof a.input_path, inp ? inp : DEFAULT_INPUT);
    const char *bl = getenv("TDH_BACKLIGHT");
    copy_str(a.bl_path, sizeof a.bl_path, bl ? bl : DEFAULT_BACKLIGHT);

    load_config(&a);

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    a.ui = td_ui_new();
    if (!a.ui) {
        fprintf(stderr, "tdh: cannot create UI window\n");
        return 1;
    }
    td_ui_set_state(a.ui, TD_UI_SEARCHING, "SEARCHING FOR MAC");

    new_proto(&a);
    a.in = td_input_open(a.input_path);
    if (a.in) td_input_set_cb(a.in, on_input, &a);
    else fprintf(stderr, "tdh: input %s unavailable, continuing without it\n", a.input_path);

    if (a.cfg.token[0] && a.cfg.peer_ip[0]) {
        td_ui_set_state(a.ui, TD_UI_PAIRING, "LOGGING IN");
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

        if (a.in) td_input_poll(a.in);
        discovery_tick(&a, now);
        if (!a.ws && now >= a.next_connect_ms && a.cfg.token[0] && a.cfg.peer_ip[0])
            connect_peer(&a, a.cfg.peer_ip, a.cfg.peer_port, a.cfg.peer_fp);
        if (a.ws) session_tick(&a, now);

        if (a.drop_token) {
            a.drop_token = 0;
            a.cfg.token[0] = a.cfg.peer_id[0] = '\0';
            save_config(&a);
            drop_ws(&a, "PAIRING EXPIRED - RE-PAIR");
            td_ui_set_state(a.ui, TD_UI_SEARCHING, "SEARCHING FOR MAC");
        }

        td_ui_render(a.ui);

        tick++;
        if (max_ticks && tick >= max_ticks) break;
        struct timespec nap = { 0, TICK_MS * 1000000L };
        nanosleep(&nap, NULL);
    }

    if (a.ws) td_ws_close(a.ws);
    if (a.in) td_input_close(a.in);
    if (a.proto) {
        td_proto_discover_stop(a.proto);
        td_proto_free(a.proto);
    }
    td_ui_free(a.ui);
    return 0;
}
