// 容器内验证 td_input：用 FIFO 冒充 evdev 设备，写入 struct input_event。
// 只在 Linux 上编译（需要 linux/input.h）。
// 用法（仓库根目录）:
//   cc -std=gnu11 -O2 -Wall -Wextra -Werror -o /tmp/test_input src/td_input.c tools/test_input.c && /tmp/test_input
#include "td_input.h"

#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;

#define CHECK(cond, what) do { \
    if (cond) printf("ok: %s\n", what); \
    else { printf("FAIL: %s\n", what); failures++; } \
} while (0)

typedef struct { td_ev evs[32]; int n; } collector;

static void on_ev(void *ud, const td_ev *ev) {
    collector *c = ud;
    if (c->n < 32) c->evs[c->n++] = *ev;
}

static void send_ev(int fd, int type, int code, int value) {
    struct input_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = type;
    ev.code = code;
    ev.value = value;
    if (write(fd, &ev, sizeof ev) != (ssize_t)sizeof ev) {
        printf("FAIL: write event\n");
        exit(1);
    }
}

int main(void) {
    char dir[] = "/tmp/tdin-XXXXXX";
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 1; }
    char fifo[128];
    snprintf(fifo, sizeof fifo, "%s/event", dir);

    CHECK(td_input_open("/nonexistent/event0") == NULL, "open missing path returns NULL");

    CHECK(mkfifo(fifo, 0600) == 0, "create fifo");
    td_input *in = td_input_open(fifo);
    CHECK(in != NULL, "open fifo as device (nonblocking)");
    if (!in) return 1;

    collector c = {0};
    td_input_set_cb(in, on_ev, &c);

    td_input_poll(in);
    CHECK(c.n == 0, "poll with no data yields no events");

    int w = open(fifo, O_WRONLY);
    CHECK(w >= 0, "open fifo writer");
    send_ev(w, EV_ABS, ABS_X, 1234);
    send_ev(w, EV_ABS, ABS_Y, -500);
    send_ev(w, EV_KEY, BTN_SOUTH, 1);
    send_ev(w, EV_KEY, BTN_SOUTH, 0);
    send_ev(w, EV_SYN, SYN_REPORT, 0);

    td_input_poll(in);
    CHECK(c.n == 4, "four events delivered (EV_SYN ignored)");
    CHECK(c.n >= 1 && c.evs[0].kind == TD_EV_AXIS && c.evs[0].code == ABS_X && c.evs[0].value == 1234,
          "axis event ABS_X=1234");
    CHECK(c.n >= 2 && c.evs[1].kind == TD_EV_AXIS && c.evs[1].code == ABS_Y && c.evs[1].value == -500,
          "axis event ABS_Y=-500");
    CHECK(c.n >= 3 && c.evs[2].kind == TD_EV_BUTTON && c.evs[2].code == BTN_SOUTH && c.evs[2].value == 1,
          "button press BTN_SOUTH");
    CHECK(c.n >= 4 && c.evs[3].kind == TD_EV_BUTTON && c.evs[3].code == BTN_SOUTH && c.evs[3].value == 0,
          "button release BTN_SOUTH");

    CHECK(td_input_axis(in, ABS_X) == 1234, "td_input_axis(ABS_X)");
    CHECK(td_input_axis(in, ABS_Y) == -500, "td_input_axis(ABS_Y)");
    CHECK(td_input_axis(in, ABS_Z) == 0, "unknown axis reads 0");

    td_input_poll(in);
    CHECK(c.n == 4, "second poll with no new data yields nothing new");

    close(w);
    td_input_close(in);
    unlink(fifo);
    rmdir(dir);

    printf(failures ? "INPUT FAIL\n" : "INPUT PASS\n");
    return failures ? 1 : 0;
}
