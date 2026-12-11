// 无头验证 td_ui：SDL dummy 驱动 + 像素回读，断言状态色条、状态词、SAS 数字确实画出。
// 用法（容器内，需 libsdl2-dev）:
//   cc -std=gnu11 -O2 -Wall -Wextra -Werror -I src -o /tmp/test_ui src/td_ui.c tools/test_ui.c $(sdl2-config --cflags --libs) && /tmp/test_ui
#include "td_ui.h"

#include <stdio.h>
#include <stdlib.h>

static int failures;

#define CHECK(cond, what) do { \
    if (cond) printf("ok: %s\n", what); \
    else { printf("FAIL: %s\n", what); failures++; } \
} while (0)

static uint32_t rgb(uint32_t v) { return v & 0xFFFFFF00u; }

static int count_lit(td_ui *ui, int x0, int y0, int x1, int y1, uint32_t bg) {
    int n = 0;
    for (int y = y0; y < y1; y += 2)
        for (int x = x0; x < x1; x += 2)
            if (rgb(td_ui_pixel(ui, x, y)) != bg) n++;
    return n;
}

int main(void) {
    setenv("SDL_VIDEODRIVER", "dummy", 1);
    td_ui *ui = td_ui_new();
    CHECK(ui != NULL, "create UI with dummy driver");
    if (!ui) return 1;

    /* 未连接：红色顶条，中央有中文状态词 */
    td_ui_set_state(ui, TD_UI_DISCONNECTED, NULL);
    td_ui_render(ui);
    CHECK(rgb(td_ui_pixel(ui, 512, 20)) == 0xC83C3C00u, "disconnected header is red");
    CHECK(rgb(td_ui_pixel(ui, 512, 598)) == 0x28466E00u, "bottom accent bar present");
    CHECK(count_lit(ui, 380, 240, 644, 300, 0x14141400u) > 100, "已断开 word drawn");

    /* 已连接：绿色顶条 */
    td_ui_set_state(ui, TD_UI_CONNECTED, NULL);
    td_ui_render(ui);
    CHECK(rgb(td_ui_pixel(ui, 512, 20)) == 0x3CB45A00u, "connected header is green");
    CHECK(count_lit(ui, 300, 240, 724, 300, 0x14201A00u) > 100, "已连接 word drawn");

    /* 需要核对配对码：大号 6 位数字，且 hint 显示 */
    td_ui_set_state(ui, TD_UI_NEED_CODE, NULL);
    td_ui_set_code(ui, "811454");
    td_ui_set_hint(ui, "compare on mac");
    td_ui_render(ui);
    int digits = count_lit(ui, 267, 211, 757, 309, 0x10101000u);
    CHECK(digits > 1500, "six SAS digits drawn large");

    td_ui_set_code(ui, "");
    td_ui_render(ui);
    CHECK(count_lit(ui, 267, 211, 757, 309, 0x10101000u) == 0, "no digits without code");

    /* 拒绝：红条 + 原因文字（中文） */
    td_ui_set_state(ui, TD_UI_REFUSED, "电脑未开启遥控开关");
    td_ui_render(ui);
    CHECK(rgb(td_ui_pixel(ui, 512, 20)) == 0xC83C3C00u, "refused header is red");
    CHECK(count_lit(ui, 200, 330, 824, 370, 0x1A101000u) > 100, "refused detail drawn");

    /* 中英混排：ASCII 与中文都要画出来 */
    td_ui_set_state(ui, TD_UI_DISCONNECTED, "请按 START 确认");
    td_ui_render(ui);
    CHECK(count_lit(ui, 200, 330, 824, 370, 0x14141400u) > 100, "mixed CN/ASCII detail drawn");

    /* 对端信息带（名字小写 -> 自动转大写） */
    td_ui_set_state(ui, TD_UI_CONNECTED, NULL);
    td_ui_set_peer(ui, "wkmac-mini", "c116ba4214019770");
    td_ui_render(ui);
    CHECK(count_lit(ui, 300, 490, 724, 590, 0x14201A00u) > 100, "peer info drawn");

    td_ui_free(ui);
    printf(failures ? "UI FAIL\n" : "UI PASS\n");
    return failures ? 1 : 0;
}
