#include "../src/td_proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } else { printf("ok: %s\n", msg); } } while (0)

static int has(const char *s, const char *sub) { return s && strstr(s, sub) != NULL; }

static char cb_type[32];
static void on_cb(void *ud, const char *type, const char *text) {
    (void)ud; (void)text;
    snprintf(cb_type, sizeof cb_type, "%s", type);
}

#define FP "c116ba42140197704cbb563d3282ff218751c1a2ad3ebd3a9785c6ef7df89271"
#define NW "00112233445566778899aabbccddeeff"
#define NM "ffeeddccbbaa99887766554433221100"

int main(void) {
    /* SAS 码必须与官方实现一致（值由 tools/gen_vectors.js 生成）。 */
    {
        char code[7];
        td_proto_sas_code(FP, NW, NM, code);
        CHECK(strcmp(code, "811454") == 0, "SAS code equals official value");

        td_proto_sas_code("0000000000000000000000000000000000000000000000000000000000000000",
                          "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
                          "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb", code);
        CHECK(strcmp(code, "426293") == 0, "SAS code variant 1 (all 00/aa/bb)");

        td_proto_sas_code("ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff",
                          "01010101010101010101010101010101",
                          "fefefefefefefefefefefefefefefefe", code);
        CHECK(strcmp(code, "233548") == 0, "SAS code variant 2 (all ff/01/fe)");

        td_proto_sas_code("zz", NW, NM, code);
        CHECK(code[0] == '\0', "SAS rejects non-hex fingerprint");
        td_proto_sas_code(FP, "00", NM, code);
        CHECK(code[0] == '\0', "SAS rejects short nonce");
    }

    /* 消息构造。 */
    {
        char *m = td_proto_msg_move(-5, 12);
        CHECK(has(m, "\"t\":\"remote.mm\"") && has(m, "\"dx\":-5") && has(m, "\"dy\":12"), "move message");
        free(m);
    }
    {
        char *m = td_proto_msg_key("KeyA", 1);
        CHECK(has(m, "\"t\":\"remote.kd\"") && has(m, "\"code\":\"KeyA\""), "key down message");
        free(m);
        m = td_proto_msg_key("KeyA", 0);
        CHECK(has(m, "\"t\":\"remote.ku\""), "key up message");
        free(m);
    }
    {
        char *m = td_proto_msg_button(0, 1);
        CHECK(has(m, "\"t\":\"remote.md\"") && has(m, "\"b\":0"), "button down uses P.BUTTON.LEFT=0");
        free(m);
        m = td_proto_msg_button(1, 0);
        CHECK(has(m, "\"t\":\"remote.mu\"") && has(m, "\"b\":1"), "button up uses P.BUTTON.RIGHT=1");
        free(m);
    }
    {
        char *m = td_proto_msg_wheel(0, 3);
        CHECK(has(m, "\"t\":\"remote.wh\"") && has(m, "\"dy\":3"), "wheel message");
        free(m);
        m = td_proto_msg_release();
        CHECK(has(m, "\"t\":\"remote.release\""), "release message");
        free(m);
        m = td_proto_msg_hello_remote();
        CHECK(has(m, "\"t\":\"remote.hello\""), "remote.hello message");
        free(m);
    }
    {
        char *m = td_proto_msg_pair_start("dev-1", "R36MAX2", "abc123");
        CHECK(has(m, "\"t\":\"pair.start\"") && has(m, "\"os\":\"android\"") && has(m, "\"v\":1"), "pair.start message");
        free(m);
        m = td_proto_msg_pair_reveal(NW);
        CHECK(has(m, "\"t\":\"pair.reveal\"") && has(m, "\"nonce\":\"" NW "\""), "pair.reveal message");
        free(m);
        m = td_proto_msg_pair_confirm();
        CHECK(has(m, "\"t\":\"pair.confirm\""), "pair.confirm message");
        free(m);
    }
    {
        char *m = td_proto_msg_hello("dev-1", "R36MAX2", "tok");
        CHECK(has(m, "\"t\":\"hello\"") && has(m, "\"os\":\"android\"") && has(m, "\"token\":\"tok\""), "hello message");
        free(m);
    }
    {
        char *m = td_proto_msg_pair_sync_remote(1);
        CHECK(has(m, "\"t\":\"pair.sync\"") && has(m, "\"feature\":\"remote\"") &&
              has(m, "\"dir\":\"out\"") && has(m, "\"on\":1"),
              "pair.sync asks the computer to turn Remote on");
        free(m);
    }
    {
        char *m = td_proto_msg_ping(12345);
        CHECK(has(m, "\"t\":\"ping\"") && has(m, "\"ts\":12345"), "ping message");
        free(m);
        m = td_proto_msg_pong(12345);
        CHECK(has(m, "\"t\":\"pong\"") && has(m, "\"ts\":12345"), "pong message");
        free(m);
    }

    /* 配对流程：pair.nonce → 算出 SAS → pair.ok → hello → welcome。 */
    {
        td_proto *p = td_proto_new("dev-1", "R36MAX2");
        CHECK(td_proto_state(p) == TD_ST_IDLE, "starts idle");
        CHECK(strcmp(td_proto_my_nonce(p), "") == 0, "no nonce before begin_pair");

        td_proto_begin_pair(p, FP);
        CHECK(td_proto_state(p) == TD_ST_PAIRING, "begin_pair -> PAIRING");
        CHECK(strlen(td_proto_my_nonce(p)) == 32, "begin_pair makes 32-hex nonce");

        /* 随机 nonce 换成固定值，才能对黄金向量。 */
        td_proto_set_test_nonce(p, NW, FP);
        char commit[65];
        td_proto_make_commit(p, commit);
        CHECK(strcmp(commit, "a8faed6abbf35c12a4b26e40f6feb19d736d90045c83b9f9a31f638d323e6811") == 0,
              "commit equals sha256(nw)");

        char code[7] = {0};
        int got = td_proto_handle(p, "{\"t\":\"pair.nonce\",\"nonce\":\"" NM "\",\"os\":\"mac\"}", code, sizeof code);
        CHECK(got == 1 && strcmp(code, "811454") == 0, "pair.nonce yields official SAS code");
        CHECK(td_proto_state(p) == TD_ST_NEED_CODE, "pair.nonce -> NEED_CODE");
        CHECK(strcmp(td_proto_sas(p), "811454") == 0, "SAS getter returns code");

        td_proto_handle(p, "{\"t\":\"pair.ok\",\"token\":\"deadbeef\",\"macId\":\"mac-9\",\"macName\":\"wkMac-mini\",\"os\":\"mac\"}", NULL, 0);
        CHECK(td_proto_state(p) == TD_ST_PAIRED, "pair.ok -> PAIRED");
        CHECK(strcmp(td_proto_token(p), "deadbeef") == 0, "pair.ok stores token");
        CHECK(strcmp(td_proto_peer_id(p), "mac-9") == 0, "pair.ok stores macId");
        CHECK(strcmp(td_proto_peer_name(p), "wkMac-mini") == 0, "pair.ok stores macName");

        td_proto_handle(p, "{\"t\":\"welcome\",\"v\":1,\"macId\":\"mac-9\",\"macName\":\"wkMac-mini\",\"os\":\"mac\"}", NULL, 0);
        CHECK(td_proto_state(p) == TD_ST_READY, "welcome -> READY");
        CHECK(strcmp(td_proto_peer_name(p), "wkMac-mini") == 0, "welcome stores macName");

        td_proto_handle(p, "{\"t\":\"error\",\"code\":\"bad_token\",\"message\":\"Not paired with this Mac\"}", NULL, 0);
        CHECK(td_proto_state(p) == TD_ST_ERROR, "error -> ERROR");
        CHECK(strcmp(td_proto_last_error_code(p), "bad_token") == 0, "error code kept");

        td_proto_free(p);
    }

    /* ping 必须进待回队列，pong 记录 RTT。 */
    {
        td_proto *p = td_proto_new("dev-1", "R36MAX2");
        int ts = 0;
        CHECK(td_proto_take_pong(p, &ts) == 0, "no pong pending initially");
        td_proto_handle(p, "{\"t\":\"ping\",\"ts\":777}", NULL, 0);
        CHECK(td_proto_take_pong(p, &ts) == 1 && ts == 777, "ping queues a pong with same ts");
        CHECK(td_proto_take_pong(p, &ts) == 0, "pong queue drains");

        td_proto_note_ping_sent(p);
        td_proto_handle(p, "{\"t\":\"pong\",\"ts\":1}", NULL, 0);
        CHECK(td_proto_rtt_ms(p) >= 0, "pong records rtt");

        /* 未知/quiet 消息不应打断状态。 */
        td_proto_handle(p, "{\"t\":\"idle\",\"on\":true}", NULL, 0);
        CHECK(td_proto_state(p) == TD_ST_IDLE, "idle message ignored");
        td_proto_handle(p, "not json", NULL, 0);
        CHECK(td_proto_state(p) == TD_ST_IDLE, "malformed message ignored");

        /* 电脑回报遥控开关已打开。 */
        td_proto_set_cb(p, on_cb, NULL);
        cb_type[0] = '\0';
        td_proto_handle(p, "{\"t\":\"pair.sync\",\"feature\":\"remote\",\"dir\":\"in\",\"on\":true}", NULL, 0);
        CHECK(strcmp(cb_type, "remote_enabled") == 0, "pair.sync remote on -> remote_enabled");
        cb_type[0] = '\0';
        td_proto_handle(p, "{\"t\":\"pair.sync\",\"feature\":\"clipboard\",\"dir\":\"out\",\"on\":true}", NULL, 0);
        CHECK(cb_type[0] == '\0', "pair.sync of another feature is ignored");
        td_proto_set_cb(p, NULL, NULL);

        td_proto_free(p);
    }

    /* 免配对恢复 + 发现结果解析（无 socket 时安全返回 NULL）。 */
    {
        td_proto *p = td_proto_new("dev-1", "R36MAX2");
        td_proto_restore(p, "192.168.2.10", 47800, FP, "tok123", "mac-9", "wkMac-mini");
        CHECK(td_proto_state(p) == TD_ST_PAIRED, "restore with token -> PAIRED");
        CHECK(strcmp(td_proto_token(p), "tok123") == 0, "restore keeps token");
        CHECK(strcmp(td_proto_peer_ip(p), "192.168.2.10") == 0, "restore keeps ip");
        CHECK(td_proto_peer_port(p) == 47800, "restore keeps port");

        char out[256];
        CHECK(td_proto_discover_next(p, out, sizeof out) == NULL, "discover_next without sockets returns NULL");
        td_proto_discover_probe(p);
        td_proto_free(p);
    }

    printf(failures ? "\n%d FAILURES\n" : "\nALL PASS\n", failures);
    return failures ? 1 : 0;
}
