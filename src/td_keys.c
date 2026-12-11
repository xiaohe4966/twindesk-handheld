#include "td_keys.h"

#include <stddef.h>

/* evdev 键值用数字字面量，保证本文件在非 Linux 主机上也能编译、参与单元测试。
 * 映射见计划 Task 7；实机键码在 Task 8 上机校准。 */
static const td_key_binding KEYS[] = {
    { 0x130, TD_ACT_MOUSE_LEFT,  NULL },            /* BTN_SOUTH / A */
    { 0x131, TD_ACT_KEY,         "Escape" },        /* BTN_EAST / B */
    { 0x133, TD_ACT_KEY,         "KeyF" },          /* BTN_NORTH / X */
    { 0x134, TD_ACT_KEY,         "KeyT" },          /* BTN_WEST / Y */
    { 0x136, TD_ACT_BRIGHT_UP,   NULL },            /* BTN_TL / L1 */
    { 0x137, TD_ACT_BRIGHT_DOWN, NULL },            /* BTN_TR / R1 */
    { 0x138, TD_ACT_KEY,         "ShiftLeft" },     /* BTN_TL2 / L2 */
    { 0x139, TD_ACT_KEY,         "ControlLeft" },   /* BTN_TR2 / R2 */
    { 0x13a, TD_ACT_SELECT,      "Tab" },           /* BTN_SELECT：短按 Tab，长按切换目标电脑 */
    { 0x13b, TD_ACT_START,       NULL },            /* BTN_START：短按确认，长按 2 秒退出 */
    { 0x13c, TD_ACT_QUIT,        NULL },            /* BTN_MODE：短按重连，长按 2 秒退出 */
    { 0x220, TD_ACT_POINTER_UP,    NULL },          /* BTN_DPAD_UP */
    { 0x221, TD_ACT_POINTER_DOWN,  NULL },          /* BTN_DPAD_DOWN */
    { 0x222, TD_ACT_POINTER_LEFT,  NULL },          /* BTN_DPAD_LEFT */
    { 0x223, TD_ACT_POINTER_RIGHT, NULL },          /* BTN_DPAD_RIGHT */
};

const td_key_binding *td_keys_lookup(int evdev_code) {
    for (unsigned i = 0; i < sizeof KEYS / sizeof KEYS[0]; i++)
        if (KEYS[i].evdev_code == evdev_code)
            return &KEYS[i];
    return NULL;
}

const td_key_binding *td_keys_all(int *count) {
    if (count) *count = (int)(sizeof KEYS / sizeof KEYS[0]);
    return KEYS;
}
