# TwinDesk 掌机端（r36max2）实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 让 R36MAX2 掌机（EmuELEC 4.7 / aarch64）作为遥控器连上 Mac 上运行的 TwinDesk 桌面版，用摇杆移动 Mac 指针、把掌机按键注入成键盘/鼠标按键。

**Architecture:** 一个 C 程序 `tdh`，分三层：协议层（JSON 消息 + TLS/WebSocket + 配对握手）、输入层（evdev 读摇杆与按键）、UI 层（SDL2 全屏）。协议层只发 JSON 文本帧，走桌面 peer 协议 TCP 47800（WSS）。输入层与协议层之间用回调解耦：输入层产生「指针增量」和「按键事件」，主循环翻译成 `remote.mm` / `remote.kd` / `remote.ku` / `remote.md` / `remote.mu` 发出去。

**Tech Stack:** C11 / SDL2 / OpenSSL 1.1.1（静态链接）/ Linux evdev / Docker arm64 交叉编译 / DarkOS Finder HTTP API 部署

**Spec:** `docs/superpowers/specs/2026-12-10-twindesk-handheld-design.md`

---

## Global Constraints

这些是全项目约束，每个任务都隐含包含：

- **目标机**：R36MAX2 掌机，EmuELEC 4.7-Nexus，`LIBREELEC_ARCH=OdroidGoAdvance.aarch64`，RK3566，1024x600，root 权限。
- **源码位置**：`/Volumes/macHe/AI_TOOL/Qoder/.work/twindesk-handheld/`（git 仓库，主分支 `main`）。
- **语言**：C11，GCC 9.4（容器内），`-std=gnu11 -O2 -Wall -Wextra`。
- **TLS 库**：**OpenSSL**，静态链接。**禁止用 mbedTLS**——实测 mbedTLS 2.16.4 与 Node 22 的 TLS 握手失败（`mbedtls_ssl_handshake` 返回 -28928，对端发 fatal alert）；OpenSSL 1.1.1 静态链接实测与真实 TwinDesk 握手成功。
- **静态链接命令行**（实测可用）：
  ```
  -Wl,-Bstatic -lssl -lcrypto -Wl,-Bdynamic -lpthread -ldl
  ```
  （`-lpthread -ldl` 必须在 `-Wl,-Bdynamic` 之后，否则会撞 `__dlerror` / `pthread_once` 未定义。）
- **协议常量**（来自 `shared/protocol.js`，不得改）：
  - `PORT = 47800`（WSS 控制通道），`DISCOVERY_PORT = 47801`（UDP 发现）。
  - `PROTOCOL_VERSION = 1`。
  - `P.OS = { MAC:'mac', WIN:'win', LINUX:'linux', ANDROID:'android', IOS:'ios' }`。
  - `P.BUTTON = { LEFT:0, RIGHT:1, MIDDLE:2, BACK:3, FORWARD:4 }`（**0 起的左键**）。
  - `SAS_LABEL = 'macshare-sas-v1'`。
- **本端上报身份**：`os` 必须是 `'android'`。Mac 端的 `shared/phone-remote.js:26` 有硬门禁 `P.isPhoneOs(ctx.os)`，只认 android/ios；官方浏览器遥控同样伪装成 android（`shared/web/webhub.js:834`）。`name` 用 `"R36MAX2"`。
- **证书指纹语义**：`fp = sha256(对端 DER 编码证书)` 的小写 hex。已实测与 Node 的 `X509Certificate.fingerprint256` 经 `normFingerprint()` 后完全一致（`0c0875ec...`）。OpenSSL 侧用 `X509_digest(cert, EVP_sha256(), ...)`。
- **WebSocket**：客户端发出的帧**必须掩码**（RFC 6455）。`ws` 库在 Node 端会自动处理；C 端手写掩码。
- **保活（不照做就会掉线）**：Mac 端 `mac/server.js` 的 `_liveness()` **每秒发一次 `ping`**，并且在 `now - rx > TIMEOUT_MS`（**8000ms**）时 `ws.terminate()` 直接掐断会话。所以掌机端必须：
  1. 收到 `{"t":"ping","ts":N}` 时回 `{"t":"pong","ts":N}`（`ts` 原样带回）。
  2. 自己**每 1 秒发一次 `ping`**（`P.PING_MS = 1000`），否则 8 秒后被踢。
  3. 忽略收到的 `{"t":"idle","on":bool}`（quiet link 协商，可不回应）。
  - 判定依据：`shared/protocol.js:26-27`（`PING_MS: 1000`、`TIMEOUT_MS: 8000`）、`mac/server.js:213-232`、`shared/quiet.js:tickInner()`。
- **协议版本**：`P.PROTOCOL_VERSION = 1`，`hello` 与 `pair.start` 都要带 `v: 1`，否则被拒（`bad_message` / `version_mismatch`）。
- **SAS 码算法**（`shared/protocol.js:607`，必须逐字节一致）：
  ```
  h = sha256( "macshare-sas-v1"(15 字节) || fp32 || nw || nm )   // 全部按字节拼接，共 79 字节
  code = (be_uint32(h[0..3]) % 1000000) 补齐 6 位
  ```
  其中 `fp` 是对端证书指纹的 **32 字节原文**（不是 hex 字符串），`nw` 是本端 nonce 字节，`nm` 是对端 nonce 字节。
  **拼接偏移必须是 0 / 15 / 47 / 63，标签长度是 15 不是 16**（`macshare-sas-v1` 是 15 个字符，写成 16 会多拷一个 `'\0'`，算出的码永远对不上且不报错——这是本项目实测踩过的坑）。
  **已验证**：C 实现对 `fp=c116ba42...`、`nw=00112233...`、`nm=ffeeddcc...` 输出 **811454**，与官方 `P.sasCode()` 一致。
- **commit 算法**：`commit = sha256(nw 字节)` 的小写 hex（64 字符）。
- **配对 nonce**：`nw` = 16 字节随机；`nm` = Mac 发的 16 字节随机（hex 字符串形式，32 字符）。
- **按键 code 格式**：DOM `KeyboardEvent.code`，且必须匹配 `/^[A-Za-z0-9]{1,32}$/`（`shared/phone-remote.js:29`）。只允许字母和数字，所以 `ShiftLeft`/`ControlLeft`/`ArrowUp`/`Escape`/`Enter`/`Tab`/`Space`/`KeyA` 等合法，**不要用带连字符或下划线的名字**。
- **Mac 端前置开关**（用户需手动开，程序无法代劳）：
  1. TwinDesk › **Remote** 页的开关（`mac/store.js:102` `remote: { allow: false }` 默认关闭）。不开则 `remote.state.allowed=false`，`why` 为 "Remote is off on this computer: turn it on in TwinDesk's Remote page there"。
  2. 系统 › 隐私与安全性 › 辅助功能：授权 TwinDesk（`mac-helper/.../main.swift:244` 检查 `AXIsProcessTrusted()`）。
  3. Mac 鼠标不能被别的设备接管（`kvm.mode` 必须是 `'home'`）。
- **部署通道**：掌机**没有执行接口，SSH 未开**，只有 DarkOS Finder 的 8080 HTTP API 可用。程序只能由用户在 PORTS 菜单点启动。沿用既有 `deploy_to_handheld.py` 模式。
- **掌机网络**：`192.168.2.50:8080`（DarkOS Finder）。Mac 与掌机同网段。
- **背光**：`/sys/class/backlight/backlight/brightness`（max=255）。
- **输入设备**：读 `/dev/input/event0`（gamepad，js0）。原始 evdev，**不用 SDL 手柄映射**（掌机 SDL 手柄映射不全，这是既有 `jooanview` 的既定做法）。
- **evdev 按键码**（`linux/input-event-codes.h`）：
  `BTN_SOUTH=0x130, BTN_EAST=0x131, BTN_NORTH=0x133, BTN_WEST=0x134, BTN_TL=0x136, BTN_TR=0x137, BTN_TL2=0x138, BTN_TR2=0x139, BTN_SELECT=0x13a, BTN_START=0x13b, BTN_MODE=0x13c, BTN_DPAD_UP=0x220, BTN_DPAD_DOWN=0x221, BTN_DPAD_LEFT=0x222, BTN_DPAD_RIGHT=0x223`。
- **构建镜像**：`jooanview-base:arm64`（已在本地）。装 OpenSSL 需先 `apt-get update && dpkg --configure -a`（基础镜像的 dpkg 状态是脏的，会报 "dpkg was interrupted"）。
- **许可**：TwinDesk 是 GPL-3.0。本项目是**独立实现的协议客户端**，不复制其源码，但需在 README 注明「协议兼容 InukaAsith/TwinDesk (GPL-3.0)」。

---

## 文件结构

```
twindesk-handheld/
├── Makefile                     # 宿主(Mac)测试构建 + 容器交叉编译
├── README.md                    # 中文使用说明（Mac 端要开哪些开关、掌机怎么用）
├── src/
│   ├── td_json.h / td_json.c    # 极简 JSON：解析 + 构造
│   ├── td_crypto.h / .c         # sha256、hex 编解码、随机数、base64
│   ├── td_ws.h / .c             # TLS + WebSocket 客户端（OpenSSL）
│   ├── td_proto.h / .c          # TwinDesk 消息层：配对、登录、remote.* 构造
│   ├── td_input.h / .c          # evdev 读取：轴值 + 按键
│   ├── td_ui.h / .c             # SDL2 全屏界面
│   └── tdh_main.c               # 组装：事件循环、主循环
├── test/
│   ├── test_json.c              # JSON 解析/构造
│   ├── test_crypto.c            # sha256 向量、hex、SAS 码与官方实现对齐
│   └── test_proto.c             # 消息构造与握手状态机
├── tools/
│   ├── gen_vectors.js           # 用官方 protocol.js 生成黄金向量
│   └── mock_host.js             # 本地假主机：WebSocket 服务端，模拟配对与遥控
├── deploy/
│   ├── build.sh                 # Docker arm64 交叉编译
│   ├── deploy_to_handheld.py    # 经 DarkOS Finder 上传
│   └── tdh.sh                   # 掌机启动脚本
└── docs/superpowers/
    ├── specs/2026-12-10-twindesk-handheld-design.md
    └── plans/2026-12-10-twindesk-handheld.md
```

**分层原则**：`td_json`/`td_crypto` 不认识网络；`td_ws` 不认识 TwinDesk；`td_proto` 不认识 evdev 或 SDL；`td_input` 不认识协议；`td_ui` 不认识协议。依赖方向单向向下。

---

### Task 1: 骨架 + 构建系统 + 黄金向量生成

**Files:**
- Create: `Makefile`
- Create: `src/td_crypto.h`, `src/td_crypto.c`
- Create: `src/td_json.h`, `src/td_json.c`
- Create: `test/test_crypto.c`, `test/test_json.c`
- Create: `tools/gen_vectors.js`
- Create: `test/vectors.json`（生成物，提交进仓库）

**Interfaces:**
- Produces:
  - `td_sha256(const uint8_t *data, size_t len, uint8_t out[32])`
  - `td_sha256_hex(const uint8_t *data, size_t len, char out[65])` — 小写 hex
  - `td_hex_decode(const char *hex, uint8_t *out, size_t out_cap, size_t *out_len)` — 返回 0 成功
  - `td_hex_encode(const uint8_t *in, size_t len, char *out)` — 小写
  - `td_random(uint8_t *out, size_t len)`
  - `td_base64_encode(const uint8_t *in, size_t len, char *out, size_t out_cap)` — 返回 0 成功，-1 失败（容量不足时不会写超出 `out_cap`；`out` 至少要 `4*((len+2)/3)+1` 字节）
  - `td_json_value` 解析树 + `td_json_parse(const char *text, size_t len)` / `td_json_free()` / `td_json_get(obj, "key")` / `td_json_get_str()` / `td_json_get_int()` / `td_json_obj_new()` / `td_json_obj_set_str()` / `td_json_obj_set_int()` / `td_json_obj_set_bool()` / `td_json_obj_to_string()`

**依赖参考：** 官方 `shared/protocol.js` 已下载到 `/Volumes/macHe/AI_TOOL/Qoder/.work/td/shared_protocol.js`（用 `P.sasCode` / `P.commitOf` / `P.randomHex` 生成向量）。**该目录只是参考资料，不要拷进本仓库。**

- [ ] **Step 1: 建目录并初始化 git**

```bash
cd /Volumes/macHe/AI_TOOL/Qoder/.work/twindesk-handheld
mkdir -p src test tools deploy
git checkout -b feature/handheld-remote 2>/dev/null || git branch feature/handheld-remote
git status
```

- [ ] **Step 2: 写黄金向量生成脚本**

`tools/gen_vectors.js`：

```javascript
// 用官方 TwinDesk 实现生成黄金向量，确保 C 端算法逐字节一致。
// 用法: node tools/gen_vectors.js <官方 shared/protocol.js 路径> > test/vectors.json
const fs = require('fs');
const P = require(process.argv[2]);

const fpHex = 'c116ba42140197704cbb563d3282ff218751c1a2ad3ebd3a9785c6ef7df89271';
const nw = '00112233445566778899aabbccddeeff';
const nm = 'ffeeddccbbaa99887766554433221100';

const out = {
  sha256: {
    empty: require('crypto').createHash('sha256').update('').digest('hex'),
    abc: require('crypto').createHash('sha256').update('abc').digest('hex'),
    // 长输入，跨块边界
    long: require('crypto').createHash('sha256').update('a'.repeat(1000)).digest('hex')
  },
  commit: P.commitOf(nw),
  sas: P.sasCode(fpHex, nw, nm),
  // 更多 SAS 组合
  sas_more: [
    P.sasCode('00'.repeat(32), 'aa'.repeat(16), 'bb'.repeat(16)),
    P.sasCode('ff'.repeat(32), '01'.repeat(16), 'fe'.repeat(16))
  ],
  nonce_example: nm
};
process.stdout.write(JSON.stringify(out, null, 2) + '\n');
```

- [ ] **Step 3: 生成向量并确认官方实现可用**

```bash
cd /Volumes/macHe/AI_TOOL/Qoder/.work/twindesk-handheld
node tools/gen_vectors.js /Volumes/macHe/AI_TOOL/Qoder/.work/td/shared_protocol.js > test/vectors.json
cat test/vectors.json
```

预期输出（**已实测，用官方 `shared/protocol.js` 跑出来的真实值**）：

```json
{
  "sha256": {
    "empty": "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
    "abc": "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
    "long": "41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3"
  },
  "commit": "a8faed6abbf35c12a4b26e40f6feb19d736d90045c83b9f9a31f638d323e6811",
  "sas": "811454",
  "sas_more": ["426293", "233548"],
  "nonce_example": "ffeeddccbbaa99887766554433221100"
}
```

**这些值必须与脚本实际输出一致**（上面就是实测值）。若重新生成后不同，以脚本输出为准——但**绝不能手写**，必须来自官方实现。

- [ ] **Step 4: 写 `src/td_crypto.h`**

```c
#ifndef TD_CRYPTO_H
#define TD_CRYPTO_H

#include <stddef.h>
#include <stdint.h>

void td_sha256(const uint8_t *data, size_t len, uint8_t out[32]);
void td_sha256_hex(const uint8_t *data, size_t len, char out[65]);
void td_hex_encode(const uint8_t *in, size_t len, char *out);
int  td_hex_decode(const char *hex, uint8_t *out, size_t out_cap, size_t *out_len);
void td_random(uint8_t *out, size_t len);
int  td_base64_encode(const uint8_t *in, size_t len, char *out, size_t out_cap);

#endif
```

- [ ] **Step 5: 写 `src/td_crypto.c`**

用 OpenSSL 的 EVP 接口（`EVP_Digest` / `EVP_sha256`、`RAND_bytes`、`EVP_EncodeBlock`）。

```c
#include "td_crypto.h"

#include <openssl/evp.h>
#include <openssl/rand.h>
#include <stdio.h>
#include <string.h>

void td_sha256(const uint8_t *data, size_t len, uint8_t out[32]) {
    unsigned int n = 0;
    EVP_Digest(data, len, out, &n, EVP_sha256(), NULL);
}

void td_sha256_hex(const uint8_t *data, size_t len, char out[65]) {
    uint8_t d[32];
    td_sha256(data, len, d);
    td_hex_encode(d, 32, out);
}

void td_hex_encode(const uint8_t *in, size_t len, char *out) {
    static const char *hex = "0123456789abcdef";
    for (size_t i = 0; i < len; i++) {
        out[i * 2] = hex[in[i] >> 4];
        out[i * 2 + 1] = hex[in[i] & 0x0f];
    }
    out[len * 2] = '\0';
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int td_hex_decode(const char *hex, uint8_t *out, size_t out_cap, size_t *out_len) {
    size_t n = strlen(hex);
    if (n % 2) return -1;
    if (n / 2 > out_cap) return -1;
    for (size_t i = 0; i < n; i += 2) {
        int hi = hex_nibble(hex[i]), lo = hex_nibble(hex[i + 1]);
        if (hi < 0 || lo < 0) return -1;
        out[i / 2] = (uint8_t)((hi << 4) | lo);
    }
    if (out_len) *out_len = n / 2;
    return 0;
}

void td_random(uint8_t *out, size_t len) {
    RAND_bytes(out, (int)len);
}

int td_base64_encode(const uint8_t *in, size_t len, char *out, size_t out_cap) {
    /* EVP_EncodeBlock 没有容量参数，容量检查必须发生在调用之前。 */
    size_t need = 4 * ((len + 2) / 3) + 1;
    if (!out || out_cap < need) { if (out && out_cap) out[0] = '\0'; return -1; }
    int n = EVP_EncodeBlock((unsigned char *)out, in, (int)len);
    if (n < 0 || (size_t)n + 1 > out_cap) { if (out_cap) out[0] = '\0'; return -1; }
    out[n] = '\0';
    return 0;
}
```

- [ ] **Step 6: 写 `test/test_crypto.c`**

测试读 `test/vectors.json` 做断言。用简单手写解析（只取需要的字段），不要引入 JSON 库（td_json 还没写）。

```c
#include "../src/td_crypto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } else { printf("ok: %s\n", msg); } } while (0)

static void read_file(const char *path, char *out, size_t cap) {
    FILE *f = fopen(path, "rb");
    if (!f) { printf("cannot open %s\n", path); exit(2); }
    size_t n = fread(out, 1, cap - 1, f);
    out[n] = '\0';
    fclose(f);
}

/* 从 vectors.json 里抠出 "key": "value" 的值（值是纯 hex 字符串，无嵌套）。 */
static int grab(const char *json, const char *key, char *out, size_t cap) {
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\":", key);
    const char *p = strstr(json, pat);
    if (!p) return -1;
    p += strlen(pat);
    while (*p == ' ') p++;
    if (*p != '"') return -1;
    p++;
    size_t i = 0;
    while (*p && *p != '"' && i < cap - 1) out[i++] = *p++;
    out[i] = '\0';
    return 0;
}

int main(void) {
    char json[16384];
    read_file("test/vectors.json", json, sizeof json);

    char want[128], got[128];

    grab(json, "empty", want, sizeof want);
    td_sha256_hex((const uint8_t *)"", 0, got);
    CHECK(strcmp(want, got) == 0, "sha256 of empty string");

    grab(json, "abc", want, sizeof want);
    td_sha256_hex((const uint8_t *)"abc", 3, got);
    CHECK(strcmp(want, got) == 0, "sha256 of abc");

    char big[1001];
    memset(big, 'a', 1000);
    grab(json, "long", want, sizeof want);
    td_sha256_hex((const uint8_t *)big, 1000, got);
    CHECK(strcmp(want, got) == 0, "sha256 of 1000 a's (multi-block)");

    /* commit = sha256(nw bytes) hex */
    grab(json, "commit", want, sizeof want);
    {
        uint8_t nw[16];
        char nwhex[33];
        grab(json, "nonce_example", nwhex, sizeof nwhex);
        /* nonce_example 是 nm；nw 用 gen_vectors.js 里同样的常量 */
        const char *nwhex = "00112233445566778899aabbccddeeff";
        td_hex_decode(nwhex, nw, sizeof nw, NULL);
        td_sha256_hex(nw, 16, got);
        CHECK(strcmp(want, got) == 0, "commit == sha256(nw) hex");
    }

    /* SAS 码：sha256("macshare-sas-v1"(15 字节) || fp32 || nw16 || nm16) = 79 字节 */
    {
        const char *fphex = "c116ba42140197704cbb563d3282ff218751c1a2ad3ebd3a9785c6ef7df89271";
        const char *nwhex = "00112233445566778899aabbccddeeff";
        const char *nmhex = "ffeeddccbbaa99887766554433221100";
        uint8_t fp[32], nw[16], nm[16], buf[79];
        td_hex_decode(fphex, fp, sizeof fp, NULL);
        td_hex_decode(nwhex, nw, sizeof nw, NULL);
        td_hex_decode(nmhex, nm, sizeof nm, NULL);
        memcpy(buf, "macshare-sas-v1", 15);
        memcpy(buf + 15, fp, 32);
        memcpy(buf + 47, nw, 16);
        memcpy(buf + 63, nm, 16);
        uint8_t h[32];
        td_sha256(buf, 79, h);
        uint32_t v = ((uint32_t)h[0] << 24) | ((uint32_t)h[1] << 16) | ((uint32_t)h[2] << 8) | h[3];
        snprintf(got, sizeof got, "%06u", (unsigned)(v % 1000000u));
        grab(json, "sas", want, sizeof want);
        CHECK(strcmp(want, got) == 0, "SAS code matches official implementation");
    }

    /* hex 编解码往返 */
    {
        uint8_t raw[4] = {0xde, 0xad, 0xbe, 0xef};
        char hex[16];
        td_hex_encode(raw, 4, hex);
        CHECK(strcmp(hex, "deadbeef") == 0, "hex encode");
        uint8_t back[4];
        size_t n = 0;
        CHECK(td_hex_decode("deadbeef", back, sizeof back, &n) == 0 && n == 4 && memcmp(raw, back, 4) == 0, "hex decode roundtrip");
        CHECK(td_hex_decode("deadbee", back, sizeof back, &n) != 0, "hex decode rejects odd length");
        CHECK(td_hex_decode("deadbeeg", back, sizeof back, &n) != 0, "hex decode rejects non-hex");
    }

    printf(failures ? "\n%d FAILURES\n" : "\nALL PASS\n", failures);
    return failures ? 1 : 0;
}
```

- [ ] **Step 7: 写 `src/td_json.h` 和 `src/td_json.c`**

只需要支持：对象、数组、字符串、数字、true/false/null。解析后能按键取字符串/数字/布尔。

```c
#ifndef TD_JSON_H
#define TD_JSON_H

#include <stddef.h>
#include <stdint.h>

typedef enum { TD_JSON_NULL, TD_JSON_BOOL, TD_JSON_NUM, TD_JSON_STR, TD_JSON_ARR, TD_JSON_OBJ } td_json_type;

typedef struct td_json td_json;

td_json *td_json_parse(const char *text, size_t len);
void td_json_free(td_json *v);

td_json *td_json_get(const td_json *obj, const char *key);
const char *td_json_get_str(const td_json *obj, const char *key, const char *fallback);
int td_json_get_int(const td_json *obj, const char *key, int fallback);
int td_json_get_bool(const td_json *obj, const char *key, int fallback);

/* 构造（只做对象，够用） */
td_json *td_json_obj_new(void);
void td_json_obj_set_str(td_json *obj, const char *key, const char *val);
void td_json_obj_set_int(td_json *obj, const char *key, int val);
void td_json_obj_set_bool(td_json *obj, const char *key, int val);
void td_json_obj_set_raw(td_json *obj, const char *key, const char *raw_json);
char *td_json_obj_to_string(const td_json *obj);   /* 调用者 free() */
void td_json_free_string(char *s);

#endif
```

`td_json.c` 实现要点：
- 递归下降解析器，字符串里处理 `\"` `\\` `\/` `\b` `\f` `\n` `\r` `\t` `\uXXXX`（转 UTF-8）。
- 数字用 `strtod`。
- `td_json_obj_to_string` 产出紧凑 JSON，字符串值要转义 `"` `\` 和控制字符。
- 内存用 `malloc`/`free`，`td_json_free` 递归释放。

- [ ] **Step 8: 写 `test/test_json.c`**

```c
#include "../src/td_json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } else { printf("ok: %s\n", msg); } } while (0)

int main(void) {
    const char *src = "{\"t\":\"hello\",\"v\":1,\"os\":\"android\",\"ok\":true,\"n\":null,\"a\":[1,2,{\"x\":\"y\"}],\"s\":\"a\\\"b\\\\c\\nd\"}";
    td_json *v = td_json_parse(src, strlen(src));
    CHECK(v != NULL, "parse object");
    CHECK(td_json_get_str(v, "t", "") && strcmp(td_json_get_str(v, "t", ""), "hello") == 0, "get string t");
    CHECK(td_json_get_int(v, "v", -1) == 1, "get int v");
    CHECK(strcmp(td_json_get_str(v, "os", ""), "android") == 0, "get string os");
    CHECK(td_json_get_bool(v, "ok", 0) == 1, "get bool ok");
    CHECK(td_json_get_str(v, "missing", "d") && strcmp(td_json_get_str(v, "missing", "d"), "d") == 0, "missing key falls back");
    CHECK(td_json_get_int(v, "missing", 42) == 42, "missing int falls back");
    const char *s = td_json_get_str(v, "s", "");
    CHECK(strcmp(s, "a\"b\\c\nd") == 0, "string escapes decoded");
    td_json_free(v);

    td_json *bad = td_json_parse("{\"a\":}", 5);
    CHECK(bad == NULL, "reject malformed json");

    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", "remote.mm");
    td_json_obj_set_int(o, "dx", -5);
    td_json_obj_set_int(o, "dy", 12);
    char *s2 = td_json_obj_to_string(o);
    CHECK(s2 && strstr(s2, "\"t\":\"remote.mm\"") != NULL, "built json has t");
    CHECK(s2 && strstr(s2, "\"dx\":-5") != NULL, "built json has negative int");
    td_json_free_string(s2);
    td_json_free(o);

    printf(failures ? "\n%d FAILURES\n" : "\nALL PASS\n", failures);
    return failures ? 1 : 0;
}
```

- [ ] **Step 9: 写 Makefile**

```makefile
# TwinDesk 掌机端。宿主(Mac)测试用 brew 的 OpenSSL；交叉编译走 Docker（deploy/build.sh）。
CC      ?= cc
CFLAGS  ?= -std=gnu11 -O2 -Wall -Wextra
OPENSSL_CFLAGS := $(shell brew --prefix openssl 2>/dev/null)/include
OPENSSL_LIBS   := $(shell brew --prefix openssl 2>/dev/null)/lib

# 头文件只作为**依赖**（变更时触发重新编译），不会被链接进二进制。
CORE_HDR := $(wildcard src/*.h)

# 测试清单必须从**源文件**推导，而不是从已存在的二进制推导：
#   - 用二进制推导时，全新 clone / make clean 之后列表为空，for 循环不执行，
#     `make test` 会“跑 0 个测试却退出 0”；而且新增 test/test_*.c 不会被自动构建。
#   - 从源文件推导后，新增的 test/test_*.c 会被自动纳入并自动编译，
#     不需要改 `test:` 目标。
TEST_SRC  := $(wildcard test/test_*.c)
TEST_BINS := $(TEST_SRC:%.c=%)

# 每个测试各自需要链接的核心源文件（**逐个显式列出**）。
# 绝不能把 src/*.c 全部链接进每个测试二进制：后续任务新增的
#   - src/td_main.c  → 含 int main(void)，每个测试都会 duplicate symbol '_main'
#   - src/td_input.c → #include <linux/input.h>，宿主 macOS 上头文件不存在
#   - src/td_ui.c    → 依赖 SDL2，只有容器里才有
# 只要有一个出现，宿主 `make test` 就会整体链接失败。
# 新增测试时在这里登记一行：TEST_DEPS_<名字> := <该测试需要的 src/*.c>
# 登记后 `make test` 会自动构建并运行它；忘记登记会在链接前响亮失败。
TEST_DEPS_crypto := src/td_crypto.c
TEST_DEPS_json   := src/td_json.c
# Task 3 预登记：等 src/td_proto.c 与 test/test_proto.c 出现后自动生效。
TEST_DEPS_proto  := src/td_proto.c src/td_json.c src/td_crypto.c

test: $(TEST_BINS)
	@if [ -z "$(strip $(TEST_BINS))" ]; then \
	    echo "ERROR: no test sources found (expected test/test_*.c)" >&2; \
	    exit 1; \
	fi
	@for t in $(TEST_BINS); do echo "--- $$t ---"; ./$$t || exit 1; done

# .SECONDEXPANSION: 让 prerequisite 里的 $$(TEST_DEPS_$$*) 在**二次展开**时
# 解析。GNU Make 在 prerequisite 的**第一次**展开阶段还没有绑定 `$*`
# (pattern stem)，所以 `$(TEST_DEPS_$*)` 会展开成空串 —— 源文件改了也不会
# 触发重编译，`make test` 会跑**陈旧二进制**并报 ALL PASS（假绿）。
# 二次展开时 `$*` 已绑定，prerequisite 才是真正的依赖。
# 注意：这两处必须成对出现 —— 少了 `.SECONDEXPANSION:` 的话
# `$$(TEST_DEPS_$$*)` 会直接报 "No rule to make target"。
.SECONDEXPANSION:

# 每个 test/test_*.c 编译成一个独立二进制，**只**链接它自己登记的源文件。
# 若某个测试忘了登记 TEST_DEPS_<name>，这里响亮失败（而不是悄悄产出一个
# 不含被测代码、什么都测不到的二进制）。
test/test_%: test/test_%.c $$(TEST_DEPS_$$*) $(CORE_HDR)
	@if [ -z "$(strip $(TEST_DEPS_$*))" ]; then \
	    echo "ERROR: TEST_DEPS_$* is not defined in Makefile." >&2; \
	    echo "       add a line:  TEST_DEPS_$* := <the src/*.c this test needs>" >&2; \
	    exit 1; \
	fi
	$(CC) $(CFLAGS) -I$(OPENSSL_CFLAGS) -o $@ $< $(TEST_DEPS_$*) -L$(OPENSSL_LIBS) -lcrypto

.PHONY: test clean

# clean 要删掉 test/test_* 下的**所有**构建产物，包括源文件被删掉后
# 残留在 test/ 里的陈旧二进制；但必须保留源文件(.c/.h)和向量文件(.json)。
TEST_ARTIFACTS := $(filter-out %.c %.h %.json,$(wildcard test/test_*))

clean:
	rm -f $(sort $(TEST_BINS) $(TEST_ARTIFACTS))
```

> **注意**：本 Makefile **不要**再引入 `CORE_SRC := $(wildcard src/*.c)` 之类的写法。
> 一旦把 `src/*.c` 全量链接进每个测试二进制，后续任务新增的 `src/td_main.c`
> （含 `main()`）、`src/td_input.c`（依赖 `<linux/input.h>`）、`src/td_ui.c`（依赖 SDL2）
> 会让宿主 `make test` 整体链接失败。**每个测试只链接 `TEST_DEPS_<名字>` 里显式登记的源文件。**

> **注意 2**：`.SECONDEXPANSION:` 与 pattern rule 里的 `$$(TEST_DEPS_$$*)` 必须**成对存在**，
> 一个都不能删。原因：GNU Make 在 prerequisite 的**第一次**展开阶段还没绑定 `$*`
> （pattern stem），所以 `$(TEST_DEPS_$*)` 会展开成**空串** —— 源文件改了也不会触发
> 重编译，`make test` 会跑**陈旧二进制**并报 `ALL PASS`（假绿，坏代码照样能合进去）。
> `.SECONDEXPANSION:` 让 prerequisite 在**二次展开**时才解析，此时 `$*` 已绑定。
> 反过来，删掉 `.SECONDEXPANSION:` 而留着 `$$(TEST_DEPS_$$*)` 会直接报
> `No rule to make target`。新增测试时**不要**把 `$$(TEST_DEPS_$$*)` 改回 `$(TEST_DEPS_$*)`。

> **注意 3**：宿主 macOS 的 `make` 是 **3.81**，只比较**整秒**时间戳
> （纳秒精度是 3.82+ 才有的）。这跟 `TEST_DEPS_*` 无关，**显式** prerequisite
> 也一样：源文件与二进制落在同一秒内时，make 3.81 会认为不需要重建。
> 写自动化验证脚本时**不要**依赖「同一秒内改源文件 → 立即重建」；
> 要么用容器里的 make 4.2.1（纳秒精度，无此问题），要么显式 `sleep 1` 以上。

- [ ] **Step 10: 跑宿主测试**

```bash
cd /Volumes/macHe/AI_TOOL/Qoder/.work/twindesk-handheld
make test/test_crypto test/test_json
./test/test_crypto
./test/test_json
```

预期：两个都是 `ALL PASS`，且 `SAS code matches official implementation` 一条必须通过。

> 注意：此时 `test/test_proto.c` 还不存在，所以 `make test` **只会**构建并运行当前已存在的
> `test/test_*.c`（crypto 与 json），可以随时跑。Task 3 加上 `test/test_proto.c` 之后，
> `make test` 会自动把它纳入，一次跑全套——不需要再改 Makefile 的 `test:` 目标
> （但**必须**在 `TEST_DEPS_proto` 里登记 proto 测试需要的源文件，已预登记）。

- [ ] **Step 11: 提交**

```bash
git add Makefile src/td_crypto.h src/td_crypto.c src/td_json.h src/td_json.c \
        test/test_crypto.c test/test_json.c tools/gen_vectors.js test/vectors.json
git commit -m "feat: crypto and JSON primitives with golden vectors from official TwinDesk"
```

---

### Task 2: WebSocket + TLS 客户端

**Files:**
- Create: `src/td_ws.h`, `src/td_ws.c`

**Interfaces:**
- Consumes: `td_crypto.h` 的 base64/random/sha1（本任务补 sha1 到 `td_crypto`）。
- Produces:
  ```c
  typedef struct td_ws td_ws;

  /* 连接。host/port 指向 TwinDesk 的 WSS。expect_fp 非空时校验对端证书指纹
   * （小写 hex，64 字符）；传 NULL 跳过校验（仅首次配对时用）。
   * 成功返回句柄，失败返回 NULL 并把原因写进 err。 */
  td_ws *td_ws_connect(const char *host, int port, const char *expect_fp,
                       char *err, size_t err_cap);
  /* 对端证书的 SHA-256 指纹（小写 hex，64 字符）。Task 3 配对时把它交给
   * td_proto_begin_pair() 算 SAS 码，所以必须能取出来。 */
  const char *td_ws_peer_fp(const td_ws *w);
  /* 发送一条 JSON 文本消息（自动加掩码）。 */
  int td_ws_send_text(td_ws *w, const char *text);
  /* 读一条文本消息。返回 >0 长度（写入 buf），0 表示超时无消息，-1 表示连接断开。 */
  int td_ws_recv_text(td_ws *w, char *buf, size_t cap, int timeout_ms);
  /* 未收到 close、未出错时为真。 */
  int td_ws_alive(const td_ws *w);
  void td_ws_close(td_ws *w);
  ```

- [ ] **Step 1: 给 `td_crypto` 加 sha1**

`src/td_crypto.h` 追加：

```c
/* 仅用于 WebSocket 握手校验（RFC 6455 规定），不用于任何安全用途。 */
void td_sha1(const uint8_t *data, size_t len, uint8_t out[20]);
```

`src/td_crypto.c` 追加实现（用 `EVP_Digest(..., EVP_sha1(), ...)`）。

**不要**加 `td_base64_decode`：握手只需 base64 **编码**（key 与 accept），后续任务也不解码任何 base64。

- [ ] **Step 2: 写 `src/td_ws.h`**

```c
#ifndef TD_WS_H
#define TD_WS_H

#include <stddef.h>

typedef struct td_ws td_ws;

td_ws *td_ws_connect(const char *host, int port, const char *expect_fp, char *err, size_t err_cap);
int    td_ws_send_text(td_ws *w, const char *text);
int    td_ws_recv_text(td_ws *w, char *buf, size_t cap, int timeout_ms);
void   td_ws_close(td_ws *w);

#endif
```

- [ ] **Step 3: 写 `src/td_ws.c`**

结构：

```c
struct td_ws {
    int fd;
    SSL *ssl;
    SSL_CTX *ctx;
    int alive;          /* 收到 close / 出错后置 0 */
    char fp[65];        /* 对端证书 sha256 hex，配对时要用 */
    unsigned char *rbuf; size_t rcap, rlen, rpos;   /* 收包缓冲（动态增长） */
    char *msg; size_t msg_len, msg_cap;             /* 分片消息拼接 */
};
```

> 实际实现：socket 用**非阻塞** connect + `poll` 超时（连接 5s、TLS/握手 8s），
> 并设 `TCP_NODELAY`（指针移动要低延迟）。读超时统一的语义是
> `-1 超时 / -2 断开或出错`，向上映射为 `recv_text` 的 `0 / -1`。
> 帧缓冲必须动态增长，收帧时 server 端不掩码、客户端必须掩码。

三步：

**3a. TLS 连接**

```c
static int tls_connect(td_ws *w, const char *host, int port, char *err, size_t err_cap) {
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    char portstr[16];
    snprintf(portstr, sizeof portstr, "%d", port);
    if (getaddrinfo(host, portstr, &hints, &res) != 0) {
        snprintf(err, err_cap, "dns failed for %s", host);
        return -1;
    }
    int fd = -1;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) { snprintf(err, err_cap, "connect failed"); return -1; }
    w->fd = fd;

    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, NULL);   // 自签证书，靠指纹 pinning
    w->ctx = ctx;
    w->ssl = SSL_new(ctx);
    SSL_set_fd(w->ssl, fd);
    SSL_set_tlsext_host_name(w->ssl, host);
    if (SSL_connect(w->ssl) != 1) {
        snprintf(err, err_cap, "tls handshake failed");
        return -1;
    }
    return 0;
}
```

**3b. 指纹校验**（在 TLS 成功后、HTTP Upgrade 之前）

```c
static int check_fingerprint(td_ws *w, const char *expect_fp, char *err, size_t err_cap) {
    /* OpenSSL 3.0 起 SSL_get_peer_certificate 已废弃：用 SSL_get1_peer_certificate
     * （返回引用计数 +1，仍需 X509_free）；容器里的 1.1.1 用旧名字。 */
    X509 *cert = SSL_get1_peer_certificate(w->ssl);
    if (!cert) { snprintf(err, err_cap, "no peer certificate"); return -1; }
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int dlen = 0;
    X509_digest(cert, EVP_sha256(), digest, &dlen);
    td_hex_encode(digest, 32, w->fp);   /* 存起来，Task 3 算 SAS 码要用 */
    X509_free(cert);
    if (expect_fp && *expect_fp && strcmp(expect_fp, w->fp) != 0) {
        snprintf(err, err_cap, "certificate changed (expected %s, got %s)", expect_fp, w->fp);
        return -1;
    }
    return 0;
}
```

> 实测（对真实 TwinDesk）：`X509_digest(sha256)` 得到的 `c116ba42…` 与发现 beacon 的
> `fp` 字段逐字符一致（Node 的 `fingerprint256` 就是 sha256(DER)）。

**3c. WebSocket 握手**

发送：

```
GET / HTTP/1.1\r\n
Host: <host>:<port>\r\n
Upgrade: websocket\r\n
Connection: Upgrade\r\n
Sec-WebSocket-Key: <base64 of 16 random bytes>\r\n
Sec-WebSocket-Version: 13\r\n
\r\n
```

校验响应第一行是 `HTTP/1.1 101`，且 `Sec-WebSocket-Accept` 等于 `base64(sha1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"))`。

**3d. 帧收发**

- 发送：`FIN=1, opcode=1(text)`, `MASK=1`, 4 字节掩码 key，payload 逐字节 `^ mask[i%4]`。
- 接收：读 2 字节头 → FIN/opcode/mask/len；len=126 读 2 字节扩展长度，len=127 读 8 字节；服务器**不掩码**（RFC 6455），但仍要兼容掩码情况；然后读 payload。opcode 0x9 (ping) 回 0xA (pong)；0x8 (close) 断开；0x0/0x1 拼接分片。
- 读超时用 `poll()`。

**3e. `td_ws_recv_text` 的语义**：从缓冲区里取出一条完整文本消息；没有完整消息时先读 socket（带 timeout），读超时返回 0。

- [ ] **Step 4: 写一个临时联调脚本验证握手**

`tools/ws_probe.js`（临时，用 Node 内置 `WebSocket`）：

```javascript
// 连到真实 TwinDesk，打印握手结果。node tools/ws_probe.js <ip>
const ip = process.argv[2] || '127.0.0.1';
const ws = new WebSocket(`wss://${ip}:47800`, { rejectUnauthorized: false });
ws.onopen = () => { console.log('WS OPEN'); ws.close(); };
ws.onerror = (e) => { console.log('WS ERROR', e.message || e.type); process.exit(1); };
setTimeout(() => { console.log('TIMEOUT'); process.exit(1); }, 8000);
```

**不要提交这个脚本**（Task 4 会做正式的联调）。运行：

```bash
node tools/ws_probe.js 127.0.0.1
```

**实测结果**（2026-12-10，对真实 TwinDesk，用 C 端直接跑，已全部通过）：

```bash
# 注意：td_ws 用到 libssl，宿主链接要比 crypto 测试多一个 -lssl
cc -std=gnu11 -O2 -Wall -Wextra -I src -I"$(brew --prefix openssl)/include" \
   -o /tmp/wscheck /tmp/wscheck.c src/td_ws.c src/td_crypto.c \
   -L"$(brew --prefix openssl)/lib" -lssl -lcrypto
```

1. `td_ws_connect` 成功，`td_ws_peer_fp` = `c116ba42…`（与 beacon `fp` 一致）；
2. 发送 `{"t":"ping","ts":…}` 后收到服务端真实文本帧
   `{"t":"error","code":"bad_message","message":"\"ping\" is not allowed before welcome"}`
   （符合预期：未 `hello` 前只允许握手类消息；同时证明掩码发送 + 帧解析正确）；
3. 传错误指纹 → 连接被拒：`certificate changed (expected 000…, got c116ba42…)`；
4. 什么都不发挂 12s：连接保持存活（服务端每 1s ping，客户端自动回 pong，
   否则 8s 就被踢），`td_ws_alive` 仍为 1。

> 交叉编译（掌机）时 OpenSSL 静态链接，参数见 Task 8 的 `deploy/build.sh`；
> 宿主测试只链接 `-lssl -lcrypto` 即可。

- [ ] **Step 5: 提交**

```bash
git add src/td_ws.h src/td_ws.c src/td_crypto.h src/td_crypto.c
git commit -m "feat: TLS + WebSocket client with certificate fingerprint pinning"
```

---

### Task 3: 协议层——配对、登录、遥控消息

**Files:**
- Create: `src/td_proto.h`, `src/td_proto.c`
- Create: `test/test_proto.c`

**Interfaces:**
- Consumes: `td_json.h`（解析/构造）、`td_crypto.h`（sha256/hex/random）。
- Produces:

```c
#ifndef TD_PROTO_H
#define TD_PROTO_H

#include <stddef.h>
#include <stdint.h>

#define TD_PROTO_VERSION 1
#define TD_PROTO_PORT 47800

/* 事件回调：type 见下方注释 */
typedef void (*td_proto_cb)(void *ud, const char *type, const char *text);

typedef struct td_proto td_proto;

td_proto *td_proto_new(const char *device_id, const char *device_name);
void td_proto_free(td_proto *p);

/* 设置事件回调。type 取值：
 *   "beacon"    text = 发现到的电脑 JSON
 *   "pairing"   text = 当前状态描述
 *   "code"      text = 6 位 SAS 码（需用户核对后按确认键）
 *   "welcome"   text = 登录成功后的 welcome JSON
 *   "remote_state" text = remote.state JSON
 *   "error"     text = 错误描述
 *   "closed"    text = 连接断开原因
 */
void td_proto_set_cb(td_proto *p, td_proto_cb cb, void *ud);

/* 准备配对：生成我方 nonce（nw），并记下从 TLS 对端证书算出的指纹。
 * 必须在发送 pair.start 之前调用。
 *   peer_fp_hex —— TLS 握手后从对端证书算出的 sha256 hex（64 字符）。
 *                  SAS 码用它；Mac 端用的是它自己证书的同一个值，
 *                  双方一致（已实测：node 的 fingerprint256 与 sha256(DER) 相同）。
 */
void td_proto_begin_pair(td_proto *p, const char *peer_fp_hex);
/* 取我方 nonce 的 hex（32 字符），用于发 pair.reveal。 */
const char *td_proto_my_nonce(const td_proto *p);
/* 取对端证书指纹的 hex（64 字符）。 */
const char *td_proto_peer_fp(const td_proto *p);
/* 算 commit = sha256(我方 nonce 字节) 的 hex（64 字符），发给 pair.start。 */
void td_proto_make_commit(const td_proto *p, char out[65]);

/* 仅供测试：注入固定的 nonce 与指纹，让 SAS 码可与黄金向量比对。 */
void td_proto_set_test_nonce(td_proto *p, const char *nw_hex, const char *fp_hex);

/* 计算 SAS 码（供 UI 显示）。fp_hex = 对端证书指纹（64 hex），nw_hex 本端 nonce（32 hex），nm_hex 对端 nonce（32 hex）。 */
void td_proto_sas_code(const char *fp_hex, const char *nw_hex, const char *nm_hex, char out[7]);

/* 构造遥控消息（返回 malloc 的 JSON 字符串，调用者 free）。
 * dx/dy 为指针像素增量；code 为 DOM KeyboardEvent.code；button 为 P.BUTTON 枚举值。 */
char *td_proto_msg_move(int dx, int dy);
char *td_proto_msg_key(const char *code, int down);
char *td_proto_msg_button(int button, int down);
char *td_proto_msg_wheel(int dx, int dy);
char *td_proto_msg_release(void);
char *td_proto_msg_hello_remote(void);
char *td_proto_msg_ping(long ts);
char *td_proto_msg_pong(long ts);

/* 构造握手消息 */
char *td_proto_msg_pair_start(const char *id, const char *name, const char *commit_hex);
char *td_proto_msg_pair_reveal(const char *nonce_hex);
char *td_proto_msg_pair_confirm(void);
char *td_proto_msg_hello(const char *id, const char *name, const char *token);

/* 解析对端消息：处理 pair.nonce / pair.ok / welcome / remote.state / error / ping。
 * 返回 0 成功。sas_out 收到 6 位码时写入。 */
int td_proto_handle(td_proto *p, const char *json_text, char *sas_out, size_t sas_cap);

/* ---- UDP 发现（可选，但很省事）----
 * Mac 端每秒往广播地址发 beacon（UDP 47801）：
 *   {"t":"beacon","v":1,"id":"...","name":"wkMac-mini","port":47800,
 *    "fp":"<64 hex>","os":"mac","role":"host","rc":1}
 * 也可以主动发 {"t":"probe","v":1,"id":"<自己的 id>"}，对方会单播一个 beacon 回来。
 * 发现结果通过 "beacon" 事件回调返回（text 是 beacon 的 JSON）。
 * 实测：Mac 的 TwinDesk 运行时，probe 到 beacon 正常返回。 */
void td_proto_discover_start(td_proto *p);
void td_proto_discover_stop(td_proto *p);
/* 主动发一次 probe，让对方单播 beacon 回来。 */
void td_proto_discover_probe(td_proto *p);
/* 非阻塞取一条发现结果；无则返回 NULL。 */
const char *td_proto_discover_next(td_proto *p, char *out, size_t out_cap);

#endif
```

**发现结果的用途**：拿到 Mac 的 IP 后连过去；`fp` 字段（Mac 证书指纹）可以**提前拿到**，这样即使首次配对也能校验证书一致性（TLS 握手时从对端证书算出的指纹应当等于 beacon 里的 `fp`——已实测两者一致：`c116ba42...`）。

- [ ] **Step 1: 写 `src/td_proto.h`**（照上面 Interfaces 的完整内容）

- [ ] **Step 2: 写 `src/td_proto.c` 的消息构造函数**

```c
#include "td_proto.h"
#include "td_json.h"
#include "td_crypto.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static char *finish(td_json *o) {
    char *s = td_json_obj_to_string(o);
    td_json_free(o);
    return s;
}

char *td_proto_msg_move(int dx, int dy) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", "remote.mm");
    td_json_obj_set_int(o, "dx", dx);
    td_json_obj_set_int(o, "dy", dy);
    return finish(o);
}

char *td_proto_msg_key(const char *code, int down) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", down ? "remote.kd" : "remote.ku");
    td_json_obj_set_str(o, "code", code);
    return finish(o);
}

char *td_proto_msg_button(int button, int down) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", down ? "remote.md" : "remote.mu");
    td_json_obj_set_int(o, "b", button);
    return finish(o);
}

char *td_proto_msg_wheel(int dx, int dy) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", "remote.wh");
    td_json_obj_set_int(o, "dx", dx);
    td_json_obj_set_int(o, "dy", dy);
    return finish(o);
}

char *td_proto_msg_release(void) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", "remote.release");
    return finish(o);
}

char *td_proto_msg_hello_remote(void) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", "remote.hello");
    return finish(o);
}

char *td_proto_msg_ping(long ts) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", "ping");
    td_json_obj_set_int(o, "ts", (int)ts);
    return finish(o);
}

char *td_proto_msg_pong(long ts) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", "pong");
    td_json_obj_set_int(o, "ts", (int)ts);
    return finish(o);
}

char *td_proto_msg_pair_start(const char *id, const char *name, const char *commit_hex) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", "pair.start");
    td_json_obj_set_int(o, "v", TD_PROTO_VERSION);
    td_json_obj_set_str(o, "id", id);
    td_json_obj_set_str(o, "name", name);
    td_json_obj_set_str(o, "os", "android");     // phone-remote.js 只认手机 OS
    td_json_obj_set_str(o, "commit", commit_hex);
    return finish(o);
}

char *td_proto_msg_pair_reveal(const char *nonce_hex) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", "pair.reveal");
    td_json_obj_set_str(o, "nonce", nonce_hex);
    return finish(o);
}

char *td_proto_msg_pair_confirm(void) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", "pair.confirm");
    return finish(o);
}

char *td_proto_msg_hello(const char *id, const char *name, const char *token) {
    td_json *o = td_json_obj_new();
    td_json_obj_set_str(o, "t", "hello");
    td_json_obj_set_int(o, "v", TD_PROTO_VERSION);
    td_json_obj_set_str(o, "id", id);
    td_json_obj_set_str(o, "name", name);
    td_json_obj_set_str(o, "os", "android");
    td_json_obj_set_str(o, "token", token);
    return finish(o);
}
```

- [ ] **Step 3: 写 SAS 码计算**

```c
void td_proto_sas_code(const char *fp_hex, const char *nw_hex, const char *nm_hex, char out[7]) {
    uint8_t fp[32], nw[16], nm[16], buf[79];
    if (td_hex_decode(fp_hex, fp, sizeof fp, NULL) != 0) { out[0] = '\0'; return; }
    if (td_hex_decode(nw_hex, nw, sizeof nw, NULL) != 0) { out[0] = '\0'; return; }
    if (td_hex_decode(nm_hex, nm, sizeof nm, NULL) != 0) { out[0] = '\0'; return; }
    memcpy(buf, "macshare-sas-v1", 15);   /* 注意：15 字节，不含结尾 NUL！ */
    memcpy(buf + 15, fp, 32);
    memcpy(buf + 47, nw, 16);
    memcpy(buf + 63, nm, 16);
    uint8_t h[32];
    td_sha256(buf, 79, h);
    uint32_t v = ((uint32_t)h[0] << 24) | ((uint32_t)h[1] << 16) | ((uint32_t)h[2] << 8) | h[3];
    snprintf(out, 7, "%06u", (unsigned)(v % 1000000u));
}
```

> **⚠️ 已踩过的坑（务必照抄上面的偏移量）**：`"macshare-sas-v1"` 是 **15 个字符**（`macshare` 8 + `-` 1 + `sas` 3 + `-` 1 + `v1` 2），不是 16。写 `memcpy(buf, "macshare-sas-v1", 16)` 会把结尾的 `'\0'` 也拷进去，算出的 SAS 码**永远对不上**，而且界面不会报错——用户只会看到两边数字不一致却不知道为什么。
>
> 正确的拼接是：`label(15) || fp(32) || nw(16) || nm(16)`，共 **79 字节**，偏移分别是 0 / 15 / 47 / 63。
>
> 这个 C 实现已实测通过：对 `fp=c116ba42...`、`nw=00112233...`、`nm=ffeeddcc...` 输出 **811454**，与官方 `P.sasCode()` 完全一致。

**注意**：`fp_hex` 是 64 个 hex 字符（32 字节），`nw_hex`/`nm_hex` 是 32 个 hex 字符（16 字节）。长度不符会导致解析出垃圾——`td_hex_decode` 的返回值必须检查（上面已加）。

```c
void td_proto_begin_pair(td_proto *p, const char *peer_fp_hex) {
    uint8_t nw[16];
    td_random(nw, sizeof nw);
    td_hex_encode(nw, sizeof nw, p->my_nonce_hex);
    snprintf(p->peer_fp_hex, sizeof p->peer_fp_hex, "%s", peer_fp_hex);
}

const char *td_proto_my_nonce(const td_proto *p) { return p->my_nonce_hex; }
const char *td_proto_peer_fp(const td_proto *p) { return p->peer_fp_hex; }

/* commit = sha256(我方 nonce 字节) 的 hex（64 字符）。
 * Mac 端用 P.commitOf(msg.nonce) 反查校验（mac/pairing.js:159）。 */
void td_proto_make_commit(const td_proto *p, char out[65]) {
    uint8_t nw[16];
    td_hex_decode(p->my_nonce_hex, nw, sizeof nw, NULL);
    td_sha256_hex(nw, sizeof nw, out);
}
```

**配对时序（严格按此顺序，实测自 `mac/pairing.js`）**：

```
掌机                                     Mac
 ① TLS 握手 → 从对端证书算 fp
 ② pair.start {id,name,os:'android',v:1,commit}
 ────────────────────────────────────────▶
 ③ pair.nonce {nonce: nm, os:'mac'}       │   ← Mac 生成 nm（16 字节）
 ◀────────────────────────────────────────
 ④ pair.reveal {nonce: 我方 nw}            │   ← Mac 校验 commitOf(nw)==commit
 ────────────────────────────────────────▶   ← 并算出 6 位码显示在 Mac 界面
 ⑤ 掌机也算 6 位码（用 fp+nw+nm），显示给用户
 ⑥ 用户核对两边数字一致 → 按 START
 ⑦ pair.confirm
 ────────────────────────────────────────▶
                                          ← 用户在 Mac 界面点 Allow
 ⑧ pair.ok {token, macId, macName, os}
 ◀────────────────────────────────────────
 ⑨ hello {v:1,id,name,os:'android',token}  ← 注意：pair.ok 之后还要再 hello 一次
 ────────────────────────────────────────▶
 ⑩ welcome {v,macId,macName,os,rc,lan,...}
 ◀────────────────────────────────────────
 ⑪ remote.hello
 ────────────────────────────────────────▶
 ⑫ remote.state {allowed,off,why,...}
 ◀────────────────────────────────────────
```

**关键点**：
- ⑤ 的 6 位码**必须由用户肉眼核对**（Mac 界面显示自己的码，掌机显示自己算的码）。这正是 SAS 的用途。
- ⑧ 之后**必须再发一次 `hello`**（Android 的 `onPairOk` 就是这么做的：`android/.../Link.kt:594` 调用 `hello()`）。只发 `pair.start` 不发 `hello` 是连不上的。
- ⑨ 的 `token` 来自 ⑧ 的 `pair.ok`，要**持久化到 `config.json`**，以后重连直接用。
- ⑫ 若 `allowed=false`，把 `why` 显示在界面上（Mac 端 Remote 开关没开就是这句）。

- [ ] **Step 4: 写 `td_proto_handle`**

处理对端消息：

```c
int td_proto_handle(td_proto *p, const char *json_text, char *sas_out, size_t sas_cap) {
    td_json *m = td_json_parse(json_text, strlen(json_text));
    if (!m) return -1;
    const char *t = td_json_get_str(m, "t", "");
    if (strcmp(t, "pair.nonce") == 0) {
        // Mac 发的 nonce
        snprintf(p->peer_nonce_hex, sizeof p->peer_nonce_hex, "%s", td_json_get_str(m, "nonce", ""));
        if (sas_out && sas_cap) {
            td_proto_sas_code(p->peer_fp_hex, p->my_nonce_hex, p->peer_nonce_hex, sas_out);
        }
        p->state = TD_ST_NEED_CODE;
    } else if (strcmp(t, "pair.ok") == 0) {
        snprintf(p->token, sizeof p->token, "%s", td_json_get_str(m, "token", ""));
        snprintf(p->peer_id, sizeof p->peer_id, "%s", td_json_get_str(m, "macId", ""));
        snprintf(p->peer_name, sizeof p->peer_name, "%s", td_json_get_str(m, "macName", ""));
        p->state = TD_ST_PAIRED;
    } else if (strcmp(t, "welcome") == 0) {
        p->state = TD_ST_READY;
        if (p->cb) p->cb(p->ud, "welcome", json_text);
    } else if (strcmp(t, "remote.state") == 0) {
        if (p->cb) p->cb(p->ud, "remote_state", json_text);
    } else if (strcmp(t, "error") == 0) {
        if (p->cb) p->cb(p->ud, "error", td_json_get_str(m, "message", "unknown error"));
    } else if (strcmp(t, "ping") == 0) {
        /* 必须回 pong，且 ts 原样带回，否则 8 秒后被 Mac 端掐断。 */
        p->need_pong_ts = td_json_get_int(m, "ts", 0);
        if (p->cb) p->cb(p->ud, "need_pong", "");
    } else if (strcmp(t, "pong") == 0) {
        p->rtt_ms = (int)(td_now_ms() - td_json_get_int(m, "ts", 0));
        if (p->cb) p->cb(p->ud, "rtt", "");
    } else if (strcmp(t, "idle") == 0) {
        /* quiet link 协商，掌机不需要回应。 */
    }
    td_json_free(m);
    return 0;
}
```

`td_proto` 结构体（放在 `td_proto.c` 内部，头文件里只留前向声明 `typedef struct td_proto td_proto;`）：

```c
enum {
    TD_ST_IDLE,
    TD_ST_DISCOVERING,
    TD_ST_PAIRING,      /* 已发 pair.start，等 pair.nonce */
    TD_ST_NEED_CODE,    /* 已发 pair.reveal，等用户核对 6 位码 */
    TD_ST_WAIT_OK,      /* 已发 pair.confirm，等 pair.ok */
    TD_ST_HELLO_WAIT,   /* 已发 hello，等 welcome */
    TD_ST_READY,        /* 已 welcome，可以发 remote.hello */
    TD_ST_ERROR
};

struct td_proto {
    char device_id[64];
    char device_name[64];

    char my_nonce_hex[33];    /* 我方 nonce，32 hex */
    char peer_nonce_hex[33];  /* Mac 的 nonce，32 hex */
    char peer_fp_hex[65];     /* Mac 证书指纹，64 hex */
    char token[65];           /* 配对拿到的 token，64 hex */
    char peer_id[64];         /* Mac 的 macId */
    char peer_name[64];       /* Mac 的 macName */
    char peer_ip[64];         /* 发现到的 Mac IP */

    int  state;
    int  need_pong_ts;        /* 收到 ping 时记下 ts，要原样回 pong */
    long last_ping_local_ms;  /* 自己发 ping 的本地时间，算 RTT 用 */
    int  rtt_ms;

    int  disco_fd;            /* UDP 47801，-1 表示未开 */
    char disco_buf[1024];     /* 待处理的一行 beacon */

    td_proto_cb cb;
    void *ud;
};
```

另需一个取毫秒的辅助函数（放 `td_proto.c`）：

```c
#include <time.h>
static long td_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
```

注意 RTT 用的是**自己 ping 时的 ts**，而 Mac 回的 pong 里 `ts` 是原样带回我们发的值（`mac/server.js:171`：`this.send(ctx, { t: P.T.PONG, ts: msg.ts })`），所以相减是对的。但 `CLOCK_MONOTONIC` 与对端的墙上时钟不同源——**不要用本地 ts 去减对端 ts**。正确做法：记下自己发出 ping 时的本地时间，收 pong 时用本地时间相减。改为：

```c
} else if (strcmp(t, "pong") == 0) {
    p->rtt_ms = (int)(td_now_ms() - p->last_ping_local_ms);
    if (p->cb) p->cb(p->ud, "rtt", "");
}
```

发 ping 时在 `td_proto` 里记 `p->last_ping_local_ms = td_now_ms();`。

- [ ] **Step 5: 写 `td_proto_new` / `td_proto_free` 和 UDP 发现**

```c
td_proto *td_proto_new(const char *device_id, const char *device_name) {
    td_proto *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    snprintf(p->device_id, sizeof p->device_id, "%s", device_id);
    snprintf(p->device_name, sizeof p->device_name, "%s", device_name);
    p->state = TD_ST_IDLE;
    p->disco_fd = -1;
    return p;
}

void td_proto_free(td_proto *p) {
    if (!p) return;
    if (p->disco_fd >= 0) close(p->disco_fd);
    free(p);
}
```

UDP 发现（`td_proto_discover_start`）：

```c
void td_proto_discover_start(td_proto *p) {
    /* 绑 47801 收 beacon；SO_REUSEADDR 允许与 Mac 端同端口共存。 */
    p->disco_fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (p->disco_fd < 0) return;
    int one = 1;
    setsockopt(p->disco_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(47801);
    if (bind(p->disco_fd, (struct sockaddr *)&a, sizeof a) < 0) { close(p->disco_fd); p->disco_fd = -1; return; }
    td_proto_discover_probe(p);
}

void td_proto_discover_probe(td_proto *p) {
    if (p->disco_fd < 0) return;
    char msg[256];
    int n = snprintf(msg, sizeof msg, "{\"t\":\"probe\",\"v\":1,\"id\":\"%s\"}", p->device_id);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    a.sin_port = htons(47801);
    sendto(p->disco_fd, msg, (size_t)n, 0, (struct sockaddr *)&a, sizeof a);
}

const char *td_proto_discover_next(td_proto *p, char *out, size_t out_cap) {
    if (p->disco_fd < 0) return NULL;
    char buf[1024];
    struct sockaddr_in from;
    socklen_t fl = sizeof from;
    ssize_t n = recvfrom(p->disco_fd, buf, sizeof buf - 1, MSG_DONTWAIT,
                         (struct sockaddr *)&from, &fl);
    if (n <= 0) return NULL;
    buf[n] = '\0';
    /* 只认 beacon，且 role 要是 host（电脑端） */
    td_json *m = td_json_parse(buf, (size_t)n);
    if (!m) return NULL;
    const char *t = td_json_get_str(m, "t", "");
    const char *role = td_json_get_str(m, "role", "");
    int ok = strcmp(t, "beacon") == 0 && strcmp(role, "host") == 0;
    if (ok) {
        snprintf(out, out_cap, "%s", buf);
        snprintf(p->peer_ip, sizeof p->peer_ip, "%s", inet_ntoa(from.sin_addr));
    }
    td_json_free(m);
    return ok ? out : NULL;
}
```

**注意**：Mac 端每 2 秒广播一次 beacon（`P.BEACON_MS = 2000`），并且会**主动回应 probe**（`mac/discovery.js` 的 probe 处理），所以掌机 probe 一次通常几百毫秒内就能拿到对方 IP。

- [ ] **Step 6: 写 `test/test_proto.c`**

```c
#include "../src/td_proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } else { printf("ok: %s\n", msg); } } while (0)

static int has(const char *s, const char *sub) { return s && strstr(s, sub) != NULL; }

int main(void) {
    /* SAS 码必须与官方实现一致 */
    {
        char code[7];
        td_proto_sas_code("c116ba42140197704cbb563d3282ff218751c1a2ad3ebd3a9785c6ef7df89271",
                          "00112233445566778899aabbccddeeff",
                          "ffeeddccbbaa99887766554433221100", code);
        /* 官方 P.sasCode 的值由 tools/gen_vectors.js 写入 test/vectors.json，这里用同值校验 */
        char want[7] = "811454";
        CHECK(strcmp(code, want) == 0, "SAS code equals official value");
    }

    /* 消息构造 */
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
    }
    {
        char *m = td_proto_msg_pair_start("dev-1", "R36MAX2", "abc123");
        CHECK(has(m, "\"t\":\"pair.start\"") && has(m, "\"os\":\"android\"") && has(m, "\"v\":1"), "pair.start message");
        free(m);
    }
    {
        char *m = td_proto_msg_hello("dev-1", "R36MAX2", "tok");
        CHECK(has(m, "\"t\":\"hello\"") && has(m, "\"os\":\"android\"") && has(m, "\"token\":\"tok\""), "hello message");
        free(m);
    }

    /* 处理 pair.nonce 应算出 SAS 码 */
    {
        td_proto *p = td_proto_new("dev-1", "R36MAX2");
        /* 模拟：先设置我方 nonce 与对端 fp */
        td_proto_begin_pair(p, "c116ba42140197704cbb563d3282ff218751c1a2ad3ebd3a9785c6ef7df89271");
        /* begin_pair 生成的 nonce 是随机的，这里换成固定的以对齐黄金向量 */
        td_proto_set_test_nonce(p, "00112233445566778899aabbccddeeff",
                                "c116ba42140197704cbb563d3282ff218751c1a2ad3ebd3a9785c6ef7df89271");
        char code[7] = {0};
        td_proto_handle(p, "{\"t\":\"pair.nonce\",\"nonce\":\"ffeeddccbbaa99887766554433221100\",\"os\":\"mac\"}", code, sizeof code);
        CHECK(strcmp(code, "811454") == 0, "SAS code from pair.nonce matches official");
        td_proto_free(p);
    }

    /* commit 必须等于 sha256(我方 nonce) */
    {
        td_proto *p = td_proto_new("dev-1", "R36MAX2");
        td_proto_set_test_nonce(p, "00112233445566778899aabbccddeeff",
                                "c116ba42140197704cbb563d3282ff218751c1a2ad3ebd3a9785c6ef7df89271");
        char commit[65];
        td_proto_make_commit(p, commit);
        CHECK(strcmp(commit, "a8faed6abbf35c12a4b26e40f6feb19d736d90045c83b9f9a31f638d323e6811") == 0,
              "commit equals sha256(nw)");
        CHECK(strlen(td_proto_my_nonce(p)) == 32, "my nonce is 32 hex chars");
        td_proto_free(p);
    }

    /* ping/pong 必须能被构造 */
    {
        char *m = td_proto_msg_ping(12345);
        CHECK(has(m, "\"t\":\"ping\"") && has(m, "\"ts\":12345"), "ping message");
        free(m);
        m = td_proto_msg_pong(12345);
        CHECK(has(m, "\"t\":\"pong\"") && has(m, "\"ts\":12345"), "pong message");
        free(m);
    }

    printf(failures ? "\n%d FAILURES\n" : "\nALL PASS\n", failures);
    return failures ? 1 : 0;
}
```

为了上面最后一个测试，在 `td_proto.c` 里加一个测试专用入口：

```c
/* 仅供测试注入 nonce 与指纹 */
void td_proto_set_test_nonce(td_proto *p, const char *nw_hex, const char *fp_hex) {
    snprintf(p->my_nonce_hex, sizeof p->my_nonce_hex, "%s", nw_hex);
    snprintf(p->peer_fp_hex, sizeof p->peer_fp_hex, "%s", fp_hex);
}
```

并在 `td_proto.h` 声明。

**注意**：`"811454"` 这个值来自 `tools/gen_vectors.js` 对官方实现的实测输出。若你的向量文件里 `sas` 不是这个值，**用向量文件里的值替换**，并保持两边一致。

- [ ] **Step 7: 跑测试**

```bash
cd /Volumes/macHe/AI_TOOL/Qoder/.work/twindesk-handheld
make test/test_proto && ./test/test_proto
```

预期 `ALL PASS`。

也可以直接 `make test` 跑全套（crypto + json + proto）。
`test/test_proto.c` 的依赖已在 Makefile 里预登记为
`TEST_DEPS_proto := src/td_proto.c src/td_json.c src/td_crypto.c`，
**不需要**再改 `test:` 目标；只有当 proto 测试需要额外源文件时才动这一行。
（`TEST_DEPS_*` 既是链接输入，也是 prerequisite —— 改了 `src/td_proto.c`
会自动触发 `test/test_proto` 重新编译，不会跑到陈旧二进制。）

- [ ] **Step 8: 提交**

```bash
git add src/td_proto.h src/td_proto.c test/test_proto.c
git commit -m "feat: TwinDesk protocol layer - pairing, login and remote message builders"
```

---

### Task 4: 假主机联调（端到端协议验证）

**Files:**
- Create: `tools/mock_host.js`
- Create: `tools/integration_test.js`

**Interfaces:**
- Consumes: Task 2 的 `td_ws` 与 Task 3 的 `td_proto`。
- Produces: 一个能验证「配对 → 登录 → 遥控消息被正确收到」的本地闭环。

- [ ] **Step 1: 写 `tools/mock_host.js`**

用 `ws` 包（`npm install ws`，已验证可用）做 WebSocket 服务端，模拟 Mac 的 peer 协议：

```javascript
// 模拟 TwinDesk 的 Mac 端（peer 协议），用于本地联调。
// 用法: node tools/mock_host.js <port> [--pair]
const WebSocket = require('ws');
const crypto = require('crypto');

const port = parseInt(process.argv[2] || '47890', 10);
const SAS_LABEL = 'macshare-sas-v1';
const myId = 'mock-mac-0001';
const myName = 'MockMac';
// 假的对端指纹（32 字节）
const myFp = crypto.createHash('sha256').update('mock-host-cert').digest('hex');

let myNonce = null;
let pending = null;

function sasCode(fpHex, nwHex, nmHex) {
  const h = crypto.createHash('sha256');
  h.update(SAS_LABEL);
  h.update(Buffer.from(fpHex, 'hex'));
  h.update(Buffer.from(nwHex, 'hex'));
  h.update(Buffer.from(nmHex, 'hex'));
  const d = h.digest();
  const v = d.readUInt32BE(0) % 1000000;
  return String(v).padStart(6, '0');
}

const wss = new WebSocket.Server({ port });
wss.on('connection', (ws) => {
  console.log('[mock] client connected');
  ws.on('message', (raw) => {
    const m = JSON.parse(raw.toString());
    console.log('[mock] <-', JSON.stringify(m));
    switch (m.t) {
      case 'pair.start': {
        myNonce = crypto.randomBytes(16).toString('hex');
        pending = { id: m.id, name: m.name, commit: m.commit, nw: null };
        ws.send(JSON.stringify({ t: 'pair.nonce', nonce: myNonce, os: 'mac' }));
        break;
      }
      case 'pair.reveal': {
        if (!pending) return;
        pending.nw = m.nonce;
        const commit = crypto.createHash('sha256').update(Buffer.from(m.nonce, 'hex')).digest('hex');
        if (commit !== pending.commit) { ws.send(JSON.stringify({ t: 'error', code: 'pair_refused', message: 'commit mismatch' })); return; }
        const code = sasCode(myFp, m.nonce, myNonce);
        console.log('[mock] SAS code =', code, '(显示给用户核对)');
        // 模拟用户在 Mac 端点了 Allow
        setTimeout(() => {
          const token = crypto.randomBytes(32).toString('hex');
          console.log('[mock] -> pair.ok');
          ws.send(JSON.stringify({ t: 'pair.ok', token, macId: myId, macName: myName, os: 'mac' }));
        }, 500);
        break;
      }
      case 'hello': {
        if (!m.token) { ws.send(JSON.stringify({ t: 'error', code: 'bad_token', message: 'no token' })); return; }
        ws.send(JSON.stringify({ t: 'welcome', v: 1, macId: myId, macName: myName, os: 'mac', rc: 1, lanPort: port }));
        break;
      }
      case 'remote.hello': {
        ws.send(JSON.stringify({ t: 'remote.state', allowed: true, off: false, why: '', pad: false, text: true }));
        break;
      }
      case 'remote.mm': case 'remote.kd': case 'remote.ku':
      case 'remote.md': case 'remote.mu': case 'remote.wh': {
        // 遥控消息：记录并回声，供测试断言
        ws.send(JSON.stringify({ t: 'echo.remote', m }));
        break;
      }
      case 'ping': {
        ws.send(JSON.stringify({ t: 'pong', ts: m.ts }));
        break;
      }
    }
  });
});
console.log(`[mock] listening on ${port}, fp=${myFp}`);
```

- [ ] **Step 2: 写 `tools/integration_test.js`**

Node 侧的客户端，模拟掌机行为，验证消息往返：

```javascript
// 端到端协议联调：连 mock_host，走完配对→登录→遥控，断言收到 echo。
const WebSocket = require('ws');
const crypto = require('crypto');

const port = parseInt(process.argv[2] || '47890', 10);
const ws = new WebSocket(`ws://127.0.0.1:${port}`);
let myNonce, commit, token, gotEcho = [], gotWelcome = false, gotRemoteState = false;

ws.on('open', () => {
  myNonce = crypto.randomBytes(16).toString('hex');
  commit = crypto.createHash('sha256').update(Buffer.from(myNonce, 'hex')).digest('hex');
  ws.send(JSON.stringify({ t: 'pair.start', v: 1, id: 'dev-1', name: 'R36MAX2', os: 'android', commit }));
});

ws.on('message', (raw) => {
  const m = JSON.parse(raw.toString());
  if (m.t === 'pair.nonce') {
    ws.send(JSON.stringify({ t: 'pair.reveal', nonce: myNonce }));
  } else if (m.t === 'pair.ok') {
    token = m.token;
    ws.send(JSON.stringify({ t: 'hello', v: 1, id: 'dev-1', name: 'R36MAX2', os: 'android', token }));
  } else if (m.t === 'welcome') {
    gotWelcome = true;
    ws.send(JSON.stringify({ t: 'remote.hello' }));
    ws.send(JSON.stringify({ t: 'remote.mm', dx: -5, dy: 12 }));
    ws.send(JSON.stringify({ t: 'remote.kd', code: 'KeyA' }));
    ws.send(JSON.stringify({ t: 'remote.md', b: 0 }));
  } else if (m.t === 'remote.state') {
    gotRemoteState = true;
  } else if (m.t === 'echo.remote') {
    gotEcho.push(m.m);
  }
});

setTimeout(() => {
  const ok = gotWelcome && gotRemoteState && gotEcho.length === 3;
  console.log('welcome:', gotWelcome, 'remote.state:', gotRemoteState, 'echo count:', gotEcho.length);
  console.log(JSON.stringify(gotEcho, null, 2));
  console.log(ok ? 'INTEGRATION PASS' : 'INTEGRATION FAIL');
  process.exit(ok ? 0 : 1);
}, 2500);
```

- [ ] **Step 3: 跑联调**

```bash
cd /Volumes/macHe/AI_TOOL/Qoder/.work/twindesk-handheld
npm install ws --no-audit --no-fund
node tools/mock_host.js 47890 &
sleep 1
node tools/integration_test.js 47890
kill %1
```

预期：`INTEGRATION PASS`，echo 里有 `remote.mm`/`remote.kd`/`remote.md` 三条。

- [ ] **Step 4: 提交**

```bash
git add tools/mock_host.js tools/integration_test.js package.json package-lock.json
git commit -m "test: mock TwinDesk host and end-to-end protocol integration test"
```

---

### Task 5: evdev 输入层

**Files:**
- Create: `src/td_input.h`, `src/td_input.c`

**Interfaces:**
- Consumes: 无（纯 Linux 输入子系统）。
- Produces:

```c
#ifndef TD_INPUT_H
#define TD_INPUT_H

#include <stdint.h>

typedef enum { TD_EV_AXIS, TD_EV_BUTTON } td_ev_kind;

typedef struct {
    td_ev_kind kind;
    int code;    /* ABS_* 或 BTN_* */
    int value;   /* 轴：-32768..32767；按键：0 松开 / 1 按下 / 2 重复 */
} td_ev;

/* 回调：轴变化与按键按下/抬起 */
typedef void (*td_input_cb)(void *ud, const td_ev *ev);

typedef struct td_input td_input;

/* 打开一个 evdev 设备（非阻塞）。失败返回 NULL。 */
td_input *td_input_open(const char *path);
void td_input_close(td_input *in);
void td_input_set_cb(td_input *in, td_input_cb cb, void *ud);
/* 读所有待处理事件，依次回调。非阻塞。 */
void td_input_poll(td_input *in);
/* 当前轴值（按 code 索引），未初始化为 0。 */
int td_input_axis(td_input *in, int code);

#endif
```

- [ ] **Step 1: 写 `src/td_input.h`**（照上）

- [ ] **Step 2: 写 `src/td_input.c`**

```c
#include "td_input.h"

#include <fcntl.h>
#include <linux/input.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define MAX_AXES 16

struct td_input {
    int fd;
    td_input_cb cb;
    void *ud;
    int axes[MAX_AXES];   /* 下标 = code % MAX_AXES，按 code 精确取值用下面的 map */
    int axis_code[MAX_AXES];
    int naxes;
};

td_input *td_input_open(const char *path) {
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) return NULL;
    td_input *in = calloc(1, sizeof *in);
    if (!in) { close(fd); return NULL; }
    in->fd = fd;
    return in;
}

void td_input_close(td_input *in) {
    if (!in) return;
    if (in->fd >= 0) close(in->fd);
    free(in);
}

void td_input_set_cb(td_input *in, td_input_cb cb, void *ud) {
    in->cb = cb;
    in->ud = ud;
}

static int find_axis(td_input *in, int code) {
    for (int i = 0; i < in->naxes; i++) if (in->axis_code[i] == code) return i;
    if (in->naxes < MAX_AXES) { in->axis_code[in->naxes] = code; return in->naxes++; }
    return -1;
}

int td_input_axis(td_input *in, int code) {
    int i = find_axis(in, code);
    return i < 0 ? 0 : in->axes[i];
}

void td_input_poll(td_input *in) {
    struct input_event ev;
    while (read(in->fd, &ev, sizeof ev) == (ssize_t)sizeof ev) {
        if (ev.type == EV_ABS) {
            int i = find_axis(in, ev.code);
            if (i >= 0) in->axes[i] = ev.value;
            td_ev e = { TD_EV_AXIS, ev.code, ev.value };
            if (in->cb) in->cb(in->ud, &e);
        } else if (ev.type == EV_KEY) {
            td_ev e = { TD_EV_BUTTON, ev.code, ev.value };
            if (in->cb) in->cb(in->ud, &e);
        }
    }
}
```

**注意**：读 `struct input_event` 需要 `<linux/input.h>`，容器里要装 `linux-libc-dev`（Ubuntu 20.04 的 gcc 已有）。`input_event` 的 `time` 字段是 `struct timeval`（64 位下 16 字节），总大小 24 字节——用 `sizeof ev` 即可，不要硬编码。

- [ ] **Step 3: 在掌机上验证事件码**

用 DarkOS Finder 上传一个探针程序太重；改用**在 Mac 上跑**不行（没有 evdev）。**做法**：本任务先提交代码，Task 8 部署到掌机后用 `log.txt` 打印实际收到的 `code`，再据此校准映射表。

在 `td_input.c` 的回调路径里加一行调试输出（走 `tdh_main.c` 打印，不在库里）。

- [ ] **Step 4: 提交**

```bash
git add src/td_input.h src/td_input.c
git commit -m "feat: evdev input reader for joystick axes and buttons"
```

---

### Task 6: SDL2 界面层

**Files:**
- Create: `src/td_ui.h`, `src/td_ui.c`

**Interfaces:**
- Consumes: 无（不依赖协议）。
- Produces:

```c
#ifndef TD_UI_H
#define TD_UI_H

#include <stddef.h>

typedef enum {
    TD_UI_DISCONNECTED,
    TD_UI_SEARCHING,
    TD_UI_PAIRING,
    TD_UI_NEED_CODE,
    TD_UI_CONNECTED,
    TD_UI_REFUSED
} td_ui_state;

typedef struct td_ui td_ui;

td_ui *td_ui_new(void);          /* 创建窗口（kmsdrm 全屏 1024x600） */
void td_ui_free(td_ui *ui);
void td_ui_set_state(td_ui *ui, td_ui_state st, const char *detail);
void td_ui_set_code(td_ui *ui, const char *code6);
void td_ui_set_peer(td_ui *ui, const char *name, const char *fp_hex);
void td_ui_set_hint(td_ui *ui, const char *hint);   /* 最近一次按键映射提示 */
void td_ui_render(td_ui *ui);

#endif
```

- [ ] **Step 1: 写 `src/td_ui.h`**（照上）

- [ ] **Step 2: 写 `src/td_ui.c`**

要点：
- `SDL_Init(SDL_INIT_VIDEO)`，`SDL_VIDEODRIVER=kmsdrm`（由启动脚本设置环境变量，代码里不设）。
- 窗口 `SDL_CreateWindow("TwinDesk", 0, 0, 1024, 600, SDL_WINDOW_FULLSCREEN)`。
- 用 SDL 渲染器 + 内置字体不方便；**不引入字体**，用几何图形与 ASCII 文本（SDL_ttf 若不可用则纯图形）。
  - 更稳的做法：**不画任何文字**，用色块和图标表达状态（红=未连接，黄=配对中，绿=已连接），SAS 码用**数字点阵**自己画（每个数字用 7 段或 5x7 点阵字模）。
  - 理由：掌机没有中文字体，引入 SDL_ttf 要带字体文件；SAS 码是纯数字，用点阵最省。
- 实现一个 `draw_digit(renderer, x, y, digit, scale)`，用 5x7 点阵表（数字 0-9）。
- 顶部 40px 状态条；中间大号显示 SAS 码（仅 `TD_UI_NEED_CODE` 状态）；底部 4px 背光条（不遮挡画面）。

**这是实现细节里最自由的一块**，但必须满足：
1. 不依赖任何外部字体/图片文件（掌机部署只有几个文件）。
2. SAS 码必须**一眼可读**（用户在核对数字）。
3. 状态一眼可分（颜色区分）。

- [ ] **Step 3: 提交**

```bash
git add src/td_ui.h src/td_ui.c
git commit -m "feat: SDL2 status screen with digit-matrix SAS code display"
```

---

### Task 7: 组装——主循环与按键映射

**Files:**
- Create: `src/td_main.c`
- Create: `src/td_keys.h`, `src/td_keys.c`（按键映射表，独立于主循环）

**Interfaces:**
- Consumes: `td_ws.h`、`td_proto.h`、`td_input.h`、`td_ui.h`。
- Produces: 可执行文件 `tdh`。

**按键映射表**（`td_keys.c` 内置默认，可被配置文件覆盖）：

| 掌机键 | evdev code | 动作 |
|---|---|---|
| BTN_SOUTH (A) | 0x130 | 鼠标左键（`remote.md/mu` b=0） |
| BTN_EAST (B) | 0x131 | `Escape` 键 |
| BTN_NORTH (X) | 0x133 | `KeyF`（全屏切换） |
| BTN_WEST (Y) | 0x134 | `KeyT`（菜单） |
| BTN_TL (L1) | 0x136 | 背光 +（连按加速） |
| BTN_TR (R1) | 0x137 | 背光 −（连按加速） |
| BTN_TL2 (L2) | 0x138 | `ShiftLeft`（按住为修饰键） |
| BTN_TR2 (R2) | 0x139 | `ControlLeft`（按住为修饰键） |
| BTN_SELECT | 0x13a | `Tab` |
| BTN_START | 0x13b | `Enter`（配对确认 / 切换目标） |
| BTN_MODE | 0x13c | `KeyR`（重连） |
| BTN_DPAD_UP | 0x220 | 指针上步进 |
| BTN_DPAD_DOWN | 0x221 | 指针下步进 |
| BTN_DPAD_LEFT | 0x222 | 指针左步进 |
| BTN_DPAD_RIGHT | 0x223 | 指针右步进 |

**修饰键规则**（`remote.kd` 一次只带一个 code，组合键要拆成事件序列）：
- 维护「当前按住的修饰键集合」。
- 按下普通键时：若集合里有修饰键，先依次发修饰键的 `remote.kd`，再发普通键的 `remote.kd`。
- 松开普通键：发普通键 `remote.ku`，**修饰键保持按住**（用户自己松 L2/R2 时才发它的 `remote.ku`）。
- 修饰键本身按下/抬起时，立即发对应 `remote.kd`/`remote.ku`。

- [ ] **Step 1: 写 `src/td_keys.h` / `src/td_keys.c`**

```c
#ifndef TD_KEYS_H
#define TD_KEYS_H

typedef enum {
    TD_ACT_NONE,
    TD_ACT_MOUSE_LEFT,
    TD_ACT_MOUSE_RIGHT,
    TD_ACT_MOUSE_MIDDLE,
    TD_ACT_KEY,          /* 发成 remote.kd/remote.ku，code 见下 */
    TD_ACT_BRIGHT_UP,
    TD_ACT_BRIGHT_DOWN,
    TD_ACT_POINTER_UP,
    TD_ACT_POINTER_DOWN,
    TD_ACT_POINTER_LEFT,
    TD_ACT_POINTER_RIGHT,
    TD_ACT_CONFIRM,
    TD_ACT_RECONNECT,
    TD_ACT_QUIT
} td_action;

typedef struct {
    int evdev_code;
    td_action action;
    const char *code;   /* TD_ACT_KEY 时的 DOM KeyboardEvent.code */
} td_key_binding;

const td_key_binding *td_keys_lookup(int evdev_code);
const td_key_binding *td_keys_all(int *count);

#endif
```

`td_keys.c` 里放上面的表。`code` 用 `KeyA`/`Escape`/`ArrowUp` 这类**只含字母数字**的名字（符合 `shared/phone-remote.js:29` 的 `/^[A-Za-z0-9]{1,32}$/`）。

- [ ] **Step 2: 写 `src/td_main.c`**

结构：

```c
int main(void) {
    // 1. 读取配置 /ports/tdh/config.json（Mac IP、fp、token、device id）
    // 2. 初始化 UI、打开 /dev/input/event0
    // 3. UDP 发现：绑 47801，收 beacon；也主动 probe
    // 4. 连 WSS -> 握手
    // 5. 事件循环：16ms tick
    //    - 读 evdev 事件 -> 更新轴/键状态 -> 生成 remote.* 消息 -> 发送
    //    - 收 WS 消息 -> td_proto_handle -> 更新 UI
    //    - 渲染 UI
}
```

**指针速度换算**（摇杆是绝对值 -32768..32767）：
- 死区 `DEADZONE = 8000`。
- 归一化 `n = (v - deadzone*sign) / (32768 - deadzone)`，范围 -1..1。
- 速度 `SPEED = 30` px/帧（16ms 帧率下约 1875 px/s）。
- 每帧累计 `acc_x += n_x * SPEED`，取整数部分发送，余数保留。

**背光**：`/sys/class/backlight/backlight/brightness`，范围 0..255；同方向连按 350ms 内步长 4→最大 30，按住加速。

**重连**：断线后退避重试 1s、2s、4s… 最大 10s。

- [ ] **Step 3: 实现错误处理（每种情况都要有明确表现）**

主循环必须处理下列情况，界面上要能看出区别（不要静默失败）：

| 情况 | 触发信号 | 处理 |
|---|---|---|
| 连不上 Mac | `td_ws_connect` 返回 NULL | UI 红「未连接」，退避重试（1/2/4…10s 封顶） |
| 配对超时 | 发过 `pair.start` 后 60s 未收到 `pair.ok` | Mac 端 `PAIR_TIMEOUT_MS=60000`；掌机放弃本次配对，提示「配对超时」，可重试 |
| `remote.state.allowed=false` | 收到 `remote.state` 且 `allowed` 为假 | UI 显示 `why` 原文（Mac 端 Remote 开关未开就是 "Remote is off on this computer: turn it on in TwinDesk's Remote page there"） |
| token 失效 | 收到 `error` 且 `code == "bad_token"` | 清空 `config.json` 里的 `token`，回到配对流程 |
| 证书指纹变化 | `td_ws_connect` 报 "certificate changed" | 提示「该 Mac 的证书已变，需重新配对」，并清掉 `peer_fp`（可能是 Mac 重装了） |
| WebSocket 断开 | `td_ws_recv_text` 返回 -1 | UI 转未连接，保留 token，重连时**直接发 `hello`**（不再配对） |
| Mac 辅助功能未授权 | 遥控消息发出去了但 Mac 无反应 | 无法从协议侧察觉；在 README 写明这一项检查，并让 UI 在 `remote.state.text` 为假时提示「Mac 可能未授权辅助功能」 |

- [ ] **Step 4: 本地编译检查（不部署）**

```bash
cd /Volumes/macHe/AI_TOOL/Qoder/.work/twindesk-handheld
cc -std=gnu11 -O2 -Wall -Wextra -c src/td_main.c -o /tmp/td_main.o -I/usr/include -I$(brew --prefix openssl)/include
```

（Mac 上没有 SDL2 头文件会报错——**SDL2 只在容器里编译**。此步只验证 `td_main.c` 的语法对不对 `td_*.h` 的用法；SDL2 相关的报错忽略，改用容器编译验证。）

- [ ] **Step 5: 提交**

```bash
git add src/td_main.c src/td_keys.h src/td_keys.c
git commit -m "feat: main loop - evdev to remote control mapping, modifier keys, backlight"
```

---

### Task 8: 交叉编译与部署

**Files:**
- Create: `deploy/build.sh`
- Create: `deploy/deploy_to_handheld.py`
- Create: `deploy/tdh.sh`
- Modify: `README.md`（新建）

- [ ] **Step 1: 写 `deploy/build.sh`**

```bash
#!/usr/bin/env bash
# 交叉编译掌机端 tdh（arm64 Linux）。需要 Docker。
set -euo pipefail
cd "$(dirname "$0")/.."

docker run --rm --platform linux/arm64 -v "$PWD":/src jooanview-base:arm64 bash -c '
  set -e
  apt-get update
  dpkg --configure -a
  apt-get install -y --no-install-recommends libssl-dev
  gcc -std=gnu11 -O2 -Wall -Wextra \
      -o /src/deploy/tdh \
      /src/src/td_main.c /src/src/td_proto.c /src/src/td_json.c \
      /src/src/td_crypto.c /src/src/td_ws.c /src/src/td_input.c \
      /src/src/td_ui.c /src/src/td_keys.c \
      -I/usr/include/SDL2 -lSDL2 -lm \
      -Wl,-Bstatic -lssl -lcrypto -Wl,-Bdynamic -lpthread -ldl
'
echo "built: $PWD/deploy/tdh"
```

**关键**：`-Wl,-Bstatic -lssl -lcrypto -Wl,-Bdynamic -lpthread -ldl` 的顺序不能变（实测 `-ldl`/`-lpthread` 放 `-Bstatic` 后面会报 `__dlerror` / `pthread_once` 未定义）。

- [ ] **Step 2: 写 `deploy/tdh.sh`**

```bash
#!/bin/bash
# TwinDesk 遥控：连接 Mac 上的 TwinDesk，摇杆当鼠标、按键当键盘。

GAMEDIR="/roms/ports/tdh"
cd "$GAMEDIR" || exit 1
chmod +x "$GAMEDIR/tdh" 2>/dev/null

export HOME="$GAMEDIR"
export LD_LIBRARY_PATH="$GAMEDIR:$LD_LIBRARY_PATH"
export SDL_VIDEODRIVER=kmsdrm
export SDL_VIDEO_EGL_DRIVER=libEGL.so
export SDL_VIDEO_GL_DRIVER=libGLESv2.so
export SDL_AUDIODRIVER=dummy
export MESA_GL_VERSION_OVERRIDE=2.1
export MESA_GLES_VERSION_OVERRIDE=2.0

: > "$GAMEDIR/stdout.log"
exec "$GAMEDIR/tdh" >> "$GAMEDIR/stdout.log" 2>&1
```

- [ ] **Step 3: 写 `deploy/deploy_to_handheld.py`**

沿用 `/Volumes/macHe/AI_TOOL/Qoder/uu-client/handheld/deploy_to_handheld.py` 的模式（该文件是现成参考，直接照抄其 `api()` / `upload()` / `write()` / `ensure_dir()` 实现），差异点：

- `BASE` 默认改成 `http://192.168.2.50:8080`。
- 上传 `tdh` 到 `/ports/tdh/`。
- 写 `/ports/tdh/config.json`（内容见 Step 4）。
- 上传 `/ports_scripts/tdh.sh`。
- 往 `/ports_scripts/gamelist.xml` 插入条目「TwinDesk 遥控」，`<path>./tdh.sh</path>`。

**改 gamelist.xml 时必须保留原内容**（在 `</gameList>` 前插入），并且**先备份**：把原文件读出来，写成 `gamelist.xml.bak_YYYYMMDD` 再写新的（对应用户「改线上文件前留 .bak 备份」的既有习惯）。掌机卡上已有 `gamelist.xml.bak` 先例。

- [ ] **Step 4: 写 `config.json`（掌机上的初始配置）**

```json
{
  "host": "192.168.2.50",
  "port": 47800,
  "device_id": "r36max2-tdh-0001",
  "device_name": "R36MAX2",
  "peer_fp": "",
  "token": "",
  "mac_host": "",
  "mac_port": 47800
}
```

- [ ] **Step 5: 交叉编译**

```bash
cd /Volumes/macHe/AI_TOOL/Qoder/.work/twindesk-handheld
chmod +x deploy/build.sh
./deploy/build.sh
ls -la deploy/tdh
```

预期：生成 `deploy/tdh`。若报 `undefined reference to __dlerror` 或 `pthread_once`，说明链接顺序错了，检查 Step 1 的命令。

- [ ] **Step 6: 部署到掌机**

```bash
python3 deploy/deploy_to_handheld.py http://192.168.2.50:8080
```

预期输出含 `upload tdh ...`、`write /ports/tdh/config.json`、`write /ports_scripts/gamelist.xml`。

- [ ] **Step 7: 校验部署结果**

```bash
python3 - <<'PY'
import json, urllib.request, urllib.parse
BASE = "http://192.168.2.50:8080"
def api(path):
    with urllib.request.urlopen(BASE + path, timeout=60) as r:
        return json.loads(r.read().decode())
items = api("/api/list?path=" + urllib.parse.quote("/ports/tdh"))
for i in items["items"]:
    print(i["name"], i.get("size_h"))
gl = api("/api/read?path=" + urllib.parse.quote("/ports_scripts/gamelist.xml")).get("text", "")
print("gamelist has tdh.sh:", "tdh.sh" in gl)
print("gamelist has backup:", "gamelist.xml.bak" in gl)
PY
```

预期：`tdh` 存在且大小约 200-400KB；`gamelist has tdh.sh: True`；`gamelist has backup: True`。

- [ ] **Step 8: 写 `README.md`（中文）**

必须包含：

1. **这是什么**：R36MAX2 掌机作为 TwinDesk 遥控器，兼容 InukaAsith/TwinDesk（GPL-3.0）。
2. **Mac 端要先做两件事**（否则连上也没反应）：
   - TwinDesk › Remote 页打开开关（默认关闭）。
   - 系统 › 隐私与安全性 › 辅助功能：勾选 TwinDesk。
   - 还要确认鼠标没被别的设备接管。
3. **怎么用**：掌机 PORTS 菜单 → 「TwinDesk 遥控」。
4. **按键表**（上面的映射表）。
5. **配对流程**：首次连接会显示 6 位码，核对 Mac 上显示的数字一致后按 START 确认。
6. **排错**：看 `/ports/tdh/log.txt`；常见问题对应关系。

- [ ] **Step 9: 提交**

```bash
git add deploy/ README.md
git commit -m "feat: arm64 cross-build, handheld deployment and Chinese README"
```

---

### Task 9: 实机验证

**Files:**
- Modify: `src/td_main.c`（按实测校准）
- Modify: `src/td_keys.c`（按实测校准事件码）

- [ ] **Step 1: 在 Mac 上确认 TwinDesk 运行且 Remote 开关已开**

```bash
ps aux | grep -c "[T]winDesk"
```

然后在 Mac 的 TwinDesk 界面里打开 **Remote** 页的开关，并确认系统辅助功能已授权 TwinDesk。

- [ ] **Step 2: 确认 Mac 在局域网上的 IP**

```bash
ipconfig getifaddr en0 || ipconfig getifaddr en1
```

把 IP 写进掌机的 `config.json` 的 `host` 字段（或者让程序用 UDP 发现自动找到——实现上优先用发现，配置里的 `host` 作为兜底）。

- [ ] **Step 3: 在掌机上启动并看日志**

用户操作：PORTS 菜单 → 「TwinDesk 遥控」。然后用文件管理器读日志：

```bash
curl -s -m 20 "http://192.168.2.50:8080/api/read?path=%2Fports%2Ftdh%2Fstdout.log" | python3 -c "import json,sys; print(json.load(sys.stdin).get('text',''))"
```

**注意**：掌机**没有执行接口也没有 SSH**，程序只能由用户在 PORTS 菜单点启动——这一步需要用户操作。日志路径以程序实际写入的为准（`/ports/tdh/stdout.log`）。

- [ ] **Step 4: 按实测校准事件码**

从日志里读出实际收到的 evdev `code`，对照 `td_keys.c` 的表。若掌机的按键码与预期不同，改 `td_keys.c` 的 `evdev_code`，重新编译部署。

日志里每条按键事件打印形如：`[input] btn code=0x130 val=1`。

- [ ] **Step 5: 验证摇杆控指针**

在 Mac 上打开一个窗口（如 TextEdit），推掌机摇杆，观察 Mac 指针是否移动、方向是否正确、速度是否可接受。

- [ ] **Step 6: 验证按键注入**

按掌机 A 键 → Mac 上应该能点按（鼠标左键）。按 B 键 → Mac 上应该出现 Escape 的效果（如关掉一个对话框）。按 START → Mac 上应该输入回车。

- [ ] **Step 7: 验证断线重连**

关掉 Mac 上的 TwinDesk → 掌机 UI 应转红/未连接；重新打开 TwinDesk → 掌机应自动重连（1/2/4/…秒退避）。

- [ ] **Step 8: 验证背光调节**

连按 L1 → 掌机屏幕变亮；连按 R1 → 变暗。

- [ ] **Step 9: 提交校准结果**

```bash
git add src/td_keys.c src/td_main.c
git commit -m "fix: calibrate joystick button codes from real device"
```

---

## 验收标准

全部满足才算完成：

1. 掌机在 PORTS 菜单能启动 `tdh`，无崩溃，`stdout.log` 无异常。
2. 掌机自动发现（或按配置连上）Mac 的 TwinDesk，首次配对成功并把 token 存进 `config.json`。
3. 摇杆推动 → Mac 指针移动，方向正确，延迟 < 150ms。
4. 掌机 A 键 → Mac 鼠标左键点击可用。
5. 掌机 B 键 → Mac 收到 Escape。
6. 掌机 L2/R2 → Mac 上成为 Shift/Ctrl 修饰键，能与 A 键组合。
7. 掌机 L1/R1 → 背光可调。
8. 关掉 Mac 的 TwinDesk → 掌机显示断开；重新打开 → 自动重连，不需要重新配对。
9. Mac 重启 TwinDesk → 掌机自动重连（token 有效）。
10. `git status` 干净，所有改动已提交。

## 风险与对策

| 风险 | 对策 |
|---|---|
| 掌机缺少 `libpthread.so.0` / `libdl.so.2` | 静态链接 OpenSSL 后仍需这两个（glibc 2.31 基础镜像产出）。若掌机 glibc 版本更低导致 `GLIBC_2.34` 之类符号缺失，改用动态链接系统 libssl（掌机 EmuELEC 基于 Ubuntu 20.04 用户态，glibc 2.31，与容器一致）。**Task 8 Step 5 编译后即验证**。 |
| mbedTLS 握手失败 | 已定位并规避，改用 OpenSSL（实测通过）。 |
| Mac 的 Remote 开关默认关 | README 第一条就写清楚；程序在 `remote.state.allowed=false` 时把 `why` 显示在界面上。 |
| 掌机按键码与预期不符 | Task 9 Step 4 按日志校准。 |
| 摇杆灵敏度不合适 | 死区 8000、速度 30 px/帧是可调常量，日志里打印实际轴值便于校准。 |
