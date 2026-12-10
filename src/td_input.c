#include "td_input.h"

#include <fcntl.h>
#include <linux/input.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define MAX_AXES 16

struct td_input {
    int fd;
    td_input_cb cb;
    void *ud;
    int axes[MAX_AXES];   /* 按 code 登记的轴初值 */
    int axis_code[MAX_AXES];
    int naxes;
};

td_input *td_input_open(const char *path) {
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) return NULL;
    td_input *in = calloc(1, sizeof *in);
    if (!in) { close(fd); return NULL; }
    in->fd = fd;
    return in;
}

void td_input_close(td_input *in) {
    if (!in) return;
    if (in->fd >= 0) close(in->fd);
    free(in);
}

void td_input_set_cb(td_input *in, td_input_cb cb, void *ud) {
    in->cb = cb;
    in->ud = ud;
}

static int find_axis(td_input *in, int code) {
    for (int i = 0; i < in->naxes; i++) if (in->axis_code[i] == code) return i;
    if (in->naxes < MAX_AXES) { in->axis_code[in->naxes] = code; return in->naxes++; }
    return -1;
}

int td_input_axis(td_input *in, int code) {
    if (!in) return 0;
    int i = find_axis(in, code);
    return i < 0 ? 0 : in->axes[i];
}

void td_input_poll(td_input *in) {
    struct input_event ev;
    while (read(in->fd, &ev, sizeof ev) == (ssize_t)sizeof ev) {
        if (ev.type == EV_ABS) {
            int i = find_axis(in, ev.code);
            if (i >= 0) in->axes[i] = ev.value;
            td_ev e = { TD_EV_AXIS, ev.code, ev.value };
            if (in->cb) in->cb(in->ud, &e);
        } else if (ev.type == EV_KEY) {
            td_ev e = { TD_EV_BUTTON, ev.code, ev.value };
            if (in->cb) in->cb(in->ud, &e);
        }
    }
}
