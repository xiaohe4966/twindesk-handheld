#include "td_input.h"

#include "td_axis.h"
#include "td_log.h"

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
#define MAX_AXIS_CODE 64

struct td_axis {
    int code;
    int rel;          /* 1 = EV_REL 增量轴 */
    int cap_min, cap_max;
    int value;
    int rest;      /* 程序启动时的值：摇杆中心 */
    int obs_min, obs_max;
    int seen;
    long events;
    int has_abs_cap; /* 同一 code 是否声明过 EV_ABS 量程 */
    int abs_min, abs_max;
    long long delta;
};

struct td_dev {
    int fd;
    char name[96];
    struct td_axis axes[MAX_AXES];
    int naxes;
    /* 设备为每个 code 声明的 EV_ABS 量程：ABS_X 与 REL_X 同码 0x00，
       只有把两份量程放在一起，才能认出"绝对位置走了 EV_REL 通道"。 */
    int abs_min[MAX_AXIS_CODE];
    int abs_max[MAX_AXIS_CODE];
    unsigned char has_abs[MAX_AXIS_CODE];
};

struct td_input {
    struct td_dev devs[MAX_DEVS];
    int ndevs;
    td_input_cb cb;
    void *ud;
};

static void add_dev(td_input *in, int fd, const char *name) {
    if (in->ndevs >= MAX_DEVS) { close(fd); return; }
    struct td_dev *d = &in->devs[in->ndevs++];
    d->fd = fd;
    snprintf(d->name, sizeof d->name, "%s", name && *name ? name : "?");
}

/* 读出设备声明的轴能力：ABS 轴带量程，REL 轴只有增量。 */
static void probe_axes(struct td_dev *d) {
    unsigned char bits[32];
    if (ioctl(d->fd, EVIOCGBIT(EV_ABS, sizeof bits), bits) >= 0) {
        for (int c = 0; c < 8 * (int)sizeof bits && c < MAX_AXES * 8; c++) {
            if (!(bits[c / 8] & (1 << (c % 8)))) continue;
            struct input_absinfo ai;
            if (ioctl(d->fd, EVIOCGABS(c), &ai) < 0) continue;
            if (d->naxes >= MAX_AXES) break;
            struct td_axis *ax = &d->axes[d->naxes++];
            memset(ax, 0, sizeof *ax);
            ax->code = c;
            ax->rel = 0;
            ax->cap_min = ai.minimum;
            ax->cap_max = ai.maximum;
            ax->value = ai.value;
            ax->rest = ai.value;
            ax->obs_min = ai.value;
            ax->obs_max = ai.value;
            ax->has_abs_cap = 1;
            ax->abs_min = ai.minimum;
            ax->abs_max = ai.maximum;
            if (c < MAX_AXIS_CODE) {
                d->has_abs[c] = 1;
                d->abs_min[c] = ai.minimum;
                d->abs_max[c] = ai.maximum;
            }
            td_log_printf("[axis-dev] %s ABS 0x%02x 声明量程 %d..%d 当前 %d",
                          d->name, c, ax->cap_min, ax->cap_max, ax->value);
        }
    }
    if (ioctl(d->fd, EVIOCGBIT(EV_REL, sizeof bits), bits) >= 0) {
        for (int c = 0; c < 8 * (int)sizeof bits && c < MAX_AXES * 8; c++) {
            if (!(bits[c / 8] & (1 << (c % 8)))) continue;
            if (d->naxes >= MAX_AXES) break;
            struct td_axis *ax = &d->axes[d->naxes++];
            memset(ax, 0, sizeof *ax);
            ax->code = c;
            ax->rel = 1;
            ax->cap_min = -32768;
            ax->cap_max = 32767;
            td_log_printf("[axis-dev] %s REL 0x%02x 增量轴", d->name, c);
        }
    }
}

td_input *td_input_open(const char *path) {
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) return NULL;
    td_input *in = calloc(1, sizeof *in);
    if (!in) { close(fd); return NULL; }
    char name[96] = { 0 };
    if (ioctl(fd, EVIOCGNAME(sizeof name - 1), name) < 0) name[0] = '\0';
    add_dev(in, fd, name);
    probe_axes(&in->devs[0]);
    return in;
}

/* 打开目录下所有 eventN 设备（非阻塞）。掌机上手柄/摇杆不一定是 event0，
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
        char name[96] = { 0 };
        if (ioctl(fd, EVIOCGNAME(sizeof name - 1), name) < 0) name[0] = '\0';
        td_log_printf("[input] 打开 %s 名称=%s", path, name[0] ? name : "?");
        add_dev(in, fd, name);
        probe_axes(&in->devs[in->ndevs - 1]);
    }
    closedir(d);
    if (in->ndevs == 0) { free(in); return NULL; }
    return in;
}

void td_input_close(td_input *in) {
    if (!in) return;
    for (int i = 0; i < in->ndevs; i++) close(in->devs[i].fd);
    free(in);
}

void td_input_set_cb(td_input *in, td_input_cb cb, void *ud) {
    if (!in) return;
    in->cb = cb;
    in->ud = ud;
}

/* ABS_X 和 REL_X 的码值都是 0x00，必须连命名空间一起区分。 */
static struct td_axis *find_axis(struct td_dev *d, int code, int rel) {
    for (int i = 0; i < d->naxes; i++)
        if (d->axes[i].code == code && d->axes[i].rel == rel) return &d->axes[i];
    if (d->naxes >= MAX_AXES) return NULL;
    struct td_axis *ax = &d->axes[d->naxes++];
    memset(ax, 0, sizeof *ax);
    ax->code = code;
    ax->rel = rel;
    if (rel) {
        ax->cap_min = -32768;
        ax->cap_max = 32767;
        /* 同一 code 若声明过 EV_ABS 量程，记住它：后面靠这个认出
           "绝对位置却走了 EV_REL 通道" 的轴。 */
        if (code < MAX_AXIS_CODE && d->has_abs[code]) {
            ax->has_abs_cap = 1;
            ax->abs_min = d->abs_min[code];
            ax->abs_max = d->abs_max[code];
        }
    }
    return ax;
}

int td_input_axes(td_input *in, td_axis_info *out, int max) {
    if (!in || !out || max <= 0) return 0;
    int n = 0;
    for (int i = 0; i < in->ndevs; i++) {
        struct td_dev *d = &in->devs[i];
        for (int j = 0; j < d->naxes; j++) {
            struct td_axis *ax = &d->axes[j];
            if (n >= max) return n;
            td_axis_info *oi = &out[n++];
            oi->dev = i;
            oi->code = ax->code;
            oi->rel = ax->rel;
            oi->cap_min = ax->cap_min;
            oi->cap_max = ax->cap_max;
            oi->obs_min = ax->obs_min;
            oi->obs_max = ax->obs_max;
            oi->value = ax->value;
            oi->rest = ax->rest;
            oi->seen = ax->seen;
            oi->events = ax->events;
            oi->has_abs_cap = ax->has_abs_cap;
            oi->abs_min = ax->abs_min;
            oi->abs_max = ax->abs_max;
            oi->mode = td_axis_mode_of(ax->rel, ax->cap_min, ax->cap_max,
                                       ax->obs_min, ax->obs_max,
                                       ax->has_abs_cap, ax->abs_min, ax->abs_max);
            oi->delta = ax->delta;
        }
    }
    return n;
}

long long td_input_take_delta(td_input *in, int dev, int code, int rel) {
    if (!in || dev < 0 || dev >= in->ndevs) return 0;
    struct td_dev *d = &in->devs[dev];
    for (int i = 0; i < d->naxes; i++) {
        if (d->axes[i].code != code || d->axes[i].rel != rel) continue;
        long long v = d->axes[i].delta;
        d->axes[i].delta = 0;
        return v;
    }
    return 0;
}

const char *td_input_dev_name(td_input *in, int dev) {
    if (!in || dev < 0 || dev >= in->ndevs) return "?";
    return in->devs[dev].name;
}

void td_input_poll(td_input *in) {
    if (!in) return;
    struct input_event ev;
    for (int d = 0; d < in->ndevs; d++) {
        struct td_dev *dev = &in->devs[d];
        while (read(dev->fd, &ev, sizeof ev) == (ssize_t)sizeof ev) {
            if (ev.type == EV_ABS || ev.type == EV_REL) {
                int rel = ev.type == EV_REL;
                struct td_axis *ax = find_axis(dev, ev.code, rel);
                if (ax) {
                    if (!ax->seen) {
                        if (rel) {
                            ax->obs_min = ax->obs_max = ev.value;
                            /* EV_REL 没有"打开时的当前值"，只能用第一个事件当中心。 */
                            ax->rest = ev.value;
                        } else {
                            /* EV_ABS 的观测范围从打开设备时读到的值开始。 */
                            if (ev.value < ax->obs_min) ax->obs_min = ev.value;
                            if (ev.value > ax->obs_max) ax->obs_max = ev.value;
                        }
                    } else {
                        if (ev.value < ax->obs_min) ax->obs_min = ev.value;
                        if (ev.value > ax->obs_max) ax->obs_max = ev.value;
                    }
                    ax->value = ev.value;
                    ax->seen = 1;
                    ax->events++;
                    if (rel) ax->delta += ev.value;
                    else if (td_axis_mode_of(ax->rel, ax->cap_min, ax->cap_max,
                                              ax->obs_min, ax->obs_max,
                                              ax->has_abs_cap, ax->abs_min, ax->abs_max)
                             == TD_AXIS_REL)
                        ax->delta += ev.value;
                }
                td_ev e = { TD_EV_AXIS, d, ev.code, ev.value, rel };
                if (in->cb) in->cb(in->ud, &e);
            } else if (ev.type == EV_KEY) {
                td_ev e = { TD_EV_BUTTON, d, ev.code, ev.value, 0 };
                if (in->cb) in->cb(in->ud, &e);
            }
        }
    }
}
