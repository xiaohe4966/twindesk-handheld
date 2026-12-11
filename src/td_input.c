#include "td_input.h"

#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define MAX_AXES 16
#define MAX_DEVS 16

struct td_input {
    int fds[MAX_DEVS];
    int ndevs;
    td_input_cb cb;
    void *ud;
    int axes[MAX_AXES];   /* 按 code 登记的轴初值 */
    int axis_code[MAX_AXES];
    int naxes;
};

static void add_dev(td_input *in, int fd) {
    if (in->ndevs < MAX_DEVS) in->fds[in->ndevs++] = fd;
    else close(fd);
}

td_input *td_input_open(const char *path) {
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) return NULL;
    td_input *in = calloc(1, sizeof *in);
    if (!in) { close(fd); return NULL; }
    add_dev(in, fd);
    return in;
}

/* 打开目录下所有 eventN 设备。掌机上手柄/摇杆不一定是 event0，
   事件全收，靠 code 区分即可。 */
td_input *td_input_open_dir(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return NULL;
    td_input *in = calloc(1, sizeof *in);
    if (!in) { closedir(d); return NULL; }
    struct dirent *de;
    while (in->ndevs < MAX_DEVS && (de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "event", 5) != 0) continue;
        char path[512];
        snprintf(path, sizeof path, "%s/%s", dir, de->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
        char name[128] = { 0 };
        if (ioctl(fd, EVIOCGNAME(sizeof name - 1), name) < 0) name[0] = '\0';
        fprintf(stderr, "[input] open %s name=%s\n", path, name[0] ? name : "?");
        add_dev(in, fd);
    }
    closedir(d);
    if (in->ndevs == 0) { free(in); return NULL; }
    return in;
}

void td_input_close(td_input *in) {
    if (!in) return;
    for (int i = 0; i < in->ndevs; i++) close(in->fds[i]);
    free(in);
}

void td_input_set_cb(td_input *in, td_input_cb cb, void *ud) {
    if (!in) return;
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
    if (!in) return;
    struct input_event ev;
    for (int d = 0; d < in->ndevs; d++) {
        while (read(in->fds[d], &ev, sizeof ev) == (ssize_t)sizeof ev) {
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
}
