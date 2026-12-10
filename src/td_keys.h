#ifndef TD_KEYS_H
#define TD_KEYS_H

typedef enum {
    TD_ACT_NONE,
    TD_ACT_MOUSE_LEFT,
    TD_ACT_MOUSE_RIGHT,
    TD_ACT_MOUSE_MIDDLE,
    TD_ACT_KEY,          /* 发成 remote.kd/remote.ku，code 见下 */
    TD_ACT_BRIGHT_UP,
    TD_ACT_BRIGHT_DOWN,
    TD_ACT_POINTER_UP,
    TD_ACT_POINTER_DOWN,
    TD_ACT_POINTER_LEFT,
    TD_ACT_POINTER_RIGHT,
    TD_ACT_CONFIRM,
    TD_ACT_RECONNECT,
    TD_ACT_QUIT
} td_action;

typedef struct {
    int evdev_code;
    td_action action;
    const char *code;   /* TD_ACT_KEY 时的 DOM KeyboardEvent.code */
} td_key_binding;

const td_key_binding *td_keys_lookup(int evdev_code);
const td_key_binding *td_keys_all(int *count);

#endif
