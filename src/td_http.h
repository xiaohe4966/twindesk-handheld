#ifndef TD_HTTP_H
#define TD_HTTP_H

#include <stddef.h>

/* 启动一个极简 HTTP 线程，供电脑侧远程查看掌机运行状态。
 * 路径：/log（日志）、/state（状态 JSON）、/health、/quit（退出程序）。
 * state_fn 由主程序提供，用来输出状态 JSON（自己保证线程安全）。 */
int td_http_start(int port, void (*state_fn)(char *buf, size_t cap));

/* /quit 请求退出：置位标志，主循环看到后自行收尾退出。 */
void td_http_request_quit(void);
int  td_http_quit_requested(void);

#endif
