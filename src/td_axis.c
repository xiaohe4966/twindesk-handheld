#include "td_axis.h"

/* 允许比声明量程超出这么多：驱动噪声偶尔会蹦出一格。 */
#define TD_AXIS_TOL 1

td_axis_mode td_axis_mode_of(int rel, int cap_min, int cap_max,
                             int obs_min, int obs_max,
                             int has_abs_cap, int abs_min, int abs_max) {
    if (!rel) {
        if (cap_max <= cap_min) return TD_AXIS_NONE;
        if (obs_min >= cap_min - TD_AXIS_TOL && obs_max <= cap_max + TD_AXIS_TOL)
            return TD_AXIS_ABS;
        /* 值跑出声明量程：驱动把增量灌进了绝对轴。 */
        return TD_AXIS_REL;
    }
    /* EV_REL 通道：值却落在设备为同一 code 声明的绝对量程内，
       说明这根轴报的是绝对位置，只是走了 EV_REL 通道。 */
    if (has_abs_cap && abs_max > abs_min &&
        obs_min >= abs_min - TD_AXIS_TOL && obs_max <= abs_max + TD_AXIS_TOL)
        return TD_AXIS_ABS;
    return TD_AXIS_REL;
}

void td_axis_center(int cap_min, int cap_max, int obs_min, int obs_max,
                     int has_cap, double *center, double *half) {
    if (has_cap && cap_max > cap_min) {
        *center = (cap_min + cap_max) / 2.0;
        *half = (cap_max - cap_min) / 2.0;
    } else {
        double h = (obs_max - obs_min) / 2.0;
        *center = obs_min + h;
        *half = h;
    }
    if (*half < 1.0) *half = 1.0;
}

double td_axis_norm(double value, double center, double half, double deadzone) {
    double v = (value - center) / half;
    if (v > 1.0) v = 1.0;
    if (v < -1.0) v = -1.0;
    if (deadzone < 0.0) deadzone = 0.0;
    if (deadzone >= 1.0) return 0.0;
    if (v > deadzone) v = (v - deadzone) / (1.0 - deadzone);
    else if (v < -deadzone) v = (v + deadzone) / (1.0 - deadzone);
    else v = 0.0;
    return v;
}
