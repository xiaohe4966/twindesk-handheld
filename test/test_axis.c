/* 摇杆轴判定与归一化的回归测试。
 * 用的都是 R36MAX2 实测数字：gamepad 的 ABS 轴声明量程 0..18、中心 9。 */
#include "../src/td_axis.h"

#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond, fmt, ...)                                           \
    do {                                                                \
        if (!(cond)) {                                                  \
            fails++;                                                    \
            printf("FAIL %s:%d " fmt "\n", __FILE__, __LINE__, ##__VA_ARGS__); \
        }                                                               \
    } while (0)

static int near(double a, double b) {
    double d = a - b;
    if (d < 0) d = -d;
    return d < 1e-6;
}

/* EV_ABS 命名空间，值在声明量程内 → 绝对位置轴。 */
static void test_abs_in_range(void) {
    td_axis_mode m = td_axis_mode_of(0, 0, 18, 0, 18, 1, 0, 18);
    CHECK(m == TD_AXIS_ABS, "期望 ABS，实际 %d", (int)m);
}

/* EV_ABS 命名空间，值跑出声明量程 → 驱动把增量灌进了绝对轴。 */
static void test_abs_out_of_range(void) {
    td_axis_mode m = td_axis_mode_of(0, 0, 18, -5, 18, 1, 0, 18);
    CHECK(m == TD_AXIS_REL, "期望 REL，实际 %d", (int)m);
}

/* EV_REL 通道但值落在设备为同一 code 声明的绝对量程内
   → 这根轴报的是绝对位置（掌机 gamepad 就是这种形态）。 */
static void test_rel_but_absolute(void) {
    td_axis_mode m = td_axis_mode_of(1, -32768, 32767, 0, 18, 1, 0, 18);
    CHECK(m == TD_AXIS_ABS, "期望 ABS，实际 %d", (int)m);
}

/* EV_REL 通道且没有对应的绝对量程声明 → 真正的增量流。 */
static void test_real_delta(void) {
    td_axis_mode m = td_axis_mode_of(1, -32768, 32767, -3, 3, 0, 0, 0);
    CHECK(m == TD_AXIS_REL, "期望 REL，实际 %d", (int)m);
}

/* 同一 code 的 EV_REL 值跑出绝对量程 → 退回增量流。 */
static void test_rel_leaves_absolute_range(void) {
    td_axis_mode m = td_axis_mode_of(1, -32768, 32767, -2, 18, 1, 0, 18);
    CHECK(m == TD_AXIS_REL, "期望 REL，实际 %d", (int)m);
}

/* 中心与半量程：优先用设备声明的量程（0..18 → 中心 9、半量程 9）。 */
static void test_center_from_cap(void) {
    double c = 0, h = 0;
    td_axis_center(0, 18, 0, 18, 1, &c, &h);
    CHECK(near(c, 9.0), "中心应为 9，实际 %f", c);
    CHECK(near(h, 9.0), "半量程应为 9，实际 %f", h);
}

/* 没有声明量程时用观测范围的中点。 */
static void test_center_from_obs(void) {
    double c = 0, h = 0;
    td_axis_center(0, 0, 4, 16, 0, &c, &h);
    CHECK(near(c, 10.0), "中心应为 10，实际 %f", c);
    CHECK(near(h, 6.0), "半量程应为 6，实际 %f", h);
}

/* 归一化：中心为 0、满偏 ±1、死区内的位移归零。 */
static void test_norm(void) {
    CHECK(near(td_axis_norm(9, 9, 9, 0.15), 0.0), "中心应为 0");
    CHECK(near(td_axis_norm(18, 9, 9, 0.15), 1.0), "满偏应为 1");
    CHECK(near(td_axis_norm(0, 9, 9, 0.15), -1.0), "反向满偏应为 -1");
    /* 9 + 1 格 = 10 → 1/9 ≈ 0.111，落在 0.15 死区内 → 0 */
    CHECK(near(td_axis_norm(10, 9, 9, 0.15), 0.0), "死区内应为 0");
    /* 9 + 2 格 = 11 → 0.222，扣死区后 ≈ 0.085 */
    double v = td_axis_norm(11, 9, 9, 0.15);
    CHECK(v > 0.05 && v < 0.15, "两格位移应在 0.05..0.15，实际 %f", v);
    /* 越界钳位 */
    CHECK(near(td_axis_norm(99, 9, 9, 0.15), 1.0), "越界应钳到 1");
    CHECK(near(td_axis_norm(-99, 9, 9, 0.15), -1.0), "越界应钳到 -1");
}

/* 死区比例非法时不崩且行为明确。 */
static void test_norm_deadzone_edge(void) {
    CHECK(near(td_axis_norm(18, 9, 9, 0.0), 1.0), "死区 0 时应原样");
    CHECK(near(td_axis_norm(18, 9, 9, 1.0), 0.0), "死区 1 时应恒为 0");
    CHECK(near(td_axis_norm(18, 9, 9, 5.0), 0.0), "死区 >1 时应为 0");
}

int main(void) {
    test_abs_in_range();
    test_abs_out_of_range();
    test_rel_but_absolute();
    test_real_delta();
    test_rel_leaves_absolute_range();
    test_center_from_cap();
    test_center_from_obs();
    test_norm();
    test_norm_deadzone_edge();
    if (fails) {
        printf("FAILED %d\n", fails);
        return 1;
    }
    printf("ALL PASS\n");
    return 0;
}
