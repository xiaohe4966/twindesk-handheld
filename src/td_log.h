#ifndef TD_LOG_H
#define TD_LOG_H

#include <stddef.h>

#define TD_LOG_LINES 400
#define TD_LOG_LINE  200

/* 环形日志：主线程写，HTTP 线程读（互斥保护）。 */
void td_log_init(void);
void td_log_printf(const char *fmt, ...);
/* 只写文件（stdout.log），不进环形缓冲：给高频诊断用。 */
void td_log_file_printf(const char *fmt, ...);
int  td_log_copy(char *out, size_t cap);

#endif
