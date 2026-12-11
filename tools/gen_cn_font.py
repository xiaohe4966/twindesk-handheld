#!/usr/bin/env python3
"""生成 src/td_font.c：把界面要用的中文字渲染成 1bpp 点阵，嵌进二进制。

设备上不装字体、不依赖 SDL_ttf：这里用 Mac 上的中文字体（Pillow）把每个字
渲染成位图，按墨迹裁剪后写成 C 数组，运行时按 Unicode 码点查表。

用法：python3 tools/gen_cn_font.py
"""
import os
import re
import sys

from PIL import Image, ImageDraw, ImageFont

FONT_PATH = "/System/Library/Fonts/STHeiti Medium.ttc"
FONT_INDEX = 0
CELL_H = 24         # em 框高度（像素），一个汉字宽约等于它
THRESHOLD = 96       # alpha 阈值，越小笔画越粗

SRC_DIR = os.path.join(os.path.dirname(__file__), "..", "src")
EXTRA = "电脑未开启遥控开关按"

OUT_C = os.path.join(os.path.dirname(__file__), "..", "src", "td_font.c")
OUT_H = os.path.join(os.path.dirname(__file__), "..", "src", "td_font.h")


def collect_chars():
    """界面里出现的中文字：从 src/ 的字符串字面量里自动收集，避免漏字。"""
    chars = set(EXTRA)
    for name in sorted(os.listdir(SRC_DIR)):
        if not name.endswith((".c", ".h")):
            continue
        text = open(os.path.join(SRC_DIR, name), encoding="utf-8").read()
        # 带转义的字符串要整体跳过，否则引号会配错位、漏掉后面的文案
        for lit in re.findall(r'"((?:[^"\\]|\\.)*)"', text):
            for ch in lit:
                if ord(ch) > 0x2000:
                    chars.add(ch)
    return chars


def render(ch):
    """返回 (rows, w, h, dx, dy, adv)。

    以字体的 em 框（ascent..descent）为基准排版，所有字共用一条基线，
    这样标点（，）和汉字不会上下错位。
    """
    big = 64
    font = ImageFont.truetype(FONT_PATH, big, index=FONT_INDEX)
    ascent, descent = font.getmetrics()
    em_big = ascent + descent
    adv_big = font.getlength(ch)

    pad = 2
    src = Image.new("L", (int(adv_big) + pad * 4, em_big + pad * 4), 0)
    ImageDraw.Draw(src).text((pad * 2, ascent + pad * 2), ch, font=font, fill=255, anchor="ls")

    scale = CELL_H / em_big
    cw = max(2, int(round(adv_big * scale))) + pad * 2
    chh = CELL_H + pad * 2
    img = src.resize((cw, chh), Image.LANCZOS)

    # 横向加粗一格，小字在 1024x600 上也看得清
    bold = Image.new("L", (cw + 1, chh), 0)
    sp = img.load()
    dst = bold.load()
    for cx in range(cw):
        for cy in range(chh):
            v = sp[cx, cy]
            if cx > 0 and sp[cx - 1, cy] > v:
                v = sp[cx - 1, cy]
            if v >= THRESHOLD:
                dst[cx, cy] = 255
                dst[cx + 1, cy] = 255

    bb = bold.getbbox()
    if not bb:
        return [], 0, 0, 0, 0, int(round(adv_big * scale))
    tight = bold.crop(bb)
    tw, th = tight.size
    tpx = tight.load()

    rows = []
    rowbytes = (tw + 7) // 8
    for r in range(th):
        bits = 0
        for c in range(tw):
            if tpx[c, r] >= THRESHOLD:
                bits |= 1 << (tw - 1 - c)
        for byte in range(rowbytes):
            shift = tw - 8 * byte - 8
            val = (bits >> shift) & 0xFF if shift >= 0 else (bits << (-shift)) & 0xFF
            rows.append(val)
    return rows, tw, th, bb[0] - pad, bb[1] - pad, int(round(adv_big * scale))


def main():
    chars = sorted(collect_chars())
    glyphs = []
    for ch in chars:
        rows, w, h, dx, dy, adv = render(ch)
        glyphs.append((ord(ch), ch, rows, w, h, dx, dy, adv))

    with open(OUT_C, "w", encoding="utf-8") as f:
        f.write("/* 由 tools/gen_cn_font.py 生成，勿手改。 */\n")
        f.write('#include "td_font.h"\n\n')
        f.write("#include <stddef.h>\n\n")
        f.write("/* 每字：码点、位图宽高、字格偏移、字宽、位图在 POOL 里的起点。 */\n")
        f.write("typedef struct {\n"
                "    uint32_t cp;\n"
                "    int16_t w, h, dx, dy, adv;\n"
                "    int32_t off;\n"
                "} cn_glyph;\n\n")
        f.write("static const uint8_t POOL[] = {\n")
        pool = []
        offsets = []
        for cp, ch, rows, w, h, dx, dy, adv in glyphs:
            offsets.append(len(pool))
            pool.extend(rows)
        for i in range(0, len(pool), 16):
            f.write("    " + ", ".join("0x%02X" % b for b in pool[i:i + 16]) + ",\n")
        f.write("};\n\n")
        f.write("static const cn_glyph GLYPHS[] = {\n")
        for (cp, ch, rows, w, h, dx, dy, adv), off in zip(glyphs, offsets):
            f.write("    { 0x%04X, %d, %d, %d, %d, %d, %d },  /* %s */\n"
                    % (cp, w, h, dx, dy, adv, off, ch))
        f.write("};\n\n")
        f.write("const uint8_t *td_font_glyph(uint32_t cp, int *w, int *h, int *dx, int *dy, int *adv) {\n")
        f.write("    for (size_t i = 0; i < sizeof GLYPHS / sizeof GLYPHS[0]; i++)\n")
        f.write("        if (GLYPHS[i].cp == cp) {\n")
        f.write("            if (w) *w = GLYPHS[i].w;\n")
        f.write("            if (h) *h = GLYPHS[i].h;\n")
        f.write("            if (dx) *dx = GLYPHS[i].dx;\n")
        f.write("            if (dy) *dy = GLYPHS[i].dy;\n")
        f.write("            if (adv) *adv = GLYPHS[i].adv;\n")
        f.write("            return POOL + GLYPHS[i].off;\n")
        f.write("        }\n")
        f.write("    return NULL;\n")
        f.write("}\n")

    with open(OUT_H, "w", encoding="utf-8") as f:
        f.write("/* 由 tools/gen_cn_font.py 生成，勿手改。 */\n")
        f.write("#ifndef TD_FONT_H\n#define TD_FONT_H\n\n")
        f.write("#include <stdint.h>\n\n")
        f.write("/* 取该码点的 1bpp 位图（行优先，每行向上对齐到字节）；没有则 NULL。 */\n")
        f.write("const uint8_t *td_font_glyph(uint32_t cp, int *w, int *h, int *dx, int *dy, int *adv);\n\n")
        f.write("#endif\n")

    print("wrote %d glyphs -> %s" % (len(glyphs), os.path.normpath(OUT_C)))


if __name__ == "__main__":
    sys.exit(main())
