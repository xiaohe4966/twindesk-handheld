#ifndef TD_INPUT_H
#define TD_INPUT_H

#include <stdint.h>

#include "td_axis.h"

typedef enum { TD_EV_AXIS, TD_EV_BUTTON } td_ev_kind;

typedef struct {
    td_ev_kind kind;
    int dev;     /* 设备序号（对应 td_input_dev_name） */
    int code;    /* 轴：ABS 或 REL 码；按键：BTN 码 */
    int value;   /* 轴：设备原始值；按键：0 松开 / 1 按下 / 2 重复 */
    int rel;     /* 1 = EV_REL 增量轴，0 = EV_ABS 绝对位置轴 */
} td_ev;

/* 回调：轴变化与按键按下/抬起 */
typedef void (*td_input_cb)(void *ud, const td_ev *ev);

typedef struct td_input td_input;

/* 轴的工作方式（td_axis_mode）见 td_axis.h。 */

typedef struct {
    int dev;
    int code;
    int rel;              /* 1 = EV_REL 增量轴 */
    int cap_min, cap_max;  /* 该命名空间下设备声明的量程 */
    int obs_min, obs_max;  /* 实际观测到的值范围 */
    int value;             /* 当前值 */
    int rest;              /* 程序启动时的值，当作摇杆中心 */
    int seen;              /* 是否收到过该轴事件 */
    long events;           /* 收到过多少个事件（同一 code 多路数据时用来择优） */
    int has_abs_cap;       /* 设备是否为同一 code 声明过 EV_ABS 量程 */
    int abs_min, abs_max;  /* 那份 EV_ABS 量程 */
    td_axis_mode mode;
    long long delta;       /* REL 模式累计的位移量（未取走） */
} td_axis_info;

/* 打开一个 evdev 设备（非阻塞）。失败返回 NULL。 */
td_input *td_input_open(const char *path);
/* 打开目录下所有 eventN 设备（非阻塞），用于手柄不一定是 event0 的设备。 */
td_input *td_input_open_dir(const char *dir);
void td_input_close(td_input *in);
void td_input_set_cb(td_input *in, td_input_cb cb, void *ud);
/* 读所有待处理事件，依次回调。非阻塞。 */
void td_input_poll(td_input *in);

/* 列出全部设备的全部轴。返回条数，out 最多容纳 max 条。 */
int td_input_axes(td_input *in, td_axis_info *out, int max);
/* 取走某个轴累计的相对位移量，并清零。rel 区分 EV_REL / EV_ABS 命名空间。 */
long long td_input_take_delta(td_input *in, int dev, int code, int rel);
/* 设备名（用于日志）。 */
const char *td_input_dev_name(td_input *in, int dev);

#endif
