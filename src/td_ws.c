#define _GNU_SOURCE
#include "td_ws.h"
#include "td_crypto.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#define WS_GUID "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
/* TwinDesk 的消息都是小 JSON；超过这个尺寸视为对端异常，直接断开。 */
#define WS_MAX_MSG (4u * 1024u * 1024u)
#define WS_CONNECT_MS 5000
#define WS_HANDSHAKE_MS 8000
#define WS_WRITE_MS 5000

struct td_ws {
    int fd;
    SSL *ssl;
    SSL_CTX *ctx;
    int alive;
    char fp[65];

    unsigned char *rbuf;
    size_t rcap;
    size_t rlen;
    size_t rpos;

    char *msg;
    size_t msg_len;
    size_t msg_cap;
};

static void set_err(char *err, size_t cap, const char *fmt, ...) {
    if (!err || cap == 0) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, cap, fmt, ap);
    va_end(ap);
}

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static const char *ssl_last_error(void) {
    static char buf[256];
    unsigned long e = ERR_get_error();
    if (!e) return "unknown error";
    ERR_error_string_n(e, buf, sizeof buf);
    return buf;
}

/* 返回 0 就绪，-1 超时，-2 出错。 */
static int poll_wait(int fd, short events, int timeout_ms) {
    struct pollfd p;
    p.fd = fd;
    p.events = events;
    p.revents = 0;
    long long end = now_ms() + timeout_ms;
    for (;;) {
        int wait = (int)(end - now_ms());
        if (wait < 0) wait = 0;
        int r = poll(&p, 1, wait);
        if (r > 0) return 0;
        if (r == 0) return -1;
        if (errno != EINTR) return -2;
    }
}

static int tcp_connect(const char *host, int port, char *err, size_t err_cap) {
    char portstr[16];
    snprintf(portstr, sizeof portstr, "%d", port);

    struct addrinfo hints;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    struct addrinfo *res = NULL;
    int g = getaddrinfo(host, portstr, &hints, &res);
    if (g != 0) {
        set_err(err, err_cap, "resolve %s failed: %s", host, gai_strerror(g));
        return -1;
    }

    int fd = -1;
    int last = 0;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            last = errno;
            continue;
        }
        int flags = fcntl(fd, F_GETFL, 0);
        if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);

        int r = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (r == 0) break;
        if (errno == EINPROGRESS) {
            if (poll_wait(fd, POLLOUT, WS_CONNECT_MS) == 0) {
                int soerr = 0;
                socklen_t sl = sizeof soerr;
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl) == 0 && soerr == 0) break;
                last = soerr ? soerr : errno;
            } else {
                last = ETIMEDOUT;
            }
        } else {
            last = errno;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);

    if (fd < 0) {
        set_err(err, err_cap, "connect %s:%d failed: %s", host, port,
                strerror(last ? last : ECONNREFUSED));
        return -1;
    }

    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    return fd;
}

/* 返回 >0 字节数；0 对端关闭；-1 超时；-2 出错。 */
static int ssl_read_some(td_ws *w, void *buf, size_t cap, int timeout_ms) {
    long long end = now_ms() + timeout_ms;
    for (;;) {
        ERR_clear_error();
        int n = SSL_read(w->ssl, buf, cap > (size_t)INT_MAX ? INT_MAX : (int)cap);
        if (n > 0) return n;
        int e = SSL_get_error(w->ssl, n);
        if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) {
            int wait = (int)(end - now_ms());
            if (wait <= 0) return -1;
            int pr = poll_wait(w->fd, e == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT, wait);
            if (pr == -1) return -1;
            if (pr == -2) return -2;
            continue;
        }
        if (e == SSL_ERROR_ZERO_RETURN) return 0;
        /* 没有 close_notify 的 EOF（Node 的 TLS 实现对无活动会话会这样关） */
        if (e == SSL_ERROR_SYSCALL && n == 0 && ERR_peek_error() == 0) return 0;
        return -2;
    }
}

static int ssl_write_all(td_ws *w, const void *buf, size_t len, int timeout_ms) {
    const unsigned char *p = buf;
    long long end = now_ms() + timeout_ms;
    while (len > 0) {
        ERR_clear_error();
        int n = SSL_write(w->ssl, p, len > (size_t)INT_MAX ? INT_MAX : (int)len);
        if (n > 0) {
            p += n;
            len -= (size_t)n;
            continue;
        }
        int e = SSL_get_error(w->ssl, n);
        if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) {
            int wait = (int)(end - now_ms());
            if (wait <= 0) return -1;
            int pr = poll_wait(w->fd, e == SSL_ERROR_WANT_WRITE ? POLLOUT : POLLIN, wait);
            if (pr != 0) return -1;
            continue;
        }
        return -1;
    }
    return 0;
}

static int tls_up(td_ws *w, const char *host, char *err, size_t err_cap) {
    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) {
        set_err(err, err_cap, "SSL_CTX_new failed: %s", ssl_last_error());
        return -1;
    }
    /* 自签证书：校验靠指纹 pinning，不靠 CA 链。 */
    SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, NULL);
    w->ctx = ctx;

    w->ssl = SSL_new(ctx);
    if (!w->ssl) {
        set_err(err, err_cap, "SSL_new failed: %s", ssl_last_error());
        return -1;
    }
    SSL_set_fd(w->ssl, w->fd);
    if (host && *host) (void)SSL_set_tlsext_host_name(w->ssl, host);

    long long end = now_ms() + WS_HANDSHAKE_MS;
    for (;;) {
        ERR_clear_error();
        int r = SSL_connect(w->ssl);
        if (r == 1) return 0;
        int e = SSL_get_error(w->ssl, r);
        if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) {
            int wait = (int)(end - now_ms());
            if (wait <= 0) {
                set_err(err, err_cap, "tls handshake timed out");
                return -1;
            }
            int pr = poll_wait(w->fd, e == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT, wait);
            if (pr != 0) {
                set_err(err, err_cap, "tls handshake timed out");
                return -1;
            }
            continue;
        }
        set_err(err, err_cap, "tls handshake failed: %s", ssl_last_error());
        return -1;
    }
}

static int peer_fp(td_ws *w, char *err, size_t err_cap) {
#if OPENSSL_VERSION_NUMBER >= 0x30000000L
    X509 *cert = SSL_get1_peer_certificate(w->ssl);
#else
    X509 *cert = SSL_get_peer_certificate(w->ssl);
#endif
    if (!cert) {
        set_err(err, err_cap, "no peer certificate");
        return -1;
    }
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    int ok = X509_digest(cert, EVP_sha256(), md, &len);
    X509_free(cert);
    if (!ok || len != 32) {
        set_err(err, err_cap, "certificate digest failed");
        return -1;
    }
    td_hex_encode(md, 32, w->fp);
    return 0;
}

static int rb_reserve(td_ws *w, size_t extra) {
    if (w->rpos == w->rlen) {
        w->rpos = 0;
        w->rlen = 0;
    } else if (w->rpos > 0) {
        memmove(w->rbuf, w->rbuf + w->rpos, w->rlen - w->rpos);
        w->rlen -= w->rpos;
        w->rpos = 0;
    }
    if (w->rlen + extra <= w->rcap) return 0;
    size_t cap = w->rcap ? w->rcap : 8192;
    while (cap < w->rlen + extra) cap *= 2;
    unsigned char *nb = realloc(w->rbuf, cap);
    if (!nb) return -1;
    w->rbuf = nb;
    w->rcap = cap;
    return 0;
}

/* >0 新增字节数；0 对端关闭；-1 超时；-2 出错。 */
static int rb_fill(td_ws *w, int timeout_ms) {
    if (rb_reserve(w, 16384) != 0) return -2;
    int n = ssl_read_some(w, w->rbuf + w->rlen, w->rcap - w->rlen, timeout_ms);
    if (n > 0) w->rlen += (size_t)n;
    return n;
}

/* 确保缓冲区中至少有 n 字节。0 成功，-1 超时或出错（调用方按 alive 判断），
 * -2 关闭/内存不足。注意 wait 为 0（非阻塞轮询）时也要先真正读一次 socket。 */
/* rb_need 的返回值：0 = 数据够了，-1 = 对端关闭，-2 = 出错，-3 = 超时（暂时没数据）。
 * 超时和关闭必须分开：以前两者都返回 -1，客户端因此发现不了电脑挂断，
 * 会一直抱着一条死连接而不重连。 */
static int rb_need(td_ws *w, size_t n, long long deadline) {
    for (;;) {
        if (w->rlen - w->rpos >= n) return 0;
        long long wait = deadline - now_ms();
        if (wait < 0) wait = 0;
        int r = rb_fill(w, (int)wait);
        if (r == 0) return -1;   /* 对端关闭 */
        if (r == -1) return -3;  /* 超时 */
        if (r == -2) return -2;  /* 出错 */
    }
}

/* 读 HTTP 响应头（到 \r\n\r\n 为止）进 out，多余字节留在缓冲里。
 * 0 成功，-1 超时/出错。 */
static int http_headers(td_ws *w, char *out, size_t cap, long long deadline) {
    size_t scanned = 0;
    for (;;) {
        size_t avail = w->rlen - w->rpos;
        const unsigned char *p = w->rbuf + w->rpos;
        for (size_t i = scanned; i + 4 <= avail; i++) {
            if (p[i] == '\r' && p[i + 1] == '\n' && p[i + 2] == '\r' && p[i + 3] == '\n') {
                size_t hl = i + 4;
                if (hl + 1 > cap) return -1;
                memcpy(out, p, hl);
                out[hl] = '\0';
                w->rpos += hl;
                return 0;
            }
        }
        scanned = avail >= 3 ? avail - 3 : 0;
        if (avail + 1 >= cap) return -1;
        int wait = (int)(deadline - now_ms());
        if (wait <= 0) return -1;
        int r = rb_fill(w, wait);
        if (r <= 0) return -1;
    }
}

/* 在响应头里按名字（大小写不敏感）取值。0 找到，-1 没有。 */
static int header_value(const char *hdrs, const char *name, char *out, size_t cap) {
    size_t nlen = strlen(name);
    const char *p = strstr(hdrs, "\r\n");
    while (p) {
        p += 2;
        const char *eol = strstr(p, "\r\n");
        if (!eol) break;
        if ((size_t)(eol - p) > nlen && strncasecmp(p, name, nlen) == 0 && p[nlen] == ':') {
            const char *v = p + nlen + 1;
            while (v < eol && (*v == ' ' || *v == '\t')) v++;
            size_t vl = (size_t)(eol - v);
            while (vl > 0 && (v[vl - 1] == ' ' || v[vl - 1] == '\t')) vl--;
            if (vl + 1 > cap) return -1;
            memcpy(out, v, vl);
            out[vl] = '\0';
            return 0;
        }
        p = eol;
    }
    return -1;
}

static int ws_handshake(td_ws *w, const char *host, int port, char *err, size_t err_cap) {
    uint8_t keyraw[16];
    td_random(keyraw, sizeof keyraw);
    char key[32];
    if (td_base64_encode(keyraw, sizeof keyraw, key, sizeof key) != 0) {
        set_err(err, err_cap, "base64 of websocket key failed");
        return -1;
    }

    char hosthdr[300];
    if (strchr(host, ':')) snprintf(hosthdr, sizeof hosthdr, "[%s]:%d", host, port);
    else snprintf(hosthdr, sizeof hosthdr, "%s:%d", host, port);

    char req[1024];
    int rl = snprintf(req, sizeof req,
                      "GET / HTTP/1.1\r\n"
                      "Host: %s\r\n"
                      "Upgrade: websocket\r\n"
                      "Connection: Upgrade\r\n"
                      "Sec-WebSocket-Key: %s\r\n"
                      "Sec-WebSocket-Version: 13\r\n"
                      "\r\n",
                      hosthdr, key);
    if (rl <= 0 || (size_t)rl >= sizeof req) {
        set_err(err, err_cap, "websocket request too long");
        return -1;
    }
    if (ssl_write_all(w, req, (size_t)rl, WS_HANDSHAKE_MS) != 0) {
        set_err(err, err_cap, "websocket request failed: %s", ssl_last_error());
        return -1;
    }

    char resp[8192];
    long long deadline = now_ms() + WS_HANDSHAKE_MS;
    if (http_headers(w, resp, sizeof resp, deadline) != 0) {
        set_err(err, err_cap, "websocket response not received");
        return -1;
    }

    if (strncmp(resp, "HTTP/1.1 101", 12) != 0) {
        char line[160];
        size_t i = 0;
        while (resp[i] && resp[i] != '\r' && i + 1 < sizeof line) {
            line[i] = resp[i];
            i++;
        }
        line[i] = '\0';
        set_err(err, err_cap, "websocket upgrade refused: %s", line);
        return -1;
    }

    char accept[128];
    if (header_value(resp, "sec-websocket-accept", accept, sizeof accept) != 0) {
        set_err(err, err_cap, "Sec-WebSocket-Accept missing");
        return -1;
    }

    char cat[64 + sizeof WS_GUID];
    int cl = snprintf(cat, sizeof cat, "%s%s", key, WS_GUID);
    if (cl <= 0 || (size_t)cl >= sizeof cat) {
        set_err(err, err_cap, "internal: accept input too long");
        return -1;
    }
    uint8_t md[20];
    td_sha1((const uint8_t *)cat, (size_t)cl, md);
    char expect[32];
    if (td_base64_encode(md, sizeof md, expect, sizeof expect) != 0) {
        set_err(err, err_cap, "base64 of accept failed");
        return -1;
    }
    if (strcmp(accept, expect) != 0) {
        set_err(err, err_cap, "bad Sec-WebSocket-Accept");
        return -1;
    }
    return 0;
}

/* 客户端帧一律加掩码（RFC 6455 §5.3）。 */
static int ws_send_frame(td_ws *w, int opcode, const void *data, size_t len) {
    unsigned char hdr[14];
    size_t hl;
    hdr[0] = (unsigned char)(0x80 | (opcode & 0x0f));
    if (len < 126) {
        hdr[1] = (unsigned char)(0x80 | len);
        hl = 2;
    } else if (len <= 0xffff) {
        hdr[1] = (unsigned char)(0x80 | 126);
        hdr[2] = (unsigned char)(len >> 8);
        hdr[3] = (unsigned char)(len & 0xff);
        hl = 4;
    } else {
        hdr[1] = (unsigned char)(0x80 | 127);
        for (int i = 0; i < 8; i++) hdr[2 + i] = (unsigned char)((uint64_t)len >> (8 * (7 - i)));
        hl = 10;
    }
    uint8_t mask[4];
    td_random(mask, 4);
    memcpy(hdr + hl, mask, 4);
    hl += 4;

    if (ssl_write_all(w, hdr, hl, WS_WRITE_MS) != 0) return -1;

    unsigned char chunk[4096];
    const unsigned char *p = data;
    size_t off = 0;
    while (off < len) {
        size_t n = len - off;
        if (n > sizeof chunk) n = sizeof chunk;
        for (size_t i = 0; i < n; i++) chunk[i] = p[off + i] ^ mask[(off + i) & 3];
        if (ssl_write_all(w, chunk, n, WS_WRITE_MS) != 0) return -1;
        off += n;
    }
    return 0;
}

/* 0 得到一帧；-1 超时；-2 断开/出错。payload 指向内部缓冲，下一次读之前有效。 */
static int ws_read_frame(td_ws *w, long long deadline, int *opcode, int *fin,
                         unsigned char **payload, size_t *plen) {
    int r = rb_need(w, 2, deadline);
    if (r != 0) return r;

    unsigned char h0 = w->rbuf[w->rpos];
    unsigned char h1 = w->rbuf[w->rpos + 1];
    int fin_ = (h0 & 0x80) != 0;
    int op = h0 & 0x0f;
    int masked = (h1 & 0x80) != 0;
    uint64_t len = h1 & 0x7f;
    size_t need = 2;

    if (len == 126) {
        r = rb_need(w, 4, deadline);
        if (r != 0) return r;
        len = ((uint64_t)w->rbuf[w->rpos + 2] << 8) | w->rbuf[w->rpos + 3];
        need = 4;
    } else if (len == 127) {
        r = rb_need(w, 10, deadline);
        if (r != 0) return r;
        len = 0;
        for (int i = 0; i < 8; i++) len = (len << 8) | w->rbuf[w->rpos + 2 + (size_t)i];
        need = 10;
    }
    if (len > WS_MAX_MSG) return -2;
    if (masked) need += 4;

    r = rb_need(w, need + (size_t)len, deadline);
    if (r != 0) return r;

    unsigned char *p = w->rbuf + w->rpos + need;
    if (masked) {
        const unsigned char *m = w->rbuf + w->rpos + need - 4;
        for (size_t i = 0; i < (size_t)len; i++) p[i] ^= m[i & 3];
    }

    *opcode = op;
    *fin = fin_;
    *payload = p;
    *plen = (size_t)len;
    w->rpos += need + (size_t)len;
    return 0;
}

td_ws *td_ws_connect(const char *host, int port, const char *expect_fp,
                     char *err, size_t err_cap) {
    if (err && err_cap) err[0] = '\0';
    if (!host || !*host || port <= 0 || port > 65535) {
        set_err(err, err_cap, "invalid host or port");
        return NULL;
    }

    td_ws *w = calloc(1, sizeof *w);
    if (!w) {
        set_err(err, err_cap, "out of memory");
        return NULL;
    }
    w->fd = -1;

    w->fd = tcp_connect(host, port, err, err_cap);
    if (w->fd < 0) {
        free(w);
        return NULL;
    }
    if (tls_up(w, host, err, err_cap) != 0) {
        td_ws_close(w);
        return NULL;
    }
    if (peer_fp(w, err, err_cap) != 0) {
        td_ws_close(w);
        return NULL;
    }
    if (expect_fp && *expect_fp && strcmp(expect_fp, w->fp) != 0) {
        set_err(err, err_cap, "certificate changed (expected %s, got %s)", expect_fp, w->fp);
        td_ws_close(w);
        return NULL;
    }
    if (ws_handshake(w, host, port, err, err_cap) != 0) {
        td_ws_close(w);
        return NULL;
    }
    w->alive = 1;
    return w;
}

const char *td_ws_peer_fp(const td_ws *w) {
    return w ? w->fp : "";
}

int td_ws_send_text(td_ws *w, const char *text) {
    if (!w || !w->alive || !text) return -1;
    if (ws_send_frame(w, 0x1, text, strlen(text)) != 0) {
        w->alive = 0;
        return -1;
    }
    return 0;
}

int td_ws_recv_text(td_ws *w, char *buf, size_t cap, int timeout_ms) {
    if (!w || !w->alive || !buf || cap < 2) return -1;
    long long deadline = now_ms() + timeout_ms;

    for (;;) {
        int op = 0, fin = 0;
        unsigned char *pl = NULL;
        size_t plen = 0;
        int r = ws_read_frame(w, deadline, &op, &fin, &pl, &plen);
        if (r == -3) return 0;             /* 暂时没数据 */
        if (r == -1 || r == -2) {          /* 对端关闭或出错 */
            w->alive = 0;
            return -1;
        }

        if (op == 0x9) {
            if (ws_send_frame(w, 0xA, pl, plen) != 0) {
                w->alive = 0;
                return -1;
            }
            continue;
        }
        if (op == 0xA) continue;
        if (op == 0x8) {
            (void)ws_send_frame(w, 0x8, pl, plen < 2 ? plen : 2);
            w->alive = 0;
            return -1;
        }
        if (op == 0x2) {
            w->msg_len = 0;
            continue;
        }
        if (op != 0x1 && op != 0x0) continue;

        if (w->msg_len + plen + 1 > w->msg_cap) {
            size_t ncap = w->msg_cap ? w->msg_cap : 1024;
            while (ncap < w->msg_len + plen + 1) ncap *= 2;
            if (ncap > WS_MAX_MSG + 1) {
                w->alive = 0;
                return -1;
            }
            char *nm = realloc(w->msg, ncap);
            if (!nm) {
                w->alive = 0;
                return -1;
            }
            w->msg = nm;
            w->msg_cap = ncap;
        }
        if (plen) memcpy(w->msg + w->msg_len, pl, plen);
        w->msg_len += plen;
        if (!fin) continue;

        if (w->msg_len == 0) continue;
        w->msg[w->msg_len] = '\0';
        if (w->msg_len + 1 > cap) {
            w->msg_len = 0;
            w->alive = 0;
            return -1;
        }
        int n = (int)w->msg_len;
        memcpy(buf, w->msg, w->msg_len + 1);
        w->msg_len = 0;
        return n;
    }
}

int td_ws_alive(const td_ws *w) {
    return w ? w->alive : 0;
}

void td_ws_close(td_ws *w) {
    if (!w) return;
    if (w->alive && w->ssl) {
        (void)ws_send_frame(w, 0x8, "\x03\xe8", 2);
        SSL_shutdown(w->ssl);
        w->alive = 0;
    }
    if (w->ssl) SSL_free(w->ssl);
    if (w->ctx) SSL_CTX_free(w->ctx);
    if (w->fd >= 0) close(w->fd);
    free(w->rbuf);
    free(w->msg);
    free(w);
}
