#ifndef TD_INPUT_H
#define TD_INPUT_H

#include <stdint.h>

typedef enum { TD_EV_AXIS, TD_EV_BUTTON } td_ev_kind;

typedef struct {
    td_ev_kind kind;
    int code;    /* ABS_* 或 BTN_* */
    int value;   /* 轴：-32768..32767；按键：0 松开 / 1 按下 / 2 重复 */
} td_ev;

/* 回调：轴变化与按键按下/抬起 */
typedef void (*td_input_cb)(void *ud, const td_ev *ev);

typedef struct td_input td_input;

/* 打开一个 evdev 设备（非阻塞）。失败返回 NULL。 */
td_input *td_input_open(const char *path);
/* 打开目录下所有 eventN 设备（非阻塞），用于手柄不一定是 event0 的设备。 */
td_input *td_input_open_dir(const char *dir);
void td_input_close(td_input *in);
void td_input_set_cb(td_input *in, td_input_cb cb, void *ud);
/* 读所有待处理事件，依次回调。非阻塞。 */
void td_input_poll(td_input *in);
/* 当前轴值（按 code 索引），未初始化为 0。 */
int td_input_axis(td_input *in, int code);

#endif
