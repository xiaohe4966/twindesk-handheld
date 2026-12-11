#include "td_http.h"

#include "td_log.h"

#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int  g_port;
static void (*g_state_fn)(char *buf, size_t cap);
static volatile int g_quit;

static void handle(int fd) {
    char req[1024];
    int n = read(fd, req, sizeof req - 1);
    if (n <= 0) { close(fd); return; }
    req[n] = '\0';

    char path[256] = "/";
    if (sscanf(req, "GET %255s", path) != 1) path[0] = '\0';
    char *q = strchr(path, '?');
    if (q) *q = '\0';

    static char body[16384];
    const char *ctype = "text/plain; charset=utf-8";
    int code = 200;
    if (strcmp(path, "/log") == 0) {
        td_log_copy(body, sizeof body);
    } else if (strcmp(path, "/state") == 0) {
        ctype = "application/json";
        if (g_state_fn) g_state_fn(body, sizeof body);
        else snprintf(body, sizeof body, "{}");
    } else if (strcmp(path, "/health") == 0) {
        snprintf(body, sizeof body, "ok\n");
    } else if (strcmp(path, "/quit") == 0) {
        g_quit = 1;
        td_log_printf("[http] 收到退出请求");
        snprintf(body, sizeof body, "bye\n");
    } else {
        code = 404;
        snprintf(body, sizeof body, "not found\n");
    }

    char hdr[256];
    int hn = snprintf(hdr, sizeof hdr,
                      "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                      "Connection: close\r\n\r\n",
                      code, code == 200 ? "OK" : "Not Found", ctype, strlen(body));
    if (hn > 0) { ssize_t w = write(fd, hdr, (size_t)hn); (void)w; }
    ssize_t w = write(fd, body, strlen(body));
    (void)w;
    close(fd);
}

static void *thread(void *arg) {
    (void)arg;
    int ls = socket(AF_INET, SOCK_STREAM, 0);
    if (ls < 0) return NULL;
    int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((unsigned short)g_port);
    if (bind(ls, (struct sockaddr *)&addr, sizeof addr) != 0 || listen(ls, 4) != 0) {
        close(ls);
        return NULL;
    }
    td_log_printf("[http] 状态端口 %d 已监听", g_port);

    for (;;) {
        int c = accept(ls, NULL, NULL);
        if (c < 0) {
            if (errno == EINTR) continue;
            break;
        }
        handle(c);
    }
    close(ls);
    return NULL;
}

void td_http_request_quit(void) {
    g_quit = 1;
}

int td_http_quit_requested(void) {
    return g_quit;
}

int td_http_start(int port, void (*state_fn)(char *buf, size_t cap)) {
    g_port = port;
    g_state_fn = state_fn;
    pthread_t t;
    if (pthread_create(&t, NULL, thread, NULL) != 0) return -1;
    pthread_detach(t);
    return 0;
}
