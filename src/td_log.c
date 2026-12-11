#include "td_log.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static char g_lines[TD_LOG_LINES][TD_LOG_LINE];
static int  g_head;
static int  g_count;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

void td_log_init(void) {
    pthread_mutex_lock(&g_lock);
    memset(g_lines, 0, sizeof g_lines);
    g_head = 0;
    g_count = 0;
    pthread_mutex_unlock(&g_lock);
}

void td_log_printf(const char *fmt, ...) {
    char buf[TD_LOG_LINE];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);

    fprintf(stderr, "%s\n", buf);
    fflush(stderr);

    pthread_mutex_lock(&g_lock);
    snprintf(g_lines[g_head], TD_LOG_LINE, "%s", buf);
    g_head = (g_head + 1) % TD_LOG_LINES;
    if (g_count < TD_LOG_LINES) g_count++;
    pthread_mutex_unlock(&g_lock);
}

void td_log_file_printf(const char *fmt, ...) {
    char buf[TD_LOG_LINE];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);

    fprintf(stderr, "%s\n", buf);
    fflush(stderr);
}

int td_log_copy(char *out, size_t cap) {
    if (!out || cap < 2) return 0;
    pthread_mutex_lock(&g_lock);
    size_t used = 0;
    int start = (g_head - g_count + TD_LOG_LINES) % TD_LOG_LINES;
    for (int i = 0; i < g_count; i++) {
        int idx = (start + i) % TD_LOG_LINES;
        int n = snprintf(out + used, cap - used, "%s\n", g_lines[idx]);
        if (n < 0 || (size_t)n >= cap - used) break;
        used += (size_t)n;
    }
    pthread_mutex_unlock(&g_lock);
    return g_count;
}
