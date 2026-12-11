// 渲染一张界面预览图（无头），用来肉眼检查中文字形。
// 用法（容器内）：cc -I src -o /tmp/preview tools/preview_ui.c src/td_ui.c src/td_font.c -lSDL2 -lm && /tmp/preview /tmp/out.ppm
#include "td_ui.h"

#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>

static void dump(td_ui *ui, const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n1024 600\n255\n");
    for (int y = 0; y < 600; y++) {
        for (int x = 0; x < 1024; x++) {
            uint32_t v = td_ui_pixel(ui, x, y);
            uint8_t r = (v >> 24) & 0xFF, g = (v >> 16) & 0xFF, b = (v >> 8) & 0xFF;
            fputc(r, f); fputc(g, f); fputc(b, f);
        }
    }
    fclose(f);
}

int main(int argc, char **argv) {
    setenv("SDL_VIDEODRIVER", "dummy", 1);
    const char *out = argc > 1 ? argv[1] : "/tmp/out.ppm";
    td_ui *ui = td_ui_new();
    if (!ui) return 1;

    td_ui_set_state(ui, TD_UI_NEED_CODE, NULL);
    td_ui_set_code(ui, "811454");
    td_ui_set_hint(ui, "请核对数字，按 START 确认");
    td_ui_set_peer(ui, "wkmac-mini", "c116ba42140197704cbb563d3282ff218");
    td_ui_render(ui);
    dump(ui, out);

    td_ui_set_state(ui, TD_UI_CONNECTED, "电脑需开启辅助功能权限");
    td_ui_render(ui);
    char path2[512];
    snprintf(path2, sizeof path2, "%s.connected.ppm", out);
    dump(ui, path2);

    td_ui_set_state(ui, TD_UI_REFUSED, "电脑未开启遥控开关");
    td_ui_render(ui);
    char path3[512];
    snprintf(path3, sizeof path3, "%s.refused.ppm", out);
    dump(ui, path3);

    td_ui_free(ui);
    printf("%s\n", out);
    return 0;
}
