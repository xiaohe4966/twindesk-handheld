# TwinDesk 掌机端（r36max2）设计与实现规格

日期：2026-12-10
目标设备：r36max2 掌机（EmuELEC 4.7-Nexus，RK3566，aarch64，1024x600）
目标主机：macOS 电脑（已装官方 TwinDesk 桌面版）

---

## 1. 目标与范围

用户有若干台电脑装了 TwinDesk，希望掌机也能用上它，具体要三件事：

1. **遥控电脑**：掌机摇杆当鼠标移动 Mac 指针，掌机按键当键盘键/快捷键注入 Mac。
2. **当扩展屏**：把掌机当成 Mac 的第二块屏幕（Extend）。
3. 只连其中一台特定电脑。

### 范围决定

| 能力 | 阶段 | 结论 |
|---|---|---|
| 遥控（摇杆/按键 → Mac） | **第一阶段，本规格实现** | 可行，协议纯 JSON |
| 扩展屏（显示 Mac 画面） | 第二阶段，**本规格只做可行性评估** | 需要在掌机实现 WebRTC 接收端，代价远高于遥控 |
| 多电脑切换 | 后续 | 遥控部分天然支持（换 IP/端口即可） |

---

## 2. 协议调研结论（实现的事实依据）

来源：[InukaAsith/TwinDesk](https://github.com/InukaAsith/TwinDesk) v3.3.4，`docs/protocol.md`、`shared/protocol.js`、`mac/pairing.js`、`mac/main.js`、`shared/phone-remote.js`、`mac-helper/Sources/macshare-helper/*`。

### 2.1 有两条接入通道

| | 桌面 peer 协议 | TwinDesk Web hub |
|---|---|---|
| 端口 | TCP 47800（WSS） | 47870（HTTPS）/ 47871（明文 HTTP+WS） |
| 传输 | TLS + 证书 pinning | 有明文 WS 可用 |
| 配对 | `pair.start` → `pair.nonce` → `pair.reveal` → `pair.confirm` → `pair.ok`（6 位码 + commit 承诺） | `pair{code}` → `paired{id,key}` → `hello{id,proof}` |
| 遥控消息 | `remote.*` | `remote.*`（同一套） |
| 主机侧开关 | `settings.remote.allow`（默认 false） | `settings.web.on`（**每次启动重置为 false**）+ `settings.web.control` |

**本规格选桌面 peer 协议（47800）**，理由：

- 用户已明确选择。
- 手机身份（`os:'android'`）在桌面 peer 协议下会**自动抢占会话**（`mac/pairing.js:_hello`，`if (phone || takeover)` 分支），不会因 "Connected to another device" 被拒；webhub 路径没有这个抢占语义。
- 配对只需一次，之后用 token 静默重连。
- 不依赖 `settings.web.on` 这个"每次启动重置"的开关。

### 2.2 遥控链路（已逐环验证）

```
掌机 evdev(js0)
  → 摇杆/按键事件
  → remote.mm {dx,dy} / remote.kd {code} / remote.ku {code}
  → WS 帧（JSON）→ wss://<mac>:47800
  → mac/server.js → mac/peer.js
  → shared/phone-remote.js  (门禁: P.isPhoneOs(ctx.os))
  → helper.send('inject', {ev})
  → mac-helper InjectRelative.swift: CGEvent 相对鼠标移动
  → mac-helper Inject.swift:         CGEvent 键盘事件
```

关键证据：

- `shared/phone-remote.js:26` — `const isPhone = (ctx) => !!ctx && P.isPhoneOs(ctx.os);`，`:61` 注册的所有 handler 都先过这道门禁。
- `shared/protocol.js:640` — `P.isPhoneOs = (os) => os === P.OS.ANDROID || os === P.OS.IOS`。
- **因此掌机必须上报 `os:'android'`**。官方浏览器遥控同样这么干（`shared/web/webhub.js:834`：`bus.current = { id, name, os: 'android' }`）。
- `mac/main.js:1149-1156` — Mac 端 `new PhoneRemote({ server: peer, helper: svc.helper, ... })`。
- `shared/phone-remote.js:271` — `this.helper.send('inject', { ev })`。

### 2.3 按键编码

`remote.kd` / `remote.ku` 的 `code` 字段是 **DOM `KeyboardEvent.code`**：

- `shared/phone-remote.js:29` — `CODE = /^[A-Za-z0-9]{1,32}$/`（只允许字母数字）。
- 映射表在 `mac-helper/Sources/macshare-helper/KeyCodes.swift:8,28`（`"KeyA":0x00`、`"ArrowLeft":0x7B`），`:76` 的 `vk(code)` 转成 virtual key。

掌机端只需产出这些字符串，例如 `KeyA`、`KeyW`、`Space`、`ArrowLeft`、`Escape`、`Enter`、`Tab`、`Backquote`。

### 2.4 遥控消息完整清单

来自 `shared/protocol.js` 的 `P.T`：

| 消息 | 方向 | 字段 |
|---|---|---|
| `remote.hello` | 掌机→Mac | 无 |
| `remote.state` | Mac→掌机 | `{allowed, off, why, pad, text, voice, voiceWhy}` |
| `remote.mm` | 掌机→Mac | `{dx, dy, smooth?}` |
| `remote.md` / `remote.mu` | 掌机→Mac | `{b}`，`b` 是 `P.BUTTON` 枚举值（见下） |
| `remote.wh` | 掌机→Mac | `{dx, dy}` |
| `remote.kd` / `remote.ku` | 掌机→Mac | `{code}` |
| `remote.text` | 掌机→Mac | `{text}` |
| `remote.release` | 掌机→Mac | 无（松开所有按住的键/按钮） |
| `remote.laser` | 掌机→Mac | `{on}` |

`remote.state.allowed` 为 false 的两种情形：

1. `mac/store.js:102` — `remote: { allow: false }`，**Mac 上默认关闭**，用户须在 TwinDesk › Remote 页打开。
2. `mac/main.js:1152` — `atHome()` 为假，即 `kvm.mode !== 'home'`（本机鼠标正被另一台设备接管）。

**`b` 的取值**（`shared/protocol.js:471`）：

```
P.BUTTON = { LEFT: 0, RIGHT: 1, MIDDLE: 2, BACK: 3, FORWARD: 4 }
```

注意是 **0 起的左键**，不是 evdev 按钮码，也不是 1 起的鼠标键号。`shared/phone-remote.js:71-72` 会校验 `BUTTONS.has(m.b)`，不在集合里的 `b` 被静默丢弃。

Mac 侧的最终注入（`mac-helper/Sources/macshare-helper/InjectRelative.swift`）：

- `k.md`/`k.mu` → `button(Int(num("b")), down:)` → `CGEvent` 鼠标键。
- `k.mm` → `moveRel(dx, dy)`，`CGEvent` 相对移动（并按 `heldButtons` 变成拖拽）。
- `k.kd`/`k.ku` → `key(code, down:)` → `CGEvent` 键盘。
- 每个入口都有 `guard Capture.shared.allowsRemoteInput` —— Mac 端另有输入许可开关。

另需 Mac 的 **辅助功能（Accessibility）授权**：注入依赖 `AXIsProcessTrusted()`（`mac-helper/.../main.swift:244`）。不需要屏幕录制授权。

### 2.5 手柄（`remote.pad`）在 Mac 上无效

`mac/main.js:1744` 的注释明确：macOS 要真手柄需要付费签名的 DriverKit 驱动，因此 `PhoneRemote` 未传 `loadPad`，`shared/phone-remote.js:82` 的 `this.padProc` 为 null，`remote.pad` 被丢弃。

官方 fallback 行为：`padNote: 'Real gamepad isn’t on the Mac: the gamepad's buttons work as keys'`。

**所以：掌机的摇杆/按键一律映射成 `remote.mm`（指针）与 `remote.kd/ku`（键盘键），不走 `remote.pad`。**

### 2.6 配对握手（桌面 peer）

Mac 侧 `mac/pairing.js`：

1. 掌机 → `pair.start {id, name, os, v, commit}`，`v` 必须是 `PROTOCOL_VERSION`（=1），`commit` 必须是 64 hex。
   - `commit = sha256(nonceBytes)`，nonce 由掌机生成（16 字节随机）。
   - Mac 回 `pair.nonce {nonce, os}`（Mac 生成的 16 字节随机 hex）。
2. 掌机 → `pair.reveal {nonce: <掌机自己的 nonce>}`。
   - Mac 校验 `sha256(掌机nonce) == commit`，然后算 6 位 SAS 码并显示。
3. 双方各自算出 6 位码并让用户比对，两边都确认后：
   - 掌机 → `pair.confirm`
   - Mac 弹窗点 Allow → `p.allowed = true`
4. Mac → `pair.ok {token, macId, macName, os}`。
   - `token` 是 32 字节随机 hex；Mac 存 `sha256(token)`，掌机存 token 明文。

SAS 码算法（`shared/protocol.js:607-615`）：

```
code = sha256( "macshare-sas-v1"(15 字节) || fpBytes(32) || nwBytes(16) || nmBytes(16) )
取前 4 字节作 uint32 BE，mod 1000000，补齐 6 位
```

其中 `fp` 是 Mac 的证书指纹（Node `fingerprint256` 格式 `AB:CD:...`，需 `normFingerprint` 去掉冒号转小写后按 hex 解析）、`nw` 是掌机 nonce、`nm` 是 Mac nonce。

**字节偏移必须是 0 / 15 / 47 / 63**——`"macshare-sas-v1"` 是 15 个字符，写成 16 会多带一个 `'\0'`，算出的码永远对不上且界面不会报错。

**掌机端需要实现 SHA-256**（用于 commit 与 SAS 码）。这是唯一的密码学原语需求。

### 2.7 配对后的登录

`mac/pairing.js:_hello`：

- 必须 `v === 1`。
- `id` 必须在 Mac 的已配对表里，`token` 匹配 `sha256(token)`。
- `os: 'android'` → 视为手机 → **抢占会话**（`if (phone || takeover) { ... if (this.busy()) this.yieldTo(); }`）。
- Mac 回 `welcome {t, v, macId, macName, os:'mac', rc, tail, lan, relay}`。

配对信息持久化在掌机本地（`/ports/twindesk/` 下的 JSON 文件），重启后直接 `hello` 静默重连。

### 2.8 扩展屏（第二阶段）评估

- Mac 端 `mac/main.js:1700` 的 `extend.display(dev)` **确实支持**为 web 设备创建虚拟屏（按设备上报的 w/h）。
- 但画面传输是 **WebRTC**：`shared/web/webscreen-renderer.js` 用浏览器 `RTCPeerConnection` + `setRemoteDescription` + `ontrack`；桌面端 `linux/pcscreen.js` / `mac` 侧用 `desktopCapturer` 抓屏后经 WebRTC 发送，H.264/H.265（`shared/screencodec.js`）。
- 掌机上没有 WebRTC 栈。要接收需实现：ICE（host candidate 够用，局域网）+ DTLS-SRTP + RTP 封包解包 + H.264 解码。
- RK3566 有硬件 H.264 解码，但 EmuELEC 上没有现成的 WebRTC 接收库可用。

**结论：扩展屏不走 TwinDesk 协议。** 第二阶段改用自建桥接（复刻用户已有的 `uuv` / 乔安模式）：Mac 端一个小服务抓屏并推送，掌机 SDL2 客户端解码显示。这样与 TwinDesk 完全解耦，也不影响第一阶段。

---

## 3. 架构

### 3.1 组件与职责

掌机端是一个 C 程序（`tdh`），分三个清晰的单元，各自单一职责：

| 单元 | 职责 | 依赖 |
|---|---|---|
| `td_json` | JSON 值解析与序列化（够用的最小实现） | 无 |
| `td_sha256` | SHA-256 | 无 |
| `td_ws` | TLS WebSocket 客户端：握手、帧编解码、发送/接收 JSON 消息 | libssl/OpenSSL 或 mbedTLS |
| `td_proto` | TwinDesk 消息层：配对握手、`hello`、构造 `remote.*` 消息 | td_json, td_sha256, td_ws |
| `td_input` | evdev 输入：读摇杆轴与按键，产生输入事件 | Linux input 子系统 |
| `td_ui` | SDL2 渲染：连接状态、当前按键提示、背光条 | SDL2 |
| `td_main` | 主循环：把输入事件转成 `remote.*` 并发送；处理 UI 与背光 | 以上全部 |

**边界**：每个单元都不认识其他单元的内部。`td_proto` 只知道消息名和字段，不知道 evdev；`td_input` 只产生事件，不知道 TwinDesk。

### 3.2 数据流

```
evdev event0 (js0)
   │  ABS_X / ABS_Y / ABS_RX / ABS_RY / BTN_*
   ▼
td_input ──(轴变化)──▶ 指针累加器 (dx,dy)
   │  (按键按下/抬起)
   ▼
按键映射表 ──▶ KeyboardEvent.code
   │
   ▼
td_main ──▶ td_proto.build_move(dx,dy) / build_key(code,down)
   │  JSON 序列化
   ▼
td_ws.send ──▶ TLS ──▶ wss://<mac>:47800
```

反向（Mac→掌机）只有两类消息需要处理：

- `welcome` — 握手成功，UI 转为"已连接"。
- `remote.state` — `allowed`/`why`/`off`，UI 显示"Mac 端未允许控制"及原因。

### 3.3 为什么不用 TwinDesk 的 tdv2（UDP lane）

`remote.*` 走的是会话本身（tdv1 语义），**不需要**加密 UDP lane。tdv2 是给 KVM 键鼠共享（`k.*`）用的加速通道，且它的接收端要求对端处于 `driven` 模式——掌机用不上。所以第一阶段完全不涉及 `native/tdfast`、AES-256-GCM、HKDF。实现面小很多。

---

## 4. 详细设计

### 4.1 网络层（td_ws）

- **库**：用 **mbedTLS**（体积小、静态编译方便、aarch64 交叉编译无痛）。备选 OpenSSL。TLS 1.2/1.3 均可。
- **证书校验**：桌面 peer 协议是证书 pinning 语义（`docs/protocol.md`：会话 pinned 到已配对设备的证书）。
  - 首次配对时需要接受 Mac 的自签证书：把对端证书的 SHA-256 指纹记下来（这就是 SAS 码算法里的 `fp`），之后每次连接校验指纹一致。
  - 实现方式：mbedTLS 校验用 `MBEDTLS_SSL_VERIFY_NONE` + 自定义 verify 回调比对指纹；或把 Mac 证书作为 CA 固定。先用指纹比对，简单可靠。
- **WebSocket 握手**：
  - `GET / HTTP/1.1`，`Host: <ip>:47800`，`Upgrade: websocket`，`Connection: Upgrade`，`Sec-WebSocket-Key: <base64 16 随机>`，`Sec-WebSocket-Version: 13`。
  - 校验 `Sec-WebSocket-Accept = base64(sha1(key + GUID))`。
  - **需要 SHA-1**（仅用于 WS 握手，不涉安全）。
- **帧**：客户端发出的帧必须掩码（mask=1）。支持 text（JSON）、binary（忽略）、ping/pong、close。
- **读循环**：阻塞读 + 超时，用于发 ping 保活（`PING_MS = 1000`）。

### 4.2 协议层（td_proto）

**配对序列**（对应 `mac/pairing.js`）：

```
掌机                                    Mac
 │  pair.start{id,name,os:'android',v:1,commit}
 │ ─────────────────────────────────────▶
 │  pair.nonce{nonce}                     │
 │ ◀─────────────────────────────────────
 │  pair.reveal{nonce: 我方nonce}          │
 │ ─────────────────────────────────────▶
 │        (Mac 算出 6 位码并显示)           │
 │  pair.confirm                          │
 │ ─────────────────────────────────────▶
 │  pair.ok{token,macId,macName,os}       │
 │ ◀─────────────────────────────────────
```

**SAS 码计算**：双方各自算，界面上同时显示，**由用户肉眼比对**（这是协议的设计意图，防中间人）。掌机端算完显示 6 位数字，用户对照 Mac 屏幕上的数字一致后，在掌机上按确认键。

**登录序列**（配对完成后，每次连接）：

```
掌机                                    Mac
 │  hello{v:1,id,token,os:'android'}     │
 │ ─────────────────────────────────────▶
 │  welcome{macId,macName,os:'mac',...}  │
 │ ◀─────────────────────────────────────
 │  remote.hello                         │
 │ ─────────────────────────────────────▶
 │  remote.state{allowed,off,why,...}    │
 │ ◀─────────────────────────────────────
```

**消息构造**（`remote.*`）：

- `remote.mm` — `{"t":"remote.mm","dx":<int>,"dy":<int>}`。`dx`/`dy` 是**相对像素**。
- `remote.kd` — `{"t":"remote.kd","code":"KeyA"}`
- `remote.ku` — `{"t":"remote.ku","code":"KeyA"}`
- `remote.md` / `remote.mu` — `{"t":"remote.md","b":<按钮号>}`
- `remote.wh` — `{"t":"remote.wh","dx":0,"dy":<滚轮格数>}`
- `remote.release` — `{"t":"remote.release"}`

### 4.3 输入层（td_input）

**设备**：`/dev/input/event0`（`js0`，sysfs `/devices/platform/gamepad/input/input4`）。EmuELEC 的 `gamepad` 设备同时提供 `js0` 和 `event0`，**用 event0 拿原始 evdev 事件**（与用户既有 `jooanview` 做法一致，因为 SDL 手柄映射不全）。

**事件类型**（`/proc/bus/input/devices` 显示 `B: ABS=1b`、`B: KEY=f00000000`）：

- 摇杆轴：`ABS_X`(0x00)、`ABS_Y`(0x01)、`ABS_RX`(0x03)、`ABS_RY`(0x04)、`ABS_Z`/`ABS_RZ`(0x02/0x05)、`ABS_HAT0X/Y`(0x10/0x11)。
- 按键：`BTN_SOUTH`(0x130)、`BTN_EAST`(0x131)、`BTN_NORTH`(0x133)、`BTN_WEST`(0x134)、`BTN_TL`(0x136)、`BTN_TR`(0x137)、`BTN_TL2`(0x138)、`BTN_TR2`(0x139)、`BTN_SELECT`(0x13a)、`BTN_START`(0x13b)、`BTN_MODE`(0x13c)、`BTN_THUMBL`(0x136)、`BTN_THUMBR`(0x137)，以及 `KEY_*`（方向键等）。
  - 注意 `BTN_DPAD_UP=0x220`、`BTN_DPAD_DOWN=0x221` 等在 `udt_keyboard` 设备上（event5）。

**指针累加与速度**：

- 摇杆是**绝对值**（-32768..32767），不是增量。所以要自己算增量：
  - 死区 `DEADZONE = 8000`（约 24%）。
  - 超出死区后归一化到 -1..1，乘 `MAX_SPEED`（如 40 px/帧 @60fps = 2400 px/s）。
  - 每帧（16ms）发送一次 `remote.mm`，累加到整数像素后发送，余数保留到下一帧。
  - 指针不动时不发消息。
- 方向键作为**离散**步进（按一次移动 30px），与摇杆并行。

**按键映射表**（可配置，存 JSON 文件；缺省内置一份）：

| 掌机键 | evdev code | 映射为 | 说明 |
|---|---|---|---|
| BTN_SOUTH (A) | 0x130 | `mouse` button=0 | 鼠标左键（按下=remote.md b=0，抬起=remote.mu b=0） |
| BTN_EAST (B) | 0x131 | `KeyEscape` | 退出/返回 |
| BTN_NORTH (X) | 0x133 | `KeyF` | 全屏/切换模式 |
| BTN_WEST (Y) | 0x134 | `KeyT` | 菜单/设置 |
| BTN_TL (L1) | 0x136 | `ArrowUp` | 同方向连按调背光 |
| BTN_TR (R1) | 0x137 | `ArrowDown` | 同方向连按调背光 |
| BTN_TL2 (L2) | 0x138 | `ShiftLeft` | 修饰键（按住） |
| BTN_TR2 (R2) | 0x139 | `ControlLeft` | 修饰键（按住） |
| BTN_SELECT | 0x13a | `Tab` | |
| BTN_START | 0x13b | `Enter` | 确认/配对确认 |
| BTN_MODE | 0x13c | `KeyR` | 重连 |
| KEY_* 方向 | 0x220-0x223 | `ArrowUp/Down/Left/Right` | 指针步进 |

**修饰键的组合规则**：TwinDesk 的 `remote.kd` 一次只带一个 `code`，所以组合键要拆成事件序列。以 "Ctrl+A" 为例：

```
remote.kd {code:"ControlLeft"}
remote.kd {code:"KeyA"}
remote.ku {code:"KeyA"}
remote.ku {code:"ControlLeft"}
```

实现上，维护一个"当前按住的修饰键"集合。在发 `remote.kd` 前，先把集合里未按下过的修饰键逐个 `kd`；目标键 `kd` 之后**不立刻释放修饰键**（修饰键是独立的物理键，用户自己松开时再 `ku`）。

这样 "按住 L2 + 按 A" 就自然变成 Ctrl+左键，Mac 上的行为与真键盘一致。

**按键映射要能改**：存 `/ports/twindesk/keys.json`，格式：

```json
{
  "0x130": {"type": "mouse", "button": 0},
  "0x131": {"type": "key", "code": "Escape"},
  "0x136": {"type": "brightness_up"},
  "0x13c": {"type": "reconnect"}
}
```

`button` 取 `P.BUTTON` 枚举值（0=左键，1=右键，2=中键），**不是** evdev 码。

`type` 取值：`mouse`（发 `remote.md`/`remote.mu`）、`key`（发 `remote.kd`/`remote.ku`）、`special`（程序内部动作：背光/重连/配对确认）、`none`。

### 4.4 UI 层（td_ui）

SDL2，`SDL_VIDEODRIVER=kmsdrm`（与用户既有 `jooanview`/`uuv` 一致）。

- 1024x600 全屏。
- 顶栏显示：Mac 名称、连接状态（未连接/配对中/已连接/被拒绝）、RTT。
- 中部：当前按键映射提示（最近按下的键显示它的映射目标）。
- 底部：4px 细条显示背光值（**不遮挡画面**——按用户既有偏好，监控/状态元素不遮画面，用细条）。
- 提示信息用英文（避免引入中文字体依赖），中文说明写在 README。

**背光调节**：`/sys/class/backlight/backlight/brightness`（max=255）。同方向连按 350ms 内步长递增 4→30，按住加速。这套逻辑照抄用户既有 `jooanview` 的做法。

### 4.5 主循环（td_main）

```
初始化 SDL、evdev、读取 keys.json、加载保存的 Mac 地址与 token
若已有 token：直接 hello 登录
否则：进入配对模式（显示提示，等待用户输入 6 位码或扫描）
主循环（16ms tick）：
  读 evdev 事件 → 更新轴/键状态
  计算 dx,dy → 发 remote.mm
  按键状态变化 → 发 remote.kd/ku 或 remote.md/mu
  处理特殊动作（背光/重连/退出）
  处理收到的 WS 消息（welcome / remote.state / error）
  渲染 UI
```

**断线重连**：socket 断开后指数退避重连（1s, 2s, 4s, 最大 10s），重连时重新 `hello`。

---

## 5. 构建与部署

### 5.1 交叉编译

沿用用户既有链路（`uu-client/handheld/build.sh` 的模式）：

```bash
docker run --rm --platform linux/arm64 -v "$PWD":/src ubuntu:20.04 bash -c "
  apt-get update && apt-get install -y --no-install-recommends \
    build-essential libsdl2-dev pkg-config libmbedtls-dev &&
  gcc -O2 -o /src/tdh /src/*.c -I/usr/include/SDL2 -lSDL2 -lmbedtls -lmbedx509 -lmbedcrypto"
```

产物要求：只依赖系统 `libSDL2-2.0.so.0` 和 `libmbedtls.so.*`（需确认 EmuELEC 是否自带 mbedtls；若无则**静态链接** mbedtls，避免运行时缺库）。

**决策：mbedtls 静态链接**（`libmbedtls.a`），这样掌机上不依赖任何新系统库。产物只有 SDL2 一个动态依赖。

### 5.2 部署

复用 `uu-client/handheld/deploy_to_handheld.py` 的模式（DarkOS Finder API）：

1. `/ports/tdh/` — 放 `tdh`、`port.json`、`keys.json`。
2. `/ports_scripts/tdh.sh` — 启动脚本（设 `SDL_VIDEODRIVER=kmsdrm` 等环境变量，`exec` 程序）。
3. `/ports_scripts/gamelist.xml` — 插入菜单条目「TwinDesk 遥控」。

**执行限制**：掌机**没有执行接口，SSH 也没开**（只有 8080 在监听），所以程序只能由用户在 PORTS 菜单点一次启动。这与既有 `jooanview`/`uuv` 相同。

**注意**：`deploy_to_handheld.py` 里默认地址要改成 `http://192.168.2.50:8080`（掌机当前地址）。

### 5.3 配置文件位置

| 文件 | 掌机路径 | 用途 |
|---|---|---|
| 配对信息 | `/ports/tdh/peer.json` | Mac 地址、id、token、SAS 指纹 |
| 按键映射 | `/ports/tdh/keys.json` | 键位映射表 |
| 日志 | `/ports/tdh/log.txt` | 排错用（可用文件管理器网页直接读） |

---

## 6. 错误处理

| 情况 | 表现 | 处理 |
|---|---|---|
| 连不上 Mac | UI 显示「未连接」 | 退避重连 |
| `pair.start` 后超时 | 配对失败 | Mac 端 `PAIR_TIMEOUT_MS=60000`；掌机 60s 后放弃并提示 |
| SAS 码不一致 | 拒绝继续 | 掌机要求用户确认码一致后才发 `pair.confirm` |
| `remote.state.allowed=false` | UI 显示 `why` | 提示去 Mac 的 Remote 页开开关 |
| Mac 辅助功能未授权 | 注入无反应 | UI 提示；Mac 端需授权 TwinDesk 辅助功能 |
| token 失效（Mac 换了机/forget） | `bad_token` 错误 | 清掉本地 token，回到配对流程 |
| TLS 指纹变化 | 连接失败 | 提示"该 Mac 的证书已变，需重新配对"（可能是重装） |
| WebSocket 断开 | 转未连接 | 重连时重新 `hello`（token 已在手，无需重新配对） |

---

## 7. 测试策略

### 7.1 单元测试（在 Mac 上跑，不依赖掌机）

- `td_sha256`：用已知向量（空串、"abc"）校验。
- `td_json`：解析/生成往返测试；`remote.mm` 等消息的字段名与官方一致。
- SAS 码算法：用官方 `shared/protocol.js:607` 的 `sasCode()` 在 Node 里算几组固定 (fp, nw, nm)，C 实现必须算出同样的 6 位数字。**这是跨语言一致性的关键测试。**
- WebSocket 握手：起一个本地 mock server 校验 `Sec-WebSocket-Accept`。

### 7.2 集成测试

- Mac 上起 TwinDesk，掌机配对（人工比对 6 位码）。
- 摇杆推动 → Mac 指针移动，方向与幅度正确。
- 按键 → Mac 上对应键被按下（用 TextEdit 或终端看）。
- 断网/关掉 Mac → 掌机 UI 转未连接并自动重连。
- Mac 重启 TwinDesk → 掌机自动重新 `hello` 成功（不用重新配对）。

### 7.3 实机验收标准

1. 掌机摇杆推右，Mac 指针右移，延迟 < 100ms。
2. 掌机 A 键 = Mac 鼠标左键，能点按钮。
3. 掌机 B 键在 Mac 上按出 Escape。
4. L1/R1 调背光有反馈。
5. 拔网线再插上，掌机自动恢复连接。

---

## 8. 明确的非目标（本期不做）

- **扩展屏/看画面**：需要掌机端 WebRTC 接收端（ICE+DTLS-SRTP+H.264 解码）。第二阶段改用自建桥接（Mac 抓屏服务 + 掌机 SDL2 客户端），与 TwinDesk 协议解耦。
- **真手柄透传给 Mac**（`remote.pad`）：macOS 需要付费签名的 DriverKit 驱动，官方也做不到。
- **文件传输 / 剪贴板 / 通知**：协议支持（`fx`/`fx2`/`clip.*`），但对掌机遥控场景价值低，等遥控跑通再说。
- **tdv2 UDP 输入 lane**：遥控走 `remote.*` 用不上。
- **蓝牙直连**：TwinDesk 支持蓝牙 LE 承载会话，但掌机上做 BLE 栈成本高，先走局域网。

---

## 9. 风险与对策

| 风险 | 影响 | 对策 |
|---|---|---|
| Mac 端 `remote.allow` 默认关闭 | 连上但无反应 | README 第一步就写清楚要开哪个开关 |
| `remote.*` 只认手机 OS | 消息被静默忽略 | 上报 `os:'android'`（官方浏览器遥控同样做法） |
| EmuELEC 缺 mbedtls 运行时库 | 程序起不来 | 静态链接 mbedtls |
| 掌机无法执行程序（无 SSH/执行接口） | 只能用户手动点菜单 | 沿用既有 ports 流程，README 写清操作步骤 |
| SAS 码比对需要用户在场 | 首次配对必须人工 | 一次性成本，后续用 token 静默重连 |
| Mac 证书重装后指纹变化 | 连不上 | 检测到指纹变化时提示重新配对 |

---

## 10. 参考

- TwinDesk 仓库：https://github.com/InukaAsith/TwinDesk （GPL-3.0）
- 协议文档：`docs/protocol.md`、`docs/capabilities.md`
- 关键源文件：`shared/protocol.js`、`shared/phone-remote.js`、`mac/pairing.js`、`mac/main.js`、`mac/server.js`、`mac/store.js`、`mac-helper/Sources/macshare-helper/InjectRelative.swift`、`mac-helper/Sources/macshare-helper/KeyCodes.swift`
