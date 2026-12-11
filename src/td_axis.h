#ifndef TD_AXIS_H
#define TD_AXIS_H

/* 轴的工作方式：
 * ABS —— 绝对位置轴，按 (值-中心)/半量程 归一化；
 * REL —— 相对增量轴（鼠标式），每次上报的值就是这一步的位移量；
 * NONE —— 还分不清，先不驱动指针。 */
typedef enum { TD_AXIS_NONE = 0, TD_AXIS_ABS, TD_AXIS_REL } td_axis_mode;

/* 判定一根轴的工作方式。
 *   rel          事件来自 EV_REL(1) 还是 EV_ABS(0) 命名空间
 *   cap_min/max  该命名空间下设备声明的量程（EV_REL 无意义）
 *   obs_min/max  实际观测到的值范围
 *   has_abs_cap  设备是否为**同一 code** 声明过 EV_ABS 量程
 *   abs_min/max  上面那份 EV_ABS 量程
 * 关键点：EV_ABS 与 EV_REL 的 code 是同一套数字（ABS_X 与 REL_X 都是 0x00），
 * 判定必须连命名空间一起看，否则会把绝对位置当增量、把增量当绝对位置。 */
td_axis_mode td_axis_mode_of(int rel, int cap_min, int cap_max,
                             int obs_min, int obs_max,
                             int has_abs_cap, int abs_min, int abs_max);

/* 绝对位置轴的中心与半量程。
 * 优先用设备声明的量程（驱动稳定），没有声明才用观测范围的中点。
 * has_cap 指 cap_min/cap_max 是否有效。 */
void td_axis_center(int cap_min, int cap_max, int obs_min, int obs_max,
                     int has_cap, double *center, double *half);

/* 归一化到 -1..1 并扣掉中心死区。 */
double td_axis_norm(double value, double center, double half, double deadzone);

#endif
