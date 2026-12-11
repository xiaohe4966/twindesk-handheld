/* 由 tools/gen_cn_font.py 生成，勿手改。 */
#ifndef TD_FONT_H
#define TD_FONT_H

#include <stdint.h>

/* 取该码点的 1bpp 位图（行优先，每行向上对齐到字节）；没有则 NULL。 */
const uint8_t *td_font_glyph(uint32_t cp, int *w, int *h, int *dx, int *dy, int *adv);

#endif
