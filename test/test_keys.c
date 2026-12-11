// td_keys 映射表：唯一性、查表、DOM code 合法性。
#include "../src/td_keys.h"

#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(cond, what) do { \
    if (cond) printf("ok: %s\n", what); \
    else { printf("FAIL: %s\n", what); failures++; } \
} while (0)

static int valid_dom_code(const char *s) {
    if (!s) return 0;
    size_t n = strlen(s);
    if (n < 1 || n > 32) return 0;
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z') ||
              (s[i] >= '0' && s[i] <= '9'))) return 0;
    return 1;
}

int main(void) {
    int n = 0;
    const td_key_binding *all = td_keys_all(&n);
    CHECK(n == 15, "15 bindings");

    int dup = 0, bad_code = 0;
    for (int i = 0; i < n; i++) {
        for (int j = i + 1; j < n; j++)
            if (all[i].evdev_code == all[j].evdev_code) dup++;
        if (all[i].action == TD_ACT_KEY || all[i].action == TD_ACT_SELECT) {
            if (!valid_dom_code(all[i].code)) bad_code++;
        } else if (all[i].code != NULL) {
            bad_code++;
        }
    }
    CHECK(dup == 0, "evdev codes unique");
    CHECK(bad_code == 0, "KEY/SELECT bindings carry valid DOM codes, others NULL");

    const td_key_binding *b;
    b = td_keys_lookup(0x130);
    CHECK(b && b->action == TD_ACT_MOUSE_LEFT, "A -> mouse left");
    b = td_keys_lookup(0x131);
    CHECK(b && b->action == TD_ACT_KEY && strcmp(b->code, "Escape") == 0, "B -> Escape");
    b = td_keys_lookup(0x136);
    CHECK(b && b->action == TD_ACT_BRIGHT_UP, "L1 -> brightness up");
    b = td_keys_lookup(0x137);
    CHECK(b && b->action == TD_ACT_BRIGHT_DOWN, "R1 -> brightness down");
    b = td_keys_lookup(0x138);
    CHECK(b && b->action == TD_ACT_KEY && strcmp(b->code, "ShiftLeft") == 0, "L2 -> ShiftLeft");
    b = td_keys_lookup(0x139);
    CHECK(b && b->action == TD_ACT_KEY && strcmp(b->code, "ControlLeft") == 0, "R2 -> ControlLeft");
    b = td_keys_lookup(0x13a);
    CHECK(b && b->action == TD_ACT_SELECT && strcmp(b->code, "Tab") == 0,
          "Select -> Tab (short press), switch target (hold)");
    b = td_keys_lookup(0x13b);
    CHECK(b && b->action == TD_ACT_START, "Start -> confirm (short press), exit (hold)");
    b = td_keys_lookup(0x13c);
    CHECK(b && b->action == TD_ACT_QUIT, "Mode -> quit (short press reconnects, hold exits)");
    b = td_keys_lookup(0x222);
    CHECK(b && b->action == TD_ACT_POINTER_LEFT, "D-pad left -> pointer left");
    CHECK(td_keys_lookup(0x999) == NULL, "unknown code -> NULL");

    printf(failures ? "KEYS FAIL\n" : "KEYS PASS\n");
    return failures ? 1 : 0;
}
