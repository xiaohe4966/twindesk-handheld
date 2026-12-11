#include "../src/td_json.h"
#include "../src/td_proto.h"
#include "../src/td_ws.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define DEV_ID "dev-it-0001"
#define DEV_NAME "R36MAX2"

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int send_owned(td_ws *w, char *msg) {
    if (!msg) return -1;
    int r = td_ws_send_text(w, msg);
    free(msg);
    return r;
}

int main(int argc, char **argv) {
    const char *host = argc > 1 ? argv[1] : "127.0.0.1";
    int port = argc > 2 ? atoi(argv[2]) : 47890;
    const char *fp = argc > 3 && strcmp(argv[3], "-") != 0 ? argv[3] : NULL;

    char err[512];
    td_ws *w = td_ws_connect(host, port, fp, err, sizeof err);
    if (!w) {
        printf("FAIL connect: %s\n", err);
        return 1;
    }
    printf("CONNECTED fp=%s\n", td_ws_peer_fp(w));

    td_proto *p = td_proto_new(DEV_ID, DEV_NAME);
    td_proto_begin_pair(p, td_ws_peer_fp(w));
    char commit[65];
    td_proto_make_commit(p, commit);
    if (send_owned(w, td_proto_msg_pair_start(DEV_ID, DEV_NAME, commit)) != 0) {
        printf("FAIL sending pair.start\n");
        return 1;
    }

    int echoes = 0, got_welcome = 0, got_state = 0, got_pong = 0, failed = 0;
    int got_off = 0, got_allowed = 0, got_sync = 0, sent_input = 0;
    int pinged = 0;
    long long deadline = now_ms() + 20000;
    char buf[8192];

    while (now_ms() < deadline && !got_pong && !failed) {
        int n = td_ws_recv_text(w, buf, sizeof buf, 500);
        if (n < 0) {
            printf("FAIL disconnected\n");
            failed = 1;
            break;
        }
        if (n == 0) continue;

        char sas[7] = {0};
        td_proto_handle(p, buf, sas, sizeof sas);

        td_json *m = td_json_parse(buf, strlen(buf));
        const char *t = td_json_get_str(m, "t", "");

        if (strcmp(t, "pair.nonce") == 0) {
            printf("SAS %s\n", sas);
            if (td_proto_state(p) != TD_ST_NEED_CODE || sas[0] == '\0') {
                printf("FAIL no SAS code from pair.nonce\n");
                failed = 1;
            } else {
                /* 用户已核对两边数字一致：先 reveal 再 confirm。 */
                send_owned(w, td_proto_msg_pair_reveal(td_proto_my_nonce(p)));
                send_owned(w, td_proto_msg_pair_confirm());
            }
        } else if (strcmp(t, "pair.ok") == 0) {
            printf("PAIRED %s\n", td_proto_token(p));
            if (td_proto_state(p) != TD_ST_PAIRED || td_proto_token(p)[0] == '\0') {
                printf("FAIL pair.ok did not store a token\n");
                failed = 1;
            } else {
                send_owned(w, td_proto_msg_hello(DEV_ID, DEV_NAME, td_proto_token(p)));
            }
        } else if (strcmp(t, "welcome") == 0) {
            got_welcome = 1;
            printf("WELCOME\n");
            send_owned(w, td_proto_msg_hello_remote());
        } else if (strcmp(t, "pair.sync") == 0) {
            /* 电脑回报遥控开关已开：再握手一次拿最新状态。 */
            got_sync = 1;
            printf("PAIR_SYNC %s\n", buf);
            send_owned(w, td_proto_msg_hello_remote());
        } else if (strcmp(t, "remote.state") == 0) {
            got_state = 1;
            printf("REMOTE_STATE %s\n", buf);
            int allowed = td_json_get_bool(m, "allowed", 0);
            int off = td_json_get_bool(m, "off", 0);
            if (off) {
                /* 电脑没开遥控：像官方 Android 客户端那样请求它打开。 */
                got_off = 1;
                send_owned(w, td_proto_msg_pair_sync_remote(1));
            } else if (allowed && !sent_input) {
                got_allowed = 1;
                sent_input = 1;
                send_owned(w, td_proto_msg_move(-5, 12));
                send_owned(w, td_proto_msg_key("KeyA", 1));
                send_owned(w, td_proto_msg_key("KeyA", 0));
                send_owned(w, td_proto_msg_button(0, 1));
                send_owned(w, td_proto_msg_button(0, 0));
                send_owned(w, td_proto_msg_wheel(0, 3));
            }
        } else if (strcmp(t, "echo.remote") == 0) {
            echoes++;
            printf("ECHO %d %s\n", echoes, buf);
            if (echoes >= 6 && !pinged) {
                pinged = 1;
                int ts = (int)(now_ms() & 0x7fffffff);
                send_owned(w, td_proto_msg_ping(ts));
                td_proto_note_ping_sent(p);
            }
        } else if (strcmp(t, "pong") == 0) {
            got_pong = 1;
            printf("PONG rtt=%dms\n", td_proto_rtt_ms(p));
        } else if (strcmp(t, "error") == 0) {
            printf("FAIL server error: %s\n", buf);
            failed = 1;
        }

        td_json_free(m);
    }

    int pass = !failed && got_welcome && got_state && got_off && got_sync && got_allowed &&
               echoes >= 6 && got_pong;
    printf(pass ? "INTEGRATION PASS\n" : "INTEGRATION FAIL\n");

    td_ws_close(w);
    td_proto_free(p);
    return pass ? 0 : 1;
}
