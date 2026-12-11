#ifndef TD_UI_H
#define TD_UI_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    TD_UI_DISCONNECTED,
    TD_UI_SEARCHING,
    TD_UI_PAIRING,
    TD_UI_NEED_CODE,
    TD_UI_CONNECTED,
    TD_UI_REFUSED,
    TD_UI_PICK          /* 选择目标电脑 */
} td_ui_state;

#define TD_UI_LIST_MAX 6

typedef struct td_ui td_ui;

td_ui *td_ui_new(void);          /* 创建窗口（kmsdrm 全屏 1024x600） */
void td_ui_free(td_ui *ui);
void td_ui_set_state(td_ui *ui, td_ui_state st, const char *detail);
void td_ui_set_code(td_ui *ui, const char *code6);
void td_ui_set_peer(td_ui *ui, const char *name, const char *fp_hex);
void td_ui_set_hint(td_ui *ui, const char *hint);   /* 最近一次按键映射提示 */
/* 候选列表（选择目标电脑用）：items 里的字符串会被复制一份。 */
void td_ui_set_list(td_ui *ui, const char *const *items, int n, int sel);
void td_ui_render(td_ui *ui);

/* 诊断/测试用：读当前帧某点的 RGBA（0xRRGGBBAA）。越界返回 0。 */
uint32_t td_ui_pixel(td_ui *ui, int x, int y);

#endif
