#include "td_ui.h"
#include "td_font.h"

#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SCR_W 1024
#define SCR_H 600
#define HEADER_H 40
#define FOOTER_H 4

typedef struct { uint32_t bg, accent; } state_style;

/* 状态色：红=未连接/拒绝，黄=搜索/配对，绿=已连接。 */
static state_style style_of(td_ui_state st) {
    switch (st) {
    case TD_UI_CONNECTED:  return (state_style){ 0x14201Aff, 0x3CB45AFF };
    case TD_UI_SEARCHING:  return (state_style){ 0x141414FF, 0xDCA028FF };
    case TD_UI_PAIRING:    return (state_style){ 0x141414FF, 0xDCA028FF };
    case TD_UI_NEED_CODE:  return (state_style){ 0x101010FF, 0xDCA028FF };
    case TD_UI_PICK:       return (state_style){ 0x141414FF, 0xDCA028FF };
    case TD_UI_REFUSED:    return (state_style){ 0x1A1010FF, 0xC83C3CFF };
    case TD_UI_DISCONNECTED:
    default:               return (state_style){ 0x141414FF, 0xC83C3CFF };
    }
}

/* 5x7 点阵字模（行优先，每行低 5 位有效）。只含大写字母、数字和少量符号。 */
typedef struct { char ch; uint8_t rows[7]; } glyph;

static const glyph FONT[] = {
    { '0', { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E } },
    { '1', { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E } },
    { '2', { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F } },
    { '3', { 0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E } },
    { '4', { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 } },
    { '5', { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E } },
    { '6', { 0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E } },
    { '7', { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 } },
    { '8', { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E } },
    { '9', { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C } },
    { 'A', { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 } },
    { 'B', { 0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E } },
    { 'C', { 0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E } },
    { 'D', { 0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C } },
    { 'E', { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F } },
    { 'F', { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10 } },
    { 'G', { 0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F } },
    { 'H', { 0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 } },
    { 'I', { 0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E } },
    { 'J', { 0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C } },
    { 'K', { 0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11 } },
    { 'L', { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F } },
    { 'M', { 0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11 } },
    { 'N', { 0x11, 0x11, 0x19, 0x15, 0x13, 0x11, 0x11 } },
    { 'O', { 0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E } },
    { 'P', { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 } },
    { 'Q', { 0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D } },
    { 'R', { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 } },
    { 'S', { 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E } },
    { 'T', { 0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 } },
    { 'U', { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E } },
    { 'V', { 0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04 } },
    { 'W', { 0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A } },
    { 'X', { 0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11 } },
    { 'Y', { 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04 } },
    { 'Z', { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F } },
    { '-', { 0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00 } },
    { '.', { 0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C } },
    { ':', { 0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x0C, 0x00 } },
    { '/', { 0x01, 0x02, 0x02, 0x04, 0x08, 0x08, 0x10 } },
    { '_', { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F } },
    { '?', { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04 } },
};

static const uint8_t *glyph_rows(char ch) {
    if (ch >= 'a' && ch <= 'z') ch -= 'a' - 'A';
    for (size_t i = 0; i < sizeof FONT / sizeof FONT[0]; i++)
        if (FONT[i].ch == ch) return FONT[i].rows;
    if (ch == ' ') return NULL;
    static const uint8_t q[7] = { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04 };
    return q;
}

struct td_ui {
    SDL_Window *win;
    SDL_Renderer *ren;
    SDL_PixelFormat *fmt;   /* 窗口原生格式：读回像素时避免驱动做格式转换 */
    td_ui_state state;
    char detail[128];
    char code[8];
    char peer[64];
    char fp[80];
    char hint[96];
    char list[TD_UI_LIST_MAX][96];
    int nlist;
    int sel;
};

static void draw_text(td_ui *ui, int x, int y, const char *s, int scale, uint8_t r, uint8_t g, uint8_t b) {
    SDL_SetRenderDrawColor(ui->ren, r, g, b, 255);
    for (; *s; s++, x += 6 * scale) {
        const uint8_t *rows = glyph_rows(*s);
        if (!rows) continue;
        for (int row = 0; row < 7; row++)
            for (int col = 0; col < 5; col++)
                if (rows[row] & (1u << (4 - col))) {
                    SDL_Rect px = { x + col * scale, y + row * scale, scale, scale };
                    SDL_RenderFillRect(ui->ren, &px);
                }
    }
}

static int text_width(const char *s, int scale) {
    int n = (int)strlen(s);
    return n > 0 ? n * 6 * scale - scale : 0;
}

/* ---------------- UTF-8 与中文点阵 ---------------- */

static const char *utf8_next(const char *s, uint32_t *cp) {
    unsigned char c = (unsigned char)*s;
    if (c < 0x80) { *cp = c; return s + 1; }
    int n = (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
    if (!n) { *cp = c; return s + 1; }
    uint32_t v = c & (0xFF >> (n + 1));
    for (int i = 1; i < n; i++) {
        unsigned char cc = (unsigned char)s[i];
        if ((cc >> 6) != 0x2) { *cp = c; return s + 1; }
        v = (v << 6) | (cc & 0x3F);
    }
    *cp = v;
    return s + n;
}

/* 画一行混合文字：ASCII 用 5x7 点阵，中文用 24x24 点阵。返回占用宽度。 */
static int draw_text_mixed(td_ui *ui, int x, int y, const char *s,
                           int ascii_scale, int cn_scale, uint8_t r, uint8_t g, uint8_t b) {
    SDL_SetRenderDrawColor(ui->ren, r, g, b, 255);
    for (const char *p = s; p && *p;) {
        uint32_t cp = 0;
        p = utf8_next(p, &cp);
        if (cp == ' ') { x += 6 * ascii_scale; continue; }
        if (cp < 0x80) {
            const uint8_t *rows = glyph_rows((char)cp);
            for (int row = 0; row < 7; row++)
                for (int col = 0; col < 5; col++)
                    if (rows[row] & (1u << (4 - col))) {
                        SDL_Rect px = { x + col * ascii_scale, y + row * ascii_scale, ascii_scale, ascii_scale };
                        SDL_RenderFillRect(ui->ren, &px);
                    }
            x += 6 * ascii_scale;
            continue;
        }
        int gw = 0, gh = 0, gdx = 0, gdy = 0, gadv = 0;
        const uint8_t *rows = td_font_glyph(cp, &gw, &gh, &gdx, &gdy, &gadv);
        if (!rows) { x += 24 * cn_scale; continue; }
        int bytes = (gw + 7) / 8;
        for (int row = 0; row < gh; row++)
            for (int byte = 0; byte < bytes; byte++) {
                uint8_t bits = rows[row * bytes + byte];
                for (int col = 0; col < 8; col++) {
                    int px_x = byte * 8 + col;
                    if (px_x >= gw) break;
                    if (bits & (1u << (7 - col))) {
                        SDL_Rect px = { x + (gdx + px_x) * cn_scale, y + (gdy + row) * cn_scale,
                                        cn_scale, cn_scale };
                        SDL_RenderFillRect(ui->ren, &px);
                    }
                }
            }
        x += gadv * cn_scale;
    }
    return x;
}

static int mixed_width(const char *s, int ascii_scale, int cn_scale) {
    int w = 0;
    for (const char *p = s; p && *p;) {
        uint32_t cp = 0;
        p = utf8_next(p, &cp);
        if (cp < 0x80) w += 6 * ascii_scale;
        else {
            int gw = 0, gh = 0, gdx = 0, gdy = 0, gadv = 0;
            w += (td_font_glyph(cp, &gw, &gh, &gdx, &gdy, &gadv) ? gadv : 24) * cn_scale;
        }
    }
    return w;
}

static void draw_centered_mixed(td_ui *ui, int y, const char *s,
                                int ascii_scale, int cn_scale, uint8_t r, uint8_t g, uint8_t b) {
    if (!s || !s[0]) return;
    int w = mixed_width(s, ascii_scale, cn_scale);
    draw_text_mixed(ui, (SCR_W - w) / 2, y, s, ascii_scale, cn_scale, r, g, b);
}

static void draw_centered(td_ui *ui, int y, const char *s, int scale, uint8_t r, uint8_t g, uint8_t b) {
    draw_text(ui, (SCR_W - text_width(s, scale)) / 2, y, s, scale, r, g, b);
}

static void copy_upper(char *dst, size_t cap, const char *src) {
    size_t i = 0;
    if (!src) { dst[0] = '\0'; return; }
    for (; src[i] && i + 1 < cap; i++) {
        char c = src[i];
        dst[i] = (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
    }
    dst[i] = '\0';
}

static const char *state_word(td_ui_state st) {
    switch (st) {
    case TD_UI_SEARCHING:  return "正在搜索电脑";
    case TD_UI_PAIRING:    return "正在配对";
    case TD_UI_CONNECTED:  return "已连接";
    case TD_UI_REFUSED:    return "连接被拒绝";
    case TD_UI_NEED_CODE:  return "";
    case TD_UI_PICK:       return "选择电脑";
    case TD_UI_DISCONNECTED:
    default:               return "已断开";
    }
}

td_ui *td_ui_new(void) {
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "td_ui: SDL_Init: %s\n", SDL_GetError());
        return NULL;
    }
    td_ui *ui = calloc(1, sizeof *ui);
    if (!ui) { SDL_Quit(); return NULL; }
    ui->win = SDL_CreateWindow("TwinDesk", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                               SCR_W, SCR_H, SDL_WINDOW_FULLSCREEN);
    if (!ui->win) {
        fprintf(stderr, "td_ui: window: %s\n", SDL_GetError());
        free(ui); SDL_Quit(); return NULL;
    }
    ui->ren = SDL_CreateRenderer(ui->win, -1, SDL_RENDERER_ACCELERATED);
    if (!ui->ren) ui->ren = SDL_CreateRenderer(ui->win, -1, 0);
    if (!ui->ren) {
        fprintf(stderr, "td_ui: renderer: %s\n", SDL_GetError());
        SDL_DestroyWindow(ui->win);
        free(ui); SDL_Quit(); return NULL;
    }
    ui->state = TD_UI_DISCONNECTED;
    ui->fmt = SDL_AllocFormat(SDL_GetWindowPixelFormat(ui->win));
    return ui;
}

void td_ui_free(td_ui *ui) {
    if (!ui) return;
    if (ui->fmt) SDL_FreeFormat(ui->fmt);
    if (ui->ren) SDL_DestroyRenderer(ui->ren);
    if (ui->win) SDL_DestroyWindow(ui->win);
    free(ui);
    SDL_Quit();
}

void td_ui_set_state(td_ui *ui, td_ui_state st, const char *detail) {
    ui->state = st;
    copy_upper(ui->detail, sizeof ui->detail, detail);
}

void td_ui_set_code(td_ui *ui, const char *code6) {
    size_t n = code6 ? strnlen(code6, 6) : 0;
    if (n) memcpy(ui->code, code6, n);
    ui->code[n] = '\0';
}

void td_ui_set_peer(td_ui *ui, const char *name, const char *fp_hex) {
    copy_upper(ui->peer, sizeof ui->peer, name);
    copy_upper(ui->fp, sizeof ui->fp, fp_hex);
}

void td_ui_set_hint(td_ui *ui, const char *hint) {
    copy_upper(ui->hint, sizeof ui->hint, hint);
}

void td_ui_set_list(td_ui *ui, const char *const *items, int n, int sel) {
    if (n < 0) n = 0;
    if (n > TD_UI_LIST_MAX) n = TD_UI_LIST_MAX;
    ui->nlist = 0;
    for (int i = 0; i < n; i++) {
        const char *s = items[i] ? items[i] : "";
        size_t len = strlen(s);
        if (len >= sizeof ui->list[0]) len = sizeof ui->list[0] - 1;
        memcpy(ui->list[i], s, len);
        ui->list[i][len] = '\0';
        ui->nlist++;
    }
    ui->sel = sel;
}

void td_ui_render(td_ui *ui) {
    state_style st = style_of(ui->state);

    SDL_SetRenderDrawColor(ui->ren, (uint8_t)(st.bg >> 24), (uint8_t)(st.bg >> 16), (uint8_t)(st.bg >> 8), 255);
    SDL_RenderClear(ui->ren);

    /* 顶部状态条 */
    SDL_SetRenderDrawColor(ui->ren, (uint8_t)(st.accent >> 24), (uint8_t)(st.accent >> 16), (uint8_t)(st.accent >> 8), 255);
    SDL_Rect header = { 0, 0, SCR_W, HEADER_H };
    SDL_RenderFillRect(ui->ren, &header);

    /* 底部 4px 背光条 */
    SDL_SetRenderDrawColor(ui->ren, 40, 70, 110, 255);
    SDL_Rect footer = { 0, SCR_H - FOOTER_H, SCR_W, FOOTER_H };
    SDL_RenderFillRect(ui->ren, &footer);

    /* 中央：SAS 码或状态词 */
    if (ui->state == TD_UI_NEED_CODE && ui->code[0]) {
        const int scale = 14, gap = 14;
        const int cw = 5 * scale, ch = 7 * scale;
        int total = 6 * cw + 5 * gap;
        int x = (SCR_W - total) / 2, y = (SCR_H - ch) / 2 - 40;
        char one[2] = { 0, 0 };
        for (int i = 0; i < 6; i++) {
            one[0] = ui->code[i];
            draw_text(ui, x + i * (cw + gap), y, one, scale, 235, 235, 235);
        }
        if (ui->hint[0]) draw_centered_mixed(ui, y + ch + 44, ui->hint, 3, 2, 170, 170, 170);
    } else {
        const char *word = state_word(ui->state);
        draw_centered_mixed(ui, (SCR_H - 24 * 3) / 2 - 30, word, 6, 3, 235, 235, 235);
        if (ui->detail[0]) draw_centered_mixed(ui, (SCR_H - 24 * 2) / 2 + 70, ui->detail, 4, 2, 190, 190, 190);
    }

    /* 候选电脑列表（选择目标电脑） */
    if (ui->state == TD_UI_PICK) {
        int y0 = (SCR_H - 24 * 3) / 2 + 120;
        if (ui->nlist == 0) {
            draw_centered_mixed(ui, y0, "没有找到电脑", 3, 2, 180, 180, 180);
        } else {
            for (int i = 0; i < ui->nlist; i++) {
                int on = (i == ui->sel);
                draw_centered_mixed(ui, y0 + i * 34, ui->list[i], on ? 4 : 3, 2,
                                    on ? 255 : 150, on ? 230 : 150, on ? 120 : 150);
            }
        }
    }

    /* 底部信息：对端名字 + 指纹前缀 + 提示 */
    if (ui->peer[0]) {
        int y = SCR_H - 24 - 7 * 3;
        if (ui->hint[0] && ui->state != TD_UI_NEED_CODE) y -= 24 * 2 + 18;
        draw_centered(ui, y, ui->peer, 3, 200, 200, 200);
        if (ui->fp[0]) {
            char fp16[17];
            memcpy(fp16, ui->fp, 16);
            fp16[16] = '\0';
            draw_centered(ui, y + 30, fp16, 3, 120, 120, 120);
        }
        if (ui->hint[0] && ui->state != TD_UI_NEED_CODE)
            draw_centered_mixed(ui, y - 24 * 2 - 18, ui->hint, 3, 2, 150, 150, 150);
    }

    /* 常驻操作提示：用户随时知道怎么退出、怎么换电脑。 */
    if (ui->state != TD_UI_PICK && ui->state != TD_UI_NEED_CODE)
        draw_centered_mixed(ui, SCR_H - 96, "长按 START 退出  长按 SELECT 换电脑", 2, 2, 110, 110, 120);

    SDL_RenderPresent(ui->ren);
}

uint32_t td_ui_pixel(td_ui *ui, int x, int y) {
    if (!ui || !ui->ren || !ui->fmt || x < 0 || y < 0 || x >= SCR_W || y >= SCR_H) return 0;
    uint8_t px[4] = { 0 };
    SDL_Rect r = { x, y, 1, 1 };
    if (SDL_RenderReadPixels(ui->ren, &r, ui->fmt->format, px, 4) != 0) return 0;
    uint32_t v = (uint32_t)px[0] | ((uint32_t)px[1] << 8) | ((uint32_t)px[2] << 16) | ((uint32_t)px[3] << 24);
    uint8_t r8, g8, b8, a8;
    SDL_GetRGBA(v, ui->fmt, &r8, &g8, &b8, &a8);
    return ((uint32_t)r8 << 24) | ((uint32_t)g8 << 16) | ((uint32_t)b8 << 8) | a8;
}
